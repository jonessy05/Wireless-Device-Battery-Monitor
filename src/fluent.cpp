// Shared Windows 11 look: palette, Direct2D / DirectWrite helpers and theming for standard controls.
// See fluent.h.
#include "fluent.h"

#include <commctrl.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <ctime>

namespace fluent {

// ---------------- Colours and theme ----------------

D2D1_COLOR_F Hex(UINT32 rgb, float a) {
    return D2D1_COLOR_F{ ((rgb >> 16) & 0xFF) / 255.f, ((rgb >> 8) & 0xFF) / 255.f, (rgb & 0xFF) / 255.f, a };
}
D2D1_COLOR_F Alpha(D2D1_COLOR_F c, float a) {
    c.a = a;
    return c;
}
D2D1_COLOR_F Mix(const D2D1_COLOR_F& a, const D2D1_COLOR_F& b, float t) {
    return D2D1_COLOR_F{ a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t };
}
COLORREF ToColorRef(const D2D1_COLOR_F& c) {
    return RGB((int)std::lround(c.r * 255), (int)std::lround(c.g * 255), (int)std::lround(c.b * 255));
}

Theme g_t;
bool g_light = false;

bool AppsUseLightTheme() {
    DWORD v = 1, sz = sizeof(v);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &v, &sz);
    return v != 0;
}

namespace {
// The Windows accent colour in the shade Windows itself uses for text and fills on this theme:
// AccentPalette holds 8 RGBA entries from lightest to darkest (Light3, Light2, Light1, Accent, Dark1, ...).
bool SystemAccent(bool light, D2D1_COLOR_F& out) {
    BYTE pal[32]{};
    DWORD size = sizeof(pal);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent",
                     L"AccentPalette", RRF_RT_REG_BINARY, nullptr, pal, &size) != ERROR_SUCCESS || size < 32)
        return false;
    const BYTE* c = pal + (light ? 4 : 1) * 4;
    out = D2D1_COLOR_F{ c[0] / 255.f, c[1] / 255.f, c[2] / 255.f, 1.f };
    return true;
}

void DeleteBrushes();
}  // namespace

void LoadTheme(bool light) {
    g_light = light;
    if (g_light) {
        g_t.bg = Hex(0xF3F3F3);
        g_t.card = Hex(0xFFFFFF);
        g_t.cardHover = Hex(0xF9F9F9);
        g_t.stroke = Hex(0xE3E3E3);
        g_t.divider = Hex(0xEBEBEB);
        g_t.subtle = Hex(0x000000, 0.04f);
        g_t.subtleStrong = Hex(0x000000, 0.065f);
        g_t.text = Hex(0x1B1B1B);
        g_t.text2 = Hex(0x5C5C5C);
        g_t.text3 = Hex(0x8A8A8A);
        g_t.track = Hex(0xE1E1E1);
        g_t.accent = Hex(0x005FB8);
        g_t.onAccent = Hex(0xFFFFFF);
        g_t.success = Hex(0x0F7B0F);
        g_t.caution = Hex(0x9D5D00);
        g_t.critical = Hex(0xC42B1C);
    } else {
        g_t.bg = Hex(0x202020);
        g_t.card = Hex(0x2B2B2B);
        g_t.cardHover = Hex(0x323232);
        g_t.stroke = Hex(0x363636);
        g_t.divider = Hex(0x3B3B3B);
        g_t.subtle = Hex(0xFFFFFF, 0.06f);
        g_t.subtleStrong = Hex(0xFFFFFF, 0.09f);
        g_t.text = Hex(0xFFFFFF);
        g_t.text2 = Hex(0xC8C8C8);
        g_t.text3 = Hex(0x9A9A9A);
        g_t.track = Hex(0x474747);
        g_t.accent = Hex(0x60CDFF);
        g_t.onAccent = Hex(0x000000);
        g_t.success = Hex(0x6CCB5F);
        g_t.caution = Hex(0xF7B13C);
        g_t.critical = Hex(0xFF7B7B);
    }
    SystemAccent(g_light, g_t.accent);
    DeleteBrushes();
}

