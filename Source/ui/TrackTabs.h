#pragma once

#include "PluginProcessor.h"
#include "Theme.h"

namespace ui
{
// The chopper's tracks, one tab each: click one to put it on screen, its x to close it (with its pads),
// + to load more (from disk, or a sample the multisampler already has). The pads of every track keep playing.
class TrackTabs : public juce::Component, public juce::SettableTooltipClient
{
public:
    explicit TrackTabs (FlayrChopProcessor&);

    void paint (juce::Graphics&) override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseExit (const juce::MouseEvent&) override;
    void mouseDown (const juce::MouseEvent&) override;
    void refresh();

    std::function<void()> onChooseFiles; // the editor's file chooser, then proc.addTracks
    std::function<void()> onChanged;     // a track was shown or closed

    static constexpr int height = 26;

private:
    struct Tab
    {
        FlayrChopProcessor::TrackInfo info;
        juce::Rectangle<int> area, close;
    };
    std::vector<Tab> tabs;
    juce::Rectangle<int> plus;
    int hover = -1; // a tab, or -2 the plus
    void layout();
    void showAddMenu();
    void askClose (const FlayrChopProcessor::TrackInfo&);

    FlayrChopProcessor& proc;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TrackTabs)
};
} // namespace ui
