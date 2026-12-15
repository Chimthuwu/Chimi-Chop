// Zero-crossing snapping for the multisampler wave editor's edit points (Source/ui/WaveEdit.h):
// the nearest crossing of the summed waveform inside the window, and nothing when there is none.
#include "ui/WaveEdit.h"

#include <cmath>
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

int main()
{
    // A sine of period 200 samples: sign changes at 1, 101, 201, ... (first sample past each
    // multiple of 100).
    const int n = 1000;
    std::vector<float> sine ((size_t) n);
    for (int i = 0; i < n; ++i)
        sine[(size_t) i] = std::sin (2.0 * 3.141592653589793 * (double) i / 200.0);

    CHECK (snapToZeroCrossing (sine.data(), sine.data(), n, 130, 100) == 101, "130 -> nearest crossing 101");
    CHECK (snapToZeroCrossing (sine.data(), sine.data(), n, 149, 100) == 101, "149 -> 101 (nearer than 201)");
    CHECK (snapToZeroCrossing (sine.data(), sine.data(), n, 152, 100) == 201, "152 -> 201");
    CHECK (snapToZeroCrossing (sine.data(), sine.data(), n, 101, 100) == 101, "already on a crossing stays");
    CHECK (snapToZeroCrossing (sine.data(), sine.data(), n, 90, 100) == 101, "just before a crossing snaps forward to it");
    // Outside the window: unchanged, however near a crossing sits beyond it.
    CHECK (snapToZeroCrossing (sine.data(), sine.data(), n, 130, 10) == 130, "window 10 from 130 stays");
    CHECK (snapToZeroCrossing (sine.data(), sine.data(), n, 130, 0) == 130, "window 0 stays");
    // The window edges are included.
    CHECK (snapToZeroCrossing (sine.data(), sine.data(), n, 52, 50) == 101, "crossing exactly at the edge counts");

    // Stereo is judged on the sum: a crossing only in the right channel still counts when the
    // sum crosses, and one the channels cancel does not.
    std::vector<float> left ((size_t) n, 0.5f), right ((size_t) n);
    for (int i = 0; i < n; ++i)
        right[(size_t) i] = -1.0f + 2.0f * (float) i / (float) n; // the sum passes zero at i=250, first positive at 251
    CHECK (snapToZeroCrossing (left.data(), right.data(), n, 240, 100) == 251, "sum crossing at 251");

    // Silence and DC have no crossings: the target stands.
    std::vector<float> flat ((size_t) n, 0.0f), dc ((size_t) n, 0.25f);
    CHECK (snapToZeroCrossing (flat.data(), flat.data(), n, 300, 500) == 300, "silence stays");
    CHECK (snapToZeroCrossing (dc.data(), dc.data(), n, 300, 500) == 300, "DC stays");

    // Targets outside the file clamp first, then snap inside it.
    CHECK (snapToZeroCrossing (sine.data(), sine.data(), n, -50, 100) == 1, "before the start");
    CHECK (snapToZeroCrossing (sine.data(), sine.data(), n, n + 50, 100) == 901, "past the end");
    // Degenerate inputs are returned untouched.
    CHECK (snapToZeroCrossing (nullptr, nullptr, n, 42, 100) == 42, "no audio");
    CHECK (snapToZeroCrossing (sine.data(), sine.data(), 0, 42, 100) == 42, "no frames");
    CHECK (snapToZeroCrossing (sine.data(), nullptr, n, 130, 100) == 101, "mono fallback reads the left channel");

    std::printf ("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
