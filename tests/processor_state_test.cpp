// Processor state round trips: a project restored by the host must save back unchanged while its
// sample is missing or still loading, and a normal loaded save keeps the live model.
#include "PluginProcessor.h"

#include <cmath>
#include <cstdio>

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

static bool near (double a, double b) { return std::abs (a - b) < 1e-6; }

static void pump (double seconds)
{
    const auto end = juce::Time::getMillisecondCounterHiRes() + seconds * 1000.0;
    while (juce::Time::getMillisecondCounterHiRes() < end)
        juce::MessageManager::getInstance()->runDispatchLoopUntil (5);
}

// Until the worker and the message loop are done (a restore always goes through the worker, and its
// result arrives on the next timer tick: a fixed short pump is a race on a slow CI machine).
static bool waitIdle (FlayrChopProcessor& p)
{
    const auto t0 = juce::Time::getMillisecondCounterHiRes();
    pump (0.05);
    while (p.getBusy() != FlayrChopProcessor::Busy::None)
    {
        if (juce::Time::getMillisecondCounterHiRes() - t0 > 60000)
            return false;
        pump (0.02);
    }
    pump (0.05);
    return true;
}

static bool waitLoaded (FlayrChopProcessor& p)
{
    const auto t0 = juce::Time::getMillisecondCounterHiRes();
    while (! (p.hasSample() && p.getBusy() == FlayrChopProcessor::Busy::None))
    {
        if (juce::Time::getMillisecondCounterHiRes() - t0 > 60000)
            return false;
        pump (0.02);
    }
    return true;
}

// A few seconds of clicks, enough for the loader and analysis.
static juce::File writeWav (const juce::File& f, double seconds, float level = 0.5f)
{
    const double sr = 48000.0;
    juce::AudioBuffer<float> buf (2, (int) (seconds * sr));
    buf.clear();
    for (int i = 0; i < buf.getNumSamples(); i += 24000)
        for (int j = 0; j < 200 && i + j < buf.getNumSamples(); ++j)
            for (int c = 0; c < 2; ++c)
                buf.setSample (c, i + j, level * (1.0f - j / 200.0f));
    f.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::FileOutputStream> (f);
    auto w = wav.createWriterFor (stream, juce::AudioFormatWriterOptions {}.withSampleRate (sr).withNumChannels (2).withBitsPerSample (16));
    if (w != nullptr)
        w->writeFromAudioSampleBuffer (buf, 0, buf.getNumSamples());
    return f;
}

static juce::File writeAs (const juce::File& f, juce::AudioFormat& format, const juce::AudioBuffer<float>& buf, double sr)
{
    f.deleteFile();
    std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::FileOutputStream> (f);
    auto w = format.createWriterFor (stream, juce::AudioFormatWriterOptions {}.withSampleRate (sr).withNumChannels (2).withBitsPerSample (16));
    if (w != nullptr && ! w->writeFromAudioSampleBuffer (buf, 0, buf.getNumSamples()))
        return {};
    return f;
}

// Every format the README advertises is really decoded by the loader on this platform (audit #11),
// not merely recognised by its extension.
static void testFormats (const juce::File& dir)
{
    juce::AudioBuffer<float> buf (2, 4800);
    for (int i = 0; i < buf.getNumSamples(); ++i)
    {
        const float v = 0.25f * (float) std::sin (2.0 * 3.14159265 * i / 48.0);
        buf.setSample (0, i, v);
        buf.setSample (1, i, v);
    }

    struct { const char* ext; juce::AudioFormat* format; } cases[] = {
        { "wav", new juce::WavAudioFormat() },
        { "aiff", new juce::AiffAudioFormat() },
        { "flac", new juce::FlacAudioFormat() },
    };
    for (auto& c : cases)
    {
        std::unique_ptr<juce::AudioFormat> owned (c.format);
        const auto f = writeAs (dir.getChildFile (juce::String ("format.") + c.ext), *c.format, buf, 48000.0);
        CHECK (f.existsAsFile(), "formats: could not write a test .%s", c.ext);
        chop::LoadedSample loaded;
        juce::String error;
        const bool ok = f.existsAsFile() && chop::loadSample (f, loaded, error);
        CHECK (ok, "formats: .%s did not load: %s", c.ext, error.toRawUTF8());
        CHECK (ok && std::abs (loaded.lengthSec() - 0.1) < 0.002, "formats: .%s length %.3f", c.ext,
               ok ? loaded.lengthSec() : 0.0);
        CHECK (ok && std::abs (loaded.fileRate - 48000.0) < 1e-6, "formats: .%s rate %.0f", c.ext,
               ok ? loaded.fileRate : 0.0);
    }
    std::printf ("formats: chooser accepts %s\n", chop::audioFileWildcards().joinIntoString (";").toRawUTF8());
}

// A saved project, as a host would hand it back.
static juce::MemoryBlock projectState (const juce::File& path)
{
    juce::ValueTree root ("FlayrChop");
    root.setProperty ("version", "1.2.0", nullptr);
    juce::ValueTree s ("Sample");
    s.setProperty ("path", path.getFullPathName(), nullptr);
    s.setProperty ("bpm", 93.5, nullptr);
    s.setProperty ("firstBeat", 0.25, nullptr);
    s.setProperty ("key", 7, nullptr);
    s.setProperty ("minor", true, nullptr);
    s.setProperty ("bpmFromUser", true, nullptr);
    s.setProperty ("keyFromUser", true, nullptr);
    const int idx[] = { 0, 5, 17 };
    const double cues[] = { 0.5, 1.75, 3.0 };
    for (int k = 0; k < 3; ++k)
    {
        juce::ValueTree t ("Pad");
        t.setProperty ("index", idx[k], nullptr);
        t.setProperty ("cue", cues[k], nullptr);
        t.setProperty ("end", -1.0, nullptr);
        t.setProperty ("gain", -3.0f, nullptr);
        t.setProperty ("favorite", k == 1, nullptr);
        s.appendChild (t, nullptr);
    }
    root.appendChild (s, nullptr);
    juce::MemoryBlock mb;
    if (auto xml = root.createXml())
        juce::AudioProcessor::copyXmlToBinary (*xml, mb);
    return mb;
}

static juce::ValueTree sampleOf (FlayrChopProcessor& p)
{
    juce::MemoryBlock mb;
    p.getStateInformation (mb);
    const auto xml = juce::AudioProcessor::getXmlFromBinary (mb.getData(), (int) mb.getSize());
    return xml != nullptr ? juce::ValueTree::fromXml (*xml).getChildWithName ("Sample") : juce::ValueTree();
}

// The saved Sample subtree carries the project's path, tempo, key and pads.
static void expectProject (const juce::ValueTree& s, const juce::File& path, const char* what)
{
    CHECK (s.isValid(), "%s: no Sample in saved state", what);
    CHECK (s.getProperty ("path").toString() == path.getFullPathName(), "%s: path '%s'", what, s.getProperty ("path").toString().toRawUTF8());
    CHECK (near (s.getProperty ("bpm", 0.0), 93.5), "%s: bpm %f", what, (double) s.getProperty ("bpm", 0.0));
    CHECK (near (s.getProperty ("firstBeat", 0.0), 0.25), "%s: firstBeat %f", what, (double) s.getProperty ("firstBeat", 0.0));
    CHECK ((int) s.getProperty ("key", -1) == 7, "%s: key %d", what, (int) s.getProperty ("key", -1));
    CHECK ((bool) s.getProperty ("minor", false), "%s: minor lost", what);
    CHECK ((bool) s.getProperty ("bpmFromUser", false) && (bool) s.getProperty ("keyFromUser", false), "%s: user flags lost", what);
    const auto p0 = s.getChildWithProperty ("index", 0), p5 = s.getChildWithProperty ("index", 5), p17 = s.getChildWithProperty ("index", 17);
    CHECK (p0.isValid() && near (p0.getProperty ("cue"), 0.5), "%s: pad 0 lost", what);
    CHECK (p5.isValid() && near (p5.getProperty ("cue"), 1.75) && (bool) p5.getProperty ("favorite"), "%s: pad 5 lost", what);
    CHECK (p17.isValid() && near (p17.getProperty ("cue"), 3.0), "%s: pad 17 lost", what);
    CHECK (p0.isValid() && near (p0.getProperty ("gain"), -3.0), "%s: pad gain lost", what);
}

static void reopen (FlayrChopProcessor& from, FlayrChopProcessor& to)
{
    juce::MemoryBlock mb;
    from.getStateInformation (mb);
    to.setStateInformation (mb.getData(), (int) mb.getSize());
}

