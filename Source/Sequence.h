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
    int8_t pad = -1;      // 0..63: play this pad; -1: play the note instead
    int8_t note = -1;     // 0..127, when pad is -1
    uint8_t length = 1;   // in steps, 1..maxLength
    int8_t gate = -1;     // -1: follow the global gate; 0..100: this step's own, in percent

    bool plays() const { return velocity > 0 && (pad >= 0 || note >= 0); }

    // The fraction of the step's length the note is held: its own gate, or the global default.
    float gateFraction (float globalGate) const { return gate >= 0 ? gate / 100.0f : globalGate; }

    void sanitise()
    {
        pad = (int8_t) std::max (-1, std::min (63, (int) pad));
        note = (int8_t) std::max (-1, std::min (127, (int) note));
        velocity = (uint8_t) std::min (127, (int) velocity);
        length = (uint8_t) std::max (1, std::min (maxLength, length == 0 ? 1 : (int) length));
        gate = (int8_t) std::max (-1, std::min (100, (int) gate));
    }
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

    // One number a step, for the audio thread (a whole step changes at once, never half of one):
    // velocity 7 bits, gate+1 7, pad+1 7, note+1 8, length-1 2 — 31 of the 32 bits. The packed
    // form is memory-only (projects save the step as text), so repacking it breaks nothing saved.
    static uint32_t pack (const Step& step)
    {
        Step s = step;
        s.sanitise();
        return (uint32_t) s.velocity | ((uint32_t) (s.gate + 1) << 7) | ((uint32_t) (s.pad + 1) << 14)
               | ((uint32_t) (s.note + 1) << 21) | ((uint32_t) (s.length - 1) << 29);
    }
    static Step unpack (uint32_t v)
    {
        Step s;
        s.velocity = (uint8_t) (v & 0x7fu);
        s.gate = (int8_t) ((int) ((v >> 7) & 0x7fu) - 1);
        s.pad = (int8_t) ((int) ((v >> 14) & 0x7fu) - 1);
        s.note = (int8_t) ((int) ((v >> 21) & 0xffu) - 1);
        s.length = (uint8_t) ((int) ((v >> 29) & 0x3u) + 1);
        s.sanitise();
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
