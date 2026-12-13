#include "WorkspacePanel.h"

#include "Envelopes.h" // ShapingTabs and, through it, StepSequencer: their heights set the GLOBAL minimum

using namespace chop;

namespace ui
{
namespace
{
constexpr int tabHeight = 28, tabSpacing = 7, sectionSpacing = 8;
// The step row and tabs at their own heights, with the envelopes at their floor: three stacked
// cards of about 95 px each. Taller windows give the cards the extra height; this floor is what
// keeps the whole GLOBAL tab inside a 1080p screen once the host's own chrome is counted.
constexpr int globalMinHeight = StepSequencer::minimumHeight + ShapingTabs::height + 8 + 300;

int inspectorWidth (int width) { return juce::jlimit (330, 478, width * 35 / 100); }
int dockWidth (int width) { return juce::jlimit (342, 760, width * 44 / 100); }
} // namespace

WorkspacePanel::WorkspacePanel (FlayrChopProcessor& p, PadBanks& padBanks, PadInspector& padPanel,
                                EqEditor& eqEditor, GlobalPanel& globalPanel, StemMixer& stemMixer)
    : proc (p), banks (padBanks), pad (padPanel), eq (eqEditor), global (globalPanel), stems (stemMixer),
      dock (p, true)
{
    const char* names[] = { "PAD", "GLOBAL", "STEMS" };
    for (int i = 0; i < 3; ++i)
    {
        auto& b = tabs[(size_t) i];
        addAndMakeVisible (b);
        b.setButtonText (names[i]);
        b.getProperties().set ("workspacetab", true);
        b.onClick = [this, i] {
            setTab ((Tab) i);
            if (onTabChanged)
                onTabChanged();
        };
    }

    for (auto* section : std::initializer_list<juce::Component*> { &banks, &pad, &eq, &global, &stems, &dock })
        addChildComponent (*section);
    setTab (Tab::Pad);
}

void WorkspacePanel::setTab (Tab t)
{
    tab = t;
    for (size_t i = 0; i < tabs.size(); ++i)
        tabs[i].setToggleState (i == (size_t) tab, juce::dontSendNotification);
    applyVisibility();
    resized();
    repaint();
}

void WorkspacePanel::applyVisibility()
{
    // While a pad's FX are open, its parametric EQ takes the place of the pad grid.
    banks.setVisible (tab == Tab::Pad && ! fxOpen() && ! envOpen());
    if (padEnvPage != nullptr)
        padEnvPage->setVisible (tab == Tab::Pad && envOpen());
    eq.setVisible (tab == Tab::Pad && fxOpen());
    pad.setVisible (tab == Tab::Pad);
    dock.setVisible (tab == Tab::Global && globalPage == nullptr);
    global.setVisible (tab == Tab::Global);
    if (globalPage != nullptr)
        globalPage->setVisible (tab == Tab::Global);
    stems.setVisible (tab == Tab::Stems);
}

void WorkspacePanel::setPadEnvelopePage (juce::Component* page)
{
    padEnvPage = page;
    if (page != nullptr)
    {
        addChildComponent (*page);
        page->sendLookAndFeelChange();
    }
    applyVisibility();
    resized();
}

void WorkspacePanel::setGlobalPage (juce::Component* page)
{
    if (page == globalPage)
        return;
    if (globalPage != nullptr)
        removeChildComponent (globalPage);
    globalPage = page;
    if (globalPage != nullptr)
    {
        addChildComponent (*globalPage);
        globalPage->sendLookAndFeelChange(); // built before it had a window: take on the editor's look
    }
    applyVisibility();
    resized();
    repaint();
}

void WorkspacePanel::refresh()
{
    const int n = proc.numStems();
    tabs[(size_t) Tab::Stems].setButtonText (n > 0 ? "STEMS " + juce::String (n) : juce::String ("STEMS"));
    dock.refresh();
    resized();
}

int WorkspacePanel::minimumHeightForWidth (int width) const
{
    constexpr int header = tabHeight + tabSpacing;
    if (tab == Tab::Pad)
    {
        const int side = inspectorWidth (width);
        return header + juce::jmax (PadInspector::minimumHeightForWidth (side),
                                    banks.minimumHeightForWidth (width - side - sectionSpacing));
    }
    if (tab == Tab::Global)
        return header + juce::jmax (globalMinHeight, dock.preferredHeight (dockWidth (width)));
    return header + stems.preferredHeight (width);
}

void WorkspacePanel::resized()
{
    auto r = getLocalBounds();
    tabArea = r.removeFromTop (tabHeight);
    r.removeFromTop (tabSpacing);
    contentArea = r;

    auto bar = tabArea;
    const int tabW = juce::jlimit (62, 104, bar.getWidth() / 6);
    for (auto& b : tabs)
        b.setBounds (bar.removeFromLeft (tabW).reduced (0, 1));

    if (tab == Tab::Pad)
    {
        pad.setBounds (r.removeFromRight (inspectorWidth (r.getWidth())));
        r.removeFromRight (sectionSpacing);
        banks.setBounds (r);
        eq.setBounds (r);
        if (padEnvPage != nullptr)
            padEnvPage->setBounds (r);
    }
    else if (tab == Tab::Global)
    {
        const auto side = r.removeFromRight (dockWidth (r.getWidth()));
        r.removeFromRight (sectionSpacing);
        if (globalPage != nullptr) // the step row and envelopes, with the rest of the globals beside them
        {
            globalPage->setBounds (r);
            global.setBounds (side);
        }
        else
        {
            global.setBounds (r);
            dock.setBounds (side); // the compact mixer takes the whole column
        }
    }
    else
        stems.setBounds (r);
}

void WorkspacePanel::paint (juce::Graphics& g)
{
    g.fillAll (proc.theme.panel());
    g.setColour (proc.theme.borderSoft());
    if (tab == Tab::Pad || tab == Tab::Global)
    {
        const auto x = (tab == Tab::Pad ? pad.getX() : dock.getX()) - 4;
        g.drawVerticalLine (x, (float) contentArea.getY(), (float) contentArea.getBottom());
    }

    // A single hairline under the tab row, with the active tab marked in the accent colour.
    const float y = (float) tabArea.getBottom() + 3.0f;
    g.setColour (proc.theme.borderSoft());
    g.drawHorizontalLine ((int) y, (float) tabArea.getX(), (float) tabArea.getRight());

    const auto& active = tabs[(size_t) tab];
    if (active.getToggleState())
    {
        auto b = active.getBounds().toFloat();
        g.setColour (proc.theme.accent());
        g.fillRoundedRectangle (b.withY (y - 1.0f).withHeight (2.0f).reduced (2.0f, 0.0f), 1.0f);
    }
}
} // namespace ui
