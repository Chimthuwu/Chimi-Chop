#pragma once

#include <algorithm>
#include <cstdint>

// Where a dragged edit point (start, end, loop ends, play start) lands: on the nearest
// zero crossing of the summed waveform within the window, so loop and trim points sit where
// the waveform passes through zero instead of mid-cycle, where they click. Pure arithmetic
// on the decoded samples, so tests/wave_edit_test.cpp can pin it without a window.
namespace ui
{
inline int64_t snapToZeroCrossing (const float* left, const float* right, int64_t frames, int64_t target, int64_t window)
{
    if (left == nullptr || frames <= 1 || window <= 0)
        return target;
    const float* r = right != nullptr ? right : left;
    target = std::max<int64_t> (0, std::min (frames - 1, target));
    const int64_t lo = std::max<int64_t> (1, target - window);
    const int64_t hi = std::min (frames - 1, target + window);
    auto mono = [&] (int64_t i) { return (double) left[i] + (double) r[i]; };

    int64_t best = target, bestDistance = window + 1;
    auto prev = mono (lo - 1);
    for (int64_t i = lo; i <= hi; ++i)
    {
        const auto now = mono (i);
        const bool crosses = (prev <= 0.0 && now > 0.0) || (prev >= 0.0 && now < 0.0);
        if (crosses)
        {
            const int64_t distance = i >= target ? i - target : target - i;
            if (distance < bestDistance)
            {
                best = i;
                bestDistance = distance;
                if (distance == 0)
                    break;
            }
        }
        prev = now;
    }
    return best;
}
} // namespace ui
