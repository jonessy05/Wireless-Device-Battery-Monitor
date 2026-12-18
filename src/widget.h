#pragma once
// A small transparent strip on the taskbar, just left of the notification area, showing
// "[icon] 30%  [icon] 93%". Implemented as a layered child window of the taskbar (Shell_TrayWnd), with a
// copy on each secondary-monitor taskbar (Shell_SecondaryTrayWnd) next to its clock.
#include <windows.h>
#include <string>
#include <vector>
#include "brands.h"
#include "devices.h"
#include "strip_place.h"

struct WidgetItem {
    DeviceKind kind = DeviceKind::Other;
    int  percent  = -1;     // -1 = unknown
    std::wstring text;      // shown instead of the percentage when set (coarse levels like "Low")
    int  budLeft  = -1;     // earbuds: each one's level, drawn as "[left bud] 80 [right bud] 75" (-1 = none)
    int  budRight = -1;
    int  budCase  = -1;     // the charging case, drawn after the buds when known
    bool charging = false;
    bool full     = false;  // on power and fully charged: a green check mark instead of the bolt
    bool dim      = false;  // asleep / stale value
    bool low      = false;
    bool bluetooth = false;  // picks the Bluetooth icon when the device type is unknown
    bool wirelessLink = false;  // on a 2.4 GHz receiver: small wireless mark after the level (opt-in, PR #2277)
    int link = 0;           // connection mark after the level (opt-in): 0 none, 1 2.4 GHz receiver, 2 Bluetooth, 3 USB cable
    int color = -1;         // the device's own icon colour 0xRRGGBB; -1 = automatic (taskbar text, or the brand's)
    bool glow = false;      // soft glow around the icon in its colour (the device's choice)
    std::wstring iconFile;  // the device's own icon (image file) instead of the glyph; empty = the glyph
    std::vector<std::wstring> hiddenOn;  // ids of monitors (MonitorIdAt) whose taskbar leaves this device out
    std::wstring label;      // tiny caption on the icon; set only when two devices of one kind are shown
    Accent accent  = Accent::None;  // brand color for the icon, its glow and the level bar
    // Shown in the card that opens when the mouse rests on this device in the strip.
    std::wstring name;               // display name (custom name when renamed)
    std::wstring status;             // "49%, charging", "asleep" ...
    std::vector<std::wstring> info;  // extra lines: estimated time to empty, connection
    // Recorded levels of the last 24 hours for the card's small chart: {seconds ago (<= 0), percent}.
    std::vector<std::pair<long long, int>> trend;
    double hoursLeft = -1;      // estimated time to empty (the chart's dashed forecast), -1 = none
    std::wstring hoursLeftText; // the same, formatted ("~3 d 4 h")
    wchar_t glyph = 0;          // icon instead of the device kind's (the microphone status item)
    bool alert = false;         // icon and text in red (microphone muted)
    int clickId = 0;            // reported with a left click on this item (wParam of the click message); 0 = a device
};

