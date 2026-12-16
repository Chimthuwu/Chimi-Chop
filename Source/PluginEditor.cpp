#include "PluginEditor.h"

using namespace chop;

namespace
{
constexpr int minimumEditorWidth = 1040;
constexpr int minimumWaveformHeight = 128; // the waveform shrinks first: the controls below it never clip
// Maximum space used by the margins, transport, analysis, waveform toolbar and overview.
constexpr int editorHeaderAndOverview = ui::TransportBar::barHeight + 186;
constexpr int multiHeaderHeight = ui::TransportBar::barHeight + 38; // the bar, the gaps and the margins

// Drops can carry several items (some hosts add companion files); the first audio file wins. Text
// drags come from anywhere (a web page, a chat), and the check runs while the drag only hovers, so
// their paths get the same guard as project paths before anything is checked on disk: a hovering
// \\host\share\a.wav must not make Windows connect (and send the user's credentials) to host.
juce::Array<juce::File> audioFiles (const juce::StringArray& items, bool fromText, int most = 1 << 30)
{
    juce::Array<juce::File> out;
    for (auto item : items)
    {
        item = item.trim().unquoted();
        if (item.startsWithIgnoreCase ("file://"))
        {
            if (fromText && ! item.startsWithIgnoreCase ("file:///"))
                continue; // file://host/... names another machine
            item = juce::URL (item).getLocalFile().getFullPathName();
        }
        if (! juce::File::isAbsolutePath (item) || (fromText && ! chop::isSafeProjectPath (item)))
            continue;
        const juce::File f (item);
        if (chop::isAudioFile (f) && f.existsAsFile() && out.size() < most)
            out.addIfNotAlreadyThere (f);
    }
    return out;
}

juce::File firstAudioFile (const juce::StringArray& items, bool fromText)
{
    for (auto item : items)
    {
        item = item.trim().unquoted();
        if (item.startsWithIgnoreCase ("file://"))
        {
            if (fromText && ! item.startsWithIgnoreCase ("file:///"))
                continue; // file://host/... names another machine
            item = juce::URL (item).getLocalFile().getFullPathName();
        }
        if (! juce::File::isAbsolutePath (item) || (fromText && ! chop::isSafeProjectPath (item)))
            continue;
        const juce::File f (item);
        if (chop::isAudioFile (f) && f.existsAsFile())
            return f;
    }
    return {};
}

bool focusIsEditingText()
{
    for (auto* c = juce::Component::getCurrentlyFocusedComponent(); c != nullptr; c = c->getParentComponent())
    {
        if (dynamic_cast<juce::TextEditor*> (c) != nullptr)
            return true;
        if (const auto* label = dynamic_cast<juce::Label*> (c); label != nullptr && label->isBeingEdited())
            return true;
    }
    return false;
}

bool repitchKeyDown()
{
    return juce::KeyPress::isKeyCurrentlyDown (juce::KeyPress::numberPadMultiply)
        || juce::KeyPress::isKeyCurrentlyDown ('*');
}

juce::PropertiesFile::Options uiPreferences (const juce::String& name)
{
    juce::PropertiesFile::Options options;
    options.applicationName = name;
    options.folderName = "ChimChops";
    options.filenameSuffix = ".settings";
    return options;
}

juce::PropertiesFile::Options bankPreferences (int bank)
{
    return uiPreferences ("Bank " + juce::String::charToString ('A' + bank));
}
} // namespace

class FlayrChopEditor::FloatingBank final : public juce::DocumentWindow
{
public:
    FloatingBank (FlayrChopEditor& editor, int bank)
        : DocumentWindow ("ChimiChop - Bank " + juce::String::charToString ('A' + bank),
                          ui::bg, closeButton),
          grid (editor.proc, bank), owner (editor), bankIndex (bank)
    {
        setUsingNativeTitleBar (false);
        setTitleBarHeight (26);
        setTitleBarTextCentred (false);
        setLookAndFeel (&owner.lnf);
        setContentNonOwned (&grid, false);
        setResizable (true, true);
        setResizeLimits (300, 265, 1000, 920);
        setWantsKeyboardFocus (true);

        auto& top = grid.headerAction();
        top.setButtonText ("Always on Top");
        top.setClickingTogglesState (true);
        top.onClick = [this] {
            setAlwaysOnTop (grid.headerAction().getToggleState());
            updatePin();
            savePreferences();
        };
        grid.visibilityAction().setButtonText ("Reattach");
        grid.visibilityAction().setTitle ("Reattach " + grid.getTitle() + " to the main workspace");
        grid.visibilityAction().onClick = [this] { closeButtonPressed(); };
        grid.onChanged = [&editor] { editor.refreshAll(); };
        grid.findDropTarget = [&editor] (auto point) { return editor.padAtScreen (point); };
        grid.onHoverPad = [&editor] (int pad) { editor.highlightDropTarget (pad); };
        grid.onDragOut = [&editor] (const auto& e) { editor.exportDrag (e); };

        juce::PropertiesFile preferences (bankPreferences (bank));
        const auto saved = juce::Rectangle<int>::fromString (preferences.getValue ("bounds"));
        if (saved.getWidth() >= 300 && saved.getWidth() <= 1000 && saved.getHeight() >= 265 && saved.getHeight() <= 920
            && hasVisibleTitle (saved))
            setBounds (saved);
        else
            positionNearEditor();

        const bool onTop = preferences.getBoolValue ("alwaysOnTop");
        setAlwaysOnTop (onTop);
        updatePin();
    }

    ~FloatingBank() override
    {
        savePreferences();
        clearContentComponent();
        setLookAndFeel (nullptr);
    }

    void showBank()
    {
        if (! hasVisibleTitle (getBounds()))
            positionNearEditor();
        setVisible (true);
        toFront (true);
        grid.refresh();
    }

