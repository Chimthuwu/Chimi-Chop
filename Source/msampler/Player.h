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
    float play = 0.0f;      // 0..1: how much further in notes start; read when a note starts
    float velocity = 0.0f;  // 0..1: how much harder hits are louder
    bool mono = false;      // a note cuts the ones before it
    bool live = false;      // select also changes the notes that sound
    float glideMs = 0.0f;   // from the pitch of the note before
    float bendRange = 2.0f; // semitones, of the pitch wheel
    Shape shape;            // its envelopes and filter
    // From the instrument's LFO and random, every few dozen samples:
    float cutoffSemis = 0.0f, pan = 0.0f;
    double bpm = 120.0;     // what synced ones follow
    bool randomPerNote = false; // each note takes its own value of the instrument's random, below
    Osc noteRandom;
    ShapeSpread spread;     // how far each note's envelopes differ
};

// What the chopper does for the multisampler: it plays the zones that are its slices, and zones on a
// pad's key go through that pad's effects. Audio thread.
struct Chops
{
    virtual ~Chops() = default;
    virtual int padOfNote (int note) const = 0; // or -1
    virtual bool padMix (int pad, PadMix&) const = 0; // false: no such pad
    virtual void choke (int group, uint64_t trigger) = 0; // its slices in the group, but those of this note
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
    // Within a block, as the instrument's LFO and random move them.
    void setControls (const Controls& c) { controls = c; }

