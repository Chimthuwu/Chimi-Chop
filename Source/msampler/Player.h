#pragma once

#include <algorithm>
#include <atomic>
#include <utility>

#include "msampler/Dsp.h"
#include "msampler/Ledger.h"
#include "msampler/Resolver.h"
#include "msampler/Shape.h"

// Plays the multisampler: notes to zones to voices. Its voices, notes and levels are its own; it knows
// nothing of the pads. Audio thread only, everything allocated up front. Framework-free.
//
// A voice copies what it needs from its zone and pins its audio. It never holds a snapshot, so a note
// held through any number of edits keeps one sample alive and nothing else.
namespace chop::ms
{
constexpr int kMaxVoices = 64, kMaxVoicesHighRate = 32; // above 96 kHz, where a voice costs twice as much
constexpr int kEngineChunk = 32;                        // levels and pitch move in steps of this many samples

struct Controls // of the whole instrument
{
    float gain = 1.0f;
    float select = 0.0f;    // 0..1; read when a note starts
    float pitch = 0.0f;     // semitones
    float attackMs = 1.0f, releaseMs = 50.0f;
    float play = 0.0f;      // 0..1: how much further in notes start; read when a note starts
    float velocity = 0.0f;  // 0..1: how much harder hits are louder
    bool mono = false;      // a note cuts the ones before it
    Shape shape;            // of its amp envelope only the decay and sustain: the rest is above
};

// What the chopper does for the multisampler: it plays the zones that are its slices, and zones on a
// pad's key go through that pad's effects. Audio thread.
struct Chops
{
    virtual ~Chops() = default;
    virtual int padOfNote (int note) const = 0; // or -1
    // False if there is no such slice: the zone then plays its own copy.
    virtual bool play (int pad, int note, int channel, const SliceNote&) = 0;
    virtual void cut() = 0; // every slice it plays for the multisampler
    virtual bool input (int pad, float*& left, float*& right) = 0; // false: nowhere to put it
};

class Player
{
public:
    Player() : kernels (KernelBank::get()) {}
    ~Player() { reset(); }
    Player (const Player&) = delete;
    Player& operator= (const Player&) = delete;

    // Not while a block is running. Everything that was sounding stops.
    void prepare (double hostRate)
    {
        reset();
        rate = hostRate > 0.0 ? hostRate : 48000.0;
        limit = rate > 96000.0 ? kMaxVoicesHighRate : kMaxVoices;
        residualDecay = (float) std::exp (-1.0 / (0.001 * rate)); // gone (-26 dB) after 3 ms
    }

    void reset()
    {
        for (auto& v : voices)
            if (v.active())
                drop (v);
        ledger.clear();
        residualL = residualR = 0.0f;
    }

    //==============================================================================
    // Each block: begin, then events and render in time order, then end.
    void begin (SnapshotChannel& channel, const Controls& c, Chops* chopper = nullptr)
    {
        controls = c;
        chops = chopper;
        snapshot = channel.begin();
        if (snapshot != nullptr && snapshot->gen != seenGen)
        {
            seenGen = snapshot->gen;
            if (snapshot->instrument != seenInstrument)
                roundRobin.clear();
            seenInstrument = snapshot->instrument;
            roundRobin.follow (*snapshot);
            for (auto& v : voices)
                if (v.active())
                    followEdits (v);
        }
        if (idle()) // nothing to glide from
        {
            gain = controls.gain;
            pitch = controls.pitch;
        }
    }
    void end (SnapshotChannel& channel)
    {
        showHeads();
        snapshot = nullptr;
        chops = nullptr;
        channel.end();
    }

    bool idle() const { return sounding == 0 && residualL == 0.0f && residualR == 0.0f; }

