#include "widget.h"

#include <cctype>
#include <cstdlib>
#include <iterator>
#include "myfinder_layout.h"
#include "../native/composition_surface.h"
#include "../native/finder_order_guard.h"

#include "i18n.h"
#include "icon_image.h"

#include <uiautomation.h>
#include <algorithm>
#include <climits>
#include <cmath>

namespace widget {
// ReadTaskbar(), optionally leaving out the battery strips themselves (to place one of them).
bool ReadBar(HWND bar, strip_place::Taskbar& out, bool withStrips);
void ApplyLeftSpot();
}

namespace {

HWND g_wnd, g_taskbar, g_notify, g_rebar;
bool g_chartOn = true;  // the hover card's 24-hour chart (menu option)
UINT g_clickMsg, g_hoverMsg;
bool g_light, g_hover;
bool g_background;  // opaque rounded plate behind the text, for transparent / restyled taskbars
bool g_showPercentSign = true;  // '%' after numeric levels (menu option, PR #1386)
widget::Style g_style = widget::Style::Icon;  // icon + %, compact (icon above %, PR #525) or ring (PR #110)
bool g_animateCharging;  // charging icons fill green in a loop (menu option, PR #2463)
bool g_connectionIcons;  // wireless mark after 2.4 GHz devices' levels (menu option, PR #2277)
bool g_vertical;    // the primary taskbar is docked left or right: one block per device, stacked (PR #321)
bool g_makeRoom = true;  // step past other apps' widgets in the taskbar instead of covering them
widget::VerticalPlace g_place = widget::VerticalPlace::Auto;  // where the column sits on such a taskbar (menu option)
bool g_farLeft;     // at the left end of the taskbar instead of next to the clock (menu option)
bool g_beforeApps;  // just left of Start / the first task button, centred taskbar (menu option, PR #760)
bool g_afterApps;   // just right of the last task button ("next to the icons", menu option)
int g_heightOffset; // content moved up (-) or down (+) on a horizontal taskbar, DPI-independent pixels (menu option)
bool g_ringWhenCrowded = true;  // switch to the narrower ring style while the strip would cover task buttons
bool g_autoRing;    // that switch is in effect right now
int g_fullWidth;    // the strip's width in its chosen style, from the last paint without the automatic ring
std::vector<WidgetItem> g_items;
std::wstring g_tipText;
RECT g_lastTray{}, g_lastBar{}, g_lastWidgets{};
int g_lastW = -1, g_lastDpi = 0, g_lastLeft = -1;
// Drag to move: hold the left button on a strip (the main one or another monitor's copy) and drop it anywhere on
// any taskbar. A copy of the strip follows the mouse (the strip itself is a child of its taskbar and can't leave
// it). The drop is saved as WidgetAlong: where along the bar its centre sits (strip_place::AlongFraction), used on
// every taskbar that shows the strip; it snaps to the nearest free spot there. Dropped on another monitor's
// taskbar, the strip moves to that monitor (WidgetMonitor). The menu's position options clear WidgetAlong.
int g_anchorLeft = -1;   // where the strip goes with no offset (taskbar client x), from the last Reposition
bool g_pressed = false, g_dragging = false;
POINT g_pressAt{};
int g_grabDx = 0, g_grabDy = 0;
HWND g_ghost;            // the copy that follows the mouse
HWND g_dragBar;          // taskbar the dragged strip sits on
bool g_dragVertical;     // ... and whether that bar is vertical
int g_dragLen;           // the strip's size along that bar
double g_grabFrac;       // where along the strip it was grabbed (0..1)
int g_along = -2;        // WidgetAlong: 0..10000, -1 = none (the menu's placement), -2 = not read yet
int g_alongAnchor = 0;   // WidgetAlongAnchor: which point of the strip WidgetAlong marks (strip_place::Anchor)
const wchar_t* kSettingsKey = L"Software\\WirelessBattery";

int LoadAlong() {
    if (g_along == -2) {
        DWORD v = 0, sz = sizeof(v);
        g_along = RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, L"WidgetAlong", RRF_RT_REG_DWORD, nullptr, &v, &sz) == ERROR_SUCCESS
                      ? (int)std::min<DWORD>(v, 10000) : -1;
        v = 0, sz = sizeof(v);
        g_alongAnchor = RegGetValueW(HKEY_CURRENT_USER, kSettingsKey, L"WidgetAlongAnchor", RRF_RT_REG_DWORD, nullptr, &v, &sz) ==
                                    ERROR_SUCCESS && v <= strip_place::kAnchorEnd
                            ? (int)v : strip_place::kAnchorCentre;
    }
    return g_along;
}
// `anchor`: what `v` marks; a drop saves the centre, and the next placement turns it into an edge (DraggedRect).
void SaveAlong(int v, int anchor = strip_place::kAnchorCentre) {
    g_along = v;
    g_alongAnchor = anchor;
    DWORD d = (DWORD)v, a = (DWORD)anchor;
    if (v >= 0) {
        RegSetKeyValueW(HKEY_CURRENT_USER, kSettingsKey, L"WidgetAlong", REG_DWORD, &d, sizeof(d));
        RegSetKeyValueW(HKEY_CURRENT_USER, kSettingsKey, L"WidgetAlongAnchor", REG_DWORD, &a, sizeof(a));
    } else {
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kSettingsKey, L"WidgetAlong");
        RegDeleteKeyValueW(HKEY_CURRENT_USER, kSettingsKey, L"WidgetAlongAnchor");
    }
}
SIZE g_size{};
SIZE g_paintedBarClient{};
bool g_painted = false;
HINSTANCE g_inst;
// MyDockFinder host (experimental, PR #251): the strip is a separate composited popup that follows
// the first MyFinder bar, left of its system indicators.
bool g_myFinder = false;
CompositionSurface g_composition;
FinderOrderGuard g_orderGuard;
bool g_compositionReady = false;
ULONGLONG g_lastValidFinderPlacement = 0;

// Copies of the strip on secondary-monitor taskbars (Shell_SecondaryTrayWnd), so the levels stay visible
// while a game runs fullscreen on the main screen. Same drawing, same click and tooltip; each one sits
// left of its taskbar's clock. The primary strip above is unchanged, and with one monitor none exist.
struct Mirror {
    HWND bar = nullptr, wnd = nullptr;
    bool hover = false;
    bool painted = false;
    SIZE size{};
    int dpi = 0;
    int lastLeft = INT_MIN;  // client x it was last placed at; INT_MIN = not placed (hidden)
    std::vector<RECT> itemRects;  // each device's area in this strip (for the hover card)
};
std::vector<Mirror> g_mirrors;
// Which taskbars show the strip: "all", "main", or one monitor's id (MonitorId), e.g. only monitor 3.
// With one monitor chosen, the primary strip is hidden; if that monitor is not connected, the primary
// strip is shown instead so the levels never disappear.
std::wstring g_choice = L"all";
bool g_primaryHidden = false;
HWND g_dpiBar;  // while a mirror is painted or placed, Px() uses its taskbar's DPI

const wchar_t* kClass = L"WirelessBatteryWidget";
const wchar_t* kBridgeClass = L"Windows.UI.Composition.DesktopWindowContentBridge";

// Ask MyFinder to render its own bar, excluding our separate popup. No desktop pixels, files or
// network are involved. Keep the potentially blocking PrintWindow call off our UI thread.
SRWLOCK g_finderLock = SRWLOCK_INIT;
HWND g_finderHost = nullptr, g_finderResultHost = nullptr;
RECT g_finderRect{};
int g_finderEdge = -1;
myfinder::Foreground g_finderForeground = myfinder::Foreground::Unknown;
ULONGLONG g_finderUpdated = 0;
HANDLE g_finderWake = nullptr;
bool FinderAboveStrip() {
    for (HWND window = GetWindow(g_wnd, GW_HWNDPREV); window; window = GetWindow(window, GW_HWNDPREV))
        if (window == g_taskbar) return true;
    return false;
}

HWINEVENTHOOK g_finderOrderHook = nullptr, g_finderForegroundHook = nullptr;
bool g_finderOrderQueued = false;