void ApplyTitleBar(HWND w) {
    HMODULE lib = LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!lib) return;
    using AttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    auto fn = reinterpret_cast<AttributeFn>(GetProcAddress(lib, "DwmSetWindowAttribute"));
    if (fn) {
        BOOL dark = !g_light;
        if (FAILED(fn(w, 20, &dark, sizeof(dark)))) fn(w, 19, &dark, sizeof(dark));  // DWMWA_USE_IMMERSIVE_DARK_MODE
        COLORREF caption = ToColorRef(g_t.bg);
        fn(w, 35, &caption, sizeof(caption));  // DWMWA_CAPTION_COLOR (Windows 11; ignored before)
    }
    FreeLibrary(lib);
}

// ---------------- Direct2D / DirectWrite ----------------

namespace {
template <class I> void SafeRelease(I*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

ID2D1Factory* g_d2d = nullptr;
IDWriteFactory* g_dw = nullptr;
ID2D1StrokeStyle* g_round = nullptr;
Canvas* g_cur = nullptr;
IDWriteTextFormat* g_fmt[kFontCount]{};
IDWriteInlineObject* g_ellipsis[kFontCount]{};
const wchar_t* g_textFamily = L"Segoe UI";

bool HasFamily(const wchar_t* name) {
    IDWriteFontCollection* fonts = nullptr;
    if (FAILED(g_dw->GetSystemFontCollection(&fonts, FALSE)) || !fonts) return false;
    UINT32 index = 0;
    BOOL exists = FALSE;
    fonts->FindFamilyName(name, &index, &exists);
    fonts->Release();
    return exists != FALSE;
}

// Text formats are sized in DIPs, so one set serves every window and DPI; they live as long as the process.
void CreateFonts() {
    if (g_fmt[kBody]) return;
    const wchar_t* text = HasFamily(L"Segoe UI Variable Text") ? L"Segoe UI Variable Text" : L"Segoe UI";
    const wchar_t* display = HasFamily(L"Segoe UI Variable Display") ? L"Segoe UI Variable Display" : L"Segoe UI";
    const wchar_t* icons = HasFamily(L"Segoe Fluent Icons") ? L"Segoe Fluent Icons" : L"Segoe MDL2 Assets";
    g_textFamily = text;
    struct Spec { const wchar_t* family; float size; DWRITE_FONT_WEIGHT weight; };
    const Spec specs[kFontCount] = {
        { text, 12.f, DWRITE_FONT_WEIGHT_NORMAL },        // kCaption
        { text, 12.f, DWRITE_FONT_WEIGHT_SEMI_BOLD },     // kCaptionStrong
        { text, 14.f, DWRITE_FONT_WEIGHT_NORMAL },        // kBody
        { text, 14.f, DWRITE_FONT_WEIGHT_SEMI_BOLD },     // kBodyStrong
        { display, 20.f, DWRITE_FONT_WEIGHT_SEMI_BOLD },  // kSubtitle
        { display, 28.f, DWRITE_FONT_WEIGHT_SEMI_BOLD },  // kTitle
        { icons, 16.f, DWRITE_FONT_WEIGHT_NORMAL },       // kIconSmall
        { icons, 20.f, DWRITE_FONT_WEIGHT_NORMAL },       // kIcon
        { icons, 32.f, DWRITE_FONT_WEIGHT_NORMAL },       // kIconLarge
    };
    for (int i = 0; i < kFontCount; i++) {
        if (FAILED(g_dw->CreateTextFormat(specs[i].family, nullptr, specs[i].weight, DWRITE_FONT_STYLE_NORMAL,
                                          DWRITE_FONT_STRETCH_NORMAL, specs[i].size, L"", &g_fmt[i])))
            continue;
        g_fmt[i]->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        g_dw->CreateEllipsisTrimmingSign(g_fmt[i], &g_ellipsis[i]);
    }
}
}  // namespace

bool EnsureFactories() {
    if (!g_d2d && FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr,
                                           reinterpret_cast<void**>(&g_d2d))))
        return false;
    if (!g_dw) {
        // Loaded at run time so the build needs no extra import library.
        static HMODULE lib = LoadLibraryExW(L"dwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        using CreateFn = HRESULT(WINAPI*)(DWRITE_FACTORY_TYPE, REFIID, IUnknown**);
        auto fn = lib ? reinterpret_cast<CreateFn>(GetProcAddress(lib, "DWriteCreateFactory")) : nullptr;
        if (!fn || FAILED(fn(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(&g_dw))))
            return false;
    }
    CreateFonts();
    if (!g_round) {
        D2D1_STROKE_STYLE_PROPERTIES sp{ D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                         D2D1_LINE_JOIN_ROUND, 10.f, D2D1_DASH_STYLE_SOLID, 0.f };
        g_d2d->CreateStrokeStyle(&sp, nullptr, 0, &g_round);
    }
    return true;
}