    // Channels are 1..16, as in MIDI messages. Velocity 0 is a note-off.
    void noteOn (int channel, int note, int velocity)
    {
        if (channel < 1 || channel > 16 || note < 0 || note > 127 || velocity < 0 || velocity > 127)
            return;
        if (velocity == 0)
            return noteOff (channel, note);
        const auto trigger = ++lastTrigger;
        if (! ledger.add (channel - 1, note, trigger))
        {
            ++rejectedNotes;
            return;
        }
        if (snapshot == nullptr)
            return ledger.silent (trigger);
        const auto r = resolve (*snapshot, note, velocity, controls.select, roundRobin);
        droppedZones += (uint64_t) r.dropped;
        if (r.count == 0)
            return ledger.silent (trigger);
        if (controls.mono)
        {
            for (auto& v : voices)
                if (v.active())
                    startRelease (v, 4.0f, true);
            if (chops != nullptr)
                chops->cut();
        }
        while (limit - sounding < r.count) // at most 8, and the limit is never below 32
            steal();
        bool any = false;
        for (int i = 0; i < r.count; ++i)
        {
            const auto& z = *r.items[(size_t) i].zone;
            if (z.chop >= 0 && chops != nullptr
                && chops->play (z.chop, note, channel, sliceNote (z, note, r.items[(size_t) i].weight * velocityGain (controls.velocity, velocity))))
                continue;
            for (auto& v : voices)
                if (! v.active())
                {
                    start (v, r.items[(size_t) i], note, channel, velocity, trigger);
                    any = true;
                    break;
                }
        }
        if (! any)
            ledger.silent (trigger);
    }

    void noteOff (int channel, int note)
    {
        if (channel >= 1 && channel <= 16 && note >= 0 && note <= 127)
            if (const auto t = ledger.noteOff (channel - 1, note))
                release (t);
    }

    void setPedal (int channel, bool down)
    {
        if (channel >= 1 && channel <= 16)
            ledger.setPedal (channel - 1, down, [this] (Ledger::Trigger t) { release (t); });
    }

    // Channel 0 is every channel. These let go of notes the pedal holds, too.
    void allNotesOff (int channel = 0)
    {
        forChannel (channel, [this] (Voice& v) { startRelease (v, controls.releaseMs); });
    }
    void allSoundOff (int channel = 0)
    {
        forChannel (channel, [this] (Voice& v) { startRelease (v, 3.0f, true); });
    }

    // Adds to both channels.
    // Zones on pads go to the chopper's inputs instead, if it has any: at most kMaxPadChunk samples then.
    static constexpr int kMaxPadChunk = 1024;
    void render (float* left, float* right, int n)
    {
        padOffset = 0;
        while (n > 0)
        {
            const int len = std::min (n, kEngineChunk);
            renderChunk (left, right, len);
            padOffset += len;
            left += len;
            right += len;
            n -= len;
        }
    }

    // How long it goes on once every key is up.
    double tailSeconds() const { return sounding > 0 ? controls.releaseMs / 1000.0 : 0.0; }

    // Where its voices are, for display. Any thread.
    struct ShownHead
    {
        std::atomic<Id> zone { 0 }; // 0: none
        std::atomic<float> frame { 0.0f };
    };
    std::array<ShownHead, 8> shownHeads;

    int getSounding() const { return sounding; }
    int getVoiceLimit() const { return limit; }
    const Ledger& getLedger() const { return ledger; }
    uint64_t getStolenNotes() const { return stolenNotes; }
    uint64_t getRejectedNotes() const { return rejectedNotes; }
    uint64_t getDroppedZones() const { return droppedZones; }

private:
    struct Voice
    {
        Playhead head; // its audio is pinned while this is not null
        Ledger::Trigger trigger = 0;
        Id zone = 0;
        uint32_t instrument = 0; // which one the zone's ID belongs to
        int channel = 0;
        int pad = -1; // whose effects it goes through
        double speed = 1.0; // frames per output sample, without the instrument's pitch
        float weight = 1.0f; // of the note's crossfades and velocity
        float gainL = 0.0f, gainR = 0.0f, targetL = 0.0f, targetR = 0.0f;
        double level = 0.0, step = 0.0; // of the envelope, and its change per sample
        bool released = false, cut = false, decaying = false;
        VoiceShape shape;
        float lastL = 0.0f, lastR = 0.0f;
        bool active() const { return head.audio != nullptr; }
    };

    void showHeads()
    {
        size_t n = 0;
        if (sounding > 0)
            for (const auto& v : voices)
                if (v.active() && n < shownHeads.size())
                {
                    shownHeads[n].frame.store ((float) v.head.pos, std::memory_order_relaxed);
                    shownHeads[n++].zone.store (v.zone, std::memory_order_relaxed);
                }
        for (; n < shownHeads.size(); ++n)
            shownHeads[n].zone.store (0, std::memory_order_relaxed);
    }

    double firstFrame (const PlayZone& z) const { return playFrom (z.play, z.start, z.end, z.reverse, (double) controls.play); }
    double fractionIn (const PlayZone& z) const
    {
        const double length = std::max (1, z.end - 1 - z.start), at = firstFrame (z);
        return (z.reverse ? z.end - 1 - at : at - z.start) / length;
    }

