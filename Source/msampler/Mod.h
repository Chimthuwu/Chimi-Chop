#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

// LFOs and randoms (sample and hold): the instrument's, which run on their own and move what the
// whole instrument does, and each pad's, which start again with every note and move that note.
// Framework-free, no allocation.
namespace chop::ms
{
// What they can move. A pad's move the first four.
enum ModTarget : int
{
    ModVolume, ModPan, ModCutoff, ModPitch, ModPlay, ModSelect, ModGlide,
    numModTargets
};
constexpr int numPadModTargets = 4;

enum class Wave : int { Sine, Triangle, Saw, Square };
constexpr int numWaves = 4;

// The note lengths a synced one can take, in beats: 4 bars down to 1/32.
constexpr std::array<double, 8> kSyncBeats { 16.0, 8.0, 4.0, 2.0, 1.0, 0.5, 0.25, 0.125 };

// What one moves at full depth, and how it is shaped.
constexpr float kModCutoffSemis = 48.0f, kModPitchSemis = 12.0f, kModGlideMs = 1000.0f;

// How many numbers an envelope set has (Shape::values()): each note can draw its own spread of them.
constexpr int kShapeValues = 17;

struct Osc
{
    int wave = 0;          // Wave; the random's is always a step
    float rateHz = 2.0f;   // while not synced
    bool sync = false;     // to the tempo
    int division = 4;      // into kSyncBeats
    float smooth = 0.0f;   // 0..1: the random glides to each new value for that part of a step
    std::array<float, numModTargets> to {}; // -1..1 each

    bool used() const
    {
        return std::any_of (to.begin(), to.end(), [] (float a) { return a != 0.0f; });
    }
    double cyclesPerSecond (double bpm) const
    {
        return sync && bpm > 0.0 ? bpm / 60.0 / kSyncBeats[(size_t) std::clamp (division, 0, (int) kSyncBeats.size() - 1)]
                                 : (double) rateHz;
    }
};

struct Mods
{
    Osc lfo, random;
    // What they move in the step row: which pad a step plays, its note, its velocity. Kept apart
    // from Osc::to so that saved pad mods keep the numbers they were saved with.
    static constexpr int numStepTargets = 3;
    std::array<float, numStepTargets> lfoSteps {}, randomSteps {}; // -1..1 each

    bool stepUsed() const
    {
        return std::any_of (lfoSteps.begin(), lfoSteps.end(), [] (float a) { return a != 0.0f; })
               || std::any_of (randomSteps.begin(), randomSteps.end(), [] (float a) { return a != 0.0f; });
    }
    bool used() const { return lfo.used() || random.used() || stepUsed(); }

    // Their numbers in a fixed order, for saving: the two oscillators as they always were, then
    // their step amounts, so numbers saved by an older build still land where they were.
    static constexpr int perOsc = 5 + numModTargets, legacyValues = 2 * perOsc, numValues = legacyValues + 2 * numStepTargets;
    std::array<float, numValues> values() const
    {
        std::array<float, numValues> v {};
        size_t i = 0;
        for (const auto* o : { &lfo, &random })
        {
            v[i++] = (float) o->wave;
            v[i++] = o->rateHz;
            v[i++] = o->sync ? 1.0f : 0.0f;
            v[i++] = (float) o->division;
            v[i++] = o->smooth;
            for (const float a : o->to)
                v[i++] = a;
        }
        for (const float a : lfoSteps)
            v[i++] = a;
        for (const float a : randomSteps)
            v[i++] = a;
        return v;
    }
    // From those, each within its range; one that isn't a number keeps its default.
    static Mods fromValues (const std::array<float, numValues>& v)
    {
        Mods m;
        size_t i = 0;
        auto take = [&] (float fallback, float lo, float hi) {
            const float x = v[i++];
            return std::isfinite (x) ? std::clamp (x, lo, hi) : fallback;
        };
        for (auto* o : { &m.lfo, &m.random })
        {
            o->wave = (int) take (0.0f, 0.0f, (float) numWaves - 1.0f);
            o->rateHz = take (2.0f, 0.01f, 40.0f);
            o->sync = take (0.0f, 0.0f, 1.0f) >= 0.5f;
            o->division = (int) take (4.0f, 0.0f, (float) kSyncBeats.size() - 1.0f);
            o->smooth = take (0.0f, 0.0f, 1.0f);
            for (auto& a : o->to)
                a = take (0.0f, -1.0f, 1.0f);
        }
        for (auto* a : { &m.lfoSteps, &m.randomSteps })
            for (auto& x : *a)
                x = take (0.0f, -1.0f, 1.0f);
        return m;
    }
    bool operator== (const Mods& o) const { return values() == o.values(); }
    bool operator!= (const Mods& o) const { return ! (*this == o); }
};

// One running LFO or random.
class ModRunner
{
public:
    // From the start of a cycle: what a pad's does with every note.
    void restart (uint32_t seedFrom)
    {
        seed = mix (seedFrom); // notes one after another must not start near each other
        phase = 0.0;
        from = target = draw();
    }