ID2D1Factory* D2D() { return g_d2d; }
IDWriteFactory* DWrite() { return g_dw; }

bool Canvas::Begin(HWND w) {
    if (!rt) {
        if (!EnsureFactories()) return false;
        RECT rc{};
        GetClientRect(w, &rc);
        D2D1_RENDER_TARGET_PROPERTIES props{ D2D1_RENDER_TARGET_TYPE_DEFAULT, { DXGI_FORMAT_UNKNOWN, D2D1_ALPHA_MODE_UNKNOWN },
                                             dpi, dpi, D2D1_RENDER_TARGET_USAGE_NONE, D2D1_FEATURE_LEVEL_DEFAULT };
        D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps{
            w, D2D1_SIZE_U{ (UINT32)std::max<LONG>(rc.right, 1), (UINT32)std::max<LONG>(rc.bottom, 1) }, D2D1_PRESENT_OPTIONS_NONE };
        if (FAILED(g_d2d->CreateHwndRenderTarget(&props, &hwndProps, &rt))) return false;
        D2D1_COLOR_F black{ 0, 0, 0, 1 };
        if (FAILED(rt->CreateSolidColorBrush(&black, nullptr, &brush))) {
            Discard();
            return false;
        }
        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    }
    g_cur = this;
    rt->BeginDraw();
    return true;
}

bool Canvas::End() {
    const HRESULT hr = rt ? rt->EndDraw() : S_OK;
    if (g_cur == this) g_cur = nullptr;
    if (hr == D2DERR_RECREATE_TARGET) {
        Discard();
        return false;
    }
    return true;
}

void Canvas::Discard() {
    SafeRelease(brush);
    SafeRelease(rt);
}

void Canvas::Resize(UINT width, UINT height) {
    if (!rt) return;
    D2D1_SIZE_U size{ width, height };
    rt->Resize(&size);
}

void Canvas::SetDpi(float newDpi) {
    dpi = newDpi > 0 ? newDpi : 96.f;
    if (rt) rt->SetDpi(dpi, dpi);
}

ID2D1HwndRenderTarget* Rt() { return g_cur ? g_cur->rt : nullptr; }
ID2D1SolidColorBrush* Brush() { return g_cur ? g_cur->brush : nullptr; }
ID2D1StrokeStyle* RoundStroke() { return g_round; }
D2D1_SIZE_F Size() { return g_cur && g_cur->rt ? g_cur->rt->GetSize() : D2D1_SIZE_F{ 0, 0 }; }

// ---------------- Drawing helpers ----------------

float Px() { return 96.f / (g_cur ? g_cur->dpi : 96.f); }

void SetColor(const D2D1_COLOR_F& c) { Brush()->SetColor(&c); }

void Fill(const D2D1_RECT_F& r, const D2D1_COLOR_F& c, float radius) {
    if (r.right <= r.left || r.bottom <= r.top || c.a <= 0.f) return;
    SetColor(c);
    if (radius > 0.f) {
        D2D1_ROUNDED_RECT rr{ r, radius, radius };
        Rt()->FillRoundedRectangle(&rr, Brush());
    } else {
        Rt()->FillRectangle(&r, Brush());
    }
}

void Outline(const D2D1_RECT_F& r, const D2D1_COLOR_F& c, float radius, float width) {
    const float h = width / 2.f;
    D2D1_ROUNDED_RECT rr{ R(r.left + h, r.top + h, r.right - h, r.bottom - h), radius, radius };
    SetColor(c);
    Rt()->DrawRoundedRectangle(&rr, Brush(), width, nullptr);
}

void HLine(float x1, float x2, float y, const D2D1_COLOR_F& c) { Fill(R(x1, y, x2, y + Px()), c); }
void VLine(float x, float y1, float y2, const D2D1_COLOR_F& c) { Fill(R(x, y1, x + Px(), y2), c); }

