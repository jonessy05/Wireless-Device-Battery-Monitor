// Modal prompt in the Windows 11 content-dialog style (see prompt_dialog.h).
//
// The label, the edit box and the buttons are standard controls (keyboard, IME, screen readers and Enter /
// Esc keep working as before); the window around them is drawn with Direct2D: the dialog body, the text
// box frame with its focus line, and the footer behind the buttons. Light / dark theme, the accent colour
// and the DPI (including moving to a monitor with another scale) follow Windows.
#include "prompt_dialog.h"

#include "fluent.h"
#include "i18n.h"
#include "memory_trim.h"

#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace prompt_dialog {
namespace {

using namespace fluent;

constexpr wchar_t kClass[] = L"BatteryHubPromptDialog";
constexpr int kEditId = 100;

struct State {
    Options* options = nullptr;
    HWND label = nullptr, edit = nullptr, error = nullptr, ok = nullptr, cancel = nullptr;
    HFONT font = nullptr;
    HBRUSH bodyBrush = nullptr, footerBrush = nullptr, boxBrush = nullptr;
    COLORREF boxColor = 0;
    Canvas canvas;
    RECT box{};      // the text box frame around the edit, in pixels
    int footerTop = 0;
    bool focused = false, hover = false, trackingMouse = false, accepted = false;
};

State* Get(HWND w) { return reinterpret_cast<State*>(GetWindowLongPtrW(w, GWLP_USERDATA)); }

UINT Dpi(HWND w) {
    const UINT d = GetDpiForWindow(w);
    return d ? d : 96;
}
int Scale(HWND w, float dip) { return static_cast<int>(std::lround(dip * Dpi(w) / 96.f)); }

// The dialog body is the "card" layer and the footer the window background, as in WinUI's ContentDialog.
D2D1_COLOR_F BodyColor() { return g_t.card; }
D2D1_COLOR_F FooterColor() { return g_t.bg; }
D2D1_COLOR_F BoxColor(const State& s) {
    if (g_light) return s.focused ? Hex(0xFFFFFF) : s.hover ? Hex(0xF6F6F6) : Hex(0xFBFBFB);
    return s.focused ? Hex(0x1F1F1F) : s.hover ? Hex(0x383838) : Hex(0x323232);
}

void ResetBrushes(State& s) {
    for (HBRUSH* b : { &s.bodyBrush, &s.footerBrush, &s.boxBrush })
        if (*b) {
            DeleteObject(*b);
            *b = nullptr;
        }
}

HBRUSH BodyBrush(State& s) {
    if (!s.bodyBrush) s.bodyBrush = CreateSolidBrush(ToColorRef(BodyColor()));
    return s.bodyBrush;
}
HBRUSH FooterBrush(State& s) {
    if (!s.footerBrush) s.footerBrush = CreateSolidBrush(ToColorRef(FooterColor()));
    return s.footerBrush;
}
HBRUSH BoxBrush(State& s) {
    const COLORREF c = ToColorRef(BoxColor(s));
    if (!s.boxBrush || c != s.boxColor) {
        if (s.boxBrush) DeleteObject(s.boxBrush);
        s.boxBrush = CreateSolidBrush(c);
        s.boxColor = c;
    }
    return s.boxBrush;
}

std::wstring WindowText(HWND h) {
    const int n = GetWindowTextLengthW(h);
    std::vector<wchar_t> buf(static_cast<size_t>(n) + 1, 0);
    GetWindowTextW(h, buf.data(), n + 1);
    return buf.data();
}

// Height of `text` wrapped to `width` pixels in the dialog font (at least one line).
int TextHeight(HWND w, HFONT font, const std::wstring& text, int width) {
    HDC dc = GetDC(w);
    HGDIOBJ old = SelectObject(dc, font);
    RECT r{ 0, 0, width, 0 };
    DrawTextW(dc, text.empty() ? L"Ag" : text.c_str(), -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
    TEXTMETRICW tm{};
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    ReleaseDC(w, dc);
    return std::max<int>(r.bottom, tm.tmHeight);
}

int TextWidth(HWND w, HFONT font, const std::wstring& text) {
    HDC dc = GetDC(w);
    HGDIOBJ old = SelectObject(dc, font);
    SIZE sz{};
    GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &sz);
    SelectObject(dc, old);
    ReleaseDC(w, dc);
    return sz.cx;
}

// Places the controls for the window's DPI and returns the client height they need.
int Layout(HWND w, State& s) {
    const int pad = Scale(w, 24.f), width = Scale(w, 440.f), inner = width - 2 * pad;
    int y = Scale(w, 22.f);
    const int labelH = TextHeight(w, s.font, WindowText(s.label), inner);
    MoveWindow(s.label, pad, y, inner, labelH, FALSE);
    y += labelH + Scale(w, 8.f);

    const int boxH = Scale(w, 32.f), lineH = TextHeight(w, s.font, L"", inner);
    s.box = RECT{ pad, y, pad + inner, y + boxH };
    MoveWindow(s.edit, pad + Scale(w, 11.f), y + (boxH - lineH) / 2, inner - Scale(w, 22.f), lineH, FALSE);
    y += boxH;

    const std::wstring error = WindowText(s.error);
    if (!error.empty()) {
        y += Scale(w, 6.f);
        const int errorH = TextHeight(w, s.font, error, inner);
        MoveWindow(s.error, pad, y, inner, errorH, FALSE);
        ShowWindow(s.error, SW_SHOWNA);
        y += errorH;
    } else {
        ShowWindow(s.error, SW_HIDE);
    }
    y += Scale(w, 24.f);

    s.footerTop = y;
    const int buttonH = Scale(w, 32.f), gap = Scale(w, 8.f);
    const int textW = std::max(TextWidth(w, s.font, WindowText(s.ok)), TextWidth(w, s.font, WindowText(s.cancel)));
    const int buttonW = std::min(std::max(Scale(w, 104.f), textW + Scale(w, 32.f)), (inner - gap) / 2);
    const int by = y + Scale(w, 20.f);
    MoveWindow(s.cancel, pad + inner - buttonW, by, buttonW, buttonH, FALSE);
    MoveWindow(s.ok, pad + inner - 2 * buttonW - gap, by, buttonW, buttonH, FALSE);
    InvalidateRect(w, nullptr, TRUE);
    return by + buttonH + Scale(w, 20.f);
}

// Resizes the window to fit the layout, keeping its top-left corner (or centring it on `work`).
void Fit(HWND w, State& s, const RECT* work) {
    const UINT dpi = Dpi(w);
    RECT r{ 0, 0, Scale(w, 440.f), Layout(w, s) };
    const DWORD style = static_cast<DWORD>(GetWindowLongW(w, GWL_STYLE)), ex = static_cast<DWORD>(GetWindowLongW(w, GWL_EXSTYLE));
    AdjustWindowRectExForDpi(&r, style, FALSE, ex, dpi);
    const int ww = r.right - r.left, wh = r.bottom - r.top;
    RECT now{};
    GetWindowRect(w, &now);
    int x = now.left, y = now.top;
    if (work) {
        x = std::max<int>(work->left, work->left + (work->right - work->left - ww) / 2);
        y = std::max<int>(work->top, work->top + (work->bottom - work->top - wh) / 2);
    }
    SetWindowPos(w, nullptr, x, y, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
}

void SetFonts(HWND w, State& s) {
    if (s.font) DeleteObject(s.font);
    s.font = controls::MakeFont(w, 14.f);
    for (HWND c : { s.label, s.edit, s.error, s.ok, s.cancel }) SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(s.font), FALSE);
}

void ApplyTheme(HWND w, State& s) {
    LoadTheme(AppsUseLightTheme());
    ResetBrushes(s);
    controls::ThemeControls(w);
}

// The body and footer, for the window itself and for the themed buttons' parent background.
void PaintBackground(HWND w, State& s, HDC dc) {
    RECT rc{};
    GetClientRect(w, &rc);
    RECT body = rc, footer = rc;
    body.bottom = footer.top = s.footerTop;
    FillRect(dc, &body, BodyBrush(s));
    FillRect(dc, &footer, FooterBrush(s));
}

void Paint(HWND w, State& s) {
    PAINTSTRUCT ps{};
    BeginPaint(w, &ps);
    if (s.canvas.Begin(w)) {
        const D2D1_SIZE_F size = Size();
        const D2D1_COLOR_F body = BodyColor();
        Rt()->Clear(&body);
        const float footerTop = s.canvas.ToDip(s.footerTop);
        Fill(R(0, footerTop, size.width, size.height), FooterColor());
        HLine(0, size.width, footerTop, g_t.stroke);
        // The text box: a rounded field with a bottom line, in the accent colour and thicker while typing.
        const D2D1_RECT_F box = R(s.canvas.ToDip(s.box.left), s.canvas.ToDip(s.box.top), s.canvas.ToDip(s.box.right),
                                  s.canvas.ToDip(s.box.bottom));
        Fill(box, BoxColor(s), 4.f);
        Outline(box, g_light ? Hex(0x000000, 0.08f) : Hex(0xFFFFFF, 0.08f), 4.f, Px());
        const D2D1_RECT_F clip = R(box.left, box.bottom - 6.f, box.right, box.bottom);
        Rt()->PushAxisAlignedClip(&clip, D2D1_ANTIALIAS_MODE_ALIASED);
        const float line = s.focused ? 2.f : Px();
        D2D1_ROUNDED_RECT rr{ R(box.left, box.top, box.right, box.bottom), 4.f, 4.f };
        SetColor(s.focused ? g_t.accent : (g_light ? Hex(0x000000, 0.45f) : Hex(0xFFFFFF, 0.55f)));
        Rt()->FillRoundedRectangle(&rr, Brush());
        rr.rect = R(box.left, box.top - line, box.right, box.bottom - line);  // the field again, raised by the line
        SetColor(BoxColor(s));
        Rt()->FillRoundedRectangle(&rr, Brush());
        Rt()->PopAxisAlignedClip();
        if (!s.canvas.End()) InvalidateRect(w, nullptr, FALSE);
    }
    EndPaint(w, &ps);
}

void Accept(HWND w, State& s) {
    const std::wstring text = WindowText(s.edit);
    const std::wstring problem = s.options->check ? s.options->check(text) : std::wstring();
    if (!problem.empty()) {
        SetWindowTextW(s.error, problem.c_str());
        Fit(w, s, nullptr);
        MessageBeep(MB_ICONWARNING);
        SetFocus(s.edit);
        SendMessageW(s.edit, EM_SETSEL, 0, -1);
        return;
    }
    s.options->text = text;
    s.accepted = true;
    DestroyWindow(w);
}

LRESULT CALLBACK Proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        SetWindowLongPtrW(w, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams));
        return DefWindowProcW(w, msg, wp, lp);
    }
    State* s = Get(w);
    if (!s) return DefWindowProcW(w, msg, wp, lp);
    switch (msg) {
        case WM_CREATE: {
            HINSTANCE inst = GetModuleHandleW(nullptr);
            s->canvas.SetDpi(static_cast<float>(Dpi(w)));
            auto make = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int id) {
                return CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, 0, 0, 10, 10, w,
                                       reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), inst, nullptr);
            };
            s->label = make(L"STATIC", s->options->label.c_str(), SS_NOPREFIX, -1);
            s->edit = make(L"EDIT", s->options->text.c_str(), WS_TABSTOP | ES_AUTOHSCROLL, kEditId);
            s->error = make(L"STATIC", L"", SS_NOPREFIX, -1);
            s->ok = make(L"BUTTON", T(L"Save"), WS_TABSTOP | BS_DEFPUSHBUTTON, IDOK);
            s->cancel = make(L"BUTTON", T(L"Cancel"), WS_TABSTOP, IDCANCEL);
            SendMessageW(s->edit, EM_SETLIMITTEXT, static_cast<WPARAM>(s->options->maxLength), 0);
            SetFonts(w, *s);
            ApplyTheme(w, *s);
            return 0;
        }
        case WM_SETTINGCHANGE:
            if (lp && !lstrcmpW(reinterpret_cast<LPCWSTR>(lp), L"ImmersiveColorSet")) ApplyTheme(w, *s);
            break;
        case WM_DWMCOLORIZATIONCOLORCHANGED:
            ApplyTheme(w, *s);
            break;
        case WM_DPICHANGED: {
            s->canvas.SetDpi(static_cast<float>(HIWORD(wp)));
            const RECT* r = reinterpret_cast<const RECT*>(lp);
            SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            SetFonts(w, *s);
            Fit(w, *s, nullptr);
            return 0;
        }
        case WM_SIZE:
            s->canvas.Resize(LOWORD(lp), HIWORD(lp));
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        case WM_ERASEBKGND:   // also what the themed buttons draw behind their rounded corners
        case WM_PRINTCLIENT:
            PaintBackground(w, *s, reinterpret_cast<HDC>(wp));
            return msg == WM_ERASEBKGND ? 1 : 0;
        case WM_PAINT:
            Paint(w, *s);
            return 0;
        case WM_CTLCOLORSTATIC:
            if (reinterpret_cast<HWND>(lp) == s->label || reinterpret_cast<HWND>(lp) == s->error) {
                HDC dc = reinterpret_cast<HDC>(wp);
                SetTextColor(dc, ToColorRef(reinterpret_cast<HWND>(lp) == s->error ? g_t.critical : g_t.text));
                SetBkColor(dc, ToColorRef(BodyColor()));
                return reinterpret_cast<LRESULT>(BodyBrush(*s));
            }
            break;
        case WM_CTLCOLOREDIT: {
            HDC dc = reinterpret_cast<HDC>(wp);
            SetTextColor(dc, ToColorRef(g_t.text));
            SetBkColor(dc, ToColorRef(BoxColor(*s)));
            return reinterpret_cast<LRESULT>(BoxBrush(*s));
        }
        case WM_CTLCOLORBTN: {
            HDC dc = reinterpret_cast<HDC>(wp);
            SetBkColor(dc, ToColorRef(FooterColor()));
            return reinterpret_cast<LRESULT>(FooterBrush(*s));
        }
        case WM_MOUSEMOVE: {
            if (!s->trackingMouse) {
                TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, w, 0 };
                s->trackingMouse = TrackMouseEvent(&tme) != FALSE;
            }
            POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            const bool hover = PtInRect(&s->box, p) != FALSE;
            if (hover != s->hover) {
                s->hover = hover;
                InvalidateRect(w, nullptr, FALSE);
                InvalidateRect(s->edit, nullptr, TRUE);
            }
            return 0;
        }
        case WM_MOUSELEAVE:
            s->trackingMouse = false;
            if (s->hover) {
                s->hover = false;
                InvalidateRect(w, nullptr, FALSE);
                InvalidateRect(s->edit, nullptr, TRUE);
            }
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT && s->hover) {
                SetCursor(LoadCursorW(nullptr, IDC_IBEAM));
                return TRUE;
            }
            break;
        case WM_LBUTTONDOWN: {
            POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            if (PtInRect(&s->box, p)) SetFocus(s->edit);  // the padding around the edit belongs to the text box
            return 0;
        }
        case WM_COMMAND:
            if (LOWORD(wp) == kEditId && (HIWORD(wp) == EN_SETFOCUS || HIWORD(wp) == EN_KILLFOCUS)) {
                s->focused = HIWORD(wp) == EN_SETFOCUS;
                InvalidateRect(w, nullptr, FALSE);
                InvalidateRect(s->edit, nullptr, TRUE);
                return 0;
            }
            if (LOWORD(wp) == kEditId && HIWORD(wp) == EN_CHANGE && GetWindowTextLengthW(s->error)) {
                SetWindowTextW(s->error, L"");  // the message goes once the text changes
                Fit(w, *s, nullptr);
                return 0;
            }
            if (LOWORD(wp) == IDOK) {
                Accept(w, *s);
                return 0;
            }
            if (LOWORD(wp) == IDCANCEL) {
                DestroyWindow(w);
                return 0;
            }
            break;
        case WM_CLOSE:
            DestroyWindow(w);
            return 0;
        case WM_DESTROY:
            s->canvas.Discard();
            ResetBrushes(*s);
            if (s->font) DeleteObject(s->font);
            s->font = nullptr;
            return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

}  // namespace