namespace widget {
// Experimental MyDockFinder host (PR #251): the strip follows MyFinder's right-hand system indicators
// instead of sitting on the Windows taskbar. Destroys the current strip; Create() makes the new one.
void SetMyFinder(bool on);
bool HasMyFinder();
// The Segoe Fluent Icons glyph the strip uses for a kind of device (also used by the menu).
wchar_t DeviceGlyph(DeviceKind kind, bool bluetooth);
// Creates the widget on the primary taskbar. Clicks are reported by posting `clickMsg` to `notifyWnd`. A left
// click on a device passes 1 + its index as wParam, on an item with a clickId that id; 0 opens the menu.
bool Create(HINSTANCE inst, HWND notifyWnd, UINT clickMsg, UINT hoverMsg, bool lightTheme);
void Destroy();
bool Alive();
// `summary`: every device's level as text, the strip's window name (read by screen readers).
void SetItems(const std::vector<WidgetItem>& items, const std::wstring& summary);
// The 24-hour chart in the card shown when the mouse rests on a device (on by default).
void SetCardChart(bool chart);
void SetLightTheme(bool light);
// Re-reads "Show accent colour on Start and taskbar" and the accent colour: the hover card and the plain tooltip
// take the taskbar's accent colour while it is shown there. Call on WM_SETTINGCHANGE "ImmersiveColorSet".
void RefreshAccent();
// Draws a rounded plate in the taskbar's colours behind the text (kept across Create/Destroy).
void SetBackground(bool on);
// Include '%' after numeric battery levels (kept across Create/Destroy).
void SetShowPercentSign(bool on);
// How each device is drawn (kept across Create/Destroy):
//  * Icon: icon + percentage in one row
//  * CompactPercent: icon above the percentage (no level bar), narrower; only where the taskbar is tall
//    enough, else Icon
//  * CompactBar: the same with the level bar only, no number (a level that is not a number still shows as text)
//  * Ring: the device icon inside a ring that fills with the charge; one-row taskbars only, else Icon
// The values are stored in the settings.
enum class Style { Icon = 0, CompactPercent = 1, Ring = 2, CompactBar = 3 };
void SetStyle(Style style);
// Small wireless mark after the level of devices on a 2.4 GHz receiver (kept across Create/Destroy).
void SetConnectionIcons(bool on);
// The strip's content as one line of text (glyphs from Segoe Fluent Icons), for `--text`.
std::wstring ItemsToText(const std::vector<WidgetItem>& items);
// A charging device's icon fills green from the bottom in a loop (kept across Create/Destroy).
void SetAnimateCharging(bool on);
// Steps past other apps' widgets in the taskbar (e.g. a network graph or a countdown) that sit where the
// strip would go, so both stay readable (kept across Create/Destroy).
void SetMakeRoom(bool on);
// Where the column sits on a left / right taskbar (kept across Create/Destroy).
// Auto: above the tray, at the top while task buttons reach it. Bottom (Windows 11): at the very bottom,
// with the taskbar's own content (task buttons and tray) moved up to make room.
enum class VerticalPlace { Auto, Top, AboveTray, Bottom };
void SetVerticalPlace(VerticalPlace place);
// True while the widget is on a left / right taskbar.
bool Vertical();
// At the left end of a Windows 11 taskbar (right of the Widgets button) instead of next to the clock, where
// there is room; otherwise next to the clock as usual (kept across Create/Destroy).
void SetFarLeft(bool on);
// Just left of the taskbar apps (Start / Widgets) on a centred Windows 11 taskbar, where there is room;
// otherwise next to the clock as usual (kept across Create/Destroy).
void SetBeforeApps(bool on);
// Just right of the last task button ("next to the icons"), where there is room before the clock; otherwise next
// to the clock as usual (kept across Create/Destroy).
void SetAfterApps(bool on);
// Moves the content up (negative) or down (positive) on a horizontal taskbar, in DPI-independent pixels, -40..40
// (kept across Create/Destroy).
void SetHeightOffset(int px);
// While the strip would cover task buttons, it switches to the narrower ring style, and back once there is room
// (on by default; kept across Create/Destroy).
void SetRingWhenCrowded(bool on);
// The id of the monitor whose taskbar is at `pt` (screen coordinates), or empty when no taskbar is there. Used for
// WidgetItem::hiddenOn.
std::wstring MonitorIdAt(POINT pt);
// Taskbars on screen (the main one plus one per other monitor that shows a taskbar).
int TaskbarCount();
// Which taskbars show the strip: L"all" (default), L"main", or the id of one other monitor from
// OtherMonitors() (then only that monitor shows it). Kept across Create/Destroy.
void SetMonitorChoice(const std::wstring& choice);
// Also treat DisplayFusion's own taskbars (on monitors without a Windows taskbar) as other monitors' taskbars
// (opt-in, off by default; kept across Create/Destroy). Does nothing while DisplayFusion is not running.
void SetDisplayFusionTaskbars(bool on);
// True while DisplayFusion shows at least one of its taskbars (whether or not the option above is on).
bool DisplayFusionRunning();
struct MonitorOption {
    std::wstring id;     // lasting monitor identity, stored in the settings
    std::wstring label;  // "Display 3 (right)"
};
// Index of the chosen monitor in `ids` (MonitorOption::id values), or -1 when it is not connected. A saved id
// that matches no monitor exactly still matches the only connected monitor of the same model: a laptop panel's
// id changes when a MUX / Advanced Optimus switch moves it to the other GPU.
int FindMonitor(const std::vector<std::wstring>& ids, const std::wstring& choice);
// The monitors other than the main one that have a horizontal taskbar (empty with one monitor).
std::vector<MonitorOption> OtherMonitors();
// Dragging a strip with the mouse and dropping it on a taskbar saves that spot (WidgetAlong): every strip then sits
// as near to it as fits, keeping its edge towards the nearer end of the bar still when its length changes
// (WidgetAlongAnchor). Dropped on another monitor's taskbar, the strip moves to that monitor, and MonitorChoice()
// changes (it is saved as WidgetMonitor). The menu's placement options call ClearDraggedSpot().
void ClearDraggedSpot();
bool HasDraggedSpot();
const std::wstring& MonitorChoice();
// Re-checks the taskbar layout and moves the widget if needed; call about once a second.
// Returns false when the taskbar it was attached to is gone.
bool Reposition();

// ---- for other strips on the taskbar (the Now Playing strip) ----
// Reads what is on `bar` (screen coordinates) to place another strip there with strip_place::Place(): the
// notification area / clock, the taskbar apps (Windows 11, from the UI Automation lookup thread), and what must
// stay uncovered: the battery strip, the Widgets button, News and Interests, and other apps' widgets while "Make
// room for other taskbar widgets" is on. Never blocks; false when the taskbar is gone or hidden.
// True when a window of another process sits above `w` among its siblings. BatteryHub's own windows on the same
// taskbar (the battery strip and the Now Playing strip) never count, or each would keep raising itself over the
// other and both would flicker.
bool CoveredByOthers(HWND w);
bool ReadTaskbar(HWND bar, strip_place::Taskbar& out);
// Taskbars the lookup thread measures for ReadTaskbar() (besides the battery strip's own); empty to stop.
void MeasureTaskbars(const std::vector<HWND>& bars);
// The other monitors' taskbars, in the order OtherMonitors() finds them (unsorted).
std::vector<HWND> OtherTaskbars();
// A monitor's lasting id (as OtherMonitors() / FindMonitor() use), for a monitor or a taskbar on it.
std::wstring MonitorIdOf(HMONITOR mon);
std::wstring TaskbarMonitorId(HWND bar);
// The taskbar's accent colour while "Show accent colour on Start and taskbar" is on; false when it is off.
bool AccentColor(COLORREF& c);
}