void Card(const D2D1_RECT_F& r, bool hover) {
    Fill(r, hover ? g_t.cardHover : g_t.card, 8.f);
    Outline(r, g_t.stroke, 8.f, Px());
}

void Dot(float cx, float cy, float radius, const D2D1_COLOR_F& c) {
    D2D1_ELLIPSE e{ D2D1_POINT_2F{ cx, cy }, radius, radius };
    SetColor(c);
    Rt()->FillEllipse(&e, Brush());
}

IDWriteTextLayout* MakeLayout(const std::wstring& s, Font f, float w, float h) {
    IDWriteTextLayout* layout = nullptr;
    if (!g_dw || !g_fmt[f]) return nullptr;
    g_dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), g_fmt[f], std::max(w, 1.f), std::max(h, 1.f), &layout);
    return layout;
}

void Text(const std::wstring& s, const D2D1_RECT_F& r, Font f, const D2D1_COLOR_F& c, Align a, bool wrap) {
    if (s.empty() || r.right - r.left < 1.f) return;
    IDWriteTextLayout* layout = MakeLayout(s, f, r.right - r.left, r.bottom - r.top);
    if (!layout) return;
    layout->SetTextAlignment(a == kCenter ? DWRITE_TEXT_ALIGNMENT_CENTER : a == kRight ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
    layout->SetParagraphAlignment(wrap ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR : DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    if (wrap) {
        layout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    } else {
        DWRITE_TRIMMING trim{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        layout->SetTrimming(&trim, g_ellipsis[f]);
    }
    SetColor(c);
    Rt()->DrawTextLayout(D2D1_POINT_2F{ r.left, r.top }, layout, Brush(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    layout->Release();
}

float TextWidth(const std::wstring& s, Font f) {
    IDWriteTextLayout* layout = MakeLayout(s, f, 10000.f, 100.f);
    if (!layout) return 0.f;
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    layout->Release();
    return std::ceil(m.widthIncludingTrailingWhitespace);
}

float TextHeight(const std::wstring& s, Font f, float width) {
    IDWriteTextLayout* layout = MakeLayout(s, f, width, 10000.f);
    if (!layout) return 0.f;
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    DWRITE_TEXT_METRICS m{};
    layout->GetMetrics(&m);
    layout->Release();
    return std::ceil(m.height);
}

void ProgressBar(const D2D1_RECT_F& r, int percent, const D2D1_COLOR_F& c) {
    const float h = r.bottom - r.top;
    Fill(r, g_t.track, h / 2.f);
    if (percent <= 0) return;
    const float w = std::max(h, (r.right - r.left) * std::min(percent, 100) / 100.f);
    Fill(R(r.left, r.top, r.left + w, r.bottom), c, h / 2.f);
}

float Pill(float x, float top, const std::wstring& text, const D2D1_COLOR_F& c, bool alignRight) {
    const float h = 22.f;
    const float w = TextWidth(text, kCaption) + 28.f;
    const float left = alignRight ? x - w : x;
    Fill(R(left, top, left + w, top + h), Alpha(c, g_light ? 0.11f : 0.15f), h / 2.f);
    Dot(left + 11.f, top + h / 2.f, 3.f, c);
    Text(text, R(left + 19.f, top, left + w - 6.f, top + h), kCaption, g_light ? g_t.text : c);
    return w;
}

void Ring(float cx, float cy, float radius, float stroke, int percent, const D2D1_COLOR_F& c) {
    D2D1_ELLIPSE e{ D2D1_POINT_2F{ cx, cy }, radius, radius };
    SetColor(g_t.track);
    Rt()->DrawEllipse(&e, Brush(), stroke, nullptr);
    if (percent <= 0) return;
    SetColor(c);
    if (percent >= 100) {
        Rt()->DrawEllipse(&e, Brush(), stroke, nullptr);
        return;
    }
    const float a = percent / 100.f * 6.2831853f;
    ID2D1PathGeometry* geo = nullptr;
    ID2D1GeometrySink* sink = nullptr;
    if (FAILED(g_d2d->CreatePathGeometry(&geo))) return;
    if (SUCCEEDED(geo->Open(&sink))) {
        sink->BeginFigure(D2D1_POINT_2F{ cx, cy - radius }, D2D1_FIGURE_BEGIN_HOLLOW);
        D2D1_ARC_SEGMENT arc{ D2D1_POINT_2F{ cx + radius * std::sin(a), cy - radius * std::cos(a) }, D2D1_SIZE_F{ radius, radius }, 0.f,
                              D2D1_SWEEP_DIRECTION_CLOCKWISE, a > 3.14159265f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL };
        sink->AddArc(&arc);
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        sink->Close();
        sink->Release();
        Rt()->DrawGeometry(geo, Brush(), stroke, g_round);
    }
    geo->Release();
}

float ButtonWidth(const std::wstring& text, const wchar_t* glyph) {
    return TextWidth(text, kBody) + 32.f + (glyph ? 24.f : 0.f);
}

void Button(const D2D1_RECT_F& r, const std::wstring& text, ButtonStyle style, bool hover, bool pressed, bool enabled,
            const wchar_t* glyph, const D2D1_COLOR_F* textColor) {
    const float radius = 4.f;
    D2D1_COLOR_F fill{}, stroke{}, ink = g_t.text;
    switch (style) {
        case ButtonStyle::Accent:
            fill = !enabled ? g_t.subtleStrong : pressed ? Alpha(g_t.accent, 0.8f) : hover ? Alpha(g_t.accent, 0.9f) : g_t.accent;
            ink = enabled ? g_t.onAccent : g_t.text3;
            break;
        case ButtonStyle::Subtle:
            fill = !enabled ? Alpha(g_t.bg, 0.f) : pressed ? g_t.subtle : hover ? g_t.subtleStrong : Alpha(g_t.bg, 0.f);
            break;
        case ButtonStyle::Selected:
            fill = Alpha(g_t.accent, pressed ? 0.10f : hover ? (g_light ? 0.16f : 0.20f) : (g_light ? 0.12f : 0.16f));
            stroke = Alpha(g_t.accent, 0.55f);
            break;
        default:
            fill = !enabled ? g_t.subtle : pressed ? g_t.bg : hover ? g_t.cardHover : g_t.card;
            stroke = g_t.stroke;
            if (pressed) ink = g_t.text2;
            break;
    }
    if (!enabled) ink = g_t.text3;
    if (textColor && enabled) ink = *textColor;
    Fill(r, fill, radius);
    if (stroke.a > 0.f) Outline(r, stroke, radius, Px());
    // WinUI's "elevation" border: a slightly darker bottom edge on standard buttons.
    if (style == ButtonStyle::Standard && enabled && !pressed)
        Fill(R(r.left + radius, r.bottom - Px(), r.right - radius, r.bottom), g_light ? Hex(0x000000, 0.10f) : Hex(0x000000, 0.25f));
    const Font f = style == ButtonStyle::Selected || style == ButtonStyle::Accent ? kBodyStrong : kBody;
    if (!glyph) {
        Text(text, R(r.left + 8.f, r.top, r.right - 8.f, r.bottom), f, ink, kCenter);
        return;
    }
    const float tw = std::min(TextWidth(text, f), r.right - r.left - 48.f);
    const float total = 16.f + 8.f + tw;
    const float x = std::max(r.left + 12.f, (r.left + r.right - total) / 2.f);
    const D2D1_COLOR_F glyphColor = style == ButtonStyle::Accent || !enabled ? ink : textColor ? *textColor : g_t.accent;
    Text(glyph, R(x, r.top, x + 16.f, r.bottom), kIconSmall, glyphColor, kCenter);
    Text(text, R(x + 24.f, r.top, r.right - 12.f, r.bottom), f, ink);
}

std::wstring OneDecimal(double v) {
    static std::wstring separator;
    if (separator.empty()) {
        wchar_t buf[8]{};
        separator = GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SDECIMAL, buf, 8) > 1 ? buf : L".";
    }
    const long long tenths = std::llround(v * 10.0);
    const std::wstring sign = tenths < 0 ? L"-" : L"";
    return sign + std::to_wstring(std::llabs(tenths) / 10) + separator + std::to_wstring(std::llabs(tenths) % 10);
}

std::wstring LocalDate(long long when, bool withTime) {
    std::time_t t = static_cast<std::time_t>(when);
    std::tm tmv{};
    localtime_s(&tmv, &t);
    SYSTEMTIME st{};
    st.wYear = static_cast<WORD>(tmv.tm_year + 1900);
    st.wMonth = static_cast<WORD>(tmv.tm_mon + 1);
    st.wDay = static_cast<WORD>(tmv.tm_mday);
    st.wHour = static_cast<WORD>(tmv.tm_hour);
    st.wMinute = static_cast<WORD>(tmv.tm_min);
    wchar_t date[64]{}, time[64]{};
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &st, nullptr, date, 64, nullptr);
    if (!withTime) return date;
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, time, 64);
    return std::wstring(date) + L"  " + time;
}

// ---------------- Standard Win32 controls ----------------

namespace {
HBRUSH g_bgBrush = nullptr;
HBRUSH g_cardBrush = nullptr;
HBRUSH g_dividerBrush = nullptr;

void DeleteBrushes() {
    for (HBRUSH* b : { &g_bgBrush, &g_cardBrush, &g_dividerBrush })
        if (*b) {
            DeleteObject(*b);
            *b = nullptr;
        }
}

using SetWindowThemeFn = HRESULT(WINAPI*)(HWND, LPCWSTR, LPCWSTR);
using AllowDarkModeForWindowFn = BOOL(WINAPI*)(HWND, BOOL);

HMODULE UxTheme() {
    static HMODULE ux = LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return ux;
}

void SetTheme(HWND h, const wchar_t* name) {
    static auto fn = UxTheme() ? reinterpret_cast<SetWindowThemeFn>(GetProcAddress(UxTheme(), "SetWindowTheme")) : nullptr;
    if (fn) fn(h, name, nullptr);
}

// uxtheme #133 (Windows 10 1809 and later): lets a window's controls draw dark (check box text, scroll bars).
void AllowDark(HWND h, bool dark) {
    static AllowDarkModeForWindowFn fn = [] {
        // The ordinal means something else before build 17763, so look at the build first.
        using RtlGetVersionFn = LONG(WINAPI*)(OSVERSIONINFOW*);
        OSVERSIONINFOW v{ sizeof(v) };
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        auto get = ntdll ? reinterpret_cast<RtlGetVersionFn>(GetProcAddress(ntdll, "RtlGetVersion")) : nullptr;
        if (!get || get(&v) != 0 || v.dwBuildNumber < 17763 || !UxTheme()) return AllowDarkModeForWindowFn(nullptr);
        return reinterpret_cast<AllowDarkModeForWindowFn>(GetProcAddress(UxTheme(), MAKEINTRESOURCEA(133)));
    }();
    if (fn) fn(h, dark ? TRUE : FALSE);
}

// List views draw their column headers' text black even in the dark theme: set it while the header paints.
LRESULT CALLBACK ListViewSubclass(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR) {
    if (msg == WM_NOTIFY) {
        auto* hdr = reinterpret_cast<NMHDR*>(lp);
        if (hdr->code == NM_CUSTOMDRAW && hdr->hwndFrom == reinterpret_cast<HWND>(SendMessageW(h, LVM_GETHEADER, 0, 0))) {
            auto* cd = reinterpret_cast<NMCUSTOMDRAW*>(lp);
            if (cd->dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
            if (cd->dwDrawStage == CDDS_ITEMPREPAINT) {
                SetTextColor(cd->hdc, ToColorRef(g_t.text2));
                return CDRF_DODEFAULT;
            }
        }
    } else if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(h, ListViewSubclass, id);
    }
    return DefSubclassProc(h, msg, wp, lp);
}

bool IsClass(HWND h, const wchar_t* cls) {
    wchar_t name[64]{};
    GetClassNameW(h, name, 64);
    return _wcsicmp(name, cls) == 0;
}

BOOL CALLBACK ThemeChild(HWND c, LPARAM) {
    const bool dark = !g_light;
    AllowDark(c, dark);
    const LONG style = GetWindowLongW(c, GWL_STYLE);
    if (IsClass(c, L"Button")) {
        SetTheme(c, dark ? L"DarkMode_Explorer" : L"Explorer");
    } else if (IsClass(c, L"Edit")) {
        SetTheme(c, dark ? ((style & ES_MULTILINE) ? L"DarkMode_Explorer" : L"DarkMode_CFD") : L"Explorer");
    } else if (IsClass(c, L"ComboBox")) {
        SetTheme(c, dark ? L"DarkMode_CFD" : L"Explorer");
    } else if (IsClass(c, WC_LISTVIEWW)) {
        SetTheme(c, dark ? L"DarkMode_Explorer" : L"Explorer");
        const COLORREF bk = ToColorRef(g_t.card), fg = ToColorRef(g_t.text);
        SendMessageW(c, LVM_SETBKCOLOR, 0, bk);
        SendMessageW(c, LVM_SETTEXTBKCOLOR, 0, bk);
        SendMessageW(c, LVM_SETTEXTCOLOR, 0, fg);
        if (HWND header = reinterpret_cast<HWND>(SendMessageW(c, LVM_GETHEADER, 0, 0))) {
            AllowDark(header, dark);
            SetTheme(header, dark ? L"DarkMode_ItemsView" : L"ItemsView");
        }
        SetWindowSubclass(c, ListViewSubclass, 1, 0);
    } else if (IsClass(c, L"ScrollBar")) {
        SetTheme(c, dark ? L"DarkMode_Explorer" : L"Explorer");
    }
    InvalidateRect(c, nullptr, TRUE);
    return TRUE;
}
}  // namespace

namespace controls {

HFONT MakeFont(HWND w, float dip, int weight) {
    EnsureFactories();
    const UINT dpi = w ? GetDpiForWindow(w) : 96;
    return CreateFontW(-static_cast<int>(std::lround(dip * (dpi ? dpi : 96) / 96.f)), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                       g_textFamily);
}

HFONT MessageFont(HWND w, int weight) {
    EnsureFactories();
    NONCLIENTMETRICSW ncm{ sizeof(ncm) };
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, w ? GetDpiForWindow(w) : 96);
    lstrcpynW(ncm.lfMessageFont.lfFaceName, g_textFamily, LF_FACESIZE);
    ncm.lfMessageFont.lfWeight = weight;
    ncm.lfMessageFont.lfQuality = CLEARTYPE_QUALITY;
    return CreateFontIndirectW(&ncm.lfMessageFont);
}

HBRUSH Background() {
    if (!g_bgBrush) g_bgBrush = CreateSolidBrush(ToColorRef(g_t.bg));
    return g_bgBrush;
}

HBRUSH DividerBrush() {
    if (!g_dividerBrush) g_dividerBrush = CreateSolidBrush(ToColorRef(g_t.divider));
    return g_dividerBrush;
}

HBRUSH CardBrush() {
    if (!g_cardBrush) g_cardBrush = CreateSolidBrush(ToColorRef(g_t.card));
    return g_cardBrush;
}

void ThemeControls(HWND w) {
    ApplyTitleBar(w);
    AllowDark(w, !g_light);
    EnumChildWindows(w, ThemeChild, 0);
    InvalidateRect(w, nullptr, TRUE);
}

bool CtlColor(UINT msg, WPARAM wp, LPARAM lp, LRESULT& result) {
    HDC dc = reinterpret_cast<HDC>(wp);
    HWND c = reinterpret_cast<HWND>(lp);
    switch (msg) {
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX:
            SetTextColor(dc, ToColorRef(g_t.text));
            SetBkColor(dc, ToColorRef(g_t.card));
            result = reinterpret_cast<LRESULT>(CardBrush());
            return true;
        case WM_CTLCOLORSTATIC: {
            // Read-only and disabled edit boxes ask here too: they keep the field colour.
            const bool field = c && IsClass(c, L"Edit");
            SetTextColor(dc, ToColorRef(field && !IsWindowEnabled(c) ? g_t.text3 : g_t.text));
            SetBkColor(dc, ToColorRef(field ? g_t.card : g_t.bg));
            result = reinterpret_cast<LRESULT>(field ? CardBrush() : Background());
            return true;
        }
        case WM_CTLCOLORBTN:
            SetTextColor(dc, ToColorRef(g_t.text));
            SetBkColor(dc, ToColorRef(g_t.bg));
            result = reinterpret_cast<LRESULT>(Background());
            return true;
    }
    return false;
}

}  // namespace controls

}  // namespace fluent