    // Where it is now, -1..1, for this one.
    float value (const Osc& o, bool isRandom) const
    {
        if (isRandom)
        {
            const double part = o.smooth > 0.0f ? std::min (1.0, phase / (double) o.smooth) : 1.0;
            return from + (target - from) * (float) part;
        }
        const double p = phase;
        switch ((Wave) o.wave)
        {
            case Wave::Triangle: return (float) (p < 0.5 ? 4.0 * p - 1.0 : 3.0 - 4.0 * p);
            case Wave::Saw: return (float) (2.0 * p - 1.0);
            case Wave::Square: return p < 0.5 ? 1.0f : -1.0f;
            case Wave::Sine:
            default: return (float) std::sin (6.283185307179586 * p);
        }
    }

    // Moves on by this many cycles. A random takes a new value at the start of each.
    void advance (double cycles, const Osc& o, bool isRandom)
    {
        if (! (cycles > 0.0))
            return;
        const double next = phase + cycles;
        if (next >= 1.0)
        {
            if (isRandom)
            {
                from = value (o, true);
                target = draw();
            }
            phase = next - std::floor (next);
        }
        else
            phase = next;
    }

    // Puts it at a place in its cycle: the instrument's, synced to the host's beat.
    void setPhase (double p, const Osc& o, bool isRandom)
    {
        p -= std::floor (p);
        if (p < phase && isRandom) // into the next step
        {
            from = value (o, true);
            target = draw();
        }
        phase = p;
    }

    double phase = 0.0;

    // Scatters neighbouring numbers all over the range (MurmurHash3's finaliser).
    static uint32_t mix (uint32_t x)
    {
        x ^= x >> 16;
        x *= 0x85ebca6bu;
        x ^= x >> 13;
        x *= 0xc2b2ae35u;
        x ^= x >> 16;
        return x;
    }

private:
    float draw()
    {
        seed = seed * 1664525u + 1013904223u;
        return (float) ((double) (seed >> 8) / (double) (1u << 24)) * 2.0f - 1.0f;
    }
    float from = 0.0f, target = 0.0f;
    uint32_t seed = 22222u;
};

// What they add up to, for a voice or for the instrument.
struct ModOut
{
    float gain = 1.0f, pan = 0.0f, cutoffSemis = 0.0f, pitchSemis = 0.0f, play = 0.0f, select = 0.0f, glideMs = 0.0f;

    void add (const Osc& o, float v, int targets = numModTargets, int first = 0)
    {
        for (int t = first; t < targets; ++t)
        {
            const float a = o.to[(size_t) t];
            if (a == 0.0f)
                continue;
            switch (t)
            {
                case ModVolume:
                {
                    // Down from full: at 100 % it swings all the way to silence; negative turns it over.
                    const float up = a > 0.0f ? (v + 1.0f) * 0.5f : (1.0f - v) * 0.5f;
                    gain *= 1.0f - std::abs (a) * (1.0f - up);
                    break;
                }
                case ModPan: pan += a * v; break;
                case ModCutoff: cutoffSemis += a * v * kModCutoffSemis; break;
                case ModPitch: pitchSemis += a * v * kModPitchSemis; break;
                case ModPlay: play += a * v; break;
                case ModSelect: select += a * v; break;
                case ModGlide: glideMs += a * v * kModGlideMs; break;
                default: break;
            }
        }
    }
    // Left and right levels for the pan: one side turns down, as a balance knob does.
    float left() const { return std::clamp (1.0f - pan, 0.0f, 1.0f); }
    float right() const { return std::clamp (1.0f + pan, 0.0f, 1.0f); }
};

// A voice's own pair, run from its pad's settings.
struct VoiceMods
{
    ModRunner lfo, random;
    ModRunner perNote; // the instrument's random, when each note draws its own: held for the note
    float gainL = 1.0f, gainR = 1.0f; // where its level and pan were last
    std::array<float, kShapeValues> draws {}; // -1..1: how this note's envelopes differ, see ShapeSpread

    void restart (uint32_t seed)
    {
        for (size_t i = 0; i < draws.size(); ++i)
            draws[i] = (float) ((double) (ModRunner::mix (seed * 31u + (uint32_t) i + 0x9e3779b9u) >> 8) / (double) (1u << 24)) * 2.0f - 1.0f;
        lfo.restart (seed);
        random.restart (seed ^ 0x5bd1e995u);
        perNote.restart (seed ^ 0x27d4eb2fu);
        gainL = gainR = -1.0f; // none yet: the first is taken as it is
    }
    // The next n samples: what they add, then they move on. noteRandom: the instrument's random, when
    // each note has a value of its own.
    ModOut next (const Mods* m, const Osc* noteRandom, int n, double rate, double bpm)
    {
        ModOut out;
        if (noteRandom != nullptr)
            out.add (*noteRandom, perNote.value (*noteRandom, true), numPadModTargets);
        if (m == nullptr)
            return out;
        return add (out, *m, n, rate, bpm);
    }
    ModOut add (ModOut out, const Mods& m, int n, double rate, double bpm)
    {
        if (m.lfo.used())
        {
            out.add (m.lfo, lfo.value (m.lfo, false), numPadModTargets);
            lfo.advance (m.lfo.cyclesPerSecond (bpm) * n / rate, m.lfo, false);
        }
        if (m.random.used())
        {
            out.add (m.random, random.value (m.random, true), numPadModTargets);
            random.advance (m.random.cyclesPerSecond (bpm) * n / rate, m.random, true);
        }
        return out;
    }
};
} // namespace chop::ms
