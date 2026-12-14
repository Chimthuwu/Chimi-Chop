#pragma once

#include <algorithm>
#include <array>
#include <cmath>

#include "msampler/Mod.h"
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

    // Its 17 numbers in a fixed order, for saving: the amp, filter and pitch envelopes (attack,
    // decay, sustain, release), cutoff, resonance, high pass, and the two amounts.
    static constexpr int numValues = 17;
    std::array<float, numValues> values() const
    {
        return { amp.attackMs, amp.decayMs, amp.sustain, amp.releaseMs, filter.attackMs, filter.decayMs, filter.sustain, filter.releaseMs,
                 pitch.attackMs, pitch.decayMs, pitch.sustain, pitch.releaseMs, cutoff, resonance, highPass ? 1.0f : 0.0f, filterSemis, pitchSemis };
    }
    // From those, each within its range; one that isn't a number keeps its default.
    static Shape fromValues (const std::array<float, numValues>& v)
    {
        Shape s;
        size_t i = 0;
        auto take = [&] (float& to, float lo, float hi) {
            const float x = v[i++];
            if (std::isfinite (x))
                to = std::clamp (x, lo, hi);
        };
        for (auto* e : { &s.amp, &s.filter, &s.pitch })
        {
            take (e->attackMs, 0.0f, 4000.0f);
            take (e->decayMs, 0.0f, 4000.0f);
            take (e->sustain, 0.0f, 1.0f);
            take (e->releaseMs, e == &s.amp ? 1.0f : 0.0f, 4000.0f);
        }
        take (s.cutoff, 20.0f, 20000.0f);
        take (s.resonance, 0.0f, 1.0f);
        float hp = 0.0f;
        take (hp, 0.0f, 1.0f);
        s.highPass = hp >= 0.5f;
        take (s.filterSemis, -96.0f, 96.0f);
        take (s.pitchSemis, -48.0f, 48.0f);
        return s;
    }
    bool operator== (const Shape& o) const { return values() == o.values(); }
    bool operator!= (const Shape& o) const { return ! (*this == o); }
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

// What a pad does to the samples that go through it, besides its effects.
struct PadMix
{
    float gain = 1.0f, pan = 0.0f; // pan -1..1
    double speed = 1.0;            // its pitch and speed together
    float filter = 0.0f;           // -1 low pass .. 0 off .. 1 high pass, as the chopper's
    bool ownShape = false;         // the pad's own envelopes, below; otherwise the instrument's
    Shape shape;
    Mods mods;                     // its LFO and random
    int choke = 0;                 // 0: none
};

static_assert (Shape::numValues == kShapeValues, "a note's draws cover every envelope number");

// How far each envelope number may differ, at random, from one note to the next: 0..1 each, in the
// order of Shape::values(). Times by up to two octaves each way (x4 or /4), the cutoff by four,
// sustain and resonance by up to their whole range, the amounts by up to 48 and 24 semitones.
struct ShapeSpread
{
    std::array<float, Shape::numValues> amount {};

    bool used() const
    {
        return std::any_of (amount.begin(), amount.end(), [] (float a) { return a != 0.0f; });
    }
    Shape apply (const Shape& base, const std::array<float, Shape::numValues>& draws) const
    {
        auto v = base.values();
        for (size_t i = 0; i < v.size(); ++i)
        {
            const float a = amount[i] * draws[i];
            if (a == 0.0f)
                continue;
            switch (i)
            {
                case 2: case 6: case 10: case 13: v[i] += a; break;          // sustains, resonance
                case 12: v[i] *= std::exp2 (a * 4.0f); break;                // cutoff
                case 14: break;                                             // high pass: not a number
                case 15: v[i] += a * 48.0f; break;                           // filter amount
                case 16: v[i] += a * 24.0f; break;                           // pitch amount
                default: v[i] = std::max (v[i], 1.0f) * std::exp2 (a * 2.0f); // times
            }
        }
        return Shape::fromValues (v);
    }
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
    // `cutoffSemis` moves the filter's cutoff, from an LFO or random.
    double prepare (const Shape& s, int n, double rate, double bendTo = 0.0, double cutoffSemis = 0.0)
    {
        bend = bent && std::abs (bendTo - bend) > 1.0e-4 ? bend + (bendTo - bend) * (1.0 - std::exp (-n / (0.005 * rate))) : bendTo;
        bent = true;
        const double off = glide + bend, step1 = glidePerMs * 1000.0 * n / rate;
        glide = std::abs (glide) > std::abs (step1) ? glide - step1 : 0.0;
        const float f = filterEnvelope.next (s.filter, n, rate), p = pitchEnvelope.next (s.pitch, n, rate);
        const bool was = filtering;
        filtering = s.filters() || cutoffSemis != 0.0;
        if (filtering)
        {
            const double hz = std::clamp ((double) s.cutoff * std::exp2 (((double) (f * s.filterSemis) + cutoffSemis) / 12.0), 20.0, std::min (20000.0, rate * 0.45));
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

    // The pad's filter, the chopper's curve: -1 low pass .. 1 high pass.
    void setPadFilter (float amount, double rate)
    {
        const float a = std::abs (amount);
        padFiltering = a > 0.02f;
        padState = {};
        padHigh = amount > 0.0f;
        const double hz = padHigh ? 20.0 * std::pow (400.0, a) : 20000.0 * std::pow (1.0 / 250.0, a);
        padG = (float) std::tan (3.14159265358979 * std::min (hz, rate * 0.45) / rate);
    }

    // Each sample.
    void process (float& l, float& r)
    {
        if (padFiltering)
        {
            const float a1 = 1.0f / (1.0f + padG * (padG + 1.2f)), a2 = padG * a1, a3 = padG * a2;
            l = tickWith (padState[0], l, a1, a2, a3, 1.2f, padHigh);
            r = tickWith (padState[1], r, a1, a2, a3, 1.2f, padHigh);
        }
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
    static float tickWith (State& s, float x, float a1, float a2, float a3, float k, bool high)
    {
        const float v3 = x - s.b, band = a1 * s.a + a2 * v3, low = s.b + a2 * s.a + a3 * v3;
        s.a = 2.0f * band - s.a;
        s.b = 2.0f * low - s.b;
        return high ? x - k * band - low : low;
    }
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
    bool filtering = false, highPass = false, bent = false, padFiltering = false, padHigh = false;
    float padG = 0.0f;
    std::array<State, 2> padState {};
    double glide = 0.0, glidePerMs = 0.0, bend = 0.0; // semitones
};
} // namespace chop::ms
