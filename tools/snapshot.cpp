// Loads a track into the plug-in without a DAW, renders the editor to a PNG and plays every pad
// of bank A in turn into a WAV, so the whole chain (decode, analysis, chop, HQ Stretch, pads)
// can be checked by eye and ear.
//
//   FlayrChopSnapshot out.png track.mp3 [keyShift] [tempoBpm] [stems] [sizes]
//
// "sizes" also writes the empty state, -compact (1000x700), -expanded (1600x1000), -multi (a
// mixed-value multi-selection), the PAD/GLOBAL/STEMS workspaces, the STEMS waveform view, and the
// appearance popover, so the layout can be compared at several host window sizes and states.
#include <tuple>
#include "PluginProcessor.h"
#include "PluginEditor.h"

struct FakeHead : juce::AudioPlayHead
{
    double bpm = 120.0;
    juce::Optional<PositionInfo> getPosition() const override
    {
        PositionInfo p;
        p.setIsPlaying (false);
        p.setBpm (bpm);
        return p;
    }
};

static bool waitFor (const std::function<bool()>& done, double seconds)
{
    const auto end = juce::Time::getMillisecondCounterHiRes() + seconds * 1000.0;
    while (! done())
    {
        if (juce::Time::getMillisecondCounterHiRes() > end)
            return false;
        juce::MessageManager::getInstance()->runDispatchLoopUntil (20);
    }
    return true;
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI gui;
    if (argc < 3)
    {
        std::printf ("usage: FlayrChopSnapshot out.png track [keyShift] [tempoBpm] [stems] [sizes]\n");
        return 1;
    }
    const juce::String outPath (argv[1]);
    const juce::File track (juce::File::getCurrentWorkingDirectory().getChildFile (argv[2]));
    const int keyShift = argc > 3 ? juce::String (argv[3]).getIntValue() : 0;
    const double tempo = argc > 4 ? juce::String (argv[4]).getDoubleValue() : 0.0;
    const bool doStems = argc > 5 && juce::String (argv[5]) == "stems";
    const bool captureSizes = argc > 6 && juce::String (argv[6]) == "sizes";

    FlayrChopProcessor proc;
    FakeHead head;
    proc.setPlayHead (&head);
    proc.setRateAndBufferSizeDetails (48000.0, 512);
    proc.prepareToPlay (48000.0, 512);

    // The editor is created before loading, so the empty state can be captured too.
    std::unique_ptr<juce::AudioProcessorEditor> ed (proc.createEditor());
    auto* e = dynamic_cast<FlayrChopEditor*> (ed.get());

    auto writeShot = [&] (const juce::String& suffix) {
        waitFor ([&] { return false; }, 0.25);
        auto img = ed->createComponentSnapshot (ed->getLocalBounds(), true, 1.0f);
        juce::File f (outPath.upToLastOccurrenceOf (".", false, false) + suffix + ".png");
        f.deleteFile();
        juce::FileOutputStream os (f);
        juce::PNGImageFormat().writeImageToStream (img, os);
        std::printf ("wrote %s (%dx%d)\n", f.getFullPathName().toRawUTF8(), img.getWidth(), img.getHeight());
    };

    // A folder goes into the multisampler: its editor empty and loaded, and whether its keys sound.
    if (track.isDirectory())
    {
        auto& instrument = proc.getMultisampler();
        instrument.setEngine (chop::ms::Engine::Multisampler);
        writeShot ("-multi-empty");
        auto& panel = e->getMultiPanel();
        panel.dropFiles ({ track.getFullPathName() }, { -1, -1 });
        waitFor ([&] { return ! instrument.isLoading(); }, 120);
        writeShot ("-multi-loaded");
        int fails = 0, sounding = 0;
        const auto zones = instrument.getModel().zones;
        juce::AudioBuffer<float> block (2, 512);
        juce::MidiBuffer none;
        for (const auto& z : zones)
        {
            proc.triggerMultiFromUI (z.key.lo, (z.velocity.lo + z.velocity.hi) / 2);
            float peak = 0.0f;
            for (int b = 0; b < 40; ++b)
            {
                block.clear();
                proc.processBlock (block, none);
                peak = juce::jmax (peak, block.getMagnitude (0, 512));
            }
            proc.triggerMultiFromUI (z.key.lo, 0);
            for (int b = 0; b < 40; ++b)
                proc.processBlock (block, none);
            sounding += peak > 0.001f ? 1 : 0;
            std::printf ("zone %u keys %d-%d root %d vel %d-%d: peak %.3f\n", z.id, z.key.lo, z.key.hi, z.root, z.velocity.lo, z.velocity.hi, peak);
        }
        fails += zones.empty() || sounding != (int) zones.size();
        panel.handleKey (juce::KeyPress ('a', juce::ModifierKeys::commandModifier, 0));
        panel.handleKey (juce::KeyPress (juce::KeyPress::deleteKey));
        fails += ! instrument.getModel().zones.empty();
        panel.undo();
        waitFor ([&] { return ! instrument.isLoading(); }, 120);
        fails += ! (instrument.getModel().zones == zones);
        // One at a time: each on its own key, then more onto one of them.
        panel.handleKey (juce::KeyPress ('a', juce::ModifierKeys::commandModifier, 0));
        panel.handleKey (juce::KeyPress (juce::KeyPress::deleteKey));
        auto files = track.findChildFiles (juce::File::findFiles, false, "*.wav");
        files.sort();
        auto settle = [&] { waitFor ([&] { return ! instrument.isLoading(); }, 60); waitFor ([] { return false; }, 0.15); };
        auto hit = [&] (int note, int velocity) {
            float peak = 0.0f;
            proc.triggerMultiFromUI (note, velocity);
            for (int b = 0; b < 40; ++b)
            {
                block.clear();
                proc.processBlock (block, none);
                peak = juce::jmax (peak, block.getMagnitude (0, 512));
            }
            proc.triggerMultiFromUI (note, 0);
            for (int b = 0; b < 40; ++b)
                proc.processBlock (block, none);
            return peak;
        };
        auto check = [&] (bool ok, const char* what) { fails += ! ok; std::printf ("%s: %s\n", ok ? "ok" : "FAIL", what); };
        for (int i = 0; i < 3 && i < files.size(); ++i)
            panel.dropFiles ({ files[i].getFullPathName() }, { 500 + i * 60, 200 });
        settle();
        const auto apart = instrument.getModel().zones;
        check (apart.size() == 3 && apart[0].key.lo == apart[0].key.hi && apart[0].key.lo < apart[1].key.lo && apart[1].key.lo < apart[2].key.lo,
               "three drops, three keys");
        const int note = apart[0].key.lo; // a loud file; the next is a soft one
        using Join = ui::MultiPanel::Join;
        panel.joinZone ({ files[1].getFullPathName() }, apart[0].id, Join::RoundRobin);
        panel.dropFiles ({ files[3].getFullPathName() }, { 500, 200 }); // joins in without asking
        settle();
        std::array<float, 6> turns {};
        for (auto& t : turns)
            t = hit (note, 100);
        std::printf ("round robin: %.2f %.2f %.2f | %.2f %.2f %.2f\n", turns[0], turns[1], turns[2], turns[3], turns[4], turns[5]);
        check (turns[0] > 0.6f && turns[1] < 0.4f && turns[1] > 0.1f && std::abs (turns[0] - turns[3]) < 0.02f && std::abs (turns[1] - turns[4]) < 0.02f
                   && std::abs (turns[2] - turns[5]) < 0.02f, "three files take turns on one key");
        panel.joinZone ({ files[1].getFullPathName() }, apart[2].id, Join::Velocity);
        settle();
        const int split = apart[2].key.lo;
        check (hit (split, 30) > 0.6f && hit (split, 120) < 0.4f && hit (split, 120) > 0.1f, "harder hits play the second file");
        writeShot ("-multi-onebyone");
        panel.handleKey (juce::KeyPress ('a', juce::ModifierKeys::commandModifier, 0));
        panel.handleKey (juce::KeyPress (juce::KeyPress::deleteKey));
        panel.dropFiles ({ files[0].getFullPathName() }, { -1, -1 });
        const auto whole = instrument.getModel().zones;
        panel.joinZone ({ files[1].getFullPathName() }, whole[0].id, Join::OwnKey, 64);
        settle();
        check (instrument.getModel().zones.size() == 3 && hit (63, 100) > 0.6f && hit (64, 100) < 0.4f && hit (65, 100) > 0.6f,
               "a key of its own inside a zone over the whole keyboard");
        ed->setSize (ed->getConstrainer()->getMinimumWidth(), ed->getConstrainer()->getMinimumHeight());
        writeShot ("-multi-min");
        instrument.setEngine (chop::ms::Engine::Chopper);
        writeShot ("-chopper-min");

        // From the chopper: a second sample dropped there takes turns with the pad's slice.
        panel.handleKey (juce::KeyPress ('a', juce::ModifierKeys::commandModifier, 0));
        panel.handleKey (juce::KeyPress (juce::KeyPress::deleteKey));
        proc.loadFile (files[0]);
        waitFor ([&] { return proc.hasSample() && proc.getBusy() == FlayrChopProcessor::Busy::None; }, 60);
        for (int i = 0; i < 4; ++i)
        {
            auto pad = proc.getPad (i);
            pad.cue = 0.1 * i;
            pad.end = 0.1 * (i + 1);
            proc.setPad (i, pad);
        }
        proc.select (1, false);
        waitFor ([] { return false; }, 0.3);
        e->filesDropped ({ files[1].getFullPathName() }, 600, 300);
        settle();
        const int padNote = proc.getPadNote (1);
        check (instrument.getEngine() == chop::ms::Engine::Multisampler && instrument.getModel().zones.size() >= 5, "a drop on the chopper starts the multisampler");
        const float a = hit (padNote, 100), b = hit (padNote, 100), c = hit (padNote, 100);
        std::printf ("pad A2: %.2f %.2f %.2f, pad A1: %.2f\n", a, b, c, hit (proc.getPadNote (0), 100));
        check (a > 0.6f && b < 0.4f && b > 0.1f && c > 0.6f, "the slice and the new sample take turns on the pad");
        check (hit (proc.getPadNote (0), 100) > 0.6f, "the other pads keep their slices");
        ed->setSize (1240, 865);
        writeShot ("-multi-fromchops");
        std::printf ("multisampler: %d zones, %d sound, %s\n", (int) zones.size(), sounding, fails == 0 ? "OK" : "FAILED");
        return fails == 0 ? 0 : 4;
    }

    if (captureSizes)
    {
        if (e != nullptr)
            e->refreshAll();
        writeShot ("-empty");
    }

    auto t0 = juce::Time::getMillisecondCounterHiRes();
    proc.loadFile (track);
    if (! waitFor ([&] { return proc.hasSample() && proc.getBusy() == FlayrChopProcessor::Busy::None; }, 120))
    {
        std::printf ("load failed: %s\n", proc.getStatus().toRawUTF8());
        return 1;
    }
    const auto* s = proc.getSample();
    std::printf ("loaded %.1f s in %.0f ms: %.2f BPM (conf %.2f), key %s (conf %.2f), %zu onsets\n", s->lengthSec(),
                 juce::Time::getMillisecondCounterHiRes() - t0, s->analysis.bpm, s->analysis.bpmConfidence,
                 chop::analysis::keyName (s->analysis.key, s->analysis.minor), s->analysis.keyConfidence,
                 s->analysis.onsetsSec.size());

    if (doStems)
    {
        t0 = juce::Time::getMillisecondCounterHiRes();
        proc.separateStems();
        waitFor ([&] { return proc.getBusy() == FlayrChopProcessor::Busy::None; }, 900);
        std::printf ("stems: %s (%d) in %.1f s\n", proc.getStatus().toRawUTF8(), proc.numStems(),
                     (juce::Time::getMillisecondCounterHiRes() - t0) / 1000.0);
    }

    proc.apvts.getParameter ("keyShift")->setValueNotifyingHost (proc.apvts.getParameter ("keyShift")->convertTo0to1 ((float) keyShift));
    if (tempo > 0.0)
    {
        head.bpm = tempo;
        proc.apvts.getParameter ("tempoMode")->setValueNotifyingHost (proc.apvts.getParameter ("tempoMode")->convertTo0to1 (1));
    }
    else
    {
        proc.apvts.getParameter ("tempoMode")->setValueNotifyingHost (0.0f);
    }

    // One block so the processor sees the host tempo, then let the render finish.
    juce::AudioBuffer<float> buf (2, 512);
    juce::MidiBuffer midi;
    proc.processBlock (buf, midi);
    t0 = juce::Time::getMillisecondCounterHiRes();
    waitFor ([&] { return false; }, 0.1);
    waitFor ([&] { return ! proc.isRendering() && ! proc.isDraft() && proc.currentRender() != nullptr; }, 120);
    std::printf ("render: speed %.3f, key shift %d, %.0f ms\n", proc.getSpeed(), keyShift, juce::Time::getMillisecondCounterHiRes() - t0);

    // Play each pad of bank A for up to 1.5 s.
    juce::AudioBuffer<float> out (2, (int) (48000 * 1.5 * 16));
    out.clear();
    int pos = 0;
    for (int pad = 0; pad < 16; ++pad)
    {
        if (! proc.getPad (pad).hasCue())
            continue;
        const int len = (int) (48000 * juce::jmin (1.5, proc.padEnd (pad) - proc.getPad (pad).cue + 0.05) / proc.getSpeed());
        for (int done = 0; done < len && pos + 512 <= out.getNumSamples(); done += 512, pos += 512)
        {
            midi.clear();
            if (done == 0)
                midi.addEvent (juce::MidiMessage::noteOn (1, chop::kFirstPadNote + pad, (juce::uint8) 127), 0);
            proc.processBlock (buf, midi);
            for (int ch = 0; ch < 2; ++ch)
                out.copyFrom (ch, pos, buf, ch, 0, 512);
        }
    }
    const juce::File wav (outPath.upToLastOccurrenceOf (".", false, false) + ".wav");
    chop::Stereo st;
    st.l.assign (out.getReadPointer (0), out.getReadPointer (0) + pos);
    st.r.assign (out.getReadPointer (1), out.getReadPointer (1) + pos);
    chop::writeWav (wav, st, 48000.0);
    std::printf ("pads audio: %s (%.1f s, peak %.2f)\n", wav.getFullPathName().toRawUTF8(), pos / 48000.0,
                 out.getMagnitude (0, pos));

    // Leave a pad sounding so the playhead shows.
    midi.clear();
    midi.addEvent (juce::MidiMessage::noteOn (1, chop::kFirstPadNote + 2, (juce::uint8) 127), 0);
    proc.processBlock (buf, midi);
    midi.clear();
    for (int i = 0; i < 20; ++i)
        proc.processBlock (buf, midi);
    proc.selectedPad = 2;

    if (e != nullptr)
        e->refreshAll();

    writeShot ({});
    if (captureSizes)
    {
        ed->setSize (1000, 700);
        if (e != nullptr) e->refreshAll();
        writeShot ("-compact");
        ed->setSize (1600, 1000);
        if (e != nullptr) e->refreshAll();
        writeShot ("-expanded");
        ed->setSize (1240, 860);
        if (e != nullptr) e->refreshAll();

        // The contextual inspector's multi-select state, with values that differ between pads.
        proc.select (2, false);
        proc.select (5, true);
        auto p6 = proc.getPad (5);
        p6.gainDb -= 3.0f;
        p6.pan = 0.4f;
        p6.mode = chop::PadMode::Gate;
        proc.setPad (5, p6);
        proc.selectedPad = 2;
        if (e != nullptr) e->refreshAll();
        writeShot ("-multi");

        // The STEMS waveform view, one lane per separated stem (needs the "stems" argument). The
        // last stem is muted so the dimmed state is captured too.
        if (e != nullptr && proc.numStems() > 0)
        {
            const int last = proc.numStems() - 1;
            if (auto* mute = proc.apvts.getParameter (FlayrChopProcessor::stemMuteId (last)))
                mute->setValueNotifyingHost (1.0f);
            e->setStemView (true);
            writeShot ("-stems");
            e->setStemView (false);
            if (auto* mute = proc.apvts.getParameter (FlayrChopProcessor::stemMuteId (last)))
                mute->setValueNotifyingHost (0.0f);
        }

        // The YouTube browser in the waveform's place (the embedded view itself is a native child,
        // so only its chrome is in the off-screen render).
        if (e != nullptr)
        {
            e->setYouTubeOpen (true);
            writeShot ("-youtube");
            e->setYouTubeOpen (false);
        }

        // The three contextual workspaces, at the default size.
        if (e != nullptr)
        {
            e->setBankLayout (2, 0b0011);
            e->setWorkspaceTab (0);
            writeShot ("-pad");

            // The pad's FX: the FX button swaps the knobs for the effects and the grid for the EQ.
            proc.select (2, false);
            proc.updatePads ({ 2 }, [] (chop::Pad& p) {
                p.fx.out = 2;
                p.fx.eqGain = { 4.0f, -3.0f, 5.5f, -6.0f, 3.5f };
                p.fx.eqFreq = { 90.0f, 320.0f, 1400.0f, 3800.0f, 9500.0f };
                p.fx.drive = 0.35f; p.fx.delayMix = 0.3f; p.fx.reverbMix = 0.25f; p.fx.chorus = 0.2f;
            }, "demo");
            writeShot ("-pad-fxdot"); // FX button shows a dot: this pad has effects set
            e->setPadFxOpen (true);
            writeShot ("-fx");
            e->setPadFxOpen (false);
            proc.undo();
            e->refreshAll();
            e->setWorkspaceTab (1);
            proc.setPatternRunning (false);
            proc.setPattern (2);
            writeShot ("-pattern");
            e->setWorkspaceTab (2);
            writeShot ("-global");
            e->setWorkspaceTab (3);
            writeShot ("-stems-tab");
            e->setWorkspaceTab (0);
        }

        // Bank layouts on the PAD workspace, a detached bank, and the extremes of the window.
        if (e != nullptr)
        {
            e->setWorkspaceTab (0);
            e->setBankLayout (1, 0b0001);
            writeShot ("-banks-single");
            e->setBankLayout (2, 0b0011);
            writeShot ("-banks-two");
            e->setBankLayout (3, 0b1111);
            writeShot ("-banks-2x2");
            e->setBankLayout (4, 0b1111);
            writeShot ("-banks-all");

            e->setBankLayout (2, 0b0011);
            e->floatBank (1);
            writeShot ("-banks-floating");
            const auto bankImage = e->floatingBankImage (1);
            if (bankImage.isValid())
            {
                juce::File f (outPath.upToLastOccurrenceOf (".", false, false) + "-banks-floating-window.png");
                f.deleteFile();
                juce::FileOutputStream os (f);
                juce::PNGImageFormat().writeImageToStream (bankImage, os);
                std::printf ("wrote %s (%dx%d)\n", f.getFullPathName().toRawUTF8(), bankImage.getWidth(), bankImage.getHeight());
            }
            e->unfloatBank (1);
            e->setBankLayout (2, 0b0011);

            for (auto [w, h, tag] : { std::tuple<int, int, const char*> { ed->getConstrainer()->getMinimumWidth(), ed->getConstrainer()->getMinimumHeight(), "min" }, { 1600, 1000, "max" } })
            {
                ed->setSize (w, h);
                e->refreshAll();
                e->setWorkspaceTab (1);
                writeShot (juce::String ("-pattern-") + tag);
                e->setWorkspaceTab (2);
                writeShot (juce::String ("-global-") + tag);
                e->setWorkspaceTab (3);
                writeShot (juce::String ("-stems-") + tag + "-tab");
                e->setWorkspaceTab (0);
                writeShot (juce::String ("-pad-") + tag);
            }
            ed->setSize (1240, 860);
            e->refreshAll();
        }

        // The appearance popover, at the default size.
        if (e != nullptr)
        {
            e->setAppearanceOpen (true);
            writeShot ("-appearance");
            e->setAppearanceOpen (false);

            // A non-default palette, to show that the whole interface follows the theme.
            proc.theme.setSettings ({ 100.0f, 122.0f, 108.0f, 52.0f });
            e->refreshAll();
            writeShot ("-ultraviolet");
            proc.theme.setSettings ({});
            e->refreshAll();
        }

        proc.select (2, false);
        p6.gainDb += 3.0f;
        p6.pan = 0.0f;
        p6.mode = chop::PadMode::Trigger;
        proc.setPad (5, p6);
        if (e != nullptr) e->refreshAll();
    }

    // Project round trip: a second instance restores the first one's state.
    auto p = proc.getPad (5);
    p.gainDb = -4.5f;
    p.reverse = true;
    p.stemMask = 0b1001;
    proc.setPad (5, p);
    proc.setSampleBpm (proc.getSampleBpm() * 2.0);
    juce::MemoryBlock state;
    proc.getStateInformation (state);
    FlayrChopProcessor copy;
    copy.prepareToPlay (48000.0, 512);
    copy.setStateInformation (state.getData(), (int) state.getSize());
    waitFor ([&] { return copy.hasSample() && copy.getBusy() == FlayrChopProcessor::Busy::None; }, 60);
    int same = 0;
    for (int i = 0; i < chop::kNumPads; ++i)
        same += std::abs (copy.getPad (i).cue - proc.getPad (i).cue) < 1e-9 ? 1 : 0;
    const auto q = copy.getPad (5);
    const bool ok = same == chop::kNumPads && std::abs (q.gainDb + 4.5f) < 1e-4f && q.reverse && q.stemMask == 0b1001
                    && std::abs (copy.getSampleBpm() - proc.getSampleBpm()) < 1e-9 && copy.numStems() == proc.numStems();
    std::printf ("state round trip: %s (%d/64 cues, bpm %.2f, %d stems, %zu bytes)\n", ok ? "OK" : "FAILED", same,
                 copy.getSampleBpm(), copy.numStems(), state.getSize());
    if (! ok)
        return 2;

    // The cue workflow: clear, play the track, hit an empty pad over MIDI, move, copy, nudge, end.
    int fails = 0;
    auto expect = [&] (bool cond, const char* what) { if (! cond) { ++fails; std::printf ("WORKFLOW FAIL: %s\n", what); } };
    std::vector<int> all;
    for (int i = 0; i < chop::kNumPads; ++i) all.push_back (i);
    proc.deletePads (all);
    int filled = 0;
    for (int i = 0; i < chop::kNumPads; ++i) filled += proc.getPad (i).hasCue() ? 1 : 0;
    expect (filled == 0, "clear all");

    proc.snapUI = false;
    proc.setPlayhead (10.0);
    proc.play();
    juce::AudioBuffer<float> blk (2, 512);
    juce::MidiBuffer none;
    for (int b = 0; b < 94; ++b) proc.processBlock (blk, none); // ~1 s of playback
    const double heard = proc.getPlayhead();
    juce::MidiBuffer hit;
    hit.addEvent (juce::MidiMessage::noteOn (1, chop::kFirstPadNote + 3, (juce::uint8) 100), 0);
    proc.processBlock (blk, hit);
    waitFor ([&] { return proc.getPad (3).hasCue(); }, 2.0);
    expect (proc.getPad (3).hasCue() && std::abs (proc.getPad (3).cue - heard) < 0.03, "MIDI hit on an empty pad drops a cue at the playhead");
    std::printf ("live cue: playhead %.3f s -> pad cue %.3f s\n", heard, proc.getPad (3).cue);
    expect (std::abs (heard - 11.0) < 0.1, "transport plays from the playhead in real time");
    proc.stop();
    for (int b = 0; b < 4; ++b) proc.processBlock (blk, none);
    expect (! proc.isPlaying(), "stop");

    proc.setCueAtPlayhead (0);
    expect (proc.getPad (0).hasCue(), "empty pad click sets a cue");
    const double c0 = proc.getPad (0).cue;
    proc.movePads ({ 0 }, 8, false);
    expect (! proc.getPad (0).hasCue() && std::abs (proc.getPad (8).cue - c0) < 1e-9, "drag pad onto pad moves it");
    proc.movePads ({ 8 }, 9, true);
    expect (proc.getPad (8).hasCue() && std::abs (proc.getPad (9).cue - c0) < 1e-9, "option-drag copies");
    proc.movePads ({ 3, 8, 9 }, 4, true);
    expect (proc.getPad (4).hasCue() && proc.getPad (9).hasCue() && proc.getPad (10).hasCue(), "multi-pad copy keeps the layout");
    proc.nudge ({ 8 }, 0.01);
    expect (std::abs (proc.getPad (8).cue - (c0 + 0.01)) < 1e-9, "nudge");
    proc.setEnd (8, c0 + 0.5);
    expect (std::abs (proc.padEnd (8) - (c0 + 0.5)) < 1e-6, "end handle");
    proc.select (8, false);
    proc.select (9, true);
    expect (proc.getSelection().size() == 2, "shift-click multi-select");

    // One playhead: it follows the pad you hit, and PLAY carries on from there without doubling.
    proc.deletePads (all);
    proc.setPlayhead (20.0);
    proc.setCueAtPlayhead (0);
    proc.setPlayhead (5.0);
    juce::MidiBuffer padHit;
    padHit.addEvent (juce::MidiMessage::noteOn (1, chop::kFirstPadNote, (juce::uint8) 100), 0);
    proc.processBlock (blk, padHit);
    const int halfSec = (int) (proc.getSampleRate() * 0.5 / 512);
    for (int b = 0; b < halfSec; ++b) proc.processBlock (blk, none);
    const double followed = proc.getPlayhead();
    std::printf ("pad playhead: %.3f s (pad cue 20.000)\n", followed);
    expect (! proc.isPlaying() && std::abs (followed - 20.5) < 0.05, "playhead follows the pad that's playing");
    proc.play();
    for (int b = 0; b < 8; ++b) proc.processBlock (blk, none);
    expect (proc.isPlaying() && proc.sampler.activeVoices() == 0 && std::abs (proc.getPlayhead() - followed) < 0.15,
            "PLAY carries on from the pad without doubling");
    proc.stop();
    for (int b = 0; b < 4; ++b) proc.processBlock (blk, none);
    std::printf ("workflow: %s\n", fails == 0 ? "OK" : "FAILED");
    return fails == 0 ? 0 : 3;
}
