// Loads a track into the plug-in without a DAW, renders the editor to a PNG and plays every pad
// of bank A in turn into a WAV, so the whole chain (decode, analysis, chop, HQ Stretch, pads)
// can be checked by eye and ear.
//
//   FlayrChopSnapshot out.png track.mp3 [keyShift] [tempoBpm] [stems] [sizes]
//
// "sizes" also writes the empty state, -compact (1000x700), -expanded (1600x1000), -multi (a
// mixed-value multi-selection), the PAD/GLOBAL/STEMS workspaces, the STEMS waveform view, and the
// appearance popover, so the layout can be compared at several host window sizes and states.
#include <set>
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
    std::setvbuf (stdout, nullptr, _IONBF, 0); // a crash still shows the last check reached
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
        proc.apvts.getParameter ("msVelocity")->setValueNotifyingHost (0.0f); // these tell samples apart by their level
        for (int i = 0; i < 3 && i < files.size(); ++i)
            panel.dropFiles ({ files[i].getFullPathName() }, { 500 + i * 60, 200 });
        settle();
        const auto apart = instrument.getModel().zones;
        check (apart.size() == 3 && apart[0].key.lo == apart[0].key.hi && apart[0].key.lo < apart[1].key.lo && apart[1].key.lo < apart[2].key.lo,
               "three drops, three keys");
        const int note = apart[0].key.lo; // a loud file; the next is a soft one
        panel.handleKey (juce::KeyPress ('a', juce::ModifierKeys::commandModifier, 0));
        panel.distributeKeys (0, 127);
        {
            const auto spread = instrument.getModel().zones;
            check (spread[0].key.lo == 0 && spread[0].key.hi + 1 == spread[1].key.lo && spread[1].key.hi + 1 == spread[2].key.lo && spread[2].key.hi == 127
                       && std::abs ((spread[0].key.hi - spread[0].key.lo) - (spread[2].key.hi - spread[2].key.lo)) <= 1 && spread[1].root > spread[1].key.lo
                       && spread[1].root < spread[1].key.hi, "distributed equally over the keyboard");
            writeShot ("-multi-spread");
        }
        panel.undo();
        check (instrument.getModel().zones == apart, "and undone in one step");
        using Join = ui::MultiPanel::Join;
        auto setSelect = [&] (float v) { proc.apvts.getParameter ("msSelect")->setValueNotifyingHost (v); };
        auto childWith = [&] (const char* tip) -> juce::Component* {
            for (auto* c : panel.getChildren())
                if (auto* t = dynamic_cast<juce::SettableTooltipClient*> (c); t != nullptr && t->getTooltip().startsWith (tip))
                    return c;
            return nullptr;
        };
        {
            // SELECT: three samples on one key, and the knob picks one. The second is the soft one.
            panel.handleKey (juce::KeyPress ('a', juce::ModifierKeys::commandModifier, 0));
            panel.distributeSelect (true);
            settle();
            const auto stacked = instrument.getModel().zones;
            const int key = stacked[0].key.lo;
            std::array<float, 3> picked {};
            for (int i = 0; i < 3; ++i)
            {
                setSelect (((float) i + 0.5f) / 3.0f);
                picked[(size_t) i] = hit (key, 100);
            }
            std::printf ("select: %.2f %.2f %.2f, all on keys %d %d %d\n", picked[0], picked[1], picked[2], stacked[0].key.lo, stacked[1].key.lo, stacked[2].key.lo);
            check (stacked[1].key == stacked[0].key && stacked[2].key == stacked[0].key && picked[0] > 0.6f && picked[1] > 0.1f && picked[1] < 0.4f && picked[2] > 0.1f,
                   "SELECT picks the sample");
            setSelect (1.0f);
            check (hit (key, 100) > 0.1f, "SELECT all the way up still plays");
            panel.joinZone ({ files[3].getFullPathName() }, stacked[2].id, Join::Select);
            settle();
            const auto four = instrument.getModel().zones;
            check (four.size() == 4 && std::abs (four[0].select.hi - 0.25f) < 0.001f && std::abs (four[3].select.lo - 0.75f) < 0.001f && four[3].select.hi == 1.0f,
                   "a fourth joins and they share the knob evenly");
            panel.showList (true);
            setSelect (0.4f);
            writeShot ("-multi-list");
            // Drag the first bar's right end in the SELECT column to the right.
            auto* rows = childWith ("Click a row");
            auto event = [&] (juce::Point<float> at, juce::Point<float> from) {
                return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), at, juce::ModifierKeys::leftButtonModifier, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                                         rows, rows, {}, from, {}, 1, at != from);
            };
            const float side = (float) juce::jlimit (110, 190, rows->getWidth() / 7), left = (float) rows->getWidth() - 12.0f - side;
            const juce::Point<float> from (left + side * 0.25f - 2.0f, 18.0f + 10.0f), to (from.x + side * 0.1f, from.y);
            rows->mouseDown (event (from, from));
            rows->mouseDrag (event (to, from));
            rows->mouseUp (event (to, from));
            const auto dragged = instrument.getModel().zones;
            check (std::abs (dragged[0].select.hi - 0.35f) < 0.006f && dragged[1] == four[1] && dragged[0].key == four[0].key, "dragging a bar in the list resizes it");
            panel.undo();
            check (instrument.getModel().zones == four, "and that undoes in one step");
            panel.showList (false);
            writeShot ("-multi-select");
            setSelect (0.0f);
            panel.undo();
            panel.undo();
            settle();
            check (instrument.getModel().zones == apart, "undone back to three keys");
        }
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
        {
            // A sample over many keys goes through the pad on its root.
            int home = -1;
            for (int pad = 0; pad < chop::kNumPads; ++pad)
                if (proc.getPadNote (pad) == whole[0].root)
                    home = pad;
            const float before = hit (63, 100);
            auto pad = proc.getPad (home);
            pad.gainDb = -20.0f;
            proc.setPad (home, pad);
            const float after = hit (63, 100);
            pad.gainDb = 0.0f;
            proc.setPad (home, pad);
            std::printf ("wide sample through pad %d: %.3f, at -20 dB %.3f\n", home, before, after);
            check (home >= 0 && before > 0.3f && after < before * 0.15f && after > before * 0.05f, "a sample over many keys goes through its root's pad");
        }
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
        e->dropOnPad ({ files[1].getFullPathName() }, 1); // on the pad: off it, a file is a track of its own
        settle();
        const int padNote = proc.getPadNote (1);
        check (instrument.getEngine() == chop::ms::Engine::Multisampler && instrument.getModel().zones.size() >= 5, "a drop on the chopper starts the multisampler");
        const float a = hit (padNote, 100), b = hit (padNote, 100), c = hit (padNote, 100);
        std::printf ("pad A2: %.2f %.2f %.2f, pad A1: %.2f\n", a, b, c, hit (proc.getPadNote (0), 100));
        check (a > 0.6f && b < 0.4f && b > 0.1f && c > 0.6f, "the slice and the new sample take turns on the pad");
        check (hit (proc.getPadNote (0), 100) > 0.6f, "the other pads keep their slices");
        // Slices play through the chopper: its stretch and the pad's effects, for both samples on it.
        const auto sliceZone = [&] { for (const auto& z : instrument.getModel().zones) if (z.chop == 1) return z; return chop::ms::Zone {}; };
        check (sliceZone().chop == 1, "the slice is linked to its pad");
        auto quiet = proc.getPad (1);
        quiet.gainDb = -20.0f;
        proc.setPad (1, quiet);
        const float s1 = hit (padNote, 100), s2 = hit (padNote, 100);
        std::printf ("slice at -20 dB: %.2f %.2f\n", s1, s2);
        check (juce::jmax (s1, s2) < 0.1f && juce::jmin (s1, s2) > 0.005f, "a pad's level is on the slice and on the dropped sample");
        waitFor ([] { return false; }, 0.3);
        check (std::abs (sliceZone().gainDb + 20.0f) < 0.01f, "and shows in the multisampler");
        auto loud = proc.getPad (1);
        loud.gainDb = 0.0f;
        loud.fx.delayMix = 0.8f;
        proc.setPad (1, loud);
        waitFor ([] { return false; }, 0.3);
        auto tail = [&] { // what is left long after the key is up
            hit (padNote, 100);
            float peak = 0.0f;
            for (int b = 0; b < 40; ++b)
            {
                block.clear();
                proc.processBlock (block, none);
                peak = juce::jmax (peak, block.getMagnitude (0, 512));
            }
            for (int b = 0; b < 2000; ++b)
                proc.processBlock (block, none);
            return peak;
        };
        const float t1 = tail(), t2 = tail();
        std::printf ("delay tails: %.3f %.3f\n", t1, t2);
        check (t1 > 0.005f && t2 > 0.005f, "the pad's delay is on the slice and on the dropped sample");

        {
            // Slices on one key: the knob picks the slice.
            const auto before = instrument.getModel().zones;
            panel.handleKey (juce::KeyPress ('a', juce::ModifierKeys::commandModifier, 0));
            panel.distributeSelect (true);
            settle();
            const auto all = instrument.getModel().zones;
            int right = 0;
            for (const auto& z : all)
            {
                setSelect ((z.select.lo + z.select.hi) * 0.5f);
                proc.triggerMultiFromUI (z.key.lo, 100);
                proc.processBlock (block, none);
                const double at = proc.getPlayhead() * proc.getSample()->fileRate;
                bool own = false;
                for (const auto& h : proc.getMultiHeads())
                    own = own || h.zone.load() == z.id;
                right += z.chop >= 0 ? (at >= (double) z.start - 2.0 && at <= (double) z.end + 2.0 ? 1 : 0) : own ? 1 : 0;
                proc.triggerMultiFromUI (z.key.lo, 0);
                for (int b = 0; b < 40; ++b)
                    proc.processBlock (block, none);
            }
            std::printf ("slices by SELECT: %d of %d\n", right, (int) all.size());
            check (right == (int) all.size() && all.size() > 10, "SELECT picks the slice");
            panel.showList (true);
            writeShot ("-multi-listmany");
            panel.showList (false);
            setSelect (0.0f);
            panel.undo();
            settle();
            check (instrument.getModel().zones == before, "the slices go back to their pads");
        }

        // Tempo: the same slice, with the track at 100 BPM and the host at 130, is that much shorter.
        loud.fx.delayMix = 0.0f;
        proc.setPad (1, loud);
        proc.setSampleBpm (100.0);
        auto lengthOf = [&] (double hostBpm) {
            head.bpm = hostBpm;
            proc.apvts.getParameter ("tempoMode")->setValueNotifyingHost (proc.apvts.getParameter ("tempoMode")->convertTo0to1 (1));
            proc.processBlock (block, none);
            waitFor ([] { return false; }, 0.3);
            waitFor ([&] { return ! proc.isRendering() && ! proc.isDraft() && proc.currentRender() != nullptr; }, 60);
            const int note0 = proc.getPadNote (0); // only a slice there
            proc.triggerMultiFromUI (note0, 100);
            int blocks = 0;
            for (int b = 0; b < 200; ++b)
            {
                block.clear();
                proc.processBlock (block, none);
                blocks += block.getMagnitude (0, 512) > 0.01f ? 1 : 0;
            }
            proc.triggerMultiFromUI (note0, 0);
            proc.processBlock (block, none);
            return blocks;
        };
        auto longer = proc.getPad (0);
        longer.end = 0.8;
        proc.setPad (0, longer);
        const int slow = lengthOf (100.0), fast = lengthOf (130.0);
        std::printf ("slice length: %d blocks at 100 BPM, %d at 130\n", slow, fast);
        check (slow > 50 && std::abs (fast * 1.3 - slow) < slow * 0.1, "slices follow the host's tempo");

        // The play start: from the flag, from the knob, and backwards; on a slice and on a file of its own.
        auto blocksOf = [&] (int note) {
            proc.triggerMultiFromUI (note, 100);
            int blocks = 0;
            for (int b = 0; b < 400; ++b)
            {
                block.clear();
                proc.processBlock (block, none);
                blocks += block.getMagnitude (0, 512) > 0.002f ? 1 : 0;
            }
            proc.triggerMultiFromUI (note, 0);
            proc.processBlock (block, none);
            return blocks;
        };
        auto setKnob = [&] (float v) { proc.apvts.getParameter ("msPlay")->setValueNotifyingHost (v); };
        const auto all = instrument.getModel().zones;
        const auto firstSlice = *std::find_if (all.begin(), all.end(), [] (const auto& z) { return z.chop == 0; });
        auto own = *std::find_if (all.begin(), all.end(), [] (const auto& z) { return z.chop < 0; });
        own.key = { 100, 100, 0, 0 };
        own.root = 100;
        own.roundRobin = 0;
        for (auto [zone, name] : { std::pair<chop::ms::Zone, const char*> { firstSlice, "slice" }, { own, "file" } })
        {
            const int note = zone.key.lo;
            auto change = [&] (auto f) {
                auto z = zone;
                f (z);
                instrument.setZone (z);
                waitFor ([] { return false; }, 0.1);
                return blocksOf (note);
            };
            const auto& assets = instrument.getModel().assets;
            const auto* asset = chop::ms::find (assets, zone.asset);
            const int64_t end = zone.end < 0 ? asset->frames : zone.end, middle = (zone.start + end) / 2;
            const int whole = change ([] (auto&) {}), flag = change ([&] (auto& z) { z.play = middle; }),
                      back = change ([&] (auto& z) { z.reverse = zone.chop < 0; z.play = middle; });
            setKnob (0.5f);
            const int knob = change ([] (auto&) {}), both = change ([&] (auto& z) { z.play = middle; });
            setKnob (0.0f);
            std::printf ("play start, %s: whole %d, flag %d, backwards %d, knob %d, both %d\n", name, whole, flag, back, knob, both);
            auto near = [whole = whole] (int n, double part) { return std::abs (n - whole * part) < whole * 0.08 + 3; };
            check (whole > 40 && near (flag, 0.5) && near (back, 0.5) && near (knob, 0.5) && near (both, 0.25), (juce::String ("play start on a ") + name).toRawUTF8());
        }
        // A slice and a file play by the same rules: chords, mono, fades, velocity, loops.
        {
            auto setKnob = [&] (const char* id, float v) { proc.apvts.getParameter (id)->setValueNotifyingHost (v); };
            auto only = [&] (const std::vector<chop::ms::Zone>& some) {
                for (auto z : all)
                {
                    z.mute = true;
                    for (const auto& k : some)
                        if (k.id == z.id)
                            z = k;
                    instrument.setZone (z);
                }
                waitFor ([] { return false; }, 0.15);
            };
            auto peakOf = [&] (int blocks) {
                float p = 0.0f;
                for (int b = 0; b < blocks; ++b)
                {
                    block.clear();
                    proc.processBlock (block, none);
                    p = juce::jmax (p, block.getMagnitude (0, 512));
                }
                return p;
            };
            auto play = [&] (int velocity) {
                proc.triggerMultiFromUI (60, velocity);
                const float p = peakOf (4);
                proc.triggerMultiFromUI (60, 0);
                peakOf (300);
                return p;
            };
            auto voices = [&] {
                int n = proc.sampler.activeVoices();
                for (const auto& h : proc.getMultiHeads())
                    n += h.zone.load() != 0 ? 1 : 0;
                return n;
            };
            auto chord = [&] (int second) {
                proc.triggerMultiFromUI (60, 100);
                peakOf (3);
                proc.triggerMultiFromUI (second, 100);
                peakOf (5);
                const int n = voices();
                proc.triggerMultiFromUI (60, 0);
                proc.triggerMultiFromUI (second, 0);
                peakOf (300);
                return n;
            };
            auto wide = [] (chop::ms::Zone z) {
                z.key = { 30, 100, 0, 0 };
                z.root = 60;
                z.play = -1;
                return z;
            };
            const auto file = wide (own), slice = wide (firstSlice);
            setKnob ("msVelocity", 0.5f);
            for (auto [zone, name] : { std::pair<chop::ms::Zone, const char*> { slice, "slice" }, { file, "file" } })
            {
                auto expect = [&] (bool ok, const char* what) { check (ok, (juce::String (what) + " on a " + name).toRawUTF8()); };
                only ({ zone });
                const int poly = chord (67);
                setKnob ("msMono", 1.0f);
                const int mono = chord (67);
                setKnob ("msMono", 0.0f);
                const float soft = play (20), plain = play (100), hard = play (127);
                setKnob ("msVelocity", 0.0f);
                const float softFlat = play (20), hardFlat = play (127);
                setKnob ("msVelocity", 0.5f);
                auto faded = zone;
                faded.select = { 0.0f, 0.9f, 0.0f, 0.8f };
                only ({ faded });
                setKnob ("msSelect", 0.7f);
                const float bySelect = play (100);
                setKnob ("msSelect", 0.0f);
                faded = zone;
                faded.key = { 60, 100, 9, 0 };
                only ({ faded });
                const float byKey = play (100);
                std::printf ("rules, %s: poly %d mono %d | velocity %.3f %.3f %.3f, off %.3f %.3f | select fade %.3f of %.3f, key fade %.3f\n", name, poly, mono, soft, plain,
                             hard, softFlat, hardFlat, bySelect, plain, byKey);
                expect (poly == 2 && mono == 1, "chords, and mono");
                expect (std::abs (soft / hard - 0.579f) < 0.02f && std::abs (softFlat - hardFlat) < 0.002f, "velocity");
                expect (std::abs (bySelect - 0.25f * plain) < 0.01f && std::abs (byKey - 0.1f * plain) < 0.01f, "fades");

                // A loop inside it, held for longer than the sample: it goes on, and stays in the loop.
                auto looped = zone;
                const auto rate = chop::ms::find (instrument.getModel().assets, zone.asset)->rate;
                looped.loop = true;
                looped.loopStart = zone.start + (int64_t) (0.2 * rate);
                looped.loopEnd = zone.start + (int64_t) (0.3 * rate);
                auto loopPad = proc.getPad (0);
                if (zone.chop >= 0)
                {
                    loopPad.mode = chop::PadMode::Loop;
                    proc.setPad (0, loopPad);
                }
                only ({ looped });
                panel.tick(); // the link to the pad must leave the loop alone
                waitFor ([] { return false; }, 0.15);
                const auto kept = *chop::ms::find (instrument.getModel().zones, zone.id);
                proc.triggerMultiFromUI (60, 100);
                peakOf (40);
                double lowest = 1.0e9, highest = 0.0;
                float quietest = 1.0f;
                for (int b = 0; b < 300; ++b) // 3.2 s
                {
                    quietest = juce::jmin (quietest, peakOf (2));
                    double at = proc.getPlayhead() * rate;
                    for (const auto& h : proc.getMultiHeads())
                        if (h.zone.load() == zone.id)
                            at = h.frame.load();
                    lowest = juce::jmin (lowest, at);
                    highest = juce::jmax (highest, at);
                }
                proc.triggerMultiFromUI (60, 0);
                peakOf (300);
                std::printf ("loop, %s: %.3f to %.3f s, quietest %.3f, voices after %d\n", name, (lowest - (double) zone.start) / rate, (highest - (double) zone.start) / rate, quietest, voices());
                expect (kept.loop && kept.loopStart == looped.loopStart && kept.loopEnd == looped.loopEnd, "loop points stay");
                expect (lowest >= (double) looped.loopStart - 600.0 && highest <= (double) looped.loopEnd + 600.0 && highest - lowest > 0.06 * rate && quietest > 0.02f && voices() == 0,
                        "the loop plays");
                if (zone.chop >= 0)
                {
                    loopPad.mode = chop::PadMode::Gate;
                    proc.setPad (0, loopPad);
                }

                auto send = [&] (juce::MidiMessage m) {
                    juce::MidiBuffer one;
                    one.addEvent (m, 0);
                    block.clear();
                    proc.processBlock (block, one);
                };
                auto setMode = [&] (chop::PadMode mode) { // a slice's is its pad's
                    if (zone.chop < 0)
                        return;
                    auto pad = proc.getPad (0);
                    pad.mode = mode;
                    proc.setPad (0, pad);
                };
                auto crossings = [&] (int blocks) {
                    int n = 0;
                    float last = 0.0f;
                    for (int b = 0; b < blocks; ++b)
                    {
                        block.clear();
                        proc.processBlock (block, none);
                        for (int i = 0; i < 512; ++i)
                        {
                            const float x = block.getSample (0, i);
                            n += (x > 0.0f) != (last > 0.0f) ? 1 : 0;
                            last = x;
                        }
                    }
                    return n;
                };

                const double pace = zone.chop >= 0 ? 1.3 : 1.0; // slices follow the host: 130 BPM for their 100

                // The worst step from one sample to the next, at a seam that doesn't fit; both ways round.
                // Half a wave at most from fitting, whatever the sample's pitch.
                int64_t shift = 0;
                const auto& audio = instrument.getAudio (zone.asset)->decoded->pcm;
                const auto valueAt = [&] (double sec) { return audio.left()[zone.start + (int64_t) (sec * rate)]; };
                for (int64_t k = 0; k < (int64_t) (0.02 * rate); ++k)
                    if (std::abs (valueAt (0.3073 + (double) k / rate) - valueAt (0.2)) > std::abs (valueAt (0.3073 + (double) shift / rate) - valueAt (0.2)))
                        shift = k;
                setMode (chop::PadMode::Loop);
                std::array<float, 4> steps {};
                for (size_t i = 0; i < steps.size(); ++i)
                {
                    auto seam = looped;
                    seam.loopStart = zone.start + (int64_t) (0.2 * rate);
                    seam.loopEnd = seam.loopStart + (int64_t) (0.1073 * rate) + shift;
                    seam.loopFade = i % 2 == 0 ? 0.0f : 0.6f;
                    seam.reverse = i > 1;
                    if (zone.chop >= 0)
                    {
                        auto pad = proc.getPad (0);
                        pad.reverse = seam.reverse;
                        proc.setPad (0, pad);
                    }
                    only ({ seam });
                    if (i == 1)
                    {
                        panel.select (zone.id, false);
                        writeShot (zone.chop >= 0 ? "-multi-fade-slice" : "-multi-fade");
                    }
                    proc.triggerMultiFromUI (60, 127);
                    peakOf (2);
                    float last = 0.0f;
                    bool first = true;
                    for (int b = 0; b < 320; ++b)
                    {
                        block.clear();
                        proc.processBlock (block, none);
                        for (int k = 0; k < 512; ++k)
                        {
                            const float x = block.getSample (0, k);
                            if (! std::exchange (first, false))
                                steps[i] = juce::jmax (steps[i], std::abs (x - last));
                            last = x;
                        }
                    }
                    proc.triggerMultiFromUI (60, 0);
                    peakOf (300);
                }
                if (zone.chop >= 0)
                {
                    auto pad = proc.getPad (0);
                    pad.reverse = false;
                    proc.setPad (0, pad);
                }

                auto bounce = looped;
                bounce.pingPong = true;
                only ({ bounce });
                panel.tick();
                panel.tick();
                writeShot (zone.chop >= 0 ? "-multi-pingpong-slice" : "-multi-pingpong");
                proc.triggerMultiFromUI (60, 100);
                peakOf (40);
                int turnsSeen = 0;
                double before = 0.0, way = 0.0, low = 1.0e9, high = 0.0;
                float faint = 1.0f;
                for (int b = 0; b < 300; ++b)
                {
                    faint = juce::jmin (faint, peakOf (1));
                    double at = proc.getPlayhead() * rate;
                    for (const auto& h : proc.getMultiHeads())
                        if (h.zone.load() == zone.id)
                            at = h.frame.load();
                    if (b > 0 && (at - before) * way < 0.0)
                        ++turnsSeen;
                    way = b > 0 ? at - before : 0.0;
                    before = at;
                    low = juce::jmin (low, at);
                    high = juce::jmax (high, at);
                }
                proc.triggerMultiFromUI (60, 0);
                peakOf (300);
                std::printf ("loops, %s: worst step %.4f, crossfaded %.4f, backwards %.4f and %.4f | ping-pong %.3f to %.3f s, %d turns, quietest %.3f\n", name, steps[0], steps[1],
                             steps[2], steps[3], (low - (double) zone.start) / rate, (high - (double) zone.start) / rate, turnsSeen, faint);
                expect (steps[1] < 0.5f * steps[0] && steps[3] < 0.5f * steps[2], "loop crossfade");
                expect (std::abs (turnsSeen - 32.0 * pace) <= 3.0 && low >= (double) looped.loopStart - 600.0 && high <= (double) looped.loopEnd + 600.0 && faint > 0.01f && voices() == 0, "ping-pong loop");

                // One shot: a short press, and it still plays to the end.
                setMode (chop::PadMode::Trigger);
                auto shot = zone;
                shot.oneShot = true;
                only ({ shot });
                proc.triggerMultiFromUI (60, 100);
                peakOf (2);
                proc.triggerMultiFromUI (60, 0);
                peakOf (20);
                const int after = voices();
                int lasted = 22;
                for (; lasted < 400 && voices() > 0; ++lasted)
                    peakOf (1);
                const double whole = (zone.end < 0 ? 2.0 : (double) (zone.end - zone.start) / rate) / (512.0 / proc.getSampleRate()) / pace;
                std::printf ("one shot, %s: %d after the key, %d blocks of %.0f\n", name, after, lasted, whole);
                expect (after == 1 && std::abs (lasted - whole) < 3.0, "one shot");
                setMode (chop::PadMode::Gate);

                // The pitch wheel (notes played here are on channel 16) and glide.
                only ({ zone });
                setKnob ("msBend", 0.5f); // 12 semitones
                proc.triggerMultiFromUI (60, 100);
                peakOf (2);
                const int straight = crossings (6);
                send (juce::MidiMessage::pitchWheel (16, 16383));
                peakOf (4);
                const int up = crossings (6);
                send (juce::MidiMessage::pitchWheel (16, 0));
                peakOf (4);
                const int down = crossings (6);
                send (juce::MidiMessage::pitchWheel (16, 8192));
                proc.triggerMultiFromUI (60, 0);
                peakOf (300);
                proc.triggerMultiFromUI (84, 100);
                peakOf (2);
                proc.triggerMultiFromUI (84, 0);
                peakOf (300);
                auto& glide = *proc.apvts.getParameter ("msGlide");
                glide.setValueNotifyingHost (glide.convertTo0to1 (100.0f));
                proc.triggerMultiFromUI (60, 100);
                const int sliding = crossings (4);
                peakOf (8);
                const int there = crossings (6);
                glide.setValueNotifyingHost (0.0f);
                proc.triggerMultiFromUI (60, 0);
                peakOf (300);
                std::printf ("pitch, %s: straight %d, wheel up %d, down %d | glide %d then %d\n", name, straight, up, down, sliding, there);
                expect (std::abs (up - 2 * straight) <= 2 && std::abs (2 * down - straight) <= 3, "pitch wheel");
                expect (sliding > 12 && std::abs (there - straight) <= 1, "glide");

                // SELECT while a note is held: live or not.
                auto fadedOut = zone;
                fadedOut.select = { 0.0f, 0.9f, 0.0f, 0.8f };
                only ({ fadedOut });
                std::array<float, 4> held {};
                for (size_t i = 0; i < held.size(); ++i)
                {
                    proc.apvts.getParameter ("msLiveSelect")->setValueNotifyingHost (i % 2 == 0 ? 0.0f : 1.0f);
                    setKnob ("msSelect", i < 2 ? 0.0f : 1.0f);
                    proc.triggerMultiFromUI (60, 100);
                    peakOf (3);
                    setKnob ("msSelect", i < 2 ? 0.7f : 0.0f); // down to a quarter; or in from nothing
                    peakOf (8);
                    held[i] = peakOf (4);
                    proc.triggerMultiFromUI (60, 0);
                    peakOf (300);
                }
                setKnob ("msSelect", 0.0f);
                proc.apvts.getParameter ("msLiveSelect")->setValueNotifyingHost (0.0f);
                std::printf ("live select, %s: to a quarter: off %.3f on %.3f | from nothing: off %.3f on %.3f\n", name, held[0], held[1], held[2], held[3]);
                expect (std::abs (held[1] - 0.25f * held[0]) < 0.02f * held[0] && held[2] == 0.0f && std::abs (held[3] - held[0]) < 0.02f * held[0], "live select");
            }
            // Two different slices together.
            setKnob ("msBend", 2.0f / 24.0f);
            auto second = *std::find_if (all.begin(), all.end(), [] (const auto& z) { return z.chop == 2; });
            auto first = slice;
            first.key = { 60, 60, 0, 0 };
            second.key = { 61, 61, 0, 0 };
            second.root = 61;
            only ({ first, second });
            proc.triggerMultiFromUI (60, 100);
            peakOf (2);
            proc.triggerMultiFromUI (61, 100);
            peakOf (3);
            check (voices() == 2, "two slices at once");
            proc.triggerMultiFromUI (60, 0);
            proc.triggerMultiFromUI (61, 0);
            for (const auto& z : all)
                instrument.setZone (z);
            panel.tick();
            waitFor ([] { return false; }, 0.15);
            peakOf (300);
        }

        // The envelopes: on a slice and on a file of its own.
        {
            instrument.setZone (own);
            instrument.setZone (firstSlice);
            settle();
            auto set = [&] (const char* id, float v) {
                auto* p = proc.apvts.getParameter (id);
                p->setValueNotifyingHost (p->convertTo0to1 (v));
            };
            // What is heard in three places: peaks, and how fast it crosses zero.
            struct Heard
            {
                float early = 0.0f, late = 0.0f, tail = 0.0f;
                int crossings = 0;
            };
            auto listen = [&] (int note) {
                Heard h;
                float last = 0.0f;
                proc.triggerMultiFromUI (note, 100);
                for (int b = 0; b < 36; ++b) // 0.38 s
                {
                    block.clear();
                    proc.processBlock (block, none);
                    const float m = block.getMagnitude (0, 512);
                    if (b >= 1 && b < 4)
                        h.early = juce::jmax (h.early, m);
                    if (b >= 32)
                        h.late = juce::jmax (h.late, m);
                    for (int i = 0; i < 512 && b < 4; ++i)
                    {
                        const float x = block.getSample (0, i);
                        h.crossings += (x > 0.0f) != (last > 0.0f) ? 1 : 0;
                        last = x;
                    }
                }
                proc.triggerMultiFromUI (note, 0);
                for (int b = 0; b < 20; ++b)
                {
                    block.clear();
                    proc.processBlock (block, none);
                    if (b > 14)
                        h.tail = juce::jmax (h.tail, block.getMagnitude (0, 512));
                }
                for (int b = 0; b < 400; ++b)
                    proc.processBlock (block, none);
                return h;
            };
            for (auto [zone, name] : { std::pair<chop::ms::Zone, const char*> { firstSlice, "slice" }, { own, "file" } })
            {
                const int note = zone.key.lo;
                const auto plain = listen (note);
                set ("msSustain", 20.0f);
                set ("msDecay", 100.0f);
                set ("msRelease", 1500.0f);
                const auto amp = listen (note);
                set ("msSustain", 100.0f);
                set ("msAttack", 300.0f);
                const auto slow = listen (note);
                set ("msAttack", 1.0f);
                set ("msRelease", 50.0f);
                set ("msCutoff", 20.0f);
                const auto shut = listen (note);
                set ("msFilterEnv", 96.0f);
                set ("msFilterDecay", 60.0f);
                const auto pluck = listen (note);
                set ("msFilterEnv", 0.0f);
                set ("msFilterDecay", 300.0f);
                set ("msCutoff", 20000.0f);
                set ("msPitchEnv", 12.0f);
                set ("msPitchSustain", 100.0f);
                const auto octave = listen (note);
                set ("msPitchEnv", 0.0f);
                set ("msPitchSustain", 0.0f);
                const auto again = listen (note);
                std::printf ("envelopes, %s: plain %.3f>%.3f tail %.3f | decay %.3f>%.3f tail %.3f | slow attack %.3f>%.3f | shut %.3f>%.3f, pluck %.3f>%.3f | crossings %d, octave up %d\n",
                             name, plain.early, plain.late, plain.tail, amp.early, amp.late, amp.tail, slow.early, slow.late, shut.early, shut.late, pluck.early, pluck.late,
                             plain.crossings, octave.crossings);
                auto expect = [&] (bool ok, const char* what) { check (ok, (juce::String (what) + " on a " + name).toRawUTF8()); };
                expect (std::abs (amp.late - 0.2f * plain.late) < 0.05f * plain.late && amp.early > 0.5f * plain.early, "amp decay and sustain");
                expect (plain.tail < 0.001f && amp.tail > 0.01f, "amp release");
                expect (slow.early < 0.35f * plain.early && slow.late > 0.9f * plain.late, "amp attack");
                expect (shut.late < 0.12f * plain.late && shut.late > 0.04f * plain.late && pluck.early > 0.5f * plain.early && pluck.late < 0.15f * plain.late, "filter and its envelope");
                expect (std::abs (octave.crossings - 2 * plain.crossings) <= 4, "pitch envelope");
                expect (std::abs (again.early - plain.early) < 0.001f && std::abs (again.late - plain.late) < 0.001f, "and nothing left over");
            }
            set ("msDecay", 420.0f);
            set ("msSustain", 55.0f);
            set ("msRelease", 600.0f);
            set ("msCutoff", 900.0f);
            set ("msResonance", 35.0f);
            set ("msFilterEnv", 48.0f);
            e->setWorkspaceTab (1); // GLOBAL
            panel.tick();
            writeShot ("-multi-envelopes");
            e->setWorkspaceTab (0);
            for (const char* id : { "msDecay", "msSustain", "msRelease", "msCutoff", "msResonance", "msFilterEnv" })
                proc.apvts.getParameter (id)->setValueNotifyingHost (proc.apvts.getParameter (id)->getDefaultValue());
        }
        {
            // Drag the flag with the mouse: half way across the sample shown.
            panel.refresh();
            instrument.setZone (own);
            instrument.setZone (firstSlice);
            juce::Component *waveView = nullptr, *mapView = nullptr;
            for (auto* c : panel.getChildren())
                if (auto* t = dynamic_cast<juce::SettableTooltipClient*> (c))
                {
                    if (t->getTooltip().startsWith ("Yellow flag"))
                        waveView = c;
                    if (t->getTooltip().startsWith ("Drag a zone"))
                        mapView = c;
                }
            panel.refresh();
            auto event = [&] (juce::Point<float> at, juce::Point<float> from, juce::Component* on) {
                return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), at, juce::ModifierKeys::leftButtonModifier, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                                         on, on, {}, from, {}, 1, at != from);
            };
            const juce::Point<float> onMap ((float) mapView->getWidth() * 100.5f / 128.0f, (float) mapView->getHeight() * 0.5f);
            mapView->mouseDown (event (onMap, onMap, mapView));
            mapView->mouseUp (event (onMap, onMap, mapView));
            writeShot ("-multi-play"); // paints, and so fits the sample in the view
            const auto before = instrument.getModel().zones;
            // The flag sits at the start of the sample; where that is depends on the zoom.
            for (int x = 0; x < waveView->getWidth(); x += 3)
            {
                const juce::Point<float> from ((float) x + 4.0f, 20.0f), to ((float) x + 300.0f, 20.0f);
                waveView->mouseDown (event (from, from, waveView));
                waveView->mouseDrag (event (to, from, waveView));
                waveView->mouseUp (event (to, from, waveView));
                if (! (instrument.getModel().zones == before))
                    break;
            }
            const auto now = instrument.getModel().zones;
            int changed = 0, flags = 0;
            for (size_t i = 0; i < now.size(); ++i)
            {
                changed += now[i] == before[i] ? 0 : 1;
                flags += now[i].play > now[i].start ? 1 : 0;
            }
            check (changed == 1 && flags == 1, "dragging the flag moves the play start, and nothing else");

            // The loop, by mouse: its crossfade dot, all of it with Alt, and one end. The sample fills the view.
            {
                auto loop = own;
                loop.play = -1;
                const double rate = chop::ms::find (instrument.getModel().assets, own.asset)->rate, length = 2.0;
                loop.loop = true;
                loop.loopStart = (int64_t) (0.5 * rate);
                loop.loopEnd = (int64_t) (1.0 * rate);
                instrument.setZone (loop);
                panel.select (own.id, false);
                writeShot ("-multi-play");
                const float w = (float) waveView->getWidth(), middle = (float) (waveView->getHeight() - 18) * 0.5f;
                auto xAt = [&] (double sec) { return (float) (sec / length) * w; };
                auto drag = [&] (juce::Point<float> from, juce::Point<float> to, juce::ModifierKeys mods) {
                    auto at = [&] (juce::Point<float> where) {
                        return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), where, mods, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, waveView, waveView, {}, from, {}, 1, where != from);
                    };
                    waveView->mouseDown (at (from));
                    waveView->mouseDrag (at ((from + to) * 0.5f));
                    waveView->mouseDrag (at (to));
                    waveView->mouseUp (at (to));
                    return *chop::ms::find (instrument.getModel().zones, own.id);
                };
                const juce::ModifierKeys left (juce::ModifierKeys::leftButtonModifier), alt (juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::altModifier);
                const auto faded = drag ({ xAt (1.0), middle + 8.0f }, { xAt (0.75), middle + 8.0f }, left);
                check (std::abs (faded.loopFade - 0.5f) < 0.02f && faded.loopStart == loop.loopStart && faded.loopEnd == loop.loopEnd, "dragging the dot sets the loop's crossfade");
                const auto back = drag ({ xAt (0.75), middle + 8.0f }, { xAt (1.2), middle + 8.0f }, left);
                check (back.loopFade == 0.0f, "and takes it away again");
                const auto moved = drag ({ xAt (0.7), middle * 1.5f }, { xAt (1.1), middle * 1.5f }, alt);
                check (moved.loopEnd - moved.loopStart == loop.loopEnd - loop.loopStart && std::abs ((double) moved.loopStart / rate - 0.9) < 0.01 && moved.start == loop.start, "Alt-drag moves the whole loop");
                const auto stopped = drag ({ xAt (1.1), middle * 1.5f }, { w - 1.0f, middle * 1.5f }, alt);
                check (stopped.loopEnd == -1 && std::abs ((double) stopped.loopStart / rate - 1.5) < 0.01, "and stops at the sample's end");
                const auto end = drag ({ xAt (1.5), middle * 2.0f - 3.0f }, { xAt (0.25), middle * 2.0f - 3.0f }, left);
                check (std::abs ((double) end.loopStart / rate - 0.25) < 0.01 && end.loopEnd == -1, "dragging a loop bracket moves that end");
                for (int steps = 5; --steps >= 0;)
                    panel.undo();
                check (*chop::ms::find (instrument.getModel().zones, own.id) == loop, "every drag undoes in one step");
                for (const auto& z : now)
                    instrument.setZone (z);
                panel.refresh();

                // The buttons, as clicked.
                auto button = [&] (const char* name) -> juce::TextButton* {
                    for (auto* child : panel.getChildren())
                        if (auto* b = dynamic_cast<juce::TextButton*> (child); b != nullptr && b->getButtonText() == name)
                            return b;
                    return nullptr;
                };
                auto shown = [&] { return *chop::ms::find (instrument.getModel().zones, own.id); };
                auto* loopButton = button ("LOOP");
                auto* shotButton = button ("ONE SHOT");
                loopButton->onClick();
                bool right = shown().loop && ! shown().pingPong;
                loopButton->onClick();
                right = right && shown().loop && shown().pingPong && loopButton->getButtonText() == "PING-PONG";
                shotButton->onClick();
                right = right && ! shown().loop && shown().oneShot;
                loopButton->onClick();
                right = right && shown().loop && ! shown().oneShot;
                loopButton->onClick();
                loopButton->onClick();
                check (right && ! shown().loop && ! shown().pingPong && ! shown().oneShot, "LOOP goes loop, ping-pong, off, and ONE SHOT takes its place");
                for (const auto& z : now)
                    instrument.setZone (z);
                panel.refresh();
            }
            waitFor ([] { return false; }, 0.2);
            panel.refresh();
            proc.triggerMultiFromUI (own.key.lo, 100);
            for (int b = 0; b < 12; ++b)
                proc.processBlock (block, none);
            panel.tick();
            writeShot ("-multi-play");
            proc.triggerMultiFromUI (own.key.lo, 0);
            for (int b = 0; b < 40; ++b)
                proc.processBlock (block, none);
        }
        juce::MemoryBlock state;
        proc.getStateInformation (state);
        FlayrChopProcessor copy;
        copy.prepareToPlay (48000.0, 512);
        copy.setStateInformation (state.getData(), (int) state.getSize());
        waitFor ([&] { return copy.hasSample() && ! copy.getMultisampler().isLoading(); }, 60);
        check (copy.getMultisampler().getModel().zones == instrument.getModel().zones, "a project brings it all back");
        ed->setSize (1240, 865);
        panel.refresh();
        writeShot ("-multi-fromchops");

        {
            // Tracks: two more samples beside the chopper's, the first of them on screen; every pad plays its own.
            instrument.setEngine (chop::ms::Engine::Chopper);
            const int before = (int) proc.getTracks().size();
            proc.addTracks ({ files[4], files[6] });
            const auto settled = [&] {
                const auto t = proc.getTracks();
                return (int) t.size() == before + 2 && std::none_of (t.begin(), t.end(), [] (const auto& i) { return i.loading; })
                       && proc.getBusy() == FlayrChopProcessor::Busy::None && ! proc.isRendering();
            };
            waitFor (settled, 60);
            waitFor ([] { return false; }, 0.5);
            waitFor ([&] { return ! proc.isRendering(); }, 60);
            const auto tracks = proc.getTracks();
            check ((int) tracks.size() == before + 2 && proc.getSample() != nullptr && proc.getSample()->file == files[4],
                   "added samples are tracks beside the first, the first of them on screen");
            int onScreen = 0, others = 0, otherPad = -1;
            for (int i = 0; i < chop::kNumPads; ++i)
                if (proc.getPad (i).hasCue())
                {
                    if (proc.padOnScreen (i))
                        ++onScreen;
                    else if (++others, otherPad < 0)
                        otherPad = i;
                }
            std::printf ("tracks: %d, slices on screen %d, of the others %d\n", (int) tracks.size(), onScreen, others);
            check (onScreen > 0 && others > 0, "the new track is chopped onto empty pads, the others keep theirs");
            if (otherPad >= 0)
            {
                proc.triggerPadFromUI (otherPad, true);
                float peak = 0.0f;
                for (int b = 0; b < 20; ++b)
                {
                    block.clear();
                    proc.processBlock (block, none);
                    peak = juce::jmax (peak, block.getMagnitude (0, 512));
                }
                proc.triggerPadFromUI (otherPad, false);
                for (int b = 0; b < 40; ++b)
                    proc.processBlock (block, none);
                std::printf ("a pad of a track not on screen: %.3f\n", peak);
                check (peak > 0.05f, "a pad of a track not on screen plays");
            }
            if (e != nullptr)
                e->refreshAll();
            writeShot ("-tracks");
            check (proc.showTrack (tracks.front().id) && proc.getActiveTrack() == tracks.front().id, "a track goes back on screen");
            waitFor ([&] { return ! proc.isRendering(); }, 60);
            if (e != nullptr)
                e->refreshAll();
            writeShot ("-tracks-first");

            // A pad's own envelopes: a slow attack on one pad, the instrument's on the others.
            int pad = -1;
            for (int i = 0; i < chop::kNumPads && pad < 0; ++i)
                if (proc.getPad (i).hasCue() && proc.padOnScreen (i))
                    pad = i;
            auto early = [&] {
                proc.triggerPadFromUI (pad, true);
                float peak = 0.0f;
                for (int b = 0; b < 6; ++b)
                {
                    block.clear();
                    proc.processBlock (block, none);
                    peak = juce::jmax (peak, block.getMagnitude (0, 512));
                }
                proc.triggerPadFromUI (pad, false);
                for (int b = 0; b < 60; ++b)
                    proc.processBlock (block, none);
                return peak;
            };
            if (pad >= 0)
            {
                const float global = early();
                auto p = proc.getPad (pad);
                p.ownEnv = true;
                p.env.amp.attackMs = 2000.0f;
                p.env.cutoff = 400.0f;
                proc.setPad (pad, p);
                const float own = early();
                std::printf ("a pad's own envelopes, the first 64 ms: %.3f on the instrument's, %.3f on its own\n", global, own);
                check (global > 0.05f && own < global * 0.2f, "a pad plays its own envelopes");
                proc.selectedPad = pad;
                if (e != nullptr)
                {
                    e->openPadEnvelopes (true);
                    writeShot ("-pad-env");
                    e->openPadEnvelopes (false);
                }
                p.ownEnv = false;
                proc.setPad (pad, p);
                check (std::abs (early() - global) < 0.01f, "and the instrument's again once it follows them");

                // LFOs: how far the level of a held pad swings over half a second, block by block.
                auto swing = [&] {
                    proc.triggerPadFromUI (pad, true);
                    float lo = 1.0e9f, hi = 0.0f;
                    for (int b = 0; b < 48; ++b)
                    {
                        block.clear();
                        proc.processBlock (block, none);
                        if (b >= 4)
                        {
                            const float m = block.getRMSLevel (0, 0, 512);
                            lo = juce::jmin (lo, m);
                            hi = juce::jmax (hi, m);
                        }
                    }
                    proc.triggerPadFromUI (pad, false);
                    for (int b = 0; b < 60; ++b)
                        proc.processBlock (block, none);
                    return hi > 0.0f ? lo / hi : 1.0f;
                };
                auto setParam = [&] (const char* id, float value) {
                    auto* prm = proc.apvts.getParameter (id);
                    prm->setValueNotifyingHost (prm->convertTo0to1 (value));
                };
                const float still = swing();
                setParam ("lfoVolume", 100.0f);
                setParam ("lfoRate", 6.0f);
                const float globalLfo = swing();
                setParam ("lfoVolume", 0.0f);
                p = proc.getPad (pad);
                p.mods.lfo.to[chop::ms::ModVolume] = 1.0f;
                p.mods.lfo.rateHz = 6.0f;
                proc.setPad (pad, p);
                const float padLfo = swing();
                std::printf ("LFO on the volume, quietest block over loudest: %.2f without, %.2f the instrument's, %.2f the pad's\n", still, globalLfo, padLfo);
                check (still > 0.3f && globalLfo < 0.1f && padLfo < 0.1f, "the instrument's LFO and a pad's move its level");
                if (e != nullptr)
                {
                    e->openPadEnvelopes (true);
                    e->showModulators (true);
                    writeShot ("-pad-mods");
                    e->openPadEnvelopes (false);
                    setParam ("rndSelect", 60.0f);
                    setParam ("rndSync", 1.0f);
                    setParam ("lfoPitch", 8.0f);
                    e->setWorkspaceTab (1);
                    writeShot ("-global-mods");
                    e->showModulators (false);
                    e->setWorkspaceTab (0);
                    for (auto* id : { "rndSelect", "rndSync", "lfoPitch" })
                        setParam (id, 0.0f);
                }
                p.mods = {};
                proc.setPad (pad, p);

                // Each hit: its left and right levels, and how loud it starts.
                struct Hit { float left, right, early; };
                auto hit = [&] {
                    proc.triggerPadFromUI (pad, true);
                    Hit h { 0.0f, 0.0f, 0.0f };
                    for (int b = 0; b < 8; ++b)
                    {
                        block.clear();
                        proc.processBlock (block, none);
                        if (b == 0)
                            h.early = block.getRMSLevel (0, 0, 512);
                        h.left += block.getRMSLevel (0, 0, 512);
                        h.right += block.getRMSLevel (1, 0, 512);
                    }
                    proc.triggerPadFromUI (pad, false);
                    for (int b = 0; b < 60; ++b)
                        proc.processBlock (block, none);
                    return h;
                };
                setParam ("pan", -100.0f);
                const auto hard = hit();
                setParam ("pan", 0.0f);
                std::printf ("PAN all the way left: left %.3f, right %.3f\n", hard.left, hard.right);
                check (hard.left > 0.1f && hard.right < hard.left * 0.02f, "the instrument's PAN");

                setParam ("rndPan", 100.0f);
                setParam ("rndPerNote", 1.0f);
                setParam ("rndRate", 0.01f); // so that only PER NOTE can move it within a hit
                float lo = 1.0f, hi = -1.0f;
                bool steady = true;
                for (int i = 0; i < 8; ++i)
                {
                    const auto h = hit();
                    const float balance = (h.right - h.left) / juce::jmax (1.0e-6f, h.right + h.left);
                    lo = juce::jmin (lo, balance);
                    hi = juce::jmax (hi, balance);
                    steady = steady && std::isfinite (balance);
                }
                setParam ("rndPan", 0.0f);
                setParam ("rndPerNote", 0.0f);
                setParam ("rndRate", 4.0f);
                std::printf ("PER NOTE random pan, eight hits: balance from %.2f to %.2f\n", lo, hi);
                check (steady && hi - lo > 0.5f, "PER NOTE: every hit somewhere else");

                setParam ("msAttack", 200.0f);
                setParam ("spAttack", 100.0f);
                float quiet = 1.0e9f, loud = 0.0f;
                for (int i = 0; i < 8; ++i)
                {
                    const float early = hit().early;
                    quiet = juce::jmin (quiet, early);
                    loud = juce::jmax (loud, early);
                }
                std::printf ("+/- PER NOTE on the attack, eight hits' first 11 ms: %.3f to %.3f\n", quiet, loud);
                check (loud > quiet * 2.0f, "the envelopes differ from note to note");
                if (e != nullptr)
                {
                    e->setWorkspaceTab (1);
                    e->showSpread (true);
                    writeShot ("-global-spread");
                    e->showSpread (false);
                    e->setWorkspaceTab (0);
                }
                setParam ("spAttack", 0.0f);
                setParam ("msAttack", 1.0f);
            }
        }

        {
            // DISTRIBUTE, one key each: samples on the same keys each get one of their own, side by side.
            instrument.setEngine (chop::ms::Engine::Multisampler);
            auto zones = instrument.getModel().zones;
            for (auto& z : zones)
                z.key = { 60, 64, 0, 0 };
            for (const auto& z : zones)
                instrument.setZone (z);
            panel.distributeOneKeyEach (60);
            std::set<int> keys;
            bool single = true;
            for (const auto& z : instrument.getModel().zones)
            {
                keys.insert (z.key.lo);
                single = single && z.key.lo == z.key.hi && z.root == z.key.lo;
            }
            const auto& after = instrument.getModel().zones;
            std::printf ("one key each: %d samples on %d keys, %d to %d\n", (int) after.size(), (int) keys.size(),
                         keys.empty() ? -1 : *keys.begin(), keys.empty() ? -1 : *keys.rbegin());
            check (single && (int) keys.size() >= (int) after.size() - 2 && *keys.begin() == 60 && *keys.rbegin() - *keys.begin() + 1 == (int) keys.size(),
                   "DISTRIBUTE one key each: a key apiece, side by side from C");
        }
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
            // The GLOBAL tab now holds the step row: filled from a preset, so the shot shows steps.
            proc.applySequencePreset (4);
            proc.setSequenceRunning (false);
            for (const auto [step, chance] : { std::pair<int, int> { 4, 50 }, std::pair<int, int> { 10, 25 } }) // CHANCE shows in the corner
                if (auto st = proc.getStep (step); st.plays())
                {
                    st.chance = (uint8_t) chance;
                    proc.setStep (step, st);
                }
            e->refreshAll();
            e->setWorkspaceTab (1);
            writeShot ("-global");
            e->showModulators (true); // the LFO + RANDOM page, its scope included
            writeShot ("-global-lfo");
            {
                // The scope follows the wave and the rate: a saw at 8 Hz is eight ramps in its second.
                auto set = [&] (const char* id, float v) {
                    if (auto* prm = proc.apvts.getParameter (id))
                        prm->setValueNotifyingHost (prm->convertTo0to1 (v));
                };
                set ("lfoWave", 2.0f);
                set ("lfoRate", 8.0f);
                writeShot ("-global-lfo-saw");
                set ("lfoWave", 0.0f);
                set ("lfoRate", 2.0f);
            }
            e->showModulators (false);
            e->setWorkspaceTab (2);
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
                writeShot (juce::String ("-global-") + tag);
                e->setWorkspaceTab (2);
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
