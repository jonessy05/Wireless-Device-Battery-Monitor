// Placement of the Now Playing strip on a taskbar (src/strip_place.h).
#include "../src/strip_place.h"

#include <cstdio>
#include <cstdlib>

using namespace strip_place;

static int failures = 0;
#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            failures++;                                                   \
        }                                                                 \
    } while (0)

static bool Same(const Rect& a, const Rect& b) {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}
static bool Overlap(const Rect& a, const Rect& b) {
    return a.left < b.right && b.left < a.right && a.top < b.bottom && b.top < a.bottom;
}

// A 1920 x 48 bottom taskbar: Widgets button at the far left, centred apps, the battery strip next to the tray.
static Taskbar Horizontal() {
    Taskbar t;
    t.bar = { 0, 1040, 1920, 1088 };
    t.hasTray = true;
    t.tray = { 1700, 1040, 1920, 1088 };
    t.hasApps = true;
    t.apps = { 800, 1040, 1100, 1088 };
    t.others = { { 1600, 1040, 1696, 1088 }, { 0, 1040, 150, 1088 } };  // battery strip, Widgets button
    return t;
}

// The same taskbar on right-to-left Windows: everything mirrored.
static Rect Mirror(const Rect& r) { return { 1920 - r.right, r.top, 1920 - r.left, r.bottom }; }
static Taskbar Rtl() {
    Taskbar t = Horizontal();
    t.rtl = true;
    t.tray = Mirror(t.tray);
    t.apps = Mirror(t.apps);
    for (Rect& o : t.others) o = Mirror(o);
    return t;
}