    void closeButtonPressed() override
    {
        savePreferences();
        setVisible (false);
        owner.reattachBank (bankIndex);
    }

    bool keyPressed (const juce::KeyPress& key) override
    {
        return owner.keyPressed (key) || DocumentWindow::keyPressed (key);
    }

    bool keyStateChanged (bool isKeyDown) override
    {
        return owner.keyStateChanged (isKeyDown) || DocumentWindow::keyStateChanged (isKeyDown);
    }

    ui::PadGrid grid;

private:
    void positionNearEditor()
    {
        centreAroundComponent (&owner, 394, 342);
        const auto offset = getBounds().translated (32 * bankIndex, 32 * bankIndex);
        if (hasVisibleTitle (offset))
            setBounds (offset);
    }

    void updatePin()
    {
        auto& pin = grid.headerAction();
        pin.setToggleState (isAlwaysOnTop(), juce::dontSendNotification);
        pin.setTooltip (isAlwaysOnTop() ? "Always on Top: On" : "Always on Top: Off");
        pin.setDescription (pin.getTooltip());
    }

    static bool hasVisibleTitle (juce::Rectangle<int> bounds)
    {
        for (const auto& display : juce::Desktop::getInstance().getDisplays().displays)
        {
            const auto visible = display.userBounds.getIntersection (bounds.withHeight (30).toFloat());
            if (visible.getWidth() >= 160 && visible.getHeight() >= 24)
                return true;
        }
        return false;
    }

    void savePreferences() const
    {
        if (! hasVisibleTitle (getBounds()))
            return;
        juce::PropertiesFile preferences (bankPreferences (bankIndex));
        preferences.setValue ("bounds", getBounds().toString());
        preferences.setValue ("alwaysOnTop", isAlwaysOnTop());
        preferences.saveIfNeeded();
    }

    FlayrChopEditor& owner;
    const int bankIndex;
    juce::TooltipWindow tooltips { this };
};

//==============================================================================
FlayrChopEditor::FlayrChopEditor (FlayrChopProcessor& owner) : AudioProcessorEditor (owner), proc (owner)
{
    setLookAndFeel (&lnf);

    addAndMakeVisible (transport);
    transport.onLoad = [this] { if (keymapOpen) multi.chooseFiles(); else choosFile(); };
    transport.onExport = [this] { showExportMenu(); };
    transport.onKit = [this] { showKitMenu(); };
    transport.onPlayToggle = [this] { togglePlay(); };
    transport.onUndo = [this] { if (keymapOpen) multi.undo(); else proc.undo(); refreshAll(); };
    transport.onRedo = [this] { if (keymapOpen) multi.redo(); else proc.redo(); refreshAll(); };
    transport.onCancel = [this] { proc.cancelWork(); };

    addAndMakeVisible (analysis);
    analysis.onChanged = [this] { refreshAll(); };

    addAndMakeVisible (wave);
    addAndMakeVisible (overview);
    wave.onViewChanged = [this] { overview.invalidateBase(); };
    wave.onSelectionChanged = [this] { refreshAll(); };

    pads.onChanged = [this] { refreshAll(); };
    pads.onOpenBank = [this] (int bank) { openFloatingBank (bank); };
    pads.onDragOut = [this] (const juce::MouseEvent& e) { exportDrag (e); };
    pads.findDropTarget = wave.findDropTarget = [this] (auto point) { return padAtScreen (point); };
    pads.onHoverPad = wave.onHoverPad = [this] (int pad) { highlightDropTarget (pad); };

    inspector.onAssignRange = [this] (int pad) { wave.assignRange (pad); };
    inspector.onChanged = [this] { refreshAll(); };
    global.onChanged = [this] { refreshAll(); };
    global.onRunChop = [this] { runChop(); };
    inspector.onFxModeChanged = [this] { workspace.setTab (workspace.getTab()); };
    globalShaping.onChanged = [this] { refreshAll(); };
    globalShaping.onDragOut = [this] { dragSequence(); };
    stems.onHeightChanged = [this] { resized(); };

    // The right-hand workspace hosts the three contextual sections; the editor only switches tabs.
    addAndMakeVisible (workspace);
    workspace.onTabChanged = [this] { refreshAll(); };
    workspace.setGlobalPage (&globalShaping); // one instrument: its envelopes, LFO and random, in either view
    workspace.setPadEnvelopePage (&padEnvelopes);
    padEnvelopes.onChanged = [this] { inspector.refresh(); };

    addAndMakeVisible (waveTools);
    addChildComponent (trackTabs);
    trackTabs.onChanged = [this] { wave.viewLen = 0.0; refreshAll(); };
    trackTabs.onChooseFiles = [this] { choosFile(); };
    waveTools.onZoomOut = [this] { wave.zoomAround (proc.getPlayhead(), 2.0); };
    waveTools.onZoomIn = [this] { wave.zoomAround (proc.getPlayhead(), 0.5); };
    waveTools.onFit = [this] {
        wave.resetView();
        overview.invalidateBase();
        refreshAll();
    };
    waveTools.onNudgeLeft = [this] { nudgeSelection (-1, juce::ModifierKeys::currentModifiers.isShiftDown()); };
    waveTools.onNudgeRight = [this] { nudgeSelection (1, juce::ModifierKeys::currentModifiers.isShiftDown()); };
    waveTools.onSelectAll = [this] {
        proc.selectAll (-1);
        refreshAll();
    };
    waveTools.onDelete = [this] { deleteSelection(); };
    waveTools.onClear = [this] (int choice) {
        std::vector<int> which;
        for (int i = 0; i < kNumPads; ++i)
            if ((choice == 0 && i / kPadsPerBank == proc.bank) || choice == 1
                || (choice == 2 && ! proc.getPad (i).favorite))
                which.push_back (i);
        proc.deletePads (which);
        refreshAll();
    };
    waveTools.onSnapChanged = [this] { proc.snapUI = waveTools.isSnapOn(); };
    waveTools.onViewChanged = [this] (bool stemsView) {
        wave.setStemView (stemsView);
        refreshAll();
    };

    // The YT button swaps the waveform for a YouTube browser; a grabbed track loads like a drop.
    addChildComponent (youtubePanel);
    youtubePanel.onClose = [this] { setYouTubeOpen (false); };
    youtubePanel.onLoaded = [this] (const juce::File& file) {
        proc.loadFile (file);
        refreshAll();
    };
    transport.onYouTube = [this] { setYouTubeOpen (! youtubeOpen); }; // the button toggles the view

    addChildComponent (multi);
    multi.onPadsChanged = [this] {
        pads.refresh();
        for (const auto& bank : floatingBanks)
            if (bank != nullptr && bank->isShowing())
                bank->grid.refresh();
        inspector.refresh();
    };
    transport.onView = [this] (bool useKeymap) { setKeymapView (useKeymap); };
    multi.onEditSlice = [this] (int pad) {
        // The same slice, in the waveform it was chopped from: cues edited there reach the zone
        // through the pads (followPads), so both views keep showing one region.
        proc.showTrack (proc.trackOfPad (pad));
        proc.select (pad, false);
        setKeymapView (false);
        refreshAll();
    };
    transport.onInit = [this] {
        juce::PopupMenu m;
        m.addItem (1, "Init the plug-in (clear tracks, pads, the step row and the multisampler)");
        const auto safe = juce::Component::SafePointer<FlayrChopEditor> (this);
        m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&transport),
                         [safe] (int r) {
                             if (r != 1 || safe == nullptr)
                                 return;
                             for (int& note : safe->heldNotes)
                                 if (const int n = std::exchange (note, -1); n >= 0)
                                     safe->proc.triggerFromUI (n, false);
                             safe->heldKeys.reset();
                             if (! safe->proc.initialise())
                                 return;
                             safe->setYouTubeOpen (false);
                             safe->setPadFxOpen (false);
                             safe->openPadEnvelopes (false);
                             safe->setAppearanceOpen (false);
                             safe->setWorkspaceTab (0);
                             safe->wave.resetView();
                             safe->refreshAll();
                             safe->syncView();
                         });
    };

    addChildComponent (appearance);
    appearance.onChanged = [this] { applyTheme(); };
    appearance.onDismissed = [this] { appearanceOpen = false; };
    transport.onAppearance = [this] { setAppearanceOpen (! appearanceOpen); };

    lnf.setTheme (proc.theme);

    heldNotes.fill (-1);
    juce::PropertiesFile preferences (uiPreferences ("Pad Workspace"));
    pads.restorePreferences (preferences.getIntValue ("layout", (int) ui::PadBanks::Layout::TwoBanks),
                             preferences.getIntValue ("banks", 0b0011));
    proc.addChangeListener (this);
    setResizable (true, true);
    setWantsKeyboardFocus (true); // pads on the computer keyboard, space to play, arrows to nudge
    // The saved bank layout (2x2, All Banks) can need more height than the default: open at a size
    // that already fits it, so a host that ignores later size-limit changes never clips the pads.
    {
        constexpr int defaultWidth = 1240;
        const int needed = editorHeaderAndOverview + minimumWaveformHeight
                           + workspace.minimumHeightForWidth (defaultWidth - 28);
        setSize (defaultWidth, juce::jmax (890, needed));
    }
    refreshAll();
    wave.resetView();
    syncView();
    startTimerHz (30);
}

