// The track-tab strip must keep every track reachable at every editor size: at the minimum
// editor width (1040 px, so 1020 px for this strip after the editor's margins) with 1, 8, 15
// and 16 tracks, and in a wide window. The arithmetic lives in Source/ui/TrackTabLayout.h, so
// this needs no processor, no window and no audio.
#include "ui/TrackTabLayout.h"

#include <cstdio>
#include <vector>

static int failures = 0, checks = 0;
#define CHECK(cond, ...)                                    \
    do {                                                    \
        ++checks;                                           \
        if (! (cond)) {                                     \
            ++failures;                                     \
            std::printf ("FAIL %s:%d: ", __FILE__, __LINE__); \
            std::printf (__VA_ARGS__);                      \
            std::printf ("\n");                             \
        }                                                   \
    } while (0)

using namespace ui;

namespace
{
constexpr int minimumStrip = 1020; // 1040 editor minimum - 10 px margins each side
constexpr int wideStrip = 1972;    // a 2000 px window, same margins

bool visible (const TrackTabLayout& l, int index)
{
    return index >= l.firstVisible && index < l.firstVisible + l.visibleCount;
}

// The strip (tabs plus both arrow zones while scrolling) never exceeds the component, and the
// + button's 30 px and gap are always left alone.
void fits (int width, int count, const TrackTabLayout& l)
{
    const int available = width - trackTabPlusWidth - trackTabStripGap;
    CHECK (l.tabWidth > 0 && l.visibleCount > 0, "count %d width %d: nothing laid out", count, width);
    CHECK (l.visibleCount * l.tabWidth <= l.stripWidth, "count %d width %d: tabs overrun the strip", count, width);
    if (l.scrolling)
        CHECK (l.stripWidth == available - 2 * trackTabArrowWidth, "count %d width %d: strip %d, available %d",
               count, width, l.stripWidth, available);
    else
        CHECK (l.visibleCount == count, "count %d width %d: %d of %d visible without scrolling",
               count, width, l.visibleCount, count);
    CHECK (l.firstVisible >= 0 && l.firstVisible + l.visibleCount <= count,
           "count %d width %d: window [%d, +%d) escapes the tracks", count, width, l.firstVisible, l.visibleCount);
}

// Every track can be brought on screen by selecting it, at any offset it starts from.
void everyTrackReachable (int width, int count)
{
    for (int selected = 0; selected < count; ++selected)
        for (int offset : { 0, 5, 999 })
        {
            const auto l = computeTrackTabLayout (width, count, selected, offset);
            fits (width, count, l);
            CHECK (visible (l, selected), "width %d count %d: track %d not visible from offset %d (first %d of %d)",
                   width, count, selected, offset, l.firstVisible, l.visibleCount);
        }
    // Scrolling one tab at a time from the start also covers every track.
    std::vector<bool> seen ((size_t) count, false);
    const int lastFirst = std::max (0, count - computeTrackTabLayout (width, count, -1, 0).visibleCount);
    for (int offset = 0; offset <= lastFirst; ++offset)
    {
        const auto l = computeTrackTabLayout (width, count, -1, offset);
        CHECK (l.firstVisible == offset, "width %d count %d: offset %d became %d", width, count, offset, l.firstVisible);
        for (int k = 0; k < l.visibleCount; ++k)
            seen[(size_t) (l.firstVisible + k)] = true;
    }
    for (int i = 0; i < count; ++i)
        CHECK (seen[(size_t) i], "width %d count %d: track %d unreachable by scrolling", width, count, i);
}
} // namespace

