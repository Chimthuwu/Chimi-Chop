#pragma once

#include "Theme.h"
#include "PluginProcessor.h"
#include "PadGrid.h"
#include "PadInspector.h"
#include "GlobalPanel.h"
#include "PatternPanel.h"
#include "EqEditor.h"
#include "StemMixer.h"

namespace ui
{
// The contextual workspace: one large editing surface with PAD / GLOBAL / STEMS sections instead of
// three permanent narrow columns. It owns only navigation and layout; the sections keep their own
// controls, attachments and processor calls.
class WorkspacePanel : public juce::Component
{
public:
    enum class Tab { Pad, Pattern, Global, Stems };

    WorkspacePanel (FlayrChopProcessor&, PadBanks&, PadInspector&, EqEditor&, PatternPanel&, GlobalPanel&, StemMixer&);
    void setGlobalPage (juce::Component*); // nullptr: the chopper's

    void paint (juce::Graphics&) override;
    void resized() override;

    void setTab (Tab);
    Tab getTab() const noexcept { return tab; }
    void refresh(); // tab labels (stem count) and the active section
    int minimumHeightForWidth (int width) const;

    std::function<void()> onTabChanged;

private:
    void applyVisibility();
    bool fxOpen() const { return pad.isFxMode(); }

    FlayrChopProcessor& proc;
    PadBanks& banks;
    PadInspector& pad;
    PatternPanel& patterns;
    EqEditor& eq;
    GlobalPanel& global;
    juce::Component* globalPage = nullptr; // in GLOBAL's place, the multisampler's
    StemMixer& stems;
    StemMixer dock;
    std::array<juce::TextButton, 4> tabs;
    Tab tab = Tab::Pad;
    juce::Rectangle<int> tabArea, contentArea;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (WorkspacePanel)
};
} // namespace ui
