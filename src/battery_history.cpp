#include "battery_history.h"
#include "fluent.h"
#include "history_model.h"
#include "demo_history.h"
#include "runtime_estimate.h"
#include "i18n.h"
#include "memory_trim.h"

#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <ctime>
#include <string>
#include <vector>

namespace battery_history {
namespace {

Store g_store;
std::set<std::wstring> g_keysAtStartup;  // see KeysAtStartup()
bool g_demo = false;
std::wstring g_file;
HWND g_view = nullptr;
void (*g_openDashboard)(const std::wstring& key) = nullptr;
std::wstring g_key, g_name;
int g_days = 7;
constexpr int64_t kSecondsPerDay = 86400;
constexpr DWORD kMaxFileBytes = 4 * 1024 * 1024;
constexpr DWORD kCompactAfterBytes = 1024 * 1024;
const wchar_t kWindowClass[] = L"WirelessBatteryHistoryViewer";

int64_t UtcNow() { return static_cast<int64_t>(std::time(nullptr)); }

// Plain ASCII rows only, with a hex-encoded device key. No telemetry is uploaded.
std::wstring HistoryPath() {
    wchar_t appdata[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", appdata, MAX_PATH);
    if (!n || n >= MAX_PATH) return {};
    std::wstring folder = std::wstring(appdata) + L"\\WirelessBattery";
    if (!CreateDirectoryW(folder.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return {};
    return folder + L"\\battery_history.tsv";
}

bool WriteAll(HANDLE file, const std::string& data) {
    size_t offset = 0;
    while (offset < data.size()) {
        DWORD written = 0;
        DWORD count = static_cast<DWORD>(std::min<size_t>(data.size() - offset, 1 << 20));
        if (!WriteFile(file, data.data() + offset, count, &written, nullptr) || !written) return false;
        offset += written;
    }
    return true;
}

bool Rewrite() {
    if (g_file.empty()) return false;
    // Bound the on-disk file even if device keys are unusually long.
    std::string bytes = g_store.Serialize();
    while (bytes.size() > 2 * 1024 * 1024 && !g_store.samples.empty()) {
        const size_t drop = std::max<size_t>(1, g_store.samples.size() / 8);
        g_store.samples.erase(g_store.samples.begin(), g_store.samples.begin() + drop);
        bytes = g_store.Serialize();
    }
    const std::wstring temp = g_file + L".tmp";
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    const bool ok = WriteAll(file, bytes) && FlushFileBuffers(file);
    CloseHandle(file);
    if (!ok || !MoveFileExW(temp.c_str(), g_file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp.c_str());
        return false;
    }
    return true;
}

// Applies `change` to the store and saves it; undone if the file could not be saved.
template <class Change>
bool ChangeAndSave(Change change) {
    Store before = g_store;
    change(g_store);
    if (Rewrite()) return true;
    g_store = std::move(before);
    return false;
}

void Append(const Sample& s) {
    if (g_file.empty()) return;
    const std::string line = Encode(s);
    HANDLE file = CreateFileW(g_file.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                              OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return;
    const bool ok = WriteAll(file, line);
    LARGE_INTEGER size{};
    const bool compact = ok && GetFileSizeEx(file, &size) && size.QuadPart > kCompactAfterBytes;
    CloseHandle(file);
    if (compact) Rewrite();
}

void Load() {
    if (g_file.empty()) return;
    HANDLE file = CreateFileW(g_file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return; // first run
    LARGE_INTEGER length{};
    if (!GetFileSizeEx(file, &length) || length.QuadPart < 0 || length.QuadPart > kMaxFileBytes) {
        CloseHandle(file); g_file.clear(); return; // leave an unexpectedly large file untouched
    }
    std::string data(static_cast<size_t>(length.QuadPart), '\0');
    size_t offset = 0;
    bool ok = true;
    while (offset < data.size()) {
        DWORD got = 0;
        DWORD count = static_cast<DWORD>(std::min<size_t>(data.size()-offset, 1 << 20));
        if (!ReadFile(file, &data[offset], count, &got, nullptr) || !got) { ok = false; break; }
        offset += got;
    }
    CloseHandle(file);
    if (!ok) return;
    g_store.Load(data, UtcNow());
    if (data != g_store.Serialize()) Rewrite(); // remove expired/malformed/incomplete records at startup
}

std::vector<Sample> Visible(int64_t now) {
    const int64_t since = now - static_cast<int64_t>(g_days) * kSecondsPerDay;
    if (!g_demo) return g_store.For(g_key, since, now);
    auto points = DemoSamples(g_key, now);
    points.erase(std::remove_if(points.begin(), points.end(), [since](const Sample& s) {
        return s.timestamp < since;
    }), points.end());
    return points;
}

// ---------------- Battery history viewer ----------------
// Drawn with Direct2D and DirectWrite in device-independent pixels, in the Windows 11 style it shares with
// the dashboard (fluent.h): light / dark theme, the system accent colour, Segoe UI Variable and Segoe Fluent
// Icons. The render target carries the window's DPI, so WM_DPICHANGED only has to pass the new DPI on.
// Clickable areas are recorded while painting and used for hover, the hand cursor and clicks.

using namespace fluent;

constexpr int64_t kMaxConnectedGap = 4 * 3600;
constexpr int kRangeDays[3] = { 1, 7, 30 };
const wchar_t kGlyphBack[] = L"\xE72B";
const wchar_t kGlyphDelete[] = L"\xE74D";

Canvas g_canvas;
enum class HitKind { None, Range, Clear, Back };
struct Hit {
    D2D1_RECT_F rect;
    HitKind kind;
    int index;
};
std::vector<Hit> g_hits;
HitKind g_hoverKind = HitKind::None, g_pressKind = HitKind::None;
int g_hoverIndex = -1, g_pressIndex = -1;
bool g_trackingMouse = false;
D2D1_RECT_F g_plot{};
bool g_plotShown = false;
float g_mouseX = -1.f, g_mouseY = -1.f;  // DIPs; -1 when the mouse is outside the window

std::wstring FormatRemaining(double hours) {
    // Rounded whole hours. Avoid giving a minute-accurate forecast from integer battery percentages.
    const int total = static_cast<int>(std::round(hours));
    const int days = total / 24;
    const int hrs = total % 24;
    if (days > 0) return TF(L"~{days} d {hours} h", {
        {L"days", std::to_wstring(days)}, {L"hours", std::to_wstring(hrs)}});
    return TF(L"~{hours} h", {{L"hours", std::to_wstring(total)}});
}

void AddHit(const D2D1_RECT_F& r, HitKind kind, int index) { g_hits.push_back({ r, kind, index }); }

const Hit* HitAt(float x, float y) {
    for (auto it = g_hits.rbegin(); it != g_hits.rend(); ++it)
        if (Inside(it->rect, x, y)) return &*it;
    return nullptr;
}

bool Hovered(HitKind kind, int index) { return g_hoverKind == kind && g_hoverIndex == index; }
bool Pressed(HitKind kind, int index) { return g_pressKind == kind && g_pressIndex == index && Hovered(kind, index); }

int RangeIndex() { return g_days == 1 ? 0 : g_days == 30 ? 2 : 1; }
const wchar_t* RangeLabel(int i) { return T(i == 0 ? L"Last 24 hours" : i == 1 ? L"Last 7 days" : L"Last 30 days"); }

std::tm LocalTm(int64_t t) {
    std::time_t tt = static_cast<std::time_t>(t);
    std::tm tmv{};
    localtime_s(&tmv, &tt);
    return tmv;
}

SYSTEMTIME ToSystemTime(const std::tm& tmv) {
    SYSTEMTIME st{};
    st.wYear = static_cast<WORD>(tmv.tm_year + 1900);
    st.wMonth = static_cast<WORD>(tmv.tm_mon + 1);
    st.wDay = static_cast<WORD>(tmv.tm_mday);
    st.wDayOfWeek = static_cast<WORD>(tmv.tm_wday);
    st.wHour = static_cast<WORD>(tmv.tm_hour);
    st.wMinute = static_cast<WORD>(tmv.tm_min);
    return st;
}

std::wstring LocalTime(int64_t t) {
    SYSTEMTIME st = ToSystemTime(LocalTm(t));
    wchar_t buf[64]{};
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, buf, 64);
    return buf;
}

// Day and month in the user's own order and words ("17. Dez", "Dec 17"), from the locale's month-day pattern.
std::wstring DayMonth(int64_t t) {
    SYSTEMTIME st = ToSystemTime(LocalTm(t));
    wchar_t pattern[80]{}, buf[80]{};
    std::wstring pic;
    if (GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SMONTHDAY, pattern, 80) > 1) {
        pic = pattern;
        const size_t m = pic.find(L"MMMM");
        if (m != std::wstring::npos) pic.erase(m, 1);  // the short month name
    }
    if (pic.empty() || !GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &st, pic.c_str(), buf, 80, nullptr))
        GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &st, nullptr, buf, 80, nullptr);
    return buf;
}

// Tick marks for the time axis: every 6 hours over a day, every day over a week, every 5 days over a month,
// on local time boundaries (midnight, 06:00, ...), newest first.
std::vector<int64_t> AxisTicks(int64_t from, int64_t now) {
    std::vector<int64_t> out;
    std::tm base = LocalTm(now);
    base.tm_min = base.tm_sec = 0;
    if (g_days == 1) base.tm_hour -= base.tm_hour % 6;
    else base.tm_hour = 0;
    base.tm_isdst = -1;
    for (int k = 0; k < 64; k++) {
        std::tm tmv = base;
        if (g_days == 1) tmv.tm_hour -= 6 * k;
        else tmv.tm_mday -= (g_days == 30 ? 5 : 1) * k;
        tmv.tm_isdst = -1;
        const int64_t t = static_cast<int64_t>(std::mktime(&tmv));
        if (t < from) break;
        if (t <= now) out.push_back(t);
    }
    return out;
}

struct EstimateText {
    std::wstring value, details;
    D2D1_COLOR_F color;
};

// The viewer's time to empty: at the usual daily use once a day of readings since the last charge is there (the
// value that says when to charge), otherwise at the current use; the details say which, and how it was measured.
EstimateText Estimate(const RuntimeEstimate& forecast, const DailyEstimate& daily) {
    if (daily.ready) {
        std::wstring details = TF(L"At your usual use: {rate} pp a day, measured over {days} days since the last charge.",
                                  { { L"rate", OneDecimal(daily.percentPerDay) }, { L"days", OneDecimal(daily.observedDays) } });
        if (forecast.state == RuntimeState::Ready)
            details += L" " + TF(L"While in use: {rate} pp an hour.", { { L"rate", OneDecimal(forecast.percentPerHour) } });
        return { FormatRemaining(daily.hoursRemaining), details, g_t.accent };
    }
    switch (forecast.state) {
        case RuntimeState::Ready:
            return { FormatRemaining(forecast.hoursRemaining),
                     TF(L"At the current use: {rate} pp an hour, from {count} readings. After a whole day of readings, nights and breaks count too.",
                        { { L"rate", OneDecimal(forecast.percentPerHour) }, { L"count", std::to_wstring(forecast.sampleCount) } }),
                     g_t.accent };
        case RuntimeState::Charging:
            return { T(L"Currently charging"), T(L"No remaining-time estimate while charging."), g_t.success };
        case RuntimeState::Stale:
            return { T(L"No recent readings"), T(L"Connect the device to resume forecasting."), g_t.text };
        case RuntimeState::Flat:
            return { T(L"Insufficient decline"), T(L"A measurable discharge trend is required."), g_t.text };
        default:
            return { T(L"Collecting data"), T(L"Requires 4 readings, 2 hours and 3 percentage points of decline."), g_t.text };
    }
}

// Two consecutive readings are joined by a line when they are close in time and level.
bool Joined(const Sample& a, const Sample& b) {
    return b.timestamp > a.timestamp && b.timestamp - a.timestamp <= kMaxConnectedGap && std::abs(b.percent - a.percent) <= 25;
}

void PaintChart(const D2D1_RECT_F& card, const std::vector<Sample>& points, int64_t now) {
    Card(card);
    const float left = card.left + 20.f, right = card.right - 20.f;
    // Legend
    float lx = left;
    const struct { const wchar_t* text; D2D1_COLOR_F color; } legend[] = {
        { T(L"Battery level"), g_t.accent }, { T(L"Rising (charging)"), g_t.success } };
    for (const auto& item : legend) {
        Fill(R(lx, card.top + 23.f, lx + 14.f, card.top + 26.f), item.color, 1.5f);
        const float tw = TextWidth(item.text, kCaption);
        Text(item.text, R(lx + 20.f, card.top + 14.f, std::min(lx + 20.f + tw + 2.f, right), card.top + 34.f), kCaption, g_t.text2);
        lx += 20.f + tw + 20.f;
    }

    const std::wstring note = T(L"Trend estimates are approximate; missing samples are not inferred.");
    const float noteH = TextHeight(note, kCaption, right - left);
    const float noteTop = card.bottom - 14.f - noteH;
    Text(note, R(left, noteTop, right, noteTop + noteH + 2.f), kCaption, g_t.text3, kLeft, true);

    const float labelW = std::max(TextWidth(L"100%", kCaption), TextWidth(L"0%", kCaption)) + 10.f;
    const D2D1_RECT_F plot = R(left + labelW, card.top + 50.f, right, noteTop - 34.f);
    if (plot.bottom - plot.top < 40.f || plot.right - plot.left < 120.f) return;
    g_plot = plot;
    g_plotShown = true;
    const float pw = plot.right - plot.left, ph = plot.bottom - plot.top;
    const int64_t span = static_cast<int64_t>(g_days) * kSecondsPerDay;
    const int64_t since = now - span;
    auto X = [&](int64_t t) { return plot.left + pw * static_cast<float>(std::clamp<int64_t>(t - since, 0, span)) / static_cast<float>(span); };
    auto Y = [&](int p) { return plot.bottom - ph * std::clamp(p, 0, 100) / 100.f; };

    // Grid: levels every 25 %, and the time ticks with their labels below the plot.
    for (int level = 0; level <= 100; level += 25) {
        const float y = Y(level);
        HLine(plot.left, plot.right, y, level == 0 ? g_t.stroke : g_t.divider);
        Text(std::to_wstring(level) + L"%", R(left - 4.f, y - 9.f, plot.left - 8.f, y + 9.f), kCaption, g_t.text3, kRight);
    }
    float lastLabelLeft = plot.right + 1000.f;
    for (int64_t t : AxisTicks(since, now)) {
        const float x = X(t);
        VLine(x, plot.top, plot.bottom, Alpha(g_t.divider, 0.7f));
        const std::wstring label = g_days == 1 ? LocalTime(t) : DayMonth(t);
        const float lw = TextWidth(label, kCaption);
        float l = std::clamp(x - lw / 2.f, plot.left, plot.right - lw);
        if (l + lw + 12.f > lastLabelLeft) continue;  // would overlap the label to its right
        Text(label, R(l, plot.bottom + 6.f, l + lw + 1.f, plot.bottom + 26.f), kCaption, g_t.text3);
        lastLabelLeft = l;
    }

    if (points.empty()) {
        const std::wstring msg = T(L"No readings in this period");
        const float mw = TextWidth(msg, kBody) + 32.f, cx = (plot.left + plot.right) / 2.f, cy = (plot.top + plot.bottom) / 2.f;
        Fill(R(cx - mw / 2.f, cy - 16.f, cx + mw / 2.f, cy + 16.f), g_t.card, 16.f);
        Text(msg, R(cx - mw / 2.f, cy - 16.f, cx + mw / 2.f, cy + 16.f), kBody, g_t.text2, kCenter);
        return;
    }

    const D2D1_RECT_F clip = R(plot.left - 6.f, plot.top - 6.f, plot.right + 6.f, plot.bottom + 1.f);
    Rt()->PushAxisAlignedClip(&clip, D2D1_ANTIALIAS_MODE_ALIASED);
    // Shaded area under each joined run of readings.
    size_t runStart = 0;
    for (size_t i = 1; i <= points.size(); i++) {
        if (i < points.size() && Joined(points[i - 1], points[i])) continue;
        if (i - runStart >= 2) {
            ID2D1PathGeometry* geo = nullptr;
            ID2D1GeometrySink* sink = nullptr;
            if (SUCCEEDED(D2D()->CreatePathGeometry(&geo)) && SUCCEEDED(geo->Open(&sink))) {
                sink->BeginFigure(D2D1_POINT_2F{ X(points[runStart].timestamp), plot.bottom }, D2D1_FIGURE_BEGIN_FILLED);
                for (size_t k = runStart; k < i; k++) sink->AddLine(D2D1_POINT_2F{ X(points[k].timestamp), Y(points[k].percent) });
                sink->AddLine(D2D1_POINT_2F{ X(points[i - 1].timestamp), plot.bottom });
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->Close();
                SetColor(Alpha(g_t.accent, g_light ? 0.10f : 0.14f));
                Rt()->FillGeometry(geo, Brush(), nullptr);
            }
            if (sink) sink->Release();
            if (geo) geo->Release();
        }
        runStart = i;
    }
    // The line: blue while the level falls or holds, green where it rose (charging).
    for (size_t i = 0; i < points.size(); i++) {
        const bool before = i > 0 && Joined(points[i - 1], points[i]);
        const bool after = i + 1 < points.size() && Joined(points[i], points[i + 1]);
        if (before) {
            const bool rising = points[i].percent > points[i - 1].percent;
            SetColor(rising ? g_t.success : g_t.accent);
            Rt()->DrawLine(D2D1_POINT_2F{ X(points[i - 1].timestamp), Y(points[i - 1].percent) },
                           D2D1_POINT_2F{ X(points[i].timestamp), Y(points[i].percent) }, Brush(), 2.f, RoundStroke());
        }
        if (!before && !after && i + 1 != points.size()) Dot(X(points[i].timestamp), Y(points[i].percent), 2.5f, g_t.accent);
    }
    // The newest reading, ringed.
    const Sample& last = points.back();
    const D2D1_COLOR_F lastColor = points.size() >= 2 && Joined(points[points.size() - 2], last) &&
                                           last.percent > points[points.size() - 2].percent
                                       ? g_t.success
                                       : g_t.accent;
    Dot(X(last.timestamp), Y(last.percent), 6.f, g_t.card);
    Dot(X(last.timestamp), Y(last.percent), 4.f, lastColor);
    Rt()->PopAxisAlignedClip();

    // Hover: the nearest reading, with its level and time.
    if (g_mouseX >= plot.left - 8.f && g_mouseX <= plot.right + 8.f && g_mouseY >= plot.top - 8.f && g_mouseY <= plot.bottom + 8.f) {
        size_t best = 0;
        float bestD = 1e9f;
        for (size_t i = 0; i < points.size(); i++) {
            const float d = std::fabs(X(points[i].timestamp) - g_mouseX);
            if (d < bestD) {
                bestD = d;
                best = i;
            }
        }
        if (bestD <= 40.f) {
            const Sample& s = points[best];
            const float px = X(s.timestamp), py = Y(s.percent);
            VLine(px, plot.top, plot.bottom, Alpha(g_t.text3, 0.6f));
            Dot(px, py, 6.f, g_t.card);
            Dot(px, py, 4.f, g_t.text);
            const std::wstring value = std::to_wstring(s.percent) + L"%" + (s.charging ? std::wstring(L"  ·  ") + T(L"Charging") : L"");
            const std::wstring when = g_days == 1 ? LocalTime(s.timestamp) : LocalDate(s.timestamp, true);
            const float tw = std::max(TextWidth(value, kBodyStrong), TextWidth(when, kCaption)) + 24.f;
            const float th = 52.f;
            float tx = px + 12.f;
            if (tx + tw > card.right - 8.f) tx = px - 12.f - tw;
            float ty = std::clamp(py - th - 10.f, card.top + 8.f, plot.bottom - th);
            const D2D1_RECT_F tip = R(tx, ty, tx + tw, ty + th);
            Fill(R(tip.left, tip.top + 2.f, tip.right, tip.bottom + 2.f), Hex(0x000000, g_light ? 0.06f : 0.25f), 8.f);
            Fill(tip, g_light ? g_t.card : Hex(0x2C2C2C), 8.f);
            Outline(tip, g_t.stroke, 8.f, Px());
            Text(value, R(tip.left + 12.f, tip.top + 7.f, tip.right - 8.f, tip.top + 27.f), kBodyStrong, g_t.text);
            Text(when, R(tip.left + 12.f, tip.top + 27.f, tip.right - 8.f, tip.top + 45.f), kCaption, g_t.text2);
        }
    }
}

void Paint(HWND w) {
    PAINTSTRUCT ps{};
    BeginPaint(w, &ps);
    bool again = false;
    if (g_canvas.Begin(w)) {
        Rt()->Clear(&g_t.bg);
        const D2D1_SIZE_F size = Size();
        g_hits.clear();
        g_plotShown = false;
        const float pad = 24.f, x0 = pad, x1 = size.width - pad;
        const int64_t now = UtcNow();
        auto points = Visible(now);
        std::stable_sort(points.begin(), points.end(), [](const Sample& a, const Sample& b) { return a.timestamp < b.timestamp; });
        const Stats stats = Summarize(points);
        const auto forecastPoints = g_demo ? DemoSamples(g_key, now) : g_store.For(g_key, now - kRetentionSeconds, now);
        const RuntimeEstimate forecast = EstimateRuntime(forecastPoints, now);
        const DailyEstimate daily = EstimateDaily(forecastPoints, now);

        // Command row: back to the dashboard, and clearing this device's history.
        float y = 16.f;
        float backRight = x0;
        if (g_openDashboard) {
            const std::wstring back = T(L"Return to dashboard");
            const D2D1_RECT_F r = R(x0 - 8.f, y, x0 - 8.f + ButtonWidth(back, kGlyphBack), y + 32.f);
            Button(r, back, ButtonStyle::Subtle, Hovered(HitKind::Back, 0), Pressed(HitKind::Back, 0), true, kGlyphBack);
            AddHit(r, HitKind::Back, 0);
            backRight = r.right;
        }
        {
            const std::wstring clear = T(L"Clear device history");
            const float cw = std::min(ButtonWidth(clear, kGlyphDelete), x1 - backRight - 16.f);
            const D2D1_RECT_F r = R(x1 - cw, y, x1, y + 32.f);
            const D2D1_COLOR_F red = g_t.critical;
            Button(r, clear, ButtonStyle::Standard, Hovered(HitKind::Clear, 0), Pressed(HitKind::Clear, 0), !g_demo, kGlyphDelete, &red);
            if (!g_demo) AddHit(r, HitKind::Clear, 0);
        }
        y += 32.f + 20.f;

        // Heading: the device, what this is, and the time range on the right (or below on a narrow window).
        float segW = 8.f;
        for (int i = 0; i < 3; i++) segW += TextWidth(RangeLabel(i), kBodyStrong) + 32.f;
        const float titleW = std::max(TextWidth(g_name, kTitle), TextWidth(T(L"Battery history"), kBody));
        const bool segBeside = x0 + titleW + 32.f + segW <= x1;  // a long name gets the whole row
        const float titleRight = segBeside ? x1 - segW - 32.f : x1;
        Text(g_name, R(x0, y, titleRight, y + 38.f), kTitle, g_t.text);
        std::wstring sub = T(L"Battery history");
        if (g_demo) sub += std::wstring(L"  ·  ") + T(L"Demo readings (not saved)");
        Text(sub, R(x0, y + 38.f, titleRight, y + 60.f), kBody, g_t.text2);
        float segTop = segBeside ? y + 12.f : y + 72.f;
        {
            const D2D1_RECT_F seg = R(segBeside ? x1 - segW : x0, segTop, (segBeside ? x1 - segW : x0) + segW, segTop + 40.f);
            Fill(seg, g_t.subtle, 8.f);
            Outline(seg, Alpha(g_t.stroke, 0.8f), 8.f, Px());
            float sx = seg.left + 4.f;
            for (int i = 0; i < 3; i++) {
                const bool active = i == RangeIndex();
                const std::wstring label = RangeLabel(i);
                const float iw = TextWidth(label, kBodyStrong) + 32.f;
                const D2D1_RECT_F r = R(sx, seg.top + 4.f, sx + iw, seg.bottom - 4.f);
                if (active) {
                    Fill(r, g_light ? g_t.card : Hex(0xFFFFFF, 0.08f), 6.f);
                    Outline(r, g_t.stroke, 6.f, Px());
                    const float cx = (r.left + r.right) / 2.f;
                    Fill(R(cx - 8.f, r.bottom - 3.f, cx + 8.f, r.bottom), g_t.accent, 1.5f);
                } else if (Hovered(HitKind::Range, i)) {
                    Fill(r, Pressed(HitKind::Range, i) ? g_t.subtle : g_t.subtleStrong, 6.f);
                }
                Text(label, r, active ? kBodyStrong : kBody, active ? g_t.text : g_t.text2, kCenter);
                if (!active) AddHit(r, HitKind::Range, i);
                sx = r.right;
            }
            y = std::max(y + 60.f, seg.bottom) + 20.f;
        }

        // Figures for the period.
        {
            const float w = x1 - x0, gap = 12.f;
            const int cols = w >= 5 * 130.f + 4 * gap ? 5 : 3;
            const float tileW = (w - (cols - 1) * gap) / cols, tileH = 80.f;
            const wchar_t* headings[] = { L"Latest", L"Lowest", L"Highest", L"Change", L"Readings" };
            std::wstring values[] = {
                stats.count ? std::to_wstring(stats.last) + L"%" : L"—",
                stats.count ? std::to_wstring(stats.lowest) + L"%" : L"—",
                stats.count ? std::to_wstring(stats.highest) + L"%" : L"—",
                L"—",
                std::to_wstring(stats.count),
            };
            D2D1_COLOR_F colors[] = { g_t.accent, g_t.text, g_t.text, g_t.text, g_t.text };
            std::wstring unit;
            if (stats.count >= 2) {
                const int change = stats.last - stats.first;
                values[3] = (change > 0 ? L"+" : change < 0 ? L"−" : L"±") + std::to_wstring(std::abs(change));
                unit = T(L"pp");
                colors[3] = change < 0 ? g_t.critical : change > 0 ? g_t.success : g_t.text;
            }
            if (!stats.count) colors[0] = g_t.text3;
            for (int i = 0; i < 5; i++) {
                const float tx = x0 + (i % cols) * (tileW + gap);
                const float ty = y + (i / cols) * (tileH + gap);
                const D2D1_RECT_F r = R(tx, ty, tx + tileW, ty + tileH);
                Card(r);
                Text(T(headings[i]), R(r.left + 16.f, r.top + 12.f, r.right - 12.f, r.top + 30.f), kCaption, g_t.text2);
                const float vw = TextWidth(values[i], kSubtitle);
                Text(values[i], R(r.left + 16.f, r.top + 34.f, r.right - 12.f, r.top + 66.f), kSubtitle, colors[i]);
                if (i == 3 && !unit.empty() && r.left + 16.f + vw + 6.f + TextWidth(unit, kCaption) <= r.right - 12.f)
                    Text(unit, R(r.left + 16.f + vw + 6.f, r.top + 40.f, r.right - 12.f, r.top + 64.f), kCaption, g_t.text2);
            }
            y += ((5 + cols - 1) / cols) * (tileH + gap);
        }

        // Estimated time to empty.
        {
            const EstimateText e = Estimate(forecast, daily);
            const float w = x1 - x0;
            const float leftW = std::max(TextWidth(e.value, kSubtitle), TextWidth(T(L"Estimated time to empty"), kCaption)) + 32.f;
            const float detailsW = w - 32.f - leftW - 24.f;
            const bool beside = detailsW >= 240.f;
            const float dw = beside ? detailsW : w - 32.f;
            const float dh = TextHeight(e.details, kCaption, dw);
            const float h = beside ? std::max(80.f, dh + 32.f) : 16.f + 18.f + 4.f + 32.f + 6.f + dh + 16.f;
            const D2D1_RECT_F card = R(x0, y, x1, y + h);
            Card(card);
            Fill(R(card.left, card.top + 12.f, card.left + 3.f, card.bottom - 12.f), e.color, 1.5f);
            Text(T(L"Estimated time to empty"), R(x0 + 16.f, y + 12.f, x0 + 16.f + leftW, y + 30.f), kCaption, g_t.text2);
            Text(e.value, R(x0 + 16.f, y + 34.f, beside ? x0 + 16.f + leftW : x1 - 16.f, y + 66.f), kSubtitle, e.color);
            if (beside) {
                // Beside the value, on its line when it fits there; otherwise centred in the card.
                const float dl = x1 - 16.f - detailsW;
                const float dt = dh <= 32.f ? y + 34.f + (32.f - dh) / 2.f : card.top + (h - dh) / 2.f;
                Text(e.details, R(dl, dt, x1 - 16.f, dt + dh + 2.f), kCaption, g_t.text2, kLeft, true);
            } else {
                Text(e.details, R(x0 + 16.f, y + 72.f, x1 - 16.f, y + 74.f + dh), kCaption, g_t.text2, kLeft, true);
            }
            y = card.bottom + 12.f;
        }

        // The chart fills the rest of the window.
        PaintChart(R(x0, y, x1, std::max(y + 220.f, size.height - pad)), points, now);
        again = !g_canvas.End();
    }
    EndPaint(w, &ps);
    if (again) InvalidateRect(w, nullptr, FALSE);
}

void UpdateHover(HWND w, float x, float y) {
    const bool chartBefore = g_plotShown && g_mouseX >= 0 &&
                             Inside(R(g_plot.left - 48.f, g_plot.top - 8.f, g_plot.right + 48.f, g_plot.bottom + 8.f), g_mouseX, g_mouseY);
    g_mouseX = x;
    g_mouseY = y;
    const bool chartNow = g_plotShown && x >= 0 &&
                          Inside(R(g_plot.left - 48.f, g_plot.top - 8.f, g_plot.right + 48.f, g_plot.bottom + 8.f), x, y);
    const Hit* h = x >= 0 ? HitAt(x, y) : nullptr;
    const HitKind kind = h ? h->kind : HitKind::None;
    const int index = h ? h->index : -1;
    if (kind != g_hoverKind || index != g_hoverIndex || chartBefore || chartNow) {
        g_hoverKind = kind;
        g_hoverIndex = index;
        InvalidateRect(w, nullptr, FALSE);
    }
}

void SetRange(HWND w, int index) {
    g_days = kRangeDays[std::clamp(index, 0, 2)];
    InvalidateRect(w, nullptr, FALSE);
}

void ConfirmClear(HWND w) {
    if (g_demo) return;
    if (MessageBoxW(w, T(L"Clear battery history for this device?"), T(L"Battery history"), MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES)
        return;
    if (!ChangeAndSave([](Store& s) { s.Clear(g_key); }))
        MessageBoxW(w, T(L"Could not save history changes."), T(L"Battery history"), MB_OK | MB_ICONWARNING);
    InvalidateRect(w, nullptr, FALSE);
}

void ReturnToDashboard(HWND w) {
    if (!g_openDashboard) return;
    const std::wstring key = g_key;  // the viewer's state goes with the window
    DestroyWindow(w);
    g_openDashboard(key);
}

void Activate(HWND w, HitKind kind, int index) {
    switch (kind) {
        case HitKind::Range: SetRange(w, index); break;
        case HitKind::Clear: ConfirmClear(w); break;
        case HitKind::Back: ReturnToDashboard(w); break;
        default: break;
    }
}

void ApplyTheme(HWND w) {
    LoadTheme(AppsUseLightTheme());
    ApplyTitleBar(w);
    InvalidateRect(w, nullptr, FALSE);
}

LRESULT CALLBACK ViewProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE:
            g_canvas.SetDpi(static_cast<float>(GetDpiForWindow(w)));
            ApplyTheme(w);
            return 0;
        case WM_SETTINGCHANGE:
            if (lp && !lstrcmpW(reinterpret_cast<LPCWSTR>(lp), L"ImmersiveColorSet")) ApplyTheme(w);
            break;
        case WM_DWMCOLORIZATIONCOLORCHANGED:
            ApplyTheme(w);
            break;
        case WM_DPICHANGED: {
            g_canvas.SetDpi(static_cast<float>(HIWORD(wp)));
            const RECT* r = reinterpret_cast<const RECT*>(lp);
            SetWindowPos(w, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lp);
            const UINT dpi = GetDpiForWindow(w);
            info->ptMinTrackSize.x = MulDiv(720, dpi ? dpi : 96, 96);
            info->ptMinTrackSize.y = MulDiv(620, dpi ? dpi : 96, 96);
            return 0;
        }
        case WM_SIZE:
            g_canvas.Resize(LOWORD(lp), HIWORD(lp));
            InvalidateRect(w, nullptr, FALSE);
            return 0;
        case WM_MOUSEMOVE:
            if (!g_trackingMouse) {
                TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, w, 0 };
                g_trackingMouse = TrackMouseEvent(&tme) != FALSE;
            }
            UpdateHover(w, g_canvas.ToDip(GET_X_LPARAM(lp)), g_canvas.ToDip(GET_Y_LPARAM(lp)));
            return 0;
        case WM_MOUSELEAVE:
            g_trackingMouse = false;
            UpdateHover(w, -1.f, -1.f);
            return 0;
        case WM_SETCURSOR:
            if (LOWORD(lp) == HTCLIENT && g_hoverKind != HitKind::None) {
                SetCursor(LoadCursorW(nullptr, IDC_HAND));
                return TRUE;
            }
            break;
        case WM_LBUTTONDOWN: {
            const float x = g_canvas.ToDip(GET_X_LPARAM(lp)), y = g_canvas.ToDip(GET_Y_LPARAM(lp));
            UpdateHover(w, x, y);
            if (const Hit* h = HitAt(x, y)) {
                g_pressKind = h->kind;
                g_pressIndex = h->index;
                SetCapture(w);
                InvalidateRect(w, nullptr, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            const HitKind kind = g_pressKind;
            const int index = g_pressIndex;
            g_pressKind = HitKind::None;
            g_pressIndex = -1;
            if (GetCapture() == w) ReleaseCapture();
            if (kind == HitKind::None) return 0;
            const Hit* h = HitAt(g_canvas.ToDip(GET_X_LPARAM(lp)), g_canvas.ToDip(GET_Y_LPARAM(lp)));
            InvalidateRect(w, nullptr, FALSE);
            if (h && h->kind == kind && h->index == index) Activate(w, kind, index);
            return 0;
        }
        case WM_CAPTURECHANGED:
            if (g_pressKind != HitKind::None) {
                g_pressKind = HitKind::None;
                g_pressIndex = -1;
                InvalidateRect(w, nullptr, FALSE);
            }
            break;
        case WM_KEYDOWN:
            switch (wp) {
                case VK_LEFT: SetRange(w, RangeIndex() - 1); return 0;
                case VK_RIGHT: SetRange(w, RangeIndex() + 1); return 0;
                case '1': case VK_NUMPAD1: SetRange(w, 0); return 0;
                case '2': case VK_NUMPAD2: SetRange(w, 1); return 0;
                case '3': case VK_NUMPAD3: SetRange(w, 2); return 0;
                case VK_BACK: ReturnToDashboard(w); return 0;
                case VK_ESCAPE: DestroyWindow(w); return 0;
            }
            break;
        case WM_PAINT: Paint(w); return 0;
        case WM_ERASEBKGND: return 1;
        case WM_CLOSE: DestroyWindow(w); return 0;
        case WM_DESTROY:
            g_view = nullptr;
            g_canvas.Discard();
            g_hits.clear();
            g_hoverKind = g_pressKind = HitKind::None;
            g_hoverIndex = g_pressIndex = -1;
            g_trackingMouse = false;
            g_plotShown = false;
            g_mouseX = g_mouseY = -1.f;
            memory_trim::Soon();
            return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

} // namespace

void Initialize(bool demo) {
    g_demo = demo;
    g_store = Store{};
    g_file.clear();
    if (!demo) {
        g_file = HistoryPath();
        Load();
    }
    g_keysAtStartup.clear();
    for (const auto& s : g_store.samples) g_keysAtStartup.insert(s.key);
}

const std::set<std::wstring>& KeysAtStartup() { return g_keysAtStartup; }

bool ClearDevice(const std::wstring& key) {
    if (g_demo) return true;
    bool any = false;
    for (const auto& s : g_store.samples) any |= s.key == key;
    if (!any) return true;
    Store before = g_store;
    g_store.Clear(key);
    if (!Rewrite()) {
        g_store = std::move(before);
        return false;
    }
    if (g_view && key == g_key) InvalidateRect(g_view, nullptr, FALSE);
    return true;
}

std::set<std::wstring> Keys() {
    std::set<std::wstring> out;
    for (const auto& s : g_store.samples) out.insert(s.key);
    return out;
}

long long LastReadingTime(const std::wstring& key) {
    long long t = 0;
    for (const auto& s : g_store.samples)
        if (s.key == key && s.timestamp > t) t = s.timestamp;
    return t;
}

void Observe(const std::wstring& key, int percent, bool charging) {
    if (g_demo) return;
    Sample s{key, UtcNow(), percent, charging};
    if (g_store.Record(s)) {
        Append(s);
        if (g_view && key == g_key) InvalidateRect(g_view, nullptr, FALSE);
    }
}

// The time to empty everything outside the viewer shows (ForecastHours: at the usual daily use, or at the current use
// until a day of readings is there), in hours, or -1.
double ForecastHoursFor(const std::wstring& key, int64_t now) {
    if (key.empty()) return -1;
    const auto points = g_demo ? DemoSamples(key, now) : g_store.For(key, now - kRetentionSeconds, now);
    return ForecastHours(EstimateRuntime(points, now), EstimateDaily(points, now));
}

double HoursRemaining(const std::wstring& key) { return ForecastHoursFor(key, UtcNow()); }

std::wstring RemainingText(const std::wstring& key) {
    const double hours = HoursRemaining(key);
    return hours >= 0 ? FormatRemaining(hours) : L"";
}

std::wstring FormatHours(double hours) { return FormatRemaining(hours); }

double RoughHoursRemaining(const std::wstring& key) {
    if (key.empty()) return -1;
    const int64_t now = UtcNow();
    auto points = g_demo ? DemoSamples(key, now) : g_store.For(key, now - kRetentionSeconds, now);
    if (points.size() < 2) return -1;
    std::stable_sort(points.begin(), points.end(), [](const Sample& a, const Sample& b) { return a.timestamp < b.timestamp; });
    const Sample& latest = points.back();
    if (latest.charging || latest.percent <= 0 || now - latest.timestamp > 24 * 3600) return -1;
    // the current discharge: back from the latest reading while not charging and not rising
    size_t start = points.size() - 1;
    while (start > 0 && !points[start - 1].charging && points[start - 1].percent >= points[start].percent) --start;
    const double hours = (latest.timestamp - points[start].timestamp) / 3600.0;
    const int drop = points[start].percent - latest.percent;
    if (hours < 1.0 || drop < 1) return -1;
    const double perHour = drop / hours;
    const double left = latest.percent / perHour;
    return std::isfinite(left) && left <= 90.0 * 24.0 ? left : -1;
}

std::vector<Point> Recent(const std::wstring& key, int hours) {
    std::vector<Point> out;
    if (key.empty() || hours <= 0) return out;
    const int64_t now = UtcNow();
    const auto points = g_demo ? DemoSamples(key, now) : g_store.For(key, now - (int64_t)hours * 3600, now);
    for (const auto& s : points)
        if (s.timestamp >= now - (int64_t)hours * 3600) out.push_back({ s.timestamp - now, s.percent, s.charging });
    std::sort(out.begin(), out.end(), [](const Point& a, const Point& b) { return a.secondsAgo < b.secondsAgo; });
    return out;
}

std::wstring TimeToEmpty(const std::wstring& key) {
    if (g_demo) return {};
    const double hours = ForecastHoursFor(key, UtcNow());
    return hours > 0 ? FormatRemaining(hours) : std::wstring();
}

std::wstring EstimatedRuntimeText(const std::wstring& key) { return CompactRuntimeText(ForecastHoursFor(key, UtcNow())); }

void Show(HWND owner, const std::wstring& key, const std::wstring& displayName) {
    if (key.empty()) return;
    g_key = key;
    g_name = displayName;
    std::wstring title = std::wstring(T(L"Battery history")) + L" - " + displayName;
    if (g_view && IsWindow(g_view)) {
        SetWindowTextW(g_view, title.c_str());
        ShowWindow(g_view, SW_RESTORE);
        SetForegroundWindow(g_view);
        InvalidateRect(g_view, nullptr, FALSE);
        return;
    }
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.hInstance = inst;
    wc.lpfnWndProc = ViewProc;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;  // WM_PAINT fills the whole window
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
    g_days = 7;
    // Open on the monitor under the mouse: created there first, so the window gets that monitor's DPI.
    POINT cursor{};
    GetCursorPos(&cursor);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST), &mi);
    const RECT work = mi.rcWork;
    g_view = CreateWindowExW(WS_EX_APPWINDOW, kWindowClass, title.c_str(), WS_OVERLAPPEDWINDOW,
                             work.left + 40, work.top + 40, 400, 300, nullptr, nullptr, inst, nullptr);
    if (!g_view) return;
    // 980 x 720 DIPs of client area, at most 92% of the work area, centred.
    const UINT dpi = GetDpiForWindow(g_view);
    RECT bounds{0, 0, MulDiv(980, dpi, 96), MulDiv(720, dpi, 96)};
    AdjustWindowRectExForDpi(&bounds, WS_OVERLAPPEDWINDOW, FALSE, WS_EX_APPWINDOW, dpi);
    const int workW = work.right - work.left, workH = work.bottom - work.top;
    const int winW = std::min<int>(bounds.right - bounds.left, workW * 92 / 100);
    const int winH = std::min<int>(bounds.bottom - bounds.top, workH * 92 / 100);
    SetWindowPos(g_view, nullptr, work.left + (workW - winW) / 2, work.top + (workH - winH) / 2, winW, winH,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(g_view, SW_SHOWNORMAL);
    UpdateWindow(g_view);
    SetForegroundWindow(g_view);
    (void)owner; // viewer is independent of the hidden tray message window
}
void SetDashboardOpener(void (*open)(const std::wstring& key)) { g_openDashboard = open; }
const Store& GetStore() { return g_store; }

bool ClearAll() {
    if (g_demo) return true;
    if (!ChangeAndSave([](Store& s) { s.samples.clear(); })) return false;
    if (g_view) InvalidateRect(g_view, nullptr, TRUE);
    return true;
}
} // namespace battery_history
