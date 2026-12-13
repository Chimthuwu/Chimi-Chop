#pragma once

#include "Theme.h"
#include "PluginProcessor.h"
#include "EqEditor.h"

namespace ui
{
// Contextual editor for the selected pad(s). Essential sound controls come first; playback mode,
// choke and stem masks live in a collapsible secondary group. When several pads with
// different values are selected, each affected control says MIXED instead of showing one pad's value.
class PadInspector : public juce::Component
{
public:
    PadInspector (FlayrChopProcessor&, EqEditor&);

    void paint (juce::Graphics&) override;
    void resized() override;

    void refresh();
    void setAdvancedOpen (bool shouldBeOpen);
    bool isAdvancedOpen() const { return advancedOpen; }

    // The FX button swaps the level / pan / filter knobs for the pad's effects, and the pad grid
    // (see WorkspacePanel) for its parametric EQ. Pressed again, it brings everything back.
    bool isFxMode() const { return fxMode; }
    void setFxMode (bool);
    std::function<void()> onFxModeChanged; // also when the ENV page opens or closes
    // The ENV button swaps the pad grid for the pad's own amp, filter and pitch envelopes.
    bool isEnvMode() const { return envMode; }
    void setEnvMode (bool);

    static int minimumHeightForWidth (int width);
    void setRangeAvailable (bool available);
    std::function<void (int)> onAssignRange;
    std::function<void()> onChanged; // an edit landed; the editor refreshes the rest of the UI

private:
    // A rotary that can say MIXED in its own value box when the selected pads disagree.
    struct MixedSlider : juce::Slider
    {
        MixedSlider() : juce::Slider (juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow) {}
        juce::String getTextFromValue (double value) override
        {
            return mixed ? "MIXED" : juce::Slider::getTextFromValue (value);
        }
        bool mixed = false;
    };

    struct Knob
    {
        MixedSlider slider;
        juce::Label label;
    };

    // The FX / return button: the word FX, or a return arrow while the FX are showing.
    class FxToggle : public juce::Button
    {
    public:
        FxToggle (FlayrChopProcessor& p, const juce::String& word = "FX") : juce::Button (word), proc (p) {}
        void paintButton (juce::Graphics&, bool over, bool down) override;
        bool hasEffects = false; // this pad has an EQ or effect set (ENV: its own envelopes)

    private:
        FlayrChopProcessor& proc;
    };

    void setupKnob (Knob&, const juce::String& name);
    void setupFxKnob (Knob&, const juce::String& name, double lo, double hi, double step, const juce::String& suffix = {});
    void editFx (const std::function<void (chop::PadFx&)>&, const juce::String& editName);
    void layoutFx (juce::Rectangle<int>);
    void placeFxButton (juce::Rectangle<int> cell);
    void layoutKnobs (juce::Rectangle<int>);
    void updateContext();
    void editPad (const std::function<void (chop::Pad&)>&, const juce::String& editName = "Pad settings");
    int primaryPad() const { return proc.selectedPad; }
    bool valueIsMixed (const std::function<float (const chop::Pad&)>&) const;
    void setMixed (Knob&, bool);

    FlayrChopProcessor& proc;
    EqEditor& eq;
    bool fxMode = false, envMode = false;
    int lastStemCount = -1;
    bool updating = false;
    bool advancedOpen = true;
    bool rangeAvailable = false, editingSlices = false;
    bool multiSamples = false, sliceOnPad = false; // of the selection

    juce::Label title, info;
    juce::TextButton clearBtn { "CLEAR" }, favoriteBtn { "FAVORITE" }, noteBtn { "MIDI" };

    Knob padGain, padPan, padFilter, padKey, padStretch;

    FxToggle fxBtn { proc }, envBtn { proc, "ENV" };
    juce::Label envCaption;
    Knob fxDrive, fxCrush, fxChorus, fxDelayMix, fxDelayTime, fxDelayFeedback, fxReverbMix, fxReverbSize;
    juce::Label outCaption, fxCaption;
    juce::ComboBox padOut;
    juce::TextButton resetFxBtn { "RESET FX" };

    juce::Label playbackCaption;
    juce::ComboBox padMode, padChoke;
    juce::TextButton padReverse { "Reverse" }, speedMode { "Stretch" };
    juce::TextButton createSlice { "Create Slice at Playhead" }, assignRange { "Assign Waveform Range" };
    std::array<juce::TextButton, chop::kMaxStems> padStems;

    juce::Rectangle<int> secondaryArea;
};
} // namespace ui