void CALLBACK FinderOrderEvent(HWINEVENTHOOK, DWORD, HWND, LONG, LONG, DWORD, DWORD) {
    if (!g_myFinder || !g_wnd || !g_taskbar || g_finderOrderQueued || !FinderAboveStrip()) return;
    g_finderOrderQueued = true;
    HWND above = GetWindow(g_taskbar, GW_HWNDPREV);
    const bool top = (GetWindowLongPtrW(g_taskbar, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    if (!above || ((GetWindowLongPtrW(above, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0) != top)
        above = top ? HWND_TOPMOST : HWND_TOP;
    SetWindowPos(g_wnd, above, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_NOSENDCHANGING);
    g_finderOrderQueued = false;
}

DWORD WINAPI FinderLayoutThread(LPVOID) {
    DWORD interval = 350;
    ULONGLONG activeUntil = 0;
    for (;;) {
        WaitForSingleObject(g_finderWake, interval);
        interval = 350;
        AcquireSRWLockShared(&g_finderLock);
        HWND host = g_finderHost;
        ReleaseSRWLockShared(&g_finderLock);
        if (!host || !IsWindow(host) || !IsWindowVisible(host)) continue;
        RECT rect{};
        if (!GetWindowRect(host, &rect)) continue;
        POINT cursor{};
        const auto now = GetTickCount64();
        if (GetCursorPos(&cursor) && PtInRect(&rect, cursor)) activeUntil = now + 1000;
        if (now < activeUntil) interval = 100;
        int w = rect.right - rect.left, h = rect.bottom - rect.top;
        if (w < 8 || w > 16384 || h < 4 || h > 256) continue;
        int edge = -1;
        auto foreground = myfinder::Foreground::Unknown;
        HDC screen = GetDC(nullptr), mem = CreateCompatibleDC(screen);
        BITMAPINFO info{};
        info.bmiHeader = { sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB };
        void* bits = nullptr;
        HBITMAP bitmap = mem ? CreateDIBSection(mem, &info, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
        if (bitmap && bits) {
            HGDIOBJ old = SelectObject(mem, bitmap);
            memset(bits, 0, (size_t)w * h * 4);
            if (PrintWindow(host, mem, 2 /* PW_RENDERFULLCONTENT */)) {
                GdiFlush();
                edge = myfinder::GroupLeft(static_cast<const std::uint32_t*>(bits), w, h, std::max(24, h * 2));
                foreground = myfinder::GlyphForeground(static_cast<const std::uint32_t*>(bits), w, h, edge);
            }
            SelectObject(mem, old);
        }
        if (bitmap) DeleteObject(bitmap);
        if (mem) DeleteDC(mem);
        if (screen) ReleaseDC(nullptr, screen);
        AcquireSRWLockExclusive(&g_finderLock);
        // A menu/transition can temporarily produce an empty or failed rendering.
        // Keep the last good layout until its existing 3.5-second freshness limit;
        // a failed sample must neither erase it immediately nor refresh its age.
        if (g_finderHost == host && edge >= 0) {
            g_finderResultHost = host;
            g_finderRect = rect;
            g_finderEdge = edge;
            if (foreground != myfinder::Foreground::Unknown) g_finderForeground = foreground;
            g_finderUpdated = GetTickCount64();
        }
        ReleaseSRWLockExclusive(&g_finderLock);
    }
}

void WatchFinder(HWND host) {
    AcquireSRWLockExclusive(&g_finderLock);
    bool changed = host != g_finderHost;
    g_finderHost = host;
    if (changed) {
        g_finderResultHost = nullptr;
        g_finderEdge = -1;
        g_finderForeground = myfinder::Foreground::Unknown;
        g_finderUpdated = 0;
    }
    ReleaseSRWLockExclusive(&g_finderLock);
    if (host && !g_finderWake) {
        g_finderWake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        HANDLE thread = g_finderWake ? CreateThread(nullptr, 0, FinderLayoutThread, nullptr, 0, nullptr) : nullptr;
        if (thread) CloseHandle(thread);
    }
    if (changed && g_finderWake) SetEvent(g_finderWake);
}

int FinderEdge(HWND host, const RECT& rect) {
    AcquireSRWLockShared(&g_finderLock);
    int edge = g_finderResultHost == host && EqualRect(&rect, &g_finderRect) &&
               (GetTickCount64() - g_finderUpdated < 3500 || IsWindowVisible(g_wnd)) ? g_finderEdge : -1;
    ReleaseSRWLockShared(&g_finderLock);
    return edge;
}
myfinder::Foreground FinderForeground(HWND host) {
    AcquireSRWLockShared(&g_finderLock);
    auto value = g_finderResultHost == host ? g_finderForeground : myfinder::Foreground::Unknown;
    ReleaseSRWLockShared(&g_finderLock);
    return value;
}

int Dpi() {
    RECT finderRect{};  // MyFinder: scale with the bar height (24 px at 100%)
    if (g_myFinder && g_taskbar && GetClientRect(g_taskbar, &finderRect) && finderRect.bottom > 0)
        return MulDiv(std::clamp((int)finderRect.bottom, 8, 128), 96, 24);
    HWND bar = g_dpiBar ? g_dpiBar : g_taskbar;
    UINT d = bar ? GetDpiForWindow(bar) : 0;
    return d ? (int)d : 96;
}
int Px(int v) { return MulDiv(v, Dpi(), 96); }

// Some taskbar customizations report tray geometry that places the strip off-screen (#2993).
// A plain clamp to x=0 is insufficient: the Start/task buttons may cover a child widget there.
// Preserve an earlier valid position; otherwise estimate the normal slot left of the tray.
constexpr int RecoverHorizontalWidgetX(int desired, int widgetWidth, int barWidth,
                                       int trayWidth, int lastGoodX, int gap) {
    const int rightmost = std::max(0, barWidth - widgetWidth);
    if (desired >= 0 && desired <= rightmost) return desired;  // don't touch healthy positioning
    if (lastGoodX >= 0 && lastGoodX <= rightmost) return lastGoodX;
    if (trayWidth > 0 && trayWidth < barWidth) {
        // With invalid tray coordinates, assume the tray is anchored to the taskbar's outer edge.
        return std::clamp(barWidth - trayWidth - widgetWidth - gap, 0, rightmost);
    }
    return std::clamp(desired, 0, rightmost);  // final fallback when tray metrics are unusable
}
static_assert(RecoverHorizontalWidgetX(-61, 59, 1707, 220, 1400, 2) == 1400); // keep valid position
static_assert(RecoverHorizontalWidgetX(-61, 59, 1707, 220, -1, 2) == 1426);   // fresh startup
static_assert(RecoverHorizontalWidgetX(1240, 80, 1707, 220, 900, 2) == 1240);// normal unchanged
static_assert(RecoverHorizontalWidgetX(1720, 80, 1707, 220, -1, 2) == 1405); // right overflow
static_assert(RecoverHorizontalWidgetX(-50, 120, 100, 0, -1, 2) == 0);        // too wide

// Windows 11, left / right taskbar, "Bottom" place: the taskbar's XAML content (task buttons and tray) lives
// in one child window that fills the bar. Making that window `reserve` pixels shorter moves all of its
// content up by as much and leaves the bottom of the bar free for the column, so nothing is covered.
// Explorer gives the window its full height back on its own layout passes, so Reposition() re-applies
// this; 0 restores it. Only a window we shortened ourselves is ever restored.
bool g_reserved;
// The freed strip shows the bare taskbar window, which is not the colour the taskbar's content is drawn
// in (acrylic, or whatever a taskbar theme sets), so the column would sit on a visible band. While the
// bottom place is used, the column is filled with the colour found just above it instead.
bool g_fill;
COLORREF g_fillColor;

// Reads the taskbar's colour from three points on the row just above `screenTop`. Fails when they differ
// (text or an icon is there, e.g. before the content has moved up), so a glyph's colour is never taken.
bool SampleBarColor(const RECT& bar, int screenTop, COLORREF& out) {
    HDC dc = GetDC(nullptr);
    int w = bar.right - bar.left, y = screenTop - Px(4);
    COLORREF c[3];
    for (int i = 0; i < 3; i++) c[i] = GetPixel(dc, bar.left + w * (i + 1) / 4, y);
    ReleaseDC(nullptr, dc);
    auto differs = [](COLORREF a, COLORREF b, int tol) {
        return abs(GetRValue(a) - GetRValue(b)) > tol || abs(GetGValue(a) - GetGValue(b)) > tol ||
               abs(GetBValue(a) - GetBValue(b)) > tol;
    };
    for (COLORREF v : c)
        if (v == CLR_INVALID || differs(v, c[1], 10)) return false;
    out = c[1];
    return true;
}

void ReserveBottom(int reserve) {
    HWND bridge = g_taskbar && IsWindow(g_taskbar) ? FindWindowExW(g_taskbar, nullptr, kBridgeClass, nullptr) : nullptr;
    if (!bridge || (!reserve && !g_reserved)) { g_reserved = false; return; }
    RECT client{}, br{};
    GetClientRect(g_taskbar, &client);
    GetWindowRect(bridge, &br);
    int want = client.bottom - reserve;
    if (want > 0 && br.bottom - br.top != want)
        SetWindowPos(bridge, nullptr, 0, 0, br.right - br.left, want, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    g_reserved = reserve > 0;
}

// Windows 11 puts the Widgets (weather) button right next to the tray when the taskbar is
// left-aligned (start-aligned on right-to-left Windows). It is XAML, so only UI Automation knows
// where it is. The element is looked up once per taskbar; its rectangle is re-read every few
// seconds because the weather text changes its width.
//
// UI Automation calls go to Explorer and wait for its UI thread, while our widget is a child window
// of the taskbar, so Explorer in turn waits for our UI thread whenever it lays out or sends input to
// the widget. Making those calls from our UI thread deadlocks both: Explorer is reported hung
// ("Cross-process", waiting on BatteryHub.exe) and restarted, again and again. So the lookup
// runs on its own thread, which owns no windows, and the UI thread only reads the last rectangle.
SRWLOCK g_wbLock = SRWLOCK_INIT;
RECT g_wbRect{};             // last Widgets button rectangle (screen), empty when unknown
HWND g_wbRectBar;            // taskbar g_wbRect was found in (guarded by g_wbLock)
HWND g_wbTaskbar;            // taskbar to search, null while there is no widget (guarded by g_wbLock)
HANDLE g_wbWake;             // auto-reset: wakes the lookup thread early

// Where a Windows 11 secondary taskbar's clock, widgets button and task buttons are. Its XAML has no child
// windows for them, so the same lookup thread reads them with UI Automation (the clock has AutomationId
// "SystemTrayIcon", widgets button "WidgetsButton", task buttons class "Taskbar.TaskListButtonAutomationPeer";
// found by PR #107).
// On a vertical (left / right) taskbar "left/right" below read as "top/bottom": positions run along the bar.
struct Span {
    HWND bar = nullptr;
    bool measured = false;   // UI Automation answered for this taskbar
    bool hasClock = false;   // the clock can be turned off on secondary taskbars
    int clockLeft = 0;       // screen x (y on a vertical bar)
    bool hasWidgets = false; // Widgets (weather) button on secondary taskbar
    RECT widgets{};          // bounding rectangle of WidgetsButton (screen coords)
    bool hasTasks = false;
    int tasksRight = 0;      // right (bottom) edge of the last task button before the clock (screen x / y)
    bool hasFirst = false;
    int firstLeft = 0;       // left edge of the leftmost Start or task button (screen x), for the far-left spot
    // Right-to-left taskbars (Arabic, Hebrew; from PR #2853): the clock sits at the left end, so the strip
    // goes right of it. clockRight is the clock area's right edge, rtlTasksLeft the left edge of the
    // nearest task button to its right (horizontal bars only).
    bool rtl = false;
    int clockRight = 0;
    bool hasRtlTasks = false;
    int rtlTasksLeft = 0;
    // Everything from Start to the last task button, along the bar (any direction), for ReadTaskbar().
    bool hasApps = false;
    int appsLo = 0, appsHi = 0;
};

bool IsVertical(const RECT& r) { return r.bottom - r.top > r.right - r.left; }
// Start and end of a rectangle along a taskbar's length: x for a horizontal bar, y for a vertical one.
int Lo(const RECT& r, bool vertical) { return vertical ? r.top : r.left; }
int Hi(const RECT& r, bool vertical) { return vertical ? r.bottom : r.right; }
std::vector<Span> g_spans;   // guarded by g_wbLock
bool g_wbMirrors;            // guarded by g_wbLock: measure secondary taskbars too
bool g_wbFarLeft;            // guarded by g_wbLock: measure the primary taskbar too (far-left spot)
std::vector<HWND> g_wbExtra; // guarded by g_wbLock: taskbars another strip sits on (widget::MeasureTaskbars)

IUIAutomationCondition* StringCondition(IUIAutomation* uia, PROPERTYID prop, const wchar_t* value) {
    VARIANT v;
    VariantInit(&v);
    v.vt = VT_BSTR;
    v.bstrVal = SysAllocString(value);
    IUIAutomationCondition* c = nullptr;
    if (v.bstrVal) uia->CreatePropertyCondition(prop, v, &c);
    VariantClear(&v);
    return c;
}

Span MeasureSpan(IUIAutomation* uia, HWND bar) {
    Span s;
    s.bar = bar;
    RECT br{};
    IUIAutomationElement* root = nullptr;
    if (!GetWindowRect(bar, &br) || FAILED(uia->ElementFromHandle(bar, &root)) || !root) return s;
    s.measured = true;
    s.rtl = (GetWindowLongW(bar, GWL_EXSTYLE) & WS_EX_LAYOUTRTL) != 0;
    bool v = IsVertical(br);
    auto inBar = [&](const RECT& r) {
        return Hi(r, v) > Lo(r, v) && Lo(r, v) >= Lo(br, v) && Hi(r, v) <= Hi(br, v);
    };
    if (IUIAutomationCondition* clock = StringCondition(uia, UIA_AutomationIdPropertyId, L"SystemTrayIcon")) {
        IUIAutomationElementArray* all = nullptr;
        int n = 0;
        if (SUCCEEDED(root->FindAll(TreeScope_Descendants, clock, &all)) && all && SUCCEEDED(all->get_Length(&n)))
            for (int i = 0; i < n; i++) {  // leftmost of the clock area's buttons
                IUIAutomationElement* el = nullptr;
                RECT r{};
                if (SUCCEEDED(all->GetElement(i, &el)) && el && SUCCEEDED(el->get_CurrentBoundingRectangle(&r)) && inBar(r)) {
                    if (!s.hasClock || Lo(r, v) < s.clockLeft) s.clockLeft = Lo(r, v);
                    if (!s.hasClock || r.right > s.clockRight) s.clockRight = r.right;
                    s.hasClock = true;
                }
                if (el) el->Release();
            }
        if (all) all->Release();
        clock->Release();
    }
    if (IUIAutomationCondition* wbCond = StringCondition(uia, UIA_AutomationIdPropertyId, L"WidgetsButton")) {
        IUIAutomationElement* wbEl = nullptr;
        RECT r{};
        if (SUCCEEDED(root->FindFirst(TreeScope_Descendants, wbCond, &wbEl)) && wbEl &&
            SUCCEEDED(wbEl->get_CurrentBoundingRectangle(&r)) && inBar(r)) {
            s.widgets = r;
            s.hasWidgets = true;
        }
        if (wbEl) wbEl->Release();
        wbCond->Release();
    }
    if (IUIAutomationCondition* task = StringCondition(uia, UIA_ClassNamePropertyId, L"Taskbar.TaskListButtonAutomationPeer")) {
        IUIAutomationElementArray* all = nullptr;
        int n = 0;
        if (SUCCEEDED(root->FindAll(TreeScope_Descendants, task, &all)) && all && SUCCEEDED(all->get_Length(&n)))
            for (int i = 0; i < n; i++) {
                IUIAutomationElement* el = nullptr;
                RECT r{};
                if (SUCCEEDED(all->GetElement(i, &el)) && el && SUCCEEDED(el->get_CurrentBoundingRectangle(&r)) && inBar(r)) {
                    if (!s.hasFirst || r.left < s.firstLeft) {
                        s.firstLeft = r.left;
                        s.hasFirst = true;
                    }
                    s.appsLo = s.hasApps ? std::min(s.appsLo, Lo(r, v)) : Lo(r, v);
                    s.appsHi = s.hasApps ? std::max(s.appsHi, Hi(r, v)) : Hi(r, v);
                    s.hasApps = true;
                    if ((!s.hasClock || Hi(r, v) <= s.clockLeft) && (!s.hasWidgets || Hi(r, v) <= Lo(s.widgets, v)) &&
                        (!s.hasTasks || Hi(r, v) > s.tasksRight)) {
                        s.tasksRight = Hi(r, v);
                        s.hasTasks = true;
                    }
                    if (s.rtl && !v && (!s.hasClock || r.left >= s.clockRight) &&
                        (!s.hasWidgets || r.left >= s.widgets.right) && (!s.hasRtlTasks || r.left < s.rtlTasksLeft)) {
                        s.rtlTasksLeft = r.left;
                        s.hasRtlTasks = true;
                    }
                }
                if (el) el->Release();
            }
        if (all) all->Release();
        task->Release();
    }
    if (IUIAutomationCondition* start = StringCondition(uia, UIA_AutomationIdPropertyId, L"StartButton")) {
        IUIAutomationElement* el = nullptr;
        RECT r{};
        if (SUCCEEDED(root->FindFirst(TreeScope_Descendants, start, &el)) && el &&
            SUCCEEDED(el->get_CurrentBoundingRectangle(&r)) && inBar(r)) {
            if (!s.hasFirst || r.left < s.firstLeft) {
                s.firstLeft = r.left;
                s.hasFirst = true;
            }
            s.appsLo = s.hasApps ? std::min(s.appsLo, Lo(r, v)) : Lo(r, v);
            s.appsHi = s.hasApps ? std::max(s.appsHi, Hi(r, v)) : Hi(r, v);
            s.hasApps = true;
        }
        if (el) el->Release();
        start->Release();
    }
    root->Release();
    return s;
}

bool IsXamlTaskbar(HWND bar) {
    return FindWindowExW(bar, nullptr, L"Windows.UI.Composition.DesktopWindowContentBridge", nullptr) != nullptr;
}

// A left / right Windows 11 taskbar: the screen-y range its XAML buttons (Start, search, task buttons)
// take above the notification area. The task list is centred and grows towards the tray, and being XAML
// it cannot be shortened like Windows 10's ReBarWindow32, so the column has to step out of its way.
struct Column {
    HWND bar = nullptr;
    bool measured = false;  // UI Automation answered for this taskbar
    bool any = false;       // at least one button found
    int top = 0, bottom = 0;
};
Column g_column;  // guarded by g_wbLock

bool IsVerticalBar(HWND bar) {
    RECT r{};
    return GetWindowRect(bar, &r) && r.bottom - r.top > r.right - r.left;
}

Column MeasureColumn(IUIAutomation* uia, HWND bar) {
    Column c;
    c.bar = bar;
    RECT br{}, tr{};
    HWND tray = FindWindowExW(bar, nullptr, L"TrayNotifyWnd", nullptr);
    IUIAutomationElement* root = nullptr;
    if (!tray || !GetWindowRect(tray, &tr) || !GetWindowRect(bar, &br)) return c;
    if (FAILED(uia->ElementFromHandle(bar, &root)) || !root) return c;
    // XAML elements have no window of their own; this leaves out our strip and the taskbar's legacy
    // child windows (ReBarWindow32 and friends still exist on Windows 11, with stale rectangles).
    VARIANT none;
    VariantInit(&none);
    none.vt = VT_I4;
    none.lVal = 0;
    IUIAutomationCondition* xaml = nullptr;
    IUIAutomationCacheRequest* req = nullptr;
    IUIAutomationElementArray* all = nullptr;
    int n = 0;
    // One cross-process call for all rectangles.
    if (SUCCEEDED(uia->CreatePropertyCondition(UIA_NativeWindowHandlePropertyId, none, &xaml)) && xaml &&
        SUCCEEDED(uia->CreateCacheRequest(&req)) && req &&
        SUCCEEDED(req->AddProperty(UIA_BoundingRectanglePropertyId)) &&
        SUCCEEDED(root->FindAllBuildCache(TreeScope_Descendants, xaml, req, &all)) && all &&
        SUCCEEDED(all->get_Length(&n))) {
        c.measured = true;
        for (int i = 0; i < n; i++) {
            IUIAutomationElement* el = nullptr;
            RECT r{};
            // Elements reaching below the tray's top are the tray icons and the frame around everything.
            if (SUCCEEDED(all->GetElement(i, &el)) && el && SUCCEEDED(el->get_CachedBoundingRectangle(&r)) &&
                r.bottom > r.top && r.right > r.left && r.left >= br.left && r.right <= br.right && r.top >= br.top && r.bottom <= tr.top) {
                c.top = c.any ? std::min(c.top, (int)r.top) : (int)r.top;
                c.bottom = c.any ? std::max(c.bottom, (int)r.bottom) : (int)r.bottom;
                c.any = true;
            }
            if (el) el->Release();
        }
    }
    if (all) all->Release();
    if (req) req->Release();
    if (xaml) xaml->Release();
    root->Release();
    return c;
}

DWORD WINAPI WidgetsButtonThread(LPVOID) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IUIAutomation* uia = nullptr;
    IUIAutomationElement* btn = nullptr;
    HWND btnBar = nullptr;
    bool column = false;  // vertical XAML taskbar: its task buttons come and go, so look more often
    bool extra = false;   // another strip (Now Playing) wants taskbars measured
    for (;;) {
        // No widget (tray-icon mode) and nothing else to measure: sleep until there is.
        DWORD wait = btnBar ? (column ? 1500 : 5000) : INFINITE;
        if (extra) wait = std::min<DWORD>(wait, 2000);  // its spot depends on task buttons that come and go
        WaitForSingleObject(g_wbWake, wait);
        AcquireSRWLockShared(&g_wbLock);
        HWND bar = g_wbTaskbar;
        ReleaseSRWLockShared(&g_wbLock);
        if (btn && bar != btnBar) { btn->Release(); btn = nullptr; }
        btnBar = bar;
        RECT r{};
        AcquireSRWLockShared(&g_wbLock);
        std::vector<HWND> extraBars = g_wbExtra;
        ReleaseSRWLockShared(&g_wbLock);
        extra = !extraBars.empty();
        if (!uia && extra)
            CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation), (void**)&uia);
        if (bar && IsWindow(bar)) {
            if (!uia)
                CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation), (void**)&uia);
            if (uia && !btn) {
                IUIAutomationElement* root = nullptr;
                IUIAutomationCondition* cond = nullptr;
                VARIANT id;
                VariantInit(&id);
                id.vt = VT_BSTR;
                id.bstrVal = SysAllocString(L"WidgetsButton");
                if (SUCCEEDED(uia->ElementFromHandle(bar, &root)) && root &&
                    SUCCEEDED(uia->CreatePropertyCondition(UIA_AutomationIdPropertyId, id, &cond)) && cond)
                    root->FindFirst(TreeScope_Descendants, cond, &btn);
                VariantClear(&id);
                if (cond) cond->Release();
                if (root) root->Release();
            }
            if (btn && FAILED(btn->get_CurrentBoundingRectangle(&r))) {
                btn->Release();  // stale (Widgets turned off, Explorer restarted): look it up again next time
                btn = nullptr;
                r = {};
            }
        }
        AcquireSRWLockShared(&g_wbLock);
        bool mirrors = g_wbMirrors, farLeft = g_wbFarLeft;
        ReleaseSRWLockShared(&g_wbLock);
        std::vector<Span> spans;
        if (bar && farLeft && uia && IsWindow(bar) && IsXamlTaskbar(bar)) spans.push_back(MeasureSpan(uia, bar));
        if (bar && mirrors && uia)
            for (HWND t = FindWindowExW(nullptr, nullptr, L"Shell_SecondaryTrayWnd", nullptr); t;
                 t = FindWindowExW(nullptr, t, L"Shell_SecondaryTrayWnd", nullptr))
                if (IsXamlTaskbar(t)) spans.push_back(MeasureSpan(uia, t));  // Windows 10 bars have real child windows
        for (HWND t : extraBars)
            if (uia && IsWindow(t) && IsXamlTaskbar(t) &&
                std::none_of(spans.begin(), spans.end(), [t](const Span& s) { return s.bar == t; }))
                spans.push_back(MeasureSpan(uia, t));
        Column col;
        column = bar && uia && IsWindow(bar) && IsVerticalBar(bar) && IsXamlTaskbar(bar);
        if (column) col = MeasureColumn(uia, bar);
        AcquireSRWLockExclusive(&g_wbLock);
        g_column = col;
        if (bar && g_wbTaskbar == bar) {  // drop a result for a taskbar we no longer sit on
            g_wbRect = r;
            g_wbRectBar = bar;
        }
        g_spans = std::move(spans);
        ReleaseSRWLockExclusive(&g_wbLock);
    }
}

// Points the lookup thread at `taskbar` (null to idle it), starting the thread on first use.
// The last rectangle is kept for its taskbar, so switching from tray-icon back to taskbar mode on the
// same taskbar steps past the Widgets button straight away instead of after the next lookup.
void StartLookupThread() {
    if (g_wbWake) return;
    g_wbWake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE t = g_wbWake ? CreateThread(nullptr, 0, WidgetsButtonThread, nullptr, 0, nullptr) : nullptr;
    if (t) CloseHandle(t);
}

void WatchWidgetsButton(HWND taskbar) {
    AcquireSRWLockExclusive(&g_wbLock);
    g_wbTaskbar = taskbar;
    ReleaseSRWLockExclusive(&g_wbLock);
    StartLookupThread();
    if (g_wbWake) SetEvent(g_wbWake);
}

// Never blocks: returns what the lookup thread last found on the current taskbar.
RECT WidgetsButtonRect() {
    AcquireSRWLockShared(&g_wbLock);
    RECT r = g_wbRectBar && g_wbRectBar == g_wbTaskbar ? g_wbRect : RECT{};
    ReleaseSRWLockShared(&g_wbLock);
    return r;
}

// Screen x for a strip `width` wide at the left end of a Windows 11 taskbar, right of the Widgets button
// when that sits there (centred taskbar). False while the taskbar is not measured yet, or when the Start or
// task buttons reach into the spot (left-aligned taskbar, many open windows): the strip then stays next to
// the clock rather than cover a button.
bool FarLeftX(HWND bar, int width, int& x) {
    RECT br{};
    if (width <= 0 || !GetWindowRect(bar, &br)) return false;
    bool ok = false;
    AcquireSRWLockShared(&g_wbLock);
    for (const auto& s : g_spans)
        if (s.bar == bar && s.measured && g_afterApps) {
            // Next to the icons: right after the last task button (or Start), clear of the Widgets button and clock.
            if (!s.hasTasks && !s.hasFirst) continue;
            x = (s.hasTasks ? s.tasksRight : s.firstLeft) + Px(4);
            int limit = s.hasClock ? s.clockLeft : (int)br.right;
            if (s.hasWidgets && s.widgets.left >= x) limit = std::min(limit, (int)s.widgets.left);
            ok = x + width + Px(4) <= limit;
        } else if (s.bar == bar && s.measured && s.hasFirst && g_beforeApps) {
            // Right next to the taskbar apps (PR #760): just left of Start, or left of the Widgets button
            // when that sits between the free space and Start. Needs room between the bar's edge and them.
            int edge = s.firstLeft;
            if (s.hasWidgets && s.widgets.right <= s.firstLeft && s.widgets.right + Px(4) >= s.firstLeft - width - Px(4))
                edge = s.widgets.left;
            x = edge - width - Px(4);
            ok = x >= br.left + Px(4);
        } else if (s.bar == bar && s.measured && s.hasFirst) {
            x = br.left + Px(4);
            if (s.hasWidgets && s.widgets.left < x + width + Px(4) && s.widgets.right > x) x = s.widgets.right + Px(4);
            ok = x + width + Px(4) <= s.firstLeft;
            if (!ok && s.hasTasks) {
                // No room before Start (left-aligned taskbar, from PR #2519): take the first free spot from the
                // left instead, right after the task buttons, as long as it stays clear of the Widgets button
                // and the clock. Only when that does not fit either does the strip go back next to the clock.
                x = s.tasksRight + Px(4);
                int limit = s.hasClock ? s.clockLeft : (int)br.right;
                if (s.hasWidgets && s.widgets.left >= x) limit = std::min(limit, (int)s.widgets.left);
                ok = x + width + Px(4) <= limit;
            }
        }
    ReleaseSRWLockShared(&g_wbLock);
    return ok;
}

wchar_t Glyph(DeviceKind k, bool bluetooth) {
    switch (k) {
        case DeviceKind::Headset:  return 0xE7F6;  // Headphone
        case DeviceKind::Mouse:    return 0xE962;  // Mouse
        case DeviceKind::Keyboard: return 0xE765;  // KeyboardClassic
        case DeviceKind::Gamepad:  return 0xE7FC;  // Game
        case DeviceKind::Phone:    return 0xE8EA;  // CellPhone
        case DeviceKind::Microphone: return 0xE720;  // Microphone
        case DeviceKind::Speaker:  return 0xE7F5;  // Speakers
        default:                   return bluetooth ? 0xE702 : 0xE772;  // Bluetooth / Devices
    }
}
constexpr int kLowBuds = 15;                 // an earbud at or below this is drawn red
wchar_t ItemGlyph(const WidgetItem& it) { return it.glyph ? it.glyph : Glyph(it.kind, it.bluetooth); }

constexpr wchar_t kBolt = 0xE945;            // LightningBolt
constexpr wchar_t kCheck = 0xE73E;           // CheckMark, in place of the bolt once fully charged
constexpr wchar_t kWifi = 0xE701;            // Wifi: device on a 2.4 GHz receiver (PR #2277)
constexpr wchar_t kBluetoothMark = 0xE702;   // Bluetooth: connection mark of a Bluetooth device
constexpr wchar_t kUsbMark = 0xE88E;         // USB: connection mark of a device on its cable
constexpr wchar_t kBatteryUnknown = 0xE996;  // shown when there is nothing to display

// Creates a font, falling back when the preferred face is not installed (GDI would silently substitute).
HFONT MakeFont(int px, int weight, const wchar_t* face, const wchar_t* fallback, int fallbackPx = 0) {
    for (const wchar_t* f : { face, fallback }) {
        int h_px = (f == fallback && fallbackPx > 0) ? fallbackPx : px;
        HFONT h = CreateFontW(-h_px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              CLEARTYPE_QUALITY, DEFAULT_PITCH, f);
        HDC dc = CreateCompatibleDC(nullptr);
        HGDIOBJ o = SelectObject(dc, h);
        wchar_t got[LF_FACESIZE] = {};
        GetTextFaceW(dc, LF_FACESIZE, got);
        SelectObject(dc, o);
        DeleteDC(dc);
        if (!_wcsicmp(got, f) || f == fallback) return h;
        DeleteObject(h);
    }
    return nullptr;
}

// Grayscale coverage mask of a string, cropped to its ink bounds.
struct Mask {
    int w = 0, h = 0;
    std::vector<BYTE> a;
};

Mask RenderMask(const std::wstring& s, HFONT font, bool darkOnLight) {
    Mask m;
    HDC dc = CreateCompatibleDC(nullptr);
    HGDIOBJ of = SelectObject(dc, font);
    SIZE sz;
    GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &sz);
    int W = sz.cx + 8, H = sz.cy + 8;
    BITMAPINFO bi{};
    bi.bmiHeader = { sizeof(BITMAPINFOHEADER), W, -H, 1, 32, BI_RGB };
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ ob = SelectObject(dc, bmp);
    memset(bits, darkOnLight ? 0xFF : 0x00, (size_t)W * H * 4);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, darkOnLight ? RGB(0, 0, 0) : RGB(255, 255, 255));
    TextOutW(dc, 4, 4, s.c_str(), (int)s.size());
    GdiFlush();
    auto* p = static_cast<DWORD*>(bits);
    auto cover = [&](DWORD v) -> BYTE {
        int c = (int)((v & 0xFF) + ((v >> 8) & 0xFF) + ((v >> 16) & 0xFF)) / 3;
        return (BYTE)(darkOnLight ? 255 - c : c);
    };
    int x0 = W, y0 = H, x1 = -1, y1 = -1;
    for (int y = 0; y < H; y++)
        for (int x = 0; x < W; x++)
            if (cover(p[y * W + x])) { x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y); }
    if (x1 >= 0) {
        m.w = x1 - x0 + 1;
        m.h = y1 - y0 + 1;
        m.a.resize((size_t)m.w * m.h);
        for (int y = 0; y < m.h; y++)
            for (int x = 0; x < m.w; x++) m.a[y * m.w + x] = cover(p[(y0 + y) * W + x0 + x]);
    }
    SelectObject(dc, ob);
    SelectObject(dc, of);
    DeleteObject(bmp);
    DeleteDC(dc);
    return m;
}

struct Rgb { int r, g, b; };

// The taskbar's colour while "Show accent colour on Start and taskbar" is on (false when it is off): the
// shade Windows keeps for Start and the taskbar, so the hover card and tooltip can match the bar like the
// notification area's flyouts do. Read on use, so it follows the setting without a restart.
bool TaskbarAccent(Rgb& c) {
    DWORD v = 0, sz = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"ColorPrevalence", RRF_RT_REG_DWORD, nullptr, &v, &sz) != ERROR_SUCCESS || !v)
        return false;
    const wchar_t* accent = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent";
    sz = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, accent, L"StartColorMenu", RRF_RT_REG_DWORD, nullptr, &v, &sz) == ERROR_SUCCESS) {
        c = { GetRValue(v), GetGValue(v), GetBValue(v) };  // stored as 0xAABBGGRR
        return true;
    }
    BYTE pal[32]{};
    sz = sizeof(pal);
    if (RegGetValueW(HKEY_CURRENT_USER, accent, L"AccentPalette", RRF_RT_REG_BINARY, nullptr, pal, &sz) == ERROR_SUCCESS && sz >= 20) {
        c = { pal[16], pal[17], pal[18] };  // the first dark shade of the accent
        return true;
    }
    return false;
}
bool IsBright(Rgb c) { return 0.2126 * c.r + 0.7152 * c.g + 0.0722 * c.b > 150; }
Rgb Mix(Rgb a, Rgb b, int pctB) {
    return { a.r + (b.r - a.r) * pctB / 100, a.g + (b.g - a.g) * pctB / 100, a.b + (b.b - a.b) * pctB / 100 };
}

struct Canvas {
    int w, h;
    std::vector<DWORD> px;  // premultiplied BGRA
    Canvas(int w_, int h_) : w(w_), h(h_), px((size_t)w_ * h_, 0) {}
    void Blend(int x, int y, Rgb c, int a) {  // source-over, a = 0..255
        if (x < 0 || y < 0 || x >= w || y >= h || a <= 0) return;
        DWORD d = px[y * w + x];
        int inv = 255 - a;
        int da = d >> 24, dr = (d >> 16) & 255, dg = (d >> 8) & 255, db = d & 255;
        int oa = a + da * inv / 255;
        int orr = c.r * a / 255 + dr * inv / 255;
        int og = c.g * a / 255 + dg * inv / 255;
        int ob = c.b * a / 255 + db * inv / 255;
        px[y * w + x] = ((DWORD)oa << 24) | ((DWORD)orr << 16) | ((DWORD)og << 8) | (DWORD)ob;
    }
    // rowsFrom / rowsTo: only those rows of the mask (the charging fill animation draws part of an icon).
    void Draw(const Mask& m, int x, int y, Rgb c, int alpha, int rowsTo = -1, int rowsFrom = 0) {
        if (rowsTo < 0 || rowsTo > m.h) rowsTo = m.h;
        for (int j = std::max(0, rowsFrom); j < rowsTo; j++)
            for (int i = 0; i < m.w; i++) Blend(x + i, y + j, c, m.a[j * m.w + i] * alpha / 255);
    }
};

