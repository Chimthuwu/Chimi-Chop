// The multisampler's audio engine (Source/msampler/Player.h and what it uses), without the plug-in:
// which zones play, how loud and at what pitch; note-offs, the pedal and stealing; and that editing
// while notes are held is safe and costs no memory. Meant to be run under the sanitizers as well.
//
// Most fixtures are constant signals. The interpolator passes those exactly, so each zone can have a
// level of its own, and the output says which zones are playing and at what weight.
//
// With --bench it prints the CPU load instead.
#include "msampler/Instrument.h"
#include "msampler/Player.h"
#include "stems/Resampler.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <juce_events/juce_events.h>
#include <map>
#include <new>
#include <random>
#include <thread>

using namespace chop::ms;

static int failures = 0, checks = 0;
#define CHECK(cond, ...)                                    \
    do {                                                    \
        ++checks;                                           \
        if (! (cond)) {                                     \
            ++failures;                                     \
            std::printf ("FAIL %s:%d: ", __FILE__, __LINE__); \
            std::printf (__VA_ARGS__);                      \
            std::printf ("\n");                             \
        }                                                   \
    } while (0)

// Counts what the engine allocates or frees on this thread. ThreadSanitizer provides its own
// operator new/delete (libclang_rt.tsan_cxx), so defining ours fails to link in that build.
// Detect TSAN per compiler: Clang does not define __SANITIZE_THREAD__ (verified: clang 21
// leaves it undefined under -fsanitize=thread) but answers __has_feature(thread_sanitizer);
// GCC defines __SANITIZE_THREAD__ and has no __has_feature. In a TSAN build the operators are
// left to the runtime and the counting checks sit out (they run unchanged in plain and
// ASan/UBSan builds, where the overrides link fine); TSAN itself watches the concurrency.
// The __has_feature call sits in its own nested #if: older GCC rejects the invocation in a
// single #if expression even behind defined() guards ("missing binary operator before token").
#if defined(__clang__) && defined(__has_feature)
  #if __has_feature (thread_sanitizer)
    #define CHOP_MSAMPLER_COUNTING_UNAVAILABLE 1
  #endif
#endif
#if defined(__SANITIZE_THREAD__) && __SANITIZE_THREAD__
  #define CHOP_MSAMPLER_COUNTING_UNAVAILABLE 1
#endif

static thread_local bool counting = false;
static std::atomic<int> allocations { 0 };
#if ! defined(CHOP_MSAMPLER_COUNTING_UNAVAILABLE)
void* operator new (std::size_t n)
{
    if (counting)
        ++allocations;
    if (void* p = std::malloc (n > 0 ? n : 1))
        return p;
    throw std::bad_alloc();
}
void operator delete (void* p) noexcept
{
    if (counting && p != nullptr)
        ++allocations;
    std::free (p);
}
void operator delete (void* p, std::size_t) noexcept { operator delete (p); }
#endif

namespace
{
constexpr double kPi = 3.14159265358979323846;

PreparedPtr makeAudio (int frames, double rate, const std::function<float (int)>& at, int copies = 0)
{
    auto d = std::make_shared<DecodedAsset>();
    d->rate = rate;
    d->channels = 1;
    d->pcm.samples.l.resize ((size_t) frames);
    for (int i = 0; i < frames; ++i)
        d->pcm.samples.l[(size_t) i] = at (i);
    auto p = std::make_shared<PreparedAsset>();
    p->decoded = d;
    const chop::stems::detail::SincResampler half (2.0, 1.0); // as the registry makes them
    for (int k = 0; k < copies; ++k)
    {
        const Pcm& from = k == 0 ? d->pcm : *p->reduced[(size_t) k - 1];
        auto to = std::make_shared<Pcm>();
        to->samples.l.resize ((size_t) ((from.frames() + 1) / 2));
        half.processRange (from.left(), from.frames(), to->samples.l.data(), 0, to->frames());
        p->reduced[(size_t) k] = to;
    }
    return p;
}
PreparedPtr constant (float level)
{
    return makeAudio (480000, 48000.0, [level] (int) { return level; });
}

// A model with audio made here, and a player on it.
struct Rig
{
    Model model;
    std::map<Id, PreparedPtr> audio;
    std::vector<ZoneIssue> issues;
    SnapshotChannel channel;
    Player player;
    Controls controls;
    std::vector<float> l, r;

    explicit Rig (double hostRate = 48000.0)
    {
        player.prepare (hostRate);
        model.zones.reserve (64); // zone() hands out references
    }

    Zone& zone (PreparedPtr a, int lo = 0, int hi = 127)
    {
        const auto id = model.nextAsset++;
        audio[id] = std::move (a);
        Zone z;
        z.id = model.nextZone++;
        z.asset = id;
        z.key.lo = lo;
        z.key.hi = hi;
        z.tracking = 0.0f; // the pitch tests set it
        model.zones.push_back (z);
        return model.zones.back();
    }
    // Zones playing 0.01, 0.02, 0.04 ..: a sum tells which.
    Zone& marked (int lo = 0, int hi = 127) { return zone (constant (0.01f * (float) (1 << model.zones.size())), lo, hi); }

