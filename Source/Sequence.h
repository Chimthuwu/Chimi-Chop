#pragma once

#include "Pattern.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

// The step row: one bar of sixteen steps, each playing a pad (a slice is a pad) or, when it names
// none, a MIDI note. The built-in rhythms are presets that fill it. Framework-free and allocation
// free, so the audio thread can read it and the exporter write the same notes.
namespace chop
{
struct Step
{
    static constexpr int maxLength = 4;

    uint8_t velocity = 0; // 0: nothing on this step
    int8_t pad = -1;      // 0..127: play this pad; -1: play the note instead
    int8_t note = -1;     // 0..127, when pad is -1
    uint8_t length = 1;   // in steps, 1..maxLength

    bool plays() const { return velocity > 0 && (pad >= 0 || note >= 0); }
};

struct Sequence
{
    static constexpr int numSteps = 16;
    std::array<Step, numSteps> steps {};

    bool used() const
    {
        for (const auto& s : steps)
            if (s.plays())
                return true;
        return false;
    }

    void clear() { steps = {}; }

    // One number a step, for the audio thread (a whole step changes at once, never half of one).
    static uint32_t pack (const Step& s)
    {
        return (uint32_t) (s.pad + 1) | ((uint32_t) (s.note + 1) << 8) | ((uint32_t) s.velocity << 16)
               | ((uint32_t) (s.length > 0 ? s.length - 1 : 0) << 24);
    }
    static Step unpack (uint32_t v)
    {
        Step s;
        const int pad = (int) (v & 0xffu), note = (int) ((v >> 8) & 0xffu);
        s.pad = (int8_t) (pad - 1);
        s.note = (int8_t) (note - 1);
        s.velocity = (uint8_t) ((v >> 16) & 0xffu);
        s.length = (uint8_t) std::min (Step::maxLength, (int) ((v >> 24) & 0xffu) + 1);
        return s;
    }
};

// A preset, as steps: one hit a step, played on the pads given (each motion slot takes the next).
// With no pads yet, the notes from C3 (60) upwards play the multisampler instead.
inline Sequence presetSequence (int preset, const std::vector<int>& pads)
{
    Sequence s;
    const auto& patterns = builtInPatterns();
    if (patterns.empty())
        return s;
    const auto& p = patterns[(size_t) std::max (0, std::min ((int) patterns.size() - 1, preset))];
    const int count = (int) pads.size();
    for (int i = 0; i < p.count; ++i)
    {
        const auto& e = p.events[(size_t) i];
        if (e.step >= Sequence::numSteps)
            continue;
        const int slot = eventSlot (p, e, e.step, std::max (1, count));
        auto& st = s.steps[(size_t) e.step];
        st.velocity = (uint8_t) std::min (127, std::max (1, (int) e.velocity));
        st.length = (uint8_t) std::max (1, std::min (Step::maxLength, (int) std::lround (e.length)));
        if (count > 0)
            st.pad = (int8_t) pads[(size_t) (slot % count)];
        else
            st.note = (int8_t) std::max (0, std::min (127, 60 + slot));
    }
    return s;
}
} // namespace chop