static void testSliceWorkflow (const juce::File& wav)
{
    constexpr int first = 0, second = 17, empty = 47, live = 63;
    FlayrChopProcessor proc;
    proc.prepareToPlay (48000.0, 256);
    const auto old = projectState (wav);
    proc.setStateInformation (old.getData(), (int) old.getSize());
    const bool loaded = waitLoaded (proc);
    CHECK (loaded, "slice workflow: project did not load");
    if (! loaded)
        return;

    CHECK (! proc.getPad (first).reverse && ! proc.getPad (second).reverse, "older pads play forward");
    CHECK (! proc.getPad (first).repitch && ! proc.getPad (second).repitch, "older pads retain Stretch mode");
    proc.select (empty, false);
    CHECK (proc.selectedPad == empty && ! proc.getPad (empty).hasCue(), "selecting an empty pad leaves it empty");
    CHECK (! proc.reverseSlices ({ empty, -1, chop::kNumPads }), "reverse ignores empty and invalid pads");

    proc.setPlayhead (2.0);
    proc.createSliceAtPlayhead (empty);
    proc.setPlayhead (2.2);
    proc.createSliceAtPlayhead (empty);
    CHECK (near (proc.getPad (empty).cue, 2.0), "create at playhead adds only one slice and preserves it on a repeated request");

    constexpr int rangePad = 49;
    proc.assignSliceRange (rangePad, 3.5, 4.25);
    CHECK (near (proc.getPad (rangePad).cue, 3.5) && near (proc.padEnd (rangePad), 4.25),
           "range assignment stores both boundaries");

    juce::AudioBuffer<float> audio (2, 256);
    juce::MidiBuffer midi;
    midi.addEvent (juce::MidiMessage::noteOn (1, proc.getPadNote (live), (juce::uint8) 100), 0);
    proc.processBlock (audio, midi);
    pump (0.15);
    CHECK (near (proc.getPad (live).cue, 2.2), "a MIDI hit still creates a cue at the playhead");

    CHECK (proc.reverseSlices ({ first, second, 48 }), "reverse edits populated slices");
    CHECK (proc.getPad (first).reverse && proc.getPad (second).reverse
           && ! proc.getPad (empty).reverse && ! proc.getPad (48).reverse, "reverse only updates eligible targets");
    CHECK (proc.undo() && ! proc.getPad (first).reverse && ! proc.getPad (second).reverse, "one undo reverses the batch");
    CHECK (proc.redo() && proc.getPad (first).reverse && proc.getPad (second).reverse, "one redo restores the batch");

    proc.setPadNote (second, 112);
    CHECK (proc.getPadNote (second) == 112, "test pad has a custom MIDI note");
    proc.select (first, false);
    pump (0.25);
    proc.triggerPadFromUI (second, true);
    proc.processBlock (audio, midi);
    const auto position = [&] {
        for (const auto& v : proc.sampler.views)
            if (v.pad.load() == second)
                return (double) v.sourceSec.load();
        return -1.0;
    };
    const auto before = position();
    proc.processBlock (audio, midi);
    CHECK (before > 3.0 && position() > 3.0 && position() < before,
           "absolute pad audition addresses the remapped slice and plays it backwards");
    CHECK (proc.bank == 0 && proc.selectedPad == first, "audition is independent of selection and keyboard bank");
    proc.triggerPadFromUI (second, false);

    auto pitchedPad = proc.getPad (second);
    pitchedPad.keyShift = -3;
    proc.setPad (second, pitchedPad);
    CHECK (proc.transposeSlices ({ first, second, 48 }, 1)
           && proc.getPad (first).keyShift == 1 && proc.getPad (second).keyShift == -2
           && proc.getPad (48).keyShift == 0, "transpose applies relative pitch to populated targets");
    CHECK (proc.transposeSlices ({ first, second }, -12)
           && proc.getPad (first).keyShift == -11 && proc.getPad (second).keyShift == -14,
           "octave transpose preserves each pad's pitch offset");
    CHECK (proc.transposeSlices ({ first, second }, -24)
           && proc.getPad (first).keyShift == -24 && proc.getPad (second).keyShift == -24
           && ! proc.transposeSlices ({ first, second }, -1), "transpose clamps to the existing pitch range");
    CHECK (proc.undo() && proc.getPad (first).keyShift == 0 && proc.getPad (second).keyShift == -3,
           "a series of transpose steps is one undo gesture");

    constexpr int noSlice = 48;
    CHECK (proc.scaleSliceSpeed ({ first, second, noSlice }, 2.0)
           && near (proc.getPad (first).speed(), 2.0) && near (proc.getPad (second).speed(), 2.0)
           && near (proc.getPad (noSlice).speed(), 1.0), "double speed applies only to populated targets");
    CHECK (proc.scaleSliceSpeed ({ second }, 0.5) && near (proc.getPad (second).speed(), 1.0),
           "half speed is relative to the current speed");
    CHECK (proc.toggleSliceRepitch ({ first, second, noSlice })
           && proc.getPad (first).repitch && proc.getPad (second).repitch && ! proc.getPad (noSlice).repitch,
           "Repitch switches the selected slices together");
    CHECK (proc.undo() && ! proc.getPad (first).repitch && ! proc.getPad (second).repitch
           && near (proc.getPad (first).speed(), 2.0), "undo changes Repitch without undoing speed");
    CHECK (proc.redo() && proc.getPad (first).repitch && proc.getPad (second).repitch, "redo restores Repitch");

    FlayrChopProcessor restored;
    reopen (proc, restored);
    CHECK (waitLoaded (restored) && restored.getPad (first).reverse && restored.getPad (second).reverse
           && ! restored.getPad (empty).reverse, "host state round trip keeps per-pad directions");
    CHECK (restored.getPad (first).repitch && restored.getPad (second).repitch
           && near (restored.getPad (first).speed(), 2.0) && near (restored.getPad (second).speed(), 1.0),
           "host state round trip remembers the independent speeds and Repitch modes");
    CHECK (restored.scaleSliceSpeed ({ first }, 20.0) && near (restored.getPad (first).speed(), chop::Pad::maxSpeed)
           && ! restored.scaleSliceSpeed ({ first }, 2.0), "double at the speed limit is a no-op");
    CHECK (restored.reverseSlices ({ first, second }) && ! restored.getPad (first).reverse
           && ! restored.getPad (second).reverse, "reverse toggles a reversed selection back to forward");
}


// Clipboard, slice creation and the empty-pad settings that must survive it.
static bool loadTrack (FlayrChopProcessor& proc, const juce::File& f)
{
    const auto before = proc.getSample();
    proc.loadFile (f);
    const auto t0 = juce::Time::getMillisecondCounterHiRes();
    while (proc.getSample() == before || proc.getBusy() != FlayrChopProcessor::Busy::None)
    {
        if (juce::Time::getMillisecondCounterHiRes() - t0 > 60000)
            return false;
        pump (0.02);
    }
    pump (0.05);
    return true;
}

static void testClipboardAndEmptySettings (const juce::File& longWav, const juce::File& shortWav)
{
    FlayrChopProcessor proc;
    proc.prepareToPlay (48000.0, 256);
    CHECK (loadTrack (proc, longWav), "clipboard: track did not load");
    if (! proc.hasSample())
        return;
    proc.snapUI = false;

    auto put = [&] (int pad, double cue) {
        chop::Pad p = proc.getPad (pad);
        p.cue = cue;
        proc.setPad (pad, p);
    };
    put (20, 3.0);
    put (22, 4.0);
    put (23, 4.5);

    CHECK (! proc.canPastePadsAt (30), "clipboard: an empty clipboard cannot paste");
    proc.copyPadsToClipboard ({ 0 + 60 }); // an empty pad is not copyable
    CHECK (! proc.canPastePadsAt (30), "clipboard: empty pads are not copied");

    proc.copyPadsToClipboard ({ 20 });
    CHECK (proc.canPastePadsAt (40) && proc.canPastePadsAt (chop::kNumPads - 1), "clipboard: single pad pastes at the last valid slot");
    CHECK (! proc.canPastePadsAt (chop::kNumPads) && ! proc.canPastePadsAt (-1), "clipboard: destinations outside the pads are rejected");
    proc.pastePadsAt (40);
    CHECK (near (proc.getPad (40).cue, 3.0) && proc.getPad (20).hasCue(), "clipboard: single copy keeps the source");

    // Non-contiguous / sparse selections keep their relative positions, across banks.
    proc.copyPadsToClipboard ({ 23, 20, 22 });
    CHECK (proc.canPastePadsAt (30), "clipboard: sparse selection pastes");
    CHECK (! proc.canPastePadsAt (chop::kNumPads - 3), "clipboard: the whole group must fit");
    CHECK (proc.canPastePadsAt (chop::kNumPads - 4), "clipboard: the last valid group destination");
    proc.pastePadsAt (30);
    CHECK (near (proc.getPad (30).cue, 3.0) && ! proc.getPad (31).hasCue() && near (proc.getPad (32).cue, 4.0)
           && near (proc.getPad (33).cue, 4.5), "clipboard: relative offsets are preserved");
    proc.pastePadsAt (14); // crosses from bank A into bank B
    CHECK (near (proc.getPad (14).cue, 3.0) && near (proc.getPad (16).cue, 4.0) && near (proc.getPad (17).cue, 4.5),
           "clipboard: paste across a bank boundary");
    proc.pastePadsAt (40); // replaces the populated destination
    CHECK (near (proc.getPad (40).cue, 3.0) && near (proc.getPad (42).cue, 4.0), "clipboard: populated destinations are replaced");

    // A different track: the clipboard belongs to the old audio.
    proc.copyPadsToClipboard ({ 23 });
    CHECK (proc.canPastePadsAt (50), "clipboard: ready before the track changes");
    CHECK (loadTrack (proc, shortWav), "clipboard: second track did not load");
    CHECK (! proc.canPastePadsAt (50), "clipboard: cleared when a new track loads");
    const auto before50 = proc.getPad (50);
    proc.pastePadsAt (50);
    CHECK (proc.getPad (50).cue == before50.cue, "clipboard: nothing is pasted after a track change");
    // It came in beside the first: that one's slices stay, on their own track.
    const auto tracks = proc.getTracks();
    CHECK (tracks.size() == 2 && tracks[1].onScreen && ! tracks[0].onScreen, "tracks: the second one is beside the first, on screen");
    const double shortLen = proc.getSample()->lengthSec();
    int ownPads = 0, otherPads = 0;
    for (int i = 0; i < chop::kNumPads; ++i)
        if (proc.getPad (i).hasCue())
        {
            if (proc.getPad (i).track == proc.getActiveTrack())
            {
                ++ownPads;
                CHECK (proc.getPad (i).cue < shortLen, "clipboard: pad %d lies inside the new audio", i);
            }
            else
                ++otherPads;
        }
    CHECK (ownPads > 0 && otherPads > 0, "tracks: slices of both (%d and %d)", ownPads, otherPads);
    // Back to the first and again: the pads stay where they are.
    const int first = tracks[0].id, second = tracks[1].id;
    CHECK (proc.showTrack (first) && proc.getActiveTrack() == first && near (proc.getSample()->lengthSec(), 5.0), "tracks: the first one is back on screen");
    CHECK (proc.showTrack (second) && near (proc.getSample()->lengthSec(), shortLen), "tracks: and the second");
    proc.removeTrack (second);
    CHECK (proc.getTracks().size() == 1 && proc.getActiveTrack() == first, "tracks: closing one puts another on screen");
    for (int i = 0; i < chop::kNumPads; ++i)
        CHECK (! proc.getPad (i).hasCue() || proc.getPad (i).track == first, "tracks: its slices went with it (pad %d)", i);
    proc.removeTrack (first);
    CHECK (proc.getTracks().empty() && ! proc.hasSample(), "tracks: closing the last leaves none");

    // Empty-pad settings survive every slice-creation path.
    CHECK (loadTrack (proc, longWav), "empty settings: reload failed");
    proc.snapUI = false;
    auto configure = [&] (int pad) {
        chop::Pad p = proc.getPad (pad);
        p.gainDb = -6.0f; p.pan = 0.5f; p.filter = 0.4f; p.ownEnv = true; p.env.amp.attackMs = 7.0f; p.env.amp.releaseMs = 120.0f;
        p.keyShift = 3.0f; p.stretch = 25.0f;
        proc.setPad (pad, p);
    };
    auto intact = [&] (int pad) {
        const auto p = proc.getPad (pad);
        return p.gainDb == -6.0f && p.pan == 0.5f && p.filter == 0.4f && p.env.amp.attackMs == 7.0f
            && p.env.amp.releaseMs == 120.0f && p.keyShift == 3.0f && p.stretch == 25.0f;
    };
    constexpr int a = 52, b = 53, c = 54;
    configure (a); configure (b); configure (c);
    CHECK (! proc.getPad (a).hasCue() && intact (a), "empty settings: configuring an empty pad leaves it empty");

    proc.setPlayhead (2.0);
    proc.setCueAtPlayhead (a);
    CHECK (near (proc.getPad (a).cue, 2.0) && intact (a), "empty settings: create at playhead keeps the settings");
    CHECK (proc.undo() && ! proc.getPad (a).hasCue() && intact (a), "empty settings: undo returns to the configured empty pad");
    CHECK (proc.redo() && near (proc.getPad (a).cue, 2.0) && intact (a), "empty settings: redo");

    proc.assignSliceRange (b, 3.5, 4.25);
    CHECK (near (proc.getPad (b).cue, 3.5) && near (proc.padEnd (b), 4.25) && intact (b),
           "empty settings: range assignment keeps the settings");

    proc.setPlayhead (1.1);
    juce::AudioBuffer<float> audio (2, 256);
    juce::MidiBuffer midi;
    midi.addEvent (juce::MidiMessage::noteOn (1, proc.getPadNote (c), (juce::uint8) 100), 0);
    proc.processBlock (audio, midi);
    pump (0.15);
    CHECK (proc.getPad (c).hasCue() && intact (c), "empty settings: a MIDI cue keeps the settings");
}


