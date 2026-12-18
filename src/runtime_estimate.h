#pragma once
// Conservative, local-only projection based on real observed discharge samples.
// This is a rough trend, not a device-reported runtime or a battery-health measurement.
#include "history_model.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace battery_history {

enum class RuntimeState { Ready, Charging, Stale, Insufficient, Flat };

struct RuntimeEstimate {
    RuntimeState state = RuntimeState::Insufficient;
    double hoursRemaining = 0;
    double percentPerHour = 0;
    size_t sampleCount = 0;
    double observationHours = 0;
};

// The UI must never show a forecast as an actual measurement.
inline RuntimeEstimate EstimateRuntime(const std::vector<Sample>& input, int64_t now) {
    RuntimeEstimate out;
    if (input.empty()) return out;
    std::vector<Sample> points = input;
    std::stable_sort(points.begin(), points.end(), [](const Sample& a, const Sample& b) {
        return a.timestamp < b.timestamp;
    });
    const Sample& latest = points.back();
    if (latest.timestamp > now + 300 || now - latest.timestamp > 3 * 3600) {
        out.state = RuntimeState::Stale;
        return out;
    }
    if (latest.charging) {
        out.state = RuntimeState::Charging;
        return out;
    }
    if (latest.percent == 0) {
        out.state = RuntimeState::Ready;
        out.sampleCount = 1;
        return out;
    }
    size_t start = points.size() - 1;
    while (start > 0) {
        const Sample& previous = points[start - 1];
        const Sample& current = points[start];
        const int64_t gap = current.timestamp - previous.timestamp;
        const int difference = current.percent - previous.percent;
        if (previous.charging || current.charging || gap <= 0 || gap > 4 * 3600 ||
            difference > 1 || difference < -25) break;
        --start;
    }
    out.sampleCount = points.size() - start;
    if (out.sampleCount < 4) return out;
    out.observationHours = static_cast<double>(latest.timestamp - points[start].timestamp) / 3600.0;
    if (out.observationHours < 2.0) return out;
    const int drop = points[start].percent - latest.percent;
    if (drop < 3) { out.state = RuntimeState::Flat; return out; }
    out.percentPerHour = static_cast<double>(drop) / out.observationHours;
    // Wildly fast drops are normally corrupted telemetry, while extremely slow trends
    // are too sensitive to integer percentage quantization for a useful prediction.
    if (out.percentPerHour < 0.02 || out.percentPerHour > 12.0) {
        out.state = RuntimeState::Flat;
        return out;
    }
    out.hoursRemaining = static_cast<double>(latest.percent) / out.percentPerHour;
    if (!std::isfinite(out.hoursRemaining) || out.hoursRemaining > 90.0 * 24.0) {
        out.state = RuntimeState::Flat;
        return out;
    }
    out.state = RuntimeState::Ready;
    return out;
}

// Time to empty in calendar time at the device's usual daily use. EstimateRuntime() above measures only the
// current stretch of use (it stops at the first pause of more than 4 hours, such as the night) and so tells how
// long the battery lasts while the device is in use. This one spans the whole discharge since the last charge,
// nights, breaks and days off included, for at most kDailyWindowSeconds: its rate is percentage points per day of
// normal life, and its result says when the battery will run out.
struct DailyEstimate {
    bool ready = false;
    double percentPerDay = 0;
    double hoursRemaining = 0;  // calendar hours from the latest reading
    double observedDays = 0;    // how much calendar time the rate was measured over
    size_t sampleCount = 0;
};

constexpr int64_t kDailyWindowSeconds = 14LL * 24 * 3600;  // older use says little about the current habits
constexpr int64_t kDailyMinSpanSeconds = 24LL * 3600;      // at least one whole day, night included
constexpr int64_t kDailyStaleSeconds = 24LL * 3600;        // no reading for a day: the device is not in use

inline DailyEstimate EstimateDaily(const std::vector<Sample>& input, int64_t now) {
    DailyEstimate out;
    if (input.empty()) return out;
    std::vector<Sample> points = input;
    std::stable_sort(points.begin(), points.end(), [](const Sample& a, const Sample& b) {
        return a.timestamp < b.timestamp;
    });
    const Sample& latest = points.back();
    if (latest.charging || latest.timestamp > now + 300 || now - latest.timestamp > kDailyStaleSeconds) return out;
    // Back to the last charge: a charging reading, or a rise of more than 1 point (charged while the app was not
    // running; 1 point is rounding noise). Gaps of any length belong to the discharge.
    size_t start = points.size() - 1;
    while (start > 0) {
        const Sample& previous = points[start - 1];
        const Sample& current = points[start];
        if (previous.charging || current.timestamp <= previous.timestamp || current.percent - previous.percent > 1 ||
            latest.timestamp - previous.timestamp > kDailyWindowSeconds)
            break;
        --start;
    }
    out.sampleCount = points.size() - start;
    const int64_t span = latest.timestamp - points[start].timestamp;
    const int drop = points[start].percent - latest.percent;
    if (out.sampleCount < 4 || span < kDailyMinSpanSeconds || drop < 3) return out;
    out.observedDays = static_cast<double>(span) / 86400.0;
    out.percentPerDay = drop / out.observedDays;
    out.hoursRemaining = latest.percent / out.percentPerDay * 24.0;
    out.ready = std::isfinite(out.hoursRemaining) && out.hoursRemaining <= 90.0 * 24.0;
    return out;
}

// The time to empty the app shows, in hours, or -1 for none: at the usual daily use once that is known, otherwise
// at the current use.
inline double ForecastHours(const RuntimeEstimate& session, const DailyEstimate& daily) {
    if (daily.ready) return daily.hoursRemaining;
    return session.state == RuntimeState::Ready ? session.hoursRemaining : -1;
}

// Compact badge for the taskbar; the ~ prefix differentiates a prediction from a measured percentage.
// Empty for no forecast (negative hours), allowing a safe % fallback.
inline std::wstring CompactRuntimeText(double hours) {
    if (!std::isfinite(hours) || hours < 0 || hours > 90.0 * 24.0) return {};

    if (hours > 0 && hours < 1)
        return L"<1h";

    if (hours >= 48)
        return L"~" +
            std::to_wstring(static_cast<long long>(std::llround(hours / 24.0))) +
            L"d";

    return L"~" +
        std::to_wstring(static_cast<long long>(std::llround(hours))) +
        L"h";
}

inline std::wstring CompactRuntimeText(const RuntimeEstimate& forecast) {
    return forecast.state == RuntimeState::Ready ? CompactRuntimeText(forecast.hoursRemaining) : std::wstring();
}

} // namespace battery_history
