// The multisampler without its audio engine (Source/msampler): names and limits, loading files into one
// bounded memory pool, snapshots and what they keep alive, and the saved state. The last part goes
// through the real processor: whatever the multisampler's state holds, the chopper opens as before.
#include "PluginProcessor.h"

#include <cmath>
#include <cstdio>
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

namespace
{
juce::File dir;
constexpr double kPi = 3.14159265358979323846;
#if JUCE_WINDOWS
constexpr bool kWindows = true;
#else
constexpr bool kWindows = false;
#endif

double now() { return juce::Time::getMillisecondCounterHiRes(); }

// A tone (a different one per `seed`, so every file has its own contents).
juce::File writeTone (const juce::String& name, int seed, int frames, double rate = 44100.0, int channels = 2, double hz = 0.0)
{
    const auto f = dir.getChildFile (name);
    f.getParentDirectory().createDirectory();
    f.deleteFile();
    juce::AudioBuffer<float> buf (channels, frames);
    for (int c = 0; c < channels; ++c)
        for (int i = 0; i < frames; ++i)
            buf.setSample (c, i, 0.5f * (float) std::sin (2.0 * kPi * (hz > 0.0 ? hz : 200.0 + seed) * i / rate + c));
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::FileOutputStream> (f);
    auto w = wav.createWriterFor (stream, juce::AudioFormatWriterOptions {}.withSampleRate (rate).withNumChannels (channels).withBitsPerSample (24));
    CHECK (w != nullptr && w->writeFromAudioSampleBuffer (buf, 0, frames), "couldn't write %s", name.toRawUTF8());
    return f;
}

constexpr int64_t pcmBytes (int frames, int channels) { return (int64_t) frames * channels * 4; }
constexpr int64_t kScratch = 2 * 65536 * 4; // what reading a file needs on top

// As the processor's timer does, until every file (and every lower-rate copy) is in.
bool settle (Instrument& m, double hostRate = 48000.0, double seconds = 60.0)
{
    const auto end = now() + seconds * 1000.0;
    for (int quiet = 0; quiet < 3;)
    {
        m.update (hostRate);
        quiet = m.getRegistry().isBusy() ? 0 : quiet + 1;
        juce::Thread::sleep (2);
        if (now() > end)
            return false;
    }
    return true;
}

Id addZoneFor (Instrument& m, Id asset, int lo = 0, int hi = 127)
{
    Zone z;
    z.asset = asset;
    z.key.lo = lo;
    z.key.hi = z.root = hi; // never pitched up, so no lower-rate copies: those have a test of their own
    return m.addZone (z);
}

const PlayZone* playZone (const Snapshot* s, Id id) { return s != nullptr ? find (s->zones, id) : nullptr; }

int zonesOn (const Snapshot* s, int key) { return s != nullptr ? (int) s->zonesOfKey[(size_t) key].count() : -1; }

//==============================================================================
void names()
{
    const std::string one = "a", two = "\xd0\x96", three = "\xe6\x97\xa5", four = "\xf0\x9f\x8e\xb9"; // a, Zhe, sun, keyboard
    for (const auto& unit : { one, two, three, four })
        for (int lead = 0; lead < 4; ++lead) // every way a character can straddle the limit
        {
            std::string s ((size_t) lead, 'x');
            while (s.size() < 300)
                s += unit;
            const auto cut = cleanName (s, "?");
            CHECK (isValidUtf8 (cut) && cut.size() <= (size_t) kMaxNameBytes && cut.size() + unit.size() > (size_t) kMaxNameBytes
                       && s.compare (0, cut.size(), cut) == 0 && (cut.size() - (size_t) lead) % unit.size() == 0,
                   "a %d-byte character was cut (lead %d, %d bytes left)", (int) unit.size(), lead, (int) cut.size());
        }
    const std::string full ((size_t) kMaxNameBytes, 'n');
    CHECK (cleanName (full, "?") == full && cleanName ("", "?").empty(), "a name that fits was changed");
    CHECK (cleanName ("a\nb\tc", "?") == "a b c", "control characters");
    for (const std::string bad : { std::string ("\xff"), std::string ("a\x80"), std::string ("\xc0\xaf"), std::string ("\xe6\x97"), std::string ("\xed\xa0\x80"),
                                   std::string ("\xf4\x90\x80\x80"), std::string ("\xf0\x80\x80\x80"), std::string ("a\0b", 3) })
        CHECK (! isValidUtf8 (bad) && cleanName (bad, "Zone") == "Zone", "invalid UTF-8 accepted");

    // A long non-Latin file name is shortened for display only.
    juce::String longName;
    for (int i = 0; i < 60; ++i)
        longName << juce::String::fromUTF8 (three.c_str());
    const auto f = writeTone (longName + ".wav", 1, 4000);
    Instrument m;
    const auto in = m.importFiles ({ f });
    CHECK (in.assets.size() == 1 && in.rejected.isEmpty(), "import");
    const auto& a = m.getModel().assets.front();
    CHECK (a.name.size() == 96 && isValidUtf8 (a.name), "display name: %d bytes", (int) a.name.size());
    CHECK (juce::String::fromUTF8 (a.path.c_str()) == f.getFullPathName(), "the path was changed");
    CHECK (settle (m) && m.statusOf (a.id).state == LoadState::Ready, "never loaded: %s", m.statusOf (a.id).message.toRawUTF8());
}

void editing()
{
    Instrument m;
    Zone z;
    z.asset = 77; // none of these exist
    z.uiGroup = z.mappingGroup = z.roundRobin = z.layer = 5;
    z.key = { 90, 20, 500, -4 };
    z.velocity = { 0, 300, 0, 0 };
    z.select = { NAN, INFINITY, -1.0f, 9.0f };
    z.cents = NAN;
    z.semis = 99.0f;
    z.gainDb = 1.0e30f;
    z.pan = -INFINITY;
    z.tracking = -5.0f;
    z.start = -100;
    z.end = std::numeric_limits<int64_t>::max();
    const auto id = m.addZone (z);
    const auto* c = find (m.getModel().zones, id);
    CHECK (c != nullptr && c->asset == 0 && c->uiGroup == 0 && c->mappingGroup == 0 && c->roundRobin == 0 && c->layer == 0, "dangling references kept");
    CHECK (c->key.lo == 90 && c->key.hi == 90 && c->key.fadeIn == 0 && c->velocity.lo == 1 && c->velocity.hi == 127, "ranges");
    CHECK (c->select.lo == 0.0f && c->select.hi == 1.0f && c->select.fadeIn == 0.0f && c->select.fadeOut == 1.0f, "select range");
    CHECK (c->semis == 24.0f && c->cents == 0.0f && c->gainDb == 24.0f && c->pan == 0.0f && c->tracking == 0.0f && c->start == 0 && c->end == kMaxFrame, "values");

    for (int i = 1; i < kMaxZones; ++i)
        CHECK (m.addZone ({}) != 0, "zone %d refused", i);
    CHECK (m.addZone ({}) == 0, "more than %d zones", kMaxZones);
    const auto last = m.getModel().zones.back().id;
    m.removeZones ({ last, id });
    CHECK (m.addZone ({}) == last + 1, "a zone ID was reused");
    for (int kind = 0; kind < kGroupKinds; ++kind)
    {
        for (int i = 0; i < kMaxGroups; ++i)
            CHECK (m.addGroup ((GroupKind) kind, "g") == (Id) i + 1, "group IDs");
        CHECK (m.addGroup ((GroupKind) kind, "g") == 0, "more than %d groups", kMaxGroups);
    }
    auto member = m.getModel().zones.front();
    member.layer = 3;
    member.uiGroup = 3;
    CHECK (m.setZone (member), "setZone");
    m.removeGroup (GroupKind::Layer, 3);
    CHECK (m.getModel().zones.front().layer == 0 && m.getModel().zones.front().uiGroup == 3, "removing a layer touched another kind of group");
    const auto before = m.getRevision();
    CHECK (m.setZone (m.getModel().zones.front()) && m.getRevision() == before, "an edit that changes nothing counts as one");
}

//==============================================================================
void loading()
{
    const int frames = 30000;
    const auto stereo = writeTone ("in/stereo.wav", 1, frames), mono = writeTone ("in/mono.wav", 2, frames, 48000.0, 1);
    const auto twin = dir.getChildFile ("in/other name.wav");
    stereo.copyFileTo (twin);
    const auto damaged = dir.getChildFile ("in/damaged.wav");
    damaged.replaceWithText ("RIFF nothing much");
    const auto text = dir.getChildFile ("in/notes.txt");
    text.replaceWithText ("hello");
    const auto gone = dir.getChildFile ("in/gone.wav");

    Instrument m;
    const auto in = m.importFiles ({ stereo, mono, twin, damaged, text, gone });
    CHECK (in.assets.size() == 5 && in.rejected.size() == 1 && in.rejected[0].startsWith ("notes.txt"), "what can't be audio is refused by name");
    if (in.assets.size() != 5)
        return;
    const auto zone = addZoneFor (m, in.assets[0]);
    const auto zone2 = addZoneFor (m, in.assets[0], 40, 50);
    CHECK (settle (m), "never finished");
    auto state = [&] (int i) { return m.statusOf (in.assets[(size_t) i]).state; };
    CHECK (state (0) == LoadState::Ready && state (1) == LoadState::Ready && state (2) == LoadState::Ready, "good files didn't load");
    CHECK (state (3) == LoadState::Failed && m.statusOf (in.assets[3]).message.contains ("damaged.wav"), "damaged file: %s", m.statusOf (in.assets[3]).message.toRawUTF8());
    CHECK (state (4) == LoadState::Missing && m.statusOf (in.assets[4]).message.contains (gone.getFullPathName()), "missing file: %s", m.statusOf (in.assets[4]).message.toRawUTF8());
    CHECK (m.progressOf (in.assets[0]) == 1.0f, "progress of a loaded file");

    const auto a = m.getAudio (in.assets[0]), b = m.getAudio (in.assets[1]);
    CHECK (a != nullptr && a->decoded->pcm.frames() == frames && a->decoded->rate == 44100.0 && a->decoded->channels == 2, "not at the file's own rate");
    CHECK (b != nullptr && b->decoded->rate == 48000.0 && b->decoded->channels == 1 && b->decoded->pcm.samples.r.empty()
               && b->decoded->pcm.left() == b->decoded->pcm.right(),
           "mono keeps two channels");
    CHECK (std::abs (a->decoded->pcm.left()[1234] - 0.5f * (float) std::sin (2.0 * kPi * 201.0 * 1234 / 44100.0)) < 1.0e-4f, "samples changed");
    CHECK (a->decoded->overviewMin.size() == (size_t) kOverviewPoints && b->decoded->overviewMax.size() == (size_t) kOverviewPoints, "overview");
    CHECK (a == m.getAudio (in.assets[2]), "identical files aren't shared");
    const auto* s = m.snapshots().latest();
    CHECK (playZone (s, zone) != nullptr && playZone (s, zone)->audio == a.get() && playZone (s, zone2)->audio == a.get() && s->owned.size() == 1, "two zones, one prepared asset");
    CHECK (m.getRegistry().getPool().inUse() == pcmBytes (frames, 2) + pcmBytes (frames, 1), "pool: %lld bytes", (long long) m.getRegistry().getPool().inUse());
    // Files load one at a time: the most ever in use is the first result plus the second file as read.
    CHECK (m.getRegistry().getPool().highest() == pcmBytes (frames, 2) + pcmBytes (frames, 2) + kScratch, "peak: %lld bytes", (long long) m.getRegistry().getPool().highest());

    // A name of its own for each, whatever is shared.
    CHECK (find (m.getModel().assets, in.assets[2])->name == "other name", "asset name");
    CHECK (! m.removeAsset (in.assets[0]), "an asset in use was removed");
    m.removeZones ({ zone, zone2 });
    CHECK (m.removeAsset (in.assets[0]) && m.getAudio (in.assets[2]) == a, "removing one of two took the shared audio");

    // Relinking brings the missing one in under the same ID.
    const auto late = addZoneFor (m, in.assets[4]);
    m.update (48000.0);
    CHECK (zonesOn (m.snapshots().latest(), 60) == 0 && m.getIssues().size() == 1 && m.getIssues()[0].issue == Issue::NoAsset, "a zone without audio can be played");
    CHECK (m.relink (in.assets[4], mono) && settle (m), "relink");
    CHECK (state (4) == LoadState::Ready && m.getAudio (in.assets[4]) == b && playZone (m.snapshots().latest(), late)->audio == b.get(), "relinked zone has no audio");
    CHECK (zonesOn (m.snapshots().latest(), 60) == 1 && m.getIssues().empty(), "relinked zone can't be played");

    // One asset per file, however often it is imported; distinct files still stop at the limit.
    Instrument many;
    juce::Array<juce::File> files;
    for (int i = 0; i < kMaxAssets + 2; ++i)
        files.add (mono);
    const auto lots = many.importFiles (files);
    CHECK (lots.assets.size() == (size_t) kMaxAssets + 2 && lots.rejected.isEmpty()
               && std::all_of (lots.assets.begin(), lots.assets.end(), [&] (Id id) { return id == lots.assets.front(); }),
           "one file imported %d times is one asset, reused", kMaxAssets + 2);
    Instrument capped;
    juce::Array<juce::File> manyFiles;
    for (int i = 0; i < kMaxAssets + 2; ++i)
        manyFiles.add (writeTone ("many/" + juce::String (i) + ".wav", 900 + i, 4800, 48000.0, 1, 300.0));
    const auto cappedImport = capped.importFiles (manyFiles);
    CHECK (cappedImport.assets.size() == (size_t) kMaxAssets && cappedImport.rejected.size() == 2, "more than %d distinct samples", kMaxAssets);
    CHECK (settle (many) && many.getRegistry().getPool().inUse() == pcmBytes (frames, 1), "%d copies of one file take %lld bytes", kMaxAssets,
           (long long) many.getRegistry().getPool().inUse());
}

void memory()
{
    const int frames = 100000;
    const auto one = pcmBytes (frames, 2);
    std::vector<juce::File> files;
    for (int i = 0; i < 8; ++i)
        files.push_back (writeTone ("mem/" + juce::String (i) + ".wav", 10 + i, frames));
    {
        // Room for two. The third is refused by name; what is loaded stays, and so does its path.
        Instrument m (one * 2 + kScratch);
        const auto in = m.importFiles ({ files[0], files[1], files[2] });
        for (const auto id : in.assets)
            addZoneFor (m, id);
        CHECK (settle (m), "never finished");
        const auto third = m.statusOf (in.assets[2]);
        CHECK (m.getAudio (in.assets[0]) && m.getAudio (in.assets[1]) && third.state == LoadState::NoRoom && third.message.contains ("2.wav"), "over the pool: %s", third.message.toRawUTF8());
        CHECK (m.getRegistry().getPool().highest() <= one * 2 + kScratch, "the pool was exceeded");
        CHECK (m.getModel().zones.size() == 3 && m.getModel().zones[2].asset == in.assets[2] && ! find (m.getModel().assets, in.assets[2])->path.empty(), "the zone lost its sample");
        // Making room and trying again is enough.
        m.removeZones ({ m.getModel().zones[0].id });
        CHECK (m.removeAsset (in.assets[0]) && m.reload (in.assets[2]) && settle (m) && m.getAudio (in.assets[2]) != nullptr, "retry after making room");
    }
    {
        // One full project after another, with nothing processing audio and with a block still running.
        for (const bool reading : { false, true })
        {
            Instrument m (one * 4 + kScratch), next (one * 4 + kScratch);
            addZoneFor (m, m.importFiles ({ files[0], files[1], files[2], files[3] }).assets[0]);
            addZoneFor (next, next.importFiles ({ files[4], files[5], files[6], files[7] }).assets[0]);
            CHECK (settle (m) && settle (next), "never finished");
            const auto state = next.saveState();
            if (reading)
                m.snapshots().begin();
            m.restoreState (state);
            for (int i = 0; i < 10; ++i)
            {
                m.update (48000.0);
                juce::Thread::sleep (10);
            }
            if (reading)
            {
                CHECK (m.getRegistry().numRetired() > 0, "audio freed while a block reads it");
                m.snapshots().end();
            }
            CHECK (settle (m), "never finished");
            for (const auto& a : m.getModel().assets)
                CHECK (m.statusOf (a.id).state == LoadState::Ready, "a project that fits was refused: %s", m.statusOf (a.id).message.toRawUTF8());
            CHECK (m.getRegistry().getPool().inUse() == one * 4 && m.getRegistry().numRetired() == 0 && m.snapshots().count() == 1, "the last project is still in memory");
        }
    }
    {
        // A voice pins what it plays. It outlives its zone, its asset and its snapshot, and nothing else does.
        Instrument m (one * 8);
        const auto in = m.importFiles ({ files[0], files[1] });
        const auto z = addZoneFor (m, in.assets[0]);
        addZoneFor (m, in.assets[1]);
        CHECK (settle (m), "never finished");
        const auto* playing = playZone (m.snapshots().begin(), z)->audio;
        playing->pins.fetch_add (1, std::memory_order_relaxed);
        m.snapshots().end();
        m.clear();
        for (int i = 0; i < 5; ++i)
            m.update (48000.0);
        CHECK (m.snapshots().count() == 1 && m.getRegistry().numRetired() == 1 && m.getRegistry().getPool().inUse() == one, "held voice: %d snapshots, %d retired, %lld bytes",
               (int) m.snapshots().count(), (int) m.getRegistry().numRetired(), (long long) m.getRegistry().getPool().inUse());
        CHECK (std::isfinite (playing->decoded->pcm.left()[frames - 1]), "freed under a voice");
        playing->pins.fetch_sub (1, std::memory_order_release);
        m.update (48000.0);
        CHECK (m.getRegistry().getPool().inUse() == 0, "not freed after the voice ended");
    }
}

void cancelling()
{
    juce::Array<juce::File> files;
    for (int i = 0; i < 4; ++i)
        files.add (writeTone ("cancel/" + juce::String (i) + ".wav", 30 + i, 400000));
    Instrument m;
    const auto in = m.importFiles (files);
    for (const auto id : in.assets)
        addZoneFor (m, id);
    const auto before = m.getModel().zones;
    m.cancelLoading();
    CHECK (settle (m), "never finished");
    for (const auto id : in.assets)
        CHECK (m.statusOf (id).state == LoadState::Cancelled && m.getAudio (id) == nullptr, "cancelled file loaded");
    CHECK (m.getRegistry().getPool().inUse() == 0 && m.getModel().zones == before && ! m.isLoading(), "cancelling left something behind");
    CHECK (m.reload (in.assets[1]) && settle (m) && m.statusOf (in.assets[1]).state == LoadState::Ready, "loading again after a cancel");
    // Going away in the middle of a load.
    for (int i = 0; i < 10; ++i)
    {
        Instrument gone;
        gone.importFiles (files);
        juce::Thread::sleep (i * 3);
    }
}

// Zones pitched far up get copies at lower rates: correct ones, after the files, and only if there is room.
void reducedCopies()
{
    const int frames = 60000;
    const auto tone = writeTone ("half/tone.wav", 0, frames, 48000.0, 1, 1000.0);
    const auto high = writeTone ("half/high.wav", 0, frames, 48000.0, 1, 20000.0); // above what half the rate can hold
    Instrument m;
    const auto in = m.importFiles ({ tone, high });
    Zone z;
    z.asset = in.assets[0];
    z.root = 60;
    z.key = { 48, 72, 0, 0 };
    const auto id = m.addZone (z);
    z.asset = in.assets[1];
    z.key.hi = 73;
    m.addZone (z);
    CHECK (settle (m) && m.getAudio (in.assets[0])->levels() == 0 && m.getAudio (in.assets[1])->levels() == 1, "an octave up needs no copy, more does");
    z = *find (m.getModel().zones, id);
    z.key.hi = 127;
    m.setZone (z);
    CHECK (settle (m) && m.getAudio (in.assets[0])->levels() == 3, "copies: %d", m.getAudio (in.assets[0])->levels());
    CHECK (playZone (m.snapshots().latest(), id)->audio == m.getAudio (in.assets[0]).get(), "the copies weren't published");
    const auto audio = m.getAudio (in.assets[0]);
    for (int level = 0; level < 3; ++level)
    {
        const auto& p = *audio->reduced[(size_t) level];
        const int step = 2 << level;
        double worst = 0.0;
        for (int i = 400; i < p.frames() - 400; ++i)
            worst = std::max (worst, std::abs (p.left()[i] - 0.5 * std::sin (2.0 * kPi * 1000.0 * i * step / 48000.0)));
        CHECK (p.samples.r.empty() && worst < 1.0e-3, "1/%d rate copy: off by %f", step, worst);
    }
    double leak = 0.0;
    const auto& h = *m.getAudio (in.assets[1])->reduced[0];
    for (int i = 400; i < h.frames() - 400; ++i)
        leak = std::max (leak, (double) std::abs (h.left()[i]));
    CHECK (leak < 1.0e-4, "20 kHz folds back at %f", leak);
    const auto full = pcmBytes (frames, 1);
    CHECK (m.getRegistry().getPool().inUse() == full * 2 + full / 2 * 2 + full / 4 + full / 8, "copies aren't charged: %lld", (long long) m.getRegistry().getPool().inUse());

    // A host rate change reloads nothing. A lower one can ask for more copies.
    const auto* original = m.getAudio (in.assets[1])->decoded.get();
    CHECK (settle (m, 22050.0) && m.getAudio (in.assets[1])->decoded.get() == original && m.getAudio (in.assets[1])->levels() == 2, "host rate change");

    // With room for the files only, the files win, whichever came first.
    Instrument tight (full * 3 + kScratch); // the second file takes twice its size while it loads
    const auto a = tight.importFiles ({ tone }).assets[0];
    z.asset = a;
    tight.addZone (z);
    CHECK (settle (tight) && tight.getAudio (a)->levels() >= 1, "no copies");
    const auto b = tight.importFiles ({ high }).assets[0];
    CHECK (settle (tight) && tight.statusOf (b).state == LoadState::Ready && tight.statusOf (a).state == LoadState::Ready, "a copy kept a file out: %s",
           tight.statusOf (b).message.toRawUTF8());
    CHECK (tight.getRegistry().getPool().highest() <= tight.getRegistry().getPool().limit, "the pool was exceeded");
}

//==============================================================================
void snapshots()
{
    Instrument m;
    const auto asset = m.importFiles ({ writeTone ("snap/a.wav", 50, 20000) }).assets[0];
    CHECK (settle (m), "never finished");
    auto publish = [&] { m.update (48000.0); return m.snapshots().latest(); };
    const auto a = addZoneFor (m, asset, 0, 60), b = addZoneFor (m, asset, 60, 127);
    const auto* s = publish();
    CHECK (zonesOn (s, 0) == 1 && zonesOn (s, 59) == 1 && zonesOn (s, 60) == 2 && zonesOn (s, 61) == 1 && zonesOn (s, 127) == 1, "keys");

    auto edit = [&] (Id id, auto change) { auto z = *find (m.getModel().zones, id); change (z); m.setZone (z); };
    const auto group = m.addGroup (GroupKind::Ui, "Drums");
    edit (b, [&] (Zone& z) { z.uiGroup = group; });
    auto setGroup = [&] (bool mute, bool solo) { m.setGroup (GroupKind::Ui, { group, "Drums", 0, mute, solo }); };
    setGroup (true, false);
    CHECK (zonesOn (publish(), 60) == 1 && ! playZone (m.snapshots().latest(), b)->audible, "group mute");
    setGroup (false, true);
    CHECK (zonesOn (publish(), 0) == 0 && zonesOn (m.snapshots().latest(), 60) == 1, "group solo");
    edit (a, [] (Zone& z) { z.solo = true; });
    CHECK (zonesOn (publish(), 60) == 2, "zone and group solo together");
    edit (a, [] (Zone& z) { z.mute = true; });
    CHECK (zonesOn (publish(), 60) == 1, "mute wins over solo");
    setGroup (false, false);
    edit (a, [] (Zone& z) { z.mute = z.solo = false; });

    // Round robin: the lowest ID sets the region, whatever order they are listed or made in.
    const auto rr = m.addGroup (GroupKind::RoundRobin, "");
    for (const auto id : { b, a })
        edit (id, [&] (Zone& z) { z.roundRobin = rr; z.key = { 10, 20, 0, 0 }; });
    s = publish();
    CHECK (zonesOn (s, 15) == 2 && s->roundRobinIds.size() == 1 && s->roundRobinIds[0] == rr && playZone (s, a)->roundRobin == 0, "round robin");
    edit (b, [] (Zone& z) { z.key.fadeIn = 1; });
    s = publish();
    CHECK (zonesOn (s, 15) == 1 && s->zonesOfKey[15].test (0) && m.getIssues().size() == 1 && m.getIssues()[0].zone == b
               && m.getIssues()[0].issue == Issue::RoundRobinMismatch,
           "a round-robin member with other fades");
    for (const auto id : { a, b })
        edit (id, [] (Zone& z) { z.roundRobin = 0; z.key = {}; });

    // Positions are checked against the audio, without changing what is saved.
    edit (a, [] (Zone& z) { z.start = 100; z.end = 999999; z.loop = true; z.loopStart = 50; z.loopEnd = 5000; });
    auto* p = playZone (publish(), a);
    CHECK (p->start == 100 && p->end == 20000 && p->loopStart == 100 && p->loopEnd == 5000 && find (m.getModel().zones, a)->end == 999999, "positions");
    edit (a, [] (Zone& z) { z.loopStart = 4990; });
    p = playZone (publish(), a);
    CHECK (p->loopStart == p->loopEnd && zonesOn (m.snapshots().latest(), 60) == 2 && m.getIssues().size() == 1 && m.getIssues()[0].issue == Issue::LoopTooShort, "short loop");
    edit (a, [] (Zone& z) { z.start = 30000; });
    CHECK (zonesOn (publish(), 60) == 1 && m.getIssues().size() == 1 && m.getIssues()[0].issue == Issue::EmptyRange, "nothing to play");

    const auto gen = m.snapshots().latest()->gen;
    for (int i = 0; i < 100; ++i)
        edit (a, [i] (Zone& z) { z.pan = (float) i / 200.0f; });
    m.update (48000.0);
    CHECK (m.snapshots().latest()->gen == gen + 1, "more than one snapshot an update");
}

// A reader thread that behaves as the audio thread will, against edits, replacements and reloads. Run
// under AddressSanitizer (the fuzz job's compiler flags) or ThreadSanitizer, it proves more.
void concurrentReading()
{
    juce::Array<juce::File> files;
    for (int i = 0; i < 3; ++i)
        files.add (writeTone ("race/" + juce::String (i) + ".wav", 60 + i, 5000));
    Instrument m;
    const auto in = m.importFiles (files);
    for (const auto id : in.assets)
        addZoneFor (m, id);
    CHECK (settle (m), "never finished");
    std::atomic<bool> stop { false };
    std::atomic<int> blocks { 0 }, wrong { 0 };
    std::thread reader ([&] {
        const PreparedAsset* held = nullptr;
        for (int n = 0; ! stop; ++n)
        {
            const auto* s = m.snapshots().begin();
            if (s != nullptr)
                for (const auto& z : s->zones)
                    if (z.audio != nullptr)
                    {
                        if (z.audio->decoded->pcm.frames() != 5000 || std::abs (z.audio->decoded->pcm.left()[n % 5000]) > 0.51f)
                            ++wrong;
                        if (held == nullptr && n % 64 == 0)
                            (held = z.audio)->pins.fetch_add (1, std::memory_order_relaxed);
                    }
            if (held != nullptr)
            {
                if (std::abs (held->decoded->pcm.left()[n % 5000]) > 0.51f)
                    ++wrong;
                if (n % 64 == 63)
                {
                    held->pins.fetch_sub (1, std::memory_order_release);
                    held = nullptr;
                }
            }
            m.snapshots().end();
            ++blocks;
        }
        if (held != nullptr)
            held->pins.fetch_sub (1, std::memory_order_release);
    });
    size_t most = 0, mostRetired = 0;
    for (int i = 0; i < 3000; ++i)
    {
        auto z = m.getModel().zones[(size_t) (i % 3)];
        z.pan = (float) (i % 100) / 100.0f;
        m.setZone (z);
        if (i % 10 == 0)
            m.reload (in.assets[(size_t) (i / 10 % 3)]);
        m.update (48000.0);
        most = std::max (most, m.snapshots().count());
        mostRetired = std::max (mostRetired, m.getRegistry().numRetired());
        if (i % 50 == 0)
            juce::Thread::sleep (1);
    }
    stop = true;
    reader.join();
    CHECK (wrong == 0 && blocks > 1000, "%d bad reads in %d blocks", wrong.load(), blocks.load());
    CHECK (settle (m) && m.snapshots().count() == 1 && m.getRegistry().numRetired() == 0, "something was never freed");
    std::printf ("   %d blocks read; at most %d snapshots and %d retired samples at once\n", blocks.load(), (int) most, (int) mostRetired);
}

//==============================================================================
Model fullModel (bool longPaths)
{
    const std::string wide = "\xe6\x97\xa5"; // three bytes, and a ten-character entity if written as it is
    Model m;
    auto name = [&] (int i) {
        auto s = std::to_string (i);
        while (s.size() + 3 <= 96)
            s += wide;
        return s;
    };
    m.name = name (0);
    for (int i = 0; i < kMaxAssets; ++i)
    {
        Asset a;
        a.id = m.nextAsset++;
        a.name = name (i);
        a.path = kWindows ? "C:\\" : "/";
        for (int k = 0; k < (longPaths ? 2000 + i : 40); ++k)
            a.path += wide;
        a.path += std::to_string (i) + ".wav";
        char hash[65];
        std::snprintf (hash, sizeof hash, "%064x", i + 1);
        a.hash = hash;
        a.ext = "wav";
        a.rate = 192000.0;
        a.frames = kMaxFrame;
        a.channels = 2;
        m.assets.push_back (a);
    }
    for (int kind = 0; kind < kGroupKinds; ++kind)
        for (int i = 0; i < kMaxGroups; ++i)
            m.groups[(size_t) kind].push_back ({ m.nextGroup[(size_t) kind]++, name (i), kind == 0 ? 0xabcdefu : 0u, kind == 0 && i % 2 == 0, false });
    for (int i = 0; i < kMaxZones; ++i)
    {
        Zone z;
        z.id = m.nextZone++;
        z.asset = (Id) (i % kMaxAssets + 1);
        z.uiGroup = z.mappingGroup = z.roundRobin = z.layer = (Id) (i % kMaxGroups + 1);
        z.name = name (i);
        z.colour = 0xfffffe;
        z.key = { 100, 127, 11, 12 };
        z.velocity = { 100, 127, 13, 14 };
        z.select = { 0.1111f, 0.9999f, 0.1234f, 0.4321f };
        z.root = 127;
        z.semis = (float) (i % 49 - 24);
        z.cents = -99.99f;
        z.tracking = 1.2345f;
        z.gainDb = -12.345f;
        z.pan = -0.9876f;
        z.start = kMaxFrame - 4;
        z.end = kMaxFrame - 1;
        z.loopStart = kMaxFrame - 3;
        z.loopEnd = kMaxFrame - 2;
        z.reverse = z.loop = z.mute = z.pingPong = true;
        z.loopFade = 0.4321f;
        z.oneShot = i % 2 == 0;
        z.chop = i % 64;
        z.play = kMaxFrame - 3;
        sanitise (z);
        m.zones.push_back (z);
    }
    return m;
}

juce::MemoryBlock blobOf (const juce::ValueTree& root)
{
    juce::MemoryBlock mb;
    if (auto xml = root.createXml())
        juce::AudioProcessor::copyXmlToBinary (*xml, mb);
    return mb;
}

void layerPlaces()
{
    // Exact-cover layers slice the map box between them, in ID order.
    std::vector<Zone> zones;
    auto add = [&] (Id id) {
        Zone z;
        z.id = id;
        z.key = { 40, 60, 0, 0 };
        z.velocity = { 30, 100, 0, 0 };
        zones.push_back (z);
        return zones.back();
    };
    add (5);
    add (2);
    add (9);
    CHECK (layerPlaceOf (zones, zones[0]) == std::pair (1, 3), "id 5 is second of three layers");
    CHECK (layerPlaceOf (zones, zones[1]) == std::pair (0, 3), "id 2 is first of three layers");
    CHECK (layerPlaceOf (zones, zones[2]) == std::pair (2, 3), "id 9 is third of three layers");

    // Different velocity range: its own box, no slicing.
    auto vel = add (12);
    vel.velocity = { 101, 127, 0, 0 };
    zones.back() = vel;
    CHECK (layerPlaceOf (zones, zones.back()) == std::pair (0, 1), "a different velocity range stands alone");
    CHECK (layerPlaceOf (zones, zones[0]) == std::pair (1, 3), "and does not join the other group");

    // Round-robin members and Select partners are sliced by their own place, not this one.
    auto rr = add (20);
    rr.roundRobin = 3;
    zones.back() = rr;
    CHECK (layerPlaceOf (zones, zones.back()) == std::pair (0, 1), "a round-robin member is not a layer");
    CHECK (layerPlaceOf (zones, zones[0]).second == 3, "nor does it join the layer group");
    auto sel = add (21);
    sel.select = { 0.0f, 0.5f, 0.0f, 0.0f };
    zones.back() = sel;
    CHECK (layerPlaceOf (zones, zones.back()) == std::pair (0, 1), "a Select partner is not a layer");
    CHECK (layerPlaceOf (zones, zones[0]).second == 3, "nor does it join the layer group");

    // No zones at all: the one box there is.
    Zone lone;
    lone.id = 1;
    CHECK (layerPlaceOf ({}, lone) == std::pair (0, 1), "alone in an empty model");
}

void state()
{
    // Nothing changes on the way out and back in, at every limit.
    const auto full = fullModel (false);
    Model back;
    Engine engine = Engine::Chopper;
    juce::StringArray notes;
    int left = -1;
    const auto t = encodeState (full, Engine::Multisampler, kStateQuota, &left);
    std::printf ("   %d assets, %d zones, %d groups of each kind: %d KB of text\n", kMaxAssets, kMaxZones, kMaxGroups, stateTextSize (t) / 1024);
    CHECK (decodeState (t, back, engine, notes) == StateResult::Ok && notes.isEmpty() && engine == Engine::Multisampler && left == 0 && back == full, "a full instrument came back changed");

    // Random models, through the binary form a host stores.
    std::mt19937 rng (7);
    auto pick = [&] (int lo, int hi) { return std::uniform_int_distribution<int> (lo, hi) (rng); };
    for (int round = 0; round < 200; ++round)
    {
        Model m;
        for (int i = pick (0, 5); i > 0; --i)
        {
            Asset a;
            a.id = m.nextAsset;
            m.nextAsset += (Id) pick (1, 9);
            a.name = i % 2 == 0 ? "" : "x,;|&<\"";
            a.path = i % 2 == 0 ? "" : "/a&b/\"c\"/<d>.wav";
            m.assets.push_back (a);
        }
        for (int i = pick (0, 5); i > 0; --i)
            m.groups[(size_t) pick (0, 3)].push_back ({ m.nextZone += 7, "g", 5, false, false });
        for (auto& g : m.groups)
            for (auto& x : g)
                m.nextGroup[(size_t) (&g - m.groups.data())] = x.id + 1;
        for (int i = pick (0, 8); i > 0; --i)
        {
            Zone z;
            z.id = m.nextZone++;
            z.asset = m.assets.empty() ? 0 : m.assets[(size_t) pick (0, (int) m.assets.size() - 1)].id;
            z.key = { pick (-5, 130), pick (-5, 130), pick (-5, 130), pick (-5, 130) };
            z.gainDb = (float) pick (-70000, 30000) / 997.0f;
            z.cents = (float) pick (-12000, 12000) / 113.0f;
            z.select.lo = (float) pick (0, 1000) / 999.0f;
            z.select.hi = (float) pick (0, 1000) / 999.0f;
            z.select.fadeIn = (float) pick (0, 1000) / 999.0f;
            z.select.fadeOut = (float) pick (0, 1000) / 999.0f;
            z.pan = (float) pick (-1000, 1000) / 999.0f;
            z.start = pick (0, 1 << 30);
            sanitise (z);
            m.zones.push_back (z);
        }
        const auto blob = blobOf (encodeState (m, Engine::Chopper));
        const auto xml = juce::AudioProcessor::getXmlFromBinary (blob.getData(), (int) blob.getSize());
        Model r;
        CHECK (xml != nullptr && decodeState (juce::ValueTree::fromXml (*xml), r, engine, notes) == StateResult::Ok && r == m, "random model %d came back changed", round);
    }

    // Damage. Each is refused as a whole, with the model left alone.
    auto refused = [&] (const char* what, const char* section, const juce::String& value) {
        auto bad = encodeState (full, Engine::Multisampler);
        bad.setProperty (section, value, nullptr);
        Model untouched;
        auto e = Engine::Chopper;
        CHECK (decodeState (bad, untouched, e, notes) == StateResult::Malformed && untouched == Model {} && e == Engine::Chopper, "accepted: %s", what);
    };
    const auto zones = t["zones"].toString(), assets = t["assets"].toString();
    refused ("cut short", "zones", zones.dropLastCharacters (zones.length() / 3));
    refused ("last field missing", "zones", zones.upToLastOccurrenceOf (",", false, false));
    refused ("extra field", "zones", zones + ",1");
    refused ("extra record", "zones", zones + ";1");
    refused ("count too low", "zones", "255" + zones.substring (3));
    refused ("count over the limit", "zones", "257;" + juce::String::repeatedString ("1;", 256));
    refused ("huge count", "zones", "999999999999999999");
    refused ("overlong count", "zones", "99999999999999999999999999");
    refused ("negative count", "zones", "-1");
    refused ("empty section", "zones", "");
    refused ("not a number", "zones", zones.replaceFirstOccurrenceOf (";1,", ";x,"));
    refused ("fraction", "zones", zones.replaceFirstOccurrenceOf (";1,", ";1.5,"));
    refused ("ID out of range", "zones", zones.replaceFirstOccurrenceOf (";1,", ";4294967296,"));
    refused ("negative ID", "zones", zones.replaceFirstOccurrenceOf (";1,", ";-1,"));
    refused ("not base64", "assets", assets.replaceFirstOccurrenceOf (";1,", ";1,*"));
    refused ("hash with a path in it", "assets", assets.replaceFirstOccurrenceOf (",000", ",../"));
    refused ("extension with a path in it", "assets", assets.replaceFirstOccurrenceOf (",wav,", ",../x,"));
    refused ("a kind of group that doesn't exist", "groups", "1;9,1,AA,0,0,0");
    refused ("too many groups of one kind", "groups", [] {
        juce::String s ("129");
        for (int i = 1; i <= 129; ++i)
            s << ";1," << i << ",AA,0,0,0";
        return s;
    }());
    refused ("engine", "engine", "both");
    refused ("format", "format", "0");
    refused ("format", "format", "");
    {
        auto bad = encodeState (full, Engine::Chopper);
        bad.removeProperty ("groups", nullptr);
        CHECK (decodeState (bad, back, engine, notes) == StateResult::Malformed, "accepted without a section");
    }

    // Values out of range are brought in; contradictions are repaired and said.
    auto odd = encodeState ({}, Engine::Chopper);
    odd.setProperty ("assets", "2;5,AA,,,,-7,-1,0;5,AA,,,,0,0,0", nullptr);
    odd.setProperty ("zones", "3;1,9,9,0,0,0,,0,-50,900,999999999999999999,0,1,127,0,0,0,10000,0,0,60,0,10000,999999999,0,-5,-9,0,0,0,-1,0,0"
                              ";1,0,0,0,0,0,,0,0,127,0,0,1,127,0,0,0,10000,0,0,60,0,10000,0,0,0,-1,0,0,0,-1,0,0"
                              ";0,0,0,0,0,0,,0,0,127,0,0,1,127,0,0,0,10000,0,0,60,0,10000,0,0,0,-1,0,0,0,-1,0,0", nullptr);
    notes.clear();
    CHECK (decodeState (odd, back, engine, notes) == StateResult::Ok && notes.size() == 3, "repairable state: %s", notes.joinIntoString (" / ").toRawUTF8());
    CHECK (back.assets.size() == 1 && back.zones.size() == 1 && back.zones[0].asset == 0 && back.zones[0].uiGroup == 0 && back.zones[0].key.hi == 127
               && back.zones[0].key.fadeIn == 127 && back.zones[0].gainDb == 24.0f && back.zones[0].start == 0,
           "repaired values");
    CHECK (back.nextAsset == 6 && back.nextZone == 2, "an ID could be used again");

    // Paths too long for the quota: the longest go, the contents still name the file.
    const auto big = fullModel (true);
    const auto fitted = encodeState (big, Engine::Chopper, kStateQuota, &left);
    CHECK (stateTextSize (fitted) <= kStateQuota && left > 0 && left < kMaxAssets, "%d bytes with %d paths left out", stateTextSize (fitted), left);
    CHECK (decodeState (fitted, back, engine, notes) == StateResult::Ok, "fitted state refused");
    int without = 0;
    bool longestGone = true, whole = true;
    for (size_t i = 0; i < back.assets.size(); ++i)
    {
        const bool gone = back.assets[i].path.empty();
        without += gone;
        longestGone = longestGone && (gone == (i >= back.assets.size() - (size_t) left));
        whole = whole && (gone || back.assets[i].path == big.assets[i].path) && back.assets[i].hash == big.assets[i].hash;
    }
    CHECK (without == left && longestGone && whole && back.zones == big.zones, "the wrong paths were left out");
}

//==============================================================================
// Through the processor

void pump (double seconds)
{
    const auto end = now() + seconds * 1000.0;
    while (now() < end)
        juce::MessageManager::getInstance()->runDispatchLoopUntil (5);
}

bool wait (FlayrChopProcessor& p)
{
    const auto t0 = now();
    for (int quiet = 0; quiet < 4;)
    {
        pump (0.04);
        quiet = p.getBusy() == FlayrChopProcessor::Busy::None && ! p.isRendering() && ! p.getMultisampler().getRegistry().isBusy() ? quiet + 1 : 0;
        if (now() - t0 > 60000.0)
            return false;
    }
    return true;
}

juce::MemoryBlock save (FlayrChopProcessor& p)
{
    juce::MemoryBlock mb;
    p.getStateInformation (mb);
    return mb;
}

// Where two saved projects differ, for a failure message.
juce::String difference (const juce::String& a, const juce::String& b)
{
    int i = 0;
    while (i < a.length() && i < b.length() && a[i] == b[i])
        ++i;
    return a.substring (i - 60, i + 60) + "  ///  " + b.substring (i - 60, i + 60);
}

juce::ValueTree treeOf (const juce::MemoryBlock& mb)
{
    const auto xml = FlayrChopProcessor::parseState (mb.getData(), (int) mb.getSize());
    return xml != nullptr ? juce::ValueTree::fromXml (*xml) : juce::ValueTree();
}

void load (FlayrChopProcessor& p, const juce::MemoryBlock& mb) { p.setStateInformation (mb.getData(), (int) mb.getSize()); }

// The chopper's whole part of a saved project, as text.
juce::String chopperPart (const juce::MemoryBlock& mb)
{
    auto t = treeOf (mb).createCopy();
    t.removeChild (t.getChildWithName (kStateTag), nullptr);
    return t.toXmlString();
}

std::vector<float> playPads (FlayrChopProcessor& p)
{
    p.setRateAndBufferSizeDetails (48000.0, 256);
    p.prepareToPlay (48000.0, 256);
    CHECK (wait (p), "never settled");
    // The pads alone: with one instrument there is no engine to select away from the mappings,
    // so mute them for the render and put them back after.
    const auto savedZones = p.getMultisampler().getModel().zones;
    for (auto z : savedZones)
    {
        z.mute = true;
        p.getMultisampler().setZone (z);
    }
    pump (0.1); // let the muted snapshot publish before rendering
    std::vector<float> out;
    juce::AudioBuffer<float> buf (p.getTotalNumOutputChannels(), 256);
    for (int b = 0; b < 60; ++b)
    {
        juce::MidiBuffer midi;
        if (b % 8 == 0)
            midi.addEvent (juce::MidiMessage::noteOn (1, chop::kFirstPadNote + b / 8 % 4, (juce::uint8) 100), b);
        if (b % 8 == 6)
            midi.addEvent (juce::MidiMessage::noteOff (1, chop::kFirstPadNote + b / 8 % 4), b);
        p.processBlock (buf, midi);
        out.insert (out.end(), buf.getReadPointer (0), buf.getReadPointer (0) + 256);
        out.insert (out.end(), buf.getReadPointer (1), buf.getReadPointer (1) + 256);
    }
    for (const auto& z : savedZones)
        p.getMultisampler().setZone (z);
    pump (0.1); // let the restored zones republish, and Follow MIDI select the pad just played
    return out;
}

float loudest (const std::vector<float>& v)
{
    float m = 0.0f;
    for (const auto x : v)
        m = std::max (m, std::abs (x));
    return m;
}

void project()
{
    const auto track = writeTone ("proj/track.wav", 70, 200000);
    const auto a = writeTone ("proj/a.wav", 71, 9000), b = writeTone ("proj/b.wav", 72, 8000, 96000.0, 1), c = writeTone ("proj/c.wav", 73, 7000);

    // A chopper project as a version without the multisampler saved it, and how it opens and sounds.
    juce::MemoryBlock legacy;
    {
        FlayrChopProcessor p;
        p.loadFile (track);
        CHECK (wait (p), "track never loaded");
        for (int i = 0; i < 4; ++i)
        {
            chop::Pad pad;
            pad.cue = 0.3 + 0.7 * i;
            pad.gainDb = -2.0f * (float) i;
            p.setPad (i, pad);
        }
        p.apvts.getParameter ("volume")->setValueNotifyingHost (0.4f);
        auto t = treeOf (save (p)).createCopy();
        CHECK (t.getChildWithName (kStateTag).isValid(), "the multisampler isn't saved");
        t.removeChild (t.getChildWithName (kStateTag), nullptr);
        legacy = blobOf (t);
    }
    juce::String wanted;
    std::vector<float> wantedAudio;
    {
        FlayrChopProcessor p;
        load (p, legacy);
        CHECK (wait (p), "legacy project never loaded");
        wanted = chopperPart (save (p));
        wantedAudio = playPads (p);
        CHECK (loudest (wantedAudio) > 0.05f && p.getPad (2).hasCue(), "the legacy project is silent");
    }
    auto expectChopper = [&] (FlayrChopProcessor& p, const char* what) {
        CHECK (wait (p), "%s: never settled", what);
        const auto got = chopperPart (save (p));
        CHECK (got == wanted, "%s: the chopper's project changed: %s", what, difference (got, wanted).toRawUTF8());
        const auto played = playPads (p);
        int firstDiff = -1;
        for (size_t i = 0; i < std::min (played.size(), wantedAudio.size()); ++i)
            if (played[i] != wantedAudio[i])
            {
                firstDiff = (int) i;
                break;
            }
        CHECK (played == wantedAudio, "%s: the chopper sounds different (first diff at %d: %.9g vs %.9g, sizes %d/%d)", what, firstDiff,
               firstDiff >= 0 ? played[(size_t) firstDiff] : 0.0f, firstDiff >= 0 ? wantedAudio[(size_t) firstDiff] : 0.0f,
               (int) played.size(), (int) wantedAudio.size());
        if (firstDiff >= 0)
            std::printf ("  first samples: played %.9g %.9g %.9g %.9g | wanted %.9g %.9g %.9g %.9g\n",
                         played[0], played[1], played[2], played[3], wantedAudio[0], wantedAudio[1], wantedAudio[2], wantedAudio[3]);
    };
    auto expectEmpty = [&] (FlayrChopProcessor& p, const char* what) {
        auto& m = p.getMultisampler();
        CHECK (m.getEngine() == Engine::Chopper, "%s: the multisampler is still selected", what);
        CHECK (m.getModel() == Model {}, "%s: the last project's instrument is still there", what);
    };
    auto fill = [&] (FlayrChopProcessor& p) {
        auto& m = p.getMultisampler();
        const auto in = m.importFiles ({ a, b, c });
        Zone z;
        z.name = "Low";
        z.uiGroup = m.addGroup (GroupKind::Ui, "Keys");
        z.mappingGroup = m.addGroup (GroupKind::Mapping, "Map");
        z.layer = m.addGroup (GroupKind::Layer, "");
        for (size_t i = 0; i < 3; ++i)
        {
            z.asset = in.assets[i];
            z.key = { (int) i * 40, (int) i * 40 + 45, 0, 5 };
            z.cents = (float) i * 1.5f;
            m.addZone (z);
        }
        m.setName ("Test instrument");
        m.setEngine (Engine::Multisampler);
        return in.assets;
    };

    // Save, close, reopen: during the load, after it, and from another thread.
    FlayrChopProcessor p;
    load (p, legacy);
    CHECK (wait (p), "never settled");
    const auto ids = fill (p);
    const auto early = save (p);
    CHECK (wait (p), "never settled");
    for (const auto id : ids)
        CHECK (p.getMultisampler().statusOf (id).state == LoadState::Ready, "sample not loaded");
    const auto late = save (p);
    CHECK (chopperPart (early) == wanted && chopperPart (late) == wanted, "filling the multisampler changed the chopper's save");
    for (const auto* blob : { &early, &late })
    {
        FlayrChopProcessor q;
        load (q, *blob);
        const auto meanwhile = save (q); // before anything has loaded
        CHECK (treeOf (meanwhile).getChildWithName (kStateTag).isEquivalentTo (treeOf (*blob).getChildWithName (kStateTag)), "saving while loading lost something");
        expectChopper (q, blob == &early ? "saved early" : "saved late");
        auto& m = q.getMultisampler();
        CHECK (m.getModel() == p.getMultisampler().getModel() && m.getEngine() == Engine::Multisampler, "the instrument came back changed");
        for (const auto id : ids)
            CHECK (m.statusOf (id).state == LoadState::Ready, "not reloaded: %s", m.statusOf (id).message.toRawUTF8());
        CHECK (zonesOn (m.snapshots().latest(), 42) == 2, "reloaded zones can't be played");
        // And off again: the regression the user asked for.
        load (q, legacy);
        expectEmpty (q, "legacy after multisampler");
        expectChopper (q, "legacy after multisampler");
        expectEmpty (q, "legacy after multisampler, settled");
        CHECK (m.getRegistry().getPool().inUse() == 0, "the last project's audio is still in memory");
    }
    {
        FlayrChopProcessor q;
        fill (q);
        std::thread ([&] { load (q, legacy); }).join();
        CHECK (save (q) == legacy, "a project restored from another thread isn't what is saved");
        expectChopper (q, "legacy from another thread");
        expectEmpty (q, "legacy from another thread");
        juce::MemoryBlock offThread;
        std::thread ([&] { load (q, late); }).join();
        CHECK (wait (q), "never settled");
        std::thread ([&] { q.getStateInformation (offThread); }).join();
        CHECK (offThread == late, "saving from another thread: %s", difference (treeOf (offThread).toXmlString(), treeOf (late).toXmlString()).toRawUTF8());
    }

    // The original files gone: the library copies stand in. Those gone too: missing, each by name, and relinkable.
    {
        const auto moved = dir.getChildFile ("moved");
        moved.createDirectory();
        for (const auto& f : { a, b })
            f.moveFileTo (moved.getChildFile (f.getFileName()));
        {
            FlayrChopProcessor q;
            load (q, late);
            CHECK (wait (q) && q.getMultisampler().statusOf (ids[0]).state == LoadState::Ready && q.getMultisampler().statusOf (ids[1]).state == LoadState::Ready,
                   "library copies not used");
        }
        for (const auto i : { (size_t) 0, (size_t) 1 })
        {
            const auto& x = p.getMultisampler().getModel().assets[i];
            CHECK (chop::sampleLibraryFolder().getChildFile (juce::String (x.hash) + ".wav").deleteFile(), "library copy");
        }
        FlayrChopProcessor q;
        load (q, late);
        expectChopper (q, "samples missing");
        auto& m = q.getMultisampler();
        CHECK (m.statusOf (ids[0]).state == LoadState::Missing && m.statusOf (ids[0]).message.contains ("a.wav") && m.statusOf (ids[1]).state == LoadState::Missing
                   && m.statusOf (ids[1]).message.contains ("b.wav") && m.statusOf (ids[2]).state == LoadState::Ready,
               "missing samples aren't reported one by one");
        CHECK (m.getModel() == p.getMultisampler().getModel()
                   && treeOf (save (q)).getChildWithName (kStateTag).isEquivalentTo (treeOf (late).getChildWithName (kStateTag)),
               "a project with missing samples is saved differently");
        CHECK (m.relink (ids[0], moved.getChildFile ("a.wav")) && wait (q) && m.statusOf (ids[0]).state == LoadState::Ready && m.getModel().zones == p.getMultisampler().getModel().zones,
               "relink");
        for (const auto& f : { a, b })
            moved.getChildFile (f.getFileName()).moveFileTo (f);
        // A file that isn't what the project was saved with still loads, with a warning.
        writeTone ("proj/b.wav", 99, 8000);
        FlayrChopProcessor r;
        load (r, late);
        CHECK (wait (r) && r.getMultisampler().statusOf (ids[1]).state == LoadState::Ready && r.getMultisampler().statusOf (ids[1]).message.contains ("changed"),
               "a changed file: %s", r.getMultisampler().statusOf (ids[1]).message.toRawUTF8());
    }

    // Damage of every kind: the chopper opens exactly as it does without it, and the rest is empty.
    const auto good = treeOf (late).getChildWithName (kStateTag);
    auto with = [&] (const juce::ValueTree& branch) {
        auto t = treeOf (legacy).createCopy();
        t.appendChild (branch.createCopy(), nullptr);
        return blobOf (t);
    };
    struct Damage { const char* what; const char* section; juce::String value; };
    const std::vector<Damage> damage { { "cut", "zones", good["zones"].toString().dropLastCharacters (20) },
                                       { "huge count", "assets", "999999999999999999" },
                                       { "junk", "groups", "lorem ipsum <&> \"dolor\"" },
                                       { "entities", "instrument", juce::String::repeatedString ("&", 3000) },
                                       { "no engine", "engine", "" },
                                       { "format", "format", "nan" },
                                       { "newer", "format", "2" } };
    for (const auto& d : damage)
    {
        auto bad = good.createCopy();
        bad.setProperty (d.section, d.value, nullptr);
        FlayrChopProcessor q;
        fill (q);
        load (q, with (bad));
        expectChopper (q, d.what);
        expectEmpty (q, d.what);
        CHECK (! q.getMultisampler().getRestoreNotes().isEmpty(), "%s: not reported", d.what);
        const auto saved = save (q);
        CHECK (FlayrChopProcessor::parseState (saved.getData(), (int) saved.getSize()) != nullptr, "%s: saved a project that can't be opened", d.what);
        // What might still be rescued is saved back untouched, until something new is made.
        const bool plain = ! d.value.containsAnyOf ("&<\" ");
        CHECK (treeOf (saved).getChildWithName (kStateTag).isEquivalentTo (treeOf (with (bad)).getChildWithName (kStateTag)) == plain, "%s: kept for later", d.what);
        q.getMultisampler().addZone ({});
        CHECK ((int) treeOf (save (q)).getChildWithName (kStateTag)["format"] == kStateFormat, "%s: still the old state after an edit", d.what);
    }
    {
        // Two branches, a branch with children, and paths a project must not make the plug-in touch.
        auto nested = good.createCopy();
        nested.appendChild (juce::ValueTree ("Zone"), nullptr);
        FlayrChopProcessor q;
        load (q, with (nested));
        expectChopper (q, "children");
        expectEmpty (q, "children");
        Model m;
        for (const char* path : { "\\\\host\\share\\a.wav", "//host/share/a.wav", "/net/host/a.wav", "smb://host/a.wav", "relative.wav", "C:\\x\\..\\a.wav", "CON" })
        {
            Asset x;
            x.id = m.nextAsset++;
            x.path = path;
            m.assets.push_back (x);
        }
        FlayrChopProcessor r;
        const auto t0 = now();
        load (r, with (encodeState (m, Engine::Chopper)));
        CHECK (wait (r), "never settled");
        for (const auto& x : r.getMultisampler().getModel().assets)
            CHECK (r.getMultisampler().statusOf (x.id).state == LoadState::Missing, "%s was opened", x.path.c_str());
        CHECK (now() - t0 < 5000.0, "something waited for the network");
        CHECK (r.getMultisampler().getModel() == m, "an unsafe path isn't kept for relinking");
    }
}

void fullProject()
{
    // Every limit at once, beside a full chopper: it must save into something that opens again.
    FlayrChopProcessor p;
    p.loadFile (writeTone (juce::String::fromUTF8 ("full/\xe6\x97\xa5\xe6\x9c\xac & \xe8\xaa\x9e.wav"), 80, 100000));
    CHECK (wait (p), "never loaded");
    for (int i = 0; i < chop::kNumPads; ++i)
    {
        chop::Pad pad;
        pad.cue = 0.0123456789 + 0.03 * i;
        pad.end = pad.cue + 0.0212345678;
        pad.gainDb = -3.1234567f;
        pad.pan = 0.1234567f;
        pad.filter = -0.1234567f;
        pad.ownEnv = true; pad.env.amp.attackMs = 12.345678f;
        pad.choke = 3;
        for (auto& f : pad.fx.eqFreq)
            f = 1234.5678f;
        for (auto& g : pad.fx.eqGain)
            g = -11.234567f;
        pad.fx.delayMs = 333.33333f;
        p.setPad (i, pad);
    }
    for (const bool longPaths : { false, true })
    {
        const auto model = fullModel (longPaths);
        auto t = treeOf (save (p)).createCopy();
        t.removeChild (t.getChildWithName (kStateTag), nullptr);
        t.appendChild (encodeState (model, Engine::Multisampler), nullptr);
        const auto blob = blobOf (t);
        std::printf ("   full project%s: %d of %d bytes\n", longPaths ? ", long paths" : "", (int) blob.getSize(), FlayrChopProcessor::kMaxStateBytes);
        CHECK (treeOf (blob).isValid(), "a full project is refused (%d bytes)", (int) blob.getSize());
        FlayrChopProcessor q;
        load (q, blob);
        const auto& m = q.getMultisampler().getModel();
        CHECK (m.zones == model.zones && m.groups == model.groups && m.assets.size() == model.assets.size() && q.getMultisampler().getEngine() == Engine::Multisampler, "not restored");
        const auto again = save (q);
        CHECK (treeOf (again).getChildWithName (kStateTag).isEquivalentTo (t.getChildWithName (kStateTag)), "saved differently the second time");
        CHECK (wait (q), "never settled");
        CHECK (chopperPart (save (q)) == chopperPart (blob), "the chopper's part changed");
        for (const auto& x : m.assets)
            CHECK (q.getMultisampler().statusOf (x.id).state == LoadState::Missing, "asset %d", (int) x.id);
    }
    // A chopper path so long that it needs the multisampler's room.
    {
        juce::String path (kWindows ? "C:\\" : "/");
        path << juce::String::repeatedString ("long/", 5000).replaceCharacter ('/', kWindows ? '\\' : '/') << "x.wav";
        auto t = treeOf (save (p)).createCopy();
        t.getChildWithName ("Sample").setProperty ("path", path, nullptr);
        t.getChildWithName ("Sample").setProperty ("libraryPath", path, nullptr);
        t.removeChild (t.getChildWithName (kStateTag), nullptr);
        t.appendChild (encodeState (fullModel (true), Engine::Chopper, 140 * 1024), nullptr);
        FlayrChopProcessor q;
        load (q, blobOf (t));
        CHECK (q.getMultisampler().getModel().zones.size() == (size_t) kMaxZones, "not restored");
        q.getMultisampler().setName ("edited");
        const auto saved = save (q);
        CHECK (treeOf (saved).isValid(), "saved a project that can't be opened (%d bytes)", (int) saved.getSize());
    }
}

// Kits hold the pads only. One made with a multisampler in use is the same as one made without.
void kits()
{
    const auto track = writeTone ("kit/track.wav", 90, 100000);
    FlayrChopProcessor p;
    p.loadFile (track);
    CHECK (wait (p), "never loaded");
    juce::String error;
    const auto plain = dir.getChildFile ("plain.flayrkit"), filled = dir.getChildFile ("filled.flayrkit");
    CHECK (p.saveKit (plain, error), "%s", error.toRawUTF8());
    auto& m = p.getMultisampler();
    addZoneFor (m, m.importFiles ({ track }).assets[0]);
    m.setEngine (Engine::Multisampler);
    CHECK (wait (p) && p.saveKit (filled, error), "%s", error.toRawUTF8());
    CHECK (plain.hasIdenticalContentTo (filled), "the multisampler changed a kit");
    const auto before = m.getModel();
    CHECK (p.loadKit (plain, error) && wait (p), "%s", error.toRawUTF8());
    CHECK (m.getModel() == before && m.getEngine() == Engine::Multisampler, "loading a kit changed the multisampler");
}

//==============================================================================
// Both engines in the real processor: the host's notes reach the selected one and leave no trace in
// the other.
struct Host
{
    FlayrChopProcessor& p;
    juce::AudioBuffer<float> buf;
    explicit Host (FlayrChopProcessor& processor) : p (processor)
    {
        p.setRateAndBufferSizeDetails (48000.0, 256);
        p.prepareToPlay (48000.0, 256);
        buf.setSize (p.getTotalNumOutputChannels(), 256);
    }
    // The loudest sample of the last of `blocks`; the messages go into the first.
    float run (int blocks, std::initializer_list<juce::MidiMessage> messages = {})
    {
        juce::MidiBuffer midi;
        for (const auto& m : messages)
            midi.addEvent (m, 100);
        for (int b = 0; b < blocks; ++b)
        {
            p.processBlock (buf, midi);
            CHECK (midi.isEmpty(), "MIDI is passed on");
        }
        return buf.getMagnitude (0, 256);
    }
};
juce::MidiMessage on (int note, int channel = 1) { return juce::MidiMessage::noteOn (channel, note, (juce::uint8) 100); }
juce::MidiMessage off (int note, int channel = 1) { return juce::MidiMessage::noteOff (channel, note); }

void routing()
{
    FlayrChopProcessor p;
    auto& m = p.getMultisampler();
    p.loadFile (writeTone ("route/chop.wav", 300, 480000, 48000.0, 2, 300.0));
    CHECK (wait (p), "never loaded");
    p.chop (chop::analysis::ChopMode::Even, 8, 0);
    CHECK (wait (p), "never settled");
    const auto asset = m.importFiles ({ writeTone ("route/multi.wav", 301, 480000, 48000.0, 2, 1000.0) }).assets[0];
    auto zone = *find (m.getModel().zones, addZoneFor (m, asset));
    zone.tracking = 0.0f; // the same at every key
    m.setZone (zone);
    CHECK (wait (p), "never loaded");
    Host h (p);
    const int pad = chop::kFirstPadNote;
    pump (0.1);

    // One instrument: pad notes and mapping notes both sound, whatever the saved engine says
    // (still the chopper here, the default — it no longer gates anything).
    CHECK (h.run (4) == 0.0f, "noise");
    CHECK (h.run (4, { on (pad) }) > 0.1f, "the pads are silent");
    h.run (400, { off (pad) });
    CHECK (h.run (4, { on (pad + 80) }) > 0.1f, "the key mappings are silent");
    h.run (400, { off (pad + 80) });
    h.run (2, { juce::MidiMessage::allNotesOff (1) });
    CHECK (h.run (100) == 0.0f, "a released note goes on");

    // The saved engine changes nothing any more: mappings play, and host notes reach the pads'
    // machinery (MIDI learn here) as they always did on the pad path. Keys mode keeps the sweep
    // from dropping cues on empty pads while it probes every note.
    const auto chopper = chopperPart (save (p));
    const auto notes = [&] { std::vector<int> v; for (int i = 0; i < chop::kNumPads; ++i) v.push_back (p.getPadNote (i)); return v; }();
    const int selectedPad = p.selectedPad;
    const auto set = [&] (const char* id, float v) { auto* q = p.apvts.getParameter (id); q->setValueNotifyingHost (q->convertTo0to1 (v)); };
    m.setEngine (Engine::Multisampler); // a saved value only, kept for project compatibility
    set ("keys", 1.0f);
    p.learnPad = 3;
    for (int n = 0; n < 128; ++n)
        h.run (1, { on (n), off (n) });
    CHECK (p.learnedNote.load() == 127, "a host note did not reach MIDI learn (%d)", p.learnedNote.load());
    CHECK (h.run (20, { on (pad + 4) }) > 0.4f, "the mappings are silent");
    p.learnPad = -1;
    p.learnedNote.store (-1);
    set ("keys", 0.0f);
    pump (0.2);
    const auto same = [&] { std::vector<int> v; for (int i = 0; i < chop::kNumPads; ++i) v.push_back (p.getPadNote (i)); return v; }();
    CHECK (same == notes && p.selectedPad == selectedPad, "notes or selection changed while learning was reset");
    CHECK (chopperPart (save (p)) == chopper, "playing notes changed the pads: %s", difference (chopperPart (save (p)), chopper).toRawUTF8());

    // The chopper's master volume, filter and OTT still aren't the mappings': a mapping-only
    // note is untouched by them. The mappings' volume is the one master's now: it scales the
    // pad voices too, there being one instrument.
    h.run (200, { off (pad + 4) });
    CHECK (h.run (2) == 0.0f, "a released note goes on");
    h.run (20, { on (pad + 80) });
    const float level = h.run (20);
    CHECK (level > 0.1f, "the mapping is silent");
    for (const auto& [id, v] : { std::pair ("volume", -48.0f), { "filter", -100.0f }, { "ott", 100.0f }, { "msAttack", 1000.0f } })
        set (id, v);
    CHECK (std::abs (h.run (100) - level) < 0.001f, "the chopper's controls change a mapping: %f to %f", level, h.run (1));
    for (const auto& [id, v] : { std::pair ("volume", 0.0f), { "filter", 0.0f }, { "ott", 0.0f }, { "msAttack", 1.0f } })
        set (id, v);
    set ("msGain", -6.0f);
    CHECK (std::abs (h.run (100) / level - 0.5012f) < 0.002f, "the mapping's volume: %f", h.run (1) / level);
    set ("msGain", 0.0f);
    h.run (400, { off (pad + 80) });
    h.run (20, { on (pad) });
    const float padLevel = h.run (20);
    CHECK (padLevel > 0.1f, "the pad is silent");
    set ("msGain", -6.0f);
    CHECK (std::abs (h.run (100) / padLevel - 0.5012f) < 0.002f, "the pads follow the one master gain: %f", h.run (1) / padLevel);
    set ("msGain", 0.0f);
    h.run (400, { off (pad) });

    // Auditioned pads still play the chopper.
    h.run (200, { off (pad + 4) });
    CHECK (h.run (2) == 0.0f, "a released note goes on");
    p.triggerPadFromUI (0, true);
    CHECK (h.run (10) > 0.1f, "a pad can't be auditioned");
    p.triggerPadFromUI (0, false);
    h.run (400);

    // Held notes release through their note-offs on both paths (there is no engine switch to
    // let go for them any more), and the pedal still reaches both.
    h.run (20, { on (60) });
    h.run (200, { off (60) });
    CHECK (h.run (1) == 0.0f, "a mapping note hangs after its note-off");
    h.run (4, { juce::MidiMessage::controllerEvent (1, 64, 127), on (pad) });
    h.run (200, { off (pad) });
    CHECK (h.run (1) > 0.1f, "the pedal did not hold the pad note");
    h.run (200, { juce::MidiMessage::controllerEvent (1, 64, 0) });
    CHECK (h.run (400) == 0.0f, "pedal up");

    // Mono: the two sides summed, as for the chopper.
    h.run (20, { on (60) });
    const float stereo = h.buf.getMagnitude (0, 0, 256);
    {
        FlayrChopProcessor mono;
        juce::AudioProcessor::BusesLayout layout = mono.getBusesLayout();
        layout.outputBuses.getReference (0) = juce::AudioChannelSet::mono();
        CHECK (mono.setBusesLayout (layout), "mono layout");
        load (mono, save (p));
        CHECK (wait (mono) && mono.getMultisampler().getEngine() == Engine::Multisampler, "the engine choice wasn't restored");
        Host one (mono);
        CHECK (one.run (20, { on (60) }) > 0.1f && one.run (1) <= stereo + 0.001f, "mono output");
    }

    // An older project: chopper selected, the multisampler's controls at their defaults, all silent.
    set ("msGain", -20.0f);
    auto legacy = treeOf (save (p)).createCopy();
    legacy.removeChild (legacy.getChildWithName (kStateTag), nullptr);
    auto params = legacy.getChildWithName (p.apvts.state.getType());
    for (int i = params.getNumChildren(); --i >= 0;)
        if (params.getChild (i).getProperty ("id").toString().startsWith ("ms"))
            params.removeChild (i, nullptr);
    CHECK (h.run (10) > 0.01f, "not playing before the older project opens");
    load (p, blobOf (legacy));
    CHECK (m.getEngine() == Engine::Chopper && *p.apvts.getRawParameterValue ("msGain") == 0.0f && std::abs (*p.apvts.getRawParameterValue ("msRelease") - 50.0f) < 0.01f,
           "an older project keeps the last one's multisampler controls");
    h.run (200, { off (60) });
    CHECK (h.run (400) == 0.0f, "the last project's note hangs");
    CHECK (wait (p), "never settled");
    CHECK (h.run (4, { on (pad) }) > 0.1f, "the older project's pads are silent");
}
} // namespace

int main()
{
    std::setvbuf (stdout, nullptr, _IONBF, 0);
    juce::ScopedJuceInitialiser_GUI gui;
    dir = juce::File::createTempFile ("flayr-chop-msampler");
    dir.createDirectory();
    chop::setSampleLibraryFolderForTests (dir.getChildFile ("Music/Flayr Chop/Samples"));
    chop::setStemCacheRootForTests (dir.getChildFile ("stems"));
    const std::pair<const char*, void (*)()> tests[] = { { "names", names }, { "editing", editing }, { "loading", loading }, { "memory", memory },
                                                         { "cancelling", cancelling }, { "reducedCopies", reducedCopies }, { "snapshots", snapshots },
                                                         { "concurrentReading", concurrentReading }, { "layerPlaces", layerPlaces }, { "state", state }, { "project", project },
                                                         { "fullProject", fullProject }, { "kits", kits }, { "routing", routing } };
    for (const auto& [name, test] : tests)
    {
        std::printf ("-- %s\n", name);
        test();
    }
    dir.deleteRecursively();
    std::printf ("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