// Built-in rhythmic patterns: definitions, live playback on the pads, and the exported MIDI clip.
static void testPadStrips (const juce::File& wav)
{
    FlayrChopProcessor proc;
    proc.prepareToPlay (48000.0, 512);
    CHECK (loadTrack (proc, wav), "strips: track did not load");
    if (! proc.hasSample())
        return;
    proc.snapUI = false;
    int pad = -1;
    for (int i = 0; i < chop::kNumPads && pad < 0; ++i)
        if (proc.getPad (i).hasCue())
            pad = i;
    CHECK (pad >= 0, "strips: the track has a slice to play");
    if (pad < 0)
        return;

    CHECK (proc.apvts.getParameter ("ott") != nullptr && proc.apvts.getRawParameterValue ("ott")->load() == 0.0f, "ott: the master OTT amount exists and starts off");

    // New pads play while held; shift-click ranges; select-all spans every bank.
    CHECK (chop::Pad {}.mode == chop::PadMode::Gate, "pads default to Gate");
    proc.select (2, false);
    proc.selectRange (6);
    CHECK (proc.getSelection() == std::vector<int> ({ 2, 3, 4, 5, 6 }) && proc.selectedPad == 6, "shift-click selects 2..6");
    proc.selectRange (0);
    CHECK (proc.getSelection() == std::vector<int> ({ 0, 1, 2 }), "the range keeps its anchor and can run backwards");
    proc.select (9, false);
    proc.select (11, true);
    proc.selectRange (13);
    CHECK (proc.getSelection() == std::vector<int> ({ 11, 12, 13 }), "a ctrl-click starts a new range");
    proc.selectAll (-1);
    int populated = 0;
    for (int i = 0; i < chop::kNumPads; ++i)
        populated += proc.getPad (i).hasCue() ? 1 : 0;
    CHECK ((int) proc.getSelection().size() == populated && populated > 0, "select all picks every populated pad (%d)", populated);

    // Settings on a pad survive save/restore and undo/redo.
    chop::PadFx fx;
    fx.out = 4;
    fx.eqGain[2] = -6.0f;
    fx.eqFreq[2] = 900.0f;
    fx.drive = 0.5f;
    fx.delayMix = 0.25f;
    fx.reverbMix = 0.4f;
    proc.updatePads ({ pad }, [fx] (chop::Pad& p) { p.fx = fx; }, "test strip");
    CHECK (proc.getPad (pad).fx == fx, "strips: the edit lands");
    juce::MemoryBlock saved;
    proc.getStateInformation (saved);
    FlayrChopProcessor copy;
    copy.prepareToPlay (48000.0, 512);
    copy.setStateInformation (saved.getData(), (int) saved.getSize());
    CHECK (waitIdle (copy), "strips: restore still busy");
    CHECK (copy.getPad (pad).fx == fx, "strips: a pad's EQ, effects and output survive save and restore");
    CHECK (proc.getPad (pad == 0 ? 1 : 0).fx == chop::PadFx {}, "strips: other pads stay clean");
    CHECK (proc.undo() && proc.getPad (pad).fx == chop::PadFx {}, "strips: undo removes the strip settings");
    CHECK (proc.redo() && proc.getPad (pad).fx == fx, "strips: redo brings them back");

    // A tampered state string is clamped, never trusted.
    {
        const auto bad = chop::PadFx::fromString ("99;1,2,3,4,5;99,99,99,99,99;50,50,50,50,50;9,9,9,9,-3,1,1,1");
        CHECK (bad.out == chop::kMaxOutputBuses - 1 && bad.eqGain[0] == chop::PadFx::eqMaxGain && bad.eqFreq[0] == chop::PadFx::eqMinHz,
               "strips: out-of-range values from a project are clamped");
    }

    // Multiple outputs: enable Out 2 and route the pad there.
    auto layout = proc.getBusesLayout();
    CHECK (layout.outputBuses.size() == chop::kMaxOutputBuses, "strips: %d output buses declared", layout.outputBuses.size());
    CHECK (! layout.outputBuses[1].isDisabled() == false, "strips: extra outputs start switched off");
    layout.outputBuses.getReference (1) = juce::AudioChannelSet::stereo();
    CHECK (proc.setBusesLayout (layout), "strips: the host can enable Out 2");
    proc.prepareToPlay (48000.0, 512);
    proc.updatePads ({ pad }, [] (chop::Pad& p) { p.fx = chop::PadFx {}; p.fx.out = 1; }, "route");

    auto run = [&] (int channels) {
        juce::AudioBuffer<float> audio (channels, 512);
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, proc.getPadNote (pad), (juce::uint8) 127), 0);
        float main = 0.0f, extra = 0.0f;
        for (int b = 0; b < 40; ++b)
        {
            proc.processBlock (audio, midi);
            midi.clear();
            main = juce::jmax (main, audio.getMagnitude (0, 0, 512), audio.getMagnitude (1, 0, 512));
            if (channels >= 4)
                extra = juce::jmax (extra, audio.getMagnitude (2, 0, 512), audio.getMagnitude (3, 0, 512));
        }
        return std::pair<float, float> { main, extra };
    };
    const auto routed = run (4);
    CHECK (routed.second > 0.01f && routed.first < 1e-6f, "strips: a pad routed to Out 2 is on channels 3-4 only (main %.4f, out2 %.4f)", routed.first, routed.second);

    // Switch Out 2 off again: the same pad plays on the main output.
    layout.outputBuses.getReference (1) = juce::AudioChannelSet::disabled();
    CHECK (proc.setBusesLayout (layout), "strips: the host can disable Out 2");
    proc.prepareToPlay (48000.0, 512);
    const auto fallback = run (2);
    CHECK (fallback.first > 0.01f, "strips: with Out 2 off the pad plays on main (%.4f)", fallback.first);

    // An effect tail keeps going after the note, and the output stays finite.
    proc.updatePads ({ pad }, [] (chop::Pad& p) { p.fx = chop::PadFx {}; p.fx.reverbMix = 1.0f; p.fx.delayMix = 0.8f; p.fx.drive = 1.0f; p.fx.crush = 1.0f; p.fx.chorus = 1.0f; }, "all fx");
    {
        juce::AudioBuffer<float> audio (2, 512);
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, proc.getPadNote (pad), (juce::uint8) 127), 0);
        bool finite = true;
        float peak = 0.0f;
        for (int b = 0; b < 400; ++b)
        {
            proc.processBlock (audio, midi);
            midi.clear();
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < 512; ++i)
                {
                    finite = finite && std::isfinite (audio.getSample (ch, i));
                    peak = juce::jmax (peak, std::abs (audio.getSample (ch, i)));
                }
        }
        CHECK (finite && peak > 0.01f && peak <= 4.0f, "strips: every effect at once stays finite and bounded (peak %.3f)", peak);
    }
}

// The persisted step row (including a pre-gate four-field project) loads back unchanged.
static void testSequencePersistence (FlayrChopProcessor& proc)
{
    // Persisted choices survive a save and restore, including an edited step.
    chop::Step custom;
    custom.note = 72;
    custom.velocity = 64;
    custom.length = 2;
    custom.gate = 25;
    custom.chance = 40;
    proc.setStep (7, custom);
    proc.setSequenceRate (2);
    proc.setSequenceGate (0.5f);
    juce::MemoryBlock state;
    proc.getStateInformation (state);
    // On the heap: a processor is a large object, and two of them beside the caller's own
    // would blow this test's stack frame past the main thread's guard page.
    auto copy = std::make_unique<FlayrChopProcessor> ();
    copy->prepareToPlay (48000.0, 512);
    copy->setStateInformation (state.getData(), (int) state.getSize());
    const auto restored = copy->getStep (7);
    CHECK (restored.note == 72 && restored.velocity == 64 && restored.length == 2 && restored.gate == 25 && restored.chance == 40,
           "sequence: the edited step is saved (chance %d)", (int) restored.chance);
    CHECK (copy->getSequenceRate() == 2 && near (copy->getSequenceGate(), 0.5), "sequence: rate and gate are saved");
    CHECK (! copy->isSequenceRunning(), "sequence: a restored project does not start playing by itself");

    // A project saved before per-step gate (four fields a step) still loads: its steps follow the
    // global gate, so it sounds as it did.
    if (auto xml = FlayrChopProcessor::parseState (state.getData(), (int) state.getSize()))
    {
        auto tree = juce::ValueTree::fromXml (*xml);
        auto ui = tree.getChildWithName ("UI");
        juce::StringArray tokens;
        tokens.addTokens (ui.getProperty ("sequence").toString(), " ", "");
        juce::StringArray legacy;
        for (auto& t : tokens)
        {
            juce::StringArray f;
            f.addTokens (t, ",", "");
            while (f.size() > 4)
                f.remove (4);
            legacy.add (f.joinIntoString (","));
        }
        ui.setProperty ("sequence", legacy.joinIntoString (" "), nullptr);
        juce::MemoryBlock legacyState;
        if (auto legacyXml = tree.createXml())
            juce::AudioProcessor::copyXmlToBinary (*legacyXml, legacyState);
        auto legacyProc = std::make_unique<FlayrChopProcessor> ();
        legacyProc->prepareToPlay (48000.0, 512);
        legacyProc->setStateInformation (legacyState.getData(), (int) legacyState.getSize());
        const auto step = legacyProc->getStep (7);
        CHECK (step.note == 72 && step.velocity == 64 && step.gate == -1 && step.chance == 100,
               "sequence: a four-field step loads and follows the global gate (note %d vel %d gate %d len %d pad %d)",
               (int) step.note, (int) step.velocity, (int) step.gate, (int) step.length, (int) step.pad);
        CHECK (near (step.gateFraction (legacyProc->getSequenceGate()), legacyProc->getSequenceGate()),
               "sequence: its effective gate is the restored global one");
    }}


