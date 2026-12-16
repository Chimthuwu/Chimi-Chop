// Follow MIDI with the editor open (issue #7): MIDI note-ons arrive in processBlock as a host
// such as Ableton Live sends them, the message loop and the processor's timer run, and the
// pad settings panel the editor shows must follow the last pad played. Clicks still select.
// Built with the plug-in sources (see CMakeLists.txt); run by ctest.
#include "PluginEditor.h"
#include "SampleLoader.h"

#include <cstdio>
#include <set>
#include <string>

static int failures = 0;

static void check (bool ok, const std::string& what)
{
    std::printf ("  [%s] %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (! ok)
        ++failures;
}

static void pump (double seconds)
{
    const auto end = juce::Time::getMillisecondCounterHiRes() + seconds * 1000.0;
    while (juce::Time::getMillisecondCounterHiRes() < end)
        juce::MessageManager::getInstance()->runDispatchLoopUntil (5);
}

static juce::String expectedTitle (int pad)
{
    return "PAD " + juce::String::charToString ((juce::juce_wchar) ('A' + pad / chop::kPadsPerBank))
         + juce::String (pad % chop::kPadsPerBank + 1);
}

// Runs the message loop (and so the processor's 30 Hz timer) until `done`, up to 5 s: a cold CI
// runner can take longer than a fixed pump for the first timer tick. A short settle follows.
template <typename F> static void pumpUntil (F done)
{
    const auto t0 = juce::Time::getMillisecondCounterHiRes();
    while (! done() && juce::Time::getMillisecondCounterHiRes() - t0 < 5000.0)
        pump (0.02);
    pump (0.1);
}

// A few seconds of clicks, enough for the loader and the auto-chop.
static juce::File writeClicks (const juce::File& f, double seconds)
{
    const double sr = 48000.0;
    juce::AudioBuffer<float> buf (2, (int) (seconds * sr));
    buf.clear();
    for (int i = 0; i < buf.getNumSamples(); i += 24000)
        for (int j = 0; j < 200 && i + j < buf.getNumSamples(); ++j)
            for (int c = 0; c < 2; ++c)
                buf.setSample (c, i + j, 0.5f * (1.0f - j / 200.0f));
    f.deleteFile();
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::OutputStream> stream = std::make_unique<juce::FileOutputStream> (f);
    auto w = wav.createWriterFor (stream, juce::AudioFormatWriterOptions {}.withSampleRate (sr).withNumChannels (2).withBitsPerSample (16));
    if (w != nullptr)
        w->writeFromAudioSampleBuffer (buf, 0, buf.getNumSamples());
    return f;
}

static bool loadWaited (FlayrChopProcessor& proc, const juce::File& f)
{
    const auto before = proc.getSample();
    proc.loadFile (f);
    const auto t0 = juce::Time::getMillisecondCounterHiRes();
    while (proc.getSample() == before || proc.getBusy() != FlayrChopProcessor::Busy::None)
    {
        if (juce::Time::getMillisecondCounterHiRes() - t0 > 60000.0)
            return false;
        pump (0.02);
    }
    pump (0.05);
    return true;
}

// The pad settings panel's title, read off the editor's components ("PAD A4", or "N PADS").
static juce::String panelTitle (juce::Component& root)
{
    for (auto* c : root.getChildren())
    {
        if (auto* l = dynamic_cast<juce::Label*> (c))
            if (l->getText().startsWith ("PAD ") || l->getText().endsWith (" PADS"))
                return l->getText();
        if (const auto t = panelTitle (*c); t.isNotEmpty())
            return t;
    }
    return {};
}

static std::vector<ui::PadButton*> padButtons (juce::Component& root)
{
    std::vector<ui::PadButton*> r;
    for (auto* c : root.getChildren())
    {
        if (auto* b = dynamic_cast<ui::PadButton*> (c))
            r.push_back (b);
        const auto sub = padButtons (*c);
        r.insert (r.end(), sub.begin(), sub.end());
    }
    return r;
}

template <typename ComponentType>
static ComponentType* findComponent (juce::Component& root)
{
    for (auto* child : root.getChildren())
    {
        if (auto* wanted = dynamic_cast<ComponentType*> (child))
            return wanted;
        if (auto* nested = findComponent<ComponentType> (*child))
            return nested;
    }
    return nullptr;
}

static void checkBankResize (juce::AudioProcessorEditor& editor)
{
    auto* banks = findComponent<ui::PadBanks> (editor);
    auto* layout = banks != nullptr ? findComponent<juce::ComboBox> (*banks) : nullptr;
    check (layout != nullptr, "pad layout control found");
    if (layout == nullptr)
        return;

    const int savedLayout = banks->getLayoutPreference();
    const int savedBanks = banks->getVisibilityPreference();
    layout->setSelectedId ((int) ui::PadBanks::Layout::Single, juce::sendNotificationSync);
    layout->setSelectedId ((int) ui::PadBanks::Layout::Grid, juce::sendNotificationSync);
    const auto* limits = editor.getConstrainer();
    check (limits != nullptr, "editor resize constraints available");
    if (limits != nullptr)
    {
        editor.setBoundsConstrained (editor.getBounds().withSize (720, 480));
        const auto pads = padButtons (*banks);
        int shown = 0;
        for (auto* cell : pads)
        {
            const auto b = editor.getLocalArea (cell, cell->getLocalBounds());
            if (! b.isEmpty() && editor.getLocalBounds().contains (b) && cell->getParentComponent()->isVisible())
                ++shown;
        }
        check (shown == chop::kNumPads, "all 64 pads fit after shrinking the 2x2 layout to its minimum");
        check (editor.getHeight() >= limits->getMinimumHeight(), "resize honours the active layout's minimum height");
    }
    banks->restorePreferences (savedLayout, savedBanks);
}

static void click (ui::PadButton& b, bool additive = false)
{
    auto source = juce::Desktop::getInstance().getMainMouseSource();
    const juce::Point<float> at = b.getLocalBounds().getCentre().toFloat();
    const auto now = juce::Time::getCurrentTime();
    const auto modifiers = juce::ModifierKeys::leftButtonModifier | (additive ? juce::ModifierKeys::shiftModifier : 0);
    const juce::MouseEvent down (source, at, juce::ModifierKeys (modifiers), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                                 &b, &b, now, at, now, 1, false);
    const juce::MouseEvent up (source, at, juce::ModifierKeys(), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &b, &b, now, at, now, 1, false);
    b.mouseDown (down);
    b.mouseUp (up);
}

int main()
{
    std::setvbuf (stdout, nullptr, _IONBF, 0);
    juce::ScopedJuceInitialiser_GUI gui;
    const auto dir = juce::File::createTempFile ("flayr-chop-follow");
    dir.createDirectory();
    chop::setSampleLibraryFolderForTests (dir.getChildFile ("Samples")); // never the user's folders
    chop::setStemCacheRootForTests (dir.getChildFile ("stems"));
    {
        FlayrChopProcessor proc;
        proc.prepareToPlay (44100.0, 256);
        std::unique_ptr<juce::AudioProcessorEditor> ed (proc.createEditor());
        pump (0.1);

        // Ableton: notes land at sample offsets inside a block, sometimes several per block,
        // the processor runs on its own (here: this) thread between timer ticks.
        juce::AudioBuffer<float> buf (2, 256);
        auto block = [&] (std::vector<std::pair<int, int>> events) { // { pad, velocity } at increasing offsets
            juce::MidiBuffer midi;
            int at = 3;
            for (auto [pad, vel] : events)
            {
                midi.addEvent (juce::MidiMessage::noteOn (1, chop::kFirstPadNote + pad, (juce::uint8) vel), at);
                at += 40;
            }
            buf.clear();
            proc.processBlock (buf, midi);
        };

        std::printf ("Follow MIDI default: %d\n", (int) proc.followMidiUI);
        check (! proc.followMidiUI, "FOLLOW MIDI is off by default");
        proc.followMidiUI = true; // what follows is the behaviour with it on
        const std::pair<std::vector<std::pair<int, int>>, int> seq[] = {
            { { { 5, 100 } }, 5 },                     // one hit
            { { { 1, 90 }, { 12, 70 } }, 12 },         // two in a block: the last wins
            { { { 18, 127 } }, 18 },                   // a pad on bank B (C1 + 18)
            { { { 7, 0 } }, 18 },                      // velocity-0 note-on is a note-off: ignored
        };
        for (const auto& [events, want] : seq)
        {
            block (events);
            pumpUntil ([&] { return proc.selectedPad == want; }); // message loop + the processor's 30 Hz timer
            const auto title = panelTitle (*ed);
            std::printf ("  after MIDI: selected %d, panel '%s'\n", proc.selectedPad, title.toRawUTF8());
            check (proc.selectedPad == want && proc.getSelection() == std::vector<int> { want }
                       && title == expectedTitle (want),
                   "selection and settings panel follow the last note-on (" + expectedTitle (want).toStdString() + ")");
        }
        // Several blocks between two timer ticks.
        block ({ { 2, 100 } });
        block ({ { 9, 100 } });
        pumpUntil ([&] { return proc.selectedPad == 9; });
        check (proc.selectedPad == 9 && panelTitle (*ed) == expectedTitle (9), "last of several blocks wins");

        // A mouse click on a pad still selects it.
        auto pads = padButtons (*ed);
        std::printf ("  %d pad buttons on screen, bank %d\n", (int) pads.size(), proc.bank);
        if (pads.size() >= 4)
        {
            click (*pads[3]);
            pump (0.1);
            const int want = pads[3]->index();
            std::printf ("  after click: selected %d, panel '%s'\n", proc.selectedPad, panelTitle (*ed).toRawUTF8());
            check (proc.selectedPad == want && panelTitle (*ed) == expectedTitle (want), "click selects and shows the pad");
        }
        else
        {
            check (false, "pad buttons found");
        }

        check (pads.size() == chop::kNumPads, "each fixed bank has its own sixteen pads");
        if (pads.size() == chop::kNumPads)
        {
            const int bankBefore = proc.bank;
            const int padC = 2 * chop::kPadsPerBank + 8;
            const int padD = 3 * chop::kPadsPerBank + 1;
            proc.bank = 2;
            click (*pads[(size_t) padC]);
            click (*pads[(size_t) padD], true);
            // Shift-click selects every pad from the last one clicked to this one, across banks.
            std::vector<int> range;
            for (int i = padC; i <= padD; ++i)
                range.push_back (i);
            check (proc.bank == 2 && proc.selectedPad == padD && proc.getSelection() == range,
                   "cross-bank shift-click selects the whole range and keeps the keyboard bank, with absolute pad indices");
            check (! proc.getPad (padC).hasCue() && ! proc.getPad (padD).hasCue(), "empty clicks add no cues");
            check (! ed->keyPressed (juce::KeyPress ('R', {}, 'r')), "R does nothing on an empty selection");
            proc.bank = bankBefore;
        }

        // Off: MIDI no longer moves the selection.
        proc.followMidiUI = false;
        const int before = proc.selectedPad;
        block ({ { 11, 100 } });
        pump (0.1);
        std::printf ("  follow off: selected %d, panel '%s'\n", proc.selectedPad, panelTitle (*ed).toRawUTF8());
        check (proc.selectedPad == before, "with FOLLOW MIDI off the selection stays");

        // Saved and restored with the project, both ways.
        for (const bool on : { false, true })
        {
            proc.followMidiUI = on;
            juce::MemoryBlock st;
            proc.getStateInformation (st);
            FlayrChopProcessor other;
            other.followMidiUI = ! on;
            other.setStateInformation (st.getData(), (int) st.getSize());
            // A restore goes through the loader worker; its result lands on a timer tick.
            const auto t0 = juce::Time::getMillisecondCounterHiRes();
            do
                pump (0.05);
            while (other.getBusy() != FlayrChopProcessor::Busy::None && juce::Time::getMillisecondCounterHiRes() - t0 < 60000);
            pump (0.05);
            check (other.followMidiUI == on, std::string ("FOLLOW MIDI ") + (on ? "on" : "off") + " survives save and restore");
        }
        checkBankResize (*ed);

        // Two tracks chopped beside each other: entering MULTI brings in each track's slices,
        // not only the first track's.
        if (auto* editor = dynamic_cast<FlayrChopEditor*> (ed.get()))
        {
            const auto first = writeClicks (dir.getChildFile ("first.wav"), 5.0);
            const auto second = writeClicks (dir.getChildFile ("second.wav"), 4.0);
            auto& panel = editor->getMultiPanel();
            auto zoneFiles = [&] {
                std::set<juce::String> names;
                const auto& model = proc.getMultisampler().getModel();
                for (const auto& z : model.zones)
                    for (const auto& a : model.assets)
                        if (a.id == z.asset)
                            names.insert (juce::File (juce::String (a.path)).getFileName());
                return names;
            };
            check (loadWaited (proc, first), "multi tracks: the first track loads");
            panel.startFromChops();
            pump (0.1);
            check (loadWaited (proc, second) && proc.getTracks().size() == 2, "multi tracks: the second is beside the first");
            panel.startFromChops();
            pump (0.1);
            const auto files = zoneFiles();
            check (files.count ("first.wav") > 0 && files.count ("second.wav") > 0,
                   "MULTI shows both tracks' slices, not only the first track's");
            const auto zoneCount = proc.getMultisampler().getModel().zones.size();
            panel.startFromChops();
            check (zoneCount > 0 && proc.getMultisampler().getModel().zones.size() == zoneCount,
                   "entering MULTI again adds no duplicate zones");

            // The assignment service: a batch onto the pad grid fills empty pads in order, and
            // assigning the same file again reuses its one asset instead of importing a copy.
            const auto third = writeClicks (dir.getChildFile ("third.wav"), 3.0);
            std::vector<int> empty;
            for (int i = 40; i < chop::kNumPads && empty.size() < 2; ++i)
                if (! proc.getPad (i).hasCue())
                    empty.push_back (i);
            check (empty.size() == 2, "assign: two empty pads to fill");
            if (empty.size() == 2)
            {
                panel.assignToPads ({ first.getFullPathName(), third.getFullPathName() }, empty[0]);
                pump (0.1);
                auto assetOnPad = [&] (int pad) {
                    const auto& model = proc.getMultisampler().getModel();
                    const int note = proc.getPadNote (pad);
                    for (const auto& z : model.zones)
                        if (z.key.lo == note && z.key.hi == note)
                            for (const auto& a : model.assets)
                                if (a.id == z.asset)
                                    return juce::File (juce::String (a.path)).getFileName();
                    return juce::String();
                };
                check (assetOnPad (empty[0]) == "first.wav" && assetOnPad (empty[1]) == "third.wav",
                       "assignToPads fills empty pads in order from the first");
                panel.assignToPad ({ third.getFullPathName() }, empty[1]);
                pump (0.1);
                int thirdAssets = 0;
                for (const auto& a : proc.getMultisampler().getModel().assets)
                    if (juce::String (a.path) == third.getFullPathName())
                        ++thirdAssets;
                check (thirdAssets == 1, "assigning the same file again reuses its asset (" + std::to_string (thirdAssets) + " copies)");
            }
        }
        ed.reset();
        pump (0.05);
    }
    dir.deleteRecursively();
    std::printf ("follow_midi_host_test: %d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
