#include "TrackTabs.h"

using namespace chop;

namespace ui
{
TrackTabs::TrackTabs (FlayrChopProcessor& p) : proc (p)
{
    setTooltip ("Tracks: every sample loaded into the chopper. Click one to chop it; the pads of all of them keep playing.");
}

void TrackTabs::refresh()
{
    layout();
    repaint();
}

void TrackTabs::resized()
{
    layout();
}

void TrackTabs::layout()
{
    const auto infos = proc.getTracks();
    laidOutCount = (int) infos.size();
    tabs.clear();
    leftArrow = {};
    rightArrow = {};
    auto r = getLocalBounds();
    plus = r.removeFromRight (trackTabPlusWidth).reduced (2, 2);
    r.removeFromRight (trackTabStripGap);
    if (infos.empty())
        return;

    int selected = -1;
    for (int i = 0; i < (int) infos.size(); ++i)
        if (infos[(size_t) i].onScreen)
            selected = i;

    tabLayout = computeTrackTabLayout (getWidth(), (int) infos.size(), selected, scrollOffset);
    scrollOffset = tabLayout.firstVisible;

    int x = r.getX();
    if (tabLayout.scrolling)
    {
        leftArrow = { x, r.getY(), trackTabArrowWidth, r.getHeight() };
        x += trackTabArrowWidth;
    }
    for (int k = 0; k < tabLayout.visibleCount; ++k)
    {
        Tab t;
        t.info = infos[(size_t) (tabLayout.firstVisible + k)];
        t.area = juce::Rectangle<int> { x + k * tabLayout.tabWidth, r.getY(), tabLayout.tabWidth, r.getHeight() }.reduced (1, 2);
        t.close = t.area.withLeft (t.area.getRight() - 20).reduced (2, 3);
        tabs.push_back (t);
    }
    if (tabLayout.scrolling)
        rightArrow = { x + tabLayout.visibleCount * tabLayout.tabWidth, r.getY(), trackTabArrowWidth, r.getHeight() };
}

void TrackTabs::scrollBy (int delta)
{
    if (! tabLayout.scrolling || delta == 0)
        return;
    const int lastFirst = std::max (0, (int) proc.getTracks().size() - tabLayout.visibleCount);
    scrollOffset = juce::jlimit (0, lastFirst, scrollOffset + delta);
    layout();
    repaint();
}

void TrackTabs::paint (juce::Graphics& g)
{
    if (laidOutCount != (int) proc.getTracks().size())
        layout();
    const auto& theme = proc.theme;
    g.setFont (font (textSmall, true));
    for (size_t i = 0; i < tabs.size(); ++i)
    {
        const auto& t = tabs[i];
        const auto area = t.area.toFloat();
        const bool over = hover == (int) i;
        g.setColour (t.info.onScreen ? theme.accent().withAlpha (0.16f) : theme.panelSunken().brighter (over ? 0.08f : 0.0f));
        g.fillRoundedRectangle (area, 5.0f);
        g.setColour (t.info.onScreen ? theme.accent() : theme.borderSoft());
        g.drawRoundedRectangle (area.reduced (0.5f), 5.0f, t.info.onScreen ? 1.4f : 1.0f);
        const auto colour = t.info.missing ? warn : t.info.loading ? dim : t.info.onScreen ? text : textMid;
        g.setColour (colour);
        auto label = t.info.name.isNotEmpty() ? t.info.name : juce::String ("Track");
        if (t.info.loading)
            label << "...";
        else if (t.info.missing)
            label = "Missing: " + label;
        g.drawFittedText (label, t.area.withTrimmedLeft (9).withTrimmedRight (22), juce::Justification::centredLeft, 1, 0.9f);
        if (over || t.info.onScreen)
        {
            g.setColour (over ? text : dim);
            const auto c = t.close.toFloat().withSizeKeepingCentre (7.0f, 7.0f);
            g.drawLine ({ c.getTopLeft(), c.getBottomRight() }, 1.4f);
            g.drawLine ({ c.getBottomLeft(), c.getTopRight() }, 1.4f);
        }
    }
    if (tabLayout.scrolling)
    {
        const bool canLeft = tabLayout.firstVisible > 0;
        const bool canRight = tabLayout.firstVisible + tabLayout.visibleCount < (int) proc.getTracks().size();
        auto chevron = [&] (juce::Rectangle<int> area, bool pointingLeft, bool enabled, bool over)
        {
            g.setColour (enabled ? (over ? theme.accent() : textMid) : theme.borderSoft());
            const auto c = area.toFloat().withSizeKeepingCentre (9.0f, 11.0f);
            if (pointingLeft)
            {
                g.drawLine ({ c.getTopRight(), c.getCentre() }, 1.6f);
                g.drawLine ({ c.getCentre(), c.getBottomRight() }, 1.6f);
            }
            else
            {
                g.drawLine ({ c.getTopLeft(), c.getCentre() }, 1.6f);
                g.drawLine ({ c.getCentre(), c.getBottomLeft() }, 1.6f);
            }
        };
        chevron (leftArrow, true, canLeft, hover == -3);
        chevron (rightArrow, false, canRight, hover == -4);
    }
    const auto pr = plus.toFloat();
    g.setColour (theme.panelSunken().brighter (hover == -2 ? 0.1f : 0.0f));
    g.fillRoundedRectangle (pr, 5.0f);
    g.setColour (theme.borderSoft());
    g.drawRoundedRectangle (pr.reduced (0.5f), 5.0f, 1.0f);
    g.setColour (hover == -2 ? theme.accent() : textMid);
    const auto c = pr.withSizeKeepingCentre (10.0f, 10.0f);
    g.drawLine (c.getCentreX(), c.getY(), c.getCentreX(), c.getBottom(), 1.6f);
    g.drawLine (c.getX(), c.getCentreY(), c.getRight(), c.getCentreY(), 1.6f);
}

void TrackTabs::mouseMove (const juce::MouseEvent& e)
{
    int now = plus.contains (e.getPosition()) ? -2
        : leftArrow.contains (e.getPosition()) ? -3
        : rightArrow.contains (e.getPosition()) ? -4
        : -1;
    for (size_t i = 0; i < tabs.size(); ++i)
        if (tabs[i].area.contains (e.getPosition()))
            now = (int) i;
    if (now != hover)
    {
        hover = now;
        // A tab squeezed by its neighbours still answers with its full name.
        setTooltip (now >= 0 && now < (int) tabs.size() ? tabs[(size_t) now].info.name : juce::String());
        repaint();
    }
}

void TrackTabs::mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& wheel)
{
    if (wheel.deltaY > 0.001f)
        scrollBy (-1);
    else if (wheel.deltaY < -0.001f)
        scrollBy (1);
}