// A project or kit from 1.3: every pad had its own attack/release plus GLOBAL's offsets, and GLOBAL
// had velocity sensitivity. They open sounding as they did: the envelope most pads used becomes the
// instrument's, a pad that differed gets its own, and the sensitivity moves to today's knob.
static juce::MemoryBlock legacyEnvelopeState (const juce::File& path, const juce::Identifier& paramsType, bool asKit)
{
    juce::ValueTree root ("FlayrChop");
    root.setProperty ("version", "1.3.0", nullptr);
    if (! asKit)
    {
        juce::ValueTree params (paramsType);
        auto param = [&] (const char* id, float v) {
            juce::ValueTree p ("PARAM");
            p.setProperty ("id", id, nullptr);
            p.setProperty ("value", v, nullptr);
            params.appendChild (p, nullptr);
        };
        param ("attack", 4.0f);
        param ("release", 10.0f);
        param ("velocity", 70.0f);
        param ("volume", -2.0f);
        root.appendChild (params, nullptr);
    }
    juce::ValueTree s ("Sample");
    s.setProperty ("path", path.getFullPathName(), nullptr);
    const struct { int index; double cue; float attack, release; } pads[] = {
        { 0, 0.5, 1.0f, 40.0f }, { 1, 1.0, 1.0f, 40.0f }, { 2, 1.5, 1.0f, 40.0f }, { 3, 2.0, 25.0f, 600.0f } };
    for (const auto& d : pads)
    {
        juce::ValueTree t ("Pad");
        t.setProperty ("index", d.index, nullptr);
        t.setProperty ("cue", d.cue, nullptr);
        t.setProperty ("attack", d.attack, nullptr);
        t.setProperty ("release", d.release, nullptr);
        s.appendChild (t, nullptr);
    }
    root.appendChild (s, nullptr);
    juce::MemoryBlock mb;
    if (auto xml = root.createXml())
        juce::AudioProcessor::copyXmlToBinary (*xml, mb);
    return mb;
}

static void testLegacyEnvelopes (const juce::File& wav, const juce::File& dir)
{
    {
        auto proc = std::make_unique<FlayrChopProcessor>();
        proc->prepareToPlay (48000.0, 512);
        const auto st = legacyEnvelopeState (wav, proc->apvts.state.getType(), false);
        proc->setStateInformation (st.getData(), (int) st.getSize());
        CHECK (waitLoaded (*proc), "legacy envelopes: the project's sample loads");
        auto value = [&] (const char* id) { return (double) proc->apvts.getRawParameterValue (id)->load(); };
        CHECK (std::abs (value ("msAttack") - 5.0) < 0.05 && std::abs (value ("msRelease") - 50.0) < 0.05,
               "legacy envelopes: most pads' envelope plus the old offsets is the instrument's (%.2f / %.2f)",
               value ("msAttack"), value ("msRelease"));
        CHECK (std::abs (value ("msVelocity") - 70.0) < 0.05, "legacy envelopes: velocity sensitivity carries over (%.2f)", value ("msVelocity"));
        CHECK (std::abs (value ("volume") + 2.0) < 0.05, "legacy envelopes: other parameters still load");
        CHECK (! proc->getPad (0).ownEnv && ! proc->getPad (1).ownEnv && ! proc->getPad (2).ownEnv,
               "legacy envelopes: pads like the instrument follow it");
        const auto odd = proc->getPad (3);
        CHECK (odd.ownEnv && std::abs (odd.env.amp.attackMs - 29.0f) < 0.05f && std::abs (odd.env.amp.releaseMs - 610.0f) < 0.05f,
               "legacy envelopes: a pad that differed keeps its own (%d, %.2f / %.2f)", (int) odd.ownEnv,
               odd.env.amp.attackMs, odd.env.amp.releaseMs);

        // And it saves back in today's form, which reopens the same.
        auto again = std::make_unique<FlayrChopProcessor>();
        again->prepareToPlay (48000.0, 512);
        juce::MemoryBlock saved;
        proc->getStateInformation (saved);
        again->setStateInformation (saved.getData(), (int) saved.getSize());
        CHECK (waitLoaded (*again), "legacy envelopes: the saved project reopens");
        CHECK (again->getPad (3).ownEnv && std::abs (again->getPad (3).env.amp.releaseMs - 610.0f) < 0.05f
                   && ! again->getPad (0).ownEnv,
               "legacy envelopes: survive a save and reopen");
    }
    {
        // A 1.3 kit: pads unlike today's envelope keep theirs; the others follow it.
        const auto kit = dir.getChildFile ("legacy.flayrkit");
        const auto st = legacyEnvelopeState (wav, "Parameters", true);
        kit.replaceWithData (st.getData(), st.getSize());
        auto proc = std::make_unique<FlayrChopProcessor>();
        proc->prepareToPlay (48000.0, 512);
        CHECK (loadTrack (*proc, wav), "legacy kit: a track to load it onto");
        juce::String error;
        CHECK (proc->loadKit (kit, error), "legacy kit: loads (%s)", error.toRawUTF8());
        CHECK (waitLoaded (*proc), "legacy kit: settles");
        const float instAttack = proc->apvts.getRawParameterValue ("msAttack")->load();
        const float instRelease = proc->apvts.getRawParameterValue ("msRelease")->load();
        const auto plain = proc->getPad (0), odd = proc->getPad (3);
        CHECK (odd.ownEnv && std::abs (odd.env.amp.attackMs - 25.0f) < 0.05f && std::abs (odd.env.amp.releaseMs - 600.0f) < 0.05f,
               "legacy kit: a pad with its own envelope keeps it");
        CHECK (plain.ownEnv == (std::abs (instAttack - 1.0f) > 0.05f || std::abs (instRelease - 40.0f) > 0.05f),
               "legacy kit: a default pad has its own envelope only where today's differs");
    }
}

