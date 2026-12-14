#pragma once

#include "Theme.h"
#include "PluginProcessor.h"

namespace ui
{
// Global playback, mixing and auto-chop settings. Kept out of the pad inspector and hideable in a
// compact host window, so the core chop-and-play loop keeps the space.
class GlobalPanel : public juce::Component
{
public:
    explicit GlobalPanel (FlayrChopProcessor&);

    void paint (juce::Graphics&) override;
    void resized() override;

    void refresh();
    int chopSpacingBeats() const { return chopSpacing.getSelectedId(); }

    std::function<void()> onChanged; // auto-chop mode / count changed: the editor may re-lay out
    std::function<void()> onRunChop;

private:
    struct Knob
    {
        juce::Slider slider { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
        juce::Label label;
        std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment> attachment;
    };

    void setupKnob (Knob&, const juce::String& name, const juce::String& paramId);

    FlayrChopProcessor& proc;

    Knob volume, pan, filter, ott, pitch;
    juce::TextButton monoBtn { "MONO" }, keysBtn { "KEYS" }, followBtn { "FOLLOW MIDI" }, repitchBtn { "STRETCH" };
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> monoAtt, keysAtt;

    juce::Label quantizeLabel, chopLabel;
    juce::ComboBox quantize, chopMode, chopCount, chopSpacing;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ComboBoxAttachment> quantizeAtt;
    juce::TextButton chopBtn { "AUTO-CHOP" };
};
} // namespace ui