int main() {
    Rect r;
    // Each spot on a horizontal left-to-right taskbar.
    {
        Taskbar t = Horizontal();
        CHECK(Place(t, Spot::NextToLevels, 300, 48, 4, r) && Same(r, { 1296, 1040, 1596, 1088 }));
        CHECK(Place(t, Spot::FarLeft, 300, 48, 4, r) && Same(r, { 154, 1040, 454, 1088 }));
        CHECK(Place(t, Spot::AfterApps, 300, 48, 4, r) && Same(r, { 1104, 1040, 1404, 1088 }));
        CHECK(Place(t, Spot::Centre, 300, 48, 4, r) && Same(r, { 325, 1040, 625, 1088 }));  // widest gap: left of Start
        // A shorter strip is centred across the bar.
        CHECK(Place(t, Spot::NextToLevels, 300, 40, 4, r) && r.top == 1044 && r.bottom == 1084);
        // Never covers the battery strip, the apps, the Widgets button or the tray.
        for (Spot s : { Spot::NextToLevels, Spot::FarLeft, Spot::AfterApps, Spot::Centre }) {
            CHECK(Place(t, s, 300, 48, 4, r));
            CHECK(!Overlap(r, t.tray) && !Overlap(r, t.apps));
            for (const Rect& o : t.others) CHECK(!Overlap(r, o));
        }
    }
    // Other apps' widgets packed next to the battery strip: stepped past; no room at all: hidden.
    {
        Taskbar t = Horizontal();
        t.others.push_back({ 1350, 1040, 1590, 1088 });
        CHECK(Place(t, Spot::NextToLevels, 200, 48, 4, r) && Same(r, { 1146, 1040, 1346, 1088 }));
        CHECK(!Place(t, Spot::NextToLevels, 300, 48, 4, r));  // would have to go past the task buttons
        CHECK(Place(t, Spot::FarLeft, 300, 48, 4, r) && Same(r, { 154, 1040, 454, 1088 }));
        // Far left with no room before Start: the first free spot after the apps.
        t.apps = { 300, 1040, 1100, 1088 };
        CHECK(Place(t, Spot::FarLeft, 200, 48, 4, r) && Same(r, { 1104, 1040, 1304, 1088 }));
        // Gaps after the tray never count.
        CHECK(!Place(t, Spot::Centre, 700, 48, 4, r));
    }
    // Many open apps reaching the battery strip: no room next to it or after them.
    {
        Taskbar t = Horizontal();
        t.apps = { 400, 1040, 1500, 1088 };
        CHECK(!Place(t, Spot::NextToLevels, 300, 48, 4, r));
        CHECK(!Place(t, Spot::AfterApps, 300, 48, 4, r));
        CHECK(Place(t, Spot::FarLeft, 200, 48, 4, r) && Same(r, { 154, 1040, 354, 1088 }));
    }
    // Apps not measured yet: "after the apps" falls back to next to the levels; no tray known: no spot next to it.
    {
        Taskbar t = Horizontal();
        t.hasApps = false;
        CHECK(Place(t, Spot::AfterApps, 300, 48, 4, r) && Same(r, { 1296, 1040, 1596, 1088 }));
        t.hasTray = false;
        CHECK(!Place(t, Spot::NextToLevels, 300, 48, 4, r));
        CHECK(Place(t, Spot::FarLeft, 300, 48, 4, r) && Same(r, { 154, 1040, 454, 1088 }));
    }
    // Right-to-left: the mirror image of every spot.
    {
        Taskbar t = Rtl();
        Taskbar l = Horizontal();
        for (Spot s : { Spot::NextToLevels, Spot::FarLeft, Spot::AfterApps, Spot::Centre }) {
            Rect a, b;
            CHECK(Place(t, s, 300, 48, 4, a) && Place(l, s, 300, 48, 4, b) && Same(a, Mirror(b)));
        }
        CHECK(Place(t, Spot::NextToLevels, 300, 48, 4, r) && Same(r, { 324, 1040, 624, 1088 }));
    }
    // A vertical (right) taskbar: positions run down the bar, the strip is centred across it.
    {
        Taskbar t;
        t.vertical = true;
        t.bar = { 1858, 0, 1920, 1080 };
        t.hasTray = true;
        t.tray = { 1858, 900, 1920, 1080 };
        t.hasApps = true;
        t.apps = { 1858, 300, 1920, 700 };
        t.others = { { 1858, 820, 1920, 896 } };  // battery column
        CHECK(Place(t, Spot::NextToLevels, 100, 56, 4, r) && Same(r, { 1861, 716, 1917, 816 }));
        CHECK(!Place(t, Spot::NextToLevels, 150, 56, 4, r));  // would cover the apps
        CHECK(Place(t, Spot::FarLeft, 150, 56, 4, r) && Same(r, { 1861, 4, 1917, 154 }));  // top of the bar
        CHECK(Place(t, Spot::AfterApps, 100, 56, 4, r) && Same(r, { 1861, 704, 1917, 804 }));
        CHECK(Place(t, Spot::Centre, 100, 56, 4, r) && Same(r, { 1861, 100, 1917, 200 }));
        CHECK(!Place(t, Spot::FarLeft, 100, 70, 4, r));  // wider than the bar
        // A window beside the bar (not across it) is no obstacle.
        t.others.push_back({ 1500, 0, 1800, 300 });
        CHECK(Place(t, Spot::FarLeft, 150, 56, 4, r) && Same(r, { 1861, 4, 1917, 154 }));
    }
    // Floating position: fractions of the room in the work area survive a resolution change.
    {
        Rect work{ 0, 0, 1920, 1040 };
        int fx, fy;
        FloatFractions(work, 400, 60, 12, 1920 - 12 - 400, 1040 - 12 - 60, fx, fy);  // bottom-right corner
        CHECK(fx == 10000 && fy == 10000);
        Rect small{ 0, 0, 1280, 680 };
        CHECK(Same(FloatRect(small, 400, 60, 12, fx, fy), { 1280 - 12 - 400, 680 - 12 - 60, 1280 - 12, 680 - 12 }));
        FloatFractions(work, 400, 60, 12, -500, 5000, fx, fy);  // dragged off screen: clamped
        CHECK(fx == 0 && fy == 10000);
        Rect second{ 1920, -200, 3840, 880 };  // a monitor right of the main one, higher up
        Rect f = FloatRect(second, 400, 60, 12, 5000, 0);
        CHECK(f.left == 1920 + 12 + (1920 - 24 - 400) / 2 && f.top == -188);
        CHECK(Same(FloatRect({ 0, 0, 300, 40 }, 400, 60, 12, 0, 0), { 0, 0, 400, 60 }));  // too small: no negative offset
    }
    // Dropped where the user let go: the nearest free spot (PlaceNear), never over the tray, apps or widgets.
    {
        Taskbar t = Horizontal();
        CHECK(PlaceNear(t, 500, 200, 48, 4, r) && Same(r, { 400, 1040, 600, 1088 }));      // free space: centred on the point
        CHECK(PlaceNear(t, 950, 200, 48, 4, r) && Same(r, { 596, 1040, 796, 1088 }));      // on the apps: nearest gap (left)
        CHECK(PlaceNear(t, 1080, 200, 48, 4, r) && Same(r, { 1104, 1040, 1304, 1088 }));   // nearer their right end
        CHECK(PlaceNear(t, 1800, 200, 48, 4, r) && Same(r, { 1396, 1040, 1596, 1088 }));   // on the tray: packed before the battery strip
        CHECK(PlaceNear(t, 0, 200, 48, 4, r) && Same(r, { 154, 1040, 354, 1088 }));        // on the Widgets button
        CHECK(!PlaceNear(t, 500, 900, 48, 4, r));                                          // fits nowhere
        Taskbar m = Rtl();
        CHECK(PlaceNear(m, 1920 - 500, 200, 48, 4, r) && Same(r, { 1320, 1040, 1520, 1088 }));  // right-to-left: same screen point
        CHECK(PlaceNear(m, 100, 200, 48, 4, r) && !Overlap(r, m.tray));
        Taskbar v;
        v.bar = { 0, 0, 64, 1080 };
        v.vertical = true;
        v.hasTray = true;
        v.tray = { 0, 900, 64, 1080 };
        CHECK(PlaceNear(v, 950, 120, 64, 4, r) && Same(r, { 0, 776, 64, 896 }));
        CHECK(AlongFraction(t, 960) == 5000 && AlongCentre(t, 5000) == 960 && AlongFraction(t, -50) == 0 && AlongCentre(v, 10000) == 1080);
    }
    // A dragged strip keeps the edge towards the nearer end of the bar when its length changes (devices come and go).
    {
        Taskbar t;
        t.bar = { 0, 1040, 2000, 1088 };
        int anchor = -1, fraction = -1;
        AnchorFor(t, { 1500, 1040, 1700, 1088 }, anchor, fraction);  // right half: the right edge stays
        CHECK(anchor == kAnchorEnd && fraction == 8500);
        Rect r;
        for (int len : { 200, 120, 333, 51 })
            CHECK(PlaceNear(t, AnchoredCentre(t, anchor, fraction, len), len, 48, 2, r) && r.right == 1700 && r.right - r.left == len);
        AnchorFor(t, { 300, 1040, 500, 1088 }, anchor, fraction);  // left half: the left edge stays
        CHECK(anchor == kAnchorStart && fraction == 1500);
        for (int len : { 200, 120, 333, 51 })
            CHECK(PlaceNear(t, AnchoredCentre(t, anchor, fraction, len), len, 48, 2, r) && r.left == 300 && r.right - r.left == len);
        CHECK(AnchoredCentre(t, kAnchorCentre, 5000, 200) == 1000);  // older settings: the centre
        Taskbar v;
        v.bar = { 0, 0, 64, 1000 };
        v.vertical = true;
        AnchorFor(v, { 0, 700, 64, 820 }, anchor, fraction);  // lower half of a vertical bar: the bottom edge stays
        CHECK(anchor == kAnchorEnd && fraction == 8200);
        CHECK(PlaceNear(v, AnchoredCentre(v, anchor, fraction, 61), 61, 64, 2, r) && r.bottom == 820 && r.top == 759);
    }
    // A strip dropped on the other one (battery strip on Now Playing): it snaps beside it, and placed again later
    // without it (the battery strip ignores Now Playing) from the saved fraction, it still leaves Now Playing its gap.
    {
        Taskbar t = Horizontal();
        t.others.erase(t.others.begin());  // no battery strip: it is the one being dropped
        const Rect np{ 400, 1040, 700, 1088 };
        const int npGap = 4;
        for (int drop : { 420, 550, 560, 690, 380, 720 }) {
            int c = 0;
            CHECK(DropCentre(t, { np }, npGap + 3, drop, 101, 48, 2, c));
            Rect r;
            CHECK(PlaceNear(t, AlongCentre(t, AlongFraction(t, c)), 101, 48, 2, r));
            CHECK(r.right + npGap <= np.left || r.left >= np.right + npGap);
            // Now Playing, placed around it, keeps its own spot: nothing moves after the drop.
            Taskbar withBattery = t;
            withBattery.others.push_back(r);
            Rect again;
            CHECK(PlaceNear(withBattery, (np.left + np.right) / 2, 300, 48, npGap, again) && Same(again, np));
        }
        int c = 0;
        CHECK(DropCentre(t, {}, 0, 950, 200, 48, 4, c) && c == 696);  // on the apps: the nearest free spot's centre
        CHECK(!DropCentre(t, { { 154, 1040, 796, 1088 } }, 0, 500, 200, 48, 4, c) || c > 1100);
    }
    if (failures) {
        std::printf("%d failure(s)\n", failures);
        return 1;
    }
    std::printf("strip_place tests passed\n");
    return 0;
}
