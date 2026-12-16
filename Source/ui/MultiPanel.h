#pragma once

#include "PluginProcessor.h"
#include "Envelopes.h"
#include "PadGrid.h"
#include "Theme.h"

#include <set>

namespace ui
{
// The multisampler's view, in place of everything below the header while that engine is selected:
// a key/velocity map over a keyboard, the selected zone's waveform, and the zone's controls.
class MultiPanel : public juce::Component
{
public:
    explicit MultiPanel (FlayrChopProcessor&);
    ~MultiPanel() override;

    void paint (juce::Graphics&) override;
    void resized() override;

    void setActive (bool); // also lets go of every note played here
    // The pads below it are the chopper's: they show and play its samples.
    void padFace (int pad, PadFace&, juce::Graphics&) const;
    std::function<void()> onPadsChanged;
    std::function<void (int pad)> onEditSlice; // a chop zone asked to open its slice in the track waveform
    static constexpr int minimumHeight = 420; // tool row, zone strip, keyboard and a usable map
    void tick();           // about 30 times a second, while shown
    void refresh();

    void chooseFiles();
    static bool canImport (const juce::StringArray& paths); // audio files or folders
    void dropFiles (const juce::StringArray& paths, juce::Point<int> where);
    void setDropHover (juce::Point<int>); // outside the map: none
    void undo();
    void redo();

    // What to do with samples dropped on a zone.
    enum class Join { RoundRobin = 1, Layer, Velocity, OwnKey, Select };
    void joinZone (const juce::StringArray& paths, chop::ms::Id target, Join, int key = -1);

    // The chopper's pads are the first samples of an empty instrument: each slice on its pad's note.
    void startFromChops();
    // Adds samples to what a pad plays, taking turns with it. fromChopper: with the pad's slice first;
    // pad -1 is then the selected one.
    void addToPad (const juce::StringArray& paths, int pad, bool fromChopper);

    // The assignment service every import route goes through (drops, the file chooser, drags):
    // samples are assigned to pads or to keys, in place, as one undo step, without switching
    // views. assignToPad puts them on one pad (joining what it plays); assignToPads puts one
    // file on each empty pad from firstPad on, in folder order.
    void assignToPad (const juce::StringArray& paths, int pad);
    void assignToPads (const juce::StringArray& paths, int firstPad);

    // Gives the selected zones (all of them, with fewer than two selected) equal shares of the keys lo
    // to hi, or of the velocities. Samples on the same keys stay together.
    void distributeKeys (int lo, int hi);
    void distributeVelocities();
    void distributeOneKeyEach (int from); // each on a key of its own, side by side
    // Or of the SELECT knob, so that it picks which one on a key plays. together: puts them all on the
    // keys of the one shown first.
    void distributeSelect (bool together);
    void showList (bool);      // the rows, or else the map
    void select (chop::ms::Id, bool add);

    bool handleKey (const juce::KeyPress&);
    bool handleKeyState (bool isDown, bool typing);

private:
    class Map;
    class List;
    class Keyboard;
    class Wave;
    enum class ImportMode { NamesC3 = 1, NamesC4, OneKeyEach, VelocitySplit, Layers, RoundRobin, Select };

    using Zone = chop::ms::Zone;
    using Id = chop::ms::Id;

    struct Knob
    {
        juce::Slider slider { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
        juce::Label label;
        std::function<double (const Zone&)> get;
        std::function<void (Zone&, double)> set;
        bool range = false; // changes which notes play: round-robin partners follow
        std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attachment;
    };

