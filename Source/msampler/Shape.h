#pragma once

#include <algorithm>
#include <array>
#include <cmath>

#include "msampler/Types.h"

// The multisampler's sound shaping, the same for its own voices and for the chopper's when it plays
// slices: the settings, and what each voice keeps. Framework-free, no allocation.
namespace chop::ms
{
struct Adsr
{
    float attackMs = 0.0f, decayMs = 300.0f;
    float sustain = 1.0f; // 0..1
    float releaseMs = 50.0f;
};

struct Shape
{
    Adsr amp { 1.0f, 300.0f, 1.0f, 50.0f };
    Adsr filter { 0.0f, 300.0f, 0.0f, 50.0f };
    Adsr pitch { 0.0f, 100.0f, 0.0f, 50.0f };
    float cutoff = 20000.0f; // Hz
    float resonance = 0.0f;  // 0..1
    bool highPass = false;
    float filterSemis = 0.0f, pitchSemis = 0.0f; // what the envelopes add at their peak

    // False when it lets everything through, whatever the envelope does.
    bool filters() const { return highPass ? cutoff > 20.5f || filterSemis > 0.0f : cutoff < 19990.0f || filterSemis < 0.0f; }
};

// How the multisampler has the chopper play a slice. Positions are parts of the slice, 0 to 1.
struct SliceNote
{
    double semis = 0.0;                  // off its own pitch
    double from = 0.0;                   // where it starts, in the direction it plays
    double loopFrom = 0.0, loopTo = 1.0; // what repeats, if the pad loops
    bool pingPong = false;
    float loopFade = 0.0f;               // see Zone
    float gain = 1.0f;                   // of the zone's fades and the velocity
    bool live = false;                   // Select goes on setting its level, by this range
    SelectRange select;
    float glide = 0.0f, glideMs = 0.0f;  // semitones off its pitch at first, and for how long
    uint64_t trigger = 0;                // of the note: slices of one note don't cut each other
};

// amount 0: every hit is as loud; 1: as loud as its velocity.
inline float velocityGain (float amount, int velocity) { return 1.0f - amount * (1.0f - (float) velocity / 127.0f); }

// Per sample towards the sustain level: within 2% of it after the decay time.
inline double decayRate (float decayMs, double rate) { return 1.0 - std::exp (-4.0 / std::max (1.0, (double) decayMs * 0.001 * rate)); }

// An envelope for the filter or the pitch, read once every few samples.
class ModEnvelope
{
public:
    void release() { stage = Stage::Release; }

    // The level now; then time moves on by n samples.
    float next (const Adsr& e, int n, double rate)
    {
        double ms = 1000.0 * n / rate;
        if (stage == Stage::Attack && ! ((double) e.attackMs > ms * 0.5)) // too short to see: at the top at once
        {
            level = 1.0;
            stage = Stage::Decay;
        }
        const auto now = (float) level;
        if (stage == Stage::Attack)
        {
            const double left = (1.0 - level) * (double) e.attackMs;
            level = std::min (1.0, level + ms / (double) e.attackMs);
            if (ms < left)
                return now;
            ms -= left;
            stage = Stage::Decay;
        }
        const bool decaying = stage == Stage::Decay;
        const double to = decaying ? (double) e.sustain : 0.0, time = (double) (decaying ? e.decayMs : e.releaseMs);
        level = to + (level - to) * std::exp (-4.0 * ms / std::max (0.01, time));
        return now;
    }

private:
    enum class Stage { Attack, Decay, Release };
    Stage stage = Stage::Attack;
    double level = 0.0;
};

// What a voice keeps for its filter and the two envelopes.
class VoiceShape
{
public:
    void release()
    {
        filterEnvelope.release();
        pitchEnvelope.release();
    }

    // Starts this many semitones off and gets to the note's pitch in that time.
    void startGlide (float semis, float ms)
    {
        glide = ms > 0.0f ? (double) semis : 0.0;
        glidePerMs = ms > 0.0f ? (double) semis / (double) ms : 0.0;
    }

    // Before every n samples, a few dozen at most. Returns what to multiply the playing speed by.
    // `bendTo` is where the pitch wheel is, in semitones.
    double prepare (const Shape& s, int n, double rate, double bendTo = 0.0)
    {
        bend = bent && std::abs (bendTo - bend) > 1.0e-4 ? bend + (bendTo - bend) * (1.0 - std::exp (-n / (0.005 * rate))) : bendTo;
        bent = true;
        const double off = glide + bend, step1 = glidePerMs * 1000.0 * n / rate;
        glide = std::abs (glide) > std::abs (step1) ? glide - step1 : 0.0;
        const float f = filterEnvelope.next (s.filter, n, rate), p = pitchEnvelope.next (s.pitch, n, rate);
        const bool was = filtering;
        filtering = s.filters();
        if (filtering)
        {
            const double hz = std::clamp ((double) s.cutoff * std::exp2 ((double) (f * s.filterSemis) / 12.0), 20.0, std::min (20000.0, rate * 0.45));
            const auto to = (float) std::tan (3.14159265358979 * hz / rate);
            if (! was)
            {
                g = to;
                state = {};
            }
            step = (to - g) / (float) n;
            damping = 1.41421356f * (1.0f - s.resonance) + 0.07f * s.resonance;
            highPass = s.highPass;
        }
        const double semis = off + (double) (p * s.pitchSemis);
        return semis != 0.0 ? std::exp2 (semis / 12.0) : 1.0;
    }

    // Each sample.
    void process (float& l, float& r)
    {
        if (! filtering)
            return;
        g += step;
        const float a1 = 1.0f / (1.0f + g * (g + damping)), a2 = g * a1, a3 = g * a2;
        l = tick (state[0], l, a1, a2, a3);
        r = tick (state[1], r, a1, a2, a3);
    }

private:
    struct State
    {
        float a = 0.0f, b = 0.0f;
    };
    float tick (State& s, float x, float a1, float a2, float a3) const // state variable, zero-delay feedback
    {
        const float v3 = x - s.b, band = a1 * s.a + a2 * v3, low = s.b + a2 * s.a + a3 * v3;
        s.a = 2.0f * band - s.a;
        s.b = 2.0f * low - s.b;
        return highPass ? x - damping * band - low : low;
    }

    ModEnvelope filterEnvelope, pitchEnvelope;
    std::array<State, 2> state {};
    float g = 0.0f, step = 0.0f, damping = 1.41421356f;
    bool filtering = false, highPass = false, bent = false;
    double glide = 0.0, glidePerMs = 0.0, bend = 0.0; // semitones
};
} // namespace chop::ms
