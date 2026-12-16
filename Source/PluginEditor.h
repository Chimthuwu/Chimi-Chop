#pragma once

#include <juce_audio_utils/juce_audio_utils.h>

#include "PluginProcessor.h"
#include "ui/AnalysisBar.h"
#include "ui/AppearancePanel.h"
#include "ui/GlobalPanel.h"
#include "ui/MultiPanel.h"
#include "ui/PadGrid.h"
#include "ui/PadInspector.h"
#include "ui/StemMixer.h"
#include "ui/Theme.h"
#include "ui/TrackTabs.h"
#include "ui/TransportBar.h"
#include "ui/WaveformView.h"
#include "ui/WaveformToolbar.h"
#include "ui/WorkspacePanel.h"
#include "ui/YouTubePanel.h"

// The editor is now a coordinator: each region is its own component (see Source/ui), and this class
// owns layout, keyboard, drag and drop, export and the 30 Hz timer. It deliberately does not touch
// the DSP, worker or project-state code.
class FlayrChopEditor : public juce::AudioProcessorEditor,
                        public juce::FileDragAndDropTarget,
                        public juce::TextDragAndDropTarget,
                        private juce::Timer,
                        private juce::ChangeListener
{
public:
    explicit FlayrChopEditor (FlayrChopProcessor&);
    ~FlayrChopEditor() override;

    void paint (juce::Graphics&) override;
    void paintOverChildren (juce::Graphics&) override;
    void resized() override;

    bool isInterestedInFileDrag (const juce::StringArray&) override;
    void fileDragEnter (const juce::StringArray&, int, int) override { fileHover = true; repaint(); }
    void fileDragMove (const juce::StringArray&, int, int) override;
    void fileDragExit (const juce::StringArray&) override { fileHover = false; hoverPad = -1; highlightDropTarget (-1); multi.setDropHover ({ -1, -1 }); repaint(); }
    void filesDropped (const juce::StringArray&, int, int) override;
    // Some hosts and browsers hand over paths or file:// URLs as text instead of files.
    bool isInterestedInTextDrag (const juce::String&) override;
    void textDropped (const juce::String&, int, int) override;
    void textDragEnter (const juce::String&, int, int) override { fileHover = true; repaint(); }
    void textDragExit (const juce::String&) override { fileHover = false; repaint(); }

    bool keyPressed (const juce::KeyPress&) override;
    bool keyStateChanged (bool isKeyDown) override;

    void refreshAll(); // pulls everything from the processor (also used by the snapshot tool)
    void initialiseNow(); // what INIT's menu item does (also used by the tools)

    // Used by the snapshot tool to capture states that would otherwise need a mouse.
    void setStemView (bool showStems) { wave.setStemView (showStems); refreshAll(); }
    void setAppearanceOpen (bool shouldBeOpen);
    void setBankLayout (int layoutId, int visibleMask) { pads.restorePreferences (layoutId, visibleMask); resized(); refreshAll(); }
    void floatBank (int bank) { openFloatingBank (bank); refreshAll(); }
    void unfloatBank (int bank);
    juce::Image floatingBankImage (int bank);
    void setPadFxOpen (bool open) { inspector.setFxMode (open); refreshAll(); }
    // Files dropped on a pad: assigned onto that pad's note, whatever view is showing.
    void dropOnPad (const juce::StringArray& files, int pad) { multi.assignToPad (files, pad); }
    void openPadEnvelopes (bool on) { inspector.setEnvMode (on); refreshAll(); }
    void showModulators (bool on) { globalShaping.showMods (on); padEnvelopes.showMods (on); }
    void showSpread (bool on) { globalShaping.showSpread (on); }
    void setWorkspaceTab (int tab) { workspace.setTab ((ui::WorkspacePanel::Tab) juce::jlimit (0, 2, tab)); refreshAll(); }
    // The YouTube panel stands in for the waveform; the snapshot tool uses this too.
    void setYouTubeOpen (bool shouldBeOpen);
    ui::MultiPanel& getMultiPanel() { return multi; }

private:
    void syncView(); // adopts the view a restored project asks for (its saved engine), once
    void setKeymapView (bool on);
    void timerCallback() override;
    void changeListenerCallback (juce::ChangeBroadcaster*) override { refreshAll(); }

    void choosFile();
    void showExportMenu();
    void showKitMenu();
    void togglePlay();
    void nudgeSelection (int direction, bool big);
    void deleteSelection();
    void exportDrag (const juce::MouseEvent&);
    void runChop();
    void applyTheme();
    static juce::File slicesFolder();
    static juce::File sequencesFolder();
    void dragSequence();
    void loadDropped (const juce::File&);
    void openFloatingBank (int);
    void reattachBank (int);
    int padAtScreen (juce::Point<int>) const;
    void highlightDropTarget (int);
    bool handleReverseKey (const juce::KeyPress&);
    void releasePadKeys();

    class FloatingBank;

    FlayrChopProcessor& proc;
    ui::LookAndFeel lnf;

    ui::TransportBar transport { proc };
    ui::AnalysisBar analysis { proc };
    ui::StemMixer stems { proc };
    ui::EqEditor eqEditor { proc };
    ui::PadInspector inspector { proc, eqEditor };
    ui::GlobalPanel global { proc };

    ui::Waveform wave { proc };
    ui::Overview overview { proc, wave };
    ui::PadBanks pads { proc };
    ui::WaveformToolbar waveTools { proc };
    ui::TrackTabs trackTabs { proc };
    ui::YouTubePanel youtubePanel { proc };
    ui::MultiPanel multi { proc };
    ui::PadEnvelopes padEnvelopes { proc }; // a pad's ENV page
    ui::GlobalShaping globalShaping { proc }; // the GLOBAL tab's step row, envelopes, LFO and random
    bool keymapOpen = false; // the keymap view (the pads stay playable in it: one instrument)
    bool engineSeen = false;
    chop::ms::Engine seenEngine = chop::ms::Engine::Chopper; // what syncView last adopted
    bool youtubeOpen = false;
    // Declared after the three sections it hosts, so they outlive it.
    ui::WorkspacePanel workspace { proc, pads, inspector, eqEditor, global, stems };
    ui::AppearancePanel appearance { proc };
    juce::TooltipWindow tooltips { this };

    std::array<std::unique_ptr<FloatingBank>, chop::kNumBanks> floatingBanks;
    std::array<int, chop::kPadsPerBank> heldNotes;
    std::bitset<chop::kPadsPerBank> heldKeys;
    bool reverseKeyHeld = false, repitchKeyHeld = false;
    std::unique_ptr<juce::FileChooser> chooser;

    bool fileHover = false;
    int hoverPad = -1; // under a dragged file
    int lastMinimumHeight = 0;
    bool appearanceOpen = false;
    int lastThemeVersion = -1;
    FlayrChopProcessor::Busy lastBusy = FlayrChopProcessor::Busy::None;
    const void* lastSample = nullptr;
    int lastStemCount = 0;

    juce::Rectangle<int> overviewArea;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FlayrChopEditor)
};