    SliceNote sliceNote (const PlayZone& z, int note, float gainOfNote) const
    {
        SliceNote s;
        s.semis = (note - z.root) * (double) z.tracking + z.tune;
        s.from = fractionIn (z);
        s.gain = gainOfNote;
        if (z.loopEnd > z.loopStart)
        {
            const double length = std::max (1, z.end - z.start);
            s.loopFrom = (z.loopStart - z.start) / length;
            s.loopTo = (z.loopEnd - z.start) / length;
        }
        return s;
    }

    static void setTarget (Voice& v, const PlayZone& z)
    {
        const float g = z.audible ? z.gain * v.weight * 1.41421356f : 0.0f, angle = (z.pan + 1.0f) * 0.25f * 3.14159265f;
        v.targetL = g * std::cos (angle);
        v.targetR = g * std::sin (angle);
    }

    // Level, pan, mute and solo follow the editor while a note sounds. The rest is for the next note.
    void followEdits (Voice& v)
    {
        if (v.instrument != snapshot->instrument)
            return;
        const auto& zones = snapshot->zones;
        const auto z = std::lower_bound (zones.begin(), zones.end(), v.zone, [] (const PlayZone& a, Id id) { return a.id < id; });
        if (z != zones.end() && z->id == v.zone)
            setTarget (v, *z);
    }

    void start (Voice& v, const Resolved::Item& item, int note, int channel, int velocity, Ledger::Trigger trigger)
    {
        const auto& z = *item.zone;
        v = {};
        z.audio->pins.fetch_add (1, std::memory_order_relaxed); // the snapshot still owns it: see SnapshotChannel
        v.head = { z.audio, firstFrame (z), z.start, z.end, z.loopStart, z.loopEnd, z.reverse, false };
        v.trigger = trigger;
        v.zone = z.id;
        v.instrument = snapshot->instrument;
        v.channel = channel;
        v.pad = chops != nullptr && z.key.lo == z.key.hi ? chops->padOfNote (note) : -1;
        v.speed = z.audio->decoded->rate / rate * std::exp2 (((note - z.root) * (double) z.tracking + z.tune) / 12.0);
        v.weight = item.weight * velocityGain (controls.velocity, velocity);
        setTarget (v, z);
        v.gainL = v.targetL;
        v.gainR = v.targetR;
        v.step = 1.0 / samples (controls.attackMs);
        ++sounding;
    }

    double samples (float ms) const { return std::max (1.0, (double) ms * 0.001 * rate); }

    void startRelease (Voice& v, float ms, bool cut = false)
    {
        if (v.released && ! (cut && ! v.cut))
            return;
        v.released = true;
        v.cut = cut;
        v.shape.release();
        const double quick = -std::max (v.level, 1.0e-6) / samples (ms);
        v.step = v.step < 0.0 ? std::min (v.step, quick) : quick;
    }

    void release (Ledger::Trigger t)
    {
        for (auto& v : voices)
            if (v.active() && v.trigger == t)
                startRelease (v, controls.releaseMs);
    }

    template <typename Stop>
    void forChannel (int channel, Stop&& stop)
    {
        for (auto& v : voices)
            if (v.active() && (channel == 0 || v.channel == channel))
                stop (v);
        for (int c = 1; c <= 16; ++c)
            if (channel == 0 || channel == c)
                ledger.clearChannel (c - 1);
    }

    // The voice ends. The pin goes last: after that the audio can be freed at any time.
    void drop (Voice& v)
    {
        const auto* audio = v.head.audio;
        v.head.audio = nullptr;
        --sounding;
        bool others = false;
        for (const auto& o : voices)
            others = others || (o.active() && o.trigger == v.trigger);
        if (! others)
            ledger.silent (v.trigger);
        audio->pins.fetch_sub (1, std::memory_order_release);
    }

    // Whole notes only: the oldest released one, or else the oldest. What each voice was putting out
    // fades in a few milliseconds, all of them together, so no voice is needed for it.
    void steal()
    {
        const Voice* oldest = nullptr;
        for (const auto& v : voices)
            if (v.active() && (oldest == nullptr || std::pair (! v.released, v.trigger) < std::pair (! oldest->released, oldest->trigger)))
                oldest = &v;
        if (oldest == nullptr)
            return;
        const auto trigger = oldest->trigger;
        for (auto& v : voices)
            if (v.active() && v.trigger == trigger)
            {
                residualL += v.lastL;
                residualR += v.lastR;
                drop (v);
            }
        ++stolenNotes;
    }

