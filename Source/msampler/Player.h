#pragma once

#include <algorithm>
#include <utility>

#include "msampler/Dsp.h"
#include "msampler/Ledger.h"
#include "msampler/Resolver.h"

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
    void begin (SnapshotChannel& channel, const Controls& c)
    {
        controls = c;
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
        snapshot = nullptr;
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
        while (limit - sounding < r.count) // at most 8, and the limit is never below 32
            steal();
        for (int i = 0; i < r.count; ++i)
            for (auto& v : voices)
                if (! v.active())
                {
                    start (v, r.items[(size_t) i], note, channel, trigger);
                    break;
                }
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
    void render (float* left, float* right, int n)
    {
        while (n > 0)
        {
            const int len = std::min (n, kEngineChunk);
            renderChunk (left, right, len);
            left += len;
            right += len;
            n -= len;
        }
    }

    // How long it goes on once every key is up.
    double tailSeconds() const { return sounding > 0 ? controls.releaseMs / 1000.0 : 0.0; }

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
        double speed = 1.0; // frames per output sample, without the instrument's pitch
        float weight = 1.0f; // of the note's crossfades
        float gainL = 0.0f, gainR = 0.0f, targetL = 0.0f, targetR = 0.0f;
        double level = 0.0, step = 0.0; // of the envelope, and its change per sample
        bool released = false, cut = false;
        float lastL = 0.0f, lastR = 0.0f;
        bool active() const { return head.audio != nullptr; }
    };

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

    void start (Voice& v, const Resolved::Item& item, int note, int channel, Ledger::Trigger trigger)
    {
        const auto& z = *item.zone;
        v = {};
        z.audio->pins.fetch_add (1, std::memory_order_relaxed); // the snapshot still owns it: see SnapshotChannel
        v.head = { z.audio, (double) (z.reverse ? z.end - 1 : z.start), z.start, z.end, z.loopStart, z.loopEnd, z.reverse, false };
        v.trigger = trigger;
        v.zone = z.id;
        v.instrument = snapshot->instrument;
        v.channel = channel;
        v.speed = z.audio->decoded->rate / rate * std::exp2 (((note - z.root) * (double) z.tracking + z.tune) / 12.0);
        v.weight = item.weight;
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
                    renderVoice (v, l.data(), r.data(), n, bend, towards (v.gainL, v.targetL), towards (v.gainR, v.targetR));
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

        for (int i = 0; i < n; ++i)
        {
            if (head.finished())
                return drop (v);
            v.level += v.step;
            if (v.level >= 1.0)
            {
                v.level = 1.0;
                v.step = 0.0;
            }
            else if (v.released && v.level <= 0.0)
                return drop (v);

            float l, r;
            reader.read (head, l, r);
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
    float gain = 1.0f, pitch = 0.0f;
    float residualL = 0.0f, residualR = 0.0f, residualDecay = 0.0f;
    uint64_t stolenNotes = 0, rejectedNotes = 0, droppedZones = 0;
};
} // namespace chop::ms