// Soft glow around a glyph, like a lit RGB device: the coverage mask padded by r pixels, box-blurred
// twice and brightened so a thin icon outline still gives a visible glow.
Mask Halo(const Mask& m, int r) {
    Mask g;
    g.w = m.w + 2 * r;
    g.h = m.h + 2 * r;
    std::vector<int> a((size_t)g.w * g.h, 0), tmp(a.size(), 0);
    for (int y = 0; y < m.h; y++)
        for (int x = 0; x < m.w; x++) a[(y + r) * g.w + x + r] = m.a[y * m.w + x];
    int n = 2 * r + 1;
    for (int pass = 0; pass < 2; pass++) {
        for (int y = 0; y < g.h; y++)
            for (int x = 0; x < g.w; x++) {
                int s = 0;
                for (int k = -r; k <= r; k++) if (x + k >= 0 && x + k < g.w) s += a[y * g.w + x + k];
                tmp[y * g.w + x] = s / n;
            }
        for (int y = 0; y < g.h; y++)
            for (int x = 0; x < g.w; x++) {
                int s = 0;
                for (int k = -r; k <= r; k++) if (y + k >= 0 && y + k < g.h) s += tmp[(y + k) * g.w + x];
                a[y * g.w + x] = s / n;
            }
    }
    g.a.resize(a.size());
    for (size_t i = 0; i < a.size(); i++) g.a[i] = (BYTE)std::min(255, a[i] * 3);
    return g;
}

// A device's own icon as a mask (its alpha) plus its colours; false when it has none or the file cannot be read.
bool ImagePiece(const WidgetItem& it, int size, Mask& m, std::vector<DWORD>& rgba) {
    if (it.iconFile.empty() || !icon_image::Load(it.iconFile, size, rgba)) return false;
    m.w = m.h = size;
    m.a.resize(rgba.size());
    for (size_t i = 0; i < rgba.size(); i++) m.a[i] = (BYTE)(rgba[i] >> 24);
    return true;
}

// One drawn piece of the strip. Normal pieces follow each other from left to right. A piece with an
// `anchor` (index of an earlier piece) is a caption: drawn over that piece, `bx`/`by` from its top-left
// corner, and taking no room of its own. Every level gets a thin bar under it; branded devices add a glow
// behind the glyph.
struct Piece {
    Mask m;
    Rgb color;
    int alpha;
    int gapAfter;
    int anchor = -1;
    int bx = 0, by = 0;
    int barPct = -1;  // >= 0: thin level bar under the text
    Rgb barColor{};
    Mask halo;        // glow drawn behind the glyph (branded devices)
    int haloR = 0, haloAlpha = 0;
    int px = INT_MIN, py = 0;  // fixed top-left position (stacked and vertical layouts); INT_MIN = flow left to right
    bool charging = false;  // animated fill (PR #2463)
    std::vector<DWORD> rgba;  // a device's own icon: its pixels (0xAARRGGBB, straight alpha); `m` holds their alpha
    int item = -1;    // index in g_items of the device this piece belongs to (finds the device under the mouse)
};

// Coverage masks for a ring of diameter d (PR #110) in a w x h mask, centred in it: the full circle (track)
// and the arc that starts at 12 o'clock and runs clockwise over `fraction` of it. 3x3 supersampled for smooth
// edges. A mask one pixel larger than d puts the centre on a half pixel, to match an icon of odd size.
void RingMasks(int w, int h, int d, double stroke, double fraction, Mask& track, Mask& arc) {
    const double kTwoPi = 6.283185307179586;
    track.w = arc.w = w;
    track.h = arc.h = h;
    track.a.assign((size_t)w * h, 0);
    arc.a.assign((size_t)w * h, 0);
    double R = d / 2.0, inner = R - stroke, cx = w / 2.0, cy = h / 2.0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            int t = 0, a = 0;
            for (int sy = 0; sy < 3; sy++)
                for (int sx = 0; sx < 3; sx++) {
                    double px = x + (sx + 0.5) / 3 - cx, py = y + (sy + 0.5) / 3 - cy;
                    double r = std::sqrt(px * px + py * py);
                    if (r > R || r < inner) continue;
                    t++;
                    double ang = std::atan2(px, -py);
                    if (ang < 0) ang += kTwoPi;
                    if (ang <= fraction * kTwoPi) a++;
                }
            track.a[(size_t)y * w + x] = (BYTE)(t * 255 / 9);
            arc.a[(size_t)y * w + x] = (BYTE)(a * 255 / 9);
        }
}

// Earbud and charging case icons for the strip, drawn from SVG path data (24 x 24 view box) taken from
// SVG Repo (svgrepo.com, "airpod" icons). Only absolute / relative M L H V C Z are needed.
struct SvgPath { const char* d; bool evenOdd; };
const SvgPath kBudIcon[] = {
    { "M8.44868 7.31623C8.62333 6.79228 8.34017 6.22596 7.81623 6.05132C7.29228 5.87667 6.72596 6.15983 6.55132 6.68377"
      "C6.15834 7.86271 6.15834 9.13729 6.55132 10.3162C6.72596 10.8402 7.29228 11.1233 7.81623 10.9487"
      "C8.34017 10.774 8.62333 10.2077 8.44868 9.68377C8.19255 8.91537 8.19255 8.08463 8.44868 7.31623Z", false },
    { "M10 1.41364C5.60944 1.41364 3.00002 4.67876 3 8.12657L3 8.81363C3 9.63731 3.22822 10.7535 3.47829 11.7668"
      "C3.71454 12.7241 3.99547 13.6851 4.20017 14.3853L4.25179 14.562C4.68481 16.0458 6.04757 19.6526 6.57233 20.9428"
      "C7.13504 22.3264 8.68364 22.974 10.0764 22.6314C11.751 22.2194 12.7892 20.4893 12.1281 18.8413"
      "C11.763 17.9311 11.0079 15.923 10.4863 14.4234C10.6197 14.4288 10.7539 14.4315 10.8889 14.4315"
      "C12.8588 14.4315 14.6852 13.8569 16.0882 12.8768C16.9121 13.4987 18.0733 13.6591 19.0991 13.0816L20.3443 12.3806"
      "C21.3671 11.8048 22 10.7223 22 9.54854V6.38784C22 5.21412 21.3671 4.13158 20.3443 3.55578L19.0991 2.85473"
      "C17.9528 2.20942 16.6373 2.48556 15.8124 3.29744C14.1944 2.15558 12.087 1.41364 10 1.41364Z"
      "M17 8.95455C17 8.95305 17 8.95159 17 8.95017L17 5.24832C17.002 4.67619 17.6188 4.31654 18.1179 4.59754"
      "L19.3632 5.29859C19.7566 5.52005 20 5.93641 20 6.38784V9.54854C20 9.99997 19.7566 10.4163 19.3632 10.6378"
      "L18.1179 11.3388C17.618 11.6203 17 11.259 17 10.6853V8.95455Z"
      "M15 5.2458V5.18677C13.6675 4.12647 11.7976 3.41364 10 3.41364C6.78133 3.41364 5.00001 5.71479 5 8.12657"
      "L5 8.81364C5 9.36719 5.16871 10.2692 5.42004 11.2876C5.64555 12.2015 5.91498 13.1233 6.12083 13.8275"
      "L6.1717 14.0016C6.57441 15.3816 7.90433 18.9092 8.42496 20.1894C8.56712 20.5389 9.04512 20.8255 9.59859 20.6893"
      "C10.2206 20.5363 10.4326 19.9865 10.2719 19.5859C9.76838 18.3308 8.50607 14.9498 8.11549 13.6114"
      "C7.88932 12.8363 8.57289 12.1248 9.33928 12.2791C9.83188 12.3782 10.3512 12.4315 10.8889 12.4315"
      "C12.4237 12.4315 13.7983 11.9982 14.8293 11.3145L14.8341 11.2846C14.87 11.0547 14.9015 10.7407 14.9272 10.4018"
      "C14.9782 9.72944 14.9996 9.05775 15 8.95302V5.25109C15 5.24933 15 5.24756 15 5.2458Z", true },
};
const SvgPath kCaseIcon[] = {
    { "M15.1199 22.75H8.87988C4.84988 22.75 2.43988 21.96 1.99988 17.91C1.91988 17.33 1.87988 16.64 1.87988 15.75V8.25"
      "C1.87988 7.39 1.91988 6.68 1.99988 6.08C2.45988 2.02 4.76988 1.25 8.88988 1.25H15.1399"
      "C19.2599 1.25 21.5799 2.02 22.0199 6.1C22.1199 6.77 22.1399 7.53 22.1399 8.25V15.75"
      "C22.1399 16.62 22.0999 17.31 22.0199 17.93C21.5599 21.98 19.2399 22.75 15.1199 22.75Z"
      "M8.87988 2.75C4.62988 2.75 3.76988 3.67 3.47988 6.26C3.39988 6.81 3.36988 7.46 3.36988 8.25V15.75"
      "C3.36988 16.57 3.40988 17.19 3.47988 17.72C3.76988 20.33 4.61988 21.25 8.87988 21.25H15.1199"
      "C19.3699 21.25 20.2299 20.33 20.5199 17.75C20.5899 17.2 20.6299 16.55 20.6299 15.75V8.25"
      "C20.6299 7.59 20.6199 6.89 20.5299 6.29C20.2399 3.67 19.3899 2.75 15.1299 2.75H8.87988Z", false },
    { "M21.2299 9.67001H17.1299C16.7199 9.67001 16.3799 9.33001 16.3799 8.92001C16.3799 8.51001 16.7199 8.17001 17.1299 8.17001"
      "H21.2299C21.6399 8.17001 21.9799 8.51001 21.9799 8.92001C21.9799 9.33001 21.6399 9.67001 21.2299 9.67001Z", false },
    { "M6.87002 9.67001H2.77002C2.36002 9.67001 2.02002 9.33001 2.02002 8.92001C2.02002 8.51001 2.36002 8.17001 2.77002 8.17001"
      "H6.87002C7.28002 8.17001 7.62002 8.51001 7.62002 8.92001C7.62002 9.33001 7.28002 9.67001 6.87002 9.67001Z", false },
    { "M15.0801 11.72H8.92012C8.17012 11.72 7.45012 11.42 6.93012 10.88C6.41012 10.38 6.12012 9.67 6.12012 8.92"
      "C6.12012 7.38 7.38012 6.12 8.92012 6.12H15.0701C15.8201 6.12 16.5401 6.43 17.0601 6.96"
      "C17.5801 7.47 17.8801 8.17 17.8801 8.92C17.8801 10.46 16.6201 11.72 15.0801 11.72Z"
      "M8.92012 7.62C8.20012 7.62 7.62012 8.2 7.62012 8.92C7.62012 9.27 7.75012 9.58999 7.99012 9.81999"
      "C8.24012 10.08 8.57012 10.22 8.92012 10.22H15.0801C15.8001 10.22 16.3801 9.64 16.3801 8.92"
      "C16.3801 8.58 16.2401 8.26 16.0001 8.02C15.7501 7.76 15.4201 7.62 15.0701 7.62H8.92012Z", false },
};

struct Edge { double x0, y0, x1, y1; };

// Flattens SVG path data into straight edges (curves split into 16 segments).
std::vector<Edge> FlattenSvg(const char* d) {
    std::vector<Edge> e;
    double x = 0, y = 0, sx = 0, sy = 0;
    char cmd = 0;
    const char* p = d;
    auto num = [&](double& v) {
        while (*p == ' ' || *p == ',') p++;
        char* end = nullptr;
        v = strtod(p, &end);
        bool ok = end != p;
        p = end;
        return ok;
    };
    auto line = [&](double nx, double ny) { e.push_back({ x, y, nx, ny }); x = nx; y = ny; };
    for (;;) {
        while (*p == ' ' || *p == ',') p++;
        if (!*p) break;
        if (isalpha((unsigned char)*p)) cmd = *p++;
        bool rel = islower((unsigned char)cmd) != 0;
        double ox = rel ? x : 0, oy = rel ? y : 0;
        double a[6];
        switch (toupper((unsigned char)cmd)) {
            case 'M':
                if (!num(a[0]) || !num(a[1])) return e;
                x = sx = ox + a[0]; y = sy = oy + a[1];
                cmd = rel ? 'l' : 'L';  // further pairs are lines
                break;
            case 'L':
                if (!num(a[0]) || !num(a[1])) return e;
                line(ox + a[0], oy + a[1]);
                break;
            case 'H':
                if (!num(a[0])) return e;
                line(ox + a[0], y);
                break;
            case 'V':
                if (!num(a[0])) return e;
                line(x, oy + a[0]);
                break;
            case 'C': {
                for (double& v : a) if (!num(v)) return e;
                double x0 = x, y0 = y;
                for (int i = 1; i <= 16; i++) {
                    double t = i / 16.0, u = 1 - t;
                    double bx = u * u * u * x0 + 3 * u * u * t * (ox + a[0]) + 3 * u * t * t * (ox + a[2]) + t * t * t * (ox + a[4]);
                    double by = u * u * u * y0 + 3 * u * u * t * (oy + a[1]) + 3 * u * t * t * (oy + a[3]) + t * t * t * (oy + a[5]);
                    line(bx, by);
                }
                break;
            }
            case 'Z':
                line(sx, sy);
                break;
            default:
                return e;
        }
    }
    return e;
}

// Coverage mask of an icon made of SVG paths in a 24 x 24 view box, `size` pixels square before it is
// cropped to its ink. `mirror` flips it left to right (the other earbud). 4x4 supersampled.
Mask SvgMask(const SvgPath* paths, size_t count, int size, bool mirror) {
    std::vector<std::pair<std::vector<Edge>, bool>> shapes;
    for (size_t i = 0; i < count; i++) shapes.push_back({ FlattenSvg(paths[i].d), paths[i].evenOdd });
    double scale = size / 24.0;
    std::vector<BYTE> full((size_t)size * size, 0);
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++) {
            int c = 0;
            for (int sy = 0; sy < 4; sy++)
                for (int sxi = 0; sxi < 4; sxi++) {
                    double px = (x + (sxi + 0.5) / 4) / scale, py = (y + (sy + 0.5) / 4) / scale;
                    if (mirror) px = 24 - px;
                    bool in = false;
                    for (const auto& sh : shapes) {
                        int wind = 0;
                        for (const Edge& g : sh.first) {
                            if ((g.y0 <= py) == (g.y1 <= py)) continue;
                            double ix = g.x0 + (py - g.y0) * (g.x1 - g.x0) / (g.y1 - g.y0);
                            if (ix > px) wind += g.y1 > g.y0 ? 1 : -1;
                        }
                        if (sh.second ? (wind & 1) : wind != 0) { in = true; break; }
                    }
                    if (in) c++;
                }
            full[(size_t)y * size + x] = (BYTE)(c * 255 / 16);
        }
    Mask m;
    int x0 = size, y0 = size, x1 = -1, y1 = -1;
    for (int y = 0; y < size; y++)
        for (int x = 0; x < size; x++)
            if (full[(size_t)y * size + x]) { x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y); }
    if (x1 < 0) return m;
    m.w = x1 - x0 + 1;
    m.h = y1 - y0 + 1;
    m.a.resize((size_t)m.w * m.h);
    for (int y = 0; y < m.h; y++)
        for (int x = 0; x < m.w; x++) m.a[(size_t)y * m.w + x] = full[(size_t)(y0 + y) * size + x0 + x];
    return m;
}

// The left earbud is drawn as in the SVG (ear tip pointing right); the right one is its mirror image.
Mask EarbudMask(int h, bool right) { return SvgMask(kBudIcon, std::size(kBudIcon), h, right); }
Mask CaseMask(int h) { return SvgMask(kCaseIcon, std::size(kCaseIcon), h, false); }

// Three arrangements of the same pieces:
//  * normal: "[icon] 30%  [icon] 93%" in one row (unchanged default)
//  * stacked (menu option, from PR #525): each device's icon above its percentage, to save width;
//    used only when the taskbar is tall enough, otherwise the normal row
//  * vertical (left / right taskbar, from PR #321): one device per row block, stacked top to bottom
// `width` and `height` return the strip's size; in the vertical layout the width is the bar's.
std::wstring MonitorId(HWND bar);

