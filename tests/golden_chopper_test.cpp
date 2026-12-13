// The chopper's sound, pinned. Fixed scenes (pads, MIDI, settings) are played through the real
// processor and compared with renders recorded before the multisampler was added, so work on the
// second engine cannot change the first one unnoticed.
//
//   golden_chopper_test <fixtures>           compare with the committed FLACs, within a tolerance
//                                            (compilers and maths libraries differ in the last bits)
//   golden_chopper_test --record <folder>    write raw float renders, and the FLACs to commit
//   golden_chopper_test --exact <folder>     compare with --record's float renders bit for bit: run
//                                            both on one machine, from builds before and after a change
#include "PluginProcessor.h"

#include <cmath>
#include <cstdio>
#include <cstring>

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
constexpr float kFlacScale = 0.25f;    // the output limit is +-4
constexpr double kTolerance = 2.0e-3;  // largest difference allowed against a FLAC, any sample

void pump (double seconds)
{
    const auto end = juce::Time::getMillisecondCounterHiRes() + seconds * 1000.0;
    while (juce::Time::getMillisecondCounterHiRes() < end)
        juce::MessageManager::getInstance()->runDispatchLoopUntil (5);
}

struct Head final : juce::AudioPlayHead
{
    double bpm = 120.0, ppq = 0.0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo p;
        p.setIsPlaying (true);
        p.setBpm (bpm);
        p.setPpqPosition (ppq);
        return p;
    }
};

// Tones that change every half second, so any wrong slice, pitch or timing is far outside the
// tolerance. 44.1 kHz, so the usual 48 kHz host also covers the resampled path.
void writeSource (const juce::File& f)
{
    const double sr = 44100.0;
    juce::AudioBuffer<float> buf (2, (int) (4.0 * sr));
    for (int i = 0; i < buf.getNumSamples(); ++i)
    {
        const double t = i / sr, into = std::fmod (t, 0.5);
        const double hz = 110.0 * (1 + (int) (t / 0.5));
        const double env = std::exp (-3.0 * into) * std::min (1.0, into * 400.0);
        buf.setSample (0, i, (float) (0.4 * env * std::sin (2.0 * juce::MathConstants<double>::pi * hz * t)));
        buf.setSample (1, i, (float) (0.4 * env * std::sin (2.0 * juce::MathConstants<double>::pi * hz * 1.5 * t)));
    }
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::FileOutputStream> (f);
    auto w = wav.createWriterFor (stream, juce::AudioFormatWriterOptions {}.withSampleRate (sr).withNumChannels (2).withBitsPerSample (24));
    CHECK (w != nullptr && w->writeFromAudioSampleBuffer (buf, 0, buf.getNumSamples()), "couldn't write the source");
}

using Event = std::pair<int, juce::MidiMessage>;

struct Scene
{
    const char* name;
    std::function<void (FlayrChopProcessor&)> setup;
    std::vector<Event> events;
    double rate = 48000.0;
    int length = 28800;
    bool playhead = false;
    bool stretched = false; // goes through HQ Stretch: checked by --exact only, its FFTs vary by platform
};

juce::MidiMessage on (int pad, int vel = 100, int ch = 1) { return juce::MidiMessage::noteOn (ch, chop::kFirstPadNote + pad, (juce::uint8) vel); }
juce::MidiMessage off (int pad, int ch = 1) { return juce::MidiMessage::noteOff (ch, chop::kFirstPadNote + pad); }

void param (FlayrChopProcessor& p, const char* id, float value)
{
    auto* r = p.apvts.getParameter (id);
    r->setValueNotifyingHost (r->convertTo0to1 (value));
}