int main()
{
    // One track: a single wide tab, no arrows.
    {
        const auto l = computeTrackTabLayout (minimumStrip, 1, 0, 0);
        CHECK (! l.scrolling && l.visibleCount == 1 && l.tabWidth == trackTabMaxWidth,
              "1 track: width %d, visible %d, scrolling %d", l.tabWidth, l.visibleCount, (int) l.scrolling);
    }
    // Eight tracks at the minimum width: roomy tabs, still no scrolling (8 * 72 fits easily).
    {
        const auto l = computeTrackTabLayout (minimumStrip, 8, 7, 0);
        CHECK (! l.scrolling && l.visibleCount == 8 && l.tabWidth >= trackTabMinWidth,
              "8 tracks: width %d, visible %d, scrolling %d", l.tabWidth, l.visibleCount, (int) l.scrolling);
    }
    // Fifteen and sixteen at the minimum width: the strip scrolls at the readable minimum
    // width instead of hiding the last track or squeezing labels, and selecting the last
    // track brings it into view.
    for (int count : { 15, 16 })
    {
        const auto l = computeTrackTabLayout (minimumStrip, count, count - 1, 0);
        CHECK (l.scrolling, "%d tracks at minimum width should scroll", count);
        CHECK (l.tabWidth == trackTabMinWidth, "%d tracks: tab width %d", count, l.tabWidth);
        CHECK (visible (l, count - 1), "%d tracks: last track (index %d) not visible, first %d of %d",
               count, count - 1, l.firstVisible, l.visibleCount);
        CHECK (l.firstVisible == count - l.visibleCount, "%d tracks: first %d, expected the last page",
               count, l.firstVisible);
    }
    // The old failure, pinned: 16 tracks must not leave a 15-tab strip at minimum width.
    {
        const auto l = computeTrackTabLayout (minimumStrip, 16, 15, 0);
        CHECK (l.firstVisible + l.visibleCount == 16, "16 tracks: visible window ends at %d",
               l.firstVisible + l.visibleCount);
    }
    for (int count : { 1, 8, 15, 16 })
        everyTrackReachable (minimumStrip, count);

    // Wide windows: 16 tracks fit outright, wider than the minimum tab width, no arrows.
    {
        const auto l = computeTrackTabLayout (wideStrip, 16, 15, 0);
        CHECK (! l.scrolling && l.visibleCount == 16 && l.tabWidth > trackTabMinWidth && l.tabWidth <= trackTabMaxWidth,
              "wide 16: width %d, visible %d, scrolling %d", l.tabWidth, l.visibleCount, (int) l.scrolling);
        const auto one = computeTrackTabLayout (wideStrip, 1, 0, 0);
        CHECK (one.tabWidth == trackTabMaxWidth, "wide 1: width %d", one.tabWidth);
    }
    for (int count : { 1, 8, 15, 16 })
        everyTrackReachable (wideStrip, count);

    // Offsets clamp at both ends; a stale offset from a wider window cannot strand the strip
    // past the last track, and selecting the first track scrolls home.
    {
        const auto past = computeTrackTabLayout (minimumStrip, 16, -1, 999);
        const int lastFirst = 16 - past.visibleCount;
        const auto last = computeTrackTabLayout (minimumStrip, 16, -1, lastFirst);
        CHECK (past.firstVisible == lastFirst && last.firstVisible == lastFirst,
               "offset 999 -> %d, last page -> %d, lastFirst %d", past.firstVisible, last.firstVisible, lastFirst);
        const auto home = computeTrackTabLayout (minimumStrip, 16, 0, 999);
        CHECK (home.firstVisible == 0, "selecting track 0 from offset 999 -> first %d", home.firstVisible);
        const auto neg = computeTrackTabLayout (minimumStrip, 16, -1, -5);
        CHECK (neg.firstVisible == 0, "negative offset -> %d", neg.firstVisible);
    }
    // No tracks: an empty layout the caller can paint nothing from.
    {
        const auto l = computeTrackTabLayout (minimumStrip, 0, -1, 0);
        CHECK (l.visibleCount == 0 && l.tabWidth == 0 && ! l.scrolling, "0 tracks: visible %d width %d", l.visibleCount, l.tabWidth);
        const auto narrow = computeTrackTabLayout (20, 4, 0, 0);
        CHECK (narrow.visibleCount == 0, "20 px wide: visible %d", narrow.visibleCount);
    }

    std::printf ("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