    void publish (uint32_t instrument = 1)
    {
        auto s = buildSnapshot (model, [this] (Id id) { return audio[id]; }, issues);
        s->instrument = instrument;
        channel.publish (std::move (s));
        channel.collect();
    }
    template <typename Events>
    void block (int n, Events&& events)
    {
        l.assign ((size_t) n, 0.0f);
        r.assign ((size_t) n, 0.0f);
        counting = true;
        player.begin (channel, controls);
        events();
        player.render (l.data(), r.data(), n);
        player.end (channel);
        counting = false;
    }
    void run (int n)
    {
        block (n, [] {});
    }
    void on (int note, int velocity = 100, int ch = 1)
    {
        block (0, [&] { player.noteOn (ch, note, velocity); });
    }
    void off (int note, int ch = 1)
    {
        block (0, [&] { player.noteOff (ch, note); });
    }
    float steady() // once attacks, releases and glides are over
    {
        run (9600);
        return l.back();
    }
    void silence()
    {
        block (0, [&] { player.allSoundOff(); });
        run (4800);
    }
    float play (int note, int velocity = 100) // the sum of what one note plays
    {
        silence();
        on (note, velocity);
        const float v = steady();
        silence();
        return v;
    }
};

bool near (float a, float b, float tolerance = 2.0e-5f) { return std::abs (a - b) < tolerance; }

double amplitudeAt (const std::vector<float>& x, double hz, double rate)
{
    double c = 0.0, s = 0.0, w = 0.0;
    for (size_t i = 0; i < x.size(); ++i)
    {
        const double h = 0.5 - 0.5 * std::cos (2.0 * kPi * (double) i / (double) x.size()), a = 2.0 * kPi * hz * (double) i / rate;
        c += h * x[i] * std::cos (a);
        s += h * x[i] * std::sin (a);
        w += h;
    }
    return 2.0 * std::sqrt (c * c + s * s) / w;
}

// From how far the phase moves between two windows; `about` must be close.
double frequencyOf (const std::vector<float>& x, double about, double rate)
{
    const size_t n = x.size() / 2;
    auto phase = [&] (size_t from) {
        double c = 0.0, s = 0.0;
        for (size_t i = 0; i < n; ++i)
        {
            const double h = 0.5 - 0.5 * std::cos (2.0 * kPi * (double) i / (double) n), a = 2.0 * kPi * about * (double) (from + i) / rate;
            c += h * x[from + i] * std::cos (a);
            s += h * x[from + i] * std::sin (a);
        }
        return std::atan2 (-s, c);
    };
    const double moved = std::remainder (phase (n) - phase (0), 2.0 * kPi);
    return about + moved / (2.0 * kPi) * rate / (double) n;
}

//==============================================================================
void mapping()
{
    {
        Rig t;
        t.marked (0, 47);
        t.marked (48, 71).velocity = { 1, 63, 0, 0 };
        t.marked (48, 71).velocity = { 64, 127, 0, 0 };
        t.marked (72, 100);
        t.publish();
        int wrong = 0;
        for (int note = 0; note < 128; ++note)
            for (const int vel : { 1, 2, 63, 64, 100, 127 })
            {
                const float want = note < 48 ? 0.01f : note < 72 ? (vel < 64 ? 0.02f : 0.04f) : note <= 100 ? 0.08f : 0.0f;
                wrong += near (t.play (note, vel), want) ? 0 : 1;
            }
        CHECK (wrong == 0, "%d notes played the wrong zone", wrong);
        t.block (0, [&] {
            t.player.noteOn (1, 60, 0);
            t.player.noteOn (0, 60, 100);
            t.player.noteOn (17, 60, 100);
            t.player.noteOn (1, 128, 100);
            t.player.noteOn (1, -1, 100);
        });
        CHECK (t.player.getSounding() == 0 && t.player.getLedger().size() == 0, "an invalid note was played");
    }
    {
        Rig t;
        t.marked().select = { 0.0f, 0.5f, 0.0f, 0.0f };
        t.marked().select = { 0.5f, 1.0f, 0.0f, 0.0f };
        t.publish();
        const std::pair<float, float> hard[] = { { 0.0f, 0.01f }, { 0.499f, 0.01f }, { 0.5f, 0.02f }, { 1.0f, 0.02f } };
        for (const auto& [select, want] : hard)
        {
            t.controls.select = select;
            const float v = t.play (60);
            CHECK (near (v, want), "Select %.3f plays %f", select, v);
        }
        t.model.zones[0].select = { 0.0f, 0.6f, 0.0f, 0.2f };
        t.model.zones[1].select = { 0.4f, 1.0f, 0.2f, 0.0f };
        t.publish();
        t.controls.select = 0.45f;
        const float v = t.play (60);
        CHECK (near (v, 0.01f * 0.75f + 0.02f * 0.25f), "Select crossfade: %f", v);
        t.on (60);
        t.controls.select = 1.0f;
        CHECK (near (t.steady(), v), "Select moved a held note");
    }
    {
        Rig t;
        t.marked();
        t.publish();
        for (const int vel : { 1, 64, 127 })
            CHECK (near (t.play (60, vel), 0.01f), "velocity %d changes the level", vel);
        t.model.zones[0].gainDb = -6.0f;
        t.model.zones[0].pan = -1.0f;
        t.publish();
        t.on (60);
        t.steady();
        CHECK (near (t.l.back(), 0.01f * 0.501187f * 1.414214f) && near (t.r.back(), 0.0f), "gain and pan: %f %f", t.l.back(), t.r.back());
    }
    {
        // Mutes and solos, also while the note is held.
        Rig t;
        t.marked();
        t.marked();
        t.publish();
        t.on (60);
        CHECK (near (t.steady(), 0.03f), "two zones");
        t.model.zones[0].mute = true;
        t.publish();
        CHECK (near (t.steady(), 0.02f), "mute on a held note");
        CHECK (near (t.play (60), 0.02f), "mute");
        t.on (60);
        t.model.zones[0].mute = false;
        t.model.zones[0].solo = true;
        t.publish();
        CHECK (near (t.steady(), 0.0f), "solo on a held note");
        CHECK (near (t.play (60), 0.01f), "solo");
    }
}

void crossfades()
{
    // Two zones, each with a level set by its own fade.
    auto weights = [] (float a, float b, bool grouped) {
        Rig t;
        t.marked().select = { 0.0f, 1.0f, a < 1.0f ? 0.5f / a : 0.0f, 0.0f };
        t.marked().select = { 0.0f, 1.0f, b < 1.0f ? 0.5f / b : 0.0f, 0.0f };
        for (auto& z : t.model.zones)
            z.mappingGroup = grouped ? 1 : 0;
        t.controls.select = 0.5f;
        t.publish();
        return t.play (60);
    };
    auto sum = [] (float a, float b) { return 0.01f * a + 0.02f * b; };
    CHECK (near (weights (1.0f, 1.0f, true), sum (0.5f, 0.5f)), "overfull");
    CHECK (near (weights (0.625f, 1.0f, true), sum (0.625f / 1.625f, 1.0f / 1.625f)), "overfull, unequal");
    CHECK (near (weights (0.5f, 0.5f, true), sum (0.5f, 0.5f)), "complementary");
    CHECK (near (weights (1.0f, 1.0f, false), sum (1.0f, 1.0f)), "zones without a group are scaled");

    // One zone fading in and out at the edges of the map keeps its fades, in a group or not.
    for (const Id group : { (Id) 0, (Id) 1 })
    {
        Rig t;
        auto& z = t.marked (40, 80);
        z.key.fadeIn = 3;
        z.key.fadeOut = 1;
        z.mappingGroup = group;
        z.velocity = { 1, 127, 9, 0 };
        t.publish();
        const std::pair<int, float> keys[] = { { 39, 0.0f }, { 40, 0.25f }, { 41, 0.5f }, { 43, 1.0f }, { 79, 1.0f }, { 80, 0.5f }, { 81, 0.0f } };
        for (const auto& [note, want] : keys)
            CHECK (near (t.play (note), 0.01f * want), "fade at key %d", note);
        const std::pair<int, float> velocities[] = { { 1, 0.1f }, { 5, 0.5f }, { 10, 1.0f }, { 127, 1.0f } };
        for (const auto& [vel, want] : velocities)
            CHECK (near (t.play (60, vel), 0.01f * want), "fade at velocity %d", vel);
        CHECK (near (t.play (40, 5), 0.01f * 0.25f * 0.5f), "fades multiply");
    }
    {
        Rig t;
        t.marked();
        t.publish();
        CHECK (near (t.play (0), 0.01f) && near (t.play (127, 127), 0.01f), "the first and last note aren't at full level");
    }
    {
        // Two zones that overlap by as much as they fade add up to one everywhere.
        Rig t;
        auto& a = t.zone (constant (0.1f), 0, 63);
        a.key.fadeOut = 4;
        a.mappingGroup = 1;
        auto& b = t.zone (constant (0.1f), 60, 127);
        b.key.fadeIn = 4;
        b.mappingGroup = 1;
        t.publish();
        for (int note = 56; note < 68; ++note)
            CHECK (near (t.play (note), 0.1f), "a dip or bump at key %d", note);
    }
    {
        Rig t;
        for (int i = 0; i < 2; ++i)
        {
            auto& z = t.zone (constant (0.1f));
            z.mappingGroup = 1;
            z.velocity = { 1, 127, 9, 0 };
        }
        t.publish();
        CHECK (near (t.play (60, 2), 0.04f), "an underfull overlap is boosted");
    }
    {
        // Only what plays counts, and other groups and layers are never turned down.
        Rig t;
        t.marked().mappingGroup = 1;
        t.marked().mappingGroup = 1;
        t.marked().mappingGroup = 2;
        t.marked().layer = 1;
        t.marked().layer = 2;
        t.publish();
        const float others = 0.04f + 0.08f + 0.16f;
        CHECK (near (t.play (60), 0.015f + others), "independent groups");
        t.model.zones[1].mute = true;
        t.publish();
        CHECK (near (t.play (60), 0.01f + others), "a muted zone takes a share");
        t.model.zones[1].mute = false;
        t.model.zones[0].roundRobin = t.model.zones[1].roundRobin = 5;
        t.publish();
        CHECK (near (t.play (60), 0.01f + others), "a round-robin member that isn't playing takes a share");
        CHECK (near (t.play (60), 0.02f + others), "a round-robin member that isn't playing takes a share");
    }
    {
        Rig t;
        for (Id i = 1; i <= 3; ++i)
            t.zone (constant (0.1f)).layer = i;
        t.publish();
        CHECK (near (t.play (60), 0.3f, 1.0e-4f), "three layers don't add up");
    }
}

void roundRobin()
{
    Rig t;
    for (int i = 0; i < 3; ++i) // A B C
        t.marked().roundRobin = 7;
    t.marked();                       // always plays
    t.marked (60, 60).roundRobin = 9; // another group, on one key
    t.marked (60, 60).roundRobin = 9;
    t.publish();
    const float a = 0.01f, b = 0.02f, c = 0.04f, always = 0.08f, d = 0.16f, e = 0.32f;
    auto next = [&] (int note, float want, const char* what, int velocity = 100) {
        const float v = t.play (note, velocity);
        CHECK (near (v, want), "%s: %f, not %f", what, v, want);
    };
    for (const float want : { a, b, c, a })
        next (50, want + always, "sequence");
    next (60, b + always + d, "independent groups");
    next (60, c + always + e, "independent groups");

    t.block (0, [&] {
        t.player.noteOn (1, 50, 100);
        t.player.noteOn (1, 51, 100);
    });
    CHECK (near (t.steady(), a + b + 2 * always), "two notes at once");

    t.model.zones[2].mute = true;
    t.publish();
    for (const float want : { a, b, a })
        next (50, want + always, "a muted member");
    t.model.zones[2].mute = false;
    t.publish();
    for (const float want : { b, c })
        next (50, want + always, "after an edit");
    for (size_t i = 0; i < 3; ++i)
        t.model.zones[i].velocity = { 64, 127, 0, 0 };
    t.publish();
    next (50, always, "outside the group's range", 10);
    next (50, a + always, "a note outside the range doesn't count");
    t.publish (2);
    next (50, a + always, "another instrument with the same IDs starts over");
    t.model.zones[1].key.hi = 100;
    t.publish (2);
    next (50, c + always, "a member with another range is left out");
    next (50, a + always, "a member with another range is left out");
    CHECK (t.issues.size() == 1 && t.issues[0].issue == Issue::RoundRobinMismatch, "and reported");
}

//==============================================================================
void audition()
{
    Rig t;
    t.marked(); // A: 0.01, layered with B
    t.marked(); // B: 0.02, same range, always plays with A
    t.marked().roundRobin = 7; // C: 0.04
    t.marked().roundRobin = 7; // D: 0.08, takes turns with C
    t.publish();
    const float a = 0.01f, b = 0.02f, c = 0.04f, d = 0.08f;
    const Id idA = t.model.zones[0].id, idB = t.model.zones[1].id, idC = t.model.zones[2].id, idD = t.model.zones[3].id;
    auto hear = [&] (Id id, int velocity = 100) {
        t.block (0, [&] { t.player.noteOnZone (id, velocity); });
        const float v = t.steady();
        t.block (0, [&] { t.player.stopAudition(); });
        t.silence();
        return v;
    };
    const float audA = hear (idA);
    CHECK (near (audA, a), "audition A alone: %f, not %f", audA, a);
    CHECK (near (hear (idB), b), "audition B alone (not the layer sum)");
    CHECK (near (t.play (50), a + b + c), "a real note plays both layers and the first round-robin member");
    CHECK (near (hear (idD), d), "audition D, the member rotation would skip");
    CHECK (near (hear (idD), d), "audition D again: auditions do not advance the rotation");
    CHECK (near (t.play (50), a + b + d), "rotation resumes at D after the auditions (they do not count as plays)");
    CHECK (near (hear (9999), 0.0f, 1e-4f), "an unknown zone is silent");

    t.block (0, [&] { t.player.noteOnZone (idC, 100); });
    CHECK (near (t.steady(), c), "C sounding");
    t.block (0, [&] { t.player.stopAudition(); });
    t.run (24000); // 0.5 s at 48 kHz, ten default releases
    CHECK (std::abs (t.l.back()) < 1e-3f, "a stopped preview decays away: %f", t.l.back());

    t.block (0, [&] { t.player.noteOnZone (idA, 100); });
    t.run (4800);
    t.block (0, [&] { t.player.noteOnZone (idB, 100); });
    CHECK (near (t.steady(), b), "a new audition replaces the old one");
    t.silence();

    // One-shot previews stop on request; MIDI one-shots still ignore note-off.
    {
        Rig s;
        auto& shot = s.zone (constant (0.5f)); // 10 s of constant audio: long enough to stop by hand
        shot.oneShot = true;
        const Id idShot = shot.id;
        auto& norm = s.zone (constant (0.25f));
        norm.key = { 90, 127, 0, 0 }; // away from the MIDI test's note 60; a forced audition ignores ranges
        const Id idNorm = norm.id;
        s.publish();

        s.block (0, [&] { s.player.noteOnZone (idShot, 100); });
        const float sounding = s.steady();
        CHECK (near (sounding, 0.5f), "one-shot preview sounding: %f", sounding);

        // Stop it before its natural end: the fade must be smooth (no click step) and complete.
        float prev = s.l.back(), worst = 0.0f;
        for (int chunk = 0; chunk < 10; ++chunk)
        {
            s.block (512, [&] {
                if (chunk == 0)
                    s.player.stopAudition();
            });
            for (float v : s.l)
            {
                worst = std::max (worst, std::abs (v - prev));
                prev = v;
            }
        }
        CHECK (worst < sounding * 0.05f, "stopping the preview clicks: worst step %f at level %f", worst, sounding);
        s.run (4800);
        CHECK (std::abs (s.l.back()) < 1e-3f, "stopped one-shot preview is silent: %f", s.l.back());
        s.silence();

        // The same zone played by MIDI note: note-off must not truncate it.
        s.block (0, [&] { s.player.noteOn (1, 60, 100); });
        s.block (0, [&] { s.player.noteOff (1, 60); });
        CHECK (near (s.steady(), 0.5f), "MIDI one-shot ignores note-off");
        s.silence();

        // Replacing a one-shot preview fades it out and starts the new one.
        s.block (0, [&] { s.player.noteOnZone (idShot, 100); });
        s.run (4800);
        s.block (0, [&] { s.player.noteOnZone (idNorm, 100); });
        CHECK (near (s.steady(), 0.25f), "the new preview replaces the one-shot (which faded)");

        // A preview voice stolen by real notes: stopping afterwards must not touch the
        // innocent voice that now holds the slot.
        s.silence();
        s.block (0, [&] { s.player.noteOnZone (idShot, 100); });
        s.run (4800);
        s.block (0, [&] {
            for (int note = 0; note < 48; ++note) // more voices than the limit: the preview (trigger 0) goes first
                s.player.noteOn (1, note, 100);
        });
        const int soundingBefore = s.player.getSounding();
        s.block (0, [&] { s.player.stopAudition(); });
        CHECK (s.player.getSounding() == soundingBefore, "stopping a stolen preview leaves the new voice alone");
        s.silence();
    }

    // A short one-shot preview plays to its natural end and leaves no head behind.
    {
        Rig s;
        auto& shortShot = s.zone (makeAudio (4800, 48000.0, [] (int) { return 0.5f; }));
        shortShot.oneShot = true;
        const Id idShort = shortShot.id;
        s.publish();
        s.block (0, [&] { s.player.noteOnZone (idShort, 100); });
        s.run (2400); // halfway through its 0.1 s
        CHECK (std::abs (s.l.back()) > 0.1f, "short preview sounding");
        s.run (48000); // a second: long past its 0.1 s
        bool shown = false;
        for (const auto& h : s.player.shownHeads)
            shown = shown || h.zone.load () == idShort;
        CHECK (! shown, "no head remains for the ended preview");
        CHECK (std::abs (s.l.back()) < 1e-3f, "ended preview is silent");
    }
}

//==============================================================================
void pitch()
{
    auto tone = [] (double hz, double rate) {
        return makeAudio ((int) (rate * 4), rate, [=] (int i) { return 0.5f * (float) std::sin (2.0 * kPi * hz * i / rate); }, 3);
    };
    for (const double host : { 44100.0, 48000.0, 96000.0, 192000.0 })
        for (const double file : { 22050.0, 44100.0, 96000.0, 192000.0 })
        {
            Rig t (host);
            t.zone (tone (440.0, file)).tracking = 1.0f;
            t.publish();
            double worstCents = 0.0, worstDb = 0.0;
            for (const int note : { 36, 48, 59, 60, 61, 67, 72, 79, 84, 96 })
            {
                t.silence();
                t.on (note);
                t.run ((int) (host * 0.05));
                t.run ((int) (host * 0.2));
                const double want = 440.0 * std::exp2 ((note - 60) / 12.0);
                worstCents = std::max (worstCents, std::abs (1200.0 * std::log2 (frequencyOf (t.l, want, host) / want)));
                worstDb = std::max (worstDb, std::abs (20.0 * std::log10 (amplitudeAt (t.l, want, host) / 0.5)));
            }
            CHECK (worstCents < 0.05 && worstDb < 0.05, "file %.0f, host %.0f: off by %f cents, %f dB", file, host, worstCents, worstDb);
        }

    Rig t;
    auto& z = t.zone (tone (440.0, 48000.0));
    auto is = [&] (int note, double semis) {
        t.publish();
        t.silence();
        t.on (note);
        t.run (2400);
        t.run (9600);
        const double want = 440.0 * std::exp2 (semis / 12.0);
        return std::abs (1200.0 * std::log2 (frequencyOf (t.l, want, 48000.0) / want)) < 0.05;
    };
    CHECK (is (100, 0.0), "no tracking");
    z.tracking = 0.5f;
    CHECK (is (72, 6.0) && is (48, -6.0), "half tracking");
    z.tracking = 1.0f;
    z.root = 57;
    z.cents = 37.0f;
    CHECK (is (57, 0.37) && is (69, 12.37), "root and fine tune");
    z.semis = -5.0f;
    CHECK (is (57, -4.63) && is (69, 7.37), "coarse tune moves the pitch, not the keys");
    z.semis = 0.0f;
    t.controls.pitch = -5.0f;
    CHECK (is (57, -4.63), "the instrument's pitch");
    t.controls.pitch = 7.0f;
    t.run (9600);
    t.run (9600);
    const double want = 440.0 * std::exp2 (7.37 / 12.0);
    CHECK (std::abs (frequencyOf (t.l, want, 48000.0) / want - 1.0) < 1.0e-4, "pitch doesn't move a held note");
}

// How clean it is: a tone that should come through, and one that shouldn't.
void quality()
{
    // In dB of what went in. `at` 0 takes everything that comes out.
    auto level = [] (double fileHz, double file, double host, double semis, double at) {
        Rig t (host);
        t.zone (makeAudio ((int) (file * 3), file, [=] (int i) { return 0.5f * (float) std::sin (2.0 * kPi * fileHz * i / file); }, 3));
        t.controls.pitch = (float) semis;
        t.publish();
        t.on (60);
        t.run ((int) (host * 0.05));
        t.run (16384);
        if (at > 0.0)
            return 20.0 * std::log10 (amplitudeAt (t.l, at, host) / 0.5);
        double e = 0.0;
        for (const float v : t.l)
            e += (double) v * v;
        return 10.0 * std::log10 (std::max (1.0e-20, e / (double) t.l.size() / 0.125));
    };
    for (const double semis : { 3.0, 7.0, 11.9, 12.0, 14.0, 19.0, 23.9, 24.0 })
    {
        const double speed = std::exp2 (semis / 12.0);
        const double in = level (24000.0 * 0.6 / speed, 48000.0, 48000.0, semis, 24000.0 * 0.6);
        const double high = level (24000.0 * 0.8 / speed, 48000.0, 48000.0, semis, 24000.0 * 0.8);
        const bool canAlias = 1.35 / speed < 0.99;
        const double out = canAlias ? level (24000.0 * 1.35 / speed, 48000.0, 48000.0, semis, 0.0) : -200.0;
        std::printf ("   +%4.1f st: %6.2f dB at 0.6 of the limit, %6.2f dB at 0.8; 1.35 folds back at %6.1f dB\n", semis, in, high, out);
        CHECK (std::abs (in) < 0.6, "+%.1f st: %.2f dB at 0.6 of the limit", semis, in);
        CHECK (out < -60.0, "+%.1f st: aliases at %.1f dB", semis, out);
    }
    for (const double file : { 96000.0, 192000.0 })
    {
        const double in = level (10000.0, file, 48000.0, 0.0, 10000.0), out = level (33000.0, file, 48000.0, 0.0, 0.0);
        std::printf ("   %3.0f kHz file in a 48 kHz project: 10 kHz %6.2f dB, 33 kHz folds back at %6.1f dB\n", file / 1000.0, in, out);
        CHECK (std::abs (in) < 0.1 && out < -60.0, "%.0f Hz file: %.2f dB, %.1f dB", file, in, out);
    }
}

void ranges()
{
    // A ramp: the output says where in the file it came from.
    const auto ramp = makeAudio (20000, 48000.0, [] (int i) { return (float) i / 20000.0f; });
    auto frameAt = [] (const Rig& t, int i) { return t.l[(size_t) i] * 20000.0f; };
    for (const bool reverse : { false, true })
    {
        Rig t;
        auto& z = t.zone (ramp);
        z.start = 1000;
        z.end = 5000;
        z.reverse = reverse;
        t.publish();
        t.on (60);
        t.run (6000);
        CHECK (std::abs (frameAt (t, 2000) - (reverse ? 2999.0f : 3000.0f)) < 0.6f && t.l[4100] == 0.0f && t.player.idle(), "start and end%s: %f",
               reverse ? ", reverse" : "", frameAt (t, 2000));
        float jump = 0.0f;
        for (size_t i = 1; i < 6000; ++i)
            jump = std::max (jump, std::abs (t.l[i] - t.l[i - 1]));
        CHECK (jump < 0.01f, "a cut end clicks: a step of %f", jump);
    }
    for (const bool reverse : { false, true })
    {
        Rig t;
        auto& z = t.zone (ramp);
        z.start = 1000;
        z.end = 9000;
        z.loop = true;
        z.loopStart = 4000;
        z.loopEnd = 6000;
        z.reverse = reverse;
        t.publish();
        t.on (60);
        t.run (20000);
        const float want = reverse ? 4999.0f : 5000.0f; // 1000 + 12000 or 8999 - 12000, taken into the loop
        CHECK (std::abs (frameAt (t, 12000) - want) < 1.0f, "loop%s: at %f, not %f", reverse ? ", reverse" : "", frameAt (t, 12000), want);
        bool inside = true;
        for (int i = 7000; i < 20000; ++i)
            inside = inside && frameAt (t, i) > 3500.0f && frameAt (t, i) < 6500.0f; // the seam rings a little
        CHECK (inside && t.player.getSounding() == 1, "it left the loop");
        t.off (60);
        t.run (4800);
        CHECK (t.player.idle(), "a looping note can't be released");
    }
    // A loop of whole cycles plays on as if it weren't there: at any pitch, from any copy.
    const auto sine = makeAudio (48 * 300, 48000.0, [] (int i) { return 0.5f * (float) std::sin (2.0 * kPi * i / 48.0); }, 3);
    for (const int note : { 41, 55, 60, 66, 71, 79, 91 })
        for (const bool reverse : { false, true })
        {
            Rig t;
            auto& z = t.zone (sine);
            z.tracking = 1.0f;
            z.loop = true;
            z.loopStart = 48 * 10;
            z.loopEnd = 48 * 17;
            z.reverse = reverse;
            t.publish();
            t.on (note);
            t.run (24000);
            t.run (24000);
            // Take the tone out: what is left is what the loop added.
            const double w = 2.0 * kPi * 1000.0 * std::exp2 ((note - 60) / 12.0) / 48000.0;
            double ss = 0.0, sc = 0.0, cc = 0.0, sx = 0.0, cx = 0.0;
            for (int i = 0; i < 24000; ++i)
            {
                const double s = std::sin (w * i), c = std::cos (w * i), x = t.l[(size_t) i];
                ss += s * s;
                sc += s * c;
                cc += c * c;
                sx += s * x;
                cx += c * x;
            }
            const double det = ss * cc - sc * sc, a = (sx * cc - cx * sc) / det, b = (cx * ss - sx * sc) / det;
            double rest = 0.0;
            for (int i = 0; i < 24000; ++i)
                rest = std::max (rest, std::abs (t.l[(size_t) i] - a * std::sin (w * i) - b * std::cos (w * i)));
            CHECK (rest < 0.002 && std::abs (std::sqrt (a * a + b * b) - 0.5) < 0.005, "loop at key %d%s: off by %f, level %f", note, reverse ? ", reverse" : "", rest,
                   std::sqrt (a * a + b * b));
        }
    // The shortest loop there is, read in steps longer than it.
    Rig t;
    auto& z = t.zone (makeAudio (4000, 192000.0, [] (int i) { return 0.5f * (float) std::sin (2.0 * kPi * i / 32.0); }, 3));
    z.tracking = 2.0f;
    z.loop = true;
    z.loopStart = 1000;
    z.loopEnd = 1064;
    t.publish();
    t.on (127);
    t.run (48000);
    bool sane = true;
    for (const float v : t.l)
        sane = sane && std::isfinite (v) && std::abs (v) < 1.5f;
    CHECK (sane && t.player.getSounding() == 1, "a 64-frame loop at full speed");
}

void envelope()
{
    Rig t;
    t.zone (constant (0.5f));
    t.publish();
    t.controls.shape.amp.attackMs = 100.0f;
    t.controls.shape.amp.releaseMs = 200.0f;
    t.on (60);
    t.run (9600);
    CHECK (std::abs (t.l[2399] - 0.25f) < 0.001f && near (t.l[4900], 0.5f), "attack: %f, %f", t.l[2399], t.l[4900]);
    t.off (60);
    t.run (12000);
    CHECK (std::abs (t.l[4799] - 0.25f) < 0.001f && t.l[9700] == 0.0f && t.player.idle(), "release: %f", t.l[4799]);
    // Released during the attack: from where it was, in the same time.
    t.on (60);
    t.run (2400);
    const float from = t.l.back();
    t.off (60);
    t.run (12000);
    CHECK (std::abs (t.l[0] - from) < 0.001f && std::abs (t.l[4799] - from / 2) < 0.001f && t.player.idle(), "release during the attack");
    CHECK (t.player.tailSeconds() == 0.0, "a tail with nothing playing");

    // The host's block size makes no difference.
    std::vector<float> whole;
    for (const int size : { 4800, 4096, 480, 37, 1 })
    {
        t.silence();
        t.on (60);
        std::vector<float> all;
        while (all.size() < 4800)
        {
            t.run (std::min (size, 4800 - (int) all.size()));
            all.insert (all.end(), t.l.begin(), t.l.end());
        }
        if (whole.empty())
            whole = all;
        float worst = 0.0f;
        for (size_t i = 0; i < all.size(); ++i)
            worst = std::max (worst, std::abs (all[i] - whole[i]));
        CHECK (worst < 1.0e-5f, "blocks of %d differ by %f", size, worst);
    }
}

//==============================================================================
void ledger()
{
    Rig t;
    t.zone (constant (0.1f));
    t.controls.shape.amp.releaseMs = 1.0f;
    t.publish();
    auto count = [&] {
        t.run (480);
        return t.player.getSounding();
    };
    t.on (60);
    t.run (4800);
    t.on (60);
    CHECK (count() == 2, "repeated notes");
    t.off (60);
    CHECK (count() == 1 && t.player.getLedger().size() == 1, "one note-off, one note");
    t.off (60, 2);
    CHECK (count() == 1, "a note-off on another channel");
    t.on (60, 0);
    CHECK (count() == 0, "velocity 0 isn't a note-off");
    t.off (60);
    CHECK (t.player.getLedger().size() == 0, "an extra note-off");

    // Oldest first. The second note has another level.
    t.model.zones[0].velocity = { 1, 63, 0, 0 };
    t.zone (constant (0.2f)).velocity = { 64, 127, 0, 0 };
    t.publish();
    t.on (60, 10);
    t.on (60, 100);
    t.off (60);
    CHECK (near (t.steady(), 0.2f), "the newer note was released first");
    t.silence();

    // A note that plays nothing still takes part, or its note-off would release another.
    t.model.zones[1].velocity.lo = 100;
    t.publish();
    t.on (60, 80); // nothing
    t.on (60, 10);
    t.off (60);
    CHECK (count() == 1, "the silent note's note-off released another");
    t.off (60);
    CHECK (count() == 0, "never released");

    // The pedal, per channel.
    auto pedal = [&] (int ch, bool down) { t.block (0, [&] { t.player.setPedal (ch, down); }); };
    pedal (1, true);
    t.on (60, 10);
    t.on (62, 10, 2);
    t.off (60);
    t.off (62, 2);
    CHECK (count() == 1, "the pedal holds its own channel's notes");
    t.on (64, 10);
    pedal (1, false);
    CHECK (count() == 1, "pedal up releases what it held, and only that");
    t.off (64);
    CHECK (count() == 0 && t.player.getLedger().size() == 0, "after the pedal");

    // All notes off: held and pedalled notes of one channel, with their release. All sound off: at once.
    t.controls.shape.amp.releaseMs = 1000.0f;
    pedal (1, true);
    for (const int ch : { 1, 1, 2 })
        t.on (60, 10, ch);
    t.run (480);
    t.off (60);
    t.block (0, [&] { t.player.allNotesOff (1); });
    const int ringing = count();
    CHECK (ringing == 3 && t.player.getLedger().size() == 1, "all notes off: %d voices, %d notes", ringing, t.player.getLedger().size());
    t.run (48000);
    CHECK (t.player.getSounding() == 1, "after the release");
    t.on (61, 10);
    t.block (0, [&] { t.player.allSoundOff (1); });
    t.run (150);
    CHECK (t.player.getSounding() == 1 && t.player.getLedger().size() == 1, "all sound off");
    t.off (61); // late
    t.block (0, [&] { t.player.allNotesOff (0); });
    t.run (49000);
    CHECK (t.player.idle() && t.player.getLedger().size() == 0, "all channels");
    pedal (1, false);

    // A host that never sends note-offs: once the ledger is full of notes that ended long ago, new ones
    // still play, and a late note-off of an old one doesn't end a new one.
    t.controls.shape.amp.releaseMs = 1.0f;
    t.model.zones[0].end = 100;
    t.publish();
    for (int i = 0; i < Ledger::kSize; ++i)
    {
        t.on (i % 100, 10);
        t.run (200);
    }
    CHECK (t.player.getLedger().size() == Ledger::kSize && t.player.getSounding() == 0, "setting up");
    t.model.zones[0].end = -1;
    t.publish();
    t.on (0, 10);
    CHECK (count() == 1 && t.player.getRejectedNotes() == 0, "a full ledger blocks new notes");
    for (int i = 0; i < 3; ++i) // three old notes on this key, one of them evicted
        t.off (0);
    CHECK (count() == 1, "an old note-off ended a new note");
    t.off (0);
    CHECK (count() == 0, "its own note-off doesn't");

    // Full of notes that still sound: the new one is refused, and nothing held is disturbed.
    Ledger full;
    bool right = true;
    for (int i = 0; i < Ledger::kSize; ++i)
        right = right && full.add (i % 16, i / 16, (Ledger::Trigger) i + 1);
    CHECK (right && ! full.add (3, 99, 1000) && full.noteOff (3, 99) == 0, "a note too many");
    for (int i = 0; i < Ledger::kSize; ++i)
        right = right && full.noteOff (i % 16, i / 16) == (Ledger::Trigger) i + 1;
    CHECK (right && full.size() == 0 && full.add (3, 99, 1001), "the refused note damaged the others");

    // At random, against a plain model of the same rules.
    std::mt19937 rng (5);
    Ledger led;
    std::map<int, std::vector<Ledger::Trigger>> held;
    Ledger::Trigger last = 0;
    int wrong = 0;
    for (int i = 0; i < 200000; ++i)
    {
        const int ch = (int) (rng() % 2), note = (int) (rng() % 5);
        auto& q = held[ch * 128 + note];
        if (rng() % 2 == 0 && led.size() < 200)
        {
            led.add (ch, note, ++last);
            q.push_back (last);
            continue;
        }
        const auto want = q.empty() ? 0 : q.front();
        if (! q.empty())
            q.erase (q.begin());
        wrong += led.noteOff (ch, note) == want ? 0 : 1;
    }
    CHECK (wrong == 0, "%d note-offs went to the wrong note", wrong);
}

void stealing()
{
    for (const double rate : { 48000.0, 96000.0, 192000.0 })
    {
        Rig t (rate);
        t.controls.shape.amp.releaseMs = 4000.0f;
        const int limit = rate > 96000.0 ? 32 : 64, notes = limit / 8;
        for (int i = 0; i < 8; ++i)
        {
            auto& z = t.zone (constant (0.01f), i < 5 ? 0 : 64, 127); // five zones below key 64, eight from there up
            z.loop = true;
        }
        t.publish();
        CHECK (t.player.getVoiceLimit() == limit, "limit");
        for (int i = 0; i < notes; ++i)
            t.on (64 + i);
        t.run (480);
        CHECK (t.player.getSounding() == limit && t.player.getStolenNotes() == 0, "a full pool");
        t.off (66); // a released note goes before older ones that are held
        t.on (80);
        CHECK (t.player.getSounding() == limit && t.player.getStolenNotes() == 1, "stealing a released note");
        t.on (20); // five zones, for the oldest held note's eight
        CHECK (t.player.getSounding() == limit - 3 && t.player.getStolenNotes() == 2, "a whole note goes: %d voices", t.player.getSounding());
        t.controls.shape.amp.releaseMs = 1.0f;
        t.off (64); // the stolen one
        t.run (4800);
        CHECK (t.player.getSounding() == limit - 3, "a stolen note's note-off released another");
        t.off (65);
        t.run (4800);
        CHECK (t.player.getSounding() == limit - 11, "the next note is still there to release: %d voices", t.player.getSounding());
    }
    {
        // A held full-scale note is taken away between two samples: no click.
        Rig t;
        t.zone (constant (1.0f), 0, 0);
        for (int i = 0; i < 8; ++i)
            t.zone (constant (0.0f), 1, 127);
        t.publish();
        t.on (0);
        t.run (4800);
        for (int i = 1; i <= 8; ++i)
            t.on (i);
        CHECK (t.player.getStolenNotes() == 1, "not stolen");
        t.run (960);
        float jump = std::abs (t.l[0] - 1.0f);
        for (size_t i = 1; i < t.l.size(); ++i)
            jump = std::max (jump, std::abs (t.l[i] - t.l[i - 1]));
        CHECK (jump < 0.03f && std::abs (t.l.back()) < 0.001f, "stealing clicks: a step of %f", jump);
    }
    {
        Rig t; // more than eight zones: the quietest go, and are counted
        for (int i = 0; i < 12; ++i)
            t.zone (constant (0.01f)).velocity = { 1, 127, i < 4 ? 126 : 0, 0 };
        t.publish();
        const float sum = t.play (60, 100);
        CHECK (near (sum, 0.08f) && t.player.getDroppedZones() == 4, "the eight loudest: %f, %d left out", sum, (int) t.player.getDroppedZones());
    }
}

// Random notes, edits and settings: nothing allocated, nothing out of bounds, everything let go.
void torture()
{
    std::mt19937 rng (11);
    auto below = [&] (int n) { return (int) (rng() % (unsigned) n); };
    Rig t;
    for (int i = 0; i < 40; ++i)
    {
        auto& z = t.zone (makeAudio (200 + below (30000), 8000.0 + below (184000), [&] (int) { return (float) below (2001) / 1000.0f - 1.0f; }, below (4)));
        z.key = { below (64), 64 + below (64), below (20), below (20) };
        z.velocity = { 1 + below (60), 61 + below (67), below (20), below (20) };
        z.tracking = (float) below (3);
        z.root = below (128);
        z.roundRobin = (Id) below (3);
        z.mappingGroup = (Id) below (3);
        z.reverse = below (2) == 0;
        z.loop = below (2) == 0;
        z.start = below (100);
        z.loopStart = below (150);
        z.loopEnd = below (2) == 0 ? -1 : 150 + below (400);
        z.pingPong = below (3) == 0;
        z.loopFade = below (2) == 0 ? 0.0f : (float) below (101) / 100.0f;
        z.oneShot = below (5) == 0;
        z.select = { (float) below (50) / 100.0f, (float) (50 + below (51)) / 100.0f, (float) below (50) / 100.0f, (float) below (50) / 100.0f };
    }
    t.publish();
    bool sane = true;
    float peak = 0.0f;
    for (int b = 0; b < 4000; ++b)
    {
        if (b % 7 == 0)
        {
            auto& z = t.model.zones[(size_t) below (40)];
            z.gainDb = (float) (below (12) - 12);
            z.mute = below (5) == 0;
            t.publish();
        }
        t.controls = { (float) below (100) / 100.0f, (float) below (101) / 100.0f, (float) (below (481) - 240) / 10.0f };
        t.controls.shape.amp.attackMs = (float) (1 + below (20));
        t.controls.shape.amp.releaseMs = (float) (1 + below (300));
        t.controls.live = b / 500 % 2 == 1;
        t.controls.mono = below (20) == 0;
        t.controls.glideMs = below (2) == 0 ? 0.0f : (float) below (500);
        const int size = 1 + below (300), events = below (6);
        t.block (size, [&] {
            for (int e = 0; e < events; ++e)
            {
                const int kind = below (12), ch = 1 + below (3);
                if (below (8) == 0)
                    t.player.setBend (ch, (float) (below (2001) - 1000) / 1000.0f);
                if (kind == 0)
                    t.player.setPedal (ch, below (2) == 0);
                else if (kind == 1 && below (10) == 0)
                    t.player.allNotesOff (below (4));
                else if (kind == 2 && below (10) == 0)
                    t.player.allSoundOff (ch);
                else if (kind < 6)
                    t.player.noteOff (ch, below (128));
                else
                    t.player.noteOn (ch, below (128), below (128));
            }
        });
        for (const float v : t.l)
        {
            sane = sane && std::isfinite (v);
            peak = std::max (peak, std::abs (v));
        }
        sane = sane && t.player.getSounding() <= kMaxVoices && t.player.getLedger().size() <= Ledger::kSize;
    }
    CHECK (sane && peak > 0.1f && peak < 100.0f && t.player.getStolenNotes() > 0, "peak %f, %d stolen", peak, (int) t.player.getStolenNotes());
    t.controls.shape.amp.releaseMs = 1.0f;
    t.block (64, [&] { t.player.allNotesOff(); }); // one-shots don't end by themselves soon enough
    t.silence();
    CHECK (t.player.idle() && t.player.getLedger().size() == 0, "something went on sounding");
    int pins = 0;
    for (const auto& [id, a] : t.audio)
        pins += a != nullptr ? a->pins.load() : 0;
    CHECK (pins == 0, "%d pins left", pins);
}

//==============================================================================
juce::File dir;

bool settle (Instrument& m)
{
    const auto start = juce::Time::getMillisecondCounterHiRes();
    for (int quiet = 0; quiet < 3; juce::Thread::sleep (1))
    {
        m.update (48000.0);
        quiet = m.getRegistry().isBusy() ? 0 : quiet + 1;
        if (juce::Time::getMillisecondCounterHiRes() - start > 60000.0)
            return false;
    }
    return true;
}

// One note is held throughout, while the instrument is edited, its samples are replaced and other notes
// come and go: with the real registry, and the player on a thread of its own, as in the plug-in.
void editWhileHolding (int edits)
{
    constexpr int frames = 20000;
    constexpr int64_t fileBytes = (int64_t) frames * 2 * 4;
    std::vector<juce::File> files;
    for (int i = 0; i < 6; ++i)
    {
        files.push_back (dir.getChildFile ("hold" + juce::String (i) + ".wav"));
        juce::AudioBuffer<float> buf (2, frames);
        for (int k = 0; k < frames; ++k)
            for (int c = 0; c < 2; ++c)
                buf.setSample (c, k, 0.05f * (float) (i + 1)); // each file has one level
        std::unique_ptr<juce::OutputStream> out = std::make_unique<juce::FileOutputStream> (files.back());
        auto w = juce::WavAudioFormat().createWriterFor (out, juce::AudioFormatWriterOptions {}.withSampleRate (48000.0).withNumChannels (2).withBitsPerSample (24));
        CHECK (w != nullptr && w->writeFromAudioSampleBuffer (buf, 0, frames), "can't write a file");
    }
    Instrument m;
    const auto in = m.importFiles ({ files[0], files[1], files[2] });
    for (int i = 0; i < 203; ++i) // a snapshot of a realistic size
    {
        Zone z;
        z.asset = in.assets[(size_t) std::min (i, 2)];
        z.key = i == 0 ? Range { 0, 0, 0, 0 } : i < 3 ? Range { 1, 99, 0, 0 } : Range { 100, 100, 0, 0 };
        z.tracking = 0.0f;
        z.loop = true;
        m.addZone (z);
    }
    CHECK (settle (m), "never loaded");
    const std::weak_ptr<const PreparedAsset> heldAudio = m.getAudio (in.assets[0]);

    Player player;
    player.prepare (48000.0);
    std::atomic<bool> quit { false }, letGo { false };
    std::atomic<long> blocks { 0 };
    std::atomic<int> wrong { 0 };
    std::thread audio ([&] {
        std::mt19937 rng (3);
        std::array<float, 64> l {}, r {};
        Controls c;
        c.shape.amp.releaseMs = 1.0f;
        bool released = false;
        for (long b = 0; ! quit; ++b)
        {
            l.fill (0.0f);
            r.fill (0.0f);
            counting = true;
            player.begin (m.snapshots(), c);
            if (b == 0)
                player.noteOn (1, 0, 100);
            if (letGo && ! released)
            {
                player.allNotesOff();
                released = true;
            }
            if (! released && b % 3 == 0)
                player.noteOn (2, 1 + (int) (rng() % 90), 100);
            if (! released && b % 3 == 1)
                for (int n = 1; n <= 90; ++n)
                    player.noteOff (2, n);
            player.render (l.data(), r.data(), 64);
            player.end (m.snapshots());
            counting = false;
            // The held file's own level at least, whatever else plays: not silence, not freed memory.
            if (! released && b > 10 && (! (l[63] > 0.0499f) || l[63] > 10.0f))
                ++wrong;
            blocks = b + 1;
            std::this_thread::yield();
        }
        player.reset();
    });
    auto waitBlocks = [&] (long n) {
        for (const long until = blocks + n; blocks < until;)
            std::this_thread::yield();
    };

    size_t mostSnapshots = 0;
    int64_t mostBytes = 0;
    waitBlocks (20);
    for (int e = 0; e < edits; ++e)
    {
        auto z = m.getModel().zones[(size_t) (3 + e % 200)];
        z.pan = (float) (e % 100) / 100.0f;
        m.setZone (z);
        if (e % 50 == 0) // every sample is replaced in turn, the held one too
            m.relink (in.assets[(size_t) (e / 50 % 3)], files[(size_t) (e / 50 % 6)]);
        m.update (48000.0);
        mostSnapshots = std::max (mostSnapshots, m.snapshots().count());
        mostBytes = std::max (mostBytes, m.getRegistry().getPool().inUse());
        if (e % 4 == 0)
            waitBlocks (1);
    }
    CHECK (settle (m), "never settled");
    waitBlocks (5);
    CHECK (wrong == 0, "the held note was wrong in %d blocks", wrong.load());
    CHECK (! heldAudio.expired(), "the held note's audio was freed");
    CHECK (mostSnapshots <= 16, "%d snapshots at once", (int) mostSnapshots);
    CHECK (mostBytes <= fileBytes * 16, "up to %lld bytes for three files", (long long) mostBytes);
    letGo = true;
    waitBlocks (100);
    CHECK (settle (m) && m.snapshots().count() == 1, "old snapshots left");
    CHECK (m.getRegistry().getPool().inUse() <= fileBytes * 3, "%lld bytes left for three files", (long long) m.getRegistry().getPool().inUse());
    quit = true;
    audio.join();
    std::printf ("   %d edits, %ld blocks, at most %d snapshots and %.1f MiB\n", edits, blocks.load(), (int) mostSnapshots, (double) mostBytes / 1048576.0);
}

//==============================================================================
// Every voice on a sample of its own, between one and two frames a step: the longer kernel.
void bench()
{
    using Clock = std::chrono::steady_clock;
    juce::Process::setPriority (juce::Process::HighPriority);
    std::mt19937 rng (1);
    std::vector<PreparedPtr> audio;
    for (int i = 0; i < 64; ++i)
        audio.push_back (makeAudio (400000, 48000.0, [&] (int) { return (float) (rng() % 2000) / 1000.0f - 1.0f; }));
    const char* kinds[] = { "idle", "all voices", "all voices + filters", "stealing every block" };
    for (const double rate : { 48000.0, 96000.0, 192000.0 })
        for (const int size : { 32, 64, 512, 4096 })
            for (int kind = 0; kind < 4; ++kind)
            {
                Rig t (rate);
                for (int i = 0; i < 64; ++i)
                {
                    auto& z = t.zone (audio[(size_t) i], i / 8, i / 8);
                    z.loop = true;
                    z.start = (int) (rng() % 100000);
                }
                t.controls.pitch = (float) (12.0 * std::log2 (1.7 * rate / 48000.0));
                t.publish();
                const int voices = t.player.getVoiceLimit();
                if (kind == 1 || kind == 2)
                    for (int k = 0; k < voices / 8; ++k)
                        t.on (k);
                std::vector<chop::detail::Svf> filters ((size_t) voices * 2); // what a filter a voice will add
                std::vector<double> load;
                std::vector<float> l ((size_t) size), r ((size_t) size);
                volatile float sink = 0.0f;
                for (int b = 0; b < (int) (rate * 8 / size); ++b)
                {
                    const auto start = Clock::now();
                    std::fill (l.begin(), l.end(), 0.0f);
                    std::fill (r.begin(), r.end(), 0.0f);
                    t.player.begin (t.channel, t.controls);
                    if (kind == 3)
                        t.player.noteOn (1, b % 8, 100);
                    t.player.render (l.data(), r.data(), size);
                    t.player.end (t.channel);
                    if (kind == 2)
                        for (auto& f : filters)
                        {
                            float lo = 0.0f, hi = 0.0f, sum = 0.0f;
                            for (int i = 0; i < size; ++i)
                            {
                                f.tick (l[(size_t) i], 0.2f, 1.2f, lo, hi);
                                sum += lo;
                            }
                            sink = sum;
                        }
                    load.push_back (std::chrono::duration<double> (Clock::now() - start).count() / (size / rate) * 100.0);
                }
                double mean = 0.0;
                int late = 0;
                for (const double x : load)
                {
                    mean += x / (double) load.size();
                    late += x > 100.0 ? 1 : 0;
                }
                std::sort (load.begin(), load.end());
                std::printf ("%6.0f Hz, blocks of %4d, %2d voices, %-20s  mean %5.1f %%  p99.9 %5.1f %%  worst %6.1f %%  late %d of %d\n", rate, size, voices, kinds[kind], mean,
                             load[(size_t) ((double) load.size() * 0.999)], load.back(), late, (int) load.size());
            }
}
} // namespace