    void begin (SnapshotChannel& channel, const Controls& c, Chops* chopper = nullptr)
    {
        controls = c;
        chops = chopper;
        const bool selectMoved = controls.live && controls.select != std::exchange (seenSelect, controls.select);
        bool edited = false;
        snapshot = channel.begin();
        if (snapshot != nullptr && snapshot->gen != seenGen)
        {
            seenGen = snapshot->gen;
            if (snapshot->instrument != seenInstrument)
                roundRobin.clear();
            seenInstrument = snapshot->instrument;
            roundRobin.follow (*snapshot);
            edited = true;
        }
        if (sounding > 0 && (edited || selectMoved))
            followEdits();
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
        const auto r = resolve (*snapshot, note, velocity, controls.select, roundRobin, controls.live);
        droppedZones += (uint64_t) r.dropped;
        if (r.count == 0)
            return ledger.silent (trigger);
        // Glides come from the note before. Those of a chord, played together, all come from the same.
        if (lastNote < 0 || (double) (clock - lastNoteAt) > 0.03 * rate)
        {
            glideFrom = lastNote;
            lastNoteAt = clock;
        }
        lastNote = note;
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
            // A pad in a choke group silences the others in it, the chopper's slices too.
            PadMix mix;
            if (const int pad = padOf (z, note); pad >= 0 && chops != nullptr && chops->padMix (pad, mix) && mix.choke != 0)
            {
                for (auto& v : voices)
                    if (v.active() && v.choke == mix.choke && v.trigger != trigger)
                        startRelease (v, 4.0f, true);
                chops->choke (mix.choke, trigger);
            }
            if (z.chop >= 0 && chops != nullptr
                && chops->play (z.chop, note, channel, sliceNote (r.items[(size_t) i], note, velocity, trigger)))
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

    // The editor auditioning one zone on its own: exactly that zone sounds (whatever layering,
    // round robin or Select would pick for its root note), at its own pitch and settings, until
    // stopAudition() or the next audition. It stands outside the ledger (trigger 0, which no
    // note-off can match), on no channel, not live for Select and without glide from the last
    // played note; steals and all-notes-off still apply to it like any voice. Mutes and solos do
    // not silence a preview: hearing the zone is the point.
    void noteOnZone (Id zoneId, int velocity)
    {
        stopAudition();
        if (snapshot == nullptr || zoneId == 0)
            return;
        const PlayZone* found = nullptr;
        for (const auto& z : snapshot->zones)
            if (z.id == zoneId)
            {
                found = &z;
                break;
            }
        if (found == nullptr || found->audio == nullptr)
            return;
        const int savedGlideFrom = glideFrom;
        glideFrom = -1; // a preview sounds at its own pitch, not gliding from the last played note
        while (limit - sounding < 1)
            steal();
        for (int i = 0; i < (int) voices.size(); ++i)
        {
            auto& v = voices[(size_t) i];
            if (v.active())
                continue;
            Resolved::Item item;
            item.zone = found;
            item.weight = 1.0f;
            item.base = 1.0f;
            start (v, item, found->root, 16, std::min (127, std::max (1, velocity)), 0);
            v.audition = true;
            v.live = false;
            setTarget (v, *found); // start() already set the targets inaudibly if the zone is muted
            v.gainL = v.targetL;
            v.gainR = v.targetR;
            auditionVoice = i;
            break;
        }
        glideFrom = savedGlideFrom;
    }

    // Unlike release() (MIDI note-offs, which never truncate a one-shot), stopping a preview
    // always fades its voice out, one-shot or not: the user asked for silence, now.
    void stopAudition()
    {
        if (auditionVoice >= 0 && auditionVoice < (int) voices.size())
        {
            auto& v = voices[(size_t) auditionVoice];
            if (v.active() && v.audition)
                startRelease (v, shapeOf (v).amp.releaseMs);
        }
        auditionVoice = -1;
    }

    void setPedal (int channel, bool down)
    {
        if (channel >= 1 && channel <= 16)
            ledger.setPedal (channel - 1, down, [this] (Ledger::Trigger t) { release (t); });
    }

    // -1 to 1
    void setBend (int channel, float value)
    {
        if (channel >= 1 && channel <= 16)
            bends[(size_t) channel] = std::clamp (value, -1.0f, 1.0f);
    }

    // Channel 0 is every channel. These let go of notes the pedal holds, too.
    void allNotesOff (int channel = 0)
    {
        forChannel (channel, [this] (Voice& v) { startRelease (v, shapeOf (v).amp.releaseMs); });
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
        clock += (uint64_t) std::max (0, n);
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

    // Instead of render() while it is idle: time goes on for the notes others play.
    void skip (int n) { clock += (uint64_t) std::max (0, n); }

    // How long it goes on once every key is up.
    double tailSeconds() const
    {
        double t = sounding > 0 ? controls.shape.amp.releaseMs / 1000.0 : 0.0;
        for (const auto& v : voices)
            if (v.active() && v.oneShot && ! v.released)
                t = std::max (t, std::min (30.0, v.head.framesLeft() / (std::max (1.0e-4, v.speed) * rate)));
        return t;
    }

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
        bool oneShot = false, live = false, audition = false;
        VoiceMods mods; // its pad's LFO and random
        // For Select when it is live:
        SelectRange select;
        float base = 1.0f, now = 1.0f, hit = 1.0f; // the other fades, with Select's, and of the velocity
        int mapping = -1;
        PadMix mix; // of its pad
        int choke = 0;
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

    int padOf (const PlayZone& z, int note) const
    {
        if (chops == nullptr)
            return -1;
        return z.pad >= 0 ? z.pad : chops->padOfNote (z.key.lo == z.key.hi ? note : z.root); // a wide one: the pad on its root
    }

    float glideTo (const PlayZone& z, int note) const { return controls.glideMs > 0.0f && glideFrom >= 0 ? (float) (glideFrom - note) * z.tracking : 0.0f; }

    SliceNote sliceNote (const Resolved::Item& item, int note, int velocity, Ledger::Trigger trigger) const
    {
        const auto& z = *item.zone;
        SliceNote s;
        s.trigger = trigger;
        s.live = controls.live;
        s.select = z.select;
        s.glide = glideTo (z, note);
        s.glideMs = controls.glideMs;
        s.pingPong = z.pingPong;
        s.loopFade = z.loopFade;
        s.semis = (note - z.root) * (double) z.tracking + z.tune;
        s.from = fractionIn (z);
        s.gain = (s.live ? item.base : item.weight) * velocityGain (controls.velocity, velocity);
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
        const float g = (v.audition || z.audible) ? z.gain * v.weight * v.mix.gain * 1.41421356f : 0.0f;
        const float angle = (std::clamp (z.pan + v.mix.pan, -1.0f, 1.0f) + 1.0f) * 0.25f * 3.14159265f;
        v.targetL = g * std::cos (angle);
        v.targetR = g * std::sin (angle);
    }

    // Level, pan, mute and solo follow the editor while a note sounds. The rest is for the next note.
    // So does the level Select gives, when it is live.
    void followEdits()
    {
        if (snapshot == nullptr)
            return;
        const auto& zones = snapshot->zones;
        const auto zoneOf = [&] (const Voice& v) -> const PlayZone* {
            if (! v.active() || v.instrument != snapshot->instrument)
                return nullptr;
            const auto z = std::lower_bound (zones.begin(), zones.end(), v.zone, [] (const PlayZone& a, Id id) { return a.id < id; });
            return z != zones.end() && z->id == v.zone ? &*z : nullptr;
        };
        if (controls.live)
        {
            for (auto& v : voices)
                if (v.active() && v.live)
                {
                    if (const auto* z = zoneOf (v))
                        v.select = z->select;
                    v.now = v.base * fadeWeight (v.select, controls.select);
                }
            for (auto& v : voices)
                if (v.active() && v.live)
                {
                    float total = 0.0f; // as resolve() does
                    for (const auto& o : voices)
                        if (v.mapping >= 0 && o.active() && o.live && o.trigger == v.trigger && o.mapping == v.mapping)
                            total += o.now;
                    v.weight = v.now / std::max (1.0f, total) * v.hit;
                }
        }
        for (auto& v : voices)
            if (const auto* z = zoneOf (v))
                setTarget (v, *z);
    }

    void start (Voice& v, const Resolved::Item& item, int note, int channel, int velocity, Ledger::Trigger trigger)
    {
        const auto& z = *item.zone;
        v = {};
        v.mods.restart ((uint32_t) ++modSeed);
        z.audio->pins.fetch_add (1, std::memory_order_relaxed); // the snapshot still owns it: see SnapshotChannel
        v.head = { z.audio, firstFrame (z), z.start, z.end, z.loopStart, z.loopEnd, z.reverse };
        v.oneShot = z.oneShot;
        if (v.oneShot)
            v.head.loopStart = v.head.loopEnd = 0;
        else if (v.head.loops())
        {
            v.head.pingPong = z.pingPong;
            if (z.loopFade > 0.0f && ! z.pingPong)
            {
                const auto f = loopFade (z.reverse ? z.end - z.loopEnd : z.loopStart - z.start, z.loopEnd - z.loopStart, (double) z.loopFade);
                v.head.fade = f.frames;
                if (z.reverse)
                    v.head.loopEnd -= (int) f.shorten;
                else
                    v.head.loopStart += (int) f.shorten;
            }
        }
        v.trigger = trigger;
        v.zone = z.id;
        v.instrument = snapshot->instrument;
        v.channel = channel;
        v.pad = padOf (z, note);
        if (v.pad < 0 || ! chops->padMix (v.pad, v.mix))
            v.mix = {};
        v.choke = v.mix.choke;
        v.shape.setPadFilter (v.mix.filter, rate);
        v.speed = z.audio->decoded->rate / rate * std::exp2 (((note - z.root) * (double) z.tracking + z.tune) / 12.0) * v.mix.speed;
        v.hit = velocityGain (controls.velocity, velocity);
        v.weight = item.weight * v.hit;
        v.live = controls.live;
        v.select = z.select;
        v.base = item.base;
        v.mapping = z.mapping;
        v.shape.startGlide (glideTo (z, note), controls.glideMs);
        setTarget (v, z);
        v.gainL = v.targetL;
        v.gainR = v.targetR;
        v.step = 1.0 / samples (shapeOf (v).amp.attackMs);
        ++sounding;
    }

    double samples (float ms) const { return std::max (1.0, (double) ms * 0.001 * rate); }
    // Its pad's own envelopes, or the instrument's.
    // With this note's own spread, if there is one.
    Shape shapeOf (const Voice& v) const
    {
        const auto& base = v.mix.ownShape ? v.mix.shape : controls.shape;
        return controls.spread.used() ? controls.spread.apply (base, v.mods.draws) : base;
    }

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
            if (v.active() && v.trigger == t && ! v.oneShot)
                startRelease (v, shapeOf (v).amp.releaseMs);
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
                    auto m = v.mods.next (v.mix.mods.used() ? &v.mix.mods : nullptr, controls.randomPerNote ? &controls.noteRandom : nullptr, n, rate, controls.bpm);
                    m.cutoffSemis += controls.cutoffSemis;
                    m.pan += controls.pan;
                    const auto vs = shapeOf (v);
                    const double speed = v.shape.prepare (vs, n, rate, (double) (bends[(size_t) v.channel] * controls.bendRange + m.pitchSemis), (double) m.cutoffSemis);
                    renderVoice (v, toPad ? pl.data() : l.data(), toPad ? pr.data() : r.data(), n, bend * speed,
                                 towards (v.gainL, v.targetL * m.gain * m.left()), towards (v.gainR, v.targetR * m.gain * m.right()));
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
        const auto& vs = shapeOf (v);
        const double sustain = vs.amp.sustain, decay = sustain < 1.0 || v.level < 1.0 ? decayRate (vs.amp.decayMs, rate) : 0.0;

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
    int auditionVoice = -1; // the preview voice's place, or -1: checked against its flag before use
    int sounding = 0;
    Ledger ledger;
    RoundRobin roundRobin;
    Ledger::Trigger lastTrigger = 0;
    std::array<float, 17> bends {}; // by channel
    uint64_t clock = 0, lastNoteAt = 0; // samples
    int lastNote = -1, glideFrom = -1;
    float seenSelect = -1.0f;

    const Snapshot* snapshot = nullptr; // only between begin() and end()
    uint64_t seenGen = 0;
    uint32_t seenInstrument = 0;
    Controls controls;
    Chops* chops = nullptr; // likewise
    uint32_t modSeed = 0; // each voice's random starts somewhere else
    int padOffset = 0;      // into its inputs
    float gain = 1.0f, pitch = 0.0f;
    float residualL = 0.0f, residualR = 0.0f, residualDecay = 0.0f;
    uint64_t stolenNotes = 0, rejectedNotes = 0, droppedZones = 0;
};
} // namespace chop::ms
