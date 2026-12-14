#pragma once

#include <algorithm>

// How the track tabs fit into the strip, as pure arithmetic so it can be tested without a
// processor or a window (tests/track_tabs_test.cpp). TrackTabs::layout() turns this into
// rectangles; paint, mouse handling and the scroll arrows only read the result.
//
// Tabs grow to fill the strip up to maxTabWidth. When every track cannot have minTabWidth at
// once, the strip scrolls instead of squeezing labels unreadable: the selected track is
// always brought into view, and the offset is clamped so no blank space trails the last tab.
namespace ui
{
inline constexpr int trackTabPlusWidth = 30;
inline constexpr int trackTabStripGap = 4;    // between the tab strip and the + button
inline constexpr int trackTabArrowWidth = 18; // a scroll-arrow zone, reserved on each side while scrolling
inline constexpr int trackTabMinWidth = 72;
inline constexpr int trackTabMaxWidth = 190;

struct TrackTabLayout
{
    int tabWidth = 0;
    int firstVisible = 0;
    int visibleCount = 0;
    int stripWidth = 0; // the tab strip inside the component, arrows included while scrolling
    bool scrolling = false;
};

inline TrackTabLayout computeTrackTabLayout (int componentWidth, int trackCount, int selectedIndex, int currentOffset)
{
    TrackTabLayout out;
    if (trackCount <= 0 || componentWidth <= 0)
        return out;

    const int available = componentWidth - trackTabPlusWidth - trackTabStripGap;
    if (available <= 0)
        return out;

    if ((long long) trackCount * trackTabMinWidth <= available)
    {
        out.tabWidth = std::min (trackTabMaxWidth, std::max (1, available / trackCount));
        out.visibleCount = trackCount;
        out.stripWidth = available;
        return out;
    }

    out.scrolling = true;
    out.tabWidth = trackTabMinWidth;
    out.stripWidth = std::max (trackTabMinWidth, available - 2 * trackTabArrowWidth);
    const int tabsWidth = out.stripWidth - 2 * trackTabArrowWidth;
    out.visibleCount = std::max (1, std::min (trackCount, tabsWidth / trackTabMinWidth));

    const int lastFirst = trackCount - out.visibleCount;
    int first = std::max (0, std::min (currentOffset, lastFirst));
    if (selectedIndex >= 0 && selectedIndex < trackCount)
    {
        if (selectedIndex < first)
            first = selectedIndex;
        else if (selectedIndex >= first + out.visibleCount)
            first = selectedIndex - out.visibleCount + 1;
        first = std::max (0, std::min (first, lastFirst));
    }
    out.firstVisible = first;
    return out;
}
} // namespace ui
