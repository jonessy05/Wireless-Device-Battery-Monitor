// Device dashboard: overview cards, per-device details, consumption comparison and charging history.
//
// Drawn with Direct2D and DirectWrite in device-independent pixels (DIPs, 1/96 inch): the render target
// carries the window's DPI, so every size below scales with the display, and WM_DPICHANGED only has to
// tell the target the new DPI. The look follows Windows 11 (neutral layers, the system accent colour,
// Segoe UI Variable and Segoe Fluent Icons, falling back to Segoe UI and Segoe MDL2 Assets on Windows 10).
// Layout happens while painting; clickable rectangles are recorded then and used for hover and clicks,
// so the hit areas always match what is on screen.
#include "dashboard.h"
#include "battery_intelligence.h"
#include "brands.h"
#include "fluent.h"
#include "i18n.h"
#include "runtime_estimate.h"

#include <windows.h>
#include <windowsx.h>
#include <d2d1.h>
#include <dwrite.h>

#include <algorithm>
#include <cmath>
#include <ctime>
#include <string>
#include <vector>

namespace dashboard {
namespace {

using namespace fluent;

const wchar_t kDashboardClass[] = L"BatteryHubDashboardWindow";
HWND g_dashWnd = nullptr;

int g_selectedTab = 0;  // 0: Overview, 1: Details, 2: Comparison, 3: Charging History
int g_selectedDeviceIndex = 0;
DeviceKind g_filterKind = DeviceKind::Other;

std::vector<DeviceStatus> g_devices;
battery_history::Store g_store;

constexpr int64_t kWeek = 86400 * 7;

Canvas g_canvas;  // this window's render target

// ---------------- Charts ----------------

// The line of a battery history between `from` and `to`; a gap of over 3 hours starts a new segment.
void HistoryLine(const std::vector<battery_history::Sample>& samples, const D2D1_RECT_F& plot, int64_t from, int64_t to,
                 const D2D1_COLOR_F& c, float width, bool area) {
    if (samples.size() < 2 || to <= from) return;
    auto x = [&](int64_t t) { return plot.left + (plot.right - plot.left) * float(t - from) / float(to - from); };
    auto y = [&](int p) { return plot.bottom - (plot.bottom - plot.top) * std::clamp(p, 0, 100) / 100.f; };
    std::vector<std::vector<D2D1_POINT_2F>> segments(1);
    int64_t last = 0;
    for (const auto& s : samples) {
        if (s.timestamp < from || s.timestamp > to || s.percent < 0) continue;
        if (last && s.timestamp - last > 3 * 3600 && !segments.back().empty()) segments.emplace_back();
        segments.back().push_back(D2D1_POINT_2F{ x(s.timestamp), y(s.percent) });
        last = s.timestamp;
    }
    for (const auto& pts : segments) {
        if (pts.size() < 2) {
            if (pts.size() == 1) Dot(pts[0].x, pts[0].y, width, c);
            continue;
        }
        for (int pass = area ? 0 : 1; pass < 2; pass++) {
            ID2D1PathGeometry* geo = nullptr;
            ID2D1GeometrySink* sink = nullptr;
            if (FAILED(D2D()->CreatePathGeometry(&geo))) return;
            if (FAILED(geo->Open(&sink))) {
                geo->Release();
                return;
            }
            if (pass == 0) {  // the area under the line
                sink->BeginFigure(D2D1_POINT_2F{ pts.front().x, plot.bottom }, D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLines(pts.data(), (UINT32)pts.size());
                sink->AddLine(D2D1_POINT_2F{ pts.back().x, plot.bottom });
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            } else {
                sink->BeginFigure(pts.front(), D2D1_FIGURE_BEGIN_HOLLOW);
                sink->AddLines(pts.data() + 1, (UINT32)pts.size() - 1);
                sink->EndFigure(D2D1_FIGURE_END_OPEN);
            }
            sink->Close();
            sink->Release();
            if (pass == 0) {
                SetColor(Alpha(c, g_light ? 0.10f : 0.14f));
                Rt()->FillGeometry(geo, Brush(), nullptr);
            } else {
                SetColor(c);
                Rt()->DrawGeometry(geo, Brush(), width, RoundStroke());
            }
            geo->Release();
        }
    }
}

// ---------------- Hit areas and scrolling ----------------

enum class HitKind { None, Tab, Card, ListItem };
struct Hit {
    D2D1_RECT_F rect;
    D2D1_RECT_F clip;
    HitKind kind;
    int index;
};
std::vector<Hit> g_hits;
HitKind g_hoverKind = HitKind::None;
int g_hoverIndex = -1;
bool g_trackingMouse = false;

void AddHit(const D2D1_RECT_F& r, const D2D1_RECT_F& clip, HitKind kind, int index) { g_hits.push_back({ r, clip, kind, index }); }

const Hit* HitAt(float x, float y) {
    for (auto it = g_hits.rbegin(); it != g_hits.rend(); ++it)
        if (Inside(it->rect, x, y) && Inside(it->clip, x, y)) return &*it;
    return nullptr;
}

bool Hovered(HitKind kind, int index) { return g_hoverKind == kind && g_hoverIndex == index; }

enum Region { kRegOverview, kRegList, kRegDetails, kRegCompare, kRegHistory, kRegCount };
float g_scroll[kRegCount]{};
float g_scrollMax[kRegCount]{};
D2D1_RECT_F g_regionRect[kRegCount]{};
bool g_regionShown[kRegCount]{};
bool g_repaint = false;

// Starts a scrolled, clipped part of the page; returns where its content starts (already scrolled).
float BeginRegion(Region r, const D2D1_RECT_F& rect) {
    g_regionRect[r] = rect;
    g_regionShown[r] = true;
    g_scroll[r] = std::max(0.f, g_scroll[r]);
    Rt()->PushAxisAlignedClip(&rect, D2D1_ANTIALIAS_MODE_ALIASED);
    return rect.top - g_scroll[r];
}

// Ends it at `contentBottom` (scrolled coordinates), keeps the scroll position in range and draws a thin scroll bar.
void EndRegion(Region r, float contentBottom) {
    Rt()->PopAxisAlignedClip();
    const D2D1_RECT_F& rect = g_regionRect[r];
    const float view = rect.bottom - rect.top;
    const float content = contentBottom + g_scroll[r] - rect.top;
    g_scrollMax[r] = std::max(0.f, content - view);
    if (g_scroll[r] > g_scrollMax[r]) {
        g_scroll[r] = g_scrollMax[r];
        g_repaint = true;
    }
    if (g_scrollMax[r] <= 0.f) return;
    const float thumb = std::max(32.f, view * view / content);
    const float top = rect.top + (view - thumb) * g_scroll[r] / g_scrollMax[r];
    Fill(R(rect.right - 7.f, top + 3.f, rect.right - 4.f, top + thumb - 3.f), Alpha(g_t.text3, 0.6f), 1.5f);
}

void ScrollBy(Region r, float dy) {
    const float next = std::clamp(g_scroll[r] + dy, 0.f, g_scrollMax[r]);
    if (next == g_scroll[r]) return;
    g_scroll[r] = next;
    if (g_dashWnd) InvalidateRect(g_dashWnd, nullptr, FALSE);
}

Region MainRegion() {
    switch (g_selectedTab) {
        case 1: return kRegDetails;
        case 2: return kRegCompare;
        case 3: return kRegHistory;
        default: return kRegOverview;
    }
}

// ---------------- Device presentation ----------------

std::wstring KindToString(DeviceKind k) {
    switch (k) {
        case DeviceKind::Mouse: return T(L"Mouse");
        case DeviceKind::Headset: return T(L"Headset");
        case DeviceKind::Keyboard: return T(L"Keyboard");
        case DeviceKind::Gamepad: return T(L"Gamepad");
        case DeviceKind::Phone: return T(L"Phone");
        case DeviceKind::Microphone: return T(L"Microphone");
        case DeviceKind::Speaker: return T(L"Speaker");
        default: return T(L"Device");
    }
}

// Segoe Fluent Icons / Segoe MDL2 Assets glyphs.
const wchar_t* KindGlyph(DeviceKind k) {
    switch (k) {
        case DeviceKind::Mouse: return L"";
        case DeviceKind::Headset: return L"";
        case DeviceKind::Keyboard: return L"";
        case DeviceKind::Gamepad: return L"";
        case DeviceKind::Phone: return L"";
        case DeviceKind::Microphone: return L"";
        case DeviceKind::Speaker: return L"";
        default: return L"";
    }
}
const wchar_t kGlyphBolt[] = L"";
const wchar_t kGlyphInfo[] = L"";
const wchar_t kGlyphHistory[] = L"";

bool IsLow(const DeviceStatus& d) { return d.connected && !d.charging && d.percent >= 0 && d.percent <= 20; }

D2D1_COLOR_F LevelColor(const DeviceStatus& d) {
    if (!d.connected) return g_t.text3;
    if (d.charging) return g_t.accent;
    if (d.percent >= 0 && d.percent <= 20) return g_t.critical;
    if (d.percent >= 0 && d.percent <= 35) return g_t.caution;
    return g_t.success;
}

D2D1_COLOR_F BrandColorOf(const DeviceStatus& d) {
    const Accent a = BrandOf(d);
    if (a == Accent::None) return g_t.accent;
    const BrandColor bc = AccentColor(a, g_light);
    return D2D1_COLOR_F{ bc.r / 255.f, bc.g / 255.f, bc.b / 255.f, 1.f };
}

std::wstring PercentText(const DeviceStatus& d) {
    if (d.percent >= 0) return std::to_wstring(d.percent) + L"%";
    if (!d.levelText.empty()) return T(d.levelText);
    return L"—";
}

struct StatusInfo {
    std::wstring text;
    D2D1_COLOR_F color;
};

StatusInfo StatusOf(const DeviceStatus& d) {
    if (!d.connected) return { T(L"Disconnected"), g_t.text3 };
    if (d.full || (d.charging && d.percent >= 100)) return { T(L"Fully charged"), g_t.success };
    if (d.charging) return { T(L"Charging"), g_t.accent };
    if (d.asleep) return { T(L"Sleeping"), g_t.caution };
    if (IsLow(d)) return { T(L"Low battery"), g_t.critical };
    if (d.percent >= 0 || !d.levelText.empty()) return { T(L"Connected"), g_t.success };
    return { T(L"Reading unavailable"), g_t.text3 };
}

// Short names for earbud parts on the overview cards ("L 90%  R 90%  Case 60%").
std::wstring ComponentsLine(const DeviceStatus& d) {
    std::wstring out;
    for (const auto& b : d.batteries) {
        if (!out.empty()) out += L"   ";
        out += b.name == L"Left" ? L"L" : b.name == L"Right" ? L"R" : T(b.name);
        out += L" " + (b.percent >= 0 ? std::to_wstring(b.percent) + L"%" : std::wstring(L"—"));
        if (b.charging) out += L" ⚡";
    }
    return out;
}

std::wstring DayRateText(double perDay) { return TF(L"~{day}%/day", { { L"day", OneDecimal(perDay) } }); }
std::wstring HourRateText(double perHour) { return TF(L"~{hr}%/hr", { { L"hr", OneDecimal(perHour) } }); }

// How fast a device drains and how long it has left. At its usual daily use once there is a day of readings since
// the last charge (nights and breaks included: the time that says when to charge), otherwise at the current use,
// which only knows the hours the device was in use and so is given per hour.
struct Usage {
    bool known = false, daily = false;
    std::wstring rate, remaining, basis;
    double hoursRemaining = 0, percentPerDay = 0;
};

Usage UsageOf(const DeviceStatus& d, const battery_intelligence::DrainRateResult& drain, int64_t now) {
    Usage u;
    if (d.charging) return u;
    const auto daily = battery_history::EstimateDaily(g_store.For(d.key, now - battery_history::kDailyWindowSeconds, now), now);
    if (daily.ready) {
        u.known = u.daily = true;
        u.rate = DayRateText(daily.percentPerDay);
        u.percentPerDay = daily.percentPerDay;
        // From the level shown now, like the current-use estimate (the latest reading can be up to 30 minutes old).
        u.hoursRemaining = d.percent >= 0 ? d.percent / daily.percentPerDay * 24.0 : daily.hoursRemaining;
        u.basis = T(L"At your usual daily use");
    } else if (drain.hasData) {
        u.known = true;
        u.rate = HourRateText(drain.percentPerHour);
        u.hoursRemaining = drain.hoursRemaining;
        u.basis = T(L"While in use");
    }
    if (u.known) u.remaining = battery_intelligence::FormatDurationHours(u.hoursRemaining);
    return u;
}

std::wstring Minutes(int minutes) { return TF(L"{minutes} min", { { L"minutes", std::to_wstring(minutes) } }); }

void DeviceTile(const DeviceStatus& d, const D2D1_RECT_F& r, Font iconFont, float radius) {
    const D2D1_COLOR_F c = d.connected ? BrandColorOf(d) : g_t.text3;
    Fill(r, Alpha(c, g_light ? 0.12f : 0.16f), radius);
    Text(KindGlyph(d.kind), r, iconFont, c, kCenter);
}

void EmptyState(const D2D1_RECT_F& area, const wchar_t* glyph, const std::wstring& text) {
    const float cy = (area.top + area.bottom) / 2.f;
    Text(glyph, R(area.left, cy - 52.f, area.right, cy - 8.f), kIconLarge, g_t.text3, kCenter);
    Text(text, R(area.left + 24.f, cy, area.right - 24.f, cy + 24.f), kBody, g_t.text2, kCenter);
}

// ---------------- Layout constants ----------------

constexpr float kPad = 24.f;      // page margin
constexpr float kGap = 12.f;      // between cards
constexpr float kHeaderH = 56.f;  // tab bar

// ---------------- Header ----------------

void PaintHeader(float width) {
    const wchar_t* titles[] = { T(L"Overview"), T(L"Device Details"), T(L"Battery Comparison"), T(L"Charging History") };
    const D2D1_RECT_F all = R(0, 0, width, kHeaderH);
    float x = kPad - 12.f;
    for (int i = 0; i < 4; i++) {
        const bool active = i == g_selectedTab;
        const float w = TextWidth(titles[i], kBodyStrong) + 24.f;
        const D2D1_RECT_F r = R(x, 8.f, x + w, 48.f);
        if (!active && Hovered(HitKind::Tab, i)) Fill(r, g_t.subtle, 6.f);
        Text(titles[i], r, active ? kBodyStrong : kBody, active ? g_t.text : g_t.text2, kCenter);
        if (active) {
            const float cx = (r.left + r.right) / 2.f;
            Fill(R(cx - 8.f, r.bottom - 3.f, cx + 8.f, r.bottom), g_t.accent, 1.5f);
        }
        AddHit(r, all, HitKind::Tab, i);
        x = r.right + 4.f;
    }

    int connected = 0;
    for (const auto& d : g_devices) connected += d.connected ? 1 : 0;
    if (!g_devices.empty()) {
        const std::wstring summary = TF(L"{connected} of {total} connected",
                                        { { L"connected", std::to_wstring(connected) }, { L"total", std::to_wstring(g_devices.size()) } });
        const float sw = TextWidth(summary, kCaption);
        if (x + 24.f + sw < width - kPad) Text(summary, R(width - kPad - sw, 8.f, width - kPad, 48.f), kCaption, g_t.text3, kRight);
    }
    HLine(0, width, kHeaderH, g_t.divider);
}

// ---------------- Overview ----------------

void PaintOverview(float width, float height, int64_t now) {
    const D2D1_RECT_F area = R(0, kHeaderH + 1.f, width, height);
    if (g_devices.empty()) {
        EmptyState(area, L"", T(L"No devices connected or previously detected."));
        return;
    }

    const float cardMin = 300.f, cardH = 156.f;
    const float avail = width - 2.f * kPad;
    const int cols = std::max(1, static_cast<int>((avail + kGap) / (cardMin + kGap)));
    const float cardW = (avail - (cols - 1) * kGap) / cols;

    const float top = BeginRegion(kRegOverview, area) + 20.f;
    float bottom = top;
    for (size_t i = 0; i < g_devices.size(); ++i) {
        const auto& d = g_devices[i];
        const float left = kPad + (i % cols) * (cardW + kGap);
        const float y = top + (i / cols) * (cardH + kGap);
        const D2D1_RECT_F card = R(left, y, left + cardW, y + cardH);
        bottom = card.bottom;
        if (card.bottom < area.top || card.top > area.bottom) continue;

        const bool hover = Hovered(HitKind::Card, static_cast<int>(i));
        Card(card, hover);
        AddHit(card, area, HitKind::Card, static_cast<int>(i));
        const float right = card.right - 16.f;
        const bool on = d.connected;

        DeviceTile(d, R(left + 16.f, y + 16.f, left + 56.f, y + 56.f), kIcon, 8.f);
        const StatusInfo st = StatusOf(d);
        const float pillW = Pill(right, y + 17.f, st.text, st.color, true);
        Text(d.name, R(left + 68.f, y + 15.f, right - pillW - 8.f, y + 37.f), kBodyStrong, on ? g_t.text : g_t.text2);
        Text(T(d.via), R(left + 68.f, y + 37.f, right, y + 55.f), kCaption, g_t.text3);

        // Level, with the earbud parts or a week's sparkline beside it
        const std::wstring pct = PercentText(d);
        const D2D1_COLOR_F pctColor = !on ? g_t.text3 : IsLow(d) ? g_t.critical : g_t.text;
        const float pctW = TextWidth(pct, kTitle);
        Text(pct, R(left + 16.f, y + 66.f, left + 16.f + pctW + 2.f, y + 104.f), kTitle, pctColor);
        float afterPct = left + 16.f + pctW + 6.f;
        if (on && d.charging) {
            Text(kGlyphBolt, R(afterPct, y + 74.f, afterPct + 20.f, y + 100.f), kIconSmall, g_t.accent);
            afterPct += 22.f;
        }
        const auto samples = g_store.For(d.key, now - kWeek, now);
        if (!d.batteries.empty()) {
            Text(ComponentsLine(d), R(afterPct + 8.f, y + 70.f, right, y + 100.f), kCaption, on ? g_t.text2 : g_t.text3, kRight);
        } else if (samples.size() >= 2 && right - afterPct > 120.f) {
            const int64_t from = std::max<int64_t>(samples.front().timestamp, now - kWeek);
            HistoryLine(samples, R(right - 104.f, y + 72.f, right, y + 100.f), from, now, LevelColor(d), 1.5f, true);
        }

        ProgressBar(R(left + 16.f, y + 112.f, right, y + 118.f), std::max(0, d.percent), LevelColor(d));

        const auto drain = battery_intelligence::CalculateDrainRate(d.key, d.name, samples, d.percent, d.charging, now);
        const Usage usage = UsageOf(d, drain, now);
        std::wstring stats;
        D2D1_COLOR_F statsColor = g_t.text2;
        if (usage.known) {
            stats = usage.rate + L"  ·  " + T(L"Remaining") + L" " + usage.remaining;
        } else if (on && d.charging) {
            stats = T(L"Currently charging · Runtime estimate paused");
        } else {
            stats = TF(L"Drain: {reason}", { { L"reason", drain.statusReason } });
            statsColor = g_t.text3;
        }
        Text(stats, R(left + 16.f, y + 128.f, right, y + 146.f), kCaption, statsColor);
    }
    EndRegion(kRegOverview, bottom + 24.f);
}

// ---------------- Device details ----------------

float StatTile(const D2D1_RECT_F& r, const std::wstring& label, const std::wstring& value, const std::wstring& sub,
               const D2D1_COLOR_F& valueColor) {
    Card(r);
    Text(label, R(r.left + 14.f, r.top + 12.f, r.right - 14.f, r.top + 30.f), kCaption, g_t.text2);
    Text(value, R(r.left + 14.f, r.top + 32.f, r.right - 14.f, r.top + 62.f), kSubtitle, valueColor);
    Text(sub, R(r.left + 14.f, r.top + 64.f, r.right - 14.f, r.bottom - 8.f), kCaption, g_t.text3, kLeft, true);
    return r.bottom;
}

void CardTitle(const std::wstring& title, const D2D1_RECT_F& card) {
    Text(title, R(card.left + 16.f, card.top + 12.f, card.right - 16.f, card.top + 38.f), kBodyStrong, g_t.text);
}

void PaintDeviceList(float listRight, float top, float height) {
    const D2D1_RECT_F area = R(0, top, listRight + 8.f, height);
    float y = BeginRegion(kRegList, area) + 16.f;
    for (size_t i = 0; i < g_devices.size(); ++i) {
        const auto& d = g_devices[i];
        const D2D1_RECT_F r = R(kPad - 8.f, y, listRight, y + 56.f);
        const bool selected = static_cast<int>(i) == g_selectedDeviceIndex;
        if (selected) Fill(r, g_t.subtleStrong, 6.f);
        else if (Hovered(HitKind::ListItem, static_cast<int>(i))) Fill(r, g_t.subtle, 6.f);
        if (selected) Fill(R(r.left, r.top + 18.f, r.left + 3.f, r.bottom - 18.f), g_t.accent, 1.5f);
        AddHit(r, area, HitKind::ListItem, static_cast<int>(i));

        DeviceTile(d, R(r.left + 12.f, y + 12.f, r.left + 44.f, y + 44.f), kIconSmall, 6.f);
        const std::wstring pct = PercentText(d);
        const float pctW = std::max(36.f, TextWidth(pct, kBodyStrong));
        Text(d.name, R(r.left + 56.f, y + 9.f, r.right - pctW - 18.f, y + 29.f), kBody, d.connected ? g_t.text : g_t.text2);
        Text(T(d.via), R(r.left + 56.f, y + 29.f, r.right - pctW - 18.f, y + 47.f), kCaption, g_t.text3);
        Text(pct, R(r.right - pctW - 12.f, y, r.right - 12.f, y + 56.f), kBodyStrong, d.connected ? (IsLow(d) ? g_t.critical : g_t.text) : g_t.text3, kRight);
        y += 58.f;
    }
    EndRegion(kRegList, y + 8.f);
}

void PaintDetails(float width, float height, int64_t now) {
    const float top = kHeaderH + 1.f;
    if (g_devices.empty() || g_selectedDeviceIndex >= static_cast<int>(g_devices.size())) {
        EmptyState(R(0, top, width, height), L"", T(L"No device selected."));
        return;
    }

    const float listW = std::clamp(width * 0.26f, 220.f, 290.f);
    PaintDeviceList(kPad + listW, top, height);
    Fill(R(kPad + listW + 16.f, top + 16.f, kPad + listW + 16.f + Px(), height - 16.f), g_t.divider);

    const auto& d = g_devices[g_selectedDeviceIndex];
    const auto samples = g_store.For(d.key, now - 86400 * 30, now);
    const auto drain = battery_intelligence::CalculateDrainRate(d.key, d.name, samples, d.percent, d.charging, now);
    const auto fullRun = battery_intelligence::EstimateFullChargeRuntime(d.key, samples, now);
    const Usage usage = UsageOf(d, drain, now);
    const auto health = battery_intelligence::GetBatteryHealth(d.key, d);
    const auto sessions = battery_intelligence::GetChargingHistory(d.key);

    const D2D1_RECT_F area = R(kPad + listW + 17.f, top, width, height);
    const float x0 = area.left + 24.f, x1 = width - kPad;
    float y = BeginRegion(kRegDetails, area) + 16.f;

    // Hero: level ring, name, kind and connection, status
    {
        const D2D1_RECT_F card = R(x0, y, x1, y + 132.f);
        Card(card);
        const float cx = x0 + 24.f + 44.f, cy = y + 66.f;
        Ring(cx, cy, 42.f, 7.f, d.percent, LevelColor(d));
        Text(PercentText(d), R(cx - 40.f, cy - 16.f, cx + 40.f, cy + 16.f), kSubtitle, d.connected ? g_t.text : g_t.text3, kCenter);
        const float tx = x0 + 140.f;
        Text(d.name, R(tx, y + 22.f, x1 - 16.f, y + 50.f), kSubtitle, g_t.text);
        Text(KindToString(d.kind) + L"  ·  " + T(d.via), R(tx, y + 50.f, x1 - 16.f, y + 72.f), kBody, g_t.text2);
        const StatusInfo st = StatusOf(d);
        Pill(tx, y + 84.f, st.text, st.color, false);
        y = card.bottom + kGap;
    }

    // Key figures
    {
        const float w = x1 - x0;
        const int cols = w >= 640.f ? 4 : 2;
        const float tileW = (w - (cols - 1) * kGap) / cols, tileH = 104.f;
        struct Tile { std::wstring label, value, sub; D2D1_COLOR_F color; };
        std::vector<Tile> tiles;
        if (usage.known)
            tiles.push_back({ T(L"Drain Rate"), usage.rate, usage.basis, g_t.text });
        else
            tiles.push_back({ T(L"Drain Rate"), L"—", d.charging ? T(L"Charging") : drain.statusReason, g_t.text3 });
        tiles.push_back({ T(L"Remaining"), usage.known ? usage.remaining : std::wstring(L"—"), usage.basis, usage.known ? g_t.text : g_t.text3 });
        if (usage.daily) {  // a full charge at the usual daily use
            tiles.push_back({ T(L"Full charge"), battery_intelligence::FormatDurationHours(100.0 / usage.percentPerDay * 24.0),
                              usage.basis, g_t.text });
        } else {
            const double runHours = fullRun.averageHours > 0 ? fullRun.averageHours : fullRun.mostRecentHours;
            tiles.push_back({ T(L"Full charge"), fullRun.hasEstimate ? battery_intelligence::FormatDurationHours(runHours) : std::wstring(L"—"),
                              fullRun.hasEstimate ? fullRun.recentLabel : T(L"Collecting data"), fullRun.hasEstimate ? g_t.text : g_t.text3 });
        }
        std::wstring capacity;
        if (health.supported && health.designCapacityMwh > 0)
            capacity = std::to_wstring(health.fullChargeCapacityMwh) + L" / " + std::to_wstring(health.designCapacityMwh) + L" mWh";
        tiles.push_back({ T(L"Battery health"), health.healthPercent >= 0 ? std::to_wstring(health.healthPercent) + L"%" : std::wstring(L"—"),
                          health.healthPercent >= 0 ? capacity : health.displayText, health.healthPercent >= 0 ? g_t.text : g_t.text3 });
        for (size_t i = 0; i < tiles.size(); i++) {
            const float tx = x0 + (i % cols) * (tileW + kGap);
            const float ty = y + (i / cols) * (tileH + kGap);
            StatTile(R(tx, ty, tx + tileW, ty + tileH), tiles[i].label, tiles[i].value, tiles[i].sub, tiles[i].color);
        }
        y += ((tiles.size() + cols - 1) / cols) * (tileH + kGap);
    }

    // Separate batteries (earbuds and their case)
    if (!d.batteries.empty()) {
        const float rowH = 36.f;
        const D2D1_RECT_F card = R(x0, y, x1, y + 50.f + rowH * d.batteries.size() + 8.f);
        Card(card);
        CardTitle(T(L"Independent Battery Components"), card);
        float ry = y + 50.f;
        for (const auto& b : d.batteries) {
            const D2D1_COLOR_F c = !d.connected ? g_t.text3 : b.charging ? g_t.accent : (b.percent >= 0 && b.percent <= 20 ? g_t.critical : g_t.success);
            Text(T(b.name), R(x0 + 16.f, ry, x0 + 120.f, ry + rowH), kBody, g_t.text);
            ProgressBar(R(x0 + 128.f, ry + rowH / 2.f - 3.f, x1 - 112.f, ry + rowH / 2.f + 3.f), std::max(0, b.percent), c);
            const std::wstring v = b.percent >= 0 ? std::to_wstring(b.percent) + L"%" : std::wstring(L"—");
            Text(v, R(x1 - 80.f, ry, x1 - 16.f, ry + rowH), kBodyStrong, g_t.text, kRight);
            if (b.charging) Text(kGlyphBolt, R(x1 - 100.f, ry, x1 - 80.f, ry + rowH), kIconSmall, g_t.accent, kCenter);
            ry += rowH;
        }
        y = card.bottom + kGap;
    }

    const std::wstring summary =
        usage.daily ? TF(L"{name} uses about {rate}% a day at your usual use, nights and breaks included. Time left at that rate: {time}",
                         { { L"name", d.name }, { L"rate", OneDecimal(usage.percentPerDay) }, { L"time", usage.remaining } })
        : drain.hasData ? drain.summaryMessage : std::wstring();
    if (!summary.empty()) {
        const float h = TextHeight(summary, kCaption, x1 - x0 - 8.f);
        Text(summary, R(x0 + 4.f, y, x1 - 4.f, y + h + 2.f), kCaption, g_t.text2, kLeft, true);
        y += h + 16.f;
    }

    // History chart
    {
        const D2D1_RECT_F card = R(x0, y, x1, y + 240.f);
        Card(card);
        CardTitle(T(L"Battery History Trend (Last 7 Days)"), card);
        const D2D1_RECT_F plot = R(x0 + 56.f, y + 54.f, x1 - 20.f, card.bottom - 40.f);
        for (int level : { 100, 50, 0 }) {
            const float ly = plot.bottom - (plot.bottom - plot.top) * level / 100.f;
            HLine(plot.left, plot.right, ly, g_t.divider);
            Text(std::to_wstring(level) + L"%", R(x0 + 12.f, ly - 9.f, plot.left - 10.f, ly + 9.f), kCaption, g_t.text3, kRight);
        }
        const int64_t from = now - kWeek;
        std::vector<battery_history::Sample> week;
        for (const auto& s : samples)
            if (s.timestamp >= from) week.push_back(s);
        if (week.size() >= 2) HistoryLine(week, plot, from, now, g_t.accent, 2.f, true);
        else {
            const std::wstring msg = T(L"Collecting data");
            const float mw = TextWidth(msg, kCaption) + 24.f, cx = (plot.left + plot.right) / 2.f, cy = (plot.top + plot.bottom) / 2.f;
            Fill(R(cx - mw / 2.f, cy - 14.f, cx + mw / 2.f, cy + 14.f), g_t.card, 14.f);
            Text(msg, R(cx - mw / 2.f, cy - 14.f, cx + mw / 2.f, cy + 14.f), kCaption, g_t.text3, kCenter);
        }
        Text(T(L"7 days ago"), R(plot.left, plot.bottom + 8.f, plot.left + 160.f, plot.bottom + 26.f), kCaption, g_t.text3);
        Text(T(L"Now"), R(plot.right - 160.f, plot.bottom + 8.f, plot.right, plot.bottom + 26.f), kCaption, g_t.text3, kRight);
        y = card.bottom + kGap;
    }

    // This device's recent charging sessions
    {
        const size_t shown = std::min<size_t>(sessions.size(), 5);
        const float rowH = 40.f;
        const D2D1_RECT_F card = R(x0, y, x1, y + 50.f + (shown ? 32.f + rowH * shown : 40.f) + 8.f);
        Card(card);
        CardTitle(T(L"Recent Charging Sessions"), card);
        float ry = y + 48.f;
        if (!shown) {
            Text(T(L"No charging sessions recorded yet."), R(x0 + 16.f, ry, x1 - 16.f, ry + 32.f), kCaption, g_t.text2);
        } else {
            const float cw = x1 - x0 - 32.f;
            const float c0 = x0 + 16.f, c1 = c0 + cw * 0.30f, c2 = c0 + cw * 0.56f, c3 = c0 + cw * 0.76f;
            Text(T(L"Date"), R(c0, ry, c1 - 8.f, ry + 24.f), kCaption, g_t.text3);
            Text(T(L"Start → End"), R(c1, ry, c2 - 8.f, ry + 24.f), kCaption, g_t.text3);
            Text(T(L"Duration"), R(c2, ry, c3 - 8.f, ry + 24.f), kCaption, g_t.text3);
            Text(T(L"Status"), R(c3, ry, x1 - 16.f, ry + 24.f), kCaption, g_t.text3);
            ry += 32.f;
            for (size_t s = 0; s < shown; ++s) {
                const auto& sess = sessions[s];
                HLine(x0 + 16.f, x1 - 16.f, ry, g_t.divider);
                Text(LocalDate(sess.startTime, false), R(c0, ry, c1 - 8.f, ry + rowH), kBody, g_t.text);
                Text(std::to_wstring(sess.startPercent) + L"% → " + std::to_wstring(sess.endPercent) + L"%", R(c1, ry, c2 - 8.f, ry + rowH), kBody, g_t.text);
                Text(Minutes(sess.durationMinutes), R(c2, ry, c3 - 8.f, ry + rowH), kBody, g_t.text2);
                Pill(c3, ry + (rowH - 22.f) / 2.f, sess.completed ? T(L"Completed ✓") : T(L"Interrupted"),
                     sess.completed ? g_t.success : g_t.caution, false);
                ry += rowH;
            }
        }
        y = card.bottom + kGap;
    }

    const std::wstring note = T(L"* Health tracking applies only when hardware reports valid capacity data.");
    const float noteH = TextHeight(note, kCaption, x1 - x0 - 8.f);
    Text(note, R(x0 + 4.f, y + 4.f, x1 - 4.f, y + 6.f + noteH), kCaption, g_t.text3, kLeft, true);
    y += noteH + 28.f;
    EndRegion(kRegDetails, y);
}

// ---------------- Comparison and history (tables) ----------------

float PageHeading(float y, const std::wstring& title, const std::wstring& description, float x0, float x1) {
    Text(title, R(x0, y, x1, y + 30.f), kSubtitle, g_t.text);
    y += 32.f;
    const float h = TextHeight(description, kCaption, x1 - x0);
    Text(description, R(x0, y, x1, y + h + 2.f), kCaption, g_t.text2, kLeft, true);
    return y + h + 16.f;
}

void PaintComparison(float width, float height, int64_t now) {
    const D2D1_RECT_F area = R(0, kHeaderH + 1.f, width, height);
    const float x0 = kPad, x1 = width - kPad;
    float y = BeginRegion(kRegCompare, area) + 20.f;
    y = PageHeading(y, T(L"Battery Consumption Comparison"),
                    T(L"Compare battery consumption across devices over comparable observation periods."), x0, x1);

    // Info bar
    {
        const std::wstring notice = T(L"Notice: Comparisons are percentage-based (%/day). Devices with larger battery capacities may consume more energy (mWh) per percentage point.");
        const float th = TextHeight(notice, kCaption, x1 - x0 - 60.f);
        const D2D1_RECT_F bar = R(x0, y, x1, y + std::max(44.f, th + 24.f));
        Fill(bar, Alpha(g_t.accent, g_light ? 0.08f : 0.10f), 8.f);
        Outline(bar, Alpha(g_t.accent, 0.28f), 8.f, Px());
        Text(kGlyphInfo, R(x0 + 14.f, bar.top + 12.f, x0 + 34.f, bar.top + 32.f), kIconSmall, g_t.accent, kCenter);
        Text(notice, R(x0 + 46.f, bar.top + 12.f, x1 - 14.f, bar.bottom - 8.f), kCaption, g_t.text, kLeft, true);
        y = bar.bottom + 16.f;
    }

    const auto list = battery_intelligence::CompareConsumption(g_devices, g_store, now, g_filterKind);
    double maxDay = 0;
    for (const auto& item : list) maxDay = std::max(maxDay, item.hasData ? item.percentPerDay : 0.0);

    const float headH = 40.f, rowH = 56.f;
    const D2D1_RECT_F card = R(x0, y, x1, y + headH + rowH * std::max<size_t>(list.size(), 1));
    Card(card);
    const float cw = x1 - x0 - 32.f;
    const float c0 = x0 + 16.f, c1 = c0 + cw * 0.38f, c2 = c0 + cw * 0.54f, c3 = c0 + cw * 0.80f;
    Text(T(L"Device"), R(c0, y, c1 - 12.f, y + headH), kCaptionStrong, g_t.text2);
    Text(T(L"Category"), R(c1, y, c2 - 12.f, y + headH), kCaptionStrong, g_t.text2);
    Text(T(L"Drain Rate"), R(c2, y, c3 - 12.f, y + headH), kCaptionStrong, g_t.text2);
    Text(T(L"Est. Full Runtime"), R(c3, y, x1 - 16.f, y + headH), kCaptionStrong, g_t.text2);
    float ry = y + headH;
    if (list.empty()) Text(T(L"No devices connected or previously detected."), R(c0, ry, x1 - 16.f, ry + rowH), kBody, g_t.text2);
    for (const auto& item : list) {
        HLine(x0 + 1.f, x1 - 1.f, ry, g_t.divider);
        const DeviceStatus* dev = nullptr;
        for (const auto& d : g_devices)
            if (d.key == item.key) dev = &d;
        DeviceStatus fallback;
        fallback.kind = item.kind;
        fallback.name = item.name;
        DeviceTile(dev ? *dev : fallback, R(c0, ry + 12.f, c0 + 32.f, ry + 44.f), kIconSmall, 6.f);
        Text(item.name, R(c0 + 44.f, ry, c1 - 12.f, ry + rowH), kBody, g_t.text);
        Text(KindToString(item.kind), R(c1, ry, c2 - 12.f, ry + rowH), kBody, g_t.text2);
        if (item.hasData) {
            Text(item.daily ? DayRateText(item.percentPerDay) : HourRateText(item.percentPerHour), R(c2, ry + 8.f, c3 - 12.f, ry + 32.f), kBody, g_t.text);
            const float barMax = c3 - 24.f - c2;
            const float share = maxDay > 0 ? static_cast<float>(item.percentPerDay / maxDay) : 0.f;
            Fill(R(c2, ry + 36.f, c2 + barMax, ry + 40.f), g_t.track, 2.f);
            Fill(R(c2, ry + 36.f, c2 + std::max(4.f, barMax * share), ry + 40.f), g_t.accent, 2.f);
            Text(item.runtimeText, R(c3, ry, x1 - 16.f, ry + rowH), kBodyStrong, g_t.text);
        } else {
            Text(item.rateText, R(c2, ry, c3 - 12.f, ry + rowH), kBody, g_t.text3);
            Text(L"—", R(c3, ry, x1 - 16.f, ry + rowH), kBody, g_t.text3);
        }
        ry += rowH;
    }
    EndRegion(kRegCompare, card.bottom + 24.f);
}

void PaintChargingHistory(float width, float height) {
    const D2D1_RECT_F area = R(0, kHeaderH + 1.f, width, height);
    const float x0 = kPad, x1 = width - kPad;
    float y = BeginRegion(kRegHistory, area) + 20.f;
    y = PageHeading(y, T(L"Charging Session History"), T(L"Locally recorded charging sessions across all wireless devices."), x0, x1);

    const auto sessions = battery_intelligence::GetAllChargingHistory();
    if (sessions.empty()) {
        const D2D1_RECT_F card = R(x0, y, x1, y + 180.f);
        Card(card);
        EmptyState(R(card.left, card.top + 20.f, card.right, card.bottom), kGlyphHistory,
                   T(L"No charging sessions recorded yet. Plug in a device to record history."));
        EndRegion(kRegHistory, card.bottom + 24.f);
        return;
    }

    const float headH = 40.f, rowH = 52.f;
    const D2D1_RECT_F card = R(x0, y, x1, y + headH + rowH * sessions.size());
    Card(card);
    const float cw = x1 - x0 - 32.f;
    const float c0 = x0 + 16.f, c1 = c0 + cw * 0.22f, c2 = c0 + cw * 0.52f, c3 = c0 + cw * 0.72f, c4 = c0 + cw * 0.84f;
    Text(T(L"Date & Time"), R(c0, y, c1 - 12.f, y + headH), kCaptionStrong, g_t.text2);
    Text(T(L"Device"), R(c1, y, c2 - 12.f, y + headH), kCaptionStrong, g_t.text2);
    Text(T(L"Start → End Level"), R(c2, y, c3 - 12.f, y + headH), kCaptionStrong, g_t.text2);
    Text(T(L"Duration"), R(c3, y, c4 - 12.f, y + headH), kCaptionStrong, g_t.text2);
    Text(T(L"Outcome"), R(c4, y, x1 - 16.f, y + headH), kCaptionStrong, g_t.text2);
    float ry = y + headH;
    for (const auto& s : sessions) {
        HLine(x0 + 1.f, x1 - 1.f, ry, g_t.divider);
        if (ry + rowH >= area.top && ry <= area.bottom) {
            Text(LocalDate(s.startTime, true), R(c0, ry, c1 - 12.f, ry + rowH), kBody, g_t.text2);
            Text(s.deviceName, R(c1, ry, c2 - 12.f, ry + rowH), kBody, g_t.text);
            const std::wstring range = std::to_wstring(s.startPercent) + L"% → " + std::to_wstring(s.endPercent) + L"%";
            const float rw = TextWidth(range, kBody);
            Text(range, R(c2, ry, c3 - 12.f, ry + rowH), kBody, g_t.text);
            const int gained = s.endPercent - s.startPercent;
            if (c2 + rw + 48.f < c3 - 12.f && gained > 0)
                Text(L"+" + std::to_wstring(gained) + L"%", R(c2 + rw + 8.f, ry, c3 - 12.f, ry + rowH), kCaption, g_t.success);
            Text(Minutes(s.durationMinutes), R(c3, ry, c4 - 12.f, ry + rowH), kBody, g_t.text2);
            Pill(c4, ry + (rowH - 22.f) / 2.f, s.completed ? T(L"Completed ✓") : T(L"Interrupted"), s.completed ? g_t.success : g_t.caution, false);
        }
        ry += rowH;
    }
    EndRegion(kRegHistory, card.bottom + 24.f);
}

// ---------------- Main paint & window procedure ----------------

void PaintDashboard(HWND w) {
    PAINTSTRUCT ps{};
    BeginPaint(w, &ps);
    if (g_canvas.Begin(w)) {
        Rt()->Clear(&g_t.bg);
        const D2D1_SIZE_F size = Size();
        g_hits.clear();
        std::fill(std::begin(g_regionShown), std::end(g_regionShown), false);
        g_repaint = false;
        const int64_t now = static_cast<int64_t>(std::time(nullptr));
        PaintHeader(size.width);
        switch (g_selectedTab) {
            case 0: PaintOverview(size.width, size.height, now); break;
            case 1: PaintDetails(size.width, size.height, now); break;
            case 2: PaintComparison(size.width, size.height, now); break;
            case 3: PaintChargingHistory(size.width, size.height); break;
        }
        if (!g_canvas.End()) g_repaint = true;
    }
    EndPaint(w, &ps);
    if (g_repaint) InvalidateRect(w, nullptr, FALSE);
}

float ToDip(int px) { return g_canvas.ToDip(px); }

void SelectTab(int tab) {
    g_selectedTab = (tab + 4) % 4;
    InvalidateRect(g_dashWnd, nullptr, FALSE);
}

void SelectIndex(int index) {
    if (g_devices.empty()) return;
    index = std::clamp(index, 0, static_cast<int>(g_devices.size()) - 1);
    if (index != g_selectedDeviceIndex) g_scroll[kRegDetails] = 0;
    g_selectedDeviceIndex = index;
    InvalidateRect(g_dashWnd, nullptr, FALSE);
}

void UpdateHover(HWND w, float x, float y) {
    const Hit* h = HitAt(x, y);
    const HitKind kind = h ? h->kind : HitKind::None;
    const int index = h ? h->index : -1;
    if (kind == g_hoverKind && index == g_hoverIndex) return;
    g_hoverKind = kind;
    g_hoverIndex = index;
    InvalidateRect(w, nullptr, FALSE);
}

void OnClick(HWND w, float x, float y) {
    const Hit* h = HitAt(x, y);
    if (!h) return;
    switch (h->kind) {
        case HitKind::Tab: SelectTab(h->index); break;
        case HitKind::Card:
            SelectIndex(h->index);
            g_scroll[kRegDetails] = 0;
            SelectTab(1);
            break;
        case HitKind::ListItem: SelectIndex(h->index); break;
        default: break;
    }
    UpdateHover(w, x, y);
}

LRESULT CALLBACK DashboardProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE: {
            g_canvas.SetDpi(static_cast<float>(GetDpiForWindow(w)));
            LoadTheme(AppsUseLightTheme());
            ApplyTitleBar(w);
            return 0;
        }
        case WM_SETTINGCHANGE:
            if (lp && !lstrcmpW(reinterpret_cast<LPCWSTR>(lp), L"ImmersiveColorSet")) {
                LoadTheme(AppsUseLightTheme());
                ApplyTitleBar(w);
                InvalidateRect(w, nullptr, FALSE);
            }
            break;
        case WM_DWMCOLORIZATIONCOLORCHANGED:
            LoadTheme(AppsUseLightTheme());
            ApplyTitleBar(w);
            InvalidateRect(w, nullptr, FALSE);
            break;
        case WM_DPICHANGED: {
            g_canvas.SetDpi(static_cast<float>(HIWORD(wp)));
            const RECT* r = reinterpret_cast<const RECT*>(lp);
            SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!g_trackingMouse) {
                TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, w, 0 };
                g_trackingMouse = TrackMouseEvent(&tme) != FALSE;
            }
            UpdateHover(w, ToDip(GET_X_LPARAM(lp)), ToDip(GET_Y_LPARAM(lp)));
            return 0;
        }
        case WM_MOUSELEAVE:
            g_trackingMouse = false;
            g_hoverKind = HitKind::None;
            g_hoverIndex = -1;
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT && g_hoverKind != HitKind::None) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            break;
        case WM_LBUTTONDOWN:
            OnClick(w, ToDip(GET_X_LPARAM(lp)), ToDip(GET_Y_LPARAM(lp)));
            return 0;
        case WM_MOUSEWHEEL: {
            POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            ScreenToClient(w, &pt);
            const float x = ToDip(pt.x), y = ToDip(pt.y);
            UINT lines = 3;
            SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
            const float step = (lines == WHEEL_PAGESCROLL ? 400.f : 16.f * std::max<UINT>(lines, 1)) * GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA;
            for (int r = 0; r < kRegCount; r++) {
                if (g_regionShown[r] && Inside(g_regionRect[r], x, y)) {
                    ScrollBy(static_cast<Region>(r), -step);
                    break;
                }
            }
            UpdateHover(w, x, y);
            return 0;
        }
        case WM_KEYDOWN: {
            const bool ctrl = GetKeyState(VK_CONTROL) < 0;
            const Region main = MainRegion();
            const float page = std::max(80.f, g_regionRect[main].bottom - g_regionRect[main].top - 48.f);
            switch (wp) {
                case VK_TAB:
                    if (ctrl) SelectTab(g_selectedTab + (GetKeyState(VK_SHIFT) < 0 ? -1 : 1));
                    return 0;
                case VK_PRIOR: ScrollBy(main, -page); return 0;
                case VK_NEXT: ScrollBy(main, page); return 0;
                case VK_HOME: ScrollBy(main, -g_scroll[main]); return 0;
                case VK_END: ScrollBy(main, g_scrollMax[main]); return 0;
                case VK_UP:
                    if (g_selectedTab == 1) SelectIndex(g_selectedDeviceIndex - 1);
                    else ScrollBy(main, -48.f);
                    return 0;
                case VK_DOWN:
                    if (g_selectedTab == 1) SelectIndex(g_selectedDeviceIndex + 1);
                    else ScrollBy(main, 48.f);
                    return 0;
            }
            break;
        }
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lp);
            const UINT dpi = GetDpiForWindow(w);
            info->ptMinTrackSize.x = MulDiv(720, dpi ? dpi : 96, 96);
            info->ptMinTrackSize.y = MulDiv(520, dpi ? dpi : 96, 96);
            return 0;
        }
        case WM_SIZE:
            g_canvas.Resize(LOWORD(lp), HIWORD(lp));
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        case WM_PAINT:
            PaintDashboard(w);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_CLOSE:
            DestroyWindow(w);
            return 0;
        case WM_DESTROY:
            g_dashWnd = nullptr;
            g_canvas.Discard();
            g_hits.clear();
            g_hoverKind = HitKind::None;
            g_hoverIndex = -1;
            g_trackingMouse = false;
            return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

}  // namespace