void TrackTabs::mouseExit (const juce::MouseEvent&)
{
    hover = -1;
    setTooltip ({});
    repaint();
}

void TrackTabs::mouseDown (const juce::MouseEvent& e)
{
    if (leftArrow.contains (e.getPosition()))
        return scrollBy (-1);
    if (rightArrow.contains (e.getPosition()))
        return scrollBy (1);
    if (plus.contains (e.getPosition()))
        return showAddMenu();
    for (const auto& t : tabs)
        if (t.area.contains (e.getPosition()))
        {
            if (e.mods.isPopupMenu())
                return askClose (t.info);
            if (t.close.contains (e.getPosition()))
            {
                // No confirmation: closing is one undo step, track and pads together.
                if (! t.info.loading)
                {
                    proc.removeTrack (t.info.id);
                    if (onChanged)
                        onChanged();
                }
                return;
            }
            if (t.info.loading)
                return;
            if (! proc.showTrack (t.info.id))
                proc.setStatus ("Wait for the current job to finish, then switch tracks");
            if (onChanged)
                onChanged();
            return;
        }
}

void TrackTabs::askClose (const FlayrChopProcessor::TrackInfo& info)
{
    int slices = 0;
    for (int i = 0; i < kNumPads; ++i)
        if (proc.getPad (i).hasCue() && proc.trackOfPad (i) == info.id)
            ++slices;
    juce::PopupMenu m;
    m.addSectionHeader (info.name);
    m.addItem (1, slices > 0 ? "Close it, and clear its " + juce::String (slices) + (slices == 1 ? " pad" : " pads") : juce::String ("Close it"),
               ! info.loading);
    m.showMenuAsync (juce::PopupMenu::Options().withTargetScreenArea (localAreaToGlobal (plus.withX (getMouseXYRelative().x).withWidth (1))),
                     [safe = juce::Component::SafePointer<TrackTabs> (this), id = info.id] (int r) {
                         if (safe == nullptr || r != 1)
                             return;
                         safe->proc.removeTrack (id);
                         if (safe->onChanged)
                             safe->onChanged();
                     });
}

void TrackTabs::showAddMenu()
{
    juce::PopupMenu m;
    m.addItem (1, "Load files...");
    // The multisampler's samples that aren't tracks yet.
    juce::StringArray open;
    for (const auto& t : proc.getTracks())
        if (const auto* s = proc.getTrackSample (t.id))
            open.add (s->file.getFullPathName());
    juce::Array<juce::File> fromMulti;
    for (const auto& a : proc.getMultisampler().getModel().assets)
        if (const juce::File f (juce::String (a.path)); juce::File::isAbsolutePath (juce::String (a.path)) && ! open.contains (f.getFullPathName()) && ! fromMulti.contains (f))
            fromMulti.add (f);
    if (! fromMulti.isEmpty())
    {
        m.addSectionHeader ("From the multisampler");
        for (int i = 0; i < fromMulti.size() && i < 40; ++i)
            m.addItem (100 + i, fromMulti[i].getFileNameWithoutExtension());
        if (fromMulti.size() > 1)
            m.addItem (2, "All of them (" + juce::String (fromMulti.size()) + ")");
    }
    m.showMenuAsync (juce::PopupMenu::Options().withTargetScreenArea (localAreaToGlobal (plus)),
                     [safe = juce::Component::SafePointer<TrackTabs> (this), fromMulti] (int r) {
                         if (safe == nullptr || r == 0)
                             return;
                         if (r == 1)
                         {
                             if (safe->onChooseFiles)
                                 safe->onChooseFiles();
                             return;
                         }
                         if (r == 2)
                             safe->proc.addTracks (fromMulti);
                         else if (r >= 100 && r - 100 < fromMulti.size())
                             safe->proc.addTracks ({ fromMulti[r - 100] });
                         if (safe->onChanged)
                             safe->onChanged();
                     });
}
} // namespace ui
