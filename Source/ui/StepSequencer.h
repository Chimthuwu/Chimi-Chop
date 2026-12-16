#pragma once

#include "Theme.h"
#include "PluginProcessor.h"

namespace ui
{
// The step row: sixteen steps that play a pad (a slice is a pad) or, when a step names no pad, a
// MIDI note (so the multisampler can play it). The built-in rhythms fill it as presets; push a step
// to add it or take it out. Every step shows its velocity (cyan fill), pitch (pink dash, scaled to the
// row's range) and gate (purple-pink bar) at once, and its CHANCE in the corner when it isn't
// certain to play. Dragging a step edits one thing at a time, chosen by the VELOCITY / PAD-KEY /
// GATE / CHANCE mode selector: velocity, the pad or key it plays, how long it is held, or how likely
// it is to play each time the row comes round. The
// selected step's pad, note, length and velocity can still be set precisely below. It runs in time
// with the host, like the patterns used to.
class StepSequencer : public juce::Component
{
public:
    explicit StepSequencer (FlayrChopProcessor&);
    ~StepSequencer() override;

    void paint (juce::Graphics&) override;
    void paintOverChildren (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;

    void refresh();
    void tick(); // from the editor's timer: moves the step indicator

    static constexpr int minimumHeight = 146; // the drag-mode row included; still fits a 1080p screen

    std::function<void()> onChanged;
    std::function<void()> onDragOut; // the drag chip was pulled: export and start the file drag

private:
    class DragChip;

    int cellAt (juce::Point<int>) const;
    void select (int index);
    void edit (const chop::Step&);
    void editSelected (std::function<void (chop::Step&)>);
    void refreshEditors();
    void refreshGateReadout();
    void rebuildPadCombo();
    void updatePresetBox();
    void buildDragTargets(); // the pads and mapped keys a PAD/KEY drag can scrub through

    FlayrChopProcessor& proc;
    juce::TextButton runBtn { "START" };
    juce::ComboBox preset;
    juce::ComboBox rate;
    juce::Slider gate { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Label rateLabel, gateLabel, stepLabel, padCaption, noteCaption, velCaption, lenCaption;
    juce::ComboBox padBox, noteBox, lengthBox;
    juce::Slider velocity { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    std::unique_ptr<DragChip> chip;

    enum class DragMode { Velocity, PadKey, Gate, Chance };
    DragMode dragMode = DragMode::Velocity;
    std::array<juce::TextButton, 4> modeBtns;
    std::vector<std::pair<int, int>> dragTargets; // (pad, note) pairs for a PAD/KEY drag
    int dragStartIndex = -1;

    std::array<juce::Rectangle<int>, chop::Sequence::numSteps> cells {};
    juce::Rectangle<int> stepArea;
    int selected = 0, lastStep = -2, pressed = -1;
    bool wasPlaying = false, updating = false, narrowLayout = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StepSequencer)
};
} // namespace ui
