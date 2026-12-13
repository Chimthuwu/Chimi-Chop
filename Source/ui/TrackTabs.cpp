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

void TrackTabs::layout()
{
    const auto infos = proc.getTracks();
    tabs.clear();
    auto r = getLocalBounds();
    plus = r.removeFromRight (30).reduced (2, 2);
    r.removeFromRight (4);
    if (infos.empty())
        return;
    const int each = juce::jlimit (64, 190, r.getWidth() / (int) infos.size());
    for (const auto& info : infos)
    {
        if (r.getWidth() < 40)
            break;
        Tab t;
        t.info = info;
        t.area = r.removeFromLeft (juce::jmin (each, r.getWidth())).reduced (1, 2);
        t.close = t.area.withLeft (t.area.getRight() - 20).reduced (2, 3);
        tabs.push_back (t);
    }
}

void TrackTabs::paint (juce::Graphics& g)
{
    if ((int) tabs.size() != (int) proc.getTracks().size())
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
    int now = plus.contains (e.getPosition()) ? -2 : -1;
    for (size_t i = 0; i < tabs.size(); ++i)
        if (tabs[i].area.contains (e.getPosition()))
            now = (int) i;
    if (now != hover)
    {
        hover = now;
        repaint();
    }
}

void TrackTabs::mouseExit (const juce::MouseEvent&)
{
    hover = -1;
    repaint();
}

void TrackTabs::mouseDown (const juce::MouseEvent& e)
{
    if (plus.contains (e.getPosition()))
        return showAddMenu();
    for (const auto& t : tabs)
        if (t.area.contains (e.getPosition()))
        {
            if (t.close.contains (e.getPosition()) || e.mods.isPopupMenu())
                return askClose (t.info);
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