// `monitor`: the id of the monitor whose taskbar is drawn; devices hidden on it are left out (empty: none are).
std::vector<Piece> Layout(int barW, int barH, int& width, int& height, const std::wstring& monitor) {
    Rgb fg = g_light ? Rgb{ 0, 0, 0 } : Rgb{ 255, 255, 255 };
    Rgb red = g_light ? Rgb{ 196, 30, 40 } : Rgb{ 255, 90, 90 };
    Rgb charge = g_light ? Rgb{ 0, 120, 212 } : Rgb{ 96, 205, 255 };
    Rgb full = g_light ? Rgb{ 16, 124, 16 } : Rgb{ 108, 203, 95 };  // Windows "success" green
    HFONT icons = MakeFont(Px(16), FW_NORMAL, L"Segoe Fluent Icons", L"Segoe MDL2 Assets");
    HFONT bolt = MakeFont(Px(11), FW_NORMAL, L"Segoe Fluent Icons", L"Segoe MDL2 Assets");
    HFONT text = MakeFont(Px(13), FW_NORMAL, L"Segoe UI Variable Text", L"Segoe UI", Px(12));
    HFONT caption = MakeFont(std::max(8, Px(7)), FW_SEMIBOLD, L"Segoe UI Variable Text", L"Segoe UI");  // never under 8 px
    // Ring style (PR #110) is drawn in the normal one-row layout only; stacked and vertical keep the text.
    const bool ring = (g_style == widget::Style::Ring || g_autoRing) && barH <= barW;
    HFONT ringIcons = ring ? MakeFont(Px(14), FW_NORMAL, L"Segoe Fluent Icons", L"Segoe MDL2 Assets") : nullptr;  // ~60% of the space inside the ring

    std::vector<Piece> out;
    struct Slot { int icon, label, bolt; };  // indices of one device's pieces
    std::vector<Slot> slots;
    if (g_items.empty()) out.push_back({ RenderMask(std::wstring(1, kBatteryUnknown), icons, g_light), fg, 110, 0 });
    auto hiddenHere = [&](size_t i) {
        const auto& h = g_items[i].hiddenOn;
        return !monitor.empty() && std::find(h.begin(), h.end(), monitor) != h.end();
    };
    size_t lastShown = g_items.size();  // the last device drawn on this taskbar (no gap after it)
    for (size_t i = 0; i < g_items.size(); i++)
        if (!hiddenHere(i)) lastShown = i;
    for (size_t i = 0; i < g_items.size(); i++) {
        if (hiddenHere(i)) continue;  // chosen not to be shown on this monitor's taskbar
        const auto& it = g_items[i];
        int a = it.dim ? 120 : 255;
        // The device's own colour (chosen in its menu), else its brand colour (only set while brand colours
        // are on), else the plain foreground.
        bool branded = it.accent != Accent::None || it.color >= 0;
        BrandColor bc = AccentColor(it.accent, g_light);
        Rgb accent = it.color >= 0 ? Rgb{ (BYTE)(it.color >> 16), (BYTE)(it.color >> 8), (BYTE)it.color } : Rgb{ bc.r, bc.g, bc.b };
        if (ring) {
            // The arc is the charge: red when low, blue while charging, else the brand color (if any); the
            // faint full circle is the track. The device glyph keeps the brand color, so the brand still shows.
            int d = Px(28);
            d += d & 1;
            Piece glyph{ RenderMask(std::wstring(1, ItemGlyph(it)), ringIcons, g_light), it.alert ? red : branded ? accent : fg, a, 0 };
            bool image = ImagePiece(it, Px(16), glyph.m, glyph.rgba);
            // Brand colours keep their glow here too; a device's own colour only glows when that is chosen for it.
            if ((it.glow || (it.accent != Accent::None && it.color < 0)) && !image && !it.dim) {
                glyph.haloR = Px(2);
                glyph.halo = Halo(glyph.m, glyph.haloR);
                glyph.haloAlpha = g_light ? 60 : 140;
            }
            // The icon is placed in whole pixels: where its size and the ring's differ by an odd number, the
            // ring's mask grows by one so its centre moves half a pixel and the icon sits exactly in the middle.
            int rw = d + ((d - glyph.m.w) & 1), rh = d + ((d - glyph.m.h) & 1);
            Mask track, arc;
            RingMasks(rw, rh, d, std::max(2.0, d / 13.0), it.percent >= 0 ? it.percent / 100.0 : 0.0, track, arc);
            int base = (int)out.size();
            out.push_back({ std::move(track), fg, a * (g_light ? 45 : 60) / 255, i < lastShown ? Px(8) : 0 });
            Piece arcPiece{ std::move(arc), it.charging ? charge : it.low || it.alert ? red : branded ? accent : fg, a, 0 };
            arcPiece.anchor = base;
            out.push_back(std::move(arcPiece));
            glyph.anchor = base;
            glyph.bx = (rw - glyph.m.w) / 2;
            glyph.by = (rh - glyph.m.h) / 2;
            out.push_back(std::move(glyph));
            for (size_t k = (size_t)base; k < out.size(); k++) out[k].item = (int)i;  // the hover card finds it
            continue;
        }
        Rgb tc = it.low || it.alert ? red : fg;
        bool mark = it.charging || it.full;  // bolt while charging, green check mark once full
        int linkKind = it.link ? it.link : it.wirelessLink ? 1 : 0;
        bool link = !mark && g_connectionIcons && linkKind > 0;  // connection mark otherwise (opt-in)
        size_t glyph = out.size();
        const size_t first = glyph;  // every piece of this device, for the hover card
        slots.push_back({ (int)glyph, (int)glyph + 1, mark || link ? (int)glyph + 2 : -1 });
        const bool buds = it.budLeft >= 0 || it.budRight >= 0;
        // Earbuds in the one-row layout: "[left bud] 80  [right bud] 75", each level next to its own bud.
        const bool budRow = buds && g_style != widget::Style::CompactPercent && g_style != widget::Style::CompactBar && barH <= barW;
        const int budH = Px(19);
        if (budRow && it.budLeft >= 0 && it.budRight >= 0) {
            Piece lb{ EarbudMask(budH, false), branded ? accent : fg, a, Px(4) };
            out.push_back(std::move(lb));
            Rgb lc = !it.charging && it.budLeft <= kLowBuds ? red : fg;
            out.push_back({ RenderMask(std::to_wstring(it.budLeft) + (g_showPercentSign ? L"%" : L""), text, g_light), lc, a, Px(8) });
            glyph = out.size();  // the right bud's pieces carry the bolt and caption below
            slots.back() = { (int)glyph, (int)glyph + 1, mark || link ? (int)glyph + 2 : -1 };
        }
        Piece icon{ buds ? EarbudMask(budH, budRow && it.budRight >= 0)
                         : RenderMask(std::wstring(1, ItemGlyph(it)), icons, g_light),
                    it.alert ? red : branded ? accent : fg, a, budRow ? Px(4) : Px(5) };
        bool image = !buds && ImagePiece(it, Px(18), icon.m, icon.rgba);
        // Brand colours come with their glow; a device's own colour only glows when that is chosen for it.
        bool glow = it.glow || (it.accent != Accent::None && it.color < 0 && !image);
        if (glow && !it.dim) {
            icon.haloR = Px(3);
            icon.halo = Halo(icon.m, icon.haloR);
            icon.haloAlpha = g_light ? 60 : 140;
        }
        icon.charging = g_animateCharging && it.charging && !it.full && !image;
        out.push_back(std::move(icon));
        std::wstring t = !it.text.empty() ? it.text : it.percent >= 0 ? std::to_wstring(it.percent) + (g_showPercentSign ? L"%" : L"") : L"?";
        if (budRow) {
            int v = it.budRight >= 0 ? it.budRight : it.budLeft;
            t = std::to_wstring(v) + (g_showPercentSign ? L"%" : L"");
            tc = !it.charging && v <= kLowBuds ? red : fg;
        } else if (buds && it.text.empty() && it.budLeft >= 0 && it.budRight >= 0) {
            t = std::to_wstring(it.budLeft) + L" · " + std::to_wstring(it.budRight);  // stacked / vertical: "80 · 75"
        }
        Piece label{ RenderMask(t, text, g_light), tc, a, mark || link ? Px(2) : 0 };
        if (g_style == widget::Style::CompactBar && it.percent >= 0 && !budRow) {
            // Bar only: no number, just room for the bar as wide as the icon (its height adds nothing).
            label.m = Mask{};
            label.m.w = out[glyph].m.w;
        }
        if (it.percent >= 0 && g_style != widget::Style::CompactPercent && !budRow) {  // compact with the number: no bar
            label.barPct = it.percent;
            // Blue while charging, red when low; otherwise the brand color, or the percentage's own color.
            label.barColor = it.charging && !it.full ? charge : it.low ? red : branded ? accent : tc;
        }
        if (budRow && it.budCase >= 0) {
            label.gapAfter = Px(8);
            out.push_back(std::move(label));
            out.push_back({ CaseMask(Px(18)), branded ? accent : fg, a, Px(4) });
            out.push_back({ RenderMask(std::to_wstring(it.budCase) + (g_showPercentSign ? L"%" : L""), text, g_light), fg, a,
                            mark || link ? Px(2) : 0 });
        } else {
            out.push_back(std::move(label));
        }
        if (mark) out.push_back({ RenderMask(std::wstring(1, it.full ? kCheck : kBolt), bolt, g_light), it.full ? full : charge, a, 0 });
        else if (link) {
            wchar_t m = linkKind == 2 ? kBluetoothMark : linkKind == 3 ? kUsbMark : kWifi;
            out.push_back({ RenderMask(std::wstring(1, m), bolt, g_light), fg, a * 160 / 255, 0 });
        }
        out.back().gapAfter = i < lastShown ? Px(14) : 0;
        if (!it.label.empty()) {  // tiny caption in the bottom-right corner of the icon
            Piece c{ RenderMask(it.label, caption, g_light), fg, a, 0 };
            c.anchor = (int)glyph;
            c.bx = out[glyph].m.w - c.m.w + Px(3);
            c.by = out[glyph].m.h - c.m.h + Px(3);
            out.push_back(c);
        }
        for (size_t k = first; k < out.size(); k++) out[k].item = (int)i;
    }
    DeleteObject(icons);
    DeleteObject(bolt);
    DeleteObject(text);
    DeleteObject(caption);
    if (ringIcons) DeleteObject(ringIcons);

    height = barH;
    const int rowGap = Px(2);
    const int barRoom = Px(3) + std::max(2, Px(2));  // space for the level bar under the text
    int iconH = 0, textH = 0;
    bool hasBar = false;
    for (const Slot& s : slots) {
        iconH = std::max(iconH, out[s.icon].m.h);
        textH = std::max(textH, out[s.label].m.h);
        hasBar |= out[s.label].barPct >= 0;
    }
    bool vertical = barH > barW;  // per bar: a secondary taskbar can be docked differently from the main one
    const int stackedBarRoom = hasBar ? barRoom : 0;
    const int stackedPadding = Px(2);  // Minimum space above and below the stack (small: fits 40 px taskbars).
    bool compact = g_style == widget::Style::CompactPercent || g_style == widget::Style::CompactBar;
    bool stacked = !vertical && compact && !slots.empty() &&
                   barH >= iconH + rowGap + textH + stackedBarRoom + 2 * stackedPadding;
    if (vertical) {
        // One block per device, centred in the bar's width: icon, then the percentage (and bolt) under it.
        // Spaced like the notification area's own icons, so the column reads as part of it.
        width = barW;
        const int pad = Px(10), blockGap = Px(12), iconGap = Px(3);
        int y = pad;
        if (slots.empty()) {
            // No devices yet (startup, or the last one disconnected): only the placeholder icon. Without this
            // branch the row layout below would keep height = barH, and on a left / right taskbar barH is the
            // whole screen height, so the strip covered the entire taskbar.
            Piece& ic = out[0];
            ic.px = (barW - ic.m.w) / 2;
            ic.py = y;
            height = y + ic.m.h + pad;
            return out;
        }
        for (const Slot& s : slots) {
            Piece& ic = out[s.icon];
            Piece& lb = out[s.label];
            int boltW = s.bolt >= 0 ? Px(2) + out[s.bolt].m.w : 0;
            ic.px = (barW - ic.m.w) / 2;
            ic.py = y;
            y += ic.m.h + iconGap;
            lb.px = (barW - lb.m.w - boltW) / 2;
            lb.py = y;
            if (s.bolt >= 0) {
                out[s.bolt].px = lb.px + lb.m.w + Px(2);
                out[s.bolt].py = y + (lb.m.h - out[s.bolt].m.h) / 2;
            }
            y += lb.m.h + (lb.barPct >= 0 ? barRoom : 0) + blockGap;
        }
        height = y - blockGap + pad;
        return out;
    }
    if (stacked) {
        // Icon on top (bolt to its right), percentage centred under it; the pair centred in the bar's height.
        int top = (barH - (iconH + rowGap + textH + stackedBarRoom)) / 2;
        int x = Px(8);
        for (const Slot& s : slots) {
            Piece& ic = out[s.icon];
            Piece& lb = out[s.label];
            int boltW = s.bolt >= 0 ? Px(2) + out[s.bolt].m.w : 0;
            int slotW = std::max(ic.m.w + boltW, lb.m.w);
            ic.px = x + (slotW - ic.m.w - boltW) / 2;
            ic.py = top + (iconH - ic.m.h) / 2;
            if (s.bolt >= 0) {
                out[s.bolt].px = ic.px + ic.m.w + Px(2);
                out[s.bolt].py = top + (iconH - out[s.bolt].m.h) / 2;
            }
            lb.px = x + (slotW - lb.m.w) / 2;
            lb.py = top + iconH + rowGap;
            x += slotW + Px(10);
        }
        width = x - Px(10) + Px(8);
        return out;
    }
    width = Px(8) * 2;
    for (auto& p : out)
        if (p.anchor < 0) width += p.m.w + p.gapAfter;
    return out;
}

// Each device's area in a strip (client coordinates), from the last paint: the primary strip's, and each
// mirror keeps its own. Neighbouring areas meet halfway between devices, so there is no dead gap.
std::vector<RECT> g_itemRects;

// Draws the strip for one window: the primary one or a mirror on a secondary taskbar.
// Returns true only when the layered surface was updated with a valid non-empty size.
bool PaintStrip(HWND wnd, HWND taskbar, bool hover, SIZE& size, std::vector<RECT>& itemRects) {
    if (!wnd || !taskbar || !IsWindow(wnd) || !IsWindow(taskbar)) return false;
    RECT bar{};
    if (!GetClientRect(taskbar, &bar)) return false;
    int W = 0, H = 0;
    bool perMonitor = false;  // the monitor id is only looked up when some device is hidden on some monitor
    for (const auto& it : g_items) perMonitor |= !it.hiddenOn.empty();
    auto pieces = Layout(bar.right - bar.left, bar.bottom - bar.top, W, H, perMonitor ? MonitorId(taskbar) : std::wstring());
    if (W <= 0 || H <= 0) return false;
    Canvas cv(W, H);

    // Nearly transparent background so the whole strip receives mouse input,
    // plus a rounded hover highlight like the system tray icons have.
    DWORD clear = 0x01000000;
    if (wnd == g_wnd && g_fill)  // bottom place on a vertical taskbar: continue the taskbar's colour
        clear = 0xFF000000 | ((DWORD)GetRValue(g_fillColor) << 16) | ((DWORD)GetGValue(g_fillColor) << 8) |
                GetBValue(g_fillColor);
    // MyFinder needs alpha 0: even nearly transparent fills cause blur flashes there; the composited
    // window still takes clicks on transparent pixels.
    if (g_myFinder && wnd == g_wnd) clear = 0;
    for (auto& p : cv.px) p = clear;
    auto roundRect = [&](int inset, int r, Rgb c, int a) {
        for (int y = inset; y < H - inset; y++)
            for (int x = 0; x < W; x++) {
                int dx = x < r ? r - x : (x >= W - r ? x - (W - r - 1) : 0);
                int dy = y < inset + r ? inset + r - y : (y >= H - inset - r ? y - (H - inset - r - 1) : 0);
                if (dx * dx + dy * dy <= r * r) cv.Blend(x, y, c, a);
            }
    };
    // Optional plate in the taskbar's own colours: keeps the text readable when a taskbar theme
    // (e.g. Windhawk's Taskbar Styler) makes the bar transparent over the wallpaper.
    Rgb barColor = g_light ? Rgb{ 243, 243, 243 } : Rgb{ 32, 32, 32 };
    if (g_background && !g_myFinder) roundRect(Px(4), Px(6), barColor, 240);
    if (hover && !g_myFinder) roundRect(Px(4), Px(4), g_light ? Rgb{ 0, 0, 0 } : Rgb{ 255, 255, 255 }, g_light ? 20 : 26);

    int x = Px(8);
    Rgb track = g_light ? Rgb{ 0, 0, 0 } : Rgb{ 255, 255, 255 };
    // "Height on the taskbar": the content moves up or down inside the full-height strip (horizontal bars only).
    const bool verticalBar = bar.bottom - bar.top > bar.right - bar.left;
    const int shift = verticalBar ? 0 : std::clamp(Px(g_heightOffset), -H / 3, H / 3);
    std::vector<int> xs(pieces.size()), ys(pieces.size());
    for (size_t i = 0; i < pieces.size(); i++) {
        const Piece& p = pieces[i];
        if (p.anchor < 0) {
            bool fixed = p.px != INT_MIN;  // stacked / vertical layout: Layout() placed it
            xs[i] = fixed ? p.px : x;
            ys[i] = (fixed ? p.py : (H - p.m.h) / 2) + shift;
            if (p.haloR) cv.Draw(p.halo, xs[i] - p.haloR, ys[i] - p.haloR, p.color, p.haloAlpha * p.alpha / 255);
            if (p.barPct >= 0) {
                // The bar spans the text's width, like Synapse's battery bar; in the row layout text and bar
                // are centred together.
                int bh = std::max(2, Px(2)), gap = Px(3);
                if (!fixed) ys[i] = (H - (p.m.h + gap + bh)) / 2 + shift;
                int by = ys[i] + p.m.h + gap;
                int fill = std::max(p.barPct > 0 ? 1 : 0, (p.barPct * p.m.w + 50) / 100);
                for (int yy = by; yy < by + bh; yy++)
                    for (int xx = 0; xx < p.m.w; xx++)
                        cv.Blend(xs[i] + xx, yy, xx < fill ? p.barColor : track, xx < fill ? p.alpha : 45 * p.alpha / 255);
            }
            if (!fixed) x += p.m.w + p.gapAfter;
        } else if (p.haloR) {  // ring style's icon inside its ring, with the brand glow
            xs[i] = xs[p.anchor] + p.bx;
            ys[i] = ys[p.anchor] + p.by;
            cv.Draw(p.halo, xs[i] - p.haloR, ys[i] - p.haloR, p.color, p.haloAlpha * p.alpha / 255);
        } else {  // caption: one-pixel outline in the taskbar's colour so it reads over the icon's lines
            xs[i] = xs[p.anchor] + p.bx;
            ys[i] = ys[p.anchor] + p.by;
            for (int oy = -1; oy <= 1; oy++)
                for (int ox = -1; ox <= 1; ox++)
                    if (ox || oy) cv.Draw(p.m, xs[i] + ox, ys[i] + oy, barColor, 255);
        }
        if (p.charging) {
            // Green fills the icon bottom to top, then drains from the bottom: a 2.4 s loop that ignores the
            // level (the percentage and bar show that). The empty part stays in the normal colour, a bit dimmer.
            Rgb green = g_light ? Rgb{ 0, 160, 40 } : Rgb{ 30, 230, 80 };
            double t = (GetTickCount64() % 2400) / 2400.0;
            int head = t < 0.5 ? (int)(p.m.h * t * 2) : p.m.h;
            int tail = t < 0.5 ? 0 : (int)(p.m.h * (t - 0.5) * 2);
            cv.Draw(p.m, xs[i], ys[i], p.color, p.alpha * 80 / 100);
            cv.Draw(p.m, xs[i], ys[i], green, p.alpha, p.m.h - tail, p.m.h - head);
        } else if (!p.rgba.empty()) {  // a device's own icon, in its own colours
            for (int yy = 0; yy < p.m.h; yy++)
                for (int xx = 0; xx < p.m.w; xx++) {
                    DWORD c = p.rgba[(size_t)yy * p.m.w + xx];
                    if (c >> 24) cv.Blend(xs[i] + xx, ys[i] + yy, Rgb{ (BYTE)(c >> 16), (BYTE)(c >> 8), (BYTE)c }, (int)(c >> 24) * p.alpha / 255);
                }
        } else {
            cv.Draw(p.m, xs[i], ys[i], p.color, p.alpha);
        }
    }

    // Where each device sits, for the hover card: the span of its pieces, widened to meet its neighbours.
    itemRects.assign(g_items.size(), RECT{ INT_MAX, INT_MAX, INT_MIN, INT_MIN });
    for (size_t i = 0; i < pieces.size(); i++) {
        int k = pieces[i].item;
        if (k < 0 || k >= (int)itemRects.size()) continue;
        RECT& r = itemRects[k];
        r.left = std::min(r.left, (LONG)xs[i]);
        r.top = std::min(r.top, (LONG)ys[i]);
        r.right = std::max(r.right, (LONG)(xs[i] + pieces[i].m.w));
        r.bottom = std::max(r.bottom, (LONG)(ys[i] + pieces[i].m.h));
    }
    // Devices not drawn on this taskbar (hidden on its monitor) have an empty area and are skipped here.
    int prev = -1;
    for (size_t k = 0; k < itemRects.size(); k++) {
        RECT& r = itemRects[k];
        if (r.left > r.right) { r = RECT{}; continue; }
        if (g_vertical) {  // devices one under the other: full width, split the height
            r.left = 0;
            r.right = W;
            r.top = prev < 0 ? 0 : (itemRects[prev].bottom + r.top) / 2;
        } else {
            r.top = 0;
            r.bottom = H;
            r.left = prev < 0 ? 0 : (itemRects[prev].right + r.left) / 2;
        }
        prev = (int)k;
    }
    int next = -1;
    for (size_t k = itemRects.size(); k-- > 0;) {
        if (IsRectEmpty(&itemRects[k])) continue;
        if (next >= 0) {
            if (g_vertical) itemRects[k].bottom = itemRects[next].top;
            else itemRects[k].right = itemRects[next].left;
        }
        next = (int)k;
    }
    int lastArea = -1;
    for (size_t k = 0; k < itemRects.size(); k++)
        if (!IsRectEmpty(&itemRects[k])) lastArea = (int)k;
    if (lastArea >= 0) {
        if (g_vertical) itemRects[lastArea].bottom = H;
        else itemRects[lastArea].right = W;
    }

    if (g_myFinder && wnd == g_wnd) {
        if (!g_compositionReady) return false;
        if (!g_composition.Paint(cv.px.data(), W, H, W * 4)) {
            g_compositionReady = g_composition.Initialize(g_wnd) && g_composition.Paint(cv.px.data(), W, H, W * 4);
            if (!g_compositionReady) {
                ShowWindow(g_wnd, SW_HIDE);
                return false;
            }
        }
        size = { W, H };
        g_lastW = -1;
        return true;
    }
    HDC screen = GetDC(nullptr);
    if (!screen) return false;
    HDC mem = CreateCompatibleDC(screen);
    if (!mem) {
        ReleaseDC(nullptr, screen);
        return false;
    }
    BITMAPINFO bi{};
    bi.bmiHeader = { sizeof(BITMAPINFOHEADER), W, -H, 1, 32, BI_RGB };
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        if (bmp) DeleteObject(bmp);
        DeleteDC(mem);
        ReleaseDC(nullptr, screen);
        return false;
    }
    memcpy(bits, cv.px.data(), (size_t)W * H * 4);
    HGDIOBJ ob = SelectObject(mem, bmp);
    SIZE sz{ W, H };
    POINT src{ 0, 0 };
    BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    bool updated = UpdateLayeredWindow(wnd, screen, nullptr, &sz, mem, &src, 0, &bf, ULW_ALPHA) != FALSE;
    if (updated) size = { W, H };
    SelectObject(mem, ob);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return updated;
}

void Paint() {
    if (!g_wnd) return;
    RECT client{};
    g_painted = PaintStrip(g_wnd, g_taskbar, g_hover, g_size, g_itemRects);
    if (g_painted && !g_autoRing) g_fullWidth = g_size.cx;
    if (g_painted && GetClientRect(g_taskbar, &client)) {
        g_paintedBarClient = { client.right - client.left, client.bottom - client.top };
    } else {
        g_size = {};
        g_paintedBarClient = {};
    }
    g_lastW = -1;  // force a re-position with the new size
}

void PaintMirror(Mirror& m) {
    g_dpiBar = m.bar;
    m.dpi = Dpi();
    m.painted = PaintStrip(m.wnd, m.bar, m.hover, m.size, m.itemRects);
    if (!m.painted) m.size = {};
    g_dpiBar = nullptr;
    m.lastLeft = INT_MIN;  // force a re-position with the new size
}

void HideMirror(Mirror& m) {
    if (m.lastLeft != INT_MIN || IsWindowVisible(m.wnd)) ShowWindow(m.wnd, SW_HIDE);
    m.lastLeft = INT_MIN;
}

// The window's own visible flag (IsWindowVisible() is also false while the taskbar itself is hidden).
bool Shown(HWND w) { return (GetWindowLongW(w, GWL_STYLE) & WS_VISIBLE) != 0; }

bool IsDisplayFusionTaskbar(HWND w);

// Where a strip `size` big goes on `bar` while it has a dragged spot (WidgetAlong), in screen coordinates: as near
// to that spot as it fits without covering the tray, the taskbar apps or another widget. False with no dragged spot,
// or when nothing fits (the strip then goes where the menu's placement puts it). The saved spot is the strip's edge
// towards the nearer end of the bar, so it stays put when devices come and go and the strip changes length; a
// centre (just dropped, or saved by an older version) is turned into that edge here, where the strip's size is known.
bool DraggedRect(HWND bar, SIZE size, RECT& out) {
    if (LoadAlong() < 0 || size.cx <= 0 || size.cy <= 0) return false;
    strip_place::Taskbar t;
    // Not measured yet (the clock, or Windows 11's task buttons): wait rather than cover them.
    if (!widget::ReadBar(bar, t, false) || !t.hasTray || (IsXamlTaskbar(bar) && !t.hasApps)) return false;
    const int barThick = t.vertical ? t.bar.right - t.bar.left : t.bar.bottom - t.bar.top;
    const int length = t.vertical ? size.cy : size.cx, thick = std::min<int>(barThick, t.vertical ? size.cx : size.cy);
    const UINT dpi = GetDpiForWindow(bar);
    strip_place::Rect r;
    if (!strip_place::PlaceNear(t, strip_place::AnchoredCentre(t, g_alongAnchor, g_along, length), length, thick,
                                MulDiv(2, dpi ? (int)dpi : 96, 96), r))
        return false;
    if (g_alongAnchor == strip_place::kAnchorCentre) {
        int anchor = 0, fraction = 0;
        strip_place::AnchorFor(t, r, anchor, fraction);
        SaveAlong(fraction, anchor);
    }
    out = RECT{ r.left, r.top, r.right, r.bottom };
    return true;
}

// Client position for a strip placed at screen rectangle `r` on `bar`: on a right-to-left bar client x runs from the
// right edge; across the bar the strip fills a horizontal bar's height and is centred in a vertical bar's width.
POINT DraggedClientPos(HWND bar, const RECT& r, SIZE size, bool vertical) {
    const bool rtl = !vertical && (GetWindowLongW(bar, GWL_EXSTYLE) & WS_EX_LAYOUTRTL) != 0;
    POINT p{ rtl ? r.right : r.left, r.top };
    ScreenToClient(bar, &p);
    RECT client{};
    GetClientRect(bar, &client);
    if (vertical) return POINT{ (LONG)std::max<LONG>(0, (client.right - size.cx) / 2), p.y };
    return POINT{ p.x, 0 };
}