FlayrChopEditor::~FlayrChopEditor()
{
    stopTimer();
    proc.removeChangeListener (this);
    for (auto& bank : floatingBanks)
        bank.reset();
    juce::PropertiesFile preferences (uiPreferences ("Pad Workspace"));
    preferences.setValue ("layout", pads.getLayoutPreference());
    preferences.setValue ("banks", pads.getVisibilityPreference());
    preferences.saveIfNeeded();
    for (int note : heldNotes)
        if (note >= 0)
            proc.triggerFromUI (note, false);
    setLookAndFeel (nullptr);
}

//==============================================================================
void FlayrChopEditor::openFloatingBank (int bank)
{
    auto& window = floatingBanks[(size_t) bank];
    if (window == nullptr)
        window = std::make_unique<FloatingBank> (*this, bank);
    if (! window->isVisible())
        pads.setDetached (bank, true);
    window->showBank();
}

void FlayrChopEditor::reattachBank (int bank)
{
    pads.setDetached (bank, false);
    // A native close handler or a button inside the window is still on the stack.
    juce::MessageManager::callAsync ([editor = juce::Component::SafePointer<FlayrChopEditor> (this), bank] {
        if (editor == nullptr)
            return;
        auto& window = editor->floatingBanks[(size_t) bank];
        if (window != nullptr && ! window->isVisible())
            window.reset();
    });
}

void FlayrChopEditor::unfloatBank (int bank)
{
    if (auto& window = floatingBanks[(size_t) bank]; window != nullptr)
        window->closeButtonPressed();
}

juce::Image FlayrChopEditor::floatingBankImage (int bank)
{
    auto& window = floatingBanks[(size_t) bank];
    return window != nullptr ? window->createComponentSnapshot (window->getLocalBounds()) : juce::Image();
}

int FlayrChopEditor::padAtScreen (juce::Point<int> point) const
{
    auto* target = juce::Desktop::getInstance().findComponentAt (point);
    for (const auto& window : floatingBanks)
        if (window != nullptr && window->isVisible()
            && (target == window.get() || window->isParentOf (target)))
            return window->grid.padAtScreen (point);
    if (appearanceOpen && appearance.getScreenBounds().contains (point))
        return -1;
    return pads.padAtScreen (point);
}