bool Run(HWND owner, Options& options) {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.hInstance = inst;
    wc.lpfnWndProc = Proc;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    // On the monitor under the mouse: created there first, so the window and its controls get its DPI.
    POINT p{};
    GetCursorPos(&p);
    MONITORINFO mi{ sizeof(mi) };
    RECT work{};
    if (GetMonitorInfoW(MonitorFromPoint(p, MONITOR_DEFAULTTONEAREST), &mi)) work = mi.rcWork;
    else SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);

    State state;
    state.options = &options;
    HWND dialog = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_TOOLWINDOW | (i18n::Rtl() ? WS_EX_LAYOUTRTL : 0), kClass,
                                  options.title.c_str(), WS_CAPTION | WS_SYSMENU | WS_POPUP | WS_CLIPCHILDREN,
                                  work.left + 40, work.top + 40, 300, 200, owner, nullptr, inst, &state);
    if (!dialog) return false;
    Fit(dialog, state, &work);

    const bool ownerEnabled = owner && IsWindowEnabled(owner);
    if (ownerEnabled) EnableWindow(owner, FALSE);
    ShowWindow(dialog, SW_SHOW);
    UpdateWindow(dialog);
    SetForegroundWindow(dialog);
    if (state.edit) {
        SetFocus(state.edit);
        SendMessageW(state.edit, EM_SETSEL, 0, -1);
    }
    MSG msg{};
    while (IsWindow(dialog)) {
        BOOL code = GetMessageW(&msg, nullptr, 0, 0);
        if (code <= 0) {
            if (code == 0) PostQuitMessage(static_cast<int>(msg.wParam));
            break;
        }
        if (!IsDialogMessageW(dialog, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (IsWindow(dialog)) DestroyWindow(dialog);
    if (ownerEnabled) EnableWindow(owner, TRUE);
    memory_trim::Soon();
    return state.accepted;
}

}  // namespace prompt_dialog