int main (int argc, char** argv)
{
    std::setvbuf (stdout, nullptr, _IONBF, 0);
    if (argc > 1 && std::strcmp (argv[1], "--bench") == 0)
    {
        bench();
        return 0;
    }
    juce::ScopedJuceInitialiser_GUI gui;
    dir = juce::File::createTempFile ("flayr-chop-engine");
    dir.createDirectory();
    chop::setSampleLibraryFolderForTests (dir.getChildFile ("Samples"));
    const std::pair<const char*, void (*)()> tests[] = { { "mapping", mapping }, { "crossfades", crossfades }, { "roundRobin", roundRobin }, { "audition", audition }, { "pitch", pitch },
                                                         { "quality", quality }, { "ranges", ranges }, { "envelope", envelope }, { "ledger", ledger },
                                                         { "stealing", stealing }, { "torture", torture } };
    for (const auto& [name, test] : tests)
    {
        std::printf ("-- %s\n", name);
        test();
    }
    std::printf ("-- editWhileHolding\n");
    editWhileHolding (argc > 1 ? std::atoi (argv[1]) : 20000);
#if defined(CHOP_MSAMPLER_COUNTING_UNAVAILABLE)
    (void) allocations.load(); // nothing is counted in this build; see the note above the overrides
    std::printf ("-- allocation counting unavailable under ThreadSanitizer (covered by plain and ASan/UBSan builds)\n");
#else
    CHECK (allocations == 0, "%d allocations or frees on the audio path", allocations.load());
#endif
    dir.deleteRecursively();
    std::printf ("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