// Places a mirror left of its taskbar's clock (and left of the Widgets button if present), or hides it
// when that spot is unknown or taken by task buttons: never guess and cover something.
// On a vertical (left / right) taskbar the same happens along the bar's length: the mirror sits above
// the clock, centred in the bar's width, like the primary strip does.
void PositionMirror(Mirror& m) {
    RECT bar{};
    if (!GetWindowRect(m.bar, &bar)) { HideMirror(m); return; }
    bool v = IsVertical(bar);
    const bool rtl = (GetWindowLongW(m.bar, GWL_EXSTYLE) & WS_EX_LAYOUTRTL) != 0;
    if (rtl && v) { HideMirror(m); return; }  // a vertical right-to-left bar is not handled
    g_dpiBar = m.bar;
    // The strip's cross-bar size equals the bar's; a mismatch means the bar was resized or re-docked.
    if (!m.painted || Dpi() != m.dpi || m.size.cx <= 0 ||
        (v ? m.size.cx != bar.right - bar.left : m.size.cy != bar.bottom - bar.top)) {
        PaintMirror(m);
        g_dpiBar = m.bar;
    }
    if (!m.painted || m.size.cx <= 0 || m.size.cy <= 0) {
        g_dpiBar = nullptr;
        HideMirror(m);
        return;
    }
    RECT dragged{};
    if (DraggedRect(m.bar, m.size, dragged)) {  // dropped there with the mouse
        g_dpiBar = nullptr;
        POINT p = DraggedClientPos(m.bar, dragged, m.size, v);
        int along = v ? p.y : p.x;
        bool covered = widget::CoveredByOthers(m.wnd);
        if (!covered && Shown(m.wnd) && along == m.lastLeft) return;
        m.lastLeft = along;
        SetWindowPos(m.wnd, HWND_TOP, p.x, p.y, m.size.cx, m.size.cy, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        return;
    }
    int length = v ? m.size.cy : m.size.cx;  // the strip's size along the bar
    int right = 0, minLeft = Lo(bar, v);      // read "right"/"left" as "bottom"/"top" on a vertical bar
    bool known = false;
    if (rtl) {
        // Right-to-left (PR #2853): the notification area is at the left end; sit just right of it (or of the
        // Widgets button there), and only while the task buttons leave room. Mirrors the left-to-right rules.
        int edge = 0, limit = bar.right;
        HWND rtray = FindWindowExW(m.bar, nullptr, L"TrayNotifyWnd", nullptr);
        RECT rt{};
        if (rtray && IsWindowVisible(rtray) && GetWindowRect(rtray, &rt) && rt.right > rt.left && rt.left >= bar.left &&
            rt.right < bar.right && rt.bottom > bar.top && rt.top < bar.bottom) {
            edge = rt.right;
            known = true;
        } else if (!IsXamlTaskbar(m.bar)) {
            HWND clock = FindWindowExW(m.bar, nullptr, L"ClockButton", nullptr);
            RECT cr{};
            edge = clock && IsWindowVisible(clock) && GetWindowRect(clock, &cr) ? cr.right : bar.left + Px(8);
            for (const wchar_t* cls : { L"ShellFeedsTaskbarViewWindow", L"DynamicContent2" }) {
                HWND feeds = FindWindowExW(m.bar, nullptr, cls, nullptr);
                RECT fr{};
                if (feeds && IsWindowVisible(feeds) && GetWindowRect(feeds, &fr) && fr.right > edge && fr.right > fr.left)
                    edge = fr.right;
            }
            known = true;
        } else {
            AcquireSRWLockShared(&g_wbLock);
            for (const auto& s : g_spans)
                if (s.bar == m.bar && s.measured && s.rtl) {
                    edge = s.hasClock ? s.clockRight : bar.left + Px(8);
                    if (s.hasWidgets && s.widgets.right > edge && s.widgets.left < edge + length + Px(2))
                        edge = s.widgets.right;
                    if (s.hasRtlTasks) limit = s.rtlTasksLeft - Px(4);
                    known = true;
                }
            ReleaseSRWLockShared(&g_wbLock);
        }
        DWORD off = 0, osz = sizeof(off);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\WirelessBattery", L"TaskbarOffset", RRF_RT_REG_DWORD, nullptr, &off,
                         &osz) == ERROR_SUCCESS)
            edge += Px((int)off);
        int left = edge + Px(2);
        g_dpiBar = nullptr;
        if (!known || length <= 0 || left + length > limit) { HideMirror(m); return; }
        // In a WS_EX_LAYOUTRTL parent, client x runs from the right edge: convert the strip's screen RIGHT edge.
        POINT p{ left + length, bar.top };
        ScreenToClient(m.bar, &p);
        int along = p.x;
        bool covered = widget::CoveredByOthers(m.wnd);
        if (!covered && Shown(m.wnd) && along == m.lastLeft) return;
        m.lastLeft = along;
        SetWindowPos(m.wnd, HWND_TOP, p.x, 0, m.size.cx, m.size.cy, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        return;
    }
    // StartAllBack can put a full notification area on each secondary taskbar.
    // Use its left edge, as on the primary taskbar, to clear all of the tray icons.
    HWND tray = FindWindowExW(m.bar, nullptr, L"TrayNotifyWnd", nullptr);
    RECT tr{};
    if (tray && IsWindowVisible(tray) && GetWindowRect(tray, &tr) &&
        Lo(tr, v) > Lo(bar, v) && Hi(tr, v) <= Hi(bar, v) && Hi(tr, v) > Lo(tr, v) &&
        Hi(tr, !v) > Lo(bar, !v) && Lo(tr, !v) < Hi(bar, !v)) {
        right = Lo(tr, v);
        known = true;
    } else if (IsDisplayFusionTaskbar(m.bar)) {
        // DisplayFusion draws its buttons and clock itself (no child windows to measure): stay clear of the
        // clock and "show desktop" area at the end of the bar (the SecondaryTaskbarOffset value fine-tunes it).
        right = Hi(bar, v) - Px(v ? 72 : 96);
        known = true;
    } else if (!IsXamlTaskbar(m.bar)) {  // Windows 10: the clock is a real child window (absent when it is turned off)
        HWND clock = FindWindowExW(m.bar, nullptr, L"ClockButton", nullptr);
        RECT cr{};
        right = clock && IsWindowVisible(clock) && GetWindowRect(clock, &cr) ? Lo(cr, v) : Hi(bar, v) - Px(8);
        for (const wchar_t* cls : { L"ShellFeedsTaskbarViewWindow", L"DynamicContent2" }) {
            HWND feeds = FindWindowExW(m.bar, nullptr, cls, nullptr);
            RECT fr{};
            if (feeds && IsWindowVisible(feeds) && GetWindowRect(feeds, &fr) && Lo(fr, v) < right && Hi(fr, v) > Lo(fr, v))
                right = Lo(fr, v);
        }
        known = true;
    } else {
        AcquireSRWLockShared(&g_wbLock);
        for (const auto& s : g_spans)
            if (s.bar == m.bar && s.measured) {
                right = s.hasClock ? s.clockLeft : Hi(bar, v) - Px(8);
                if (s.hasWidgets && Lo(s.widgets, v) < right && Hi(s.widgets, v) > right - length - Px(2))
                    right = Lo(s.widgets, v);
                if (s.hasTasks) minLeft = s.tasksRight + Px(4);
                known = true;
            }
        ReleaseSRWLockShared(&g_wbLock);
    }
    DWORD offset = 0, sz = sizeof(offset);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\WirelessBattery", L"TaskbarOffset", RRF_RT_REG_DWORD, nullptr, &offset, &sz) ==
        ERROR_SUCCESS)
        right -= Px((int)offset);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\WirelessBattery", L"SecondaryTaskbarOffset", RRF_RT_REG_DWORD, nullptr, &offset, &sz) ==
        ERROR_SUCCESS)
        right -= Px((int)offset);
    int left = right - length - Px(2), farX = 0;
    bool atFarLeft = !v && (g_farLeft || g_beforeApps || g_afterApps) && FarLeftX(m.bar, m.size.cx, farX);  // horizontal bars only
    if (atFarLeft) left = farX;
    g_dpiBar = nullptr;
    if (!atFarLeft && (!known || length <= 0 || left < minLeft)) { HideMirror(m); return; }
    POINT p = v ? POINT{ bar.left, left } : POINT{ left, bar.top };
    ScreenToClient(m.bar, &p);
    int along = v ? p.y : p.x;
    bool covered = widget::CoveredByOthers(m.wnd);
    if (!covered && Shown(m.wnd) && along == m.lastLeft) return;
    m.lastLeft = along;
    RECT client{};
    GetClientRect(m.bar, &client);
    int x = v ? (int)std::max<LONG>(0, (client.right - m.size.cx) / 2) : p.x;
    SetWindowPos(m.wnd, HWND_TOP, x, v ? p.y : 0, m.size.cx, m.size.cy, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

// The summary text is the strip's window name, so screen readers still read the levels.
void SetSummary(HWND w) {
    SetWindowTextW(w, g_tipText.empty() ? L"BatteryHub" : g_tipText.c_str());
}

void DestroyMirror(Mirror& m) {
    if (m.wnd && IsWindow(m.wnd)) DestroyWindow(m.wnd);
    m.wnd = nullptr;
}

void SetMeasureMirrors(bool on) {
    AcquireSRWLockExclusive(&g_wbLock);
    bool changed = g_wbMirrors != on;
    g_wbMirrors = on;
    ReleaseSRWLockExclusive(&g_wbLock);
    if (changed && on && g_wbWake) SetEvent(g_wbWake);  // measure the new taskbar now, not in 5 s
}

// DisplayFusion (opt-in, untested without DisplayFusion): its own taskbars on the other monitors are top-level
// windows of class "DFTaskbar:<GUID>" (a new GUID each time DisplayFusion starts; its start button is
// "DFTaskbarStartButtonV2:<GUID>") in DisplayFusion.exe, docked to the monitor's edge as app bars.
bool g_displayFusion = false;

bool IsDisplayFusionTaskbar(HWND w) {
    wchar_t cls[64] = {};
    if (!GetClassNameW(w, cls, ARRAYSIZE(cls)) || wcsncmp(cls, L"DFTaskbar:", 10)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    HANDLE p = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    if (!p) return false;
    wchar_t path[MAX_PATH] = {};
    DWORD n = MAX_PATH;
    bool ok = QueryFullProcessImageNameW(p, 0, path, &n);
    CloseHandle(p);
    if (!ok) return false;
    const wchar_t* exe = wcsrchr(path, L'\\');
    return !_wcsicmp(exe ? exe + 1 : path, L"DisplayFusion.exe");
}

// DisplayFusion's visible taskbars. Only looked for while that option is on (or `always`, for the menu).
std::vector<HWND> DisplayFusionTaskbars(bool always = false) {
    std::vector<HWND> out;
    if (!g_displayFusion && !always) return out;
    EnumWindows([](HWND w, LPARAM lp) -> BOOL {
        if (IsWindowVisible(w) && IsDisplayFusionTaskbar(w)) reinterpret_cast<std::vector<HWND>*>(lp)->push_back(w);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&out));
    return out;
}

std::vector<HWND> SecondaryTaskbars() {
    std::vector<HWND> out;
    for (HWND t = FindWindowExW(nullptr, nullptr, L"Shell_SecondaryTrayWnd", nullptr); t;
         t = FindWindowExW(nullptr, t, L"Shell_SecondaryTrayWnd", nullptr)) {
        if (IsWindowVisible(t)) out.push_back(t);  // horizontal or vertical: PositionMirror handles both
    }
    // DisplayFusion's taskbars count as secondary ones, except on a monitor that already has a Windows taskbar
    // (the main one, or Windows' own secondary taskbar left on), so no monitor gets two strips.
    for (HWND d : DisplayFusionTaskbars()) {
        HMONITOR mon = MonitorFromWindow(d, MONITOR_DEFAULTTONULL);
        bool taken = !mon || (g_taskbar && MonitorFromWindow(g_taskbar, MONITOR_DEFAULTTONULL) == mon);
        for (HWND t : out) taken |= MonitorFromWindow(t, MONITOR_DEFAULTTONULL) == mon;
        if (!taken) out.push_back(d);
    }
    return out;
}

// Keeps one mirror per secondary taskbar: adds them for new monitors, removes them for gone ones.
// Called from Reposition() about once a second; with one monitor it is a single FindWindowEx call.
// A monitor's lasting identity: its device interface name, which survives reboots, Explorer restarts and
// Windows renumbering the displays (falls back to "\\.\DISPLAYn").
std::wstring MonitorId(HMONITOR mon) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!mon || !GetMonitorInfoW(mon, &mi)) return L"";
    DISPLAY_DEVICEW dd{};
    dd.cb = sizeof(dd);
    if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, EDD_GET_DEVICE_INTERFACE_NAME) && dd.DeviceID[0]) return dd.DeviceID;
    return mi.szDevice;
}
std::wstring MonitorId(HWND bar) { return MonitorId(MonitorFromWindow(bar, MONITOR_DEFAULTTONULL)); }

// The model part of a monitor id: "AUO7EAD" in \\?\DISPLAY#AUO7EAD#4&300ab7d&0&UID8388688#{...}.
// A laptop panel gets a different instance path when a MUX / Advanced Optimus switch moves it between the
// integrated and the NVIDIA GPU, so its full id changes from one boot to the next; this part does not.
std::wstring MonitorModel(const std::wstring& id) {
    size_t a = id.find(L"DISPLAY#");
    if (a == std::wstring::npos) return L"";
    a += 8;
    size_t b = id.find(L'#', a);
    return b == std::wstring::npos ? L"" : id.substr(a, b - a);
}

// "Display 3 (right)": the number Windows gives the display and where it sits next to the main one.
std::wstring MonitorLabel(HWND bar) {
    MONITORINFOEXW mi{}, pm{};
    mi.cbSize = pm.cbSize = sizeof(MONITORINFOEXW);
    HMONITOR mon = MonitorFromWindow(bar, MONITOR_DEFAULTTONEAREST);
    if (!GetMonitorInfoW(mon, &mi)) return T(L"Other monitor");
    std::wstring dev = mi.szDevice;
    size_t d = dev.find(L"DISPLAY");
    std::wstring label = d != std::wstring::npos ? TF(L"Display {number}", { { L"number", dev.substr(d + 7) } }) : T(L"Other monitor");
    POINT origin{ 0, 0 };
    if (GetMonitorInfoW(MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY), &pm)) {
        int dx = (mi.rcMonitor.left + mi.rcMonitor.right - pm.rcMonitor.left - pm.rcMonitor.right) / 2;
        int dy = (mi.rcMonitor.top + mi.rcMonitor.bottom - pm.rcMonitor.top - pm.rcMonitor.bottom) / 2;
        label += std::wstring(L" (") + T(abs(dx) >= abs(dy) ? (dx < 0 ? L"left" : L"right") : (dy < 0 ? L"above" : L"below")) + L")";
    }
    return label;
}

// Hides or shows the strip on the main taskbar (it keeps running, just out of sight).
void SetPrimaryHidden(bool hide) {
    if (hide == g_primaryHidden || !g_wnd) return;
    g_primaryHidden = hide;
    if (hide) {
        ShowWindow(g_wnd, SW_HIDE);
        ReserveBottom(0);
        if (g_rebar && IsWindow(g_rebar)) {  // Windows 10: give the task buttons their full width back
            RECT r;
            GetClientRect(g_taskbar, &r);
            PostMessageW(g_taskbar, WM_SIZE, SIZE_RESTORED, MAKELPARAM(r.right, r.bottom));
        }
    }
    g_lastW = -1;  // re-place (and show) on the next pass
}

void SyncMirrors() {
    if (g_myFinder) return;  // MyFinder: one bar only
    std::vector<HWND> all = g_wnd ? SecondaryTaskbars() : std::vector<HWND>{}, bars;
    bool chosenFound = false;
    if (g_choice == L"all") {
        bars = all;
    } else if (g_choice != L"main") {
        std::vector<std::wstring> ids;
        for (HWND b : all) ids.push_back(MonitorId(b));
        int i = widget::FindMonitor(ids, g_choice);
        if (i >= 0) {
            bars.push_back(all[i]);
            chosenFound = true;
        }
    }
    SetPrimaryHidden(chosenFound);
    for (auto it = g_mirrors.begin(); it != g_mirrors.end();) {
        if (std::find(bars.begin(), bars.end(), it->bar) == bars.end() || !IsWindow(it->wnd)) {
            DestroyMirror(*it);
            it = g_mirrors.erase(it);
        } else {
            ++it;
        }
    }
    for (HWND b : bars) {
        if (std::any_of(g_mirrors.begin(), g_mirrors.end(), [b](const Mirror& m) { return m.bar == b; })) continue;
        Mirror m;
        m.bar = b;
        m.wnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_NOACTIVATE, kClass, L"", WS_CHILD | WS_CLIPSIBLINGS, 0, 0, 1, 1, b, nullptr,
                                g_inst, nullptr);
        if (!m.wnd) continue;
        SetSummary(m.wnd);
        g_mirrors.push_back(m);
        PaintMirror(g_mirrors.back());
    }
    SetMeasureMirrors(!g_mirrors.empty());
    for (auto& m : g_mirrors) PositionMirror(m);
}

void PaintAll() {
    Paint();
    for (auto& m : g_mirrors) PaintMirror(m);
}

// ---- hover card ----------------------------------------------------------------------------------
// Resting the mouse on a device opens a small card above it, in the style of the Windows 11 flyouts: the
// device's icon and name, its level in large type with a coloured bar, then a few lines (charging / asleep,
// estimated time to empty, connection). It replaces the plain tooltip, follows the light / dark theme and
// the taskbar's DPI, and lets the mouse through (it never takes focus or clicks).
HWND g_card;
int g_cardItem = -1;   // device shown in the card; -1 = hidden, kCardMessage = the "no devices" text
HWND g_cardStrip;      // strip the card was opened from (primary or a mirror)
int g_hoverItem = -1;  // device under the mouse
constexpr int kCardMessage = -2;
constexpr UINT_PTR kCardTimer = 1;
constexpr UINT_PTR kFinderTimer = 3;  // MyFinder: follow the bar every 125 ms
constexpr UINT_PTR kChargeTimer = 2;  // repaints the charging fill animation every 100 ms
constexpr UINT kCardDelayMs = 400;
const wchar_t* kCardClass = L"WirelessBatteryCard";

const std::vector<RECT>* RectsOf(HWND strip) {
    if (strip == g_wnd) return &g_itemRects;
    for (auto& m : g_mirrors)
        if (m.wnd == strip) return &m.itemRects;
    return nullptr;
}

int ItemAt(HWND strip, POINT p) {
    if (g_items.empty()) return kCardMessage;
    const auto* rects = RectsOf(strip);
    if (!rects) return -1;
    for (size_t i = 0; i < rects->size(); i++)
        if (PtInRect(&(*rects)[i], p)) return (int)i;
    return -1;
}

// A line of text at its full cell height (RenderMask crops to the ink), so lines line up on a baseline.
Mask RenderLine(const std::wstring& s, HFONT font) {
    Mask m;
    HDC dc = CreateCompatibleDC(nullptr);
    HGDIOBJ of = SelectObject(dc, font);
    SIZE sz{};
    GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &sz);
    if (sz.cx > 0 && sz.cy > 0) {
        int W = sz.cx + 2, H = sz.cy;
        BITMAPINFO bi{};
        bi.bmiHeader = { sizeof(BITMAPINFOHEADER), W, -H, 1, 32, BI_RGB };
        void* bits = nullptr;
        HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        HGDIOBJ ob = SelectObject(dc, bmp);
        memset(bits, 0, (size_t)W * H * 4);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        TextOutW(dc, 0, 0, s.c_str(), (int)s.size());
        GdiFlush();
        auto* p = static_cast<DWORD*>(bits);
        m.w = W;
        m.h = H;
        m.a.resize((size_t)W * H);
        for (int i = 0; i < W * H; i++) m.a[i] = (BYTE)(((p[i] & 0xFF) + ((p[i] >> 8) & 0xFF) + ((p[i] >> 16) & 0xFF)) / 3);
        SelectObject(dc, ob);
        DeleteObject(bmp);
    }
    SelectObject(dc, of);
    DeleteDC(dc);
    return m;
}

// Shortens `s` with an ellipsis until it fits in `maxW` pixels.
std::wstring Fit(std::wstring s, HFONT font, int maxW) {
    HDC dc = CreateCompatibleDC(nullptr);
    HGDIOBJ of = SelectObject(dc, font);
    auto width = [&](const std::wstring& t) { SIZE z{}; GetTextExtentPoint32W(dc, t.c_str(), (int)t.size(), &z); return (int)z.cx; };
    if (width(s) > maxW) {
        while (s.size() > 1 && width(s + L"…") > maxW) s.pop_back();
        s += L"…";
    }
    SelectObject(dc, of);
    DeleteDC(dc);
    return s;
}

// Rounded rectangle with anti-aliased corners.
void FillRound(Canvas& cv, int x0, int y0, int w, int h, int r, Rgb c, int alpha) {
    for (int y = y0; y < y0 + h; y++)
        for (int x = x0; x < x0 + w; x++) {
            double dx = x < x0 + r ? x0 + r - (x + 0.5) : (x >= x0 + w - r ? (x + 0.5) - (x0 + w - r) : 0);
            double dy = y < y0 + r ? y0 + r - (y + 0.5) : (y >= y0 + h - r ? (y + 0.5) - (y0 + h - r) : 0);
            double cover = (dx > 0 && dy > 0) ? std::min(1.0, std::max(0.0, r - std::sqrt(dx * dx + dy * dy) + 0.5)) : 1.0;
            if (cover > 0) cv.Blend(x, y, c, (int)(alpha * cover));
        }
}

void HideCard() {
    g_cardItem = -1;
    if (g_card) ShowWindow(g_card, SW_HIDE);
}