static void testSequence (const juce::File& wav, const juce::File& dir)
{
    const auto& patterns = chop::builtInPatterns();
    CHECK (patterns.size() >= 10, "sequence: a useful preset library (%d)", (int) patterns.size());
    for (const auto& pat : patterns)
    {
        CHECK (pat.count > 0 && pat.steps == 16, "sequence: %s has events on a one-bar loop", pat.name);
        bool valid = true;
        std::array<bool, 16> stepsSeen {};
        for (int i = 0; i < pat.count; ++i)
        {
            const auto& e = pat.events[(size_t) i];
            valid = valid && e.step >= 0 && e.step < pat.steps && e.velocity >= 1 && e.velocity <= 127 && e.length > 0.0f;
            if (e.step >= 0 && e.step < 16)
            {
                valid = valid && ! stepsSeen[(size_t) e.step]; // one hit a step: the row can hold it
                stepsSeen[(size_t) e.step] = true;
            }
        }
        CHECK (valid, "sequence: %s events are in range and one a step", pat.name);
    }

    // A preset becomes the row: pads fill it when there are pads, notes when there are none.
    const auto withPads = chop::presetSequence (0, { 2, 5, 9 });
    CHECK (withPads.used(), "sequence: a preset fills the row");
    CHECK (withPads.steps[0].pad == 2 || withPads.steps[0].pad == 5 || withPads.steps[0].pad == 9,
           "sequence: a filled step plays one of the pads");
    const auto fromNotes = chop::presetSequence (0, {});
    CHECK (fromNotes.used() && fromNotes.steps[0].pad == -1 && fromNotes.steps[0].note >= 60,
           "sequence: with no pads, a preset plays notes from C3 up");

    // Pad, note, velocity and length survive the packed form the audio thread reads.
    chop::Step st;
    st.pad = -1;
    st.note = 67;
    st.velocity = 96;
    st.length = 3;
    const auto back = chop::Sequence::unpack (chop::Sequence::pack (st));
    CHECK (back.pad == -1 && back.note == 67 && back.velocity == 96 && back.length == 3, "sequence: a step round trips");

    // Per-step gate survives the packed form too; -1 means "follow the global gate".
    st.gate = 35;
    const auto gated = chop::Sequence::unpack (chop::Sequence::pack (st));
    CHECK (gated.gate == 35 && gated.velocity == 96 && gated.note == 67, "sequence: a step's own gate round trips in the packed form");
    CHECK (back.chance == 100, "sequence: a step plays every time unless told otherwise");
    {
        auto maybe = st;
        maybe.chance = 37;
        maybe.gate = 100;
        maybe.note = 127;
        maybe.length = chop::Step::maxLength;
        const auto m = chop::Sequence::unpack (chop::Sequence::pack (maybe));
        CHECK (m.chance == 37 && m.gate == 100 && m.note == 127 && m.length == chop::Step::maxLength && m.velocity == 96,
               "sequence: chance round trips in the packed form beside full-width fields");
        maybe.chance = 250;
        CHECK (chop::Sequence::unpack (chop::Sequence::pack (maybe)).chance == 100, "sequence: chance is clamped to 100");
        // The dice: 0 never, 100 always, 50 about half the time.
        chop::StepDice dice;
        int never = 0, always = 0, half = 0, quarter = 0;
        for (int i = 0; i < 10000; ++i)
        {
            never += dice.plays (0) ? 1 : 0;
            always += dice.plays (100) ? 1 : 0;
            half += dice.plays (50) ? 1 : 0;
            quarter += dice.plays (25) ? 1 : 0;
        }
        CHECK (never == 0 && always == 10000, "sequence: 0 %% never plays, 100 %% always (%d, %d)", never, always);
        CHECK (half > 4700 && half < 5300 && quarter > 2200 && quarter < 2800,
               "sequence: 50 %% and 25 %% play about that often (%d, %d of 10000)", half, quarter);
    }
    CHECK (near (gated.gateFraction (0.8f), 0.35), "sequence: an explicit gate overrides the global one");
    CHECK (near (back.gateFraction (0.8f), 0.8) && back.gate == -1, "sequence: a step without its own gate follows the global one");
    chop::Step wild;
    wild.pad = 100;
    wild.length = 9;
    wild.gate = 120;
    const auto tamed = chop::Sequence::unpack (chop::Sequence::pack (wild));
    CHECK (tamed.gate == 100 && tamed.pad == 63 && tamed.length == chop::Step::maxLength,
           "sequence: out-of-range fields are clamped in the packed form");

    // Motion order: up walks the pads, down walks them backwards, up-down bounces without repeating.
    CHECK (chop::motionSlot (chop::Motion::Up, 5, 4) == 1 && chop::motionSlot (chop::Motion::Down, 0, 4) == 3,
           "sequence: up and down motion");
    int bounce[8];
    for (int k = 0; k < 8; ++k)
        bounce[k] = chop::motionSlot (chop::Motion::UpDown, k, 4);
    CHECK (bounce[0] == 0 && bounce[3] == 3 && bounce[4] == 2 && bounce[5] == 1 && bounce[6] == 0 && bounce[7] == 1,
           "sequence: up-down bounces (0 1 2 3 2 1 0 1)");
    CHECK (chop::motionSlot (chop::Motion::Up, 3, 1) == 0, "sequence: one pad always plays slot 0");

    FlayrChopProcessor proc;
    proc.prepareToPlay (48000.0, 512);
    CHECK (loadTrack (proc, wav), "sequence: track did not load");
    if (! proc.hasSample())
        return;
    proc.snapUI = false;

    proc.select (3, false);
    proc.refreshSequencePads();
    const auto bankPads = proc.getSequencePads();
    CHECK (bankPads.size() >= 4, "sequence: a single selected pad means the bank's pads (%d pads)", (int) bankPads.size());
    proc.select (2, false);
    proc.select (5, true);
    proc.select (9, true);
    proc.refreshSequencePads();
    const auto chosen = proc.getSequencePads();
    CHECK (chosen == std::vector<int> ({ 2, 5, 9 }), "sequence: two or more selected pads are the row's pads");

    // Running: the audio thread starts pads on its own.
    proc.applySequencePreset (0);
    proc.setSequenceRate (1);
    CHECK (! proc.isSequenceRunning(), "sequence: off until started");
    juce::AudioBuffer<float> audio (2, 512);
    juce::MidiBuffer midi;
    proc.processBlock (audio, midi);
    CHECK (audio.getMagnitude (0, 512) == 0.0f, "sequence: silent while stopped");
    CHECK (proc.getSequence().used(), "sequence: the preset is in the row before it starts");
    proc.setSequenceRunning (true);
    float peak = 0.0f;
    for (int b = 0; b < 80; ++b)
    {
        midi.clear();
        proc.processBlock (audio, midi);
        peak = juce::jmax (peak, audio.getMagnitude (0, 512));
    }
    CHECK (peak > 0.0f, "sequence: a running row plays the pads");

    // A row whose every step has 0 % chance plays nothing.
    {
        proc.setSequenceRunning (false);
        midi.clear();
        proc.processBlock (audio, midi);
        for (int i = 0; i < chop::Sequence::numSteps; ++i)
        {
            auto step = proc.getStep (i);
            step.chance = 0;
            proc.setStep (i, step);
        }
        for (int b = 0; b < 40; ++b) // let anything still ringing die away
        {
            midi.clear();
            proc.processBlock (audio, midi);
        }
        proc.setSequenceRunning (true);
        float silentPeak = 0.0f;
        for (int b = 0; b < 80; ++b)
        {
            midi.clear();
            proc.processBlock (audio, midi);
            silentPeak = juce::jmax (silentPeak, audio.getMagnitude (0, 512));
        }
        CHECK (silentPeak == 0.0f, "sequence: steps at 0 %% chance never play (peak %f)", (double) silentPeak);
        proc.applySequencePreset (0);
    }
    CHECK (proc.getSequenceStep() >= 0 && proc.getSequenceStep() < 16, "sequence: the step indicator moves (%d)", proc.getSequenceStep());

    // Stopping silences the notes it started.
    proc.setSequenceRunning (false);
    midi.clear();
    proc.processBlock (audio, midi);
    CHECK (proc.getSequenceStep() == -1, "sequence: step indicator clears on stop");

    // Editing a step makes the row custom, and the edited step reads back as it was written.
    proc.setStep (2, st);
    CHECK (proc.getSequencePreset() == -1, "sequence: an edit makes the row custom");
    const auto edited = proc.getStep (2);
    CHECK (edited.note == 67 && edited.velocity == 96 && edited.length == 3, "sequence: an edited step reads back");
    proc.setStep (2, chop::Step {}); // back to a rest
    CHECK (! proc.getStep (2).plays(), "sequence: a rest plays nothing");

    // LFO and random can move the row's pad, note and velocity: their parameters exist.
    for (const char* id : { "lfoPad", "lfoNote", "lfoVelocity", "rndPad", "rndNote", "rndVelocity" })
        CHECK (proc.apvts.getParameter (id) != nullptr, "sequence: %s is a parameter", id);

    // Exported MIDI: parses back, notes are the steps' keys, one bar's worth.
    proc.applySequencePreset (0);
    const auto file = proc.exportSequenceMidi (dir.getChildFile ("sequences"));
    CHECK (file.existsAsFile() && file.hasFileExtension ("mid"), "sequence: a .mid file is written");
    juce::MidiFile parsed;
    juce::FileInputStream in (file);
    CHECK (in.openedOk() && parsed.readFrom (in), "sequence: the file parses");
    if (parsed.getNumTracks() > 0)
    {
        const auto* seq = parsed.getTrack (0);
        int ons = 0;
        bool keysOk = true, tempoSeen = false;
        for (int i = 0; i < seq->getNumEvents(); ++i)
        {
            const auto& m = seq->getEventPointer (i)->message;
            tempoSeen = tempoSeen || m.isTempoMetaEvent();
            if (m.isNoteOn())
            {
                ++ons;
                keysOk = keysOk && (m.getNoteNumber() == proc.getPadNote (2) || m.getNoteNumber() == proc.getPadNote (5)
                                    || m.getNoteNumber() == proc.getPadNote (9));
            }
        }
        CHECK (ons == 16, "sequence: %d notes on the row's sixteen steps", ons);
        CHECK (keysOk, "sequence: exported notes are the row's pads' keys");
        CHECK (tempoSeen, "sequence: the clip carries a tempo");
        CHECK (parsed.getTimeFormat() == 960, "sequence: 960 ticks per quarter");
    }

    // A step's own gate changes its exported duration, and nothing else.
    {
        chop::Sequence one;
        chop::Step s0;
        s0.pad = 2;
        s0.velocity = 100;
        s0.length = 4;
        s0.gate = 25;
        one.steps[0] = s0;
        proc.setSequence (one);
        const int spb = chop::patternRates()[(size_t) proc.getSequenceRate()].stepsPerBeat;
        const int stepTicks = 960 / spb;
        const auto gatedFile = proc.exportSequenceMidi (dir.getChildFile ("sequences-gated"));
        juce::MidiFile gatedParsed;
        juce::FileInputStream gatedIn (gatedFile);
        CHECK (gatedIn.openedOk() && gatedParsed.readFrom (gatedIn), "sequence: the gated export parses");
        if (gatedParsed.getNumTracks() > 0)
        {
            const auto* gatedSeq = gatedParsed.getTrack (0);
            double onAt = -1.0, offAt = -1.0;
            for (int i = 0; i < gatedSeq->getNumEvents(); ++i)
            {
                const auto& m = gatedSeq->getEventPointer (i)->message;
                if (m.isNoteOn() && onAt < 0.0)
                    onAt = m.getTimeStamp();
                else if (m.isNoteOff() && onAt >= 0.0 && offAt < 0.0)
                    offAt = m.getTimeStamp();
            }
            const double want = std::lround (4 * 0.25 * stepTicks);
            CHECK (onAt == 0.0 && offAt == want, "sequence: a 25%% gate holds a 4-step note for %.0f ticks (at %.0f, off %.0f)", want, onAt, offAt);
        }
    }

    testSequencePersistence (proc);

}

// INIT: back to how the plug-in starts, from a loaded and messed-up state.
static void testInitialise (const juce::File& wav)
{
    FlayrChopProcessor proc;
    proc.prepareToPlay (48000.0, 256);
    CHECK (loadTrack (proc, wav), "init: track loads");
    if (! proc.hasSample())
        return;

    auto p = proc.getPad (0);
    p.cue = 1.0;
    p.gainDb = -9.0f;
    proc.setPad (0, p);
    proc.setPadNote (0, 90);
    chop::Step st;
    st.pad = 0;
    st.velocity = 77;
    proc.setStep (3, st);
    proc.setSequenceRunning (true);
    if (auto* vol = proc.apvts.getParameter ("volume"))
        vol->setValueNotifyingHost (vol->convertTo0to1 (-12.0));
    proc.getMultisampler().setEngine (chop::ms::Engine::Multisampler);

    CHECK (proc.initialise(), "init: runs while idle");
    CHECK (! proc.hasSample() && proc.getTracks().empty(), "init: no track is loaded");
    bool anyCue = false;
    for (int i = 0; i < chop::kNumPads; ++i)
        anyCue = anyCue || proc.getPad (i).hasCue();
    CHECK (! anyCue, "init: the pads are empty");
    CHECK (proc.getPadNote (0) == chop::kFirstPadNote, "init: pad notes are C1 upwards again (%d)", proc.getPadNote (0));
    CHECK (! proc.getSequence().used() && ! proc.isSequenceRunning(), "init: the step row is clear and stopped");
    CHECK (proc.getMultisampler().getModel().zones.empty()
               && proc.getMultisampler().getEngine() == chop::ms::Engine::Chopper,
           "init: the multisampler is empty, on the chopper");
    CHECK (! proc.canUndo(), "init: undo history is cleared, so it cannot bring back unloaded audio");
    if (const auto* vol = proc.apvts.getRawParameterValue ("volume"))
        CHECK (near (vol->load(), 0.0), "init: volume is back at its default (%.2f)", (double) vol->load());
    CHECK (proc.initialise(), "init: a second INIT is harmless");

    // A project whose sample has gone (the standalone reopens the last session at launch) waits to
    // be relinked; INIT must still clear it rather than wait for a file that isn't coming.
    {
        auto missing = std::make_unique<FlayrChopProcessor>();
        missing->prepareToPlay (48000.0, 256);
        const auto st = projectState (wav.getSiblingFile ("not-here").getChildFile ("gone.wav"));
        missing->setStateInformation (st.getData(), (int) st.getSize());
        CHECK (waitIdle (*missing), "init: the missing project settles");
        CHECK (missing->initialise(), "init: runs on a project whose sample is missing");
        bool cue = false;
        for (int i = 0; i < chop::kNumPads; ++i)
            cue = cue || missing->getPad (i).hasCue();
        juce::MemoryBlock after;
        missing->getStateInformation (after);
        const auto xml = juce::AudioProcessor::getXmlFromBinary (after.getData(), (int) after.getSize());
        const auto sample = xml != nullptr ? juce::ValueTree::fromXml (*xml).getChildWithName ("Sample") : juce::ValueTree();
        CHECK (! cue && sample.getProperty ("path").toString().isEmpty(),
               "init: the missing project's pads and path are gone (path '%s')", sample.getProperty ("path").toString().toRawUTF8());
    }

    // INIT straight after a project opens, while its track is still loading (the standalone reopens
    // the last session at launch): it cancels the load, and the track doesn't come back afterwards.
    {
        juce::MemoryBlock project;
        {
            auto source = std::make_unique<FlayrChopProcessor>();
            source->prepareToPlay (48000.0, 256);
            CHECK (loadTrack (*source, wav), "init: the project to reopen loaded");
            source->getStateInformation (project);
        }
        auto reopened = std::make_unique<FlayrChopProcessor>();
        reopened->prepareToPlay (48000.0, 256);
        reopened->setStateInformation (project.getData(), (int) project.getSize());
        CHECK (reopened->getBusy() != FlayrChopProcessor::Busy::None, "init: the reopened project is still loading its track");
        CHECK (reopened->initialise(), "init: runs while a project's track is loading");
        CHECK (reopened->getBusy() == FlayrChopProcessor::Busy::None, "init: the load is cancelled");
        waitIdle (*reopened);
        pump (1.0);
        CHECK (! reopened->hasSample() && reopened->getTracks().empty(),
               "init: the cancelled track does not come back (%d tracks)", (int) reopened->getTracks().size());
        CHECK (reopened->initialise(), "init: and again, once idle");
    }
}

