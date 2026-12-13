#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <numeric>
#include <vector>

// Built-in rhythms, now the sequencer's presets. A pattern is a loop of 16th-note steps, each with
// events, and every preset here has at most one event a step (the row plays one hit a step). An
// event either names a pad slot outright or lets the pattern's motion pick one (up, down, up-down,
// random). "Slots" are resolved against whatever pads the player chose when the preset is applied,
// so the same preset works for any number of pads. Everything here is stateless (a step number in,
// notes out).
namespace chop
{
enum class Motion : uint8_t { Up, Down, UpDown, Random, Fixed };

struct PatternEvent
{
    uint8_t step = 0;       // 0 .. steps-1
    int8_t slot = -1;       // >= 0: explicit pad slot; -1: chosen by the pattern's motion
    uint8_t velocity = 100; // 1..127
    float length = 1.0f;    // in steps, before the gate setting
    uint8_t motionIndex = 0; // order among the motion events of one loop (filled in by finish())
};

struct Pattern
{
    static constexpr int maxEvents = 48;

    const char* name = "";
    const char* group = "";
    Motion motion = Motion::Up;
    int steps = 16;
    int count = 0;
    int motionCount = 0; // events per loop that follow the motion
    std::array<PatternEvent, maxEvents> events {};

    void add (int step, int slot, int velocity, float length = 1.0f)
    {
        if (count < maxEvents)
            events[(size_t) count++] = { (uint8_t) step, (int8_t) slot, (uint8_t) velocity, length, 0 };
    }

    void finish()
    {
        std::stable_sort (events.begin(), events.begin() + count,
                          [] (const PatternEvent& a, const PatternEvent& b) { return a.step < b.step; });
        motionCount = 0;
        for (int i = 0; i < count; ++i)
            if (events[(size_t) i].slot < 0)
                events[(size_t) i].motionIndex = (uint8_t) motionCount++;
    }
};

// The pad slot for a motion event, given its running count and the number of source pads.
inline int motionSlot (Motion m, int64_t counter, int n)
{
    if (n <= 1)
        return 0;
    switch (m)
    {
        case Motion::Up:     return (int) (counter % n);
        case Motion::Down:   return n - 1 - (int) (counter % n);
        case Motion::UpDown:
        {
            const int period = 2 * n - 2;
            const int k = (int) (counter % period);
            return k < n ? k : period - k;
        }
        case Motion::Random:
        {
            // A fixed hash, so the "random" pattern is the same every loop and in the exported file.
            uint64_t x = (uint64_t) counter * 0x9E3779B97F4A7C15ull + 0x1234567ull;
            x ^= x >> 29; x *= 0xBF58476D1CE4E5B9ull; x ^= x >> 32;
            return (int) (x % (uint64_t) n);
        }
        case Motion::Fixed:  return 0;
    }
    return 0;
}

// The pad slot (0 .. n-1) an event plays on the given absolute step.
inline int eventSlot (const Pattern& p, const PatternEvent& e, int64_t absoluteStep, int n)
{
    if (n <= 0)
        return -1;
    if (e.slot >= 0)
        return e.slot % n;
    const int64_t loop = absoluteStep / p.steps;
    return motionSlot (p.motion, loop * p.motionCount + e.motionIndex, n);
}

struct PatternRate
{
    const char* name;
    int stepsPerBeat; // a step is 1 / stepsPerBeat of a beat
};

inline const std::array<PatternRate, 4>& patternRates()
{
    static const std::array<PatternRate, 4> rates { { { "1/8", 2 }, { "1/16", 4 }, { "1/32", 8 }, { "1/16 triplet", 6 } } };
    return rates;
}

inline const std::vector<Pattern>& builtInPatterns()
{
    static const std::vector<Pattern> patterns = [] {
        std::vector<Pattern> v;
        v.reserve (32);
        auto make = [&v] (const char* name, const char* group, Motion m) -> Pattern& {
            Pattern p;
            p.name = name;
            p.group = group;
            p.motion = m;
            v.push_back (p);
            return v.back();
        };
        auto accent = [] (int step) { return step % 4 == 0 ? 112 : (step % 2 == 0 ? 96 : 82); };

        // ---- arpeggios: the motion picks the pad
        { auto& p = make ("Up", "ARP", Motion::Up);
          for (int s = 0; s < 16; ++s) p.add (s, -1, accent (s), 0.9f); }
        { auto& p = make ("Down", "ARP", Motion::Down);
          for (int s = 0; s < 16; ++s) p.add (s, -1, accent (s), 0.9f); }
        { auto& p = make ("Up-Down", "ARP", Motion::UpDown);
          for (int s = 0; s < 16; ++s) p.add (s, -1, accent (s), 0.9f); }
        { auto& p = make ("Random", "ARP", Motion::Random);
          for (int s = 0; s < 16; ++s) p.add (s, -1, accent (s), 0.9f); }
        { auto& p = make ("8ths Up", "ARP", Motion::Up);
          for (int s = 0; s < 16; s += 2) p.add (s, -1, accent (s), 1.8f); }
        { auto& p = make ("8ths Down", "ARP", Motion::Down);
          for (int s = 0; s < 16; s += 2) p.add (s, -1, accent (s), 1.8f); }
        { auto& p = make ("Gallop", "ARP", Motion::Up);
          for (int b = 0; b < 4; ++b) { p.add (b * 4, -1, 110, 1.8f); p.add (b * 4 + 2, -1, 88, 0.9f); p.add (b * 4 + 3, -1, 98, 0.9f); } }
        { auto& p = make ("Offbeat", "ARP", Motion::Up);
          for (int s = 2; s < 16; s += 4) p.add (s, -1, 104, 1.8f); }
        { auto& p = make ("3-3-2", "ARP", Motion::Up);
          for (int s : { 0, 3, 6, 8, 11, 14 }) p.add (s, -1, s == 0 ? 112 : 96, 1.4f); }
        { auto& p = make ("Stutter", "ARP", Motion::Fixed);
          for (int s = 0; s < 16; ++s) p.add (s, -1, s % 4 == 0 ? 118 : 70 + (s % 3) * 8, 0.6f); }

        for (auto& p : v)
            p.finish();
        return v;
    }();
    return patterns;
}
} // namespace chop