void ShowCard(HWND strip, int item) {
    const auto* rects = RectsOf(strip);
    bool message = item == kCardMessage;
    if (!rects || (!message && (item < 0 || item >= (int)g_items.size() || item >= (int)rects->size()))) {
        HideCard();
        return;
    }
    if (!g_card) {
        static bool registered = false;
        if (!registered) {
            WNDCLASSEXW wc{ sizeof(wc) };
            wc.lpfnWndProc = DefWindowProcW;
            wc.hInstance = g_inst;
            wc.lpszClassName = kCardClass;
            registered = RegisterClassExW(&wc) != 0;
        }
        g_card = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT, kCardClass, L"",
                                 WS_POPUP, 0, 0, 1, 1, g_notify, nullptr, g_inst, nullptr);
        if (!g_card) return;
    }
    HWND bar = strip == g_wnd ? g_taskbar : GetParent(strip);
    g_dpiBar = bar;  // Px() at the DPI of the monitor the strip is on

    // With the accent colour shown on the taskbar the card takes that colour, like the notification area's
    // flyouts; its text and marks are then light or dark by how bright the accent is.
    Rgb accentBg;
    const bool accented = TaskbarAccent(accentBg);
    const bool light = accented ? IsBright(accentBg) : g_light;
    Rgb fg = light ? Rgb{ 27, 27, 27 } : Rgb{ 242, 242, 242 };
    Rgb bg = accented ? accentBg : light ? Rgb{ 249, 249, 249 } : Rgb{ 44, 44, 44 };
    Rgb border = accented ? Mix(accentBg, fg, 22) : light ? Rgb{ 222, 222, 222 } : Rgb{ 66, 66, 66 };
    Rgb sub = accented ? Mix(fg, accentBg, 30) : light ? Rgb{ 96, 96, 96 } : Rgb{ 170, 170, 170 };
    Rgb track = light ? Rgb{ 0, 0, 0 } : Rgb{ 255, 255, 255 };
    Rgb red = light ? Rgb{ 196, 30, 40 } : Rgb{ 255, 90, 90 };
    Rgb charge = light ? Rgb{ 0, 120, 212 } : Rgb{ 96, 205, 255 };
    Rgb green = light ? Rgb{ 16, 124, 16 } : Rgb{ 108, 203, 95 };
    HFONT icons = MakeFont(Px(18), FW_NORMAL, L"Segoe Fluent Icons", L"Segoe MDL2 Assets");
    HFONT title = MakeFont(Px(14), FW_SEMIBOLD, L"Segoe UI Variable Text", L"Segoe UI");
    HFONT big = MakeFont(Px(28), FW_SEMIBOLD, L"Segoe UI Variable Display", L"Segoe UI");
    HFONT body = MakeFont(Px(12), FW_NORMAL, L"Segoe UI Variable Text", L"Segoe UI");

    const int pad = Px(16), minW = Px(240), maxW = Px(380), textMax = maxW - 2 * pad;
    struct Line { Mask m; Rgb c; int x, y; };
    std::vector<Line> lines;
    Mask glyph;
    int W = minW, y = pad, barY = -1, pct = -1, barAlpha = 255, chartY = -1, chartNow = -1, axisY = 0;
    double forecastHours = -1;
    std::vector<std::pair<long long, int>> chart;
    Mask axisLeft, axisNow, axisEnd;
    Rgb barColor = fg;
    Rgb chartColor = fg;  // the 24-hour chart: the brand color when there is one, else the bar's
    if (message) {
        size_t start = 0;
        while (start <= g_tipText.size()) {
            size_t end = g_tipText.find(L'\n', start);
            std::wstring t = g_tipText.substr(start, end == std::wstring::npos ? std::wstring::npos : end - start);
            Mask m = RenderLine(Fit(t, body, textMax), body);
            W = std::max(W, m.w + 2 * pad);
            lines.push_back({ std::move(m), fg, pad, y });
            y += lines.back().m.h + Px(2);
            if (end == std::wstring::npos) break;
            start = end + 1;
        }
        y += pad - Px(2);
    } else {
        const WidgetItem& it = g_items[item];
        // icon + name
        glyph = RenderMask(std::wstring(1, ItemGlyph(it)), icons, false);
        int nameX = pad + glyph.w + Px(10);
        Mask name = RenderLine(Fit(it.name, title, maxW - pad - nameX), title);
        int rowH = std::max(glyph.h, name.h);
        W = std::max(W, nameX + name.w + pad);
        int nameY = y + (rowH - name.h) / 2;
        lines.push_back({ std::move(name), fg, nameX, nameY });
        int glyphY = y + (rowH - glyph.h) / 2;
        y += rowH + Px(8);
        // big level, with the state next to it
        std::wstring level = !it.text.empty() ? it.text : it.percent >= 0 ? std::to_wstring(it.percent) + L"%" : L"?";
        Mask lv = RenderLine(level, big);
        int lvY = y;
        W = std::max(W, lv.w + 2 * pad);
        Rgb levelColor = it.low || it.alert ? red : fg;
        lines.push_back({ std::move(lv), levelColor, pad, lvY });
        y += lines.back().m.h + Px(4);
        // level bar
        pct = it.percent;
        barAlpha = it.dim ? 150 : 255;  // asleep / last known value: same colours, a little faded
        barColor = it.low ? red : it.charging ? charge : it.full ? green
                 : it.accent != Accent::None ? Rgb{ AccentColor(it.accent, light).r, AccentColor(it.accent, light).g, AccentColor(it.accent, light).b }
                 : green;
        chartColor = it.accent != Accent::None
                   ? Rgb{ AccentColor(it.accent, g_light).r, AccentColor(it.accent, g_light).g, AccentColor(it.accent, g_light).b }
                   : barColor;
        barY = y;
        y += Px(6) + Px(12);
        // status and extra lines
        std::vector<std::wstring> rest;
        if (!it.status.empty()) rest.push_back(it.status);
        rest.insert(rest.end(), it.info.begin(), it.info.end());
        for (const auto& t : rest) {
            Mask m = RenderLine(Fit(t, body, textMax), body);
            W = std::max(W, m.w + 2 * pad);
            lines.push_back({ std::move(m), sub, pad, y });
            y += lines.back().m.h + Px(2);
        }
        // chart: the recorded levels of the last 24 hours, then the forecast down to empty (dashed)
        forecastHours = it.percent > 0 ? it.hoursLeft : -1;
        if (g_chartOn && it.percent >= 0 && (!it.trend.empty() || forecastHours > 0)) {
            y += Px(8);
            Mask cap = RenderLine(T(forecastHours > 0 ? L"Last 24 hours and forecast" : L"Last 24 hours"), body);
            lines.push_back({ std::move(cap), sub, pad, y });
            y += lines.back().m.h + Px(6);
            chartY = y;
            chart = it.trend;
            chartNow = it.percent;
            y += Px(56) + Px(4);
            axisLeft = RenderLine(T(L"24h ago"), body);
            axisNow = RenderLine(T(L"Now"), body);
            if (forecastHours > 0) axisEnd = RenderLine(it.hoursLeftText, body);
            axisY = y;
            y += axisLeft.h;
        }
        y += pad - Px(2);
        // the icon goes first, drawn in the device's colour like the strip
        lines.insert(lines.begin(), Line{ std::move(glyph), it.accent != Accent::None
                                              ? Rgb{ AccentColor(it.accent, light).r, AccentColor(it.accent, light).g, AccentColor(it.accent, light).b }
                                              : fg, pad, glyphY });
    }
    W = std::min(W, maxW);
    int H = y;
    DeleteObject(icons);
    DeleteObject(title);
    DeleteObject(big);
    DeleteObject(body);

    Canvas cv(W, H);
    int radius = Px(8);
    FillRound(cv, 0, 0, W, H, radius, border, 255);
    FillRound(cv, 1, 1, W - 2, H - 2, std::max(1, radius - 1), bg, 255);
    if (barY >= 0) {
        int bw = W - 2 * pad, bh = Px(6);
        FillRound(cv, pad, barY, bw, bh, bh / 2, track, light ? 28 : 40);
        if (pct > 0) FillRound(cv, pad, barY, std::max(bh, bw * std::min(pct, 100) / 100), bh, bh / 2, barColor, barAlpha);
    }
    if (chartY >= 0) {
        // Time runs left to right: the last 24 hours, "now", then (when there is an estimate) the forecast down
        // to 0%. The past takes 45% of the width when a forecast is shown, so "now" never gets squeezed.
        const int cx = pad, cw = W - 2 * pad, ch = Px(56);
        const double past = 24.0 * 3600.0, maxFuture = 90.0 * 24 * 3600.0;  // the forecast side has its own width
        const double future = forecastHours > 0 ? std::min(forecastHours * 3600.0, maxFuture) : 0;
        const double pastW = future > 0 ? (cw - 1) * 0.45 : (cw - 1);
        auto X = [&](double t) {  // t: seconds from now (negative = past)
            return t <= 0 ? cx + (1.0 + std::max(t, -past) / past) * pastW : cx + pastW + std::min(t, future) / future * ((cw - 1) - pastW);
        };
        auto Y = [&](double p) { return chartY + (100.0 - std::max(0.0, std::min(p, 100.0))) / 100.0 * (ch - 1); };
        for (int yy : { chartY, chartY + ch / 2, chartY + ch - 1 })  // faint 100% / 50% / 0% guides
            for (int xx = cx; xx < cx + cw; xx++) cv.Blend(xx, yy, track, light ? 18 : 24);
        const int nowX = (int)std::lround(X(0));
        for (int yy = chartY; yy < chartY + ch; yy += 3) cv.Blend(nowX, yy, track, light ? 50 : 70);  // "now"
        auto dot = [&](double fx, double fy, int alpha) {  // anti-aliased point, for 2 px lines
            int x0 = (int)std::floor(fx), y0 = (int)std::floor(fy);
            double ax = fx - x0, ay = fy - y0;
            cv.Blend(x0, y0, chartColor, (int)(alpha * (1 - ax) * (1 - ay)));
            cv.Blend(x0 + 1, y0, chartColor, (int)(alpha * ax * (1 - ay)));
            cv.Blend(x0, y0 + 1, chartColor, (int)(alpha * (1 - ax) * ay));
            cv.Blend(x0 + 1, y0 + 1, chartColor, (int)(alpha * ax * ay));
        };
        auto line = [&](double x1, double y1, double x2, double y2, int alpha, bool dashed, bool area) {
            if (area)
                for (int xx = (int)std::ceil(x1); xx <= (int)std::floor(x2); xx++) {
                    double k = x2 > x1 ? (xx - x1) / (x2 - x1) : 0;
                    for (int yy = (int)std::ceil(y1 + (y2 - y1) * k); yy < chartY + ch; yy++) cv.Blend(xx, yy, chartColor, light ? 30 : 40);
                }
            double len = std::max(1.0, std::hypot(x2 - x1, y2 - y1));
            for (double s = 0; s <= len; s += 0.25) {
                if (dashed && std::fmod(s, (double)Px(7)) > Px(4)) continue;
                double fx = x1 + (x2 - x1) * s / len, fy = y1 + (y2 - y1) * s / len;
                dot(fx, fy - 0.5, alpha);
                dot(fx, fy + 0.5, alpha);
            }
        };
        auto disc = [&](double fx, double fy, int r, int alpha) {
            for (int yy = -r; yy <= r; yy++)
                for (int xx = -r; xx <= r; xx++)
                    if (xx * xx + yy * yy <= r * r + 1) cv.Blend((int)std::lround(fx) + xx, (int)std::lround(fy) + yy, chartColor, alpha);
        };
        // the past: recorded readings joined when less than 12 hours apart (a mouse asleep overnight is not a gap), up to now
        std::vector<std::pair<double, double>> pts;
        for (const auto& c : chart) pts.push_back({ (double)c.first, (double)c.second });
        pts.push_back({ 0.0, (double)chartNow });
        for (size_t i = 0; i + 1 < pts.size(); i++) {
            if (pts[i + 1].first - pts[i].first > 12 * 3600) { disc(X(pts[i].first), Y(pts[i].second), 1, 200); continue; }
            line(X(pts[i].first), Y(pts[i].second), X(pts[i + 1].first), Y(pts[i + 1].second), 110, false, false);
        }
        // the forecast: a dashed line from now down to empty
        if (future > 0) {
            double endPct = chartNow * (1.0 - future / (forecastHours * 3600.0));
            line(X(0), Y(chartNow), X(future), Y(endPct), 90, true, false);
            disc(X(future), Y(endPct), Px(2), 140);
        }
        disc(X(0), Y(chartNow), Px(2) + 1, 255);  // the current level
        // axis labels: "24h ago" at the left, "Now" under the marker, the time to empty at the right
        lines.push_back({ std::move(axisLeft), sub, cx, axisY });
        int nowLabelX = std::max(cx, std::min(nowX - axisNow.w / 2, cx + cw - axisNow.w));
        if (future > 0) nowLabelX = std::max(nowLabelX, cx + lines.back().m.w + Px(6));
        int endX = cx + cw - axisEnd.w;
        if (future > 0 && axisEnd.w > 0) nowLabelX = std::min(nowLabelX, endX - axisNow.w - Px(6));
        if (future > 0 || nowX > cx + lines.back().m.w + Px(6)) lines.push_back({ std::move(axisNow), sub, nowLabelX, axisY });
        if (future > 0 && axisEnd.w > 0) lines.push_back({ std::move(axisEnd), fg, endX, axisY });
    }
    for (const auto& l : lines) cv.Draw(l.m, l.x, l.y, l.c, 255);

    // Above the device (below it for a top taskbar, beside it for a left / right one), kept on its monitor.
    RECT ir{};
    if (message) GetClientRect(strip, &ir);
    else ir = (*rects)[item];
    MapWindowPoints(strip, nullptr, reinterpret_cast<POINT*>(&ir), 2);
    RECT br{};
    GetWindowRect(bar, &br);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(MonitorFromWindow(bar, MONITOR_DEFAULTTONEAREST), &mi);
    const RECT& mon = mi.rcMonitor;
    int gap = Px(8), x, top;
    bool vertical = br.bottom - br.top > br.right - br.left;
    if (vertical) {
        top = (ir.top + ir.bottom) / 2 - H / 2;
        x = br.left - mon.left < mon.right - br.right ? br.right + gap : br.left - gap - W;
    } else {
        x = (ir.left + ir.right) / 2 - W / 2;
        top = br.top - mon.top > mon.bottom - br.bottom ? br.top - gap - H : br.bottom + gap;
    }
    x = std::max((int)mon.left + gap, std::min(x, (int)mon.right - gap - W));
    top = std::max((int)mon.top + gap, std::min(top, (int)mon.bottom - gap - H));
    g_dpiBar = nullptr;

    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi{};
    bi.bmiHeader = { sizeof(BITMAPINFOHEADER), W, -H, 1, 32, BI_RGB };
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    memcpy(bits, cv.px.data(), (size_t)W * H * 4);
    HGDIOBJ ob = SelectObject(mem, bmp);
    SIZE sz{ W, H };
    POINT src{ 0, 0 }, dst{ x, top };
    BLENDFUNCTION bf{ AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(g_card, screen, &dst, &sz, mem, &src, 0, &bf, ULW_ALPHA);
    SelectObject(mem, ob);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    SetWindowPos(g_card, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    g_cardItem = item;
    g_cardStrip = strip;
}

// Hover highlight for the strip under the mouse: the primary one or a mirror.
void SetHover(HWND h, bool on) {
    if (h == g_wnd) {
        if (g_hover == on) return;
        g_hover = on;
        if (on) PostMessageW(g_notify, g_hoverMsg, 0, 0);  // refresh levels when the pointer arrives
        Paint();
        widget::Reposition();
        return;
    }
    for (auto& m : g_mirrors)
        if (m.wnd == h && m.hover != on) {
            m.hover = on;
            if (on) PostMessageW(g_notify, g_hoverMsg, 0, 0);
            PaintMirror(m);
            PositionMirror(m);
        }
}

// The taskbar a strip sits on (the main one or a mirror's); null for anything else.
HWND StripBar(HWND h) {
    if (h == g_wnd) return g_taskbar;
    for (const auto& m : g_mirrors)
        if (m.wnd == h) return m.bar;
    return nullptr;
}

// Every strip on a taskbar can be dragged; MyFinder's popup follows MyFinder's bar.
bool CanDrag(HWND h) { return !g_myFinder && StripBar(h) != nullptr; }

std::vector<HWND> SecondaryTaskbars();

// The taskbar under `pt` that can show the strip: the main one or another monitor's.
HWND TaskbarAt(POINT pt) {
    std::vector<HWND> bars = SecondaryTaskbars();
    bars.insert(bars.begin(), g_taskbar);
    for (HWND b : bars) {
        RECT r{};
        if (b && IsWindowVisible(b) && GetWindowRect(b, &r) && PtInRect(&r, pt)) return b;
    }
    return nullptr;
}

LRESULT CALLBACK GhostProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(h, msg, wp, lp);
}

void DestroyGhost() {
    if (g_ghost) DestroyWindow(g_ghost);
    g_ghost = nullptr;
}

void BeginDrag(HWND h) {
    g_dragging = true;
    KillTimer(h, kCardTimer);
    g_hoverItem = -1;
    HideCard();
    RECT r{}, br{};
    GetWindowRect(h, &r);
    POINT c;
    GetCursorPos(&c);
    g_grabDx = c.x - r.left;
    g_grabDy = c.y - r.top;
    g_dragBar = StripBar(h);
    g_dragVertical = GetWindowRect(g_dragBar, &br) && IsVertical(br);
    g_dragLen = g_dragVertical ? r.bottom - r.top : r.right - r.left;
    g_grabFrac = g_dragLen > 0 ? (double)(g_dragVertical ? g_grabDy : g_grabDx) / g_dragLen : 0.5;
    // The copy that follows the mouse: a click-through topmost popup with the strip's picture on a plate, so it
    // reads over the desktop too.
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{ sizeof(wc) };
        wc.lpfnWndProc = GhostProc;
        wc.hInstance = g_inst;
        wc.lpszClassName = L"WirelessBatteryWidgetDrag";
        registered = RegisterClassExW(&wc) != 0;
    }
    DestroyGhost();
    g_ghost = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                              L"WirelessBatteryWidgetDrag", L"", WS_POPUP, r.left, r.top, 1, 1, nullptr, nullptr, g_inst, nullptr);
    if (g_ghost) {
        const bool plate = g_background;
        g_background = true;
        g_dpiBar = g_dragBar == g_taskbar ? nullptr : g_dragBar;
        SIZE size{};
        std::vector<RECT> rects;
        bool ok = PaintStrip(g_ghost, g_dragBar, false, size, rects);
        g_dpiBar = nullptr;
        g_background = plate;
        if (ok) SetWindowPos(g_ghost, HWND_TOPMOST, r.left, r.top, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        else DestroyGhost();
    }
    SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(32646)));  // IDC_SIZEALL
}