// Tracks: a second sample comes in beside the first, whose pads keep playing their own audio, and a project brings both back.
static void testTracks (const juce::File& loud, const juce::File& quiet)
{
    auto settle = [] (FlayrChopProcessor& p) { // until every render is in
        for (int i = 0; i < 600; ++i)
        {
            pump (0.05);
            if (p.getBusy() == FlayrChopProcessor::Busy::None && ! p.isRendering())
                return;
        }
    };
    auto hit = [] (FlayrChopProcessor& p, int pad) {
        juce::AudioBuffer<float> audio (2, 512);
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, p.getPadNote (pad), (juce::uint8) 127), 0);
        float peak = 0.0f;
        for (int b = 0; b < 30; ++b)
        {
            p.processBlock (audio, midi);
            midi.clear();
            peak = juce::jmax (peak, audio.getMagnitude (0, 512));
        }
        midi.addEvent (juce::MidiMessage::noteOff (1, p.getPadNote (pad)), 0);
        for (int b = 0; b < 60; ++b)
        {
            p.processBlock (audio, midi);
            midi.clear();
        }
        return peak;
    };
    auto firstOf = [] (FlayrChopProcessor& p, int track) {
        for (int i = 0; i < chop::kNumPads; ++i)
            if (p.getPad (i).hasCue() && p.getPad (i).track == track && p.getPad (i).cue < 0.01)
                return i;
        return -1;
    };

    FlayrChopProcessor a;
    a.prepareToPlay (48000.0, 512);
    a.apvts.getParameter ("msVelocity")->setValueNotifyingHost (0.0f);
    CHECK (loadTrack (a, loud) && loadTrack (a, quiet), "tracks: both loaded");
    const auto tracks = a.getTracks();
    CHECK (tracks.size() == 2, "tracks: two (%d)", (int) tracks.size());
    if (tracks.size() != 2)
        return;
    settle (a);
    const int loudPad = firstOf (a, tracks[0].id), quietPad = firstOf (a, tracks[1].id);
    CHECK (loudPad >= 0 && quietPad >= 0, "tracks: a slice from the start of each (%d, %d)", loudPad, quietPad);
    if (loudPad < 0 || quietPad < 0)
        return;
    const float l1 = hit (a, loudPad), q1 = hit (a, quietPad);
    std::printf ("tracks: loud pad %.3f, quiet pad %.3f (quiet on screen)\n", l1, q1);
    CHECK (l1 > 0.3f && q1 > 0.02f && q1 < 0.1f, "tracks: each pad plays its own track's audio, the one not on screen too");
    CHECK (a.showTrack (tracks[0].id), "tracks: switched");
    settle (a);
    const float l2 = hit (a, loudPad), q2 = hit (a, quietPad);
    std::printf ("tracks: loud pad %.3f, quiet pad %.3f (loud on screen)\n", l2, q2);
    CHECK (l2 > 0.3f && q2 > 0.02f && q2 < 0.1f, "tracks: and the other way round");

    // Saved and opened again: both tracks, the same one on screen, each pad on its track.
    FlayrChopProcessor b;
    b.prepareToPlay (48000.0, 512);
    b.apvts.getParameter ("msVelocity")->setValueNotifyingHost (0.0f);
    reopen (a, b);
    for (int i = 0; i < 1200 && (b.getTracks().size() != 2 || b.getTracks()[0].loading || b.getTracks()[1].loading || ! b.hasSample()); ++i)
        pump (0.05);
    const auto restored = b.getTracks();
    CHECK (restored.size() == 2 && b.getActiveTrack() == tracks[0].id && ! restored[0].missing && ! restored[1].missing, "tracks: a project brings both back");
    bool same = true;
    for (int i = 0; i < chop::kNumPads; ++i)
        same = same && b.getPad (i).track == a.getPad (i).track && b.getPad (i).cue == a.getPad (i).cue;
    CHECK (same, "tracks: every pad on its own track again");
    settle (b);
    const float l3 = hit (b, loudPad), q3 = hit (b, quietPad);
    std::printf ("tracks: reopened, loud pad %.3f, quiet pad %.3f\n", l3, q3);
    CHECK (l3 > 0.3f && q3 > 0.02f && q3 < 0.1f, "tracks: and both play");

    // Closing a track is one undo step: the track, its audio and its pads come back together.
    const int loudId = tracks[0].id, quietId = tracks[1].id;
    const auto quietSlice = a.getPad (quietPad);
    a.removeTrack (quietId); // off screen
    CHECK (a.getTracks().size() == 1 && ! a.getPad (quietPad).hasCue() && a.getActiveTrack() == loudId,
           "tracks: closing one off screen clears its pads");
    CHECK (a.canUndo() && a.undoName().startsWith ("Close"), "tracks: the close is an undo step ('%s')", a.undoName().toRawUTF8());
    CHECK (a.undo(), "tracks: undo the close");
    CHECK (a.getTracks().size() == 2 && a.getActiveTrack() == loudId, "tracks: undo brings it back, the same one on screen");
    CHECK (a.getPad (quietPad).hasCue() && a.getPad (quietPad).track == quietId && near (a.getPad (quietPad).cue, quietSlice.cue),
           "tracks: and its pad, on it");
    settle (a);
    const float q4 = hit (a, quietPad);
    CHECK (q4 > 0.02f && q4 < 0.1f, "tracks: the pad plays its audio again (%.3f)", (double) q4);
    CHECK (a.canRedo() && a.redo(), "tracks: redo the close");
    CHECK (a.getTracks().size() == 1 && ! a.getPad (quietPad).hasCue(), "tracks: redo closes it again");
    CHECK (a.undo() && a.getTracks().size() == 2 && a.getPad (quietPad).hasCue(), "tracks: and undo once more brings it back");

    a.removeTrack (loudId); // the one on screen
    CHECK (a.getTracks().size() == 1 && a.getActiveTrack() == quietId && ! a.getPad (loudPad).hasCue(),
           "tracks: closing the one on screen shows the other");
    // An edit after the close, then undo both: the edit first, then the close.
    auto edited = a.getPad (quietPad);
    edited.gainDb = -12.0f;
    a.setPad (quietPad, edited, "Gain"); // one undo step, as the UI makes it
    CHECK (a.undo() && near (a.getPad (quietPad).gainDb, quietSlice.gainDb), "tracks: the later edit undoes first");
    CHECK (a.undo() && a.getActiveTrack() == loudId && a.getTracks().size() == 2 && a.getPad (loudPad).hasCue()
               && a.hasSample() && near (a.getSample()->lengthSec(), a.getTrackSample (loudId)->lengthSec()),
           "tracks: then the close: the closed one is back on screen");
    settle (a);
    CHECK (hit (a, loudPad) > 0.3f, "tracks: and plays");
}