    chop::ms::Instrument& instrument() const { return proc.getMultisampler(); }
    Id auditioningId = 0; // the zone being previewed on its own, or 0
    juce::uint32 auditionStartedMs = 0; // when it started: the marker outlives the first tick or two
    const Zone* primary() const; // the zone whose values are shown
    void importPaths (const juce::StringArray& paths, int key);
    void askJoin (const juce::StringArray& paths, Id target, int key);
    void clearKey (int key); // cuts it out of every zone that has it
    void toggleRoundRobin();
    void bringInChops (int neededPad, const std::set<int>* onlyTracks = nullptr);
    std::set<int> representedTracks() const; // tracks whose audio already has zones here
    // Zones that are slices follow their pads, and edits made to them here go to the pads.
    Zone fromPad (Zone, int pad) const;
    void followPads();
    void editPads (const std::vector<Zone>&);
    std::vector<Id> stackOf (const Zone&) const; // all that share its keys
    void stepStack (int by);
    void showDistributeMenu (bool atMouse = false); // atMouse: a right-click on the map or the list
    std::vector<Zone> zonesToDistribute() const;
    Id zoneOnKey (int note, bool alone) const; // alone: only one that has no other keys
    Join joinMode() const;
    Join joinFor (const Zone&) const;
    bool usesSelect() const;                     // whether the knob does anything
    float selectValue() const;                   // of the knob, 0 to 1
    bool isPicked (const Zone&) const;           // by the knob, where it is now
    std::pair<int, int> selectPlaceOf (const Zone&) const; // which of how many the knob picks from; { 0, 1 } without
    std::pair<int, int> turnOf (const Zone&) const; // which of how many in its round robin; { 0, 1 } without one
    void checkpoint (const juce::String& gesture = {});
    // Applies an edit to the selected zones as one undo step per gesture.
    void edit (const juce::String& gesture, bool range, const std::function<void (Zone&)>&);
    std::vector<Id> withPartners (bool range) const;
    void setZones (const std::vector<Zone>&);
    void deleteSelected();
    void replaceFile();
    void addKnob (const juce::String& name, double lo, double hi, double step, double reset, bool range,
                  std::function<double (const Zone&)>, std::function<void (Zone&, double)>, const juce::String& tip);
    void setUpKnob (Knob&, const juce::String& name);
    void focusEditor(); // so that the keyboard shortcuts work after a click
    void auditionZone (Id); // double-click: hear this zone on its own; again to stop
    void stopAudition();
    void play (int note, int velocity);
    void padsChanged();
    void followPadSelection();
    void followPadModes();
    int padOfZone (const Zone&) const; // the pad it goes through, or -1
    Id zoneOfPad (int pad) const;
    Id assetOf (const chop::LoadedSample&);
    int shownPad = -2;
    std::array<int, chop::kNumPads> seenModes = [] { std::array<int, chop::kNumPads> a; a.fill (-1); return a; }();
    void stop (int note);
    void releaseKeys (bool all);
    juce::Colour colourOf (const Zone&) const;
    juce::String describe (const Zone&) const;

    FlayrChopProcessor& proc;
    std::set<Id> selection;
    Id lead = 0;
    uint64_t shownRevision = 0;
    bool wasLoading = false, refreshing = false, gestureOpen = false;
    juce::String lastGesture;
    juce::uint32 lastGestureTime = 0;
    std::array<bool, 128> shownKeys {};
    std::array<int, 16> typedNotes; // by computer key, -1: up

    juce::TextButton addBtn { "ADD SAMPLES" }, deleteBtn { "DELETE" }, clearBtn { "CLEAR" }, distributeBtn { "DISTRIBUTE" }, replaceBtn { "REPLACE FILE" },
        editSliceBtn { "EDIT SLICE" };
    juce::ComboBox importMode;
    juce::Label importLabel, zoneLabel, zoneInfo;
    juce::TextButton reverseBtn { "REVERSE" }, loopBtn { "LOOP" }, oneShotBtn { "ONE SHOT" }, muteBtn { "MUTE" }, soloBtn { "SOLO" }, turnsBtn { "ROUND ROBIN" }, prevBtn { "<" }, nextBtn { ">" }, mapBtn { "GRID" }, listBtn { "LIST" };
    static constexpr size_t playKnob = 1, selectKnob = 2;
    std::array<Knob, 5> controls;             // the instrument's
    std::vector<std::unique_ptr<Knob>> knobs; // the zone's
    Knob* loopFadeKnob = nullptr;             // one of them
    std::unique_ptr<Map> map;
    std::unique_ptr<List> list;
    std::unique_ptr<Keyboard> keyboard;
    std::unique_ptr<Wave> wave;
    juce::TextButton monoBtn { "POLY" }, liveBtn { "LIVE SELECT" };
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> monoAttachment, liveAttachment;
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Rectangle<int> toolArea, zoneArea;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MultiPanel)
};
} // namespace ui