void FlayrChopEditor::highlightDropTarget (int pad)
{
    pads.setDropTarget (pad);
    for (const auto& bank : floatingBanks)
        if (bank != nullptr)
            bank->grid.setDropTarget (pad);
}

void FlayrChopEditor::refreshAll()
{
    transport.refresh();
    analysis.refresh();
    stems.refresh();
    pads.refresh();
    for (const auto& bank : floatingBanks)
        if (bank != nullptr && bank->isShowing())
            bank->grid.refresh();
    inspector.setRangeAvailable (wave.hasRange());
    inspector.refresh();
    global.refresh();
    globalShaping.refresh();

    if (proc.hasSample())
    {
        if (wave.viewLen <= 0.0)
            wave.resetView();
    }
    else
    {
        wave.viewLen = 0.0;
    }

    if (proc.theme.version() != lastThemeVersion)
        applyTheme();
    else
        appearance.refreshFromTheme();

    // STEMS is only meaningful once the track really has separated stems; otherwise fall back to MIX.
    const bool canShowStems = proc.numStems() > 0;
    if (! canShowStems && wave.isStemView())
        wave.setStemView (false);
    waveTools.setViewButtons (canShowStems, wave.isStemView());
    waveTools.setSnap (proc.snapUI);
    trackTabs.refresh();
    overview.setVisible (proc.hasSample() && ! keymapOpen); // no hollow navigation strip before a track exists
    workspace.refresh();
    resized();

    wave.invalidateBase();
    overview.invalidateBase();
    repaint();
}

void FlayrChopEditor::applyTheme()
{
    lastThemeVersion = proc.theme.version();
    lnf.setTheme (proc.theme);
    sendLookAndFeelChange();
    for (const auto& bank : floatingBanks)
        if (bank != nullptr)
            bank->sendLookAndFeelChange();
    appearance.refreshFromTheme();
    stems.refresh(); // fader and channel colours come from the theme
    wave.invalidateBase();
    overview.invalidateBase();
    for (auto* c : getChildren())
        c->repaint();
    repaint();
}

void FlayrChopEditor::setAppearanceOpen (bool shouldBeOpen)
{
    appearanceOpen = shouldBeOpen;
    appearance.setPanelVisible (appearanceOpen);
    if (appearanceOpen)
        appearance.toFront (false);
    resized();
}

void FlayrChopEditor::setYouTubeOpen (bool shouldBeOpen)
{
    if (youtubeOpen == shouldBeOpen)
        return;

    youtubeOpen = shouldBeOpen;

    if (appearanceOpen)
        setAppearanceOpen (false);

    if (youtubeOpen)
        youtubePanel.open();
    else
        youtubePanel.close();

    transport.setYouTubeOpen (youtubeOpen);

    resized();
    repaint();
    grabKeyboardFocus();
}

// The two views of the one instrument. Switching view never changes what sounds: the pads keep
// playing under the keymap, and the mappings keep playing under the pads.
void FlayrChopEditor::setKeymapView (bool on)
{
    if (on == keymapOpen)
        return;
    if (on)
    {
        setYouTubeOpen (false);
        for (auto& note : heldNotes)
            if (const int n = std::exchange (note, -1); n >= 0)
                proc.triggerFromUI (n, false);
        heldKeys.reset();
    }
    keymapOpen = on;
    proc.setKeymapView (on);
    multi.setActive (on);
    transport.setKeymapView (on);
    workspace.setTab (ui::WorkspacePanel::Tab::Pad);
    // The keymap needs more height than the waveform: grow the window if the screen has room.
    resized();
    if (const auto* display = juce::Desktop::getInstance().getDisplays().getDisplayForRect (getScreenBounds()); display != nullptr && getHeight() < lastMinimumHeight)
        setSize (getWidth(), juce::jmin (lastMinimumHeight, display->userArea.getHeight() - 40));
    if (on)
        multi.startFromChops(); // each track's slices, brought in once
    refreshAll();
}

void FlayrChopEditor::syncView()
{
    // A restored project can change the saved engine under us: adopt its view once. The view
    // buttons no longer touch the engine, so this only fires on an external change.
    const auto engine = proc.getMultisampler().getEngine();
    if (engineSeen && engine == seenEngine)
        return;
    seenEngine = engine;
    engineSeen = true;
    setKeymapView (engine == ms::Engine::Multisampler);
}

