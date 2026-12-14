#pragma once

// Playback engine: pads, voices, stems mixing and the DJ filter. Framework-free so it can be
// tested without a host. Audio data is prepared off the audio thread (see Renderer.h) and handed
// over through Published<T> snapshots, so nothing here allocates or locks while playing.

#include "msampler/Shape.h"
#include "Ott.h"
#include "PadFx.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace chop
{
constexpr int kNumPads = 64;
constexpr int kPadsPerBank = 16;
constexpr int kNumBanks = kNumPads / kPadsPerBank;
constexpr int kMaxVoices = 16;
constexpr int kMaxStems = 6;
constexpr int kKeysRange = 12;     // Keys mode renders -12..+12 semitones with time kept
constexpr int kFirstPadNote = 36;  // C1 plays pad 1, the MPC / drum-rack convention
constexpr int kKeysRootNote = 60;  // C3 plays the selected pad at its own pitch
constexpr double kMaxKeysSliceSec = 12.0;

struct Stereo
{
    std::vector<float> l, r;
    int size() const { return (int) l.size(); }
    void resize (int n)
    {
        const auto count = (size_t) std::max (0, n); // a negative count must not wrap to a huge size_t
        l.assign (count, 0.0f);
        r.assign (count, 0.0f);
    }
};
using StereoPtr = std::shared_ptr<const Stereo>;

enum class PadMode : int { Trigger = 0, Gate, Loop };

struct Pad
{
    double cue = -1.0;      // seconds into the source; negative = empty pad
    int track = -1;         // whose source: a track id; -1 while empty (it takes the track on screen)
    double end = -1.0;      // seconds; negative = runs to the next cue
    float gainDb = 0.0f;
    float pan = 0.0f;       // -1..1
    static constexpr float maxKeyShift = 24.0f;
    float keyShift = 0.0f;  // per-pad key in semitones, time kept (rendered with HQ Stretch)
    static constexpr double minSpeed = 0.25, maxSpeed = 4.0;
    float stretch = 0.0f;   // per-pad length change in percent (-75 .. +300)
    bool repitch = false; // vary the playback rate instead of stretching the slice
    float filter = 0.0f;    // per-pad filter: -1 low-pass .. 0 off .. +1 high-pass
    bool ownEnv = false;    // its own amp, filter and pitch envelopes; otherwise the instrument's
    ms::Shape env;          // those, while ownEnv
    ms::Mods mods;          // its own LFO and random, on top of the instrument's
    PadMode mode = PadMode::Gate; // pads play while held (and fade on release) unless set otherwise
    bool reverse = false;
    int choke = 0;          // 0 = none, otherwise pads in the same group cut each other
    uint32_t stemMask = 0xffffffffu;
    bool favorite = false;  // locked: auto-chop leaves this pad alone
    PadFx fx;               // the pad's own EQ, effects and output bus

    bool hasCue() const { return cue >= 0.0; }
    double lengthFactor() const { return 1.0 + (double) stretch * 0.01; }
    double speed() const { return 1.0 / lengthFactor(); }
    static float stretchForSpeed (double speed)
    {
        return (float) (100.0 * (1.0 / std::clamp (speed, minSpeed, maxSpeed) - 1.0));
    }

    float renderStretch() const { return repitch ? 0.0f : stretch; }
    bool needsRender() const { return std::abs (keyShift) > 1e-3f || std::abs (renderStretch()) > 1e-3f; }
};

// A snapshot handed from worker / message threads to the audio thread. Every snapshot gets a
// generation number; the audio thread reports the oldest one it still reads, and older ones are
// freed by collect() on a non-audio thread.
template <typename T>
class Published
{
public:
    void publish (std::unique_ptr<T> item)
    {
        std::lock_guard<std::mutex> lock (mutex);
        item->gen = ++lastGen;
        current.store (item.get(), std::memory_order_release);
        items.push_back (std::move (item));
    }

    T* get() const { return current.load (std::memory_order_acquire); }

    // Audio thread, once per block: nothing older than this is read any more.
    void setOldestInUse (uint64_t gen) { oldestInUse.store (gen, std::memory_order_release); }

    void collect()
    {
        std::lock_guard<std::mutex> lock (mutex);
        const auto oldest = oldestInUse.load (std::memory_order_acquire);
        const auto* cur = current.load (std::memory_order_acquire);
        items.erase (std::remove_if (items.begin(), items.end(),
                                     [&] (const std::unique_ptr<T>& p) { return p.get() != cur && p->gen < oldest; }),
                     items.end());
    }

    void clear()
    {
        std::lock_guard<std::mutex> lock (mutex);
        current.store (nullptr, std::memory_order_release);
        items.clear();
        oldestInUse.store (0);
    }

    size_t count() const { std::lock_guard<std::mutex> lock (mutex); return items.size(); }

private:
    mutable std::mutex mutex;
    std::vector<std::unique_ptr<T>> items;
    std::atomic<T*> current { nullptr };
    std::atomic<uint64_t> oldestInUse { 0 };
    uint64_t lastGen = 0;
};

// The source with HQ Stretch applied, at the host sample rate.
struct Rendered
{
    uint64_t gen = 0;
    uint64_t sourceId = 0;
    double sampleRate = 48000.0;
    double positionsPerSecond = 48000.0; // buffer samples per second of the ORIGINAL source
    double rate = 1.0;                   // playback increment (1 when stretched, speed when tape)
    double speed = 1.0;
    float semis = 0.0f;
    bool stretched = false;
    bool draft = false;                  // fast chunked render; the full-quality one follows
    StereoPtr full;
    std::vector<StereoPtr> stems;

    int length() const { return full ? full->size() : 0; }
};

// Keys mode: one pad's slice rendered at every semitone with its length kept.
struct KeysRender
{
    uint64_t gen = 0;
    uint64_t renderedGen = 0;
    int pad = -1;
    uint32_t mask = 0;
    double startPos = 0.0, endPos = 0.0; // in Rendered positions, for the playhead
    std::array<StereoPtr, 2 * kKeysRange + 1> notes {};
    float keyShift = 0.0f, stretch = 0.0f;
};

// Pads with their own key shift or time stretch, rendered from the source with HQ Stretch.
struct PadRender
{
    StereoPtr buf;              // the slice, stems mixed by the pad's mask, start to end
    uint64_t renderedGen = 0;   // the main render it belongs to
    double cue = -1.0, end = -1.0;
    float keyShift = 0.0f, stretch = 0.0f;
    uint32_t mask = 0;
    double startPos = 0.0, endPos = 0.0; // in Rendered positions, for the playhead
    // A pad of a track that isn't on screen: rendered from its own track at its own tempo, not from
    // the main render. key: what it was made from (source, tempo, key, stems), rate: the voice's increment.
    bool own = false;
    uint64_t key = 0;
    double rate = 1.0;

    bool matches (const Pad& p, double endSec, uint64_t gen) const
    {
        return buf != nullptr && ! own && renderedGen == gen && std::abs (cue - p.cue) < 1e-9 && std::abs (end - endSec) < 1e-9
               && std::abs (keyShift - p.keyShift) < 1e-4f && std::abs (stretch - p.renderStretch()) < 1e-4f && mask == p.stemMask;
    }
};

inline bool ownRenderMatches (const PadRender& r, const Pad& p, double endSec, uint64_t key)
{
    return r.buf != nullptr && r.own && r.key == key && key != 0 && std::abs (r.cue - p.cue) < 1e-9 && std::abs (r.end - endSec) < 1e-9
           && std::abs (r.keyShift - p.keyShift) < 1e-4f && std::abs (r.stretch - p.renderStretch()) < 1e-4f && r.mask == p.stemMask;
}

struct PadRenders
{
    uint64_t gen = 0;
    std::array<PadRender, kNumPads> pads {};
};

struct PadTable
{
    PadTable() { noteToPad.fill (-1); }

    uint64_t gen = 0;
    std::array<Pad, kNumPads> pads {};
    std::array<double, kNumPads> endSec {}; // resolved end of each pad's slice
    std::array<int, kNumPads> note {};      // the MIDI note each pad listens to
    std::array<int8_t, 128> noteToPad {};   // and the reverse, -1 when unused
    bool hasNoteMap = false;                // false for tables built by hand (tests): C1 + pad
    // Tracks: the one on screen plays from the main render, when that is of its source; the others
    // only from their own pad renders, made with renderKey.
    int activeTrack = -1;                   // -1: tables built by hand, every pad is the main render's
    uint64_t activeSource = 0;
    std::array<uint64_t, kNumPads> renderKey {};
};

// Resolves each pad's end: its own end, else the next cue in time, else the end of the file.
// Each track's pads among themselves; lengthOf (track) gives each one's length.
template <typename LengthOf>
inline void resolveEnds (PadTable& t, LengthOf&& lengthOf)
{
    for (int i = 0; i < kNumPads; ++i)
    {
        const auto& p = t.pads[(size_t) i];
        std::vector<double> cues;
        for (const auto& q : t.pads)
            if (q.hasCue() && q.track == p.track)
                cues.push_back (q.cue);
        std::sort (cues.begin(), cues.end());
        const double lengthSec = lengthOf (p.track);
        double e = lengthSec;
        if (p.end > p.cue && p.hasCue())
            e = std::min (p.end, lengthSec);
        else if (p.hasCue())
        {
            auto it = std::upper_bound (cues.begin(), cues.end(), p.cue + 1e-6);
            if (it != cues.end())
                e = *it;
        }
        t.endSec[(size_t) i] = e;
    }
}
inline void resolveEnds (PadTable& t, double lengthSec)
{
    resolveEnds (t, [lengthSec] (int) { return lengthSec; });
}

struct Globals
{
    float gain = 1.0f;
    float filter = 0.0f;      // -1 low-pass .. 0 off .. +1 high-pass
    float velocity = 0.5f;    // velocity sensitivity 0..1
    ms::Shape shape;          // the envelopes and filter every voice goes through (for renders away from the audio thread)
    float ott = 0.0f;         // OTT-style multiband compression amount 0..1 (0 = off)
    bool mono = true;         // one pad at a time
    bool keysMode = false;
    int keysPad = 0;
    int numStems = 0;
    std::array<float, kMaxStems> stemGain { 1, 1, 1, 1, 1, 1 };
};

struct Context
{
    const Rendered* rendered = nullptr;
    const PadTable* pads = nullptr;
    const KeysRender* keys = nullptr;
    const PadRenders* padRenders = nullptr;
    Globals g;
};

namespace detail
{
inline float hermite (const float* d, int n, double pos)
{
    const int i = (int) std::floor (pos);
    const float f = (float) (pos - i);
    auto at = [&] (int k) { return (k >= 0 && k < n) ? d[k] : 0.0f; };
    const float y0 = at (i - 1), y1 = at (i), y2 = at (i + 1), y3 = at (i + 2);
    const float c1 = 0.5f * (y2 - y0);
    const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
    const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
    return ((c3 * f + c2) * f + c1) * f + y1;
}

// Zero-delay-feedback state-variable filter, one per channel.
struct Svf
{
    float ic1 = 0, ic2 = 0;
    void reset() { ic1 = ic2 = 0; }
    // returns {low, high}
    inline void tick (float x, float g, float k, float& low, float& high)
    {
        const float a1 = 1.0f / (1.0f + g * (g + k));
        const float a2 = g * a1, a3 = g * a2;
        const float v3 = x - ic2;
        const float v1 = a1 * ic1 + a2 * v3;
        const float v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2.0f * v1 - ic1;
        ic2 = 2.0f * v2 - ic2;
        low = v2;
        high = x - k * v1 - v2;
    }
};
} // namespace detail

class Sampler
{
public:
    struct VoiceView
    {
        std::atomic<int> pad { -1 };
        std::atomic<float> sourceSec { 0.0f };
        std::atomic<float> level { 0.0f };
    };

    void prepare (double sampleRate)
    {
        sr = sampleRate;
        for (auto& v : voices)
            v = Voice {};
        preview = Voice {};
        previewView.on.store (false);
        followVoice.store (-1);
        resetFilter();
        clock = 0;
        // Per-pad strips: every delay line is sized here, never on the audio thread.
        for (auto& strip : strips)
            strip.prepare (sampleRate);
        for (auto& o : ott)
            o.prepare (sampleRate);
        padL.assign ((size_t) kNumPads * kChunk, 0.0f);
        padR.assign ((size_t) kNumPads * kChunk, 0.0f);
        stripAwake.fill (false);
        quietSamples.fill (0);
    }

    // Audio thread: start the global filter over (after non-finite output).
    void resetFilter()
    {
        for (auto& bus : filt)
            for (auto& f : bus)
                f.reset();
        filterSmoothed.fill (0.0f);
    }

    void noteOn (int note, float velocity, const Context& c, int channel = 1, int padOverride = -1, const ms::SliceNote* slice = nullptr)
    {
        if (c.rendered == nullptr || c.pads == nullptr || c.rendered->length() == 0)
            return;

        int pad = -1;
        float keysSemis = 0.0f;
        if (c.g.keysMode)
        {
            pad = c.g.keysPad;
            keysSemis = (float) (note - kKeysRootNote);
        }
        else
        {
            pad = note >= 0 && note < 128 ? (int) c.pads->noteToPad[(size_t) note] : -1;
            if (! c.pads->hasNoteMap && note >= kFirstPadNote && note < kFirstPadNote + kNumPads)
                pad = note - kFirstPadNote;
        }
        if (padOverride >= 0)
            pad = padOverride;
        if (pad < 0 || pad >= kNumPads)
            return;
        const auto& p = c.pads->pads[(size_t) pad];
        if (! p.hasCue())
            return;
        // A pad of the track on screen plays from the main render once that is of its track; any other
        // (or one caught by a switch) plays from its own render, or not at all: never another track's audio.
        const bool onMain = c.pads->activeTrack < 0 || (p.track == c.pads->activeTrack && c.rendered->sourceId == c.pads->activeSource);
        const PadRender* own = nullptr;
        if (! onMain)
        {
            if (c.padRenders != nullptr && ownRenderMatches (c.padRenders->pads[(size_t) pad], p, c.pads->endSec[(size_t) pad], c.pads->renderKey[(size_t) pad]))
                own = &c.padRenders->pads[(size_t) pad];
            else
                return;
        }

        // Cut what this hit replaces: everything in mono, the same pad, or the same choke group.
        for (auto& v : voices)
        {
            if (! v.active)
                continue;
            // For the multisampler a slice is played like any sample: several keys at once.
            const bool samePad = v.pad == pad && ! c.g.keysMode && (slice == nullptr || (v.note == note && v.channel == channel));
            if (slice != nullptr && slice->trigger != 0 && v.trigger == slice->trigger)
                continue; // layers of one note
            const bool group = p.choke != 0 && v.choke == p.choke;
            const bool sameKey = c.g.keysMode && v.note == note && v.channel == channel;
            if ((c.g.mono && slice == nullptr) || samePad || group || sameKey)
                v.fastRelease (sr);
        }
        // In mono a pad also takes over from the transport, so the song never plays twice.
        if (c.g.mono && slice == nullptr)
            stopPreview();

        auto& v = freeVoice();
        // With the transport stopped, the playhead follows the latest pad hit (one playhead): of the track on screen.
        if (! isPreviewing() && onMain)
            followVoice.store ((int) (&v - voices.data()), std::memory_order_relaxed);
        const auto& r = *c.rendered;
        v = Voice {};
        v.active = true;
        v.note = note;
        v.channel = channel;
        v.pad = pad;
        v.choke = p.choke;
        v.mode = p.mode;
        v.reverse = p.reverse;
        v.age = ++clock;
        v.rendered = &r;
        v.renderedGen = r.gen;

        const double start = p.cue * r.positionsPerSecond;
        const double end = std::max (start + 1.0, c.pads->endSec[(size_t) pad] * r.positionsPerSecond);
        v.startPos = start;
        v.endPos = std::min (end, (double) r.length());
        v.inc = r.rate;
        if (own != nullptr)
        {
            useBuffer (v, own->buf.get(), v.startPos, std::max (v.startPos + 1.0, end));
            v.padRenders = c.padRenders;
            v.padRendersGen = c.padRenders->gen;
            v.inc = own->rate;
            if (c.g.keysMode)
                v.inc *= std::pow (2.0, keysSemis / 12.0);
        }

        // A pad with its own key shift / stretch plays its own render when it's ready, and
        // falls back to tape-style pitch until then.
        if (own == nullptr && ! c.g.keysMode && p.needsRender())
        {
            const auto* pr = c.padRenders != nullptr ? &c.padRenders->pads[(size_t) pad] : nullptr;
            if (pr != nullptr && pr->matches (p, c.pads->endSec[(size_t) pad], r.gen))
            {
                useBuffer (v, pr->buf.get(), pr->startPos, pr->endPos);
                v.padRenders = c.padRenders;
                v.padRendersGen = c.padRenders->gen;
                v.inc = r.stretched ? 1.0 : r.rate;
            }
            else
            {
                v.inc *= std::pow (2.0, p.keyShift / 12.0);
            }
        }

        // Keys mode: use the time-kept render of this semitone when it is ready.
        if (own == nullptr && c.g.keysMode)
        {
            const int idx = (int) std::lround (keysSemis) + kKeysRange;
            const auto* k = c.keys;
            const bool ready = k != nullptr && k->pad == pad && k->renderedGen == r.gen && idx >= 0
                               && idx < (int) k->notes.size() && k->notes[(size_t) idx] != nullptr
                               && k->keyShift == p.keyShift && k->stretch == p.renderStretch();
            if (ready)
            {
                v.keys = k;
                v.keysGen = k->gen;
                useBuffer (v, k->notes[(size_t) idx].get(), k->startPos, k->endPos);
                // Keys buffers are already stretched; in tape mode they carry no tempo change.
                v.inc = r.stretched ? 1.0 : r.rate;
            }
            else
            {
                v.inc *= std::pow (2.0, (keysSemis + p.keyShift) / 12.0); // until the render lands
            }
        }

        if (p.repitch)
            v.inc *= p.speed();
        if (slice != nullptr && slice->semis != 0.0)
            v.inc *= std::pow (2.0, slice->semis / 12.0);
        v.pos = v.reverse ? std::max (v.startPos, v.endPos - 1.0) : v.startPos;
        v.loopFrom = v.startPos;
        v.loopTo = v.endPos;
        if (slice != nullptr)
        {
            if (slice->from > 0.0) // part of the way in
                v.pos += ((v.reverse ? v.startPos : std::max (v.startPos, v.endPos - 1.0)) - v.pos) * std::min (slice->from, 1.0);
            const double length = v.endPos - v.startPos, a = std::clamp (slice->loopFrom, 0.0, 1.0), b = std::clamp (slice->loopTo, 0.0, 1.0);
            if ((b - a) * length >= 32.0)
            {
                v.loopFrom = v.startPos + a * length;
                v.loopTo = v.startPos + b * length;
            }
            v.pingPong = slice->pingPong;
            if (slice->loopFade > 0.0f && ! v.pingPong)
            {
                const auto f = ms::loopFade (v.reverse ? v.endPos - v.loopTo : v.loopFrom - v.startPos, v.loopTo - v.loopFrom, (double) slice->loopFade);
                v.loopFade = f.frames;
                (v.reverse ? v.loopTo : v.loopFrom) += v.reverse ? -f.shorten : f.shorten;
            }
            v.trigger = slice->trigger;
            v.live = slice->live;
            v.select = slice->select;
            v.selectGain = v.live ? ms::fadeWeight (v.select, select) : 1.0f;
            v.shape.startGlide (slice->glide, slice->glideMs);
        }
        if (v.reverse)
            v.inc = -v.inc;

        const float velGain = slice != nullptr ? slice->gain : 1.0f - c.g.velocity * (1.0f - velocity);
        const float g = std::pow (10.0f, p.gainDb / 20.0f) * velGain;
        const float pan = std::clamp (p.pan, -1.0f, 1.0f);
        v.gainL = g * std::cos ((pan + 1.0f) * 0.25f * 3.14159265f) * 1.41421356f;
        v.gainR = g * std::sin ((pan + 1.0f) * 0.25f * 3.14159265f) * 1.41421356f;
        // Every voice goes through envelopes: its pad's own, or the instrument's.
        v.shaped = true;
        v.mods.restart ((uint32_t) ++modSeed);
        const auto& base = p.ownEnv ? p.env : shape;
        const auto s = spread.used() ? spread.apply (base, v.mods.draws) : base;
        v.attackStep = 1.0f / std::max (1.0f, s.amp.attackMs * 0.001f * (float) sr);
        v.releaseSamples = std::max (1.0f, s.amp.releaseMs * 0.001f * (float) sr);
        v.stemMask = p.stemMask;
        v.filter = std::clamp (p.filter, -1.0f, 1.0f);
    }

    // PLAY: the whole track from a position. Pads still ringing are cut first, otherwise a
    // slice that runs to the end of the song plays on top of it.
    void startTransport (double sourceSec, const Context& c)
    {
        allNotesOff();
        startPreview (sourceSec, c);
    }

    // STOP: silence everything, pads included.
    void stopTransport()
    {
        allNotesOff();
        stopPreview();
    }

    // The whole track, played from a position (the transport above the waveform). In poly mode
    // pads can play over it; in mono a pad hit stops it.
    void startPreview (double sourceSec, const Context& c)
    {
        if (c.rendered == nullptr || c.rendered->length() == 0)
            return;
        const auto& r = *c.rendered;
        preview = Voice {};
        preview.active = true;
        preview.rendered = &r;
        preview.renderedGen = r.gen;
        preview.startPos = 0.0;
        preview.endPos = (double) r.length();
        preview.pos = std::clamp (sourceSec * r.positionsPerSecond, 0.0, preview.endPos - 1.0);
        preview.inc = r.rate;
        preview.attackStep = 1.0f / (float) (0.003 * sr);
        preview.releaseSamples = (float) (0.01 * sr);
        previewView.on.store (true);
    }

    void stopPreview()
    {
        if (preview.active)
            preview.fastRelease (sr);
    }

    bool isPreviewing() const { return preview.active && ! preview.released; }
    double previewSourceSec() const
    {
        return preview.rendered != nullptr ? preview.pos / preview.rendered->positionsPerSecond : 0.0;
    }

    // Note identity is channel + number: two channels playing the same note must not release each
    // other's voices.
    void noteOff (int note, int channel = 1)
    {
        for (auto& v : voices)
            if (v.active && v.note == note && v.channel == channel && ! v.released && v.mode != PadMode::Trigger)
            {
                if (pedalDown)
                    v.pedalHeld = true; // released when the pedal comes up
                else
                    v.release();
            }
    }

    void setSustain (bool down)
    {
        if (pedalDown == down)
            return;
        pedalDown = down;
        if (! pedalDown)
            for (auto& v : voices)
                if (v.active && v.pedalHeld && ! v.released)
                {
                    v.pedalHeld = false;
                    v.release();
                }
    }

    // channel 0 means every channel (the transport's own all-notes-off).
    void allNotesOff (int channel = 0)
    {
        if (channel == 0)
            pedalDown = false;
        for (auto& v : voices)
            if (v.active && (channel == 0 || v.channel == channel))
            {
                v.pedalHeld = false;
                v.fastRelease (sr);
            }
    }

    // The pitch wheel of a channel, -1 to 1. Every pad voice follows it.
    void setBend (int channel, float value)
    {
        if (channel >= 1 && channel <= 16)
            bends[(size_t) channel] = std::clamp (value, -1.0f, 1.0f);
    }

    // A choke group hit through the multisampler: its slices in the group, except those of that note.
    void chokeSlices (int group, uint64_t trigger)
    {
        for (auto& v : voices)
            if (v.active && v.shaped && v.trigger != trigger && v.pad >= 0 && v.choke == group)
                v.fastRelease (sr);
    }

    // The multisampler's mono mode.
    void cutSlices()
    {
        for (auto& v : voices)
            if (v.active && v.shaped)
                v.fastRelease (sr);
    }

    // How much audio can still come out: the longest ringing voice (or the transport) plus its
    // release. Capped, because looped pads would otherwise report forever.
    double tailSeconds() const
    {
        double t = 0.0;
        for (const auto& v : voices)
        {
            if (! v.active)
                continue;
            double rem = 0.0;
            if (! v.released)
                rem = v.mode == PadMode::Loop
                          ? 10.0
                          : std::max (0.0, std::abs ((v.reverse ? v.startPos : v.endPos) - v.pos) / std::max (1e-9, std::abs (v.inc)))
                                / std::max (1.0, sr);
            t = std::max (t, rem + (double) v.releaseSamples / std::max (1.0, sr));
        }
        if (preview.active && ! preview.released)
            t = std::max (t, std::abs (preview.endPos - preview.pos) / std::max (1e-9, std::abs (preview.inc))
                                   / std::max (1.0, sr));
        for (bool awake : stripAwake)
            if (awake)
            {
                t = std::max (t, 3.0); // a pad's delay / reverb tail is still ringing
                break;
            }
        return std::min (t, 30.0);
    }

    // One output bus: a stereo pair the host gave us.
    struct BusOut
    {
        float* l = nullptr;
        float* r = nullptr;
    };

    void render (float* outL, float* outR, int n, const Context& c)
    {
        BusOut bus { outL, outR };
        renderBuses (&bus, 1, n, c);
    }

    // Another engine's audio for a pad: add up to kChunk samples here, then render as many. It goes
    // through the pad's effects and output with the pad's own.
    bool padInput (int pad, float*& l, float*& r)
    {
        if (pad < 0 || pad >= kNumPads || padL.size() < (size_t) kNumPads * kChunk)
            return false;
        l = padL.data() + (size_t) pad * kChunk;
        r = padR.data() + (size_t) pad * kChunk;
        external.set ((size_t) pad);
        return true;
    }
    // The pads' volume and pitch while the multisampler plays them: 1 and 1 change nothing. The shape is
    // only for the notes it starts.
    // `selectNow` is where the multisampler's Select is, `wheelRange` the pitch wheel's in semitones.
    // How far each note's envelopes differ, at random.
    void setSpread (const ms::ShapeSpread& s) { spread = s; }

    // From the instrument's LFO and random, every few dozen samples; and the tempo synced ones follow.
    // perNote: the instrument's random, when each note takes its own value of it.
    void setModulation (float cutoffSemis, float pan, double bpm, const ms::Osc* perNote = nullptr)
    {
        noteRandomOn = perNote != nullptr && perNote->used();
        if (noteRandomOn)
            noteRandom = *perNote;
        modCutoff = cutoffSemis;
        modPan = pan;
        modBpm = bpm > 0.0 ? bpm : 120.0;
    }

    void setVoiceControls (float gain, double bend, const ms::Shape& s, float selectNow = 0.0f, bool selectLive = false, float wheelRange = 0.0f)
    {
        shape = s;
        if (selectLive || activeVoices() == 0)
            select = selectNow;
        bendRange = wheelRange;
        voiceGainTarget = gain;
        voiceBend = bend;
    }

    // All output buses (bus 0 is the main output; a bus the host has not enabled has null pointers).
    // A pad routed to a bus that is not enabled plays on the main output instead, so nothing is ever
    // silent because of routing.
    void renderBuses (const BusOut* buses, int numBuses, int n, const Context& c)
    {
        numBuses = std::clamp (numBuses, 1, kMaxOutputBuses);
        for (int done = 0; done < n; done += kChunk)
        {
            const int chunk = std::min (kChunk, n - done);
            std::array<BusOut, kMaxOutputBuses> sub {};
            for (int b = 0; b < numBuses; ++b)
                if (buses[b].l != nullptr && buses[b].r != nullptr)
                    sub[(size_t) b] = { buses[b].l + done, buses[b].r + done };
            renderChunk (sub, numBuses, chunk, c);
        }
    }

    // Oldest snapshot generations any voice still reads (UINT64_MAX when none).
    uint64_t oldestRenderedInUse() const
    {
        uint64_t g = UINT64_MAX;
        for (const auto& v : voices)
            if (v.active)
                g = std::min (g, v.renderedGen);
        if (preview.active)
            g = std::min (g, preview.renderedGen);
        return g;
    }
    uint64_t oldestPadRendersInUse() const
    {
        uint64_t g = UINT64_MAX;
        for (const auto& v : voices)
            if (v.active && v.padRenders != nullptr)
                g = std::min (g, v.padRendersGen);
        return g;
    }
    uint64_t oldestKeysInUse() const
    {
        uint64_t g = UINT64_MAX;
        for (const auto& v : voices)
            if (v.active && v.keys != nullptr)
                g = std::min (g, v.keysGen);
        return g;
    }

    int activeVoices() const
    {
        int n = 0;
        for (const auto& v : voices)
            n += v.active ? 1 : 0;
        return n;
    }

    std::array<VoiceView, kMaxVoices> views;
    std::atomic<int> followVoice { -1 }; // the pad voice the playhead follows, or -1
    struct PreviewView
    {
        std::atomic<bool> on { false };
        std::atomic<float> sourceSec { 0.0f };
    } previewView;

private:
    struct Voice
    {
        bool active = false, released = false, reverse = false, useFull = true, pedalHeld = false;
        int note = -1, channel = 1, pad = -1, choke = 0;
        PadMode mode = PadMode::Trigger;
        uint64_t age = 0, renderedGen = 0, keysGen = 0, padRendersGen = 0;
        const Rendered* rendered = nullptr;
        const KeysRender* keys = nullptr;
        const PadRenders* padRenders = nullptr;
        const Stereo* buf = nullptr;            // a pre-rendered slice (Keys mode or a pad's own key/stretch)
        double bufOrigin = 0.0, bufScale = 1.0; // maps buffer positions back to Rendered positions
        float filter = 0.0f;
        std::array<detail::Svf, 2> svf {};
        double pos = 0, inc = 1, startPos = 0, endPos = 0;
        double loopFrom = 0, loopTo = 0; // within them
        // From the multisampler: see ms::SliceNote.
        double loopFade = 0;
        bool pingPong = false, live = false;
        ms::SelectRange select;
        float selectGain = 1.0f;
        uint64_t trigger = 0;
        float gainL = 1, gainR = 1;
        float env = 0, attackStep = 1, releaseSamples = 1, releaseStep = 0;
        uint32_t stemMask = 0xffffffffu;
        std::array<float, kMaxStems> w {};
        bool shaped = false, decaying = false; // through the instrument's envelopes (every pad voice; not the transport)
        ms::VoiceShape shape;
        ms::VoiceMods mods; // its pad's LFO and random

        void release()
        {
            released = true;
            shape.release();
            releaseStep = env / releaseSamples;
        }
        void fastRelease (double rate)
        {
            const float fast = (float) (0.004 * rate);
            if (! released || releaseStep * fast < env)
            {
                released = true;
                releaseStep = env / fast + 1e-7f;
            }
        }
    };

    static void useBuffer (Voice& v, const Stereo* b, double originPos, double endPos)
    {
        v.buf = b;
        v.startPos = 0.0;
        v.endPos = (double) b->size();
        v.bufOrigin = originPos;
        v.bufScale = (endPos - originPos) / std::max (1.0, v.endPos);
    }

    std::array<Voice*, kMaxVoices + 1> allVoices()
    {
        std::array<Voice*, kMaxVoices + 1> a {};
        for (int i = 0; i < kMaxVoices; ++i)
            a[(size_t) i] = &voices[(size_t) i];
        a[kMaxVoices] = &preview;
        return a;
    }

    Voice& freeVoice()
    {
        for (auto& v : voices)
            if (! v.active)
                return v;
        // Steal: prefer released voices, then the oldest.
        Voice* best = &voices[0];
        for (auto& v : voices)
            if ((v.released && ! best->released) || (v.released == best->released && v.age < best->age))
                best = &v;
        return *best;
    }

    static constexpr int kChunk = 1024;

    void renderChunk (std::array<BusOut, kMaxOutputBuses>& bus, int numBuses, int n, const Context& c)
    {
        // The preview follows a new render (key or tempo changed) from the same spot in the song.
        if (preview.active && ! preview.released && c.rendered != nullptr && c.rendered != preview.rendered)
        {
            const double at = previewSourceSec();
            startPreview (at, c);
        }

        // Stem weights per voice are fixed for the block.
        const int numStems = c.g.numStems;
        for (auto* vp : allVoices())
        {
            auto& v = *vp;
            if (! v.active)
                continue;
            v.useFull = true;
            if (v.buf == nullptr && numStems > 0 && v.rendered != nullptr && (int) v.rendered->stems.size() >= numStems)
            {
                for (int s = 0; s < numStems; ++s)
                {
                    v.w[(size_t) s] = ((v.stemMask >> s) & 1u) ? c.g.stemGain[(size_t) s] : 0.0f;
                    if (std::abs (v.w[(size_t) s] - 1.0f) > 1e-4f)
                        v.useFull = false;
                }
            }
        }

        // Pads with their own EQ / effects render into a scratch pair and go through their strip;
        // everything else is written straight to its bus, exactly as before.
        const bool haveScratch = padL.size() >= (size_t) kNumPads * kChunk;
        std::bitset<kNumPads> dirty = external;
        external.reset();
        const float voiceGainFrom = voiceGain;
        voiceGain += (voiceGainTarget - voiceGain) * (float) (1.0 - std::exp (-n / (0.005 * sr)));
        if (std::abs (voiceGain - voiceGainTarget) < 1.0e-5f || activeVoices() == 0)
            voiceGain = voiceGainTarget;
        voiceGainStep = (voiceGain - voiceGainFrom) / (float) n;
        for (auto* vp : allVoices())
        {
            auto& v = *vp;
            if (! v.active)
                continue;
            float* dl = bus[0].l;
            float* dr = bus[0].r;
            if (c.pads != nullptr && (v.pad >= 0 && v.pad < kNumPads))
            {
                const auto& fx = c.pads->pads[(size_t) v.pad].fx;
                if (haveScratch && (fx.active() || stripAwake[(size_t) v.pad] || dirty.test ((size_t) v.pad)))
                {
                    dl = padL.data() + (size_t) v.pad * kChunk;
                    dr = padR.data() + (size_t) v.pad * kChunk;
                    dirty.set ((size_t) v.pad);
                }
                else if (fx.out > 0 && fx.out < numBuses && bus[(size_t) fx.out].l != nullptr)
                {
                    dl = bus[(size_t) fx.out].l;
                    dr = bus[(size_t) fx.out].r;
                }
            }
            if (v.shaped)
            {
                constexpr int piece = 32;
                for (int at = 0; at < n && v.active; at += piece)
                {
                    const int len = std::min (piece, n - at);
                    const auto* padMods = c.pads != nullptr && v.pad >= 0 && v.pad < kNumPads ? &c.pads->pads[(size_t) v.pad].mods : nullptr;
                    auto m = v.mods.next (padMods != nullptr && padMods->used() ? padMods : nullptr, noteRandomOn ? &noteRandom : nullptr, len, sr, modBpm);
                    m.cutoffSemis += modCutoff;
                    m.pan += modPan;
                    const auto vs = voiceShape (v, c);
                    const double speed = v.shape.prepare (vs, len, sr, (double) (v.channel <= 16 ? bends[(size_t) v.channel] * bendRange : 0.0f) + m.pitchSemis,
                                                          (double) m.cutoffSemis);
                    // The LFOs' and randoms' level and pan, eased in over a few milliseconds.
                    const float wantL = m.gain * m.left(), wantR = m.gain * m.right();
                    if (v.mods.gainL < 0.0f)
                    {
                        v.mods.gainL = wantL;
                        v.mods.gainR = wantR;
                    }
                    else
                    {
                        const float k = (float) (1.0 - std::exp (-len / (0.003 * sr)));
                        v.mods.gainL += (wantL - v.mods.gainL) * k;
                        v.mods.gainR += (wantR - v.mods.gainR) * k;
                    }
                    const float before = v.selectGain;
                    if (v.live)
                    {
                        const float to = ms::fadeWeight (v.select, select);
                        v.selectGain = std::abs (to - before) < 1.0e-5f ? to : before + (to - before) * (float) (1.0 - std::exp (-len / (0.005 * sr)));
                    }
                    const float from = (voiceGainFrom + voiceGainStep * (float) at) * before, to = (voiceGainFrom + voiceGainStep * (float) (at + len)) * v.selectGain;
                    const float keepL = v.gainL, keepR = v.gainR;
                    v.gainL *= v.mods.gainL;
                    v.gainR *= v.mods.gainR;
                    renderVoice (v, dl + at, dr + at, len, numStems, from, (to - from) / (float) len, voiceBend * speed, vs);
                    v.gainL = keepL;
                    v.gainR = keepR;
                }
                continue;
            }
            renderVoice (v, dl, dr, n, numStems, vp == &preview ? 1.0f : voiceGainFrom, vp == &preview ? 0.0f : voiceGainStep, vp == &preview ? 1.0 : voiceBend, shape);
        }
        if (! preview.active)
            previewView.on.store (false, std::memory_order_relaxed);
        else
            previewView.sourceSec.store ((float) previewSourceSec(), std::memory_order_relaxed);

        if (haveScratch && c.pads != nullptr)
            for (int p = 0; p < kNumPads; ++p)
            {
                const bool isDirty = dirty.test ((size_t) p);
                if (! isDirty && ! stripAwake[(size_t) p])
                    continue;
                const auto& fx = c.pads->pads[(size_t) p].fx;
                float* pl = padL.data() + (size_t) p * kChunk;
                float* pr = padR.data() + (size_t) p * kChunk;
                // A pad without effects is here only for another engine's audio.
                const float peak = fx.active() || stripAwake[(size_t) p] ? strips[(size_t) p].process (pl, pr, n, fx) : 0.0f;
                const int dest = fx.out > 0 && fx.out < numBuses && bus[(size_t) fx.out].l != nullptr ? fx.out : 0;
                for (int i = 0; i < n; ++i)
                {
                    bus[(size_t) dest].l[i] += pl[i];
                    bus[(size_t) dest].r[i] += pr[i];
                }
                std::fill (pl, pl + n, 0.0f);
                std::fill (pr, pr + n, 0.0f);

                // A strip stays awake while a delay / reverb tail rings, then goes back to sleep.
                if (isDirty && fx.hasTail())
                {
                    stripAwake[(size_t) p] = true;
                    quietSamples[(size_t) p] = 0;
                }
                else if (isDirty && ! fx.hasTail())
                {
                    stripAwake[(size_t) p] = false;
                }
                else if (peak < 1e-5f || ! fx.hasTail())
                {
                    quietSamples[(size_t) p] += n;
                    if (quietSamples[(size_t) p] > (int) (0.2 * sr) || ! fx.hasTail())
                    {
                        stripAwake[(size_t) p] = false;
                        quietSamples[(size_t) p] = 0;
                        strips[(size_t) p].reset();
                    }
                }
                else
                    quietSamples[(size_t) p] = 0;
            }

        for (int b = 0; b < numBuses; ++b)
        {
            if (bus[(size_t) b].l == nullptr)
                continue; // a bus the host has switched off
            applyFilter (bus[(size_t) b].l, bus[(size_t) b].r, n, c.g.filter, b);
            ott[(size_t) b].process (bus[(size_t) b].l, bus[(size_t) b].r, n, c.g.ott);
            for (int i = 0; i < n; ++i)
            {
                bus[(size_t) b].l[i] *= c.g.gain;
                bus[(size_t) b].r[i] *= c.g.gain;
            }
        }

        for (int i = 0; i < kMaxVoices; ++i)
        {
            const auto& v = voices[(size_t) i];
            auto& view = views[(size_t) i];
            view.pad.store (v.active ? v.pad : -1, std::memory_order_relaxed);
            if (! v.active && followVoice.load (std::memory_order_relaxed) == i)
                followVoice.store (-1, std::memory_order_relaxed);
            if (v.active && v.rendered != nullptr)
            {
                const double renderedPos = v.buf != nullptr ? v.bufOrigin + v.pos * v.bufScale : v.pos;
                view.sourceSec.store ((float) (renderedPos / v.rendered->positionsPerSecond), std::memory_order_relaxed);
                view.level.store (v.env, std::memory_order_relaxed);
            }
        }
    }

    // A pad's own envelopes, or the instrument's.
    const ms::Shape& shapeFor (int pad, const Context& c) const
    {
        if (c.pads != nullptr && pad >= 0 && pad < kNumPads && c.pads->pads[(size_t) pad].ownEnv)
            return c.pads->pads[(size_t) pad].env;
        return shape;
    }
    // This voice's: with its note's spread, if there is one.
    ms::Shape voiceShape (const Voice& v, const Context& c) const
    {
        const auto& base = shapeFor (v.pad, c);
        return spread.used() ? spread.apply (base, v.mods.draws) : base;
    }

    void renderVoice (Voice& v, float* outL, float* outR, int n, int numStems, float gain, float gainStep, double bend, const ms::Shape& vs)
    {
        const Stereo* single = v.buf != nullptr ? v.buf : (v.useFull ? v.rendered->full.get() : nullptr);
        // Per-pad filter, same curve as the global one.
        const float fa = std::abs (v.filter);
        const bool fOn = fa > 0.02f, fHigh = v.filter > 0.0f;
        const float fHz = fHigh ? 20.0f * std::pow (400.0f, fa) : 20000.0f * std::pow (1.0f / 250.0f, fa);
        const float fG = std::tan (3.14159265f * std::min (fHz, (float) sr * 0.45f) / (float) sr);
        const float decay = v.shaped ? (float) ms::decayRate (vs.amp.decayMs, sr) : 0.0f;
        const double edgeFade = 0.003 * sr; // de-click the end of every slice
        const int length = single != nullptr ? single->size() : v.rendered->length();
        // A backwards fractional read can interpolate against the previous slice at its start.
        // Restrict its interpolation taps to this slice without changing the forward resampler.
        const int readStart = v.reverse ? std::clamp ((int) std::ceil (v.startPos), 0, length) : 0;
        const int readEnd = v.reverse ? std::clamp ((int) std::ceil (v.endPos), readStart, length) : length;

        for (int i = 0; i < n; ++i)
        {
            // Loop wraps; other modes stop at the slice edge.
            // For the multisampler a loop also goes on through the release, as its own do.
            const bool looping = v.mode == PadMode::Loop && (! v.released || v.shaped) && v.loopTo > v.loopFrom;
            const double low = looping ? v.loopFrom : v.startPos, high = looping ? v.loopTo : v.endPos;
            if (looping && v.pingPong)
            {
                const double turn = high - 1.0 - low;
                if (v.inc > 0 ? v.pos > high - 1.0 : v.pos < low)
                {
                    const double way = std::fmod (v.inc < 0 ? 2.0 * turn + low - v.pos : v.pos - low, 2.0 * turn);
                    v.inc = way > turn ? -std::abs (v.inc) : std::abs (v.inc);
                    v.pos = low + (way > turn ? 2.0 * turn - way : way);
                }
            }
            else if (v.inc > 0 ? v.pos >= high : v.pos < low)
            {
                if (looping)
                {
                    const double span = high - low;
                    v.pos += v.reverse ? span : -span;
                    if (v.pos < low || v.pos >= high)
                    {
                        const double offset = std::fmod (v.pos - low, span);
                        v.pos = (offset < 0.0 ? high : low) + offset;
                    }
                }
                else
                {
                    v.active = false;
                    return;
                }
            }
            if (v.pos < 0.0 || v.pos >= length || readStart == readEnd)
            {
                v.active = false;
                return;
            }

            if (v.released)
            {
                v.env -= v.releaseStep;
                if (v.env <= 0.0f)
                {
                    v.active = false;
                    return;
                }
            }
            else if (v.decaying)
            {
                v.env += (vs.amp.sustain - v.env) * decay;
                if (vs.amp.sustain <= 0.0f && v.env < 1.0e-4f)
                {
                    v.active = false;
                    return;
                }
            }
            else if (v.env < 1.0f)
            {
                v.env = std::min (1.0f, v.env + v.attackStep);
                v.decaying = v.shaped && v.env >= 1.0f;
            }

            float edge = 1.0f;
            if (! looping)
            {
                const double left = v.inc > 0 ? v.endPos - v.pos : v.pos - v.startPos;
                if (left < edgeFade)
                    edge = (float) std::max (0.0, left / edgeFade);
            }

            const auto read = [&] (double at, float& l, float& r) {
                if (single != nullptr)
                {
                    l = detail::hermite (single->l.data() + readStart, readEnd - readStart, at - readStart);
                    r = detail::hermite (single->r.data() + readStart, readEnd - readStart, at - readStart);
                }
                else
                {
                    for (int s = 0; s < numStems; ++s)
                    {
                        const float w = v.w[(size_t) s];
                        if (w <= 0.0f)
                            continue;
                        const auto& st = *v.rendered->stems[(size_t) s];
                        const int stemEnd = v.reverse ? std::min (readEnd, st.size()) : st.size();
                        if (stemEnd <= readStart)
                            continue;
                        l += w * detail::hermite (st.l.data() + readStart, stemEnd - readStart, at - readStart);
                        r += w * detail::hermite (st.r.data() + readStart, stemEnd - readStart, at - readStart);
                    }
                }
            };
            float l = 0.0f, r = 0.0f;
            read (v.pos, l, r);
            if (looping && v.loopFade > 0.0)
                if (const double into = v.reverse ? low + v.loopFade - v.pos : v.pos - (high - v.loopFade); into > 0.0)
                {
                    float l2 = 0.0f, r2 = 0.0f;
                    read (v.pos + (v.reverse ? high - low : low - high), l2, r2);
                    const auto share = (float) std::min (1.0, into / v.loopFade);
                    l += share * (l2 - l);
                    r += share * (r2 - r);
                }

            if (fOn)
            {
                float lo, hi;
                v.svf[0].tick (l, fG, 1.2f, lo, hi);
                l = fHigh ? hi : lo;
                v.svf[1].tick (r, fG, 1.2f, lo, hi);
                r = fHigh ? hi : lo;
            }
            if (v.shaped)
                v.shape.process (l, r);

            gain += gainStep;
            const float e = v.env * edge * gain;
            outL[i] += l * e * v.gainL;
            outR[i] += r * e * v.gainR;
            v.pos += v.inc * bend;
        }
    }

    void applyFilter (float* l, float* r, int n, float target, int bus)
    {
        if (! std::isfinite (target))
            target = 0.0f;
        auto& smoothed = filterSmoothed[(size_t) bus];
        auto& state = filt[(size_t) bus];
        if (! std::isfinite (smoothed))
            resetFilter(); // a NaN here would stick forever
        if (std::abs (target) < 0.02f && std::abs (smoothed) < 0.02f)
        {
            smoothed = 0.0f;
            for (auto& f : state)
                f.reset();
            return;
        }
        const float k = 1.2f; // gentle resonance
        for (int i = 0; i < n; ++i)
        {
            smoothed += 0.002f * (target - smoothed);
            const float a = std::abs (smoothed);
            const bool high = smoothed > 0.0f;
            const float hz = high ? 20.0f * std::pow (400.0f, a)          // 20 Hz .. 8 kHz
                                  : 20000.0f * std::pow (1.0f / 250.0f, a); // 20 kHz .. 80 Hz
            const float g = std::tan (3.14159265f * std::min (hz, (float) sr * 0.45f) / (float) sr);
            // Fade the filter in over the first few percent so the centre detent is seamless.
            const float mix = std::min (1.0f, a * 25.0f);
            float lo, hi;
            state[0].tick (l[i], g, k, lo, hi);
            l[i] += mix * ((high ? hi : lo) - l[i]);
            state[1].tick (r[i], g, k, lo, hi);
            r[i] += mix * ((high ? hi : lo) - r[i]);
        }
    }

    double sr = 48000.0;
    bool pedalDown = false; // sustain (CC64): note-offs wait until the pedal comes up
    std::array<Voice, kMaxVoices> voices {};
    Voice preview {};
    std::array<std::array<detail::Svf, 2>, kMaxOutputBuses> filt {};
    std::array<float, kMaxOutputBuses> filterSmoothed {};
    // On the heap: a Sampler lives inside the processor, which tests (and some hosts) create on the stack.
    std::vector<Ott> ott = std::vector<Ott> (kMaxOutputBuses);
    std::vector<PadStrip> strips = std::vector<PadStrip> (kNumPads);
    std::vector<float> padL, padR; // kNumPads x kChunk scratch for pads that run through their strip
    std::array<bool, kNumPads> stripAwake {};
    std::bitset<kNumPads> external; // pads with input waiting in padL/padR
    float voiceGain = 1.0f, voiceGainTarget = 1.0f, voiceGainStep = 0.0f;
    double voiceBend = 1.0;
    float modCutoff = 0.0f, modPan = 0.0f; // the instrument's LFO and random, now
    double modBpm = 120.0;
    ms::Osc noteRandom;
    bool noteRandomOn = false;
    ms::ShapeSpread spread;
    uint32_t modSeed = 0;
    float select = 0.0f, bendRange = 0.0f;
    std::array<float, 17> bends {}; // by channel
    ms::Shape shape;
    std::array<int, kNumPads> quietSamples {};
    uint64_t clock = 0;
};
} // namespace chop
