// Shared Windows 11 look for BatteryHub's windows: the light / dark palette with the system accent colour,
// Direct2D + DirectWrite drawing in device-independent pixels (DIPs, 1/96 inch), and dark-mode theming for
// windows built from standard Win32 controls (edit boxes, buttons, lists).
//
// Drawing: each window owns a Canvas (its render target, created at the window's DPI). Between
// Canvas::Begin() and Canvas::End() the free functions below draw on that canvas. All of BatteryHub's UI
// runs on one thread and paints one window at a time, so a single "current canvas" is enough.
//
// MinGW-friendly on purpose: pointer forms of the D2D methods, no D2D1:: helper classes, DWrite loaded at
// run time (the build scripts link d2d1 but not dwrite).
#pragma once

#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>

#include <string>

namespace fluent {

// ---------------- Colours and theme ----------------

D2D1_COLOR_F Hex(UINT32 rgb, float a = 1.f);
D2D1_COLOR_F Alpha(D2D1_COLOR_F c, float a);
D2D1_COLOR_F Mix(const D2D1_COLOR_F& a, const D2D1_COLOR_F& b, float t);  // t = 0: a, 1: b
COLORREF ToColorRef(const D2D1_COLOR_F& c);

struct Theme {
    D2D1_COLOR_F bg, card, cardHover, stroke, divider, subtle, subtleStrong;
    D2D1_COLOR_F text, text2, text3, track;
    D2D1_COLOR_F accent, onAccent, success, caution, critical;
};
extern Theme g_t;
extern bool g_light;

bool AppsUseLightTheme();
// Loads the palette for the light or dark theme, with the Windows accent colour in the shade Windows uses.
void LoadTheme(bool light);
// Dark or light title bar and (Windows 11) a caption in the window's background colour.
void ApplyTitleBar(HWND w);

// ---------------- Direct2D / DirectWrite ----------------

bool EnsureFactories();
ID2D1Factory* D2D();
IDWriteFactory* DWrite();

enum Font { kCaption, kCaptionStrong, kBody, kBodyStrong, kSubtitle, kTitle, kIconSmall, kIcon, kIconLarge, kFontCount };

struct Canvas {
    ID2D1HwndRenderTarget* rt = nullptr;
    ID2D1SolidColorBrush* brush = nullptr;
    float dpi = 96.f;

    // Starts drawing on `w` (creating the target when needed) and makes this the current canvas.
    bool Begin(HWND w);
    // Ends drawing; false when the target was lost (it is released: paint again).
    bool End();
    void Discard();
    void Resize(UINT width, UINT height);
    void SetDpi(float newDpi);
    float ToDip(int px) const { return px * 96.f / dpi; }
    int ToPx(float dip) const { return static_cast<int>(dip * dpi / 96.f + 0.5f); }
};

// The canvas between Begin() and End().
ID2D1HwndRenderTarget* Rt();
ID2D1SolidColorBrush* Brush();
ID2D1StrokeStyle* RoundStroke();
D2D1_SIZE_F Size();

// ---------------- Drawing helpers (DIPs) ----------------

inline D2D1_RECT_F R(float l, float t, float r, float b) { return D2D1_RECT_F{ l, t, r, b }; }
inline bool Inside(const D2D1_RECT_F& r, float x, float y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
float Px();  // one physical pixel

void SetColor(const D2D1_COLOR_F& c);
void Fill(const D2D1_RECT_F& r, const D2D1_COLOR_F& c, float radius = 0.f);
void Outline(const D2D1_RECT_F& r, const D2D1_COLOR_F& c, float radius, float width);
void HLine(float x1, float x2, float y, const D2D1_COLOR_F& c);
void VLine(float x, float y1, float y2, const D2D1_COLOR_F& c);
void Card(const D2D1_RECT_F& r, bool hover = false);
void Dot(float cx, float cy, float radius, const D2D1_COLOR_F& c);

enum Align { kLeft, kCenter, kRight };
IDWriteTextLayout* MakeLayout(const std::wstring& s, Font f, float w, float h);
// Single-line text is centred vertically and ends in "..." when it does not fit; wrapped text starts at the top.
void Text(const std::wstring& s, const D2D1_RECT_F& r, Font f, const D2D1_COLOR_F& c, Align a = kLeft, bool wrap = false);
float TextWidth(const std::wstring& s, Font f);
float TextHeight(const std::wstring& s, Font f, float width);

void ProgressBar(const D2D1_RECT_F& r, int percent, const D2D1_COLOR_F& c);
// A tinted pill: a coloured dot and a short label. Returns its width.
float Pill(float x, float top, const std::wstring& text, const D2D1_COLOR_F& c, bool alignRight);
// A ring that fills clockwise from the top.
void Ring(float cx, float cy, float radius, float stroke, int percent, const D2D1_COLOR_F& c);

// Buttons in the style of WinUI: standard (card fill, thin border), accent (filled with the accent colour),
// subtle (no fill until hovered) and the selected item of a segmented control.
enum class ButtonStyle { Standard, Accent, Subtle, Selected };
// Width a button needs for `text` (and an optional icon glyph).
float ButtonWidth(const std::wstring& text, const wchar_t* glyph = nullptr);
void Button(const D2D1_RECT_F& r, const std::wstring& text, ButtonStyle style, bool hover, bool pressed, bool enabled = true,
            const wchar_t* glyph = nullptr, const D2D1_COLOR_F* textColor = nullptr);

// One decimal place with the user's decimal separator ("24,0" in German).
std::wstring OneDecimal(double v);
// A local date (and time) in the user's short formats.
std::wstring LocalDate(long long when, bool withTime);

// ---------------- Standard Win32 controls ----------------
// For windows made of EDIT / BUTTON / COMBOBOX / LISTVIEW controls: the same palette as the drawn windows
// and Segoe UI Variable. Call ThemeControls() after creating the controls (and again on a theme change);
// route WM_CTLCOLOR* through CtlColor().
namespace controls {
// Segoe UI Variable Text (Segoe UI before Windows 11) at `dip` size for the window's DPI. Caller deletes it.
HFONT MakeFont(HWND w, float dip, int weight = FW_NORMAL);
// The Windows message font's size for the window's DPI, in Segoe UI Variable Text: for forms laid out for it.
HFONT MessageFont(HWND w, int weight = FW_NORMAL);
// Title bar, dark mode for the window and its child controls, list view colours.
void ThemeControls(HWND w);
// Background brush in the theme's colour (owned here).
HBRUSH Background();
HBRUSH CardBrush();
HBRUSH DividerBrush();  // for a 1-pixel STATIC used as a separator line
// Handles WM_CTLCOLORSTATIC / EDIT / LISTBOX / BTN; returns false for other messages.
bool CtlColor(UINT msg, WPARAM wp, LPARAM lp, LRESULT& result);
}  // namespace controls

}  // namespace fluent