void FlayrChopEditor::timerCallback()
{
    syncView(); // a project can change it too
    if (keymapOpen)
        multi.tick();
    releasePadKeys();
    if (! juce::KeyPress::isKeyCurrentlyDown ('R'))
        reverseKeyHeld = false;
    if (! repitchKeyDown())
        repitchKeyHeld = false;

    // Pad glow follows the voices.
    std::array<float, kNumPads> levels {};
    std::vector<std::pair<int, double>> voices;
    voices.reserve (proc.sampler.views.size());
    for (const auto& v : proc.sampler.views)
    {
        const int p = v.pad.load();
        voices.push_back ({ p, v.sourceSec.load() });
        if (juce::isPositiveAndBelow (p, kNumPads))
            levels[(size_t) p] = juce::jmax (levels[(size_t) p], v.level.load());
    }
    pads.updateLevels (levels);
    for (const auto& bank : floatingBanks)
        if (bank != nullptr)
            bank->grid.updateLevels (levels);

    // Only the moving columns of the waveform and overview are repainted.
    const double playhead = proc.hasSample() ? proc.getPlayhead() : -1.0;
    wave.updateTransport (playhead, voices);
    overview.updateTransport (playhead, voices);
    if (proc.hasSample())
    {
        transport.updatePosition (playhead, proc.getSample()->lengthSec());

        // While the music is playing and the waveform is zoomed in, page the view along with the
        // playhead. Static content changes only when a page turn actually happens.
        const auto* sample = proc.getSample();
        const bool moving = proc.isPlaying() || proc.sampler.followVoice.load() >= 0;
        if (moving && wave.viewLen < sample->lengthSec() - 1e-6
            && (playhead > wave.viewStart + wave.viewLen * 0.92 || playhead < wave.viewStart))
        {
            wave.viewStart = playhead - wave.viewLen * 0.08;
            wave.clampView();
            wave.invalidateBase();
            overview.invalidateBase();
        }
    }

    transport.refresh();
    analysis.updateDynamic();
    globalShaping.tick();

    // Structural changes (a load finishing, stems arriving, background work starting) do a full
    // refresh; ordinary playback ticks do not.
    if (proc.getSample() != lastSample || proc.numStems() != lastStemCount || proc.getBusy() != lastBusy)
    {
        const bool sampleChanged = proc.getSample() != lastSample;
        lastSample = proc.getSample();
        lastStemCount = proc.numStems();
        lastBusy = proc.getBusy();
        if (sampleChanged)
        {
            wave.viewLen = 0.0;
            wave.clearRange();
        }
        refreshAll();
    }
}

//==============================================================================
void FlayrChopEditor::paint (juce::Graphics& g)
{
    g.fillAll (ui::bg);
}

void FlayrChopEditor::paintOverChildren (juce::Graphics& g)
{
    if (! fileHover || keymapOpen) // the map shows its own drop target
        return;
    g.setColour (proc.theme.accent().withAlpha (0.10f));
    g.fillRect (getLocalBounds());
    g.setColour (proc.theme.accent());
    g.drawRect (getLocalBounds(), 2);
    g.setFont (ui::font (21.0f, true));
    g.setColour (ui::text);
    const int target = hoverPad >= 0 ? hoverPad : proc.selectedPad;
    g.drawText (proc.hasSample() ? "Drop to add to pad " + ui::padLabel (target) + " (round robin)" : juce::String ("Drop to load"), getLocalBounds(), juce::Justification::centred);
}

void FlayrChopEditor::resized()
{
    // Size the constraint against the narrowest supported layout so it remains valid during a drag.
    const int workspaceMinimum = workspace.minimumHeightForWidth (minimumEditorWidth - 28);
    const int minimumHeight = keymapOpen ? multiHeaderHeight + ui::MultiPanel::minimumHeight + workspaceMinimum
                                        : editorHeaderAndOverview + minimumWaveformHeight + workspaceMinimum;
    if (minimumHeight != lastMinimumHeight)
    {
        // Applying the constraint may call resized() again when changing to a taller layout.
        lastMinimumHeight = minimumHeight;
        setResizeLimits (minimumEditorWidth, minimumHeight, 2000, 1400);
    }

    const bool compact = getWidth() < 1120 || getHeight() < 720;

    auto r = getLocalBounds().reduced (compact ? 10 : 14);

    // Header: identity and source on the left, transport in the middle, actions on the right.
    transport.setBounds (r.removeFromTop (ui::TransportBar::barHeight));
    r.removeFromTop (8);

    // The multisampler takes the place of the track and its waveform; the pads and tabs stay.
    multi.setVisible (keymapOpen);
    analysis.setVisible (! keymapOpen);
    workspace.setVisible (true);
    if (keymapOpen)
    {
        const int gapBelow = compact ? 8 : 10;
        const int lowerHeight = juce::jmax (workspace.minimumHeightForWidth (r.getWidth()),
                                            juce::jmin (r.getHeight() * 44 / 100, r.getHeight() - ui::MultiPanel::minimumHeight - gapBelow));
        workspace.setBounds (r.removeFromBottom (lowerHeight));
        r.removeFromBottom (gapBelow);
        multi.setBounds (r);
    }

    // Musical context, in its own readable band.
    analysis.setBounds (r.removeFromTop (compact ? 62 : 64));
    r.removeFromTop (8);

    const int workspaceGap = compact ? 8 : 10;
    const int toolsHeight = compact ? 30 : 34;
    const int toolsGap = compact ? 4 : 6;
    const int overviewHeight = proc.hasSample() ? (compact ? 20 : 24) : 0;
    const int waveMinimum = minimumWaveformHeight + workspaceGap + toolsHeight + toolsGap
                            + (overviewHeight > 0 ? overviewHeight + 4 : 0);
    const int preferredLower = juce::jmin (r.getHeight() * 47 / 100, r.getHeight() - waveMinimum);
    const int lowerHeight = juce::jmax (workspace.minimumHeightForWidth (r.getWidth()), preferredLower);
    const auto lower = r.removeFromBottom (lowerHeight);
    r.removeFromBottom (workspaceGap);

    const auto sourceArea = r; // the toolbar, waveform and overview: what the YouTube panel replaces

    // The tracks: taken from the waveform's height, so the window needs no more room.
    const bool tabsShown = ! proc.getTracks().empty();
    trackTabs.setBounds (tabsShown ? r.removeFromTop (ui::TrackTabs::height) : juce::Rectangle<int>());
    if (tabsShown)
        r.removeFromTop (4);
    waveTools.setBounds (r.removeFromTop (toolsHeight));
    r.removeFromTop (toolsGap);

    // No navigation strip is reserved before a track exists, so the empty canvas keeps its height.
    if (proc.hasSample())
    {
        overviewArea = r.removeFromBottom (overviewHeight);
        r.removeFromBottom (4);
    }
    else
    {
        overviewArea = {};
    }
    wave.setBounds (r);
    overview.setBounds (overviewArea);
    if (! keymapOpen)
        workspace.setBounds (lower);

    wave.setVisible (! youtubeOpen && ! keymapOpen);
    waveTools.setVisible (! youtubeOpen && ! keymapOpen);
    trackTabs.setVisible (! youtubeOpen && ! keymapOpen && tabsShown);
    overview.setVisible (! youtubeOpen && ! keymapOpen && proc.hasSample());
    youtubePanel.setVisible (youtubeOpen);
    youtubePanel.setBounds (youtubeOpen ? sourceArea : juce::Rectangle<int>());

    // The appearance popover floats under the cog, inside the window at every size.
    if (appearanceOpen)
    {
        const int w = juce::jmin (ui::AppearancePanel::preferredWidth, getWidth() - 24);
        const int h = ui::AppearancePanel::preferredHeight();
        const int x = juce::jlimit (10, juce::jmax (10, getWidth() - w - 10),
                                    transport.gearBounds().getRight() - w);
        appearance.setBounds (x, transport.getBottom() + 6, w, h);
        appearance.toFront (false);
    }
}