void Show(HWND owner) {
    if (g_dashWnd && IsWindow(g_dashWnd)) {
        ShowWindow(g_dashWnd, SW_RESTORE);
        SetForegroundWindow(g_dashWnd);
        InvalidateRect(g_dashWnd, nullptr, FALSE);
        return;
    }

    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.hInstance = inst;
    wc.lpfnWndProc = DashboardProc;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kDashboardClass;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    RegisterClassExW(&wc);

    // Open on the monitor under the mouse: created there first, so the window gets that monitor's DPI.
    POINT cursor{};
    GetCursorPos(&cursor);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST), &mi);
    const RECT work = mi.rcWork;
    g_dashWnd = CreateWindowExW(WS_EX_APPWINDOW, kDashboardClass, T(L"BatteryHub Dashboard"), WS_OVERLAPPEDWINDOW,
                                work.left + 40, work.top + 40, 400, 300, owner, nullptr, inst, nullptr);
    if (!g_dashWnd) return;

    // 1120 x 760 DIPs of client area, at most 92% of the work area, centred.
    const UINT dpi = GetDpiForWindow(g_dashWnd);
    RECT bounds{ 0, 0, MulDiv(1120, dpi, 96), MulDiv(760, dpi, 96) };
    AdjustWindowRectExForDpi(&bounds, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_APPWINDOW, dpi);
    const int workW = work.right - work.left, workH = work.bottom - work.top;
    const int winW = std::min<int>(bounds.right - bounds.left, workW * 92 / 100);
    const int winH = std::min<int>(bounds.bottom - bounds.top, workH * 92 / 100);
    SetWindowPos(g_dashWnd, nullptr, work.left + (workW - winW) / 2, work.top + (workH - winH) / 2, winW, winH,
                 SWP_NOZORDER | SWP_NOACTIVATE);

    ShowWindow(g_dashWnd, SW_SHOWNORMAL);
    UpdateWindow(g_dashWnd);
    SetForegroundWindow(g_dashWnd);
}

void Close() {
    if (g_dashWnd && IsWindow(g_dashWnd)) DestroyWindow(g_dashWnd);
}

bool IsOpen() { return g_dashWnd && IsWindow(g_dashWnd); }

void UpdateDevices(const std::vector<DeviceStatus>& devices, const battery_history::Store& store) {
    g_devices = devices;
    g_store = store;
    if (g_selectedDeviceIndex >= static_cast<int>(g_devices.size())) g_selectedDeviceIndex = 0;
    if (g_dashWnd && IsWindow(g_dashWnd)) InvalidateRect(g_dashWnd, nullptr, FALSE);
}

void SelectDevice(const std::wstring& key) {
    for (size_t i = 0; i < g_devices.size(); ++i) {
        if (g_devices[i].key == key) {
            if (static_cast<int>(i) != g_selectedDeviceIndex) g_scroll[kRegDetails] = 0;
            g_selectedDeviceIndex = static_cast<int>(i);
            g_selectedTab = 1;  // Details tab
            if (g_dashWnd && IsWindow(g_dashWnd)) InvalidateRect(g_dashWnd, nullptr, FALSE);
            break;
        }
    }
}

}  // namespace dashboard