std::vector<Scene> scenes()
{
    std::vector<Scene> s;
    s.push_back ({ "gate", {}, { { 0, on (0) }, { 3001, off (0) }, { 4000, on (2, 60) }, { 4777, on (5, 127, 2) }, { 9000, off (2) }, { 15000, off (5, 2) } } });
    s.push_back ({ "pads",
                   [] (FlayrChopProcessor& p) {
                       param (p, "mono", 0.0f);
                       auto set = [&] (int i, auto edit) { auto pad = p.getPad (i); edit (pad); p.setPad (i, pad); };
                       set (0, [] (chop::Pad& x) { x.mode = chop::PadMode::Loop; x.end = x.cue + 0.06; x.gainDb = -4.0f; });
                       set (1, [] (chop::Pad& x) { x.mode = chop::PadMode::Trigger; x.reverse = true; x.pan = -0.6f; });
                       set (2, [] (chop::Pad& x) { x.filter = -0.5f; x.ownEnv = true; x.env.amp.attackMs = 30.0f; x.ownEnv = true; x.env.amp.releaseMs = 120.0f; x.choke = 1; });
                       set (3, [] (chop::Pad& x) { x.filter = 0.4f; x.choke = 1; x.repitch = true; x.keyShift = 0.0f; x.stretch = -25.0f; });
                   },
                   { { 0, on (0) }, { 100, on (1) }, { 2000, on (2) }, { 7000, on (3) }, { 9000, off (0) }, { 14000, off (3) }, { 14000, on (2, 30) }, { 20000, off (2) } } });
    s.push_back ({ "strips",
                   [] (FlayrChopProcessor& p) {
                       auto layout = p.getBusesLayout();
                       layout.outputBuses.getReference (1) = juce::AudioChannelSet::stereo();
                       CHECK (p.setBusesLayout (layout), "Out 2 refused");
                       param (p, "mono", 0.0f);
                       auto a = p.getPad (0);
                       a.fx.eqGain = { 6.0f, -8.0f, 0.0f, 5.0f, 0.0f };
                       a.fx.drive = 0.4f;
                       a.fx.delayMix = 0.4f;
                       a.fx.delayMs = 90.0f;
                       p.setPad (0, a);
                       auto b = p.getPad (1);
                       b.fx.out = 1;
                       b.fx.chorus = 0.5f;
                       b.fx.reverbMix = 0.3f;
                       p.setPad (1, b);
                   },
                   { { 10, on (0) }, { 500, on (1) }, { 6000, off (0) }, { 9000, off (1) } } });
    s.push_back ({ "globals",
                   [] (FlayrChopProcessor& p) {
                       param (p, "volume", -5.0f);
                       param (p, "filter", -35.0f);
                       param (p, "ott", 60.0f);
                       param (p, "msVelocity", 90.0f);
                       param (p, "msAttack", 12.0f);
                       param (p, "msRelease", 80.0f);
                       param (p, "mono", 0.0f);
                   },
                   { { 0, on (0, 40) }, { 4000, on (3, 127) }, { 12000, off (0) }, { 15000, off (3) } } });
    {
        // Sustain, more notes than voices, all-notes-off, and a raw out-of-range note.
        Scene v { "voices", [] (FlayrChopProcessor& p) { param (p, "mono", 0.0f); param (p, "volume", -12.0f); }, {} };
        v.events.push_back ({ 0, juce::MidiMessage::controllerEvent (1, 64, 127) });
        for (int i = 0; i < 24; ++i)
        {
            v.events.push_back ({ 300 * i, on (i % 8, 60 + i) });
            v.events.push_back ({ 300 * i + 150, off (i % 8) });
        }
        v.events.push_back ({ 12000, juce::MidiMessage::controllerEvent (1, 64, 0) });
        v.events.push_back ({ 13000, on (6) });
        v.events.push_back ({ 13500, juce::MidiMessage (0x90, 60, 0) });
        v.events.push_back ({ 16000, juce::MidiMessage::allNotesOff (1) });
        s.push_back (v);
    }
    {
        Scene q { "quantize_sequence",
                  [] (FlayrChopProcessor& p) {
                      param (p, "quantize", 4.0f);
                      p.applySequencePreset (1);
                      p.setSequenceRunning (true);
                  },
                  { { 5000, on (4) }, { 11000, off (4) } } };
        q.playhead = true;
        s.push_back (q);
    }
    s.push_back ({ "audition_transport",
                   [] (FlayrChopProcessor& p) {
                       p.setPlayhead (0.75);
                       p.play();
                       p.triggerPadFromUI (3, true);
                       p.triggerFromUI (chop::kFirstPadNote + 1, true);
                   },
                   { { 9000, on (2) }, { 12000, off (2) } } });
    {
        Scene r { "native_rate_mono_out",
                  [] (FlayrChopProcessor& p) {
                      auto layout = p.getBusesLayout();
                      layout.outputBuses.getReference (0) = juce::AudioChannelSet::mono();
                      CHECK (p.setBusesLayout (layout), "mono refused");
                  },
                  { { 33, on (1) }, { 8000, off (1) } } };
        r.rate = 44100.0;
        s.push_back (r);
    }
    {
        Scene k { "keys_stretch",
                  [] (FlayrChopProcessor& p) {
                      p.select (1, false);
                      param (p, "keyShift", 3.0f);
                      param (p, "keys", 1.0f);
                  },
                  { { 0, juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100) }, { 6000, juce::MidiMessage::noteOff (1, 60) },
                    { 6000, juce::MidiMessage::noteOn (1, 67, (juce::uint8) 100) }, { 14000, juce::MidiMessage::noteOff (1, 67) } } };
        k.stretched = true;
        s.push_back (k);
    }
    return s;
}

