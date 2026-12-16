#pragma once

#include "Theme.h"
#include "PluginProcessor.h"

namespace ui
{
// Appearance cog: vector-drawn, no emoji and no stock button chrome.
class GearButton : public juce::Button
{
public:
    explicit GearButton (FlayrChopProcessor& p) : juce::Button ("appearance"), proc (p)
    {
        setTooltip ("Appearance: colour, contrast and glow");
    }
    void paintButton (juce::Graphics&, bool over, bool down) override;

private:
    FlayrChopProcessor& proc;
};

// Small vector-drawn icon buttons for the header (undo, redo): no emoji, no font glyphs.
class IconButton : public juce::Button
{
public:
    enum class Kind { Undo, Redo };
    IconButton (FlayrChopProcessor& p, Kind k, const juce::String& tip) : juce::Button (tip), proc (p), kind (k)
    {
        setTooltip (tip);
    }
    void paintButton (juce::Graphics&, bool over, bool down) override;

private:
    FlayrChopProcessor& proc;
    Kind kind;
};

// Source and transport: sample name, load/export, play/stop and the position readout, plus
// background work status. It stays one shallow strip so the waveform keeps the height.
class TransportBar : public juce::Component
{
public:
    explicit TransportBar (FlayrChopProcessor&);

    void paint (juce::Graphics&) override;
    void resized() override;

    void refresh();
    void setKeymapView (bool); // which view's controls to show
    void updatePosition (double seconds, double length);
    void setYouTubeOpen (bool open);
    static constexpr int barHeight = 68; // shallow: the rows below it need the height on a 1080p screen

    std::function<void()> onLoad, onExport, onKit, onPlayToggle, onCancel, onAppearance, onUndo, onRedo, onYouTube, onInit;

    // What a button's menu opens under (the whole bar would put it at the far left, away from the click).
    juce::Component& initButton() { return initBtn; }
    juce::Component& exportButton() { return exportBtn; }
    juce::Component& kitButton() { return kitBtn; }
    std::function<void (bool)> onView; // true: the keymap view
    juce::Rectangle<int> gearBounds() const { return gear.getBounds(); }

private:
    FlayrChopProcessor& proc;
    GearButton gear { proc };
    IconButton undoBtn { proc, IconButton::Kind::Undo, "Undo (Ctrl/Cmd+Z)" };
    IconButton redoBtn { proc, IconButton::Kind::Redo, "Redo (Ctrl/Cmd+Shift+Z)" };
    juce::Slider volume { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
    juce::Label volumeLabel;
    juce::AudioProcessorValueTreeState::SliderAttachment volumeAttachment { proc.apvts, "volume", volume };
    juce::ImageComponent logo;
    juce::TextButton loadBtn { "LOAD" }, exportBtn { "EXPORT" }, kitBtn { "KIT" }, archiveBtn { "ARCHIVE" },
        playBtn { "PLAY" }, cancelBtn { "CANCEL" }, initBtn { "INIT" };
    juce::TextButton chopBtn { "PADS" }, multiBtn { "KEYMAP" };
    bool keymapView = false;
    juce::Label fileLabel, metaLabel, statusLabel, timeLabel;
    double progressValue = -1.0;
    juce::ProgressBar progressBar { progressValue };
    int logoDividerX = 0, detailsDividerX = 0;
};
} // namespace ui