void DragTo(POINT c) {
    if (g_ghost) SetWindowPos(g_ghost, HWND_TOPMOST, c.x - g_grabDx, c.y - g_grabDy, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
}

// Ends a drag. `commit`: the button was let go (over no taskbar nothing changes); otherwise the capture was taken
// away and the strip stays where it was.
void Drop(bool commit) {
    g_dragging = false;
    DestroyGhost();
    POINT c{};
    HWND target = commit && GetCursorPos(&c) ? TaskbarAt(c) : nullptr;
    if (target) {
        RECT br{};
        GetWindowRect(target, &br);
        strip_place::Taskbar t;
        t.bar = { br.left, br.top, br.right, br.bottom };
        t.vertical = IsVertical(br);
        // The strip's centre where it was let go: the grabbed point stays under the mouse. Moved between a horizontal
        // and a vertical bar, it centres on the mouse.
        int along = t.vertical ? c.y : c.x;
        int centre = t.vertical == g_dragVertical ? along + (int)std::lround((0.5 - g_grabFrac) * g_dragLen) : along;
        // Snap to the nearest spot that is free of the Now Playing strip too, and save that: the battery strip never
        // steps around Now Playing afterwards (Now Playing steps around it), so a drop on top of it would push it away.
        strip_place::Taskbar bars;
        if (t.vertical == g_dragVertical && widget::ReadBar(target, bars, false)) {
            const UINT src = GetDpiForWindow(g_dragBar), dst = GetDpiForWindow(target);
            const int dpi = dst ? (int)dst : 96;
            const int len = MulDiv(g_dragLen, dpi, src ? (int)src : 96);
            const int thick = t.vertical ? br.right - br.left : br.bottom - br.top;
            std::vector<strip_place::Rect> keep;
            for (HWND np = FindWindowExW(target, nullptr, L"WirelessBatteryNowPlaying", nullptr); np;
                 np = FindWindowExW(target, np, L"WirelessBatteryNowPlaying", nullptr)) {
                RECT r{};
                if (IsWindowVisible(np) && GetWindowRect(np, &r) && r.right > r.left) keep.push_back({ r.left, r.top, r.right, r.bottom });
            }
            // Now Playing keeps 4 px from its neighbours; 3 px more cover the saved fraction's rounding.
            int snapped = 0;
            if (strip_place::DropCentre(bars, keep, MulDiv(4, dpi, 96) + 3, centre, len, thick, MulDiv(2, dpi, 96), snapped)) centre = snapped;
        }
        SaveAlong(strip_place::AlongFraction(t, centre));
        // Dropped on another monitor's taskbar: the strip moves there (only that monitor shows it).
        if (target != g_dragBar) {
            std::wstring choice = target == g_taskbar ? L"main" : MonitorId(target);
            if (!choice.empty() && choice != g_choice) {
                g_choice = choice;
                RegSetKeyValueW(HKEY_CURRENT_USER, kSettingsKey, L"WidgetMonitor", REG_SZ, choice.c_str(),
                                (DWORD)((choice.size() + 1) * sizeof(wchar_t)));
            }
        }
        widget::ApplyLeftSpot();  // measure the taskbar apps on the main taskbar too
    }
    g_dragBar = nullptr;
    g_lastLeft = -1;  // settle at the (new) spot
    g_lastW = -1;
    for (auto& m : g_mirrors) m.lastLeft = INT_MIN;
    widget::Reposition();
}

LRESULT CALLBACK WidgetProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_LBUTTONDOWN:
            if (CanDrag(h)) {
                g_pressed = true;
                GetCursorPos(&g_pressAt);
                SetCapture(h);
            }
            return 0;
        case WM_CAPTURECHANGED:
            if (g_dragging && (HWND)lp != h) Drop(false);  // capture taken away (Esc, another window): stays where it was
            g_pressed = false;
            return 0;
        case WM_MOUSEMOVE: {
            if (g_pressed) {
                POINT c;
                GetCursorPos(&c);
                if (!g_dragging && (abs(c.x - g_pressAt.x) > GetSystemMetrics(SM_CXDRAG) ||
                                    abs(c.y - g_pressAt.y) > GetSystemMetrics(SM_CYDRAG)))
                    BeginDrag(h);
                if (g_dragging) {
                    DragTo(c);
                    return 0;
                }
            }
            TRACKMOUSEEVENT t{ sizeof(t), TME_LEAVE, h, 0 };
            TrackMouseEvent(&t);
            SetHover(h, true);
            POINT p{ (short)LOWORD(lp), (short)HIWORD(lp) };
            int k = ItemAt(h, p);
            if (k != g_hoverItem || h != g_cardStrip) {
                g_hoverItem = k;
                if (g_cardItem != -1 && k != -1) {
                    ShowCard(h, k);  // already open: follow the mouse to the next device right away
                } else {
                    KillTimer(h, kCardTimer);
                    if (k == -1) HideCard();
                    else SetTimer(h, kCardTimer, kCardDelayMs, nullptr);
                }
            }
            return 0;
        }
        case WM_TIMER:
            if (wp == kCardTimer) {
                KillTimer(h, kCardTimer);
                if (g_hoverItem != -1) ShowCard(h, g_hoverItem);
            } else if (wp == kChargeTimer) {
                PaintAll();
                widget::Reposition();
            } else if (wp == kFinderTimer) {
                widget::Reposition();
            }
            return 0;
        case WM_MOUSELEAVE:
            SetHover(h, false);
            KillTimer(h, kCardTimer);
            g_hoverItem = -1;
            HideCard();
            return 0;
        case WM_LBUTTONUP:
        case WM_RBUTTONUP: {
            KillTimer(h, kCardTimer);
            HideCard();
            bool dragged = g_dragging;
            g_pressed = false;
            if (dragged) Drop(msg == WM_LBUTTONUP);  // a drag is not a click
            if (msg == WM_LBUTTONUP && GetCapture() == h) ReleaseCapture();
            if (!dragged) {
                // A device reports 1 + its index; an item with its own clickId (the microphone) reports that.
                WPARAM id = 0;
                if (msg == WM_LBUTTONUP) {
                    int k = ItemAt(h, POINT{ (short)LOWORD(lp), (short)HIWORD(lp) });
                    if (k >= 0 && k < (int)g_items.size()) id = g_items[k].clickId ? (WPARAM)g_items[k].clickId : (WPARAM)k + 1;
                }
                PostMessageW(g_notify, g_clickMsg, id, 0);
            }
            return 0;
        }
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        // MyFinder's strip is a top-level popup: keep it a plain clickable field.
        case WM_SHOWWINDOW:
            if (g_myFinder && lp != 0) return 0;
            break;
        case WM_NCHITTEST:
            if (g_myFinder) return HTCLIENT;
            break;
        case WM_NCLBUTTONDBLCLK:
            if (g_myFinder) return 0;
            break;
        case WM_SYSCOMMAND:
            if (g_myFinder) {
                auto command = wp & 0xfff0;
                if (command == SC_MAXIMIZE || command == SC_MINIMIZE || command == SC_RESTORE || command == SC_MOVE ||
                    command == SC_SIZE)
                    return 0;
            }
            break;
        case WM_ERASEBKGND:
            if (g_myFinder && g_compositionReady) return 1;
            break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// Explorer's primary taskbar. Programs that host the notification area themselves (RustyFiles' dock
// with its tray host) create another top-level window of class Shell_TrayWnd in front of Explorer's,
// so the first one FindWindow returns may not be the taskbar. Explorer's is the one with the
// notification area (TrayNotifyWnd) inside.
HWND ExplorerTaskbar() {
    for (HWND t = FindWindowExW(nullptr, nullptr, L"Shell_TrayWnd", nullptr); t;
         t = FindWindowExW(nullptr, t, L"Shell_TrayWnd", nullptr))
        if (FindWindowExW(t, nullptr, L"TrayNotifyWnd", nullptr)) return t;
    return nullptr;
}

// Docks such as MyDockFinder can hide Shell_TrayWnd via cloak, zero alpha or moving it off-screen
// while leaving WS_VISIBLE set; native auto-hide still overlaps the monitor by a 2 px edge.
bool IsTaskbarShown(HWND tb) {
    if (!tb || !IsWindowVisible(tb)) return false;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(tb, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0)
        return false;
    if (GetWindowLongW(tb, GWL_EXSTYLE) & WS_EX_LAYERED) {
        BYTE alpha = 255;
        DWORD flags = 0;
        if (GetLayeredWindowAttributes(tb, nullptr, &alpha, &flags) && (flags & LWA_ALPHA) && alpha <= 1)
            return false;
    }
    RECT r{};
    if (!GetWindowRect(tb, &r) || r.right - r.left < 8 || r.bottom - r.top < 8) return false;
    MONITORINFO mi{ sizeof(mi) };
    RECT inter{};
    if (GetMonitorInfoW(MonitorFromWindow(tb, MONITOR_DEFAULTTONEAREST), &mi) &&
        !IntersectRect(&inter, &r, &mi.rcMonitor))
        return false;
    return true;
}

bool IsValidFinderBar(HWND w) {
    if (!w || !IsWindow(w) || !IsWindowVisible(w) || IsIconic(w)) return false;
    RECT r{};
    if (!GetWindowRect(w, &r)) return false;
    int bw = r.right - r.left, bh = r.bottom - r.top;
    return bw >= 8 && bw <= 16384 && bh >= 4 && bh <= 256;
}

HWND FindMyFinderBar() {
    HWND primary = nullptr, fallback = nullptr;
    HMONITOR mainMon = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    for (HWND w = FindWindowExW(nullptr, nullptr, L"MyFinderApp", nullptr); w;
         w = FindWindowExW(nullptr, w, L"MyFinderApp", nullptr)) {
        if (!IsValidFinderBar(w)) continue;
        if (!fallback) fallback = w;
        if (!primary && MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST) == mainMon) primary = w;
    }
    return primary ? primary : fallback;
}

}  // namespace

namespace widget {

void SetMyFinder(bool on) {
    if (g_myFinder == on) return;
    Destroy();
    g_myFinder = on;
}

bool HasMyFinder() { return FindMyFinderBar() != nullptr; }

wchar_t DeviceGlyph(DeviceKind kind, bool bluetooth) { return Glyph(kind, bluetooth); }

bool Create(HINSTANCE inst, HWND notifyWnd, UINT clickMsg, UINT hoverMsg, bool lightTheme) {
    Destroy();
    g_taskbar = g_myFinder ? FindMyFinderBar() : ExplorerTaskbar();
    // A taskbar that another program has hidden (e.g. a dock that replaces it) would carry the strip
    // out of sight: report failure so the caller shows tray icons instead, and tries again later.
    if (!g_taskbar || (!g_myFinder && !IsTaskbarShown(g_taskbar))) {
        g_taskbar = nullptr;
        return false;
    }
    RECT tb;
    GetWindowRect(g_taskbar, &tb);
    g_vertical = tb.bottom - tb.top > tb.right - tb.left;  // left / right taskbar: devices stacked in a column
    // Windows 11's taskbar is a XAML island; on Windows 10 the task buttons live in ReBarWindow32
    // and have to be narrowed so they never slide under the widget.
    g_rebar = g_myFinder || FindWindowExW(g_taskbar, nullptr, L"Windows.UI.Composition.DesktopWindowContentBridge", nullptr)
                  ? nullptr
                  : FindWindowExW(g_taskbar, nullptr, L"ReBarWindow32", nullptr);
    g_notify = notifyWnd;
    g_clickMsg = clickMsg;
    g_hoverMsg = hoverMsg;
    g_light = lightTheme;
    g_inst = inst;

    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{ sizeof(wc) };
        wc.lpfnWndProc = WidgetProc;
        wc.hInstance = inst;
        wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        wc.lpszClassName = kClass;
        registered = RegisterClassExW(&wc) != 0;
    }
    DWORD exStyle = WS_EX_NOACTIVATE | (g_myFinder ? WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP : WS_EX_LAYERED);
    DWORD style = g_myFinder ? WS_POPUP : WS_CHILD | WS_CLIPSIBLINGS;
    g_wnd = CreateWindowExW(exStyle, kClass, L"", style, 0, 0, 1, 1, g_myFinder ? nullptr : g_taskbar, nullptr, inst, nullptr);
    if (!g_wnd) { g_taskbar = nullptr; return false; }
    if (g_myFinder) {
        g_compositionReady = g_composition.Initialize(g_wnd);
        if (!g_compositionReady) {
            Destroy();
            return false;
        }
        g_finderOrderHook = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_LOCATIONCHANGE, nullptr, FinderOrderEvent, 0, 0,
                                            WINEVENT_OUTOFCONTEXT);
        g_finderForegroundHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, FinderOrderEvent,
                                                 0, 0, WINEVENT_OUTOFCONTEXT);
    }

    SetSummary(g_wnd);
    if (!g_myFinder) WatchWidgetsButton(g_taskbar);
    g_lastDpi = Dpi();
    Paint();
    g_lastW = -1;
    if (g_myFinder) {
        g_orderGuard.Start(g_wnd, g_taskbar);
        WatchFinder(g_taskbar);
        SetTimer(g_wnd, kFinderTimer, 125, nullptr);
    }
    Reposition();  // shows the strip once it is drawn and placed; it stays hidden until then
    return true;
}

void Destroy() {
    g_lastValidFinderPlacement = 0;
    g_orderGuard.Stop();
    if (g_finderOrderHook) UnhookWinEvent(g_finderOrderHook);
    if (g_finderForegroundHook) UnhookWinEvent(g_finderForegroundHook);
    g_finderOrderHook = g_finderForegroundHook = nullptr;
    g_finderOrderQueued = false;
    WatchFinder(nullptr);
    g_anchorLeft = -1;
    if (g_rebar && IsWindow(g_rebar) && g_taskbar && IsWindow(g_taskbar)) {
        // Let Explorer lay the task buttons out again over the full width.
        RECT r;
        GetClientRect(g_taskbar, &r);
        PostMessageW(g_taskbar, WM_SIZE, SIZE_RESTORED, MAKELPARAM(r.right, r.bottom));
    }
    g_rebar = nullptr;
    ReserveBottom(0);  // give the taskbar its full height back
    g_fill = false;
    for (auto& m : g_mirrors) DestroyMirror(m);
    g_mirrors.clear();
    SetMeasureMirrors(false);
    g_primaryHidden = false;  // the next Create() decides again
    if (g_wbWake) WatchWidgetsButton(nullptr);
    if (g_card) { DestroyWindow(g_card); g_card = nullptr; }
    g_cardItem = g_hoverItem = -1;
    g_cardStrip = nullptr;
    g_composition.Reset();
    g_compositionReady = false;
    if (g_wnd) { DestroyWindow(g_wnd); g_wnd = nullptr; }
    g_taskbar = nullptr;
    g_hover = false;
    g_painted = false;
    g_size = {};
    g_paintedBarClient = {};
}

bool Alive() {
    if (!(g_wnd && IsWindow(g_wnd) && g_taskbar && IsWindow(g_taskbar) && (!g_myFinder || g_compositionReady))) return false;
    if (g_myFinder) {
        if (!IsValidFinderBar(g_taskbar)) {
            HWND better = FindMyFinderBar();
            if (better && better != g_taskbar) return false;
        }
        return true;
    }
    // The strip is a child of Explorer's taskbar, so it is invisible whenever the taskbar is hidden
    // (RustyFiles' dock mode and similar taskbar replacements hide it with SWP_HIDEWINDOW). Once it has
    // stayed hidden for a moment, report the strip as gone so Reconcile() falls back to tray icons,
    // which such docks show. Auto-hide keeps the window visible (it only slides away), so it is unaffected.
    static ULONGLONG hiddenSince = 0;
    if (IsTaskbarShown(g_taskbar)) {
        hiddenSince = 0;
        return true;
    }
    ULONGLONG now = GetTickCount64();
    if (!hiddenSince) hiddenSince = now;
    return now - hiddenSince < 2000;
}

// The 100 ms repaint runs only while the animation is on and something is charging.
void UpdateChargeTimer() {
    if (!g_wnd) return;
    bool any = false;
    for (const auto& it : g_items) any |= it.charging && !it.full;
    if (g_animateCharging && any) SetTimer(g_wnd, kChargeTimer, 100, nullptr);
    else KillTimer(g_wnd, kChargeTimer);
}

void SetAnimateCharging(bool on) {
    g_animateCharging = on;
    UpdateChargeTimer();
    PaintAll();
    if (g_wnd) Reposition();
}

void SetItems(const std::vector<WidgetItem>& items, const std::wstring& tooltip) {
    g_items = items;
    if (tooltip != g_tipText) {
        g_tipText = tooltip;
        if (g_wnd) SetSummary(g_wnd);
        for (const auto& m : g_mirrors) SetSummary(m.wnd);
    }
    PaintAll();
    Reposition();
    UpdateChargeTimer();
    if (g_cardItem != -1 && g_cardStrip && IsWindow(g_cardStrip)) {  // keep an open card up to date
        if (g_cardItem == kCardMessage ? g_items.empty() : g_cardItem < (int)g_items.size()) ShowCard(g_cardStrip, g_cardItem);
        else HideCard();
    }
}

void SetCardChart(bool chart) {
    g_chartOn = chart;
    if (g_cardItem != -1 && g_cardStrip && IsWindow(g_cardStrip)) ShowCard(g_cardStrip, g_cardItem);
}

void SetLightTheme(bool light) {
    if (g_myFinder) {  // follow the glyphs MyFinder draws, not the Windows theme
        auto foreground = FinderForeground(g_taskbar);
        if (foreground != myfinder::Foreground::Unknown) light = foreground == myfinder::Foreground::Dark;
    }
    g_light = light;
    PaintAll();
    if (g_cardItem != -1 && g_cardStrip && IsWindow(g_cardStrip)) ShowCard(g_cardStrip, g_cardItem);
}

void RefreshAccent() {
    if (g_cardItem != -1 && g_cardStrip && IsWindow(g_cardStrip)) ShowCard(g_cardStrip, g_cardItem);
}

void SetBackground(bool on) {
    g_background = on;
    PaintAll();
}

// One line of text with the strip's content (PR #369, for status bars such as YASB): glyph, level, a bolt
// while charging, "~" for a last known value and "!" when low.
std::wstring ItemsToText(const std::vector<WidgetItem>& items) {
    std::wstring out;
    for (const auto& it : items) {
        if (!out.empty()) out += L"  ";
        out += ItemGlyph(it);
        out += L' ';
        if (it.dim && it.percent >= 0) out += L'~';
        out += !it.text.empty() ? it.text : it.percent >= 0 ? std::to_wstring(it.percent) + L"%" : L"?";
        if (it.charging) {
            out += L' ';
            out += kBolt;
        }
        if (it.low) out += L'!';
    }
    return out;
}

void SetConnectionIcons(bool on) {
    g_connectionIcons = on;
    PaintAll();
    if (g_wnd) Reposition();
}

void SetStyle(Style style) {
    g_style = style;
    PaintAll();
    if (g_wnd) Reposition();
}

void SetShowPercentSign(bool on) {
    g_showPercentSign = on;
    PaintAll();
    if (g_wnd) Reposition();
}

void SetMakeRoom(bool on) {
    g_makeRoom = on;
    g_lastW = -1;  // force a re-position
    if (g_wnd) Reposition();
}

void SetVerticalPlace(VerticalPlace place) {
    g_place = place;
    if (g_wnd) Reposition();
}

bool Vertical() { return g_wnd && g_vertical; }

void ApplyLeftSpot() {
    // The last two: crowding checks the task buttons, and a dragged spot steps around them.
    bool on = g_farLeft || g_beforeApps || g_afterApps || g_ringWhenCrowded || LoadAlong() >= 0;
    AcquireSRWLockExclusive(&g_wbLock);
    g_wbFarLeft = on;  // measure the primary taskbar too
    ReleaseSRWLockExclusive(&g_wbLock);
    if (on && g_wbWake) SetEvent(g_wbWake);  // measure the taskbar now, not in 5 s
    if (g_wnd) Reposition();
}

void SetFarLeft(bool on) {
    g_farLeft = on;
    ApplyLeftSpot();
}

void SetBeforeApps(bool on) {
    g_beforeApps = on;
    ApplyLeftSpot();
}

void SetAfterApps(bool on) {
    g_afterApps = on;
    ApplyLeftSpot();
}

void SetHeightOffset(int px) {
    g_heightOffset = std::clamp(px, -40, 40);
    if (!g_wnd) return;
    Paint();
    PaintAll();
}

void SetRingWhenCrowded(bool on) {
    g_ringWhenCrowded = on;
    if (!on && g_autoRing) {
        g_autoRing = false;
        if (g_wnd) { Paint(); PaintAll(); }
    }
    ApplyLeftSpot();
}

void SetMonitorChoice(const std::wstring& choice) {
    g_choice = choice.empty() ? L"all" : choice;
    SyncMirrors();  // adds, removes or hides strips right away
    if (g_wnd) Reposition();
}

void SetDisplayFusionTaskbars(bool on) {
    g_displayFusion = on;
    SyncMirrors();
    if (g_wnd) Reposition();
}

bool DisplayFusionRunning() { return !DisplayFusionTaskbars(true).empty(); }

int FindMonitor(const std::vector<std::wstring>& ids, const std::wstring& choice) {
    for (size_t i = 0; i < ids.size(); i++)
        if (ids[i] == choice) return (int)i;
    std::wstring model = MonitorModel(choice);
    int found = -1;
    if (!model.empty())
        for (size_t i = 0; i < ids.size(); i++)
            if (MonitorModel(ids[i]) == model) {
                if (found >= 0) return -1;  // two monitors of that model: can't tell which one was chosen
                found = (int)i;
            }
    return found;
}

std::vector<MonitorOption> OtherMonitors() {
    std::vector<MonitorOption> out;
    for (HWND b : SecondaryTaskbars()) out.push_back({ MonitorId(b), MonitorLabel(b) });
    std::sort(out.begin(), out.end(), [](const MonitorOption& a, const MonitorOption& b) { return a.label < b.label; });
    return out;
}

