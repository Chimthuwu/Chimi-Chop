#pragma once

#include "PluginProcessor.h"
#include "Theme.h"
#include "TrackTabLayout.h"

namespace ui
{
// The chopper's tracks, one tab each: click one to put it on screen, its x to close it (with its pads),
// + to load more (from disk, or a sample the multisampler already has). The pads of every track keep playing.
class TrackTabs : public juce::Component, public juce::SettableTooltipClient
{
public:
    explicit TrackTabs (FlayrChopProcessor&);

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseMove (const juce::MouseEvent&) override;
    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails&) override;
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
    std::vector<Tab> tabs; // the visible tabs only, while scrolling
    juce::Rectangle<int> plus, leftArrow, rightArrow;
    TrackTabLayout tabLayout;
    int scrollOffset = 0;
    int laidOutCount = -1;
    int hover = -1; // a tab, -2 the plus, -3/-4 the scroll arrows
    void layout();
    void scrollBy (int delta);
    void showAddMenu();
    void askClose (const FlayrChopProcessor::TrackInfo&);

    FlayrChopProcessor& proc;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (TrackTabs)
};
} // namespace ui