// Everything that has to finish off the audio thread before a render means anything.
bool settle (FlayrChopProcessor& p)
{
    const auto t0 = juce::Time::getMillisecondCounterHiRes();
    for (int quiet = 0; quiet < 12;)
    {
        pump (0.02);
        const bool idle = p.hasSample() && p.getBusy() == FlayrChopProcessor::Busy::None && ! p.isRendering()
                          && p.currentRender() != nullptr && ! p.isDraft();
        quiet = idle ? quiet + 1 : 0;
        if (juce::Time::getMillisecondCounterHiRes() - t0 > 120000.0)
            return false;
    }
    return true;
}

juce::AudioBuffer<float> render (const Scene& scene, const juce::File& source)
{
    FlayrChopProcessor p;
    Head head;
    if (scene.playhead)
        p.setPlayHead (&head);
    p.setRateAndBufferSizeDetails (scene.rate, 512);
    p.prepareToPlay (scene.rate, 512);
    p.loadFile (source);
    CHECK (settle (p), "%s: never loaded", scene.name);
    p.setSampleBpm (120.0, true);
    p.setSampleKey (0, false, true);
    for (int i = 0; i < chop::kNumPads; ++i) // not the analysis: it may place cues differently elsewhere
    {
        chop::Pad pad;
        if (i < 8)
            pad.cue = 0.5 * i;
        p.setPad (i, pad);
    }
    p.setPlayhead (0.0);
    p.select (0, false);
    if (scene.setup)
        scene.setup (p);
    p.prepareToPlay (scene.rate, 512); // again: the layout may have changed
    CHECK (settle (p), "%s: never finished rendering", scene.name);

    juce::AudioBuffer<float> out (p.getTotalNumOutputChannels(), scene.length);
    static constexpr int blocks[] = { 512, 64, 1, 333, 480, 17, 256 };
    for (int pos = 0, b = 0; pos < scene.length; ++b)
    {
        const int n = juce::jmin (blocks[b % 7], scene.length - pos);
        juce::AudioBuffer<float> buf (out.getNumChannels(), n);
        juce::MidiBuffer midi;
        for (const auto& [at, m] : scene.events)
            if (at >= pos && at < pos + n)
                midi.addEvent (m, at - pos);
        head.ppq = pos / scene.rate * head.bpm / 60.0;
        p.processBlock (buf, midi);
        for (int c = 0; c < out.getNumChannels(); ++c)
            out.copyFrom (c, pos, buf, c, 0, n);
        pos += n;
    }
    if (scene.playhead)
        p.setPlayHead (nullptr);
    CHECK (out.getMagnitude (0, scene.length) > 0.02f, "%s: silent", scene.name);
    return out;
}

juce::MemoryBlock raw (const juce::AudioBuffer<float>& b)
{
    juce::MemoryBlock m;
    for (int c = 0; c < b.getNumChannels(); ++c)
        m.append (b.getReadPointer (c), (size_t) b.getNumSamples() * sizeof (float));
    return m;
}