int main()
{
    // Unbuffered, so a CI log that ends in a crash still shows the last section reached.
    std::setvbuf (stdout, nullptr, _IONBF, 0);
    std::setvbuf (stderr, nullptr, _IONBF, 0);
    juce::ScopedJuceInitialiser_GUI gui;
    const auto dir = juce::File::createTempFile ("flayr-chop-state");
    dir.createDirectory();
    chop::setSampleLibraryFolderForTests (dir.getChildFile ("Music/Flayr Chop/Samples")); // never the real one
    chop::setStemCacheRootForTests (dir.getChildFile ("stems")); // nor the real stem cache
    const auto wav = writeWav (dir.getChildFile ("loop.wav"), 5.0);
    const auto relinked = writeWav (dir.getChildFile ("moved.wav"), 5.0);
    const auto missing = dir.getChildFile ("gone/loop.wav");

    testSliceWorkflow (wav);
    testSequence (wav, dir);
    testInitialise (wav);
    testPadStrips (wav);
    testClipboardAndEmptySettings (wav, writeWav (dir.getChildFile ("short.wav"), 2.0));
    testTracks (wav, writeWav (dir.getChildFile ("quiet.wav"), 3.0, 0.05f));
    testLegacyEnvelopes (wav, dir);
    {
        // Missing sample: save, reopen that save, save again. Nothing may be lost.
        FlayrChopProcessor a;
        const auto st = projectState (missing);
        a.setStateInformation (st.getData(), (int) st.getSize());
        CHECK (waitIdle (a), "missing: still busy");
        CHECK (a.isFileMissing(), "missing: file should be reported missing");
        expectProject (sampleOf (a), missing, "missing save");
        FlayrChopProcessor b;
        reopen (a, b);
        CHECK (waitIdle (b), "missing reopen: still busy");
        expectProject (sampleOf (b), missing, "missing reopen");
    }
    {
        // Saved before the loader finished (the inbox is only drained by the message loop).
        FlayrChopProcessor a;
        const auto st = projectState (wav);
        a.setStateInformation (st.getData(), (int) st.getSize());
        expectProject (sampleOf (a), wav, "before load");
        FlayrChopProcessor b;
        reopen (a, b);
        CHECK (waitLoaded (b), "before load: reopened copy never loaded");
        expectProject (sampleOf (b), wav, "before load reopen, loaded");
        CHECK (waitLoaded (a), "before load: original never loaded");
        expectProject (sampleOf (a), wav, "after load");
        CHECK (near (a.getPad (5).cue, 1.75) && a.getSampleKey() == 7, "after load: project not applied to the model");
    }
    {
        // Relink a missing sample to a new path: the save carries the new path and the old pads.
        FlayrChopProcessor a;
        const auto st = projectState (missing);
        a.setStateInformation (st.getData(), (int) st.getSize());
        CHECK (waitIdle (a) && a.isFileMissing(), "relink: not reported missing first");
        a.loadFile (relinked);
        expectProject (sampleOf (a), relinked, "relink before load");
        CHECK (waitLoaded (a), "relink: never loaded");
        expectProject (sampleOf (a), relinked, "relink after load");
    }
    {
        // Normal loaded save: the live model, including edits made after loading.
        FlayrChopProcessor a;
        a.loadFile (wav);
        CHECK (waitLoaded (a), "live: never loaded");
        a.setSampleBpm (101.0, true);
        a.setSampleKey (3, false, true);
        chop::Pad p;
        p.cue = 2.5;
        p.gainDb = -6.0f;
        a.setPad (40, p);
        const auto s = sampleOf (a);
        CHECK (s.getProperty ("path").toString() == wav.getFullPathName(), "live: path");
        CHECK (near (s.getProperty ("bpm", 0.0), 101.0), "live: bpm %f", (double) s.getProperty ("bpm", 0.0));
        CHECK ((int) s.getProperty ("key", -1) == 3 && ! (bool) s.getProperty ("minor", true), "live: key");
        const auto t = s.getChildWithProperty ("index", 40);
        CHECK (t.isValid() && near (t.getProperty ("cue"), 2.5) && near (t.getProperty ("gain"), -6.0), "live: pad 40");

        // And a project restored into it, once loaded, saves the live edits made afterwards.
        const auto st = projectState (wav);
        a.setStateInformation (st.getData(), (int) st.getSize());
        CHECK (waitLoaded (a), "live restore: never loaded");
        pump (0.2);
        a.setSampleBpm (110.0, true);
        CHECK (near (sampleOf (a).getProperty ("bpm", 0.0), 110.0), "live restore: edit after load not saved");
    }

    {
        // Follow MIDI: the pad the host's last note-on hits becomes the selected pad (issue #7).
        FlayrChopProcessor a;
        a.prepareToPlay (48000.0, 512);
        CHECK (! a.followMidiUI, "follow: should be off by default (a playing pattern must not move the selection)");
        a.followMidiUI = true;
        juce::AudioBuffer<float> buf (2, 512);
        auto only = [&] (int pad) { return a.selectedPad == pad && a.getSelection() == std::vector<int> { pad }; };
        // The processor's 30 Hz timer applies a hit, and on a slow CI machine it does not always
        // fire inside a fixed 0.1 s pump (this failed about every other macOS run). Where a pad is
        // expected, wait for it; where nothing may change, pump long enough for many ticks.
        auto play = [&] (std::initializer_list<std::pair<int, int>> notes, int expect = -1) { // { note, velocity }
            juce::MidiBuffer midi;
            int at = 0;
            for (auto [note, vel] : notes)
                midi.addEvent (vel > 0 ? juce::MidiMessage::noteOn (1, note, (juce::uint8) vel) : juce::MidiMessage::noteOff (1, note), at += 10);
            a.processBlock (buf, midi);
            if (expect < 0)
            {
                pump (0.5);
                return;
            }
            const auto t0 = juce::Time::getMillisecondCounterHiRes();
            while (! only (expect) && juce::Time::getMillisecondCounterHiRes() - t0 < 10000)
                pump (0.02);
        };

        play ({ { chop::kFirstPadNote + 3, 100 }, { chop::kFirstPadNote + 20, 90 } }, 20);
        CHECK (only (20), "follow: last note-on should win, selected %d", a.selectedPad);
        play ({ { chop::kFirstPadNote + 5, 100 } }, 5);
        play ({ { chop::kFirstPadNote + 3, 100 } }, 3);
        CHECK (only (3), "follow: across blocks, selected %d", a.selectedPad);
        play ({ { chop::kFirstPadNote + 7, 0 }, { chop::kFirstPadNote - 1, 100 }, { chop::kFirstPadNote + chop::kNumPads, 100 } });
        CHECK (only (3), "follow: note-offs and notes outside the pads must not select, selected %d", a.selectedPad);

        // The editor's own notes (clicks, computer keys) never move the selection.
        a.select (2, false);
        a.select (4, true);
        a.triggerFromUI (chop::kFirstPadNote + 4, true);
        play ({});
        CHECK (a.getSelection() == (std::vector<int> { 2, 4 }), "follow: a click's note collapsed the selection");

        // Off: the old behaviour, and a hit from while it was off isn't applied when it comes back on.
        a.select (1, false);
        a.followMidiUI = false;
        play ({ { chop::kFirstPadNote + 9, 100 } });
        CHECK (only (1), "follow off: selection moved to %d", a.selectedPad);
        a.followMidiUI = true;
        pump (0.5);
        CHECK (only (1), "follow: a stale hit was applied, selected %d", a.selectedPad);

        // Keys mode: notes are pitches of the selected pad, not pads.
        a.apvts.getParameter ("keys")->setValueNotifyingHost (1.0f);
        play ({ { chop::kFirstPadNote + 12, 100 } });
        CHECK (only (1), "follow: keys mode moved the selection to %d", a.selectedPad);
        a.apvts.getParameter ("keys")->setValueNotifyingHost (0.0f);

        // Saved with the project; projects from before 1.4 (FOLLOW was on by default then) open with it off.
        a.followMidiUI = false;
        pump (0.2);
        FlayrChopProcessor b;
        reopen (a, b);
        CHECK (waitIdle (b) && ! b.followMidiUI, "follow: off was not restored");
        a.followMidiUI = true;
        pump (0.2);
        auto on = std::make_unique<FlayrChopProcessor>(); // on the heap: a, b and c already fill this frame
        reopen (a, *on);
        CHECK (waitIdle (*on) && on->followMidiUI, "follow: on was not restored");
        FlayrChopProcessor c;
        c.followMidiUI = true;
        const auto st = projectState (missing); // saved as 1.2.0
        c.setStateInformation (st.getData(), (int) st.getSize());
        CHECK (waitIdle (c) && ! c.followMidiUI, "follow: a project from before 1.4 should open with it off");
    }

    {
        // Rename: a project saved before the product was renamed points into Music/Flayr Chop. The
        // directory is mapped to the new name; the file name itself is never rewritten.
        const auto legacyFile = dir.getChildFile ("Music").getChildFile ("Flayr Chop").getChildFile ("Samples")
                                   .getChildFile ("abc").getChildFile ("loop.wav");
        const auto migratedFile = dir.getChildFile ("Music").getChildFile ("ChimChops").getChildFile ("Samples")
                                     .getChildFile ("abc").getChildFile ("loop.wav");
        migratedFile.getParentDirectory().createDirectory();
        migratedFile.replaceWithText ("x");
        CHECK (chop::remapLegacyProductPath (legacyFile.getFullPathName()) == migratedFile.getFullPathName(),
               "rename: legacy library path not mapped: %s",
               chop::remapLegacyProductPath (legacyFile.getFullPathName()).toRawUTF8());

        // A file that is still where the project says it is must never be rewritten.
        legacyFile.getParentDirectory().createDirectory();
        legacyFile.replaceWithText ("x");
        CHECK (chop::remapLegacyProductPath (legacyFile.getFullPathName()) == legacyFile.getFullPathName(),
               "rename: an existing legacy path must be left alone");

        const auto named = dir.getChildFile ("Music").getChildFile ("ChimChops").getChildFile ("Flayr Chop.wav");
        named.replaceWithText ("x");
        CHECK (chop::remapLegacyProductPath (named.getFullPathName()) == named.getFullPathName(),
               "rename: a track called Flayr Chop.wav must keep its name");
    }

    {
        // Appearance: saved in the UI state, restored on reopen, defaults for older projects, and
        // hostile values (non-finite or out of range) replaced rather than trusted.
        FlayrChopProcessor a;
        a.theme.setSettings ({ 268.0f, 122.0f, 108.0f, 52.0f });
        FlayrChopProcessor b;
        reopen (a, b);
        CHECK (waitIdle (b), "appearance: reopen still busy");
        const auto restored = b.theme.getSettings();
        CHECK (near (restored.hue, 268.0) && near (restored.saturation, 122.0)
                   && near (restored.contrast, 108.0) && near (restored.glow, 52.0),
               "appearance: restored %.1f %.1f %.1f %.1f", restored.hue, restored.saturation,
               restored.contrast, restored.glow);

        FlayrChopProcessor legacy;
        const auto old = projectState (missing);
        legacy.setStateInformation (old.getData(), (int) old.getSize());
        CHECK (waitIdle (legacy), "appearance: legacy project busy");
        const auto defaults = legacy.theme.getSettings();
        CHECK (near (defaults.hue, 0.0) && near (defaults.saturation, 100.0)
                   && near (defaults.contrast, 100.0) && near (defaults.glow, 35.0),
               "appearance: older projects must use the defaults");

        FlayrChopProcessor bad;
        if (auto xml = FlayrChopProcessor::parseState (old.getData(), (int) old.getSize()))
        {
            auto tree = juce::ValueTree::fromXml (*xml);
            auto ui = tree.getChildWithName ("UI");
            if (! ui.isValid()) // the fixture above only writes a Sample section
            {
                ui = juce::ValueTree ("UI");
                tree.appendChild (ui, nullptr);
            }
            ui.setProperty ("hue", "nan", nullptr);
            ui.setProperty ("saturation", 999.0, nullptr);
            ui.setProperty ("contrast", -50.0, nullptr);
            ui.setProperty ("glow", "inf", nullptr);
            juce::MemoryBlock mb;
            juce::AudioProcessor::copyXmlToBinary (*tree.createXml(), mb);
            bad.setStateInformation (mb.getData(), (int) mb.getSize());
            CHECK (waitIdle (bad), "appearance: hostile values busy");
            const auto clamped = bad.theme.getSettings();
            CHECK (near (clamped.hue, 0.0) && near (clamped.saturation, 160.0)
                       && near (clamped.contrast, 75.0) && near (clamped.glow, 35.0),
                   "appearance: hostile values became %.1f %.1f %.1f %.1f", clamped.hue,
                   clamped.saturation, clamped.contrast, clamped.glow);
        }
        else
        {
            CHECK (false, "appearance: could not parse the test state");
        }
    }

    {
        // Empty pads keep their settings (audit #1): the inspector and grid let you configure a pad
        // before it has a sample, so saving must not drop it. A multi-edit reaches every selected
        // pad, empty ones included, and publishes one snapshot (audit #2, #5).
        FlayrChopProcessor a;
        a.loadFile (wav);
        CHECK (waitLoaded (a), "empty pads: never loaded");
        CHECK (! a.getPad (40).hasCue(), "empty pads: slot 40 should be empty");

        chop::Pad p = a.getPad (40);
        p.favorite = true;
        p.mode = chop::PadMode::Gate;
        p.pan = 0.5f;
        p.choke = 3;
        p.stemMask = 0x3u;
        p.ownEnv = true; p.env.amp.attackMs = 12.0f;
        a.setPad (40, p);

        const auto gen0 = a.padPublicationGen();
        a.updatePads ({ 20, 21, 40, 41 }, [] (chop::Pad& q) {
            q.gainDb = 3.0f;
            q.favorite = true;
        });
        CHECK (a.padPublicationGen() == gen0 + 1, "batch edit published %llu snapshots",
               (unsigned long long) (a.padPublicationGen() - gen0));
        for (int i : { 20, 21, 40, 41 })
            CHECK (near (a.getPad (i).gainDb, 3.0) && a.getPad (i).favorite, "batch edit missed pad %d", i);
        CHECK (! a.getPad (20).hasCue() && ! a.getPad (41).hasCue(), "batch edit should reach empty pads");
        CHECK (near (a.getPad (0).gainDb, 0.0), "batch edit touched an unselected pad");

        FlayrChopProcessor b;
        reopen (a, b);
        CHECK (waitLoaded (b), "empty pads: the reopened copy never loaded");
        const auto q = b.getPad (40);
        CHECK (! q.hasCue(), "empty pads: slot 40 gained a cue on reopen");
        CHECK (q.favorite && q.mode == chop::PadMode::Gate && near (q.pan, 0.5) && q.choke == 3
                   && q.stemMask == 0x3u && near (q.env.amp.attackMs, 12.0) && near (q.gainDb, 3.0),
               "empty pads: settings lost on reopen (fav %d mode %d pan %.2f choke %d mask %u attack %.1f gain %.1f)",
               (int) q.favorite, (int) q.mode, (double) q.pan, q.choke, (unsigned) q.stemMask, (double) q.env.amp.attackMs,
               (double) q.gainDb);
        CHECK (near (b.getPad (41).gainDb, 3.0) && ! b.getPad (41).hasCue(),
               "empty pads: a second slot was lost");
        // Every slot survives, so a later edit anywhere is still saved.
        const auto all = sampleOf (b).getNumChildren();
        CHECK (all >= 64, "saved state has %d pad entries, expected all 64", all);
    }

    {
        // Undo/redo, MIDI note mapping and kits (roadmap 1.1, 3.1 and 2.1).
        FlayrChopProcessor a;
        a.loadFile (wav);
        CHECK (waitLoaded (a), "undo: never loaded");
        const float before = a.getPad (3).gainDb;
        chop::Pad p = a.getPad (3);
        p.gainDb = -12.0f;
        a.setPad (3, p, "Pad level");
        CHECK (a.canUndo(), "undo: nothing was recorded");
        CHECK (a.undo() && near (a.getPad (3).gainDb, before), "undo: pad level not restored (%.2f)",
               (double) a.getPad (3).gainDb);
        CHECK (a.canRedo() && a.redo() && near (a.getPad (3).gainDb, -12.0), "redo: pad level not reapplied (%.2f)",
               (double) a.getPad (3).gainDb);

        // One multi-pad edit is one undo step, and it restores every pad in the group.
        a.updatePads ({ 4, 5, 6 }, [] (chop::Pad& q) { q.pan = 0.75f; }, "Pad pan");
        CHECK (a.undo(), "undo: batch edit was not recorded");
        CHECK (near (a.getPad (4).pan, 0.0) && near (a.getPad (5).pan, 0.0) && near (a.getPad (6).pan, 0.0),
               "undo: batch restore is partial");

        // Repeating the same edit (a slider drag) is coalesced into one step.
        chop::Pad q = a.getPad (7);
        q.gainDb = -1.0f;
        a.setPad (7, q, "Pad level");
        q.gainDb = -2.0f;
        a.setPad (7, q, "Pad level");
        CHECK (a.undo() && near (a.getPad (7).gainDb, 0.0), "undo: a gesture should be one step (gain %.2f)",
               (double) a.getPad (7).gainDb);

        // Note map: defaults, swap on duplicates, and triggering through the map.
        CHECK (a.getPadNote (0) == chop::kFirstPadNote, "notes: default mapping is %d", a.getPadNote (0));
        a.setPadNote (0, 60);
        CHECK (a.getPadNote (0) == 60, "notes: map not applied");
        a.setPadNote (1, 60); // pad 0 had it: they swap
        CHECK (a.getPadNote (1) == 60 && a.getPadNote (0) == chop::kFirstPadNote + 1,
               "notes: a duplicate should swap (%d, %d)", a.getPadNote (0), a.getPadNote (1));

        a.prepareToPlay (48000.0, 512);
        juce::AudioBuffer<float> buf (2, 512);
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, 60, (juce::uint8) 100), 0);
        a.processBlock (buf, midi);
        bool padOnePlayed = false;
        for (auto& v : a.sampler.views)
            padOnePlayed = padOnePlayed || v.pad.load() == 1;
        CHECK (padOnePlayed, "notes: note 60 did not trigger pad 1");

        a.setPadNote (2, 72);
        pump (0.3); // let the state snapshot catch up
        FlayrChopProcessor mapped;
        reopen (a, mapped);
        CHECK (waitLoaded (mapped), "notes: reopen never loaded");
        CHECK (mapped.getPadNote (2) == 72 && mapped.getPadNote (1) == 60,
               "notes: mapping lost on reopen (%d, %d)", mapped.getPadNote (2), mapped.getPadNote (1));

        // Kits: save the layout, wreck it, load it back.
        const auto kit = dir.getChildFile ("state.flayrkit");
        juce::String error;
        CHECK (a.saveKit (kit, error), "kit: save failed: %s", error.toRawUTF8());
        a.setPad (9, chop::Pad {}, "Reset pads");
        a.setPadNote (5, 40);
        CHECK (a.loadKit (kit, error), "kit: load failed: %s", error.toRawUTF8());
        CHECK (a.getPad (9).hasCue(), "kit: pad 9 was not restored");
        CHECK (a.getPadNote (2) == 72, "kit: the note map was not restored");

        // A kit whose source audio has gone is refused with a clear error, not loaded empty.
        const auto kitSource = writeWav (dir.getChildFile ("kit-source.wav"), 5.0);
        const auto gone = dir.getChildFile ("gone.flayrkit");
        {
            FlayrChopProcessor maker;
            maker.loadFile (kitSource);
            CHECK (waitLoaded (maker), "kit: the maker never loaded");
            CHECK (maker.saveKit (gone, error), "kit: second save failed: %s", error.toRawUTF8());
        }
        kitSource.deleteFile();
        juce::String missingError;
        CHECK (! a.loadKit (gone, missingError) && missingError.containsIgnoreCase ("missing"),
               "kit: missing source not reported ('%s')", missingError.toRawUTF8());

        FlayrChopProcessor noSample;
        juce::String emptyError;
        CHECK (! noSample.saveKit (dir.getChildFile ("nothing.flayrkit"), emptyError),
               "kit: saving without a sample must be refused");
    }

    testFormats (dir);

    {
        // Export beats in step with playback (audit #3): an exported pad is rendered by the same
        // sampler the plug-in plays, so gain, pan, filter, reverse and the attack are all in the file.
        FlayrChopProcessor a;
        a.loadFile (wav);
        CHECK (waitLoaded (a), "export: never loaded");
        const auto t0 = juce::Time::getMillisecondCounterHiRes();
        while ((a.currentRender() == nullptr || a.isRendering())
               && juce::Time::getMillisecondCounterHiRes() - t0 < 30000)
            pump (0.02);
        CHECK (a.currentRender() != nullptr, "export: no render available");

        chop::Pad p = a.getPad (2);
        p.cue = 0.4;
        p.end = 1.2;
        p.gainDb = -6.0f;
        p.pan = 0.5f;
        p.filter = 0.6f;
        p.ownEnv = true; p.env.amp.attackMs = 20.0f;
        p.ownEnv = true; p.env.amp.releaseMs = 30.0f;
        p.reverse = true;
        p.mode = chop::PadMode::Trigger;
        a.setPad (2, p);
        pump (0.05);

        const auto file = a.exportSlice (2, dir.getChildFile ("exported"));
        CHECK (file.existsAsFile(), "export: no file written");

        // The same pad, triggered through processBlock as a host would.
        a.prepareToPlay (48000.0, 512);
        juce::MidiBuffer midi;
        midi.addEvent (juce::MidiMessage::noteOn (1, chop::kFirstPadNote + 2, (juce::uint8) 127), 0);
        const int liveLength = (int) (2.0 * 48000.0);
        juce::AudioBuffer<float> live (2, liveLength);
        live.clear();
        for (int pos = 0; pos < liveLength; pos += 512)
        {
            const int n = juce::jmin (512, liveLength - pos);
            juce::AudioBuffer<float> blk (live.getArrayOfWritePointers(), 2, pos, n);
            a.processBlock (blk, midi);
            midi.clear();
        }

        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> rd (fm.createReaderFor (file));
        CHECK (rd != nullptr, "export: the file can't be read back");
        if (rd != nullptr)
        {
            CHECK (std::abs (rd->sampleRate - 48000.0) < 1e-6, "export: rate %.0f", rd->sampleRate);
            juce::AudioBuffer<float> out (2, (int) rd->lengthInSamples);
            rd->read (&out, 0, (int) rd->lengthInSamples, 0, true, true);
            const int n = juce::jmin (liveLength, out.getNumSamples());
            double peak = 0.0, diff = 0.0, channels = 0.0;
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < n; ++i)
                {
                    const double e = out.getSample (ch, i);
                    peak = std::max (peak, std::abs (e));
                    diff = std::max (diff, std::abs (e - (double) live.getSample (ch, i)));
                }
            for (int i = 0; i < n; ++i)
                channels = std::max (channels, std::abs ((double) out.getSample (0, i) - (double) out.getSample (1, i)));
            CHECK (peak > 0.01, "export: silent file (peak %.4f)", peak);
            CHECK (diff < 0.002, "export differs from playback by %.5f (peak %.3f)", diff, peak);
            CHECK (channels > 0.01, "export lost the pad's pan (channels differ by %.4f)", channels);

            // Mono output is supported, and is the stereo mix summed (audit #9).
            auto mono = a.getBusesLayout(); // main output plus the (disabled) extra pad outputs
            mono.outputBuses.getReference (0) = juce::AudioChannelSet::mono();
            CHECK (a.checkBusesLayoutSupported (mono), "mono output layout rejected");
            CHECK (a.setBusesLayout (mono), "mono output layout not accepted");
            a.prepareToPlay (48000.0, 512);
            juce::MidiBuffer monoMidi;
            monoMidi.addEvent (juce::MidiMessage::noteOn (1, chop::kFirstPadNote + 2, (juce::uint8) 127), 0);
            // The whole slice: with the pad reversed, its first 0.1 s are the tail of the source.
            const int monoLength = 38400;
            juce::AudioBuffer<float> m (1, monoLength);
            m.clear();
            a.processBlock (m, monoMidi);
            double monoPeak = 0.0;
            for (int i = 0; i < monoLength; ++i)
                monoPeak = std::max (monoPeak, std::abs ((double) m.getSample (0, i)));
            CHECK (std::isfinite (monoPeak) && monoPeak > 0.01, "mono output: silent or not finite (peak %.6f)", monoPeak);

            // (The mono callback sums the stereo pair per sample, so a panned pad must not collapse to
            // one channel; the level is the only thing a fresh run can fairly be compared on.)
            double monoSum = 0.0;
            for (int i = 0; i < monoLength; ++i)
                monoSum += std::abs ((double) m.getSample (0, i));
            CHECK (monoSum > 1.0, "mono output is empty");
        }
    }

    dir.deleteRecursively();
    std::printf ("processor_state_test: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
