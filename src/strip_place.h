#pragma once
// Where a strip goes on a taskbar (used by the Now Playing strip): pure maths on rectangles, no Windows calls,
// so it is unit-tested (tests/strip_place_test.cpp). widget::ReadTaskbar() fills a Taskbar from the real one.
//
// Everything is worked out along the bar: x on a horizontal bar, y on a vertical (left / right) one. On a
// right-to-left horizontal bar (Arabic, Hebrew) x is mirrored first, so the notification area is always at the
// far end. The parts that must stay uncovered (the notification area and everything after it, the taskbar
// apps, the battery strip and other widgets) are blocked; the strip goes into a free gap between them, keeping
// `gap` pixels from its neighbours, or nowhere when the chosen spot has no room.
#include <algorithm>
#include <cstdlib>
#include <vector>

namespace strip_place {

struct Rect {
    int left = 0, top = 0, right = 0, bottom = 0;
};

enum class Spot {
    NextToLevels,  // just before the battery levels / notification area (packed against them)
    FarLeft,       // the first free gap from the start of the bar (the far end on a right-to-left bar)
    AfterApps,     // right after the last task button
    Centre,        // centred in the widest free gap
};

struct Taskbar {
    Rect bar;                  // the taskbar, screen coordinates
    bool vertical = false;     // docked left / right: positions run top to bottom
    bool rtl = false;          // right-to-left layout: the notification area is at the left end
    bool hasTray = false;
    Rect tray;                 // notification area or clock; it and everything after it stay clear
    bool hasApps = false;
    Rect apps;                 // Start through the last task button
    std::vector<Rect> others;  // battery strip, Widgets button, other apps' widgets: never covered
};

namespace detail {
struct Span {
    int lo, hi;
};
// Start / end of `r` along the bar, mirrored on a right-to-left horizontal bar.
inline Span Along(const Taskbar& t, const Rect& r) {
    if (t.vertical) return { r.top, r.bottom };
    if (t.rtl) return { -r.right, -r.left };
    return { r.left, r.right };
}
}  // namespace detail

// `length`: the strip's size along the bar; `thickness`: across it (it must fit in the bar). On success `out` is
// the strip's rectangle in screen coordinates, centred across the bar.
inline bool Place(const Taskbar& t, Spot spot, int length, int thickness, int gap, Rect& out) {
    using detail::Span;
    const int barThick = t.vertical ? t.bar.right - t.bar.left : t.bar.bottom - t.bar.top;
    if (length <= 0 || thickness <= 0 || thickness > barThick) return false;
    if (spot == Spot::AfterApps && !t.hasApps) spot = Spot::NextToLevels;  // apps not measured (yet)
    if (spot == Spot::NextToLevels && !t.hasTray) return false;
    const Span bar = detail::Along(t, t.bar);

    std::vector<Span> blocked;
    auto block = [&](const Rect& r) {
        // Only what lies across the bar (a window above or beside it is no obstacle).
        bool across = t.vertical ? r.right > t.bar.left && r.left < t.bar.right : r.bottom > t.bar.top && r.top < t.bar.bottom;
        Span s = detail::Along(t, r);
        if (across && s.hi > s.lo) blocked.push_back({ std::max(s.lo, bar.lo), std::min(s.hi, bar.hi) });
    };
    int trayLo = bar.hi;
    if (t.hasTray) {
        trayLo = std::min(bar.hi, detail::Along(t, t.tray).lo);
        blocked.push_back({ trayLo, bar.hi });
    }
    int appsHi = bar.lo;
    if (t.hasApps) {
        appsHi = detail::Along(t, t.apps).hi;
        block(t.apps);
    }
    for (const Rect& r : t.others) block(r);
    std::sort(blocked.begin(), blocked.end(), [](const Span& a, const Span& b) { return a.lo < b.lo; });

    // Free gaps between the blocked spans, in order along the bar.
    std::vector<Span> gaps;
    int at = bar.lo;
    for (const Span& b : blocked) {
        if (b.hi <= b.lo) continue;
        if (b.lo > at) gaps.push_back({ at, b.lo });
        at = std::max(at, b.hi);
    }
    if (at < bar.hi) gaps.push_back({ at, bar.hi });
    auto fits = [&](const Span& g) { return g.hi - g.lo >= length + 2 * gap; };

    int lo = 0;
    bool found = false;
    switch (spot) {
        case Spot::NextToLevels:  // the nearest gap before the tray that fits, never past the task buttons
            for (auto g = gaps.rbegin(); g != gaps.rend() && !found; ++g)
                if (g->hi <= trayLo && (!t.hasApps || g->lo >= appsHi) && fits(*g)) lo = g->hi - gap - length, found = true;
            break;
        case Spot::FarLeft:
            for (const Span& g : gaps)
                if (fits(g)) { lo = g.lo + gap; found = true; break; }
            break;
        case Spot::AfterApps:
            for (const Span& g : gaps)
                if (g.lo >= appsHi && g.hi <= trayLo && fits(g)) { lo = g.lo + gap; found = true; break; }
            break;
        case Spot::Centre: {
            const Span* best = nullptr;
            for (const Span& g : gaps)
                if (g.hi <= trayLo && fits(g) && (!best || g.hi - g.lo > best->hi - best->lo)) best = &g;
            if (best) lo = best->lo + (best->hi - best->lo - length) / 2, found = true;
            break;
        }
    }
    if (!found) return false;

    const int across = (barThick - thickness) / 2;
    if (t.vertical) {
        out = { t.bar.left + across, lo, t.bar.left + across + thickness, lo + length };
    } else {
        int x = t.rtl ? -(lo + length) : lo;  // back from mirrored coordinates
        out = { x, t.bar.top + across, x + length, t.bar.top + across + thickness };
    }
    return true;
}

// Where a strip was dragged to on a taskbar, as a fraction (0..10000) of the bar's length at which its centre sits,
// in screen direction (left to right, top to bottom), so it keeps its place when the bar changes size or the strip
// moves to another monitor's taskbar.
inline int AlongFraction(const Taskbar& t, int centre) {
    const int lo = t.vertical ? t.bar.top : t.bar.left, hi = t.vertical ? t.bar.bottom : t.bar.right;
    if (hi <= lo) return 5000;
    return (int)std::clamp((long long)(centre - lo) * 10000 / (hi - lo), 0LL, 10000LL);
}
inline int AlongCentre(const Taskbar& t, int fraction) {
    const int lo = t.vertical ? t.bar.top : t.bar.left, hi = t.vertical ? t.bar.bottom : t.bar.right;
    return lo + (int)((long long)(hi - lo) * std::clamp(fraction, 0, 10000) / 10000);
}

// What a saved fraction marks. A dragged strip keeps the edge towards the nearer end of the bar still while its
// length changes (devices coming and going): in the start half (left, or top) its start edge, in the end half its
// end edge, the way the strip next to the clock grows away from the clock. Centre: older settings, until the strip
// is next placed (AnchorFor() then turns it into an edge).
enum Anchor { kAnchorCentre = 0, kAnchorStart = 1, kAnchorEnd = 2 };

// The anchor and fraction to save for a strip placed at `r` on `t`.
inline void AnchorFor(const Taskbar& t, const Rect& r, int& anchor, int& fraction) {
    const int lo = t.vertical ? r.top : r.left, hi = t.vertical ? r.bottom : r.right;
    const bool startHalf = AlongFraction(t, lo + (hi - lo) / 2) < 5000;
    anchor = startHalf ? kAnchorStart : kAnchorEnd;
    fraction = AlongFraction(t, startHalf ? lo : hi);
}

// The centre to give PlaceNear() for a strip `length` long with a saved anchor and fraction.
inline int AnchoredCentre(const Taskbar& t, int anchor, int fraction, int length) {
    const int at = AlongCentre(t, fraction);
    if (anchor == kAnchorStart) return at + length / 2;
    if (anchor == kAnchorEnd) return at - (length - length / 2);
    return at;
}

// Places a strip as close as it fits to `centre` (screen x on a horizontal bar, y on a vertical one): in the free
// gap nearest to that point, never over the notification area, the taskbar apps or another widget. False when no
// gap anywhere on the bar has room.
inline bool PlaceNear(const Taskbar& t, int centre, int length, int thickness, int gap, Rect& out) {
    using detail::Span;
    const int barThick = t.vertical ? t.bar.right - t.bar.left : t.bar.bottom - t.bar.top;
    if (length <= 0 || thickness <= 0 || thickness > barThick) return false;
    const Span bar = detail::Along(t, t.bar);
    const int c = t.rtl && !t.vertical ? -centre : centre;  // into the mirrored coordinates Along() uses

    std::vector<Span> blocked;
    auto block = [&](const Rect& r) {
        bool across = t.vertical ? r.right > t.bar.left && r.left < t.bar.right : r.bottom > t.bar.top && r.top < t.bar.bottom;
        Span s = detail::Along(t, r);
        if (across && s.hi > s.lo) blocked.push_back({ std::max(s.lo, bar.lo), std::min(s.hi, bar.hi) });
    };
    if (t.hasTray) blocked.push_back({ std::min(bar.hi, detail::Along(t, t.tray).lo), bar.hi });
    if (t.hasApps) block(t.apps);
    for (const Rect& r : t.others) block(r);
    std::sort(blocked.begin(), blocked.end(), [](const Span& a, const Span& b) { return a.lo < b.lo; });

    bool found = false;
    int best = 0;
    long long bestDist = 0;
    auto consider = [&](int glo, int ghi) {
        if (ghi - glo < length + 2 * gap) return;
        int lo = std::clamp(c - length / 2, glo + gap, ghi - gap - length);
        long long d = std::llabs((long long)lo + length / 2 - c);
        if (!found || d < bestDist) best = lo, bestDist = d, found = true;
    };
    int at = bar.lo;
    for (const Span& b : blocked) {
        if (b.hi <= b.lo) continue;
        if (b.lo > at) consider(at, b.lo);
        at = std::max(at, b.hi);
    }
    if (at < bar.hi) consider(at, bar.hi);
    if (!found) return false;

    const int across = (barThick - thickness) / 2;
    if (t.vertical) {
        out = { t.bar.left + across, best, t.bar.left + across + thickness, best + length };
    } else {
        int x = t.rtl ? -(best + length) : best;
        out = { x, t.bar.top + across, x + length, t.bar.top + across + thickness };
    }
    return true;
}

// The centre to save for a strip dropped at `centre` on `t`: where PlaceNear() puts it with `keepClear` (another strip
// that is placed around this one and must not be pushed away, e.g. Now Playing beside the battery strip) blocked too,
// each widened by `margin` along the bar: that strip's own gap plus slack for the rounding of the saved fraction. The
// strip is later placed without `keepClear`, so a spot clear of it now keeps both where they are (no strip has to
// move, nothing bounces). False when nothing fits; `t` is copied, not changed.
inline bool DropCentre(Taskbar t, const std::vector<Rect>& keepClear, int margin, int centre, int length, int thickness, int gap,
                       int& out) {
    for (Rect r : keepClear) {
        if (t.vertical) r.top -= margin, r.bottom += margin;
        else r.left -= margin, r.right += margin;
        t.others.push_back(r);
    }
    Rect r;
    if (!PlaceNear(t, centre, length, thickness, gap, r)) return false;
    out = t.vertical ? (r.top + r.bottom) / 2 : (r.left + r.right) / 2;
    return true;
}

// Saved position of a floating window: where it sits in a monitor's work area, as fractions (0..10000) of the
// room it can move in, so it keeps its place (a corner stays a corner) when the resolution changes.
inline Rect FloatRect(const Rect& work, int w, int h, int margin, int fx, int fy) {
    auto put = [](int lo, int hi, int size, int margin, int f) {
        int room = hi - lo - 2 * margin - size;
        if (room <= 0) return lo + std::max(0, (hi - lo - size) / 2);  // smaller than the window: centre it
        return lo + margin + (int)((long long)room * std::clamp(f, 0, 10000) / 10000);
    };
    int x = put(work.left, work.right, w, margin, fx), y = put(work.top, work.bottom, h, margin, fy);
    return { x, y, x + w, y + h };
}

// The fractions FloatRect() takes for a window at (x, y), clamped into the work area.
inline void FloatFractions(const Rect& work, int w, int h, int margin, int x, int y, int& fx, int& fy) {
    auto frac = [](int lo, int hi, int size, int margin, int v) {
        int room = hi - lo - 2 * margin - size;
        if (room <= 0) return 5000;
        return (int)std::clamp((long long)(v - lo - margin) * 10000 / room, 0LL, 10000LL);
    };
    fx = frac(work.left, work.right, w, margin, x);
    fy = frac(work.top, work.bottom, h, margin, y);
}

}  // namespace strip_place