    void renderChunk (float* left, float* right, int n)
    {
        const float glide = (float) (1.0 - std::exp (-n / (0.005 * rate)));
        const auto towards = [glide] (float from, float to) { return std::abs (to - from) < 1.0e-5f ? to : from + (to - from) * glide; };
        pitch = towards (pitch, controls.pitch);
        const double bend = std::exp2 (pitch / 12.0);
        const float gainTo = towards (gain, controls.gain), gainStep = (gainTo - gain) / (float) n;

        std::array<float, kEngineChunk> l {}, r {};
        if (sounding > 0)
            for (auto& v : voices)
                if (v.active())
                {
                    float *padL = nullptr, *padR = nullptr;
                    const bool toPad = v.pad >= 0 && chops != nullptr && chops->input (v.pad, padL, padR);
                    std::array<float, kEngineChunk> pl {}, pr {};
                    renderVoice (v, toPad ? pl.data() : l.data(), toPad ? pr.data() : r.data(), n, bend * v.shape.prepare (controls.shape, n, rate), towards (v.gainL, v.targetL), towards (v.gainR, v.targetR));
                    if (toPad)
                        for (int i = 0; i < n; ++i)
                        {
                            const float g = gain + gainStep * (float) (i + 1);
                            padL[padOffset + i] += pl[(size_t) i] * g;
                            padR[padOffset + i] += pr[(size_t) i] * g;
                        }
                }
        for (int i = 0; i < n; ++i)
        {
            l[(size_t) i] += residualL;
            r[(size_t) i] += residualR;
            residualL *= residualDecay;
            residualR *= residualDecay;
        }
        if (std::abs (residualL) + std::abs (residualR) < 1.0e-6f)
            residualL = residualR = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            gain += gainStep;
            left[i] += l[(size_t) i] * gain;
            right[i] += r[(size_t) i] * gain;
        }
        gain = gainTo;
    }

    void renderVoice (Voice& v, float* left, float* right, int n, double bend, float toL, float toR)
    {
        auto& head = v.head;
        const double speed = std::clamp (v.speed * bend, 1.0e-4, 1.0e5);
        const Reader reader (kernels, *head.audio, speed);
        const float stepL = (toL - v.gainL) / (float) n, stepR = (toR - v.gainR) / (float) n;
        // A sample that is cut off before it has died away ends in a short fade, not a click.
        const double fade = std::min (0.002 * rate, (head.end - head.start) / speed * 0.25);
        const bool ending = head.framesLeft() < (fade + n) * speed;
        const double sustain = controls.shape.amp.sustain, decay = sustain < 1.0 || v.level < 1.0 ? decayRate (controls.shape.amp.decayMs, rate) : 0.0;

        for (int i = 0; i < n; ++i)
        {
            if (head.finished())
                return drop (v);
            if (v.decaying && ! v.released)
            {
                v.level += (sustain - v.level) * decay;
                if (sustain <= 0.0 && v.level < 1.0e-4)
                    return drop (v);
            }
            else
                v.level += v.step;
            if (v.level >= 1.0)
            {
                v.level = 1.0;
                v.step = 0.0;
                v.decaying = true;
            }
            else if (v.released && v.level <= 0.0)
                return drop (v);

            float l, r;
            reader.read (head, l, r);
            v.shape.process (l, r);
            float e = (float) v.level;
            if (ending)
                e *= (float) std::min (1.0, head.framesLeft() / (fade * speed));
            v.gainL += stepL;
            v.gainR += stepR;
            left[i] += v.lastL = l * e * v.gainL;
            right[i] += v.lastR = r * e * v.gainR;
            head.advance (speed);
        }
        v.gainL = toL;
        v.gainR = toR;
    }

    const KernelBank& kernels;
    double rate = 48000.0;
    int limit = kMaxVoices;

    std::array<Voice, (size_t) kMaxVoices> voices;
    int sounding = 0;
    Ledger ledger;
    RoundRobin roundRobin;
    Ledger::Trigger lastTrigger = 0;

    const Snapshot* snapshot = nullptr; // only between begin() and end()
    uint64_t seenGen = 0;
    uint32_t seenInstrument = 0;
    Controls controls;
    Chops* chops = nullptr; // likewise
    int padOffset = 0;      // into its inputs
    float gain = 1.0f, pitch = 0.0f;
    float residualL = 0.0f, residualR = 0.0f, residualDecay = 0.0f;
    uint64_t stolenNotes = 0, rejectedNotes = 0, droppedZones = 0;
};
} // namespace chop::ms