//==============================================================================
void FlayrChopEditor::togglePlay()
{
    if (! proc.hasSample())
        return;
    if (proc.isPlaying())
        proc.stop();
    else
        proc.play();
}

void FlayrChopEditor::nudgeSelection (int direction, bool big)
{
    // Small steps scale with the zoom (about 2 px); shift moves by a 16th note.
    const double small = juce::jmax (0.0005, wave.viewLen / juce::jmax (1, wave.getWidth()) * 2.0);
    const double step = big ? 15.0 / juce::jmax (20.0, proc.getSampleBpm()) : small;
    proc.nudge (proc.getSelection(), direction * step);
    refreshAll();
}

void FlayrChopEditor::deleteSelection()
{
    proc.deletePads (proc.getSelection());
    refreshAll();
}

juce::File FlayrChopEditor::sequencesFolder()
{
    // Permanent, like the slices: a DAW keeps referencing a dropped file where it was dropped from.
    return juce::File::getSpecialLocation (juce::File::userMusicDirectory).getChildFile ("ChimChops").getChildFile ("Sequences");
}

juce::File FlayrChopEditor::slicesFolder()
{
    // A permanent folder: DAWs reference dropped files where they are, so never use a temp folder.
    return juce::File::getSpecialLocation (juce::File::userMusicDirectory).getChildFile ("ChimChops").getChildFile ("Slices");
}

void FlayrChopEditor::dragSequence()
{
    const auto file = proc.exportSequenceMidi (sequencesFolder());
    if (file.existsAsFile())
        juce::DragAndDropContainer::performExternalDragDropOfFiles ({ file.getFullPathName() }, false, this);
}

void FlayrChopEditor::exportDrag (const juce::MouseEvent&)
{
    juce::StringArray files;
    for (int i : proc.getSelection())
        if (proc.getPad (i).hasCue())
        {
            const auto f = proc.exportSlice (i, slicesFolder());
            if (f.existsAsFile())
                files.add (f.getFullPathName());
        }
    if (! files.isEmpty())
        juce::DragAndDropContainer::performExternalDragDropOfFiles (files, false, this);
}

void FlayrChopEditor::runChop()
{
    const int m = proc.chopModeUI;
    const int first = proc.bank * kPadsPerBank;
    const int count = juce::jmin (proc.chopCountUI, kNumPads - first);
    if (m == 5)
        proc.slicerFromPlayhead (first, count, global.chopSpacingBeats() / 4.0);
    else if (m == 6)
        proc.randomCues (first, count);
    else if (m == 7)
        proc.keyShiftPad (proc.selectedPad, first);
    else
    {
        const auto mode = m == 0 ? analysis::ChopMode::Auto : m == 4 ? analysis::ChopMode::Even : analysis::ChopMode::Beats;
        const double beats = m == 2 ? 2.0 : m == 3 ? 4.0 : 1.0;
        proc.chop (mode, count, first, beats);
    }
    refreshAll();
}

bool FlayrChopEditor::handleReverseKey (const juce::KeyPress& key)
{
    const auto mods = key.getModifiers();
    if (juce::CharacterFunctions::toLowerCase (key.getTextCharacter()) != 'r'
        || mods.isCommandDown() || mods.isCtrlDown() || mods.isAltDown() || focusIsEditingText())
        return false;
    if (reverseKeyHeld)
        return true;
    if (! proc.reverseSlices (proc.getSelection()))
        return false;

    reverseKeyHeld = juce::KeyPress::isKeyCurrentlyDown ('R');
    refreshAll();
    return true;
}