// Other apps can put their own small windows into the taskbar next to the notification area (network
// graphs, countdowns, ...). They are visible child windows of the taskbar owned by neither Explorer nor
// us. Starting at `edge` (where the strip's trailing side would go), steps past every such window packed
// against it, so the strips sit side by side. A window already sitting next to the edge keeps its spot
// and the strip goes beside it. If another app does the same, the first of the two to re-position takes
// the outer spot and the other one then stays put, so they settle within a second.
// Other apps' small widgets on `taskbar` (screen rectangles): the taskbar's own child windows, and (from PR
// #1970) top-level windows of other apps that float over the taskbar, lying entirely inside it (e.g. a monitor
// gadget docked onto the taskbar). Neither Explorer's windows nor our own count.
std::vector<RECT> OtherAppWidgets(HWND taskbar, const RECT& bar, bool vertical) {
    DWORD explorer = 0, pid = 0;
    GetWindowThreadProcessId(taskbar, &explorer);
    const DWORD self = GetCurrentProcessId();
    const LONG span = vertical ? bar.bottom - bar.top : bar.right - bar.left;
    std::vector<RECT> others;
    auto consider = [&](HWND c, bool topLevel) {
        if (!IsWindowVisible(c)) return;
        GetWindowThreadProcessId(c, &pid);
        RECT r;
        if (pid == explorer || pid == self || !GetWindowRect(c, &r) || r.right <= r.left || r.bottom <= r.top) return;
        // A window docked over the taskbar has to be topmost to show there; anything else is just behind it.
        if (topLevel && (!(GetWindowLongW(c, GWL_EXSTYLE) & WS_EX_TOPMOST) || r.left < bar.left || r.right > bar.right ||
                         r.top < bar.top || r.bottom > bar.bottom))
            return;
        if ((vertical ? r.bottom - r.top : r.right - r.left) > span / 3) return;  // not a small widget
        others.push_back(r);
    };
    for (HWND c = GetWindow(taskbar, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) consider(c, false);
    for (HWND w = GetTopWindow(nullptr); w; w = GetWindow(w, GW_HWNDNEXT)) consider(w, true);
    return others;
}

int StepPastOtherWidgets(int edge, const RECT& bar, bool vertical, bool rtl) {
    if (!g_makeRoom || !g_wnd) return edge;
    std::vector<RECT> others = OtherAppWidgets(g_taskbar, bar, vertical);
    for (int pass = 0; pass < 8; pass++) {
        bool moved = false;
        for (const RECT& r : others) {
            if (vertical) {
                if (r.right > bar.left && r.left < bar.right && r.bottom >= edge - Px(16) && r.bottom <= edge + Px(4) &&
                    r.top < edge)
                    edge = r.top, moved = true;
            } else if (r.bottom > bar.top && r.top < bar.bottom) {
                if (!rtl && r.right >= edge - Px(16) && r.right <= edge + Px(4) && r.left < edge)
                    edge = r.left, moved = true;
                else if (rtl && r.left <= edge + Px(16) && r.left >= edge - Px(4) && r.right > edge)
                    edge = r.right, moved = true;
            }
        }
        if (!moved) break;
    }
    return edge;
}

std::wstring MonitorIdAt(POINT pt) {
    HWND under = GetAncestor(WindowFromPoint(pt), GA_ROOT);
    wchar_t cls[32] = {};
    if (!under || !GetClassNameW(under, cls, ARRAYSIZE(cls))) return L"";
    if (wcscmp(cls, L"Shell_TrayWnd") && wcscmp(cls, L"Shell_SecondaryTrayWnd") && !(g_displayFusion && IsDisplayFusionTaskbar(under)))
        return L"";
    return MonitorId(under);
}

int TaskbarCount() { return 1 + (int)SecondaryTaskbars().size(); }

bool Reposition() {
    if (!Alive()) return false;
    if (g_dragging) return true;  // the mouse places the strip until the drop
    SyncMirrors();
    if (g_primaryHidden) return true;  // only another monitor's taskbar shows the strip
    if (g_myFinder) {
        if (Dpi() != g_lastDpi) { g_lastDpi = Dpi(); Paint(); }
        auto foreground = FinderForeground(g_taskbar);
        if (foreground != myfinder::Foreground::Unknown && g_light != (foreground == myfinder::Foreground::Dark)) {
            g_light = foreground == myfinder::Foreground::Dark;
            Paint();
        }
        RECT bar{};
        const auto now = GetTickCount64();
        const bool keepPlacement = IsWindowVisible(g_wnd) && g_lastValidFinderPlacement && now - g_lastValidFinderPlacement < 400;
        if (!GetClientRect(g_taskbar, &bar) || !IsWindowVisible(g_taskbar) || IsIconic(g_taskbar) || bar.right <= 0 ||
            bar.bottom <= 0) {
            if (!keepPlacement && IsWindowVisible(g_wnd)) ShowWindow(g_wnd, SW_HIDE);
            return true;
        }
        if (!g_painted || bar.bottom != g_size.cy) Paint();
        RECT screenBar;
        GetWindowRect(g_taskbar, &screenBar);
        int edge = FinderEdge(g_taskbar, screenBar);
        int left = edge - g_size.cx - Px(8);
        if (edge < 0 || left < 0) {  // not sampled yet, or no indicators found: stay hidden
            if (!keepPlacement && IsWindowVisible(g_wnd)) ShowWindow(g_wnd, SW_HIDE);
            return true;
        }
        g_lastValidFinderPlacement = now;
        POINT origin{ left, 0 };
        ClientToScreen(g_taskbar, &origin);
        const bool hostTopmost = (GetWindowLongPtrW(g_taskbar, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        const bool stripTopmost = (GetWindowLongPtrW(g_wnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
        if (hostTopmost != stripTopmost)
            SetWindowPos(g_wnd, hostTopmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        HWND above = GetWindow(g_taskbar, GW_HWNDPREV);
        UINT flags = SWP_NOACTIVATE | SWP_NOOWNERZORDER;
        if (!IsWindowVisible(g_wnd)) flags |= SWP_SHOWWINDOW;
        if (!FinderAboveStrip()) flags |= SWP_NOZORDER;
        else if (!above || ((GetWindowLongPtrW(above, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0) != hostTopmost)
            above = hostTopmost ? HWND_TOPMOST : HWND_TOP;
        RECT current{};
        GetWindowRect(g_wnd, &current);
        if (current.left == origin.x && current.top == origin.y) flags |= SWP_NOMOVE;
        if (current.right - current.left == g_size.cx && current.bottom - current.top == g_size.cy) flags |= SWP_NOSIZE;
        // An unchanged visible strip needs no window-manager transaction.
        if ((flags & (SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER)) != (SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER) ||
            (flags & SWP_SHOWWINDOW))
            SetWindowPos(g_wnd, above, origin.x, origin.y, g_size.cx, g_size.cy, flags);
        return true;
    }
    RECT bar{}, client{};
    if (!GetWindowRect(g_taskbar, &bar) || !GetClientRect(g_taskbar, &client)) return true;
    int clientW = client.right - client.left, clientH = client.bottom - client.top;
    if (clientW <= 0 || clientH <= 0) return true;  // taskbar not laid out yet
    // The taskbar can be moved between a horizontal and a vertical edge while the app runs.
    bool vertical = bar.bottom - bar.top > bar.right - bar.left;
    int dpi = Dpi();
    if (!g_painted || g_size.cx <= 0 || g_size.cy <= 0 || dpi != g_lastDpi || vertical != g_vertical ||
        g_paintedBarClient.cx != clientW || g_paintedBarClient.cy != clientH) {
        g_lastDpi = dpi;
        g_vertical = vertical;
        Paint();
    }
    if (!g_painted || g_size.cx <= 0 || g_size.cy <= 0) return true;
    RECT dragged{};
    if (DraggedRect(g_taskbar, g_size, dragged)) {  // dropped there with the mouse
        ReserveBottom(0);
        if (g_fill || g_autoRing) {
            g_fill = g_autoRing = false;
            Paint();
            return true;  // placed on the next pass, at the new size
        }
        POINT p = DraggedClientPos(g_taskbar, dragged, g_size, vertical);
        const int along = vertical ? p.y : p.x;
        // Windows 10: the task buttons stop short of the strip when it sits among them.
        if (!vertical && g_rebar && IsWindow(g_rebar) && !(GetWindowLongW(g_taskbar, GWL_EXSTYLE) & WS_EX_LAYOUTRTL)) {
            RECT rr;
            GetWindowRect(g_rebar, &rr);
            POINT tl{ rr.left, rr.top };
            ScreenToClient(g_taskbar, &tl);
            if (tl.x + (rr.right - rr.left) > p.x && p.x > tl.x) MoveWindow(g_rebar, tl.x, tl.y, p.x - tl.x, rr.bottom - rr.top, TRUE);
        }
        bool covered = CoveredByOthers(g_wnd);
        const int len = vertical ? g_size.cy : g_size.cx;
        if (!covered && Shown(g_wnd) && EqualRect(&bar, &g_lastBar) && g_lastW == len && g_lastLeft == along) return true;
        g_lastBar = bar;
        g_lastTray = RECT{};
        g_lastW = len;
        g_lastLeft = along;
        SetWindowPos(g_wnd, HWND_TOP, p.x, p.y, g_size.cx, g_size.cy, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        return true;
    }
    HWND tray = FindWindowExW(g_taskbar, nullptr, L"TrayNotifyWnd", nullptr);
    RECT tr{};
    if (!tray || !GetWindowRect(tray, &tr)) return true;
    if (tr.right <= tr.left || tr.bottom <= tr.top) return true;
    if (tr.right <= bar.left || tr.left >= bar.right || tr.bottom <= bar.top || tr.top >= bar.bottom)
        return true;
    if (g_vertical) {
        // Left or right taskbar (PR #321): the column sits just above the notification area, centred in
        // the bar's width.
        POINT anchor{ bar.left, StepPastOtherWidgets(tr.top, bar, true, false) };
        ScreenToClient(g_taskbar, &anchor);
        int top = anchor.y - g_size.cy - Px(2);
        DWORD offset = 0, osz = sizeof(offset);
        if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\WirelessBattery", L"TaskbarOffset", RRF_RT_REG_DWORD, nullptr, &offset,
                         &osz) == ERROR_SUCCESS)
            top -= Px((int)offset);
        top = std::clamp(top, 0, (int)std::max<LONG>(0, client.bottom - g_size.cy));
        // Windows 11: the centred task list grows down to the tray and would end up under the column.
        // When that happens, move to the free end of the bar above the first button, if the column fits.
        // The menu can also pin the column to the top, keep it above the tray, or give it the bottom of the bar.
        AcquireSRWLockShared(&g_wbLock);
        Column col = g_column;
        ReleaseSRWLockShared(&g_wbLock);
        bool bottom = g_place == widget::VerticalPlace::Bottom && !g_rebar && g_size.cy > 0 &&
                      g_size.cy < client.bottom / 2;
        bool wasReserved = g_reserved;  // the content has had a pass to move up
        ReserveBottom(bottom ? g_size.cy : 0);
        COLORREF fill = 0;
        bool sampled = bottom && wasReserved && SampleBarColor(bar, bar.bottom - g_size.cy, fill);
        bool changed = sampled && (!g_fill || abs(GetRValue(fill) - GetRValue(g_fillColor)) > 4 ||
                                   abs(GetGValue(fill) - GetGValue(g_fillColor)) > 4 ||
                                   abs(GetBValue(fill) - GetBValue(g_fillColor)) > 4);
        if (changed || (!bottom && g_fill)) {
            g_fill = bottom;
            g_fillColor = fill;
            Paint();
        }
        if (bottom) {
            top = client.bottom - g_size.cy;
        } else if (g_place == widget::VerticalPlace::Top) {
            top = 0;
        } else if (g_place == widget::VerticalPlace::Auto && !g_rebar && col.bar == g_taskbar && col.measured &&
                   col.any) {
            POINT first{ bar.left, col.top }, last{ bar.left, col.bottom };
            ScreenToClient(g_taskbar, &first);
            ScreenToClient(g_taskbar, &last);
            if (last.y > top && first.y < top + g_size.cy && g_size.cy + Px(2) <= first.y) top = 0;
        }
        int left = (int)std::max<LONG>(0, (client.right - g_size.cx) / 2);
        // Windows 10: shorten the task-button area when it would reach behind the column.
        if (g_rebar && IsWindow(g_rebar)) {
            RECT rr{};
            GetWindowRect(g_rebar, &rr);
            POINT tl{ rr.left, rr.top };
            ScreenToClient(g_taskbar, &tl);
            if (tl.y < top && tl.y + (rr.bottom - rr.top) > top)
                MoveWindow(g_rebar, tl.x, tl.y, rr.right - rr.left, top - tl.y, TRUE);
        }
        bool covered = CoveredByOthers(g_wnd);
        if (!covered && Shown(g_wnd) && EqualRect(&tr, &g_lastTray) && EqualRect(&bar, &g_lastBar) &&
            g_lastW == g_size.cy && g_lastLeft == top)
            return true;
        g_lastTray = tr;
        g_lastBar = bar;
        g_lastW = g_size.cy;
        g_lastLeft = top;
        SetWindowPos(g_wnd, HWND_TOP, left, top, g_size.cx, g_size.cy, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        return true;
    }
    ReserveBottom(0);  // the taskbar was moved from a vertical edge to a horizontal one
    if (g_fill) { g_fill = false; Paint(); }
    // Right-to-left Windows (Hebrew, Arabic) mirrors the taskbar: client x runs from the screen's right
    // edge, so a window's client-space left edge is its screen-space right edge.
    bool rtl = GetWindowLongW(g_taskbar, GWL_EXSTYLE) & WS_EX_LAYOUTRTL;
    int edge = rtl ? tr.right : tr.left;  // screen x we sit next to
    // Windows 10: News and Interests / Weather sits immediately left of the tray. The window that hosts it
    // depends on the build: ShellFeedsTaskbarViewWindow on some, DynamicContent2 on others (e.g. 19045,
    // where the search highlights button is DynamicContent1). Both are direct children of the taskbar and
    // only a visible one counts. Its rectangle is read on every pass because the weather text changes its
    // width, so the widget follows it.
    if (!rtl)
        for (const wchar_t* cls : { L"ShellFeedsTaskbarViewWindow", L"DynamicContent2" }) {
            HWND feeds = FindWindowExW(g_taskbar, nullptr, cls, nullptr);
            if (!feeds || !IsWindowVisible(feeds)) continue;
            RECT fr;
            GetWindowRect(feeds, &fr);
            if (fr.left < edge && fr.right > fr.left) edge = fr.left;
        }
    // Step past the Widgets button when it sits where we would go.
    RECT wb = WidgetsButtonRect();
    if (wb.right > wb.left && wb.top < bar.bottom && wb.bottom > bar.top &&
        (rtl ? wb.left < edge + g_size.cx + Px(2) && wb.right > edge : wb.right > edge - g_size.cx - Px(2) && wb.left < edge))
        edge = rtl ? wb.right : wb.left;
    edge = StepPastOtherWidgets(edge, bar, false, rtl);
    POINT p{ edge, bar.top };
    ScreenToClient(g_taskbar, &p);
    int left = p.x - g_size.cx - Px(2);
    g_anchorLeft = left;

    // Optional user override in DPI-independent pixels (e.g. for custom padding).
    DWORD customOffset = 0, sz = sizeof(customOffset);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\WirelessBattery", L"TaskbarOffset",
                     RRF_RT_REG_DWORD, nullptr, &customOffset, &sz) == ERROR_SUCCESS) {
        left -= Px((int)customOffset);
    }

    // Clamp only out-of-range positions. At x=0 the widget can be obscured by Start/XAML,
    // so prefer its previous valid position or the space beside a normally anchored tray (#2993).
    RECT taskbarClient{};
    if (GetClientRect(g_taskbar, &taskbarClient)) {
        left = RecoverHorizontalWidgetX(left, g_size.cx, taskbarClient.right - taskbarClient.left,
                                        tr.right - tr.left, g_lastLeft, Px(2));
    } else if (left < 0 && g_lastLeft >= 0) {
        left = g_lastLeft;
    }

    int farX = 0;
    bool atFarLeft = !rtl && (g_farLeft || g_beforeApps || g_afterApps) && FarLeftX(g_taskbar, g_size.cx, farX);
    // Not enough room: the strip would reach over the task buttons. The narrower ring style is used until there is
    // room again for the chosen style (with some slack, so it does not flip back and forth).
    if (!rtl && !atFarLeft && g_ringWhenCrowded && g_style == widget::Style::Icon) {
        int tasksRight = INT_MIN;
        AcquireSRWLockShared(&g_wbLock);
        for (const auto& sp : g_spans)
            if (sp.bar == g_taskbar && sp.measured && sp.hasTasks) tasksRight = sp.tasksRight;
        ReleaseSRWLockShared(&g_wbLock);
        if (tasksRight != INT_MIN) {
            POINT tp{ tasksRight, bar.top };
            ScreenToClient(g_taskbar, &tp);
            int fullLeft = left + g_size.cx - std::max<int>(g_fullWidth, (int)g_size.cx);
            bool crowded = left < tp.x + Px(2);
            bool roomy = fullLeft >= tp.x + Px(16);
            if (!g_autoRing && crowded) { g_autoRing = true; Paint(); PaintAll(); return true; }
            if (g_autoRing && roomy) { g_autoRing = false; Paint(); PaintAll(); return true; }
        }
    } else if (g_autoRing && (g_style != widget::Style::Icon || !g_ringWhenCrowded)) {
        g_autoRing = false;
    }
    if (atFarLeft) {
        POINT fp{ farX, bar.top };
        ScreenToClient(g_taskbar, &fp);
        left = fp.x;
    }

    // Windows 10: Explorer re-expands the task buttons on its own layout passes; narrow them again.
    if (!atFarLeft && g_rebar && IsWindow(g_rebar)) {
        RECT rr;
        GetWindowRect(g_rebar, &rr);
        POINT tl{ rtl ? rr.right : rr.left, rr.top };
        ScreenToClient(g_taskbar, &tl);
        if (tl.x + (rr.right - rr.left) > left && left > tl.x)
            MoveWindow(g_rebar, tl.x, tl.y, left - tl.x, rr.bottom - rr.top, TRUE);
    }

    // Keep us above the taskbar's own content (our sibling windows).
    bool covered = CoveredByOthers(g_wnd);
    if (!covered && Shown(g_wnd) && EqualRect(&tr, &g_lastTray) && EqualRect(&bar, &g_lastBar) &&
        EqualRect(&wb, &g_lastWidgets) && g_lastW == g_size.cx && g_lastLeft == left)
        return true;
    g_lastTray = tr;
    g_lastWidgets = wb;
    g_lastBar = bar;
    g_lastW = g_size.cx;
    g_lastLeft = left;
    SetWindowPos(g_wnd, HWND_TOP, left, 0, g_size.cx, g_size.cy, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    return true;
}

// ---- for other strips on the taskbar (the Now Playing strip) ----------------------------------------------------

void MeasureTaskbars(const std::vector<HWND>& bars) {
    AcquireSRWLockExclusive(&g_wbLock);
    bool changed = g_wbExtra != bars;
    g_wbExtra = bars;
    ReleaseSRWLockExclusive(&g_wbLock);
    if (!bars.empty()) StartLookupThread();
    if (changed && g_wbWake) SetEvent(g_wbWake);  // measure the new taskbars now, not in a few seconds
}

bool CoveredByOthers(HWND w) {
    const DWORD self = GetCurrentProcessId();
    for (HWND above = GetWindow(w, GW_HWNDPREV); above; above = GetWindow(above, GW_HWNDPREV)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(above, &pid);
        if (pid != self) return true;
    }
    return false;
}

bool ReadBar(HWND bar, strip_place::Taskbar& out, bool withStrips) {
    RECT br{};
    if (!bar || !IsWindow(bar) || !IsWindowVisible(bar) || !GetWindowRect(bar, &br) || br.right <= br.left || br.bottom <= br.top)
        return false;
    auto conv = [](const RECT& r) { return strip_place::Rect{ r.left, r.top, r.right, r.bottom }; };
    out = strip_place::Taskbar{};
    out.bar = conv(br);
    const bool v = out.vertical = IsVertical(br);
    out.rtl = !v && (GetWindowLongW(bar, GWL_EXSTYLE) & WS_EX_LAYOUTRTL) != 0;
    // The far end of the bar from `at` on (the clock / notification area and everything after it).
    auto trayFrom = [&](int at) {
        out.hasTray = true;
        out.tray = v ? strip_place::Rect{ br.left, at, br.right, br.bottom }
                 : out.rtl ? strip_place::Rect{ br.left, br.top, at, br.bottom } : strip_place::Rect{ at, br.top, br.right, br.bottom };
    };
    const UINT dpi = GetDpiForWindow(bar);
    const int endInset = MulDiv(8, dpi ? (int)dpi : 96, 96);
    const int barEnd = v ? br.bottom - endInset : out.rtl ? br.left + endInset : br.right - endInset;
    // The notification area: a real window on the main taskbar (and on StartAllBack's secondary ones).
    HWND tray = FindWindowExW(bar, nullptr, L"TrayNotifyWnd", nullptr);
    RECT tr{};
    if (tray && IsWindowVisible(tray) && GetWindowRect(tray, &tr) && tr.right > tr.left && tr.bottom > tr.top) {
        out.hasTray = true;
        out.tray = conv(tr);
    } else if (!IsXamlTaskbar(bar)) {  // Windows 10 secondary taskbar: the clock is a child window (absent when off)
        HWND clock = FindWindowExW(bar, nullptr, L"ClockButton", nullptr);
        RECT cr{};
        trayFrom(clock && IsWindowVisible(clock) && GetWindowRect(clock, &cr) ? (v ? cr.top : out.rtl ? cr.right : cr.left) : barEnd);
    }
    // Windows 11 keeps its buttons in XAML: the lookup thread's last UI Automation reading (none on Windows 10,
    // where the task buttons are not known and "after the apps" falls back to next to the levels).
    AcquireSRWLockShared(&g_wbLock);
    for (const auto& s : g_spans)
        if (s.bar == bar && s.measured) {
            if (!out.hasTray) trayFrom(!s.hasClock ? barEnd : out.rtl ? s.clockRight : s.clockLeft);
            if (s.hasApps) {
                out.hasApps = true;
                out.apps = v ? strip_place::Rect{ br.left, s.appsLo, br.right, s.appsHi } : strip_place::Rect{ s.appsLo, br.top, s.appsHi, br.bottom };
            }
            if (s.hasWidgets) out.others.push_back(conv(s.widgets));
        }
    ReleaseSRWLockShared(&g_wbLock);
    if (bar == g_taskbar) {
        RECT wb = WidgetsButtonRect();
        if (wb.right > wb.left) out.others.push_back(conv(wb));
    }
    // Windows 10 News and Interests / weather, next to the tray.
    for (const wchar_t* cls : { L"ShellFeedsTaskbarViewWindow", L"DynamicContent2" }) {
        HWND feeds = FindWindowExW(bar, nullptr, cls, nullptr);
        RECT fr{};
        if (feeds && IsWindowVisible(feeds) && GetWindowRect(feeds, &fr) && fr.right > fr.left) out.others.push_back(conv(fr));
    }
    // Windows 10's Start button is a window of its own (Windows 11's is in the apps measured above).
    if (!IsXamlTaskbar(bar)) {
        HWND start = FindWindowExW(bar, nullptr, L"Start", nullptr);
        RECT sr{};
        if (start && IsWindowVisible(start) && GetWindowRect(start, &sr) && sr.right > sr.left) out.others.push_back(conv(sr));
    }
    // The battery strip (or its copy on this monitor's taskbar), and other apps' widgets while "Make room" is on.
    for (HWND c = withStrips ? FindWindowExW(bar, nullptr, kClass, nullptr) : nullptr; c; c = FindWindowExW(bar, c, kClass, nullptr)) {
        RECT r{};
        if (IsWindowVisible(c) && GetWindowRect(c, &r) && r.right > r.left) out.others.push_back(conv(r));
    }
    if (g_makeRoom)
        for (const RECT& r : OtherAppWidgets(bar, br, v)) out.others.push_back(conv(r));
    return true;
}

bool ReadTaskbar(HWND bar, strip_place::Taskbar& out) { return ReadBar(bar, out, true); }

void ClearDraggedSpot() {
    if (LoadAlong() < 0) return;
    SaveAlong(-1);
    g_lastW = -1;
    for (auto& m : g_mirrors) m.lastLeft = INT_MIN;
    ApplyLeftSpot();
}

bool HasDraggedSpot() { return LoadAlong() >= 0; }

const std::wstring& MonitorChoice() { return g_choice; }

std::vector<HWND> OtherTaskbars() { return SecondaryTaskbars(); }

std::wstring MonitorIdOf(HMONITOR mon) { return MonitorId(mon); }

std::wstring TaskbarMonitorId(HWND bar) { return MonitorId(bar); }

bool AccentColor(COLORREF& c) {
    Rgb rgb{};
    if (!TaskbarAccent(rgb)) return false;
    c = RGB(rgb.r, rgb.g, rgb.b);
    return true;
}

}  // namespace widget