void compareFlac (const Scene& s, const juce::AudioBuffer<float>& b, const juce::File& f)
{
    juce::FlacAudioFormat flac;
    std::unique_ptr<juce::InputStream> stream (f.createInputStream());
    std::unique_ptr<juce::AudioFormatReader> r (stream != nullptr ? flac.createReaderFor (stream.release(), true) : nullptr);
    CHECK (r != nullptr, "%s: no reference %s", s.name, f.getFullPathName().toRawUTF8());
    if (r == nullptr)
        return;
    CHECK ((int) r->numChannels == b.getNumChannels() && (int) r->lengthInSamples == b.getNumSamples(), "%s: wrong size", s.name);
    if ((int) r->numChannels != b.getNumChannels() || (int) r->lengthInSamples != b.getNumSamples())
        return;
    juce::AudioBuffer<float> ref (b.getNumChannels(), b.getNumSamples());
    r->read (ref.getArrayOfWritePointers(), ref.getNumChannels(), 0, ref.getNumSamples());
    double worst = 0.0;
    int where = 0;
    for (int c = 0; c < b.getNumChannels(); ++c)
        for (int i = 0; i < b.getNumSamples(); ++i)
            if (const double d = std::abs ((double) b.getSample (c, i) - ref.getSample (c, i) / kFlacScale); ! (d <= worst))
            {
                worst = d;
                where = i;
            }
    std::printf ("   %-22s largest difference %.6f\n", s.name, worst);
    CHECK (worst <= kTolerance, "%s: differs by %f at sample %d", s.name, worst, where);
}
} // namespace

int main (int argc, char** argv)
{
    std::setvbuf (stdout, nullptr, _IONBF, 0);
    juce::ScopedJuceInitialiser_GUI gui;
    const juce::String mode (argc > 1 ? argv[1] : "");
    const bool record = mode == "--record", exact = mode == "--exact";
    if (argc != (record || exact ? 3 : 2))
    {
        std::printf ("usage: golden_chopper_test [--record | --exact] folder\n");
        return 2;
    }
    const auto folder = juce::File::getCurrentWorkingDirectory().getChildFile (juce::String::fromUTF8 (argv[argc - 1]));
    const auto dir = juce::File::createTempFile ("flayr-chop-golden");
    dir.createDirectory();
    chop::setSampleLibraryFolderForTests (dir.getChildFile ("Music/Flayr Chop/Samples"));
    chop::setStemCacheRootForTests (dir.getChildFile ("stems"));
    const auto source = dir.getChildFile ("source.wav");
    writeSource (source);
    if (record)
        folder.createDirectory();

    for (const auto& s : scenes())
    {
        const auto audio = render (s, source);
        const auto floats = folder.getChildFile (juce::String (s.name) + ".f32");
        const auto flacFile = folder.getChildFile (juce::String (s.name) + ".flac");
        if (record)
        {
            const auto m = raw (audio);
            CHECK (floats.replaceWithData (m.getData(), m.getSize()), "%s: couldn't write", s.name);
            if (! s.stretched)
            {
                auto scaled = audio;
                scaled.applyGain (kFlacScale);
                flacFile.deleteFile();
                juce::FlacAudioFormat flac;
                std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::FileOutputStream> (flacFile);
                auto w = flac.createWriterFor (stream, juce::AudioFormatWriterOptions {}.withSampleRate (s.rate).withNumChannels (audio.getNumChannels()).withBitsPerSample (16));
                CHECK (w != nullptr && w->writeFromAudioSampleBuffer (scaled, 0, scaled.getNumSamples()), "%s: couldn't write", s.name);
            }
        }
        else if (exact)
        {
            juce::MemoryBlock before;
            floats.loadFileAsData (before);
            const bool same = before == raw (audio);
            std::printf ("   %-22s %s\n", s.name, same ? "identical" : "DIFFERENT");
            CHECK (same, "%s: not bit-identical", s.name);
        }
        else if (! s.stretched)
            compareFlac (s, audio, flacFile);
    }
    dir.deleteRecursively();
    std::printf ("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