bool FlayrChopEditor::keyPressed (const juce::KeyPress& k)
{
    if (focusIsEditingText())
        return false;
    if (k == juce::KeyPress::escapeKey && appearanceOpen)
    {
        setAppearanceOpen (false);
        return true;
    }
    if (keymapOpen) // none of the pads' keys may reach them from here
        return multi.handleKey (k);
    if (handleReverseKey (k))
        return true;
    if (k == juce::KeyPress::escapeKey && youtubeOpen)
    {
        setYouTubeOpen (false);
        return true;
    }
    if (k == juce::KeyPress::spaceKey)
    {
        togglePlay();
        return true;
    }
    const auto mods = k.getModifiers();
    const int code = k.getKeyCode();
    if (! mods.isCommandDown() && ! mods.isCtrlDown() && ! mods.isAltDown())
    {
        // JUCE reports keypad operators as ordinary characters on Windows and X11.
        const auto character = k.getTextCharacter();
        const bool faster = code == juce::KeyPress::numberPadAdd || character == '+' || code == '+';
        const bool slower = code == juce::KeyPress::numberPadSubtract || character == '-' || code == '-';
        if (faster || slower)
        {
            if (proc.scaleSliceSpeed (proc.getSelection(), faster ? 2.0 : 0.5))
            {
                refreshAll();
                return true;
            }
            return false;
        }
        if (code == juce::KeyPress::numberPadMultiply || character == '*' || code == '*')
        {
            if (repitchKeyHeld)
                return true;
            if (proc.toggleSliceRepitch (proc.getSelection()))
            {
                repitchKeyHeld = repitchKeyDown();
                refreshAll();
                return true;
            }
            return false;
        }
    }
    if ((code == juce::KeyPress::pageUpKey || k.getKeyCode() == juce::KeyPress::pageDownKey)
        && ! mods.isCommandDown() && ! mods.isCtrlDown() && ! mods.isAltDown())
    {
        const int step = mods.isShiftDown() ? 12 : 1;
        if (proc.transposeSlices (proc.getSelection(), k.getKeyCode() == juce::KeyPress::pageUpKey ? step : -step))
        {
            refreshAll();
            return true;
        }
        return false;
    }
    if (k.getKeyCode() == juce::KeyPress::leftKey || k.getKeyCode() == juce::KeyPress::rightKey)
    {
        nudgeSelection (k.getKeyCode() == juce::KeyPress::leftKey ? -1 : 1, k.getModifiers().isShiftDown());
        return true;
    }
    if (k == juce::KeyPress::backspaceKey || k == juce::KeyPress::deleteKey)
    {
        deleteSelection();
        return true;
    }
    // Undo/redo: one step per gesture (a slider drag or a cue move is one step, not dozens).
    if (k.getModifiers().isCommandDown())
    {
        const auto c = juce::CharacterFunctions::toLowerCase (k.getTextCharacter());
        if (c == 'z')
        {
            if (k.getModifiers().isShiftDown()) proc.redo();
            else proc.undo();
            refreshAll();
            return true;
        }
        if (c == 'y')
        {
            proc.redo();
            refreshAll();
            return true;
        }
    }
    // Ctrl/Cmd+A: the SELECT ALL button's shortcut, so the inspector's multi-edit (pad mode, choke,
    // reverse and so on) can be applied to every populated pad without clicking each one.
    // (Ctrl+A arrives as a control character on Windows, so match the key code, not the text.)
    if (k.getModifiers().isCommandDown() && ! k.getModifiers().isAltDown() && k.getKeyCode() == 'A')
    {
        proc.selectAll (-1);
        refreshAll();
        return true;
    }
    // Pad keys are handled in keyStateChanged (they need key-up too).
    const auto c = juce::CharacterFunctions::toLowerCase (k.getTextCharacter());
    for (int i = 0; i < kPadsPerBank; ++i)
        if (c == (juce::juce_wchar) ui::padKeyChar (i) && ! k.getModifiers().isCommandDown())
            return true;
    return false;
}

void FlayrChopEditor::releasePadKeys()
{
    for (int i = 0; i < kPadsPerBank; ++i)
        if (heldKeys.test ((size_t) i)
            && ! juce::KeyPress::isKeyCurrentlyDown (juce::CharacterFunctions::toUpperCase ((juce::juce_wchar) ui::padKeyChar (i))))
        {
            if (const int note = std::exchange (heldNotes[(size_t) i], -1); note >= 0)
                proc.triggerFromUI (note, false);
            heldKeys.reset ((size_t) i);
        }
}

bool FlayrChopEditor::keyStateChanged (bool isKeyDown)
{
    if (keymapOpen)
        return multi.handleKeyState (isKeyDown, focusIsEditingText());
    releasePadKeys();
    if (! juce::KeyPress::isKeyCurrentlyDown ('R'))
        reverseKeyHeld = false;
    if (! repitchKeyDown())
        repitchKeyHeld = false;
    if (! isKeyDown || focusIsEditingText() || juce::ModifierKeys::getCurrentModifiers().isAnyModifierKeyDown())
        return false;

    bool used = false;
    for (int i = 0; i < kPadsPerBank; ++i)
    {
        const auto key = juce::CharacterFunctions::toUpperCase ((juce::juce_wchar) ui::padKeyChar (i));
        if (heldKeys.test ((size_t) i) || ! juce::KeyPress::isKeyCurrentlyDown (key))
            continue;

        used = true;
        heldKeys.set ((size_t) i);
        const int pad = proc.bank * kPadsPerBank + i;
        const bool keysMode = proc.apvts.getRawParameterValue ("keys")->load() > 0.5f;
        proc.select (pad, false);
        if (keysMode || proc.getPad (pad).hasCue())
        {
            const int note = keysMode ? kKeysRootNote + i - 7 : proc.getPadNote (pad);
            heldNotes[(size_t) i] = note;
            if (note >= 0)
                proc.triggerFromUI (note, true);
        }
        refreshAll();
    }
    return used;
}

//==============================================================================
bool FlayrChopEditor::isInterestedInFileDrag (const juce::StringArray& files)
{
    return ui::MultiPanel::canImport (files);
}

// Every drop lands where it fell, through the one assignment service in the keymap panel:
// onto a pad, onto the keymap at the key under the cursor, or onto empty pads in order.
// A drop never switches the view or any engine — there is one instrument to assign to.
void FlayrChopEditor::filesDropped (const juce::StringArray& files, int x, int y)
{
    fileHover = false;
    hoverPad = -1;
    highlightDropTarget (-1);
    const auto point = juce::Point<int> (x, y);
    const auto global = localPointToGlobal (point);

    if (const int pad = padAtScreen (global); pad >= 0)
    {
        multi.assignToPad (files, pad);
        refreshAll();
        return;
    }
    if (keymapOpen)
    {
        multi.dropFiles (files, multi.getLocalPoint (this, point));
        refreshAll();
        return;
    }
    // Onto the pad grid but no pad: fill empty pads from the selected one on, in order.
    if (pads.isShowing() && pads.getScreenBounds().contains (global))
    {
        multi.assignToPads (files, proc.selectedPad);
        refreshAll();
        return;
    }
    // Anywhere else: each one a track, beside those already here.
    if (const auto all = audioFiles (files, false, FlayrChopProcessor::kMaxTracks); all.size() > 1 && ! proc.isFileMissing())
    {
        wave.viewLen = 0.0;
        proc.addTracks (all);
        refreshAll();
        return;
    }
    loadDropped (firstAudioFile (files, false));
    repaint();
}

bool FlayrChopEditor::isInterestedInTextDrag (const juce::String& text)
{
    return firstAudioFile (juce::StringArray::fromLines (text), true) != juce::File();
}

void FlayrChopEditor::fileDragMove (const juce::StringArray&, int x, int y)
{
    if (keymapOpen)
    {
        multi.setDropHover (multi.getLocalPoint (this, juce::Point<int> (x, y)));
        if (const int pad = padAtScreen (localPointToGlobal (juce::Point<int> (x, y))); pad != hoverPad)
        {
            hoverPad = pad;
            highlightDropTarget (pad);
        }
    }
    else if (const int pad = padAtScreen (localPointToGlobal (juce::Point<int> (x, y))); pad != hoverPad)
    {
        hoverPad = pad;
        highlightDropTarget (pad);
        repaint();
    }
}

void FlayrChopEditor::textDropped (const juce::String& text, int x, int y)
{
    fileHover = false;
    const auto f = firstAudioFile (juce::StringArray::fromLines (text), true);
    if (f.existsAsFile())
        filesDropped ({ f.getFullPathName() }, x, y); // text drops land where they fell, like files
    repaint();
}

void FlayrChopEditor::loadDropped (const juce::File& f)
{
    if (! f.existsAsFile())
        return;
    if (keymapOpen)
    {
        multi.dropFiles ({ f.getFullPathName() }, { -1, -1 });
        return;
    }
    wave.viewLen = 0.0;
    proc.loadFile (f); // beside the track on screen once that has slices, else in its place
}

void FlayrChopEditor::choosFile()
{
    chooser = std::make_unique<juce::FileChooser> ("Load a sample", juce::File(), chop::audioFileWildcards().joinIntoString (";"));
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
                              | juce::FileBrowserComponent::canSelectMultipleItems,
                          [this] (const juce::FileChooser& fc) {
                              juce::Array<juce::File> files;
                              for (const auto& f : fc.getResults())
                                  if (f.existsAsFile())
                                      files.add (f);
                              wave.viewLen = 0.0;
                              if (files.size() == 1 || (files.size() > 1 && proc.isFileMissing()))
                                  proc.loadFile (files[0]);
                              else if (files.size() > 1)
                                  proc.addTracks (files);
                              refreshAll();
                          });
}

void FlayrChopEditor::showKitMenu()
{
    juce::PopupMenu m;
    m.addItem (1, "Save kit...", proc.hasSample());
    m.addItem (2, "Load kit...");
    m.addSeparator();
    m.addItem (3, "Reset MIDI notes to C1 upwards");
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&transport), [this] (int r) {
        if (r == 0)
            return;
        if (r == 3)
        {
            proc.resetPadNotes();
            refreshAll();
            return;
        }
        if (r == 1)
        {
            const auto suggested = juce::File::getSpecialLocation (juce::File::userMusicDirectory)
                                       .getChildFile (juce::File::createLegalFileName (proc.getFileName()) + ".flayrkit");
            chooser = std::make_unique<juce::FileChooser> ("Save a kit", suggested, "*.flayrkit");
            chooser->launchAsync (juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles
                                      | juce::FileBrowserComponent::warnAboutOverwriting,
                                  [this] (const juce::FileChooser& fc) {
                                      auto f = fc.getResult();
                                      if (f == juce::File())
                                          return;
                                      if (! f.hasFileExtension ("flayrkit"))
                                          f = f.withFileExtension ("flayrkit");
                                      juce::String error;
                                      if (! proc.saveKit (f, error))
                                          proc.setStatus (error);
                                      refreshAll();
                                  });
            return;
        }
        chooser = std::make_unique<juce::FileChooser> ("Load a kit",
                                                       juce::File::getSpecialLocation (juce::File::userMusicDirectory), "*.flayrkit");
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                              [this] (const juce::FileChooser& fc) {
                                  const auto f = fc.getResult();
                                  if (f == juce::File())
                                      return;
                                  juce::String error;
                                  if (! proc.loadKit (f, error))
                                      proc.setStatus (error);
                                  refreshAll();
                              });
    });
}

void FlayrChopEditor::showExportMenu()
{
    juce::PopupMenu m;
    const bool ready = proc.currentRender() != nullptr;
    m.addItem (1, "Export track at current key and tempo...", ready);
    m.addItem (2, "Export track + stems...", ready && proc.numStems() > 0);
    m.addItem (3, "Export this bank's slices...", ready);
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&transport), [this] (int r) {
        if (r == 0)
            return;
        chooser = std::make_unique<juce::FileChooser> ("Choose a folder", juce::File::getSpecialLocation (juce::File::userMusicDirectory));
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                              [this, r] (const juce::FileChooser& fc) {
                                  const auto dir = fc.getResult();
                                  if (dir == juce::File())
                                      return;
                                  // The worker renders and writes in blocks; the UI stays live and
                                  // the Cancel button stops it between blocks and files.
                                  if (r == 1 || r == 2)
                                      proc.exportAll (dir, r == 2, true);
                                  else
                                      proc.exportBank (dir, proc.bank, true);
                              });
    });
}
