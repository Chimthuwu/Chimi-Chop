#include "MultiPanel.h"
#include "PadGrid.h"
#include "WaveEdit.h"

using namespace chop;

namespace ui
{
namespace
{
constexpr int kKeys = 128;

bool isBlackKey (int note) { return juce::MidiMessage::isMidiNoteBlack (note); }

// The last note name in a file name ("Piano C#3 soft", "Pad_A-1"), or -1. Middle C is C3 here, or C4.
int noteInName (const juce::String& name, bool middleIsC4)
{
    const auto s = name.toLowerCase();
    auto at = [&] (int i) -> juce::juce_wchar { return juce::isPositiveAndBelow (i, s.length()) ? s[i] : 0; };
    auto digit = [] (juce::juce_wchar c) { return c >= '0' && c <= '9'; };
    int found = -1;
    for (int i = 0; i < s.length(); ++i)
    {
        if (at (i) < 'a' || at (i) > 'g' || (i > 0 && juce::CharacterFunctions::isLetterOrDigit (at (i - 1))))
            continue;
        static constexpr int semitones[] = { 9, 11, 0, 2, 4, 5, 7 }; // a to g
        int note = semitones[at (i) - 'a'], j = i + 1;
        if (at (j) == '#' || at (j) == 's')
            ++note, ++j;
        else if (at (j) == 'b')
            --note, ++j;
        const bool negative = at (j) == '-' && (at (j + 1) == '1' || at (j + 1) == '2') && ! digit (at (j + 2));
        if (negative)
            ++j;
        if (! digit (at (j)) || digit (at (j + 1)))
            continue;
        const int octave = ((int) at (j) - '0') * (negative ? -1 : 1);
        note += (octave + (middleIsC4 ? 1 : 2)) * 12;
        if (note >= 0 && note < kKeys)
            found = note;
    }
    return found;
}

int noteFromText (const juce::String& text)
{
    const int named = noteInName (text.trim(), false);
    return named >= 0 ? named : juce::jlimit (0, 127, text.getIntValue());
}

// How hard a file name says it was played ("pp", "soft", "ff", "hard"), or -1.
int loudnessInName (const juce::String& name)
{
    static const juce::StringArray words[] = { { "ppp" }, { "pp" }, { "p", "soft", "quiet", "low" }, { "mp" }, { "med", "mid", "medium" }, { "mf" },
                                               { "f", "hard", "loud", "high" }, { "ff" }, { "fff" } };
    const auto tokens = juce::StringArray::fromTokens (name, " _-.()[]", {});
    for (int i = tokens.size(); --i >= 0;)
        for (int rank = 0; rank < (int) std::size (words); ++rank)
            if (words[rank].contains (tokens[i], true))
                return rank;
    return -1;
}

// Softest first if every name says; otherwise they stay in order of name.
void sortByLoudness (std::vector<int>& items, const std::vector<ms::Zone>& zones)
{
    auto rank = [&] (int i) { return loudnessInName (juce::String::fromUTF8 (zones[(size_t) i].name.c_str())); };
    if (std::all_of (items.begin(), items.end(), [&] (int i) { return rank (i) >= 0; }))
        std::stable_sort (items.begin(), items.end(), [&] (int a, int b) { return rank (a) < rank (b); });
}

juce::Array<juce::File> audioFilesIn (const juce::StringArray& paths)
{
    juce::Array<juce::File> files;
    for (const auto& path : paths)
    {
        if (! juce::File::isAbsolutePath (path))
            continue;
        const juce::File f (path);
        if (f.isDirectory())
        {
            for (const auto& entry : juce::RangedDirectoryIterator (f, true, "*", juce::File::findFiles))
            {
                if (isAudioFile (entry.getFile()))
                    files.add (entry.getFile());
                if (files.size() > 4 * ms::kMaxAssets) // someone dropped a whole drive
                    break;
            }
        }
        else if (isAudioFile (f) && f.existsAsFile())
            files.add (f);
    }
    std::sort (files.begin(), files.end(), [] (const juce::File& a, const juce::File& b) {
        return a.getFullPathName().compareNatural (b.getFullPathName()) < 0;
    });
    return files;
}
} // namespace

//==============================================================================
// Keys from left to right, velocity from bottom to top; every zone is a box.
class MultiPanel::Map : public juce::Component, public juce::SettableTooltipClient
{
public:
    explicit Map (MultiPanel& p) : owner (p)
    {
        setTooltip ("Drag a zone to move it, or an edge to resize it. Alt-drag keeps its root key. Drag from an empty spot to select several, or Ctrl/Shift-click them. Double-click a zone to hear it on its own.");
    }

    float xOf (int key) const { return (float) key * (float) getWidth() / (float) kKeys; }
    float yOf (int velocity) const { return (1.0f - (float) velocity / 127.0f) * (float) getHeight(); } // top edge
    int keyAt (float x) const { return juce::jlimit (0, 127, (int) (x * (float) kKeys / (float) juce::jmax (1, getWidth()))); }
    int velocityAt (float y) const { return juce::jlimit (1, 127, 127 - (int) (y * 127.0f / (float) juce::jmax (1, getHeight()))); }
    juce::Rectangle<float> boxOf (const Zone& z) const
    {
        return juce::Rectangle<float>::leftTopRightBottom (xOf (z.key.lo), yOf (z.velocity.hi), xOf (z.key.hi + 1), yOf (z.velocity.lo - 1));
    }

    // Round-robin partners cover the same keys, as do samples the SELECT knob picks from, so each is
    // shown as a slice of the box.
    juce::Rectangle<float> sliceOf (const Zone& z) const
    {
        auto box = boxOf (z);
        for (const auto& [turn, turns] : { owner.selectPlaceOf (z), owner.turnOf (z),
                                           ms::layerPlaceOf (owner.instrument().getModel().zones, z) })
        {
            const float h = box.getHeight() / (float) turns;
            box = box.withY (box.getY() + h * (float) turn).withHeight (h);
        }
        return box;
    }

    void paint (juce::Graphics& g) override
    {
        const auto& theme = owner.proc.theme;
        g.fillAll (theme.panelSunken());
        for (int k = 0; k < kKeys; ++k)
        {
            if (isBlackKey (k))
            {
                g.setColour (juce::Colours::black.withAlpha (0.22f));
                g.fillRect (xOf (k), 0.0f, xOf (k + 1) - xOf (k), (float) getHeight());
            }
            if (k % 12 == 0)
            {
                g.setColour (theme.border());
                g.drawVerticalLine ((int) xOf (k), 0.0f, (float) getHeight());
            }
        }
        g.setColour (theme.borderSoft());
        for (int v : { 32, 64, 96 })
            g.drawHorizontalLine ((int) yOf (v), 0.0f, (float) getWidth());

        const auto& zones = owner.instrument().getModel().zones;
        for (int pass = 0; pass < 2; ++pass) // the selected ones on top
            for (const auto& z : zones)
                if ((owner.selection.count (z.id) > 0) == (pass == 1))
                    paintZone (g, z, pass == 1);

        if (zones.empty())
        {
            g.setColour (text);
            g.setFont (font (textTitle, true));
            g.drawText ("Drop a sample on the key you want", getLocalBounds().withTrimmedBottom (26), juce::Justification::centred);
            g.setColour (textMid);
            g.setFont (font (textBody));
            g.drawText ("Or drop a whole folder: files named by note (\"Piano C3.wav\") find their own keys", getLocalBounds().withTrimmedTop (30), juce::Justification::centred);
        }
        if (! selectBox.isEmpty())
        {
            g.setColour (theme.accent().withAlpha (0.15f));
            g.fillRect (selectBox);
            g.setColour (theme.accent());
            g.drawRect (selectBox, 1.0f);
        }
        if (hover.x >= 0)
        {
            const auto accent = theme.accent();
            g.setColour (accent);
            g.drawRect (getLocalBounds(), 2);
            const int key = keyAt ((float) hover.x);
            int edges = 0;
            const auto* target = ms::find (zones, zoneAt (hover.toFloat(), false, edges));
            const auto mark = target != nullptr ? boxOf (*target)
                                                : juce::Rectangle<float> (xOf (key), 0.0f, xOf (key + 1) - xOf (key), (float) getHeight());
            g.setColour (accent.withAlpha (0.45f));
            g.fillRect (mark);
            g.setColour (accent);
            g.drawRect (mark, 2.0f);
            const auto label = target != nullptr ? "Add to " + juce::String::fromUTF8 (target->name.c_str()) : "Put on " + noteName (key);
            const juce::Rectangle<int> plate (juce::jlimit (0, juce::jmax (0, getWidth() - 230), hover.x + 14), juce::jmax (4, hover.y - 30), 226, 22);
            g.setColour (bg);
            g.fillRect (plate);
            g.setFont (font (textBody, true));
            g.setColour (text);
            g.drawText (label, plate.reduced (6, 0), juce::Justification::centredLeft);
        }
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        int edges = 0;
        zoneAt (e.position, false, edges);
        setMouseCursor (cursorFor (edges));
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        owner.focusEditor();
        originals.clear();
        dragEdges = 0;
        dragged = false;
        if (e.mods.isPopupMenu())
        {
            // Right-click: DISTRIBUTE, here. On a sample that isn't selected, that sample first.
            int edges = 0;
            if (const Id hit = zoneAt (e.position, false, edges); hit != 0 && owner.selection.count (hit) == 0)
                owner.select (hit, false);
            pressed = 0;
            boxing = false;
            owner.showDistributeMenu (true);
            return;
        }
        const Id hit = zoneAt (e.position, false, dragEdges);
        const bool add = e.mods.isCommandDown() || e.mods.isShiftDown();
        pressed = hit;
        wasSelected = owner.selection.count (hit) > 0;
        boxing = hit == 0 || add; // a drag from here draws a box, and adds to what was selected with Ctrl or Shift
        if (hit == 0)
        {
            if (! add)
                owner.select (0, false);
            before = owner.selection;
            return;
        }
        if (add || ! wasSelected)
            owner.select (hit, add);
        before = owner.selection;
        if (owner.selection.count (hit) == 0)
            return; // just deselected
        for (auto id : owner.withPartners (true))
            if (const auto* z = ms::find (owner.instrument().getModel().zones, id))
                originals.push_back (*z);
        downKey = keyAt (e.position.x);
        downVelocity = velocityAt (e.position.y);
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (! dragged && e.getDistanceFromDragStart() < 4)
            return;
        if (boxing)
        {
            dragged = true;
            selectBox = juce::Rectangle<float> (e.mouseDownPosition, e.position).getIntersection (getLocalBounds().toFloat());
            owner.selection = before;
            for (const auto& z : owner.instrument().getModel().zones)
                if (sliceOf (z).intersects (selectBox.expanded (0.5f))) // so that a level drag counts too
                    owner.selection.insert (z.id);
            owner.lastGesture = {};
            owner.refresh();
            return;
        }
        if (originals.empty())
            return;
        if (! dragged)
            owner.checkpoint();
        dragged = true;
        int dk = keyAt (e.position.x) - downKey, dv = velocityAt (e.position.y) - downVelocity;
        auto zones = originals;
        if (dragEdges == 0)
        {
            for (const auto& z : originals) // the group moves as one and stops at the sides
            {
                dk = juce::jlimit (-z.key.lo, 127 - z.key.hi, dk);
                dv = juce::jlimit (1 - z.velocity.lo, 127 - z.velocity.hi, dv);
            }
            for (auto& z : zones)
            {
                z.key.lo += dk;
                z.key.hi += dk;
                z.velocity.lo += dv;
                z.velocity.hi += dv;
                if (! e.mods.isAltDown())
                    z.root = juce::jlimit (0, 127, z.root + dk);
            }
        }
        else
            for (auto& z : zones)
            {
                if (dragEdges & leftEdge) z.key.lo = juce::jlimit (0, z.key.hi, z.key.lo + dk);
                if (dragEdges & rightEdge) z.key.hi = juce::jlimit (z.key.lo, 127, z.key.hi + dk);
                if (dragEdges & bottomEdge) z.velocity.lo = juce::jlimit (1, z.velocity.hi, z.velocity.lo + dv);
                if (dragEdges & topEdge) z.velocity.hi = juce::jlimit (z.velocity.lo, 127, z.velocity.hi + dv);
            }
        owner.setZones (zones);
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        // A plain click on a selected zone reaches the one underneath it.
        if (! dragged && pressed != 0 && wasSelected && ! e.mods.isCommandDown() && ! e.mods.isShiftDown())
        {
            int edges = 0;
            owner.select (zoneAt (e.position, owner.selection.size() == 1, edges), false);
        }
        originals.clear();
        boxing = false;
        selectBox = {};
        repaint();
    }

    void mouseDoubleClick (const juce::MouseEvent&) override
    {
        if (pressed != 0)
            owner.auditionZone (pressed);
    }

    juce::Point<int> hover { -1, -1 };

    enum Edge { leftEdge = 1, rightEdge = 2, topEdge = 4, bottomEdge = 8 };

    // The zone under the mouse: a selected one first, then the last added. `next` gives the one below that.
    Id zoneAt (juce::Point<float> p, bool next, int& edges) const;

private:
    static juce::MouseCursor cursorFor (int edges)
    {
        const bool across = (edges & (leftEdge | rightEdge)) != 0, along = (edges & (topEdge | bottomEdge)) != 0;
        return across && along ? juce::MouseCursor::UpDownLeftRightResizeCursor
               : across        ? juce::MouseCursor::LeftRightResizeCursor
               : along         ? juce::MouseCursor::UpDownResizeCursor
                               : juce::MouseCursor::NormalCursor;
    }

    void paintZone (juce::Graphics& g, const Zone& z, bool selected) const
    {
        const auto status = owner.instrument().statusOf (z.asset).state;
        const bool broken = status == ms::LoadState::Missing || status == ms::LoadState::Failed || status == ms::LoadState::NoRoom
                            || status == ms::LoadState::Cancelled;
        const auto colour = broken ? danger : owner.colourOf (z);
        const auto box = sliceOf (z).reduced (0.5f);
        g.setColour (colour.withAlpha (z.mute ? 0.08f : selected ? 0.45f : 0.22f));
        g.fillRect (box);
        if (status == ms::LoadState::Loading || status == ms::LoadState::Waiting)
        {
            g.setColour (colour.withAlpha (0.5f));
            g.fillRect (box.withTop (box.getBottom() - 3.0f).withWidth (box.getWidth() * owner.instrument().progressOf (z.asset)));
        }
        if (z.root >= z.key.lo && z.root <= z.key.hi) // a line at the key that plays it untouched
        {
            g.setColour (colour.withAlpha (selected ? 0.9f : 0.5f));
            const float x = (xOf (z.root) + xOf (z.root + 1)) * 0.5f;
            g.drawLine (x, box.getBottom() - juce::jmin (10.0f, box.getHeight()), x, box.getBottom(), 2.0f);
        }
        g.setColour (selected ? text : colour.withAlpha (0.8f));
        g.drawRect (box, selected ? 1.5f : 1.0f);
        if (box.getWidth() > 34.0f && box.getHeight() > 14.0f)
        {
            g.setFont (font (textMeta, selected));
            g.setColour (selected ? text : textMid);
            g.drawText (juce::String::fromUTF8 (z.name.c_str()), box.reduced (5.0f, 3.0f).withHeight (12.0f), juce::Justification::centredLeft);
        }
        if (owner.auditioningId == z.id)
        {
            juce::Path tri;
            tri.addTriangle ({ box.getX() + 3.0f, box.getY() + 3.0f }, { box.getX() + 12.0f, box.getY() + 8.0f }, { box.getX() + 3.0f, box.getY() + 13.0f });
            g.setColour (colour);
            g.fillPath (tri);
        }
    }

    MultiPanel& owner;
    std::vector<Zone> originals;
    Id pressed = 0;
    int dragEdges = 0, downKey = 0, downVelocity = 0;
    bool dragged = false, wasSelected = false, boxing = false;
    std::set<Id> before; // the selection a box adds to
    juce::Rectangle<float> selectBox;
};

ms::Id MultiPanel::Map::zoneAt (juce::Point<float> p, bool next, int& edges) const
{
    std::vector<const Zone*> hits;
    const auto& zones = owner.instrument().getModel().zones;
    for (auto it = zones.rbegin(); it != zones.rend(); ++it)
        if (sliceOf (*it).contains (p))
            hits.push_back (&*it);
    edges = 0;
    if (hits.empty())
        return 0;
    size_t pick = 0;
    for (size_t i = 0; i < hits.size(); ++i)
        if (owner.selection.count (hits[i]->id) > 0)
        {
            pick = i;
            break;
        }
    if (next)
        pick = (pick + 1) % hits.size();
    const auto box = boxOf (*hits[pick]);
    const float gx = juce::jmin (5.0f, box.getWidth() * 0.3f), gy = juce::jmin (5.0f, box.getHeight() * 0.3f);
    edges = (p.x < box.getX() + gx ? leftEdge : 0) | (p.x > box.getRight() - gx ? rightEdge : 0)
            | (p.y < box.getY() + gy ? topEdge : 0) | (p.y > box.getBottom() - gy ? bottomEdge : 0);
    return hits[pick]->id;
}

//==============================================================================
// Every zone on a row of its own: its name, then its keys (above the keyboard), velocities and share of
// the SELECT knob as bars. Samples on the same keys, which hide one another in the map, are all in reach.
class MultiPanel::List : public juce::Component, public juce::SettableTooltipClient, private juce::ScrollBar::Listener
{
public:
    explicit List (MultiPanel& p) : owner (p)
    {
        setTooltip ("Click a row to select it, Ctrl or Shift-click for more. Drag a bar to move it, or its ends to resize it; Alt-drag an end to fade it. Drop a sample on a row to add to it. Double-click a row to hear it on its own.");
        addAndMakeVisible (bar);
        bar.setAutoHide (true);
        bar.addListener (this);
    }

    juce::Rectangle<int> keyColumn() const { return column (keys); }

    void resized() override
    {
        bar.setBounds (getLocalBounds().withTrimmedTop (headerHeight).removeFromRight (barWidth));
        limitScroll();
    }

    void update()
    {
        limitScroll();
        repaint();
    }

    void reveal (Id id)
    {
        const int row = rowOfZone (id), page = getHeight() - headerHeight;
        if (row >= 0)
            scroll = juce::jlimit (juce::jmax (0, (row + 1) * rowHeight - page), row * rowHeight, scroll);
        limitScroll();
    }

    Id zoneAt (juce::Point<int> p) const
    {
        const auto& zones = owner.instrument().getModel().zones;
        const int row = p.y < headerHeight ? -1 : (p.y - headerHeight + scroll) / rowHeight;
        return juce::isPositiveAndBelow (row, (int) zones.size()) && getLocalBounds().contains (p) ? zones[(size_t) row].id : 0;
    }

    void setHover (juce::Point<int> p)
    {
        const Id now = p.x >= 0 ? zoneAt (p) : 0;
        const bool in = p.x >= 0;
        if (now != hover || in != hovering)
        {
            hover = now;
            hovering = in;
            repaint();
        }
    }

    void paint (juce::Graphics& g) override
    {
        const auto& theme = owner.proc.theme;
        const auto accent = theme.accent();
        const auto& zones = owner.instrument().getModel().zones;
        g.fillAll (theme.panelSunken());
        {
            juce::Graphics::ScopedSaveState clip (g);
            g.reduceClipRegion (getLocalBounds().withTrimmedTop (headerHeight));
            const auto keyArea = column (keys).toFloat();
            for (int k = 0; k <= kKeys; k += 12)
            {
                g.setColour (theme.border());
                g.fillRect (keyArea.getX() + keyArea.getWidth() * (float) k / (float) kKeys, (float) headerHeight, 1.0f, (float) getHeight());
            }
            for (size_t i = 0; i < zones.size(); ++i)
            {
                const auto row = rowBounds ((int) i);
                if (row.getBottom() > headerHeight && row.getY() < getHeight())
                    paintRow (g, zones[i], row);
            }
            // Where the knob is now: it plays the bars this line crosses.
            if (owner.usesSelect() && ! zones.empty())
            {
                const auto area = column (selects).toFloat();
                g.setColour (text);
                g.fillRect (area.getX() + area.getWidth() * owner.selectValue() - 0.75f, (float) headerHeight, 1.5f,
                            (float) juce::jmin (getHeight() - headerHeight, (int) zones.size() * rowHeight - scroll));
            }
        }
        g.setColour (theme.panel());
        g.fillRect (getLocalBounds().removeFromTop (headerHeight));
        g.setFont (font (textMicro, true));
        g.setColour (dim);
        const char* titles[] = { "KEYS", "VELOCITY", "SELECT" };
        g.drawText ("SAMPLE", juce::Rectangle<int> (10, 0, nameWidth(), headerHeight), juce::Justification::centredLeft);
        for (int c = 0; c < 3; ++c)
        {
            auto head = column ((Column) c).withY (0).withHeight (headerHeight);
            g.setColour (dim);
            g.drawText (titles[c], head, juce::Justification::centred);
            if (c == keys)
                continue;
            g.drawText (c == velocities ? "1" : "0", head, juce::Justification::centredLeft);
            g.drawText (c == velocities ? "127" : "100", head, juce::Justification::centredRight);
        }
        g.setColour (theme.border());
        g.fillRect (0, headerHeight - 1, getWidth(), 1);

        if (zones.empty())
        {
            g.setColour (text);
            g.setFont (font (textTitle, true));
            g.drawText ("Drop samples here", getLocalBounds(), juce::Justification::centred);
        }
        if (hovering)
        {
            g.setColour (accent);
            const int row = rowOfZone (hover);
            g.drawRect (row >= 0 ? rowBounds (row) : getLocalBounds(), 2);
        }
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        const auto hit = hitAt (e.position);
        setMouseCursor (hit.edge != whole && hit.bar ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::NormalCursor);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        owner.focusEditor();
        originals.clear();
        dragged = false;
        const auto& zones = owner.instrument().getModel().zones;
        down = hitAt (e.position);
        wasSelected = owner.selection.count (down.zone) > 0;
        if (e.mods.isPopupMenu())
        {
            // Right-click: DISTRIBUTE, here. On a sample that isn't selected, that sample first.
            if (down.zone != 0 && ! wasSelected)
                owner.select (down.zone, false);
            down = {};
            owner.showDistributeMenu (true);
            return;
        }
        if (down.zone == 0)
        {
            owner.select (0, false);
            return;
        }
        const int from = rowOfZone (owner.lead), to = rowOfZone (down.zone);
        if (e.mods.isShiftDown() && from >= 0)
        {
            for (int i = juce::jmin (from, to); i <= juce::jmax (from, to); ++i)
                owner.selection.insert (zones[(size_t) i].id);
            owner.refresh();
            return;
        }
        if (e.mods.isCommandDown())
        {
            owner.select (down.zone, true);
            return;
        }
        if (! wasSelected)
            owner.select (down.zone, false);
        else
        {
            owner.lead = down.zone;
            owner.refresh();
        }
        if (down.bar)
            for (auto id : owner.withPartners (true))
                if (const auto* z = ms::find (zones, id))
                    originals.push_back (*z);
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (originals.empty() || (! dragged && std::abs (e.getDistanceFromDragStartX()) < 3))
            return;
        if (! dragged)
            owner.checkpoint();
        dragged = true;
        const double part = e.getDistanceFromDragStartX() / (double) juce::jmax (1, column (down.column).getWidth());
        auto changed = originals;
        if (down.column == selects)
            drag (changed, &Zone::select, (float) (std::round (part * 100.0) / 100.0), 0.0f, 1.0f, 0.01f, e.mods.isAltDown());
        else if (down.column == velocities)
            drag (changed, &Zone::velocity, (int) std::lround (part * 127.0), 1, 127, 0, e.mods.isAltDown());
        else
        {
            const int by = drag (changed, &Zone::key, (int) std::lround (part * kKeys), 0, 127, 0, e.mods.isAltDown());
            if (down.edge == whole)
                for (auto& z : changed)
                    z.root = juce::jlimit (0, 127, z.root + by); // as in the map
        }
        owner.setZones (changed);
    }

    void mouseUp (const juce::MouseEvent& e) override
    {
        if (! dragged && down.zone != 0 && wasSelected && ! e.mods.isCommandDown() && ! e.mods.isShiftDown() && owner.selection.size() > 1)
            owner.select (down.zone, false);
        originals.clear();
    }

    void mouseDoubleClick (const juce::MouseEvent&) override
    {
        if (down.zone != 0)
            owner.auditionZone (down.zone);
    }

    void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& wheel) override
    {
        scroll -= juce::roundToInt (wheel.deltaY * 160.0f);
        update();
    }

private:
    enum Column { keys, velocities, selects };
    enum Edge { whole, low, high };
    struct Hit
    {
        Id zone = 0;
        bool bar = false;
        Column column = keys;
        Edge edge = whole;
    };
    static constexpr int headerHeight = 18, rowHeight = 21, barWidth = 8;

    int nameWidth() const { return juce::jlimit (130, 220, getWidth() / 6); }
    juce::Rectangle<int> column (Column c) const
    {
        auto r = getLocalBounds().withTrimmedLeft (nameWidth() + 10).withTrimmedRight (barWidth + 4).withTrimmedTop (headerHeight);
        const int side = juce::jlimit (110, 190, getWidth() / 7);
        const auto right = r.removeFromRight (side);
        r.removeFromRight (12);
        const auto middle = r.removeFromRight (side);
        r.removeFromRight (12);
        return c == selects ? right : c == velocities ? middle : r;
    }
    juce::Rectangle<int> rowBounds (int row) const { return { 0, headerHeight + row * rowHeight - scroll, getWidth() - barWidth, rowHeight }; }
    int rowOfZone (Id id) const
    {
        const auto& zones = owner.instrument().getModel().zones;
        for (size_t i = 0; i < zones.size(); ++i)
            if (zones[i].id == id)
                return (int) i;
        return -1;
    }

    // Low and high edge and the widths of the fades, as parts of the column.
    static std::array<float, 4> partsOf (const Zone& z, Column c)
    {
        if (c == keys)
            return { (float) z.key.lo / 128.0f, (float) (z.key.hi + 1) / 128.0f, (float) z.key.fadeIn / 128.0f, (float) z.key.fadeOut / 128.0f };
        if (c == velocities)
            return { (float) (z.velocity.lo - 1) / 127.0f, (float) z.velocity.hi / 127.0f, (float) z.velocity.fadeIn / 127.0f, (float) z.velocity.fadeOut / 127.0f };
        return { z.select.lo, z.select.hi, z.select.fadeIn, z.select.fadeOut };
    }
    juce::Rectangle<float> barOf (const Zone& z, Column c, juce::Rectangle<int> row) const
    {
        const auto area = column (c).toFloat();
        const auto p = partsOf (z, c);
        const float from = area.getX() + area.getWidth() * p[0], to = area.getX() + area.getWidth() * p[1];
        return { from, (float) row.getY() + 2.5f, juce::jmax (3.0f, to - from), (float) row.getHeight() - 5.0f };
    }

    Hit hitAt (juce::Point<float> p) const
    {
        Hit hit;
        hit.zone = zoneAt (p.toInt());
        const int row = rowOfZone (hit.zone);
        if (row < 0)
            return hit;
        const auto& z = owner.instrument().getModel().zones[(size_t) row];
        for (auto c : { keys, velocities, selects })
        {
            const auto b = barOf (z, c, rowBounds (row));
            if (p.x < b.getX() - 4.0f || p.x > b.getRight() + 4.0f)
                continue;
            hit.bar = true;
            hit.column = c;
            const float grip = juce::jlimit (1.0f, 6.0f, b.getWidth() * 0.3f);
            hit.edge = p.x < b.getX() + grip ? low : p.x > b.getRight() - grip ? high : whole;
            break;
        }
        return hit;
    }

    // Returns how far they moved: as a group they stop at the sides.
    template <typename R, typename V>
    V drag (std::vector<Zone>& zones, R Zone::* range, V by, V least, V most, V thinnest, bool fade) const
    {
        if (down.edge == whole)
        {
            for (const auto& z : originals)
                by = juce::jlimit (least - (z.*range).lo, most - (z.*range).hi, by);
            for (auto& z : zones)
            {
                (z.*range).lo += by;
                (z.*range).hi += by;
            }
            return by;
        }
        for (auto& z : zones)
        {
            auto& r = z.*range;
            const V width = r.hi - r.lo;
            if (fade)
                (down.edge == low ? r.fadeIn : r.fadeOut) = juce::jlimit (V (0), width, down.edge == low ? r.fadeIn + by : r.fadeOut - by);
            else if (down.edge == low)
                r.lo = juce::jlimit (least, juce::jmax (least, r.hi - thinnest), r.lo + by);
            else
                r.hi = juce::jlimit (juce::jmin (most, r.lo + thinnest), most, r.hi + by);
        }
        return by;
    }

    void paintRow (juce::Graphics& g, const Zone& z, juce::Rectangle<int> row) const
    {
        const auto& theme = owner.proc.theme;
        const bool selected = owner.selection.count (z.id) > 0;
        const auto colour = owner.colourOf (z);
        g.setColour (selected ? theme.accent().withAlpha (0.14f) : juce::Colours::transparentBlack);
        g.fillRect (row);
        g.setColour (theme.borderSoft());
        g.fillRect (row.removeFromBottom (1));
        g.setColour (colour);
        g.fillRect (row.withWidth (4));
        auto name = row.withTrimmedLeft (10).withWidth (nameWidth() - 4);
        if (owner.auditioningId == z.id)
        {
            juce::Path tri;
            const float midY = (float) row.getCentreY();
            tri.addTriangle ({ (float) name.getX() + 1.0f, midY - 5.0f }, { (float) name.getX() + 10.0f, midY }, { (float) name.getX() + 1.0f, midY + 5.0f });
            g.setColour (colour);
            g.fillPath (tri);
            name = name.withTrimmedLeft (12);
        }
        if (z.roundRobin != 0)
        {
            const auto [turn, turns] = owner.turnOf (z);
            g.setColour (theme.accent());
            g.setFont (font (textMicro, true));
            g.drawText (juce::String (turn + 1) + "/" + juce::String (turns), name.removeFromRight (26), juce::Justification::centredRight);
        }
        g.setColour (z.mute ? dim : selected ? text : textMid);
        g.setFont (font (textSmall, selected));
        g.drawText (juce::String::fromUTF8 (z.name.c_str()), name, juce::Justification::centredLeft);

        for (auto c : { keys, velocities, selects })
        {
            const auto b = barOf (z, c, row);
            const auto p = partsOf (z, c);
            const float all = (float) column (c).getWidth(), in = juce::jmin (p[2] * all, b.getWidth()), out = juce::jmin (p[3] * all, b.getWidth());
            juce::Path shape;
            shape.startNewSubPath (b.getX(), b.getBottom());
            shape.lineTo (b.getX() + in, b.getY());
            shape.lineTo (juce::jmax (b.getX() + in, b.getRight() - out), b.getY());
            shape.lineTo (b.getRight(), b.getBottom());
            shape.closeSubPath();
            const bool full = p[0] <= 0.0f && p[1] >= 1.0f;
            g.setColour (colour.withAlpha ((z.mute ? 0.12f : selected ? 0.6f : 0.35f) * (full ? 0.45f : 1.0f)));
            g.fillPath (shape);
            g.setColour (colour.withAlpha (full ? 0.35f : 0.9f));
            g.strokePath (shape, juce::PathStrokeType (1.0f));
            if (c == keys && z.root >= z.key.lo && z.root <= z.key.hi && z.key.hi > z.key.lo)
            {
                g.setColour (danger);
                g.fillRect ((float) column (keys).getX() + all * ((float) z.root + 0.5f) / 128.0f - 1.0f, b.getY(), 2.0f, b.getHeight());
            }
        }
    }

    void limitScroll()
    {
        const int page = juce::jmax (1, getHeight() - headerHeight), all = (int) owner.instrument().getModel().zones.size() * rowHeight;
        scroll = juce::jlimit (0, juce::jmax (0, all - page), scroll);
        bar.setRangeLimits (0.0, (double) juce::jmax (all, page), juce::dontSendNotification);
        bar.setCurrentRange (scroll, page, juce::dontSendNotification);
        bar.setVisible (all > page);
    }
    void scrollBarMoved (juce::ScrollBar*, double start) override
    {
        scroll = juce::roundToInt (start);
        repaint();
    }

    MultiPanel& owner;
    juce::ScrollBar bar { true };
    std::vector<Zone> originals;
    Hit down;
    Id hover = 0;
    int scroll = 0;
    bool hovering = false, dragged = false, wasSelected = false;
};

//==============================================================================
// Every key the same width, so it lines up with the map above it.
class MultiPanel::Keyboard : public juce::Component, public juce::SettableTooltipClient
{
public:
    explicit Keyboard (MultiPanel& p) : owner (p) { setTooltip ("Click to play: lower on the key is louder. The computer's A to ; keys play the pads."); }

    void paint (juce::Graphics& g) override
    {
        const auto accent = owner.proc.theme.accent();
        const auto* zone = owner.primary();
        const float w = (float) getWidth() / (float) kKeys, h = (float) getHeight();
        for (int k = 0; k < kKeys; ++k)
        {
            const juce::Rectangle<float> r ((float) k * w, 0.0f, w, h);
            g.setColour (owner.shownKeys[(size_t) k] ? accent : juce::Colour (isBlackKey (k) ? 0xff15181e : 0xffc9ced6));
            g.fillRect (r);
            g.setColour (juce::Colour (0xff3a414d));
            g.fillRect (r.withWidth (1.0f));
            if (zone != nullptr && zone->root == k)
            {
                g.setColour (danger);
                g.fillEllipse (r.withSizeKeepingCentre (juce::jmin (w, 7.0f), juce::jmin (w, 7.0f)).withY (5.0f));
            }
        }
        g.setFont (font (textMicro, true));
        for (int k = 0; k < kKeys; k += 12)
        {
            // On a plate: the name is wider than its key.
            const juce::Rectangle<float> plate ((float) k * w + 1.0f, h - 13.0f, 22.0f, 13.0f);
            g.setColour (juce::Colour (0xffc9ced6));
            g.fillRect (plate);
            g.setColour (juce::Colour (0xff15181e));
            g.drawText (noteName (k), plate, juce::Justification::centred);
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        owner.focusEditor();
        change (e);
    }
    void mouseDrag (const juce::MouseEvent& e) override { change (e); }
    void mouseUp (const juce::MouseEvent&) override { release(); }
    void release()
    {
        if (const int old = std::exchange (note, -1); old >= 0)
            owner.stop (old);
    }

private:
    void change (const juce::MouseEvent& e)
    {
        const int now = juce::jlimit (0, 127, (int) (e.position.x * (float) kKeys / (float) juce::jmax (1, getWidth())));
        if (now == note)
            return;
        release();
        note = now;
        owner.play (note, juce::jlimit (1, 127, (int) (140.0f * e.position.y / (float) juce::jmax (1, getHeight()))));
    }

    MultiPanel& owner;
    int note = -1;
};

//==============================================================================
// The shown zone's file, with its start and end (grabbed in the upper half) and loop (lower half).
class MultiPanel::Wave : public juce::Component, public juce::SettableTooltipClient
{
public:
    explicit Wave (MultiPanel& p) : owner (p)
    {
        setTooltip ("Yellow flag: where notes start playing (double-click it to put it back). White: start and end. The loop is in the lower half: its dot sets the crossfade, Alt-drag moves all of it. Points land on zero crossings; Ctrl-drag moves them slowly. Anywhere else, drag up or down to zoom and sideways to move; double-click shows everything.");
    }

    void paint (juce::Graphics& g) override
    {
        const auto& theme = owner.proc.theme;
        g.fillAll (theme.panelSunken());
        const auto* z = owner.primary();
        const auto audio = z != nullptr ? owner.instrument().getAudio (z->asset) : nullptr;
        if (audio == nullptr || audio->decoded->pcm.frames() <= 0)
        {
            g.setColour (dim);
            g.setFont (font (textBody));
            g.drawText (z == nullptr ? juce::String ("Select a zone to see its sample") : owner.describe (*z), getLocalBounds(), juce::Justification::centred);
            return;
        }
        const auto& file = *audio->decoded;
        follow (*z, file.pcm.frames());
        const float mid = waveHeight() * 0.5f;
        const float scale = waveformDisplayGain (file.overviewMin, file.overviewMax) * mid * 0.95f;
        const double perPixel = viewLen / juce::jmax (1, getWidth());
        const auto colour = owner.colourOf (*z);
        const float from = xOf (z->start), to = xOf (endOf (*z)), play = playX (*z);
        const int points = (int) juce::jmin (file.overviewMin.size(), file.overviewMax.size());
        const double perPoint = points > 0 ? (double) frames / points : 1.0;
        const bool coarse = points > 0 && perPixel >= perPoint * 0.5;
        for (int x = 0; x < getWidth(); ++x)
        {
            const double a = viewStart + x * perPixel, b = a + perPixel;
            float lo = 0.0f, hi = 0.0f;
            if (coarse)
            {
                const int first = juce::jlimit (0, points - 1, (int) (a / perPoint));
                const int last = juce::jlimit (first, points - 1, (int) (b / perPoint));
                for (int i = first; i <= last; ++i)
                {
                    lo = juce::jmin (lo, file.overviewMin[(size_t) i]);
                    hi = juce::jmax (hi, file.overviewMax[(size_t) i]);
                }
            }
            else
            {
                const int first = juce::jlimit (0, (int) frames - 1, (int) a);
                const int last = juce::jlimit (first, (int) frames - 1, (int) b);
                for (int i = first; i <= last; ++i)
                {
                    lo = juce::jmin (lo, file.pcm.left()[i], file.pcm.right()[i]);
                    hi = juce::jmax (hi, file.pcm.left()[i], file.pcm.right()[i]);
                }
            }
            const bool inside = (float) x >= from && (float) x <= to;
            const bool heard = inside && (z->loop || (z->reverse ? (float) x <= play : (float) x >= play));
            g.setColour (colour.withAlpha (heard ? 0.95f : inside ? 0.5f : 0.25f));
            g.drawVerticalLine (x, juce::jmax (0.0f, mid - hi * scale - 0.5f), juce::jmin (waveHeight(), mid - lo * scale + 0.5f));
        }
        if (z->loop)
        {
            const float a = xOf (z->loopStart), b = xOf (loopEndOf (*z));
            g.setColour (theme.accent().withAlpha (0.13f));
            g.fillRect (juce::Rectangle<float>::leftTopRightBottom (a, mid, b, waveHeight()));
            if (! z->pingPong)
            {
                // The crossfade: where the end of the loop fades out, and a dot to drag.
                const float seam = z->reverse ? a : b, dot = fadeX (*z);
                juce::Path fade;
                fade.addTriangle (dot, mid + fadeTop, seam, mid + fadeTop, seam, waveHeight());
                g.setColour (theme.accent().withAlpha (0.22f));
                g.fillPath (fade);
                g.setColour (theme.accent());
                g.drawLine (dot, mid + fadeTop, seam, waveHeight(), 1.2f);
                g.setColour (theme.panelSunken());
                g.fillEllipse (dot - 4.5f, mid + fadeTop - 4.5f, 9.0f, 9.0f);
                g.setColour (theme.accent());
                g.drawEllipse (dot - 4.0f, mid + fadeTop - 4.0f, 8.0f, 8.0f, 1.6f);
            }
            marker (g, a, theme.accent(), false, true);
            marker (g, b, theme.accent(), false, false);
        }
        marker (g, from, text, true, true);
        marker (g, to, text, true, false);

        // The play start: a flag that points the way it plays, just under the brackets' own.
        g.setColour (playColour);
        g.fillRect (z->reverse ? play - 1.5f : play, 0.0f, 1.5f, waveHeight());
        const float way = z->reverse ? -1.0f : 1.0f;
        juce::Path flag;
        flag.addTriangle (play, flagTop, play + way * flagWidth, flagTop + flagHeight * 0.5f, play, flagTop + flagHeight);
        g.fillPath (flag);

        g.setColour (text.withAlpha (0.85f));
        for (const float at : heads)
            g.fillRect (xOf ((int64_t) at) - 0.5f, 0.0f, 1.5f, waveHeight());
        paintTimes (g, *z, file.rate);
    }

    // Playing positions in the zone shown.
    void setHeads (std::vector<float> now)
    {
        if (now != heads)
        {
            heads = std::move (now);
            repaint();
        }
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        setMouseCursor (handleAt (e.position) != none ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::NormalCursor);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        owner.focusEditor();
        handle = handleAt (e.position);
        if (const auto* z = owner.primary(); handle == none && e.mods.isAltDown() && z != nullptr && z->loop && e.position.y > waveHeight() * 0.5f
                                             && e.position.y < waveHeight() && e.position.x > xOf (z->loopStart) && e.position.x < xOf (loopEndOf (*z)))
        {
            handle = loopMove;
            loopWas = { z->loopStart, loopEndOf (*z) };
        }
        if (handle != none)
            owner.checkpoint();
        viewLenFrom = viewLen;
        grabbed = viewStart + e.position.x * viewLen / juce::jmax (1, getWidth());
        grabbedFrame = (int64_t) std::llround (grabbed);
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        const auto* shown = owner.primary();
        if (shown == nullptr || frames <= 0)
            return;
        if (handle == none)
        {
            // Up zooms in and down zooms out, twice as far every 40 pixels; what was grabbed stays under the mouse.
            const int dy = e.getDistanceFromDragStartY(), slack = 4; // a level drag only moves along
            const double up = -(dy > slack ? dy - slack : dy < -slack ? dy + slack : 0);
            viewLen = juce::jlimit (juce::jmin (64.0, (double) frames), (double) frames, viewLenFrom * std::pow (2.0, -up / 40.0));
            viewStart = grabbed - e.position.x * viewLen / juce::jmax (1, getWidth());
            clampView();
            repaint();
            return;
        }
        auto z = *shown;
        const auto audio = owner.instrument().getAudio (shown->asset);
        if (audio == nullptr)
            return;
        // Ctrl/Cmd slows the drag to a tenth, for landing a point exactly; edit points then
        // snap to the nearest zero crossing, so loops and trims do not click.
        const double raw = viewStart + e.position.x * viewLen / juce::jmax (1, getWidth());
        const double fine = e.mods.isCtrlDown() || e.mods.isCommandDown() ? grabbed + (raw - grabbed) * 0.1 : raw;
        const int64_t atRaw = juce::jlimit<int64_t> (0, frames, (int64_t) std::llround (fine));
        const int64_t window = juce::jlimit<int64_t> (32, 4096, (int64_t) (viewLen / 200.0));
        const auto& pcm = audio->decoded->pcm;
        const int64_t at = snapToZeroCrossing (pcm.left(), pcm.right(), frames, atRaw, window);
        const int64_t gap = juce::jmin<int64_t> (ms::kMinLoopFrames, frames);
        const auto end = endOf (z), loopEnd = loopEndOf (z);
        if (handle == start) z.start = juce::jlimit<int64_t> (0, juce::jmax<int64_t> (0, end - gap), at);
        if (handle == finish) z.end = at >= frames ? -1 : juce::jmax<int64_t> (z.start + gap, at);
        if (handle == playStart)
        {
            // The PLAY START knob has already moved the flag on by its share of what is left.
            const double off = offset(), first = (double) z.start, last = (double) juce::jmax (z.start, end - 1);
            const double to = z.reverse ? first : last;
            const double p = off < 0.999 ? ((double) at - off * to) / (1.0 - off) : (z.reverse ? last : first);
            const bool home = z.reverse ? p >= last - 1.0 : p <= first + 1.0;
            z.play = home ? -1 : std::llround (juce::jlimit (first, last, p));
        }
        if (handle == loopStart) z.loopStart = juce::jlimit<int64_t> (z.start, juce::jmax<int64_t> (z.start, loopEnd - gap), at);
        if (handle == loopFinish) z.loopEnd = at >= end ? -1 : juce::jmax<int64_t> (juce::jmax (z.start, z.loopStart) + gap, at);
        if (handle == loopFade)
        {
            const double seam = (double) (z.reverse ? z.loopStart : loopEnd), most = ms::loopFade (outsideOf (z), (double) (loopEnd - z.loopStart), 1.0).frames;
            z.loopFade = (float) juce::jlimit (0.0, 1.0, (z.reverse ? (double) atRaw - seam : seam - (double) atRaw) / juce::jmax (1.0, most));
        }
        if (handle == loopMove)
        {
            const auto length = loopWas.second - loopWas.first;
            const auto by = atRaw - grabbedFrame;
            const int64_t hi = juce::jmax<int64_t> (z.start, end - length);
            const int64_t wanted = loopWas.first + by;
            z.loopStart = juce::jlimit<int64_t> (z.start, hi, wanted);
            // Snap only a position the user actually reached: one stopped by the clamp (the
            // loop's end landing exactly on the sample's end, say) stays exactly there.
            if (z.loopStart == wanted)
                z.loopStart = juce::jlimit<int64_t> (z.start, hi,
                                                     snapToZeroCrossing (pcm.left(), pcm.right(), frames, z.loopStart, window));
            z.loopEnd = z.loopStart + length >= end ? -1 : z.loopStart + length;
        }
        owner.setZones ({ z });
    }

    void mouseUp (const juce::MouseEvent&) override { handle = none; }
    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        if (handleAt (e.position) == playStart)
        {
            auto z = *owner.primary();
            z.play = -1;
            owner.setZones ({ z });
            return;
        }
        viewStart = 0.0;
        viewLen = juce::jmax (1.0, (double) frames);
        repaint();
    }

    void mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override
    {
        if (frames <= 0)
            return;
        const double p = e.position.x / juce::jmax (1, getWidth()), centre = viewStart + p * viewLen;
        viewLen = juce::jlimit (juce::jmin (64.0, (double) frames), (double) frames, viewLen * std::pow (2.0, -wheel.deltaY * 2.0));
        viewStart = centre - p * viewLen;
        clampView();
        repaint();
    }

private:
    enum Handle { none, start, finish, loopStart, loopFinish, playStart, loopFade, loopMove };
    static constexpr float fadeTop = 8.0f;
    static constexpr float flagTop = 14.0f, flagWidth = 11.0f, flagHeight = 13.0f;
    static constexpr int timesHeight = 18;
    const juce::Colour playColour { 0xffffd84a };

    float waveHeight() const { return (float) juce::jmax (1, getHeight() - timesHeight); }
    double offset() const { return (double) owner.proc.apvts.getRawParameterValue ("msPlay")->load() / 100.0; }
    float playX (const Zone& z) const { return xOf ((int64_t) ms::playFrom (z.play, z.start, endOf (z), z.reverse, offset())); }

    void paintTimes (juce::Graphics& g, const Zone& z, double rate) const
    {
        auto row = getLocalBounds().removeFromBottom (timesHeight);
        g.setColour (owner.proc.theme.panel());
        g.fillRect (row);
        auto seconds = [rate] (double frame) {
            const double s = frame / juce::jmax (1.0, rate);
            return s < 1.0 ? juce::String (s * 1000.0, 1) + " ms" : juce::String (s, 2) + " s";
        };
        auto item = [&] (const juce::String& name, const juce::String& value, juce::Colour c, bool right) {
            auto cell = right ? row.removeFromRight (124) : row.removeFromLeft (124);
            g.setColour (dim);
            g.setFont (font (textMicro, true));
            g.drawText (name, cell.removeFromLeft (64), juce::Justification::centredLeft);
            g.setColour (c);
            g.setFont (font (textSmall));
            g.drawText (value, cell, juce::Justification::centredLeft);
        };
        item ("PLAY FROM", seconds (ms::playFrom (z.play, z.start, endOf (z), z.reverse, offset())), playColour, false);
        item ("START", seconds ((double) z.start), text, false);
        item ("END", seconds ((double) endOf (z)), text, false);
        if (z.loop)
        {
            item ("LOOP END", seconds ((double) loopEndOf (z)), owner.proc.theme.accent(), true);
            item ("LOOP START", seconds ((double) z.loopStart), owner.proc.theme.accent(), true);
        }
    }

    void follow (const Zone& z, int length)
    {
        if (z.id == shownZone && z.asset == shownAsset && length == frames)
            return;
        shownZone = z.id;
        shownAsset = z.asset;
        frames = length;
        viewStart = 0.0;
        viewLen = juce::jmax (1.0, (double) frames);
        const double used = (double) (endOf (z) - z.start);
        if (used > 0.0 && used < 0.6 * viewLen) // a slice of something longer: close up, with a bit around it
        {
            viewLen = juce::jmin (viewLen, juce::jmax (64.0, used * 1.3));
            viewStart = (double) z.start - used * 0.15;
            clampView();
        }
    }
    void clampView() { viewStart = juce::jlimit (0.0, juce::jmax (0.0, (double) frames - viewLen), viewStart); }
    float xOf (int64_t frame) const { return (float) (((double) frame - viewStart) / viewLen * getWidth()); }
    int64_t endOf (const Zone& z) const { return z.end < 0 ? frames : juce::jmin (z.end, frames); }
    int64_t loopEndOf (const Zone& z) const { return z.loopEnd < 0 ? endOf (z) : juce::jmin (z.loopEnd, endOf (z)); }

    double outsideOf (const Zone& z) const { return (double) (z.reverse ? endOf (z) - loopEndOf (z) : z.loopStart - z.start); }
    float fadeX (const Zone& z) const
    {
        const auto frames1 = (int64_t) ms::loopFade (outsideOf (z), (double) (loopEndOf (z) - z.loopStart), (double) z.loopFade).frames;
        return xOf (z.reverse ? z.loopStart + frames1 : loopEndOf (z) - frames1);
    }

    Handle handleAt (juce::Point<float> p) const
    {
        const auto* z = owner.primary();
        if (z == nullptr || frames <= 0 || z->asset != shownAsset)
            return none;
        if (p.y >= waveHeight())
            return none;
        // The flag itself always wins, so it can be taken off a bracket it sits on.
        const float play = playX (*z), ahead = (p.x - play) * (z->reverse ? -1.0f : 1.0f);
        if (p.y >= flagTop - 1.0f && p.y <= flagTop + flagHeight + 1.0f && ahead >= -4.0f && ahead <= flagWidth + 2.0f)
            return playStart;
        const bool lower = z->loop && p.y > waveHeight() * 0.5f;
        if (lower && ! z->pingPong && p.getDistanceFrom ({ fadeX (*z), waveHeight() * 0.5f + fadeTop }) < 9.0f)
            return loopFade;
        const float a = std::abs (p.x - xOf (lower ? z->loopStart : z->start)), b = std::abs (p.x - xOf (lower ? loopEndOf (*z) : endOf (*z)));
        if (std::abs (p.x - play) < juce::jmin (6.0f, a, b))
            return playStart;
        if (juce::jmin (a, b) > 9.0f)
            return none;
        return a <= b ? (lower ? loopStart : start) : (lower ? loopFinish : finish);
    }

    void marker (juce::Graphics& g, float x, juce::Colour c, bool upper, bool opening) const
    {
        x = opening ? x : x - 2.0f;
        const float h = waveHeight();
        g.setColour (c);
        g.fillRect (x, upper ? 0.0f : h * 0.5f, 2.0f, upper ? h : h * 0.5f);
        g.fillRect (opening ? x : x - 6.0f, upper ? 0.0f : h - 12.0f, 8.0f, 12.0f);
    }

    MultiPanel& owner;
    Id shownAsset = 0, shownZone = 0;
    int64_t frames = 0;
    double viewStart = 0.0, viewLen = 1.0, viewLenFrom = 1.0, grabbed = 0.0;
    int64_t grabbedFrame = 0;
    Handle handle = none;
    std::pair<int64_t, int64_t> loopWas;
    std::vector<float> heads; // frames
};

//==============================================================================
MultiPanel::MultiPanel (FlayrChopProcessor& p)
    : proc (p), map (std::make_unique<Map> (*this)), list (std::make_unique<List> (*this)), keyboard (std::make_unique<Keyboard> (*this)), wave (std::make_unique<Wave> (*this))
{
    typedNotes.fill (-1);
    addAndMakeVisible (*map);
    addChildComponent (*list);
    for (auto* b : { &mapBtn, &listBtn })
    {
        addAndMakeVisible (*b);
        b->setTooltip (b == &mapBtn ? "Show the samples as boxes over the keyboard" : "Show every sample on its own row, with its keys, velocities and share of the SELECT knob");
        b->onClick = [this, b] { showList (b == &listBtn); };
    }
    addAndMakeVisible (*keyboard);
    addAndMakeVisible (*wave);
    proc.multiPadFace = [this] (int pad, PadFace& face, juce::Graphics& g) { padFace (pad, face, g); };

    addAndMakeVisible (addBtn);
    addBtn.getProperties().set ("primary", true);
    addBtn.setTooltip ("Choose audio files, or drop files and folders on the map");
    addBtn.onClick = [this] { chooseFiles(); };
    addAndMakeVisible (deleteBtn);
    deleteBtn.getProperties().set ("danger", true);
    deleteBtn.setTooltip ("Delete the selected zones (Delete)");
    deleteBtn.onClick = [this] { deleteSelected(); };
    addAndMakeVisible (clearBtn);
    clearBtn.setTooltip ("Remove every zone (undo brings them back)");
    clearBtn.onClick = [this] {
        for (const auto& z : instrument().getModel().zones)
            selection.insert (z.id);
        deleteSelected();
    };

    addAndMakeVisible (distributeBtn);
    distributeBtn.setTooltip ("Give the selected samples equal key or velocity ranges (all samples if none are selected). Right-click the map or the list for the same menu.");
    distributeBtn.onClick = [this] { showDistributeMenu(); };

    auto setUpLabel = [this] (juce::Label& l, float size, bool bold, juce::Colour c) {
        addAndMakeVisible (l);
        l.setFont (font (size, bold));
        l.setColour (juce::Label::textColourId, c);
        l.setMinimumHorizontalScale (0.8f);
    };
    setUpLabel (importLabel, textCaption, true, dim);
    importLabel.setText ("NEW SAMPLES", juce::dontSendNotification);
    setUpLabel (zoneLabel, textBody + 1.0f, true, text);
    setUpLabel (zoneInfo, textSmall, false, textMid);

    addAndMakeVisible (importMode);
    importMode.addItem ("By name (C3)", (int) ImportMode::NamesC3);
    importMode.addItem ("By name (C4)", (int) ImportMode::NamesC4);
    importMode.addItem ("One key each", (int) ImportMode::OneKeyEach);
    importMode.addItem ("Velocity split", (int) ImportMode::VelocitySplit);
    importMode.addItem ("Layer", (int) ImportMode::Layers);
    importMode.addItem ("Round robin", (int) ImportMode::RoundRobin);
    importMode.addItem ("SELECT knob", (int) ImportMode::Select);
    importMode.setSelectedId ((int) ImportMode::NamesC3, juce::dontSendNotification);
    importMode.setTooltip ("Where new samples go. By name: on the note in the file's name, where middle C is C3 or C4. Velocity split: harder hits play the next file. Layer: all together. Round robin: they take turns. SELECT knob: it picks one. Files without a note in their name get one key each.");

    addAndMakeVisible (replaceBtn);
    replaceBtn.setTooltip ("Use another file for this sample, or find a missing one");
    replaceBtn.onClick = [this] { replaceFile(); };
    addAndMakeVisible (editSliceBtn);
    editSliceBtn.setTooltip ("Edit this slice in the track waveform: its cue and boundaries live there with the other slices");
    editSliceBtn.onClick = [this] {
        if (const auto* z = primary(); z != nullptr && z->chop >= 0 && onEditSlice)
            onEditSlice (z->chop);
    };

    auto setUpToggle = [this] (juce::TextButton& b, bool Zone::* field, const juce::String& tip) {
        addAndMakeVisible (b);
        b.setTooltip (tip);
        b.onClick = [this, field] {
            if (const auto* z = primary())
            {
                const bool on = ! (z->*field);
                edit ({}, false, [field, on] (Zone& zone) { zone.*field = on; });
            }
        };
    };
    setUpToggle (reverseBtn, &Zone::reverse, "Play backwards");
    setUpToggle (loopBtn, &Zone::loop, "Repeat the loop while the note is held: set it in the waveform's lower half. Click again to go back and forth (ping-pong), and again for no loop.");
    loopBtn.onClick = [this] {
        if (const auto* z = primary())
        {
            const bool on = ! z->loop || ! z->pingPong, back = z->loop && ! z->pingPong;
            edit ({}, false, [on, back] (Zone& zone) {
                zone.loop = on;
                zone.pingPong = back;
                zone.oneShot = zone.oneShot && ! on;
            });
        }
    };
    setUpToggle (oneShotBtn, &Zone::oneShot, "Play it to its end, however short the key is held");
    oneShotBtn.onClick = [this] {
        if (const auto* z = primary())
        {
            const bool on = ! z->oneShot;
            edit ({}, false, [on] (Zone& zone) {
                zone.oneShot = on;
                zone.loop = zone.loop && ! on;
            });
        }
    };
    setUpToggle (muteBtn, &Zone::mute, "Silence this zone");
    setUpToggle (soloBtn, &Zone::solo, "Hear only soloed zones");
    for (auto entry : { std::pair<juce::TextButton*, int> { &prevBtn, -1 }, { &nextBtn, 1 } })
    {
        auto* b = entry.first;
        const int by = entry.second;
        addAndMakeVisible (*b);
        b->setTooltip ("The other samples on the same keys: each has its own start, end, loop and knobs");
        b->onClick = [this, by] { stepStack (by); };
    }
    addAndMakeVisible (turnsBtn);
    turnsBtn.setTooltip ("The selected zones take turns, one a note, on the keys of the last one clicked. Click again to split them up.");
    turnsBtn.onClick = [this] { toggleRoundRobin(); };

    const std::pair<const char*, const char*> params[] = { { "VOLUME", "msGain" }, { "PLAY START", "msPlay" }, { "SELECT", "msSelect" }, { "PITCH", "msPitch" }, { "GLIDE", "msGlide" } };
    const char* units[] = { " dB", " %", " %", " st", " ms" };
    for (size_t i = 0; i < controls.size(); ++i)
    {
        setUpKnob (controls[i], params[i].first);
        controls[i].attachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (proc.apvts, params[i].second, controls[i].slider);
        controls[i].slider.setTextValueSuffix (units[i]);
    }
    controls[playKnob].slider.setTooltip ("Moves every sample's play start from its yellow flag towards its end. Automate it to scan through samples.");
    controls[playKnob].slider.onValueChange = [this] { wave->repaint(); };
    controls[selectKnob].slider.setTooltip ("Picks which of the samples on a key plays. To set it up: DISTRIBUTE, then Select; or drop a sample on another and choose Select. Automate it to switch samples.");
    controls[selectKnob].slider.onValueChange = [this] {
        // Turned by hand, the editor shows what it picks.
        if (const auto* z = primary(); z != nullptr && usesSelect() && controls[selectKnob].slider.isMouseButtonDown() && ! isPicked (*z))
            for (auto id : stackOf (*z))
                if (const auto* other = ms::find (instrument().getModel().zones, id); other != nullptr && isPicked (*other))
                {
                    select (id, false);
                    break;
                }
        list->repaint();
        padsChanged();
    };
    controls[3].slider.getProperties().set ("bipolar", true);
    controls[4].slider.setTooltip ("How long a note takes to slide there from the pitch of the one before");
    addAndMakeVisible (liveBtn);
    liveBtn.setClickingTogglesState (true);
    liveBtn.setTooltip ("On: SELECT also changes the notes that are sounding, through the samples' SELECT ranges and fades (the 8 nearest). Off: only new notes follow it.");
    liveAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (proc.apvts, "msLiveSelect", liveBtn);

    addAndMakeVisible (monoBtn);
    monoBtn.setClickingTogglesState (true);
    monoBtn.setTooltip ("Poly plays chords. In mono a note cuts the one before it.");
    monoBtn.onStateChange = [this] { monoBtn.setButtonText (monoBtn.getToggleState() ? "MONO" : "POLY"); };
    monoAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (proc.apvts, "msMono", monoBtn);

    auto moveLo = [] (auto& r, auto v) { r.lo = v; r.hi = juce::jmax (r.hi, v); };
    auto moveHi = [] (auto& r, auto v) { r.hi = v; r.lo = juce::jmin (r.lo, v); };
    addKnob ("ROOT", 0, 127, 1, 60, false, [] (const Zone& z) { return z.root; }, [] (Zone& z, double v) { z.root = (int) v; }, "The key that plays the sample at its own pitch");
    addKnob ("LOW KEY", 0, 127, 1, 0, true, [] (const Zone& z) { return z.key.lo; }, [=] (Zone& z, double v) { moveLo (z.key, (int) v); }, "The lowest key that plays it");
    addKnob ("HIGH KEY", 0, 127, 1, 127, true, [] (const Zone& z) { return z.key.hi; }, [=] (Zone& z, double v) { moveHi (z.key, (int) v); }, "The highest key that plays it");
    for (auto& k : knobs)
    {
        k->slider.textFromValueFunction = [] (double v) { return noteName ((int) v); };
        k->slider.valueFromTextFunction = [] (const juce::String& s) { return (double) noteFromText (s); };
        k->slider.updateText();
    }
    addKnob ("LOW VEL", 1, 127, 1, 1, true, [] (const Zone& z) { return z.velocity.lo; }, [=] (Zone& z, double v) { moveLo (z.velocity, (int) v); }, "The softest hit that plays it");
    addKnob ("HIGH VEL", 1, 127, 1, 127, true, [] (const Zone& z) { return z.velocity.hi; }, [=] (Zone& z, double v) { moveHi (z.velocity, (int) v); }, "The hardest hit that plays it");
    addKnob ("GAIN", -60, 24, 0.1, 0, false, [] (const Zone& z) { return z.gainDb; }, [] (Zone& z, double v) { z.gainDb = (float) v; }, "In dB");
    knobs.back()->slider.setSkewFactorFromMidPoint (-6.0);
    addKnob ("PAN", -100, 100, 1, 0, false, [] (const Zone& z) { return z.pan * 100.0; }, [] (Zone& z, double v) { z.pan = (float) (v / 100.0); }, "Left to right");
    knobs.back()->slider.getProperties().set ("bipolar", true);
    addKnob ("TUNE", -24, 24, 1, 0, false, [] (const Zone& z) { return z.semis; }, [] (Zone& z, double v) { z.semis = (float) v; },
             "This sample's pitch, in semitones, without moving its keys");
    knobs.back()->slider.getProperties().set ("bipolar", true);
    knobs.back()->slider.textFromValueFunction = [] (double v) {
        const int st = (int) std::lround (v);
        return (st > 0 ? "+" : "") + juce::String (st) + " st";
    };
    knobs.back()->slider.valueFromTextFunction = [] (const juce::String& s) { return (double) s.retainCharacters ("-0123456789").getIntValue(); };
    knobs.back()->slider.updateText();
    addKnob ("FINE", -100, 100, 0.1, 0, false, [] (const Zone& z) { return z.cents; }, [] (Zone& z, double v) { z.cents = (float) v; }, "Fine tune, in cents");
    knobs.back()->slider.getProperties().set ("bipolar", true);
    addKnob ("TRACK", 0, 200, 1, 100, false, [] (const Zone& z) { return z.tracking * 100.0; }, [] (Zone& z, double v) { z.tracking = (float) (v / 100.0); },
             "How far the pitch follows the keyboard: 0 plays every key at the same pitch");
    addKnob ("PAD", -1, kNumPads - 1, 1, -1, false, [] (const Zone& z) { return z.pad; }, [] (Zone& z, double v) { z.pad = (int) v; },
             "The pad it goes through: its level, pan, filter, envelope, pitch, choke, effects and output. AUTO: the pad on its root key.");
    knobs.back()->slider.textFromValueFunction = [] (double v) { return v < 0 ? juce::String ("AUTO") : padLabel ((int) v); };
    knobs.back()->slider.valueFromTextFunction = [] (const juce::String& s) {
        for (int pad = 0; pad < kNumPads; ++pad)
            if (s.trim().equalsIgnoreCase (padLabel (pad)))
                return (double) pad;
        return -1.0;
    };
    knobs.back()->slider.updateText();
    addKnob ("LOOP FADE", 0, 100, 1, 0, false, [] (const Zone& z) { return z.loopFade * 100.0; }, [] (Zone& z, double v) { z.loopFade = (float) (v / 100.0); },
             "Blends the end of the loop into its start, so it doesn't click");
    loopFadeKnob = knobs.back().get();
    addKnob ("KEY IN", 0, 127, 1, 0, true, [] (const Zone& z) { return z.key.fadeIn; }, [] (Zone& z, double v) { z.key.fadeIn = (int) v; }, "Key fade in: how many keys it takes from its lowest key to full level");
    addKnob ("KEY OUT", 0, 127, 1, 0, true, [] (const Zone& z) { return z.key.fadeOut; }, [] (Zone& z, double v) { z.key.fadeOut = (int) v; }, "Key fade out: how many keys it takes to fade towards its highest key");
    addKnob ("VEL IN", 0, 126, 1, 0, true, [] (const Zone& z) { return z.velocity.fadeIn; }, [] (Zone& z, double v) { z.velocity.fadeIn = (int) v; }, "Velocity fade in: how many steps it takes from its softest hit to full level");
    addKnob ("VEL OUT", 0, 126, 1, 0, true, [] (const Zone& z) { return z.velocity.fadeOut; }, [] (Zone& z, double v) { z.velocity.fadeOut = (int) v; }, "Velocity fade out: how many steps it takes to fade towards its hardest hit");
    addKnob ("SEL LO", 0, 100, 1, 0, true, [] (const Zone& z) { return z.select.lo * 100.0; }, [=] (Zone& z, double v) { moveLo (z.select, (float) (v / 100.0)); }, "It plays while the SELECT knob at the top is at least here");
    addKnob ("SEL HI", 0, 100, 1, 100, true, [] (const Zone& z) { return z.select.hi * 100.0; }, [=] (Zone& z, double v) { moveHi (z.select, (float) (v / 100.0)); }, "It plays while the SELECT knob at the top is at most here");
    showList (proc.multiListView);
    refresh();
}

MultiPanel::~MultiPanel()
{
    proc.multiPadFace = nullptr;
    keyboard->release();
    releaseKeys (true);
}

void MultiPanel::setUpKnob (Knob& k, const juce::String& name)
{
    addAndMakeVisible (k.slider);
    k.slider.setTitle (name);
    k.slider.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 66, 15);
    addAndMakeVisible (k.label);
    k.label.setText (name, juce::dontSendNotification);
    k.label.setFont (font (textMicro + 0.5f, true));
    k.label.setColour (juce::Label::textColourId, dim);
    k.label.setJustificationType (juce::Justification::centred);
    k.label.setBorderSize ({});
    k.label.setInterceptsMouseClicks (false, false);
}

void MultiPanel::addKnob (const juce::String& name, double lo, double hi, double step, double reset, bool range,
                          std::function<double (const Zone&)> get, std::function<void (Zone&, double)> set, const juce::String& tip)
{
    knobs.push_back (std::make_unique<Knob>());
    auto& k = *knobs.back();
    k.get = std::move (get);
    k.set = std::move (set);
    k.range = range;
    setUpKnob (k, name);
    k.slider.setRange (lo, hi, step);
    k.slider.setDoubleClickReturnValue (true, reset);
    k.slider.setTooltip (tip);
    k.slider.onDragStart = [this] {
        checkpoint();
        gestureOpen = true;
    };
    k.slider.onDragEnd = [this] { gestureOpen = false; };
    k.slider.onValueChange = [this, &k, name] {
        if (! refreshing)
            edit (name, k.range, [&k, v = k.slider.getValue()] (Zone& z) { k.set (z, v); });
    };
}

void MultiPanel::focusEditor()
{
    if (auto* editor = findParentComponentOfClass<juce::AudioProcessorEditor>())
        editor->grabKeyboardFocus();
}

//==============================================================================
const ms::Zone* MultiPanel::primary() const { return ms::find (instrument().getModel().zones, lead); }

void MultiPanel::padsChanged()
{
    if (onPadsChanged)
        onPadsChanged();
}

// A pad shows what plays on its note: the sample the SELECT knob picks there, or else the first.
void MultiPanel::padFace (int pad, PadFace& face, juce::Graphics& g) const
{
    const auto& theme = proc.theme;
    const int padNote = proc.getPadNote (pad);
    const auto* z = ms::find (instrument().getModel().zones, zoneOfPad (pad));
    face.level = juce::jmax (face.level, juce::isPositiveAndBelow (padNote, kKeys) && shownKeys[(size_t) padNote] ? 1.0f : 0.0f);
    face.filled = z != nullptr;
    face.favorite = false;
    if (z == nullptr)
        return;
    if (z->loop) face.badges << (z->pingPong ? "PP " : "L ");
    else if (z->oneShot) face.badges << "1x ";
    else face.badges << "G ";
    if (z->mute) face.badges << "M ";
    if (z->reverse) face.badges << "REV ";
    if (z->roundRobin != 0) face.badges << "x" << turnOf (*z).second;
    if (z->key.lo != z->key.hi) face.badges << " " << noteName (z->key.lo) << "-" << noteName (z->key.hi);
    face.badges = face.badges.trim();
    face.strongBadges = true;
    const auto audio = instrument().getAudio (z->asset);
    if (audio == nullptr || audio->decoded->pcm.frames() <= 0)
        return;
    const auto& file = *audio->decoded;
    const double frames = file.pcm.frames(), from = juce::jmin ((double) z->start, frames), to = z->end < 0 ? frames : juce::jmin ((double) z->end, frames);
    face.length = juce::String (juce::jmax (0.0, to - from) / file.rate, 2) + "s";
    const int n = (int) juce::jmin (file.overviewMin.size(), file.overviewMax.size());
    if (n > 1)
        face.paintThumbnail = [&g, audio, &theme, frames, from, to, n, tint = face.tint, reverse = z->reverse] (juce::Rectangle<int> area) {
            const int first = juce::jlimit (0, n - 1, (int) (from / frames * n));
            paintPadWave (g, area.toFloat(), theme, tint, audio->decoded->overviewMin, audio->decoded->overviewMax, first, juce::jlimit (first + 1, n, (int) (to / frames * n)), reverse);
        };
}

// The chopper's selected pad and the zones shown here follow one another.
void MultiPanel::followPadSelection()
{
    const int pad = proc.selectedPad;
    if (pad == shownPad)
        return;
    shownPad = pad;
    if (const auto id = juce::isPositiveAndBelow (pad, kNumPads) ? zoneOfPad (pad) : 0; id != 0 && selection.count (id) == 0)
        select (id, false);
}

int MultiPanel::padOfZone (const Zone& z) const
{
    if (z.pad >= 0)
        return z.pad;
    const int key = z.key.lo == z.key.hi ? z.key.lo : z.root; // a wide one: the pad on its root
    for (int pad = 0; pad < kNumPads; ++pad)
        if (proc.getPadNote (pad) == key)
            return pad;
    return -1;
}

// The sample a pad shows: one with the pad as its home, or else what plays on its note.
ms::Id MultiPanel::zoneOfPad (int pad) const
{
    if (pad < 0)
        return 0;
    Id first = 0;
    for (const auto& z : instrument().getModel().zones)
        if (z.pad == pad)
        {
            if (isPicked (z))
                return z.id;
            if (first == 0)
                first = z.id;
        }
    return first != 0 ? first : zoneOnKey (proc.getPadNote (pad), false);
}

// A pad's PLAYBACK and its samples' LOOP and ONE SHOT are one setting, as they are for a slice.
void MultiPanel::followPadModes()
{
    bool any = false;
    for (int pad = 0; pad < kNumPads; ++pad)
    {
        const auto mode = proc.getPad (pad).mode;
        const bool changed = seenModes[(size_t) pad] >= 0 && seenModes[(size_t) pad] != (int) mode;
        seenModes[(size_t) pad] = (int) mode;
        if (! changed)
            continue;
        for (auto z : instrument().getModel().zones)
            if (z.chop < 0 && padOfZone (z) == pad)
            {
                z.loop = mode == PadMode::Loop;
                z.oneShot = mode == PadMode::Trigger;
                instrument().setZone (z);
                any = true;
            }
    }
    if (any)
        refresh();
}

void MultiPanel::select (Id id, bool add)
{
    if (const auto* z = ms::find (instrument().getModel().zones, id); z != nullptr && ! add)
        if (const int pad = padOfZone (*z); pad >= 0 && pad != proc.selectedPad && (proc.selectedPad < 0 || zoneOfPad (proc.selectedPad) != id)) // a pad it already shows stays
        {
            proc.select (pad, false);
            shownPad = pad;
            padsChanged();
        }
    if (! add)
        selection.clear();
    if (id != 0)
    {
        if (add && selection.count (id) > 0)
            selection.erase (id);
        else
            selection.insert (id);
    }
    lead = selection.count (id) > 0 ? id : selection.empty() ? 0 : *selection.begin();
    lastGesture = {};
    list->reveal (lead);
    refresh();
}

std::vector<ms::Id> MultiPanel::withPartners (bool range) const
{
    std::set<Id> turns;
    const auto& zones = instrument().getModel().zones;
    if (range) // round-robin members must cover the same notes, or they stop playing
        for (const auto& z : zones)
            if (z.roundRobin != 0 && selection.count (z.id) > 0)
                turns.insert (z.roundRobin);
    std::vector<Id> ids;
    for (const auto& z : zones)
        if (selection.count (z.id) > 0 || turns.count (z.roundRobin) > 0)
            ids.push_back (z.id);
    return ids;
}

void MultiPanel::checkpoint (const juce::String& gesture)
{
    const auto now = juce::Time::getMillisecondCounter();
    const bool same = gestureOpen || (gesture.isNotEmpty() && gesture == lastGesture && now - lastGestureTime < 1000);
    lastGesture = gesture;
    lastGestureTime = now;
    if (! same)
        instrument().checkpoint();
}

void MultiPanel::edit (const juce::String& gesture, bool range, const std::function<void (Zone&)>& change)
{
    std::vector<Zone> zones;
    for (auto id : withPartners (range))
        if (const auto* z = ms::find (instrument().getModel().zones, id))
        {
            zones.push_back (*z);
            change (zones.back());
        }
    if (zones.empty())
        return;
    checkpoint (gesture);
    setZones (zones);
}

void MultiPanel::setZones (const std::vector<Zone>& zones)
{
    for (const auto& z : zones)
        instrument().setZone (z);
    editPads (zones);
    refresh();
}

void MultiPanel::deleteSelected()
{
    if (selection.empty())
        return;
    checkpoint();
    instrument().removeZones ({ selection.begin(), selection.end() });
    instrument().removeUnusedAssets();
    select (0, false);
}

void MultiPanel::undo()
{
    gestureOpen = false;
    lastGesture = {};
    instrument().undo();
    editPads (instrument().getModel().zones);
    refresh();
}

void MultiPanel::redo()
{
    gestureOpen = false;
    lastGesture = {};
    instrument().redo();
    editPads (instrument().getModel().zones);
    refresh();
}

//==============================================================================
bool MultiPanel::canImport (const juce::StringArray& paths)
{
    for (const auto& path : paths)
        if (juce::File::isAbsolutePath (path) && (isAudioFile (juce::File (path)) || juce::File (path).isDirectory()))
            return true;
    return false;
}

void MultiPanel::setDropHover (juce::Point<int> p)
{
    list->setHover (list->isVisible() && list->getBounds().contains (p) ? p - list->getPosition() : juce::Point<int> (-1, -1));
    const auto now = map->isVisible() && map->getBounds().contains (p) ? p - map->getPosition() : juce::Point<int> (-1, -1);
    if (now != map->hover)
    {
        map->hover = now;
        map->repaint();
    }
}

void MultiPanel::dropFiles (const juce::StringArray& paths, juce::Point<int> where)
{
    if (list->isVisible())
    {
        const Id row = list->zoneAt (where - list->getPosition());
        setDropHover ({ -1, -1 });
        if (row != 0)
            askJoin (paths, row, -1);
        else
            importPaths (paths, -1);
        return;
    }
    const int key = map->getBounds().contains (where) ? map->keyAt ((float) (where.x - map->getX())) : -1;
    int edges = 0;
    const Id target = key >= 0 ? map->zoneAt ((where - map->getPosition()).toFloat(), false, edges) : 0;
    setDropHover ({ -1, -1 });
    if (target != 0)
        askJoin (paths, target, key);
    else
        importPaths (paths, key);
}

void MultiPanel::chooseFiles()
{
    chooser = std::make_unique<juce::FileChooser> ("Add samples", juce::File(), audioFileWildcards().joinIntoString (";"));
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles
                              | juce::FileBrowserComponent::canSelectMultipleItems,
                          [this] (const juce::FileChooser& fc) {
                              juce::StringArray paths;
                              for (const auto& f : fc.getResults())
                                  paths.add (f.getFullPathName());
                              if (! paths.isEmpty())
                                  importPaths (paths, -1);
                          });
}

void MultiPanel::replaceFile()
{
    const auto* z = primary();
    if (z == nullptr)
        return;
    chooser = std::make_unique<juce::FileChooser> ("Choose the file to use", juce::File(), audioFileWildcards().joinIntoString (";"));
    chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                          [this, asset = z->asset] (const juce::FileChooser& fc) {
                              if (! fc.getResult().existsAsFile())
                                  return;
                              checkpoint();
                              if (! instrument().relink (asset, fc.getResult()))
                                  proc.setStatus ("That file can't be used");
                              refresh();
                          });
}

// `key` is where they were dropped on the map, or -1.
void MultiPanel::importPaths (const juce::StringArray& paths, int key)
{
    const auto files = audioFilesIn (paths);
    if (files.isEmpty())
    {
        proc.setStatus ("No audio files there");
        return;
    }
    auto& ins = instrument();
    const bool wasEmpty = ins.getModel().zones.empty();
    if (files.size() == 1 && key < 0 && ! wasEmpty)
    {
        // One more, not dropped anywhere in particular: the next free key, or the zone that has them all.
        auto isFree = [&] (int k) {
            const auto& all = ins.getModel().zones;
            return std::none_of (all.begin(), all.end(), [k] (const Zone& z) { return k >= z.key.lo && k <= z.key.hi; });
        };
        for (int i = 0; i < kKeys && key < 0; ++i)
            if (isFree ((48 + i) % kKeys))
                key = (48 + i) % kKeys;
        if (key < 0)
        {
            askJoin (paths, lead != 0 ? lead : ins.getModel().zones.back().id, -1);
            return;
        }
    }
    checkpoint();
    const auto imported = ins.importFiles (files);
    const auto& ids = imported.assets;
    const int n = (int) ids.size();
    std::vector<Zone> zones ((size_t) n);
    std::vector<int> roots ((size_t) n, -1);
    auto mode = (ImportMode) importMode.getSelectedId();
    const bool byName = mode == ImportMode::NamesC3 || mode == ImportMode::NamesC4;
    bool allNamed = n > 0;
    for (int i = 0; i < n; ++i)
    {
        auto& z = zones[(size_t) i];
        z.asset = ids[(size_t) i];
        if (const auto* a = ms::find (ins.getModel().assets, z.asset))
            z.name = a->name;
        roots[(size_t) i] = noteInName (juce::String::fromUTF8 (z.name.c_str()), mode == ImportMode::NamesC4);
        allNamed = allNamed && roots[(size_t) i] >= 0;
    }
    if (byName && ! allNamed && n > 1)
        mode = ImportMode::OneKeyEach;

    // A single sound, or several sharing the same keys: the key they were dropped on, or else everywhere.
    auto placeTogether = [&] (Zone& z, int root) {
        z.root = key >= 0 ? key : root >= 0 ? root : 60;
        if (key >= 0)
            z.key.lo = z.key.hi = key;
    };
    if (n == 1)
        placeTogether (zones[0], byName ? roots[0] : -1);
    else if (mode == ImportMode::OneKeyEach)
    {
        const int first = juce::jlimit (0, juce::jmax (0, kKeys - n), key >= 0 ? key : 48);
        for (int i = 0; i < n; ++i)
            zones[(size_t) i].root = zones[(size_t) i].key.lo = zones[(size_t) i].key.hi = juce::jmin (127, first + i);
    }
    else if (mode == ImportMode::NamesC3 || mode == ImportMode::NamesC4)
    {
        // Each note reaches halfway to its neighbours; files of the same note share its velocities.
        std::map<int, std::vector<int>> byRoot;
        for (int i = 0; i < n; ++i)
            byRoot[roots[(size_t) i]].push_back (i);
        const Id shared = ins.addGroup (ms::GroupKind::Mapping, "Keys");
        for (auto it = byRoot.begin(); it != byRoot.end(); ++it)
        {
            const int lo = it == byRoot.begin() ? 0 : (std::prev (it)->first + it->first) / 2 + 1;
            const int hi = std::next (it) == byRoot.end() ? 127 : (it->first + std::next (it)->first) / 2;
            sortByLoudness (it->second, zones);
            const int count = (int) it->second.size();
            for (int i = 0; i < count; ++i)
            {
                auto& z = zones[(size_t) it->second[(size_t) i]];
                z.root = it->first;
                z.key.lo = lo;
                z.key.hi = hi;
                z.velocity.lo = 1 + 127 * i / count;
                z.velocity.hi = 127 * (i + 1) / count;
                z.mappingGroup = shared;
            }
        }
    }
    else
    {
        const Id turns = mode == ImportMode::RoundRobin ? ins.addGroup (ms::GroupKind::RoundRobin, "Round robin") : 0;
        std::vector<int> order;
        for (int i = 0; i < n; ++i)
            order.push_back (i);
        if (mode == ImportMode::VelocitySplit)
            sortByLoudness (order, zones);
        for (int i = 0; i < n; ++i)
        {
            auto& z = zones[(size_t) order[(size_t) i]];
            placeTogether (z, -1);
            z.roundRobin = turns;
            if (mode == ImportMode::VelocitySplit)
            {
                z.velocity.lo = 1 + 127 * i / n;
                z.velocity.hi = 127 * (i + 1) / n;
            }
            if (mode == ImportMode::Select)
                z.select = { (float) i / (float) n, (float) (i + 1) / (float) n, 0.0f, 0.0f };
            if (mode == ImportMode::Layers)
                z.layer = ins.addGroup (ms::GroupKind::Layer, z.name);
        }
    }

    selection.clear();
    lead = 0;
    int added = 0;
    for (const auto& z : zones)
        if (const Id id = ins.addZone (z); id != 0)
        {
            ++added;
            if (lead == 0)
                lead = id;
        }
    if (lead != 0)
        selection.insert (lead);
    ins.removeUnusedAssets(); // of zones there was no room for

    auto message = "Added " + juce::String (added) + (added == 1 ? " sample" : " samples");
    if (added < files.size())
        message << ", left out " << (files.size() - added) << " (limits: " << ms::kMaxAssets << " samples, " << ms::kMaxZones << " zones)";
    proc.setStatus (message);
    refresh();
}

//==============================================================================
// Adding to a zone that is already there

MultiPanel::Join MultiPanel::joinMode() const
{
    const auto mode = (ImportMode) importMode.getSelectedId();
    return mode == ImportMode::Layers ? Join::Layer : mode == ImportMode::VelocitySplit ? Join::Velocity : mode == ImportMode::Select ? Join::Select : Join::RoundRobin;
}

// More of what it already does, or else what the menu of new samples says.
MultiPanel::Join MultiPanel::joinFor (const Zone& z) const
{
    if (selectPlaceOf (z).second > 1)
        return Join::Select;
    return z.roundRobin != 0 && joinMode() != Join::Select ? Join::RoundRobin : joinMode();
}

ms::Id MultiPanel::zoneOnKey (int note, bool alone) const
{
    Id first = 0;
    if (note >= 0)
        for (const auto& z : instrument().getModel().zones)
            if (note >= z.key.lo && note <= z.key.hi && (! alone || z.key.lo == z.key.hi))
            {
                if (isPicked (z)) // rather than one the knob has passed over
                    return z.id;
                if (first == 0)
                    first = z.id;
            }
    return first;
}

std::set<int> MultiPanel::representedTracks() const
{
    std::set<int> represented;
    const auto& ins = instrument();
    for (const auto& z : ins.getModel().zones)
    {
        const auto* asset = ms::find (ins.getModel().assets, z.asset);
        if (asset == nullptr)
            continue;
        for (const auto& t : proc.getTracks())
        {
            const auto* s = proc.getTrackSample (t.id);
            if (s != nullptr && s->file.getFullPathName().toStdString() == asset->path)
                represented.insert (t.id);
        }
    }
    return represented;
}

// Slices go on the pads' notes that nothing plays yet; the needed pad's goes there whatever does.
void MultiPanel::bringInChops (int neededPad, const std::set<int>* onlyTracks)
{
    if (proc.getSample() == nullptr)
        return;
    auto& ins = instrument();
    bool anyCue = false;
    for (int i = 0; i < kNumPads; ++i)
        anyCue = anyCue || proc.getPad (i).hasCue();

    for (int i = 0; i < kNumPads; ++i)
    {
        const auto pad = proc.getPad (i);
        const int note = proc.getPadNote (i);
        const bool needed = i == neededPad;
        if (note < 0 || ! (pad.hasCue() || (! anyCue && i == juce::jmax (0, neededPad)))) // without chops, the whole track
            continue;
        if (onlyTracks != nullptr && ! needed && onlyTracks->count (pad.track) == 0)
            continue;
        if (zoneOnKey (note, true) != 0 || (! needed && zoneOnKey (note, false) != 0))
            continue;
        const auto* sample = proc.getPadSample (i); // a slice of its own track
        if (sample == nullptr)
            continue;
        const Id asset = assetOf (*sample);
        if (asset == 0)
            return;
        clearKey (note);
        Zone z;
        z.asset = asset;
        z.key = { note, note, 0, 0 };
        z.root = note;
        z.name = sample->file.getFileNameWithoutExtension().toStdString();
        if (pad.hasCue())
            z = fromPad (z, i);
        ins.addZone (z);
    }
}

// The multisampler's copy of a track: the asset of its file, imported the first time.
ms::Id MultiPanel::assetOf (const LoadedSample& sample)
{
    auto& ins = instrument();
    const auto path = sample.file.getFullPathName().toStdString();
    for (const auto& a : ins.getModel().assets)
        if (a.path == path)
            return a.id;
    const auto imported = ins.importFiles ({ sample.file });
    if (imported.assets.empty())
    {
        proc.setStatus (imported.rejected.joinIntoString (", "));
        return 0;
    }
    return imported.assets.front();
}

ms::Zone MultiPanel::fromPad (Zone z, int index) const
{
    const auto* sample = proc.getPadSample (index);
    const auto pad = proc.getPad (index);
    if (sample == nullptr || ! pad.hasCue())
        return z;
    const double end = proc.padEnd (index);
    z.chop = index;
    z.name = (padLabel (index) + " " + sample->file.getFileNameWithoutExtension()).toStdString();
    z.start = std::llround (pad.cue * sample->fileRate);
    z.end = end > pad.cue ? std::llround (end * sample->fileRate) : -1;
    z.gainDb = pad.gainDb;
    z.pan = pad.pan;
    z.reverse = pad.reverse;
    // Whether it loops is the pad's; which part does is kept here, for as long as it is inside the slice.
    z.loop = pad.mode == PadMode::Loop;
    z.oneShot = pad.mode == PadMode::Trigger;
    const auto last = z.end < 0 ? ms::kMaxFrame : z.end;
    if (z.loopStart < z.start || z.loopStart > last - ms::kMinLoopFrames)
    {
        z.loopStart = z.start;
        z.loopEnd = -1;
    }
    if (z.loopEnd >= last || z.loopEnd < z.loopStart + ms::kMinLoopFrames)
        z.loopEnd = -1;
    ms::sanitise (z);
    return z;
}

void MultiPanel::followPads()
{
    if (proc.getSample() == nullptr || proc.getBusy() != FlayrChopProcessor::Busy::None)
        return;
    auto& ins = instrument();
    std::vector<Zone> stale;
    for (const auto& z : ins.getModel().zones)
        if (z.chop >= 0)
        {
            const auto* sample = proc.getPadSample (z.chop); // its pad's track: another slice there, another track
            const auto now = fromPad (z, z.chop);
            const auto* a = ms::find (ins.getModel().assets, z.asset);
            if (! (now == z) || (sample != nullptr && a != nullptr && a->path != sample->file.getFullPathName().toStdString() && proc.getPad (z.chop).hasCue()))
                stale.push_back (now);
        }
    if (stale.empty())
        return;
    for (auto& z : stale)
    {
        if (const auto* sample = proc.getPadSample (z.chop))
            if (const Id asset = assetOf (*sample); asset != 0)
                z.asset = asset;
        ins.setZone (z);
    }
    ins.removeUnusedAssets();
    refresh();
}

void MultiPanel::editPads (const std::vector<Zone>& zones)
{
    for (auto z : zones)
    {
        if (const int pad = padOfZone (z); z.chop < 0 && pad >= 0) // a sample's LOOP and ONE SHOT are its pad's PLAYBACK
        {
            const auto mode = z.loop ? PadMode::Loop : z.oneShot ? PadMode::Trigger : PadMode::Gate;
            if (proc.getPad (pad).mode != mode)
            {
                proc.updatePads ({ pad }, [mode] (Pad& p) { p.mode = mode; }, "Edit sample in the multisampler");
                seenModes[(size_t) pad] = (int) mode;
            }
        }
        if (z.chop < 0 || ! proc.getPad (z.chop).hasCue())
            continue;
        ms::sanitise (z);
        const auto old = fromPad (z, z.chop);
        if (z.start == old.start && z.end == old.end && z.gainDb == old.gainDb && z.pan == old.pan && z.reverse == old.reverse && z.loop == old.loop && z.oneShot == old.oneShot)
            continue;
        const auto* sample = proc.getPadSample (z.chop);
        if (sample == nullptr || sample->fileRate <= 0.0)
            continue;
        const double rate = sample->fileRate, length = sample->lengthSec();
        proc.updatePads ({ z.chop }, [&] (Pad& p) {
            if (z.start != old.start) p.cue = (double) z.start / rate;
            if (z.end != old.end) p.end = z.end < 0 ? length : (double) z.end / rate;
            if (z.gainDb != old.gainDb) p.gainDb = z.gainDb;
            if (z.pan != old.pan) p.pan = z.pan;
            if (z.reverse != old.reverse) p.reverse = z.reverse;
            if (z.loop != old.loop || z.oneShot != old.oneShot) p.mode = z.loop ? PadMode::Loop : z.oneShot ? PadMode::Trigger : PadMode::Gate;
        }, "Edit slice in the multisampler");
    }
}

std::vector<ms::Id> MultiPanel::stackOf (const Zone& zone) const
{
    std::vector<Id> ids;
    for (const auto& z : instrument().getModel().zones)
        if (z.key.lo == zone.key.lo && z.key.hi == zone.key.hi)
            ids.push_back (z.id);
    return ids;
}

void MultiPanel::stepStack (int by)
{
    const auto* z = primary();
    if (z == nullptr)
        return;
    const auto ids = stackOf (*z);
    const int n = (int) ids.size(), at = (int) (std::find (ids.begin(), ids.end(), z->id) - ids.begin());
    select (ids[(size_t) ((at + by + n) % n)], false);
}

void MultiPanel::startFromChops()
{
    if (! proc.hasSample())
        return;
    // Every track earns its zones once. The first track's slices are already here when a second
    // track is chopped beside it, and entering MULTI must not stop at the tracks already shown:
    // a track with no zones here yet gets its slices brought in, beside the others.
    const auto represented = representedTracks();
    std::set<int> missing;
    for (int i = 0; i < kNumPads; ++i)
    {
        const auto pad = proc.getPad (i);
        const int note = proc.getPadNote (i);
        if (pad.hasCue() && represented.count (pad.track) == 0 && proc.getPadSample (i) != nullptr && note >= 0
            && zoneOnKey (note, true) == 0 && zoneOnKey (note, false) == 0)
            missing.insert (pad.track);
    }
    if (missing.empty() && ! represented.empty())
    {
        refresh();
        return;
    }
    checkpoint();
    bringInChops (-1, missing.empty() ? nullptr : &missing);
    refresh();
}

void MultiPanel::assignToPad (const juce::StringArray& paths, int pad)
{
    addToPad (paths, pad, false);
}

void MultiPanel::assignToPads (const juce::StringArray& paths, int firstPad)
{
    const auto files = audioFilesIn (paths); // natural order, like every other import route
    if (files.isEmpty())
    {
        proc.setStatus ("No audio files there");
        return;
    }
    checkpoint();
    const juce::ScopedValueSetter<bool> oneStep (gestureOpen, true); // the batch is one undo
    int pad = juce::jlimit (0, kNumPads - 1, firstPad);
    int assigned = 0;
    for (const auto& f : files)
    {
        while (pad < kNumPads && (proc.getPad (pad).hasCue() || proc.getPadNote (pad) < 0
                                  || zoneOnKey (proc.getPadNote (pad), false) != 0))
            ++pad;
        if (pad >= kNumPads)
            break;
        addToPad ({ f.getFullPathName() }, pad, false);
        ++assigned;
        ++pad;
    }
    if (assigned < files.size())
        proc.setStatus ("Assigned " + juce::String (assigned) + " of " + juce::String (files.size())
                        + " samples (not enough empty pads)");
    refresh();
}

void MultiPanel::addToPad (const juce::StringArray& paths, int pad, bool fromChopper)
{
    const auto files = audioFilesIn (paths);
    if (files.isEmpty())
    {
        proc.setStatus ("No audio files there");
        return;
    }
    if (pad < 0)
    {
        pad = proc.selectedPad;
        for (int i = 0; i < kNumPads && ! proc.getPad (pad).hasCue(); ++i)
            if (proc.getPad (i).hasCue())
                pad = i;
    }
    const int note = proc.getPadNote (pad);
    if (note < 0)
    {
        proc.setStatus ("Pad " + padLabel (pad) + " has no MIDI note");
        return;
    }
    checkpoint();
    const juce::ScopedValueSetter<bool> oneStep (gestureOpen, true); // all of it is one undo
    if (fromChopper)
        bringInChops (pad);
    juce::StringArray rest;
    for (const auto& f : files)
        rest.add (f.getFullPathName());
    if (zoneOnKey (note, true) == 0)
    {
        const juce::StringArray first { rest[0] };
        if (const Id wide = zoneOnKey (note, false); wide != 0)
            joinZone (first, wide, Join::OwnKey, note);
        else
            importPaths (first, note);
        rest.remove (0);
    }
    if (const Id target = zoneOnKey (note, true); target != 0 && ! rest.isEmpty())
    {
        const auto* z = ms::find (instrument().getModel().zones, target);
        joinZone (rest, target, joinFor (*z));
    }
    proc.bank = pad / kPadsPerBank;
    refresh();
}

void MultiPanel::askJoin (const juce::StringArray& paths, Id target, int key)
{
    const auto* z = ms::find (instrument().getModel().zones, target);
    if (z == nullptr)
        return;
    // No question when the answer is known.
    if (z->roundRobin != 0 || selectPlaceOf (*z).second > 1 || joinMode() != Join::RoundRobin
        || (ImportMode) importMode.getSelectedId() == ImportMode::RoundRobin)
        return joinZone (paths, target, joinFor (*z));

    juce::PopupMenu m;
    m.addSectionHeader ("Add to " + juce::String::fromUTF8 (z->name.c_str()));
    m.addItem ((int) Join::RoundRobin, "Round robin: take turns");
    m.addItem ((int) Join::Select, "Select: the SELECT knob picks which one plays");
    m.addItem ((int) Join::Layer, "Layer: play together");
    m.addItem ((int) Join::Velocity, "Velocity: harder hits play the new one");
    if (key >= 0 && z->key.lo != z->key.hi)
        m.addItem ((int) Join::OwnKey, "Put it on " + noteName (key) + " instead");
    m.showMenuAsync (juce::PopupMenu::Options().withMousePosition(),
                     [panel = juce::Component::SafePointer<MultiPanel> (this), paths, target, key] (int choice) {
                         if (panel != nullptr && choice != 0)
                             panel->joinZone (paths, target, (Join) choice, key);
                     });
}

void MultiPanel::joinZone (const juce::StringArray& paths, Id targetId, Join how, int key)
{
    auto& ins = instrument();
    const auto* found = ms::find (ins.getModel().zones, targetId);
    const auto files = audioFilesIn (paths);
    if (found == nullptr || files.isEmpty())
    {
        proc.setStatus ("No audio files there");
        return;
    }
    if (how == Join::OwnKey && key < 0)
        return;
    checkpoint();
    const auto ids = ins.importFiles (files).assets;
    auto target = *ms::find (ins.getModel().zones, targetId);
    if (ids.empty())
    {
        proc.setStatus ("No room: an instrument holds " + juce::String (ms::kMaxAssets) + " samples");
        return;
    }
    if (how == Join::RoundRobin && target.roundRobin == 0)
    {
        target.roundRobin = ins.addGroup (ms::GroupKind::RoundRobin, "Round robin");
        ins.setZone (target);
    }
    if (how == Join::OwnKey)
        clearKey (key);

    std::vector<Id> added;
    for (auto asset : ids)
    {
        Zone z;
        z.asset = asset;
        if (const auto* a = ms::find (ins.getModel().assets, asset))
            z.name = a->name;
        z.key = target.key;
        z.root = target.root;
        z.velocity = target.velocity;
        z.select = target.select;
        if (how == Join::RoundRobin)
        {
            z.roundRobin = target.roundRobin;
            z.mappingGroup = target.mappingGroup;
            z.layer = target.layer;
        }
        if (how == Join::Layer)
            z.layer = ins.addGroup (ms::GroupKind::Layer, z.name);
        if (how == Join::OwnKey)
        {
            z.key = { key, key, 0, 0 };
            z.velocity = { 1, 127, 0, 0 };
            z.root = key;
        }
        if (const Id id = ins.addZone (z); id != 0)
            added.push_back (id);
    }

    if (how == Join::Velocity)
    {
        // Everything on these keys shares the velocities evenly, the new ones hardest.
        std::set<int> levels; // where the old ones start
        for (const auto& z : ins.getModel().zones)
            if (z.key == target.key && std::find (added.begin(), added.end(), z.id) == added.end())
                levels.insert (z.velocity.lo);
        const int old = (int) levels.size(), total = old + (int) added.size();
        const auto all = ins.getModel().zones;
        for (auto z : all)
        {
            const auto isNew = std::find (added.begin(), added.end(), z.id);
            if (z.key != target.key)
                continue;
            const int level = isNew != added.end() ? old + (int) (isNew - added.begin())
                                                   : (int) std::distance (levels.begin(), levels.find (z.velocity.lo));
            z.velocity = { juce::jmin (127, 1 + 127 * level / total), juce::jmax (1, 127 * (level + 1) / total), 0, 0 };
            ins.setZone (z);
        }
    }

    if (how == Join::Select)
    {
        // Likewise for the knob: the new ones at its top end.
        std::set<float> levels;
        const auto all = ins.getModel().zones;
        auto isNew = [&] (const Zone& z) { return std::find (added.begin(), added.end(), z.id); };
        for (const auto& z : all)
            if (z.key == target.key && isNew (z) == added.end())
                levels.insert (z.select.lo);
        const int old = (int) levels.size();
        const auto total = (float) (old + (int) added.size());
        for (auto z : all)
        {
            if (z.key != target.key)
                continue;
            const auto at = isNew (z);
            const int level = at != added.end() ? old + (int) (at - added.begin()) : (int) std::distance (levels.begin(), levels.find (z.select.lo));
            z.select = { (float) level / total, (float) (level + 1) / total, 0.0f, 0.0f };
            if (at != added.end())
                z.velocity = { 1, 127, 0, 0 };
            ins.setZone (z);
        }
    }

    ins.removeUnusedAssets();
    selection.clear();
    if (! added.empty())
        selection.insert (lead = added.back());
    proc.setStatus (added.empty() ? juce::String ("No room: an instrument holds " + juce::String (ms::kMaxZones) + " zones")
                                  : "Added " + juce::String (files.size() == 1 ? files[0].getFileName() : juce::String (added.size()) + " samples"));
    refresh();
}

void MultiPanel::clearKey (int key)
{
    auto& ins = instrument();
    const auto all = ins.getModel().zones;
    std::map<Id, Id> upperTurns; // partners that are cut in two take turns on each side
    for (auto z : all)
    {
        if (key < z.key.lo || key > z.key.hi)
            continue;
        const int lo = z.key.lo, hi = z.key.hi;
        if (lo == hi)
        {
            ins.removeZones ({ z.id });
            continue;
        }
        auto upper = z;
        if (key > lo)
        {
            z.key.hi = key - 1;
            z.key.fadeOut = 0;
            ins.setZone (z);
            if (key == hi)
                continue;
            if (z.roundRobin != 0)
            {
                auto& turns = upperTurns[z.roundRobin];
                if (turns == 0)
                    turns = ins.addGroup (ms::GroupKind::RoundRobin, "Round robin");
                upper.roundRobin = turns;
            }
        }
        upper.key.lo = key + 1;
        upper.key.fadeIn = 0;
        if (key > lo)
            ins.addZone (upper);
        else
            ins.setZone (upper);
    }
}

std::vector<ms::Zone> MultiPanel::zonesToDistribute() const
{
    const auto& zones = instrument().getModel().zones;
    if (selection.size() < 2)
        return zones;
    std::vector<Zone> chosen;
    for (auto id : withPartners (true))
        if (const auto* z = ms::find (zones, id))
            chosen.push_back (*z);
    return chosen;
}

void MultiPanel::showDistributeMenu (bool atMouse)
{
    const auto zones = zonesToDistribute();
    if (zones.size() < 2) // the button is disabled then too: one sample has nothing to share out
        return;
    int lo = 127, hi = 0;
    for (const auto& z : zones)
    {
        lo = juce::jmin (lo, z.key.lo);
        hi = juce::jmax (hi, z.key.hi);
    }
    juce::PopupMenu m;
    m.addSectionHeader (selection.size() < 2 ? juce::String ("All samples") : juce::String ((int) zones.size()) + " samples");
    m.addItem (7, "Keys: one each, from " + noteName (juce::jmin (lo, juce::jmax (0, 128 - (int) zones.size()))) + " up");
    m.addItem (1, "Keys: the whole keyboard");
    m.addItem (2, "Keys: an 88-key piano (" + noteName (21) + " to " + noteName (108) + ")");
    m.addItem (3, "Keys: where they are now (" + noteName (lo) + " to " + noteName (hi) + ")");
    m.addSeparator();
    m.addItem (4, "Velocities: samples on the same keys, soft to hard");
    m.addSeparator();
    const bool apart = std::any_of (zones.begin(), zones.end(), [&] (const Zone& z) { return z.key != zones.front().key; });
    const auto* first = primary();
    const auto onto = first != nullptr ? first->key : zones.front().key;
    if (apart)
        m.addItem (6, "Select: put them all on " + noteName (onto.lo) + (onto.hi > onto.lo ? " to " + noteName (onto.hi) : juce::String()) + ", the knob picks one");
    m.addItem (5, "Select: the knob picks between samples on the same keys");
    auto options = juce::PopupMenu::Options();
    options = atMouse ? options.withMousePosition() : options.withTargetComponent (distributeBtn);
    m.showMenuAsync (options,
                     [panel = juce::Component::SafePointer<MultiPanel> (this), lo, hi] (int choice) {
                         if (panel == nullptr || choice == 0)
                             return;
                         if (choice == 7)
                             panel->distributeOneKeyEach (lo);
                         else if (choice == 4)
                             panel->distributeVelocities();
                         else if (choice >= 5)
                             panel->distributeSelect (choice == 6);
                         else
                             panel->distributeKeys (choice == 1 ? 0 : choice == 2 ? 21 : lo, choice == 1 ? 127 : choice == 2 ? 108 : hi);
                     });
}

void MultiPanel::distributeKeys (int lo, int hi)
{
    auto zones = zonesToDistribute();
    std::map<std::pair<int, int>, int> places; // by the keys they have now, from low to high
    for (const auto& z : zones)
        places[{ z.key.lo, z.key.hi }] = 0;
    int n = 0;
    for (auto& place : places)
        place.second = n++;
    if (n == 0)
        return;
    const int keys = hi - lo + 1;
    if (n > keys)
    {
        proc.setStatus ("Too many samples for those keys");
        return;
    }
    checkpoint();
    for (auto& z : zones)
    {
        const int place = places[{ z.key.lo, z.key.hi }];
        z.key = { lo + keys * place / n, lo + keys * (place + 1) / n - 1, 0, 0 };
        // Its own pitch sits in the middle of its keys. One placed by its note's name stays in tune.
        if (z.mappingGroup == 0)
            z.root = (z.key.lo + z.key.hi) / 2;
    }
    setZones (zones);
    proc.setStatus ("Spread over " + noteName (lo) + " to " + noteName (hi));
}

void MultiPanel::distributeOneKeyEach (int from)
{
    auto zones = zonesToDistribute();
    // In the order they are in now, low to high; round-robin partners keep sharing a key.
    std::vector<size_t> order (zones.size());
    for (size_t i = 0; i < order.size(); ++i)
        order[i] = i;
    std::stable_sort (order.begin(), order.end(), [&] (size_t a, size_t b) {
        const auto &x = zones[a], &y = zones[b];
        return std::tie (x.key.lo, x.root, x.id) < std::tie (y.key.lo, y.root, y.id);
    });
    std::map<Id, int> partners; // round robin -> its key
    int n = 0;
    std::vector<int> place (zones.size());
    for (const size_t i : order)
    {
        const auto rr = zones[i].roundRobin;
        if (rr != 0 && partners.count (rr) != 0)
            place[i] = partners[rr];
        else
        {
            place[i] = n++;
            if (rr != 0)
                partners[rr] = place[i];
        }
    }
    if (n == 0)
        return;
    if (n > 128)
    {
        proc.setStatus ("Too many samples for one key each");
        return;
    }
    const int first = juce::jlimit (0, 128 - n, from);
    checkpoint();
    for (size_t i = 0; i < zones.size(); ++i)
    {
        const int k = first + place[i];
        zones[i].key = { k, k, 0, 0 };
        zones[i].root = k; // each plays at its own pitch on its key
    }
    setZones (zones);
    proc.setStatus ("One key each, " + noteName (first) + " to " + noteName (first + n - 1));
}

void MultiPanel::distributeVelocities()
{
    auto zones = zonesToDistribute();
    // On each set of keys: round-robin partners share a level, everything else gets its own.
    std::map<std::pair<int, int>, std::vector<std::pair<int, Id>>> levels; // { softest velocity, group or zone }
    auto levelOf = [] (const Zone& z) { return z.roundRobin != 0 ? z.roundRobin + (1u << 31) : z.id; };
    for (const auto& z : zones)
    {
        auto& l = levels[{ z.key.lo, z.key.hi }];
        if (std::none_of (l.begin(), l.end(), [&] (const auto& x) { return x.second == levelOf (z); }))
            l.push_back ({ z.velocity.lo, levelOf (z) });
    }
    for (auto& l : levels)
        std::sort (l.second.begin(), l.second.end());
    checkpoint();
    for (auto& z : zones)
    {
        const auto& l = levels[{ z.key.lo, z.key.hi }];
        const int n = juce::jmin (127, (int) l.size());
        const int at = juce::jmin (n - 1, (int) (std::find_if (l.begin(), l.end(), [&] (const auto& x) { return x.second == levelOf (z); }) - l.begin()));
        z.velocity = { 1 + 127 * at / n, 127 * (at + 1) / n, 0, 0 };
    }
    setZones (zones);
    proc.setStatus ("Velocities shared out evenly");
}

void MultiPanel::distributeSelect (bool together)
{
    auto zones = zonesToDistribute();
    if (zones.empty())
        return;
    const auto* shown = primary();
    const auto first = shown != nullptr ? *shown : zones.front();
    // In the order they have now, from the left of the keyboard and from soft to hard.
    std::stable_sort (zones.begin(), zones.end(), [] (const Zone& a, const Zone& b) {
        return std::tie (a.key.lo, a.key.hi, a.select.lo, a.velocity.lo) < std::tie (b.key.lo, b.key.hi, b.select.lo, b.velocity.lo);
    });
    if (together)
        for (auto& z : zones)
        {
            // Each at its own pitch on the same key, but one placed by its note's name stays in tune.
            if (z.mappingGroup == 0)
                z.root = first.root;
            z.key = first.key;
        }
    std::map<std::pair<int, int>, int> counts, places;
    for (const auto& z : zones)
        ++counts[{ z.key.lo, z.key.hi }];
    if (std::all_of (counts.begin(), counts.end(), [] (const auto& c) { return c.second < 2; }))
    {
        proc.setStatus ("No samples share their keys: put them on one key first");
        return;
    }
    checkpoint();
    for (auto& z : zones)
    {
        const auto n = (float) counts[{ z.key.lo, z.key.hi }];
        const int place = places[{ z.key.lo, z.key.hi }]++;
        z.select = { (float) place / n, (float) (place + 1) / n, 0.0f, 0.0f };
        // The knob decides now, not the velocity or whose turn it is.
        z.velocity = { 1, 127, 0, 0 };
        z.roundRobin = 0;
    }
    setZones (zones);
    proc.setStatus ("Turn SELECT to pick the sample");
}

bool MultiPanel::usesSelect() const
{
    const auto& zones = instrument().getModel().zones;
    return std::any_of (zones.begin(), zones.end(), [] (const Zone& z) { return z.select.lo > 0.0f || z.select.hi < 1.0f; });
}

float MultiPanel::selectValue() const { return proc.apvts.getRawParameterValue ("msSelect")->load() / 100.0f; }
bool MultiPanel::isPicked (const Zone& z) const { return ms::fadeWeight (z.select, selectValue()) > 0.0f; }

std::pair<int, int> MultiPanel::selectPlaceOf (const Zone& zone) const
{
    if (zone.select.lo <= 0.0f && zone.select.hi >= 1.0f)
        return { 0, 1 };
    std::set<float> levels;
    for (const auto& z : instrument().getModel().zones)
        if (z.key == zone.key && z.velocity == zone.velocity)
            levels.insert (z.select.lo);
    return { (int) std::distance (levels.begin(), levels.find (zone.select.lo)), juce::jmax (1, (int) levels.size()) };
}


// Side by side where there is room for every knob, else one above the other: graph on the left, knobs on the right.
void MultiPanel::showList (bool on)
{
    proc.multiListView = on;
    map->setVisible (! on);
    list->setVisible (on);
    mapBtn.setToggleState (! on, juce::dontSendNotification);
    listBtn.setToggleState (on, juce::dontSendNotification);
    resized();
    list->reveal (lead);
    list->repaint();
}

void MultiPanel::toggleRoundRobin()
{
    const auto* shown = primary();
    if (shown == nullptr)
        return;
    const auto first = *shown;
    auto& ins = instrument();
    std::vector<Zone> zones;
    bool together = first.roundRobin != 0;
    for (auto id : selection)
        if (const auto* z = ms::find (ins.getModel().zones, id))
        {
            zones.push_back (*z);
            together = together && z->roundRobin == first.roundRobin;
        }
    if (! together && zones.size() < 2)
        return;
    checkpoint();
    if (together)
    {
        for (auto z : std::vector<Zone> (ins.getModel().zones))
            if (z.roundRobin == first.roundRobin)
            {
                z.roundRobin = 0;
                ins.setZone (z);
            }
    }
    else
    {
        const Id turns = first.roundRobin != 0 ? first.roundRobin : ins.addGroup (ms::GroupKind::RoundRobin, "Round robin");
        for (auto& z : zones)
        {
            z.root = juce::jlimit (0, 127, z.root + first.key.lo - z.key.lo); // sounds as it did on its own key
            z.key = first.key;
            z.velocity = first.velocity;
            z.select = first.select;
            z.mappingGroup = first.mappingGroup;
            z.layer = first.layer;
            z.roundRobin = turns;
            ins.setZone (z);
        }
    }
    refresh();
}

std::pair<int, int> MultiPanel::turnOf (const Zone& zone) const
{
    if (zone.roundRobin == 0)
        return { 0, 1 };
    int turn = 0, turns = 0;
    for (const auto& z : instrument().getModel().zones)
        if (z.roundRobin == zone.roundRobin)
        {
            turn += z.id < zone.id ? 1 : 0;
            ++turns;
        }
    return { turn, juce::jmax (1, turns) };
}

//==============================================================================
void MultiPanel::auditionZone (Id id)
{
    const auto* z = ms::find (instrument().getModel().zones, id);
    if (z == nullptr)
        return;
    select (id, false);
    if (auditioningId == id)
    {
        proc.triggerMultiAudition (id, 0);
        auditioningId = 0;
    }
    else
    {
        proc.triggerMultiAudition (id, juce::jlimit (1, 127, (z->velocity.lo + z->velocity.hi) / 2));
        auditioningId = id;
        auditionStartedMs = juce::Time::getMillisecondCounter();
    }
    refresh();
}

void MultiPanel::stopAudition()
{
    if (auditioningId != 0)
    {
        proc.triggerMultiAudition (auditioningId, 0);
        auditioningId = 0;
    }
}

void MultiPanel::play (int note, int velocity)
{
    stopAudition(); // playing by hand takes over from the preview
    proc.triggerMultiFromUI (note, velocity);
}
void MultiPanel::stop (int note) { proc.triggerMultiFromUI (note, 0); }

void MultiPanel::setActive (bool on)
{
    if (! on)
    {
        keyboard->release();
        releaseKeys (true);
        stopAudition();
        map->hover = { -1, -1 };
    }
    else
    {
        followPads();
        if (const Id zone = zoneOfPad (proc.selectedPad); zone != 0)
            select (zone, false); // the selected pad's sample, whichever view it was picked in
    }
    refresh();
}

void MultiPanel::releaseKeys (bool all)
{
    for (int i = 0; i < (int) typedNotes.size(); ++i)
        if (typedNotes[(size_t) i] >= 0
            && (all || ! juce::KeyPress::isKeyCurrentlyDown (juce::CharacterFunctions::toUpperCase ((juce::juce_wchar) padKeyChar (i)))))
            stop (std::exchange (typedNotes[(size_t) i], -1));
}

bool MultiPanel::handleKeyState (bool isDown, bool typing)
{
    releaseKeys (false);
    if (! isDown || typing || juce::ModifierKeys::getCurrentModifiers().isAnyModifierKeyDown())
        return false;
    bool used = false;
    for (int i = 0; i < (int) typedNotes.size(); ++i)
        if (typedNotes[(size_t) i] < 0
            && juce::KeyPress::isKeyCurrentlyDown (juce::CharacterFunctions::toUpperCase ((juce::juce_wchar) padKeyChar (i))))
        {
            used = true;
            const int note = proc.getPadNote (proc.bank * kPadsPerBank + i);
            if (note < 0)
                continue;
            typedNotes[(size_t) i] = note;
            play (note, 100);
        }
    return used;
}

bool MultiPanel::handleKey (const juce::KeyPress& k)
{
    const auto mods = k.getModifiers();
    if (k == juce::KeyPress::deleteKey || k == juce::KeyPress::backspaceKey)
    {
        deleteSelected();
        return true;
    }
    if (mods.isCommandDown() && ! mods.isAltDown())
    {
        const int code = (int) juce::CharacterFunctions::toUpperCase ((juce::juce_wchar) k.getKeyCode());
        if (code == 'Z' || code == 'Y')
        {
            if (code == 'Y' || mods.isShiftDown())
                redo();
            else
                undo();
            return true;
        }
        if (code == 'A')
        {
            for (const auto& z : instrument().getModel().zones)
                selection.insert (z.id);
            refresh();
            return true;
        }
        return false;
    }
    const auto c = juce::CharacterFunctions::toLowerCase (k.getTextCharacter());
    for (int i = 0; i < (int) typedNotes.size(); ++i)
        if (c == (juce::juce_wchar) padKeyChar (i))
            return true; // played in handleKeyState
    return false;
}

//==============================================================================
juce::Colour MultiPanel::colourOf (const Zone& z) const
{
    // On a pad's key it has the pad's colour, as in the chopper. Where the SELECT knob picks, a colour each.
    if (z.colour == 0 && z.chop >= 0)
        return proc.theme.padColour (z.chop);
    if (z.colour == 0 && z.key.lo == z.key.hi && selectPlaceOf (z).second < 2)
        for (int pad = 0; pad < kNumPads; ++pad)
            if (proc.getPadNote (pad) == z.key.lo)
                return proc.theme.padColour (pad);
    return z.colour != 0 ? juce::Colour (0xff000000 | z.colour) : proc.theme.waveformAt ((float) ((z.id * 37u) % 100u) / 100.0f);
}

juce::String MultiPanel::describe (const Zone& z) const
{
    const auto status = instrument().statusOf (z.asset);
    auto reason = [&] (const char* fallback) { return status.message.isNotEmpty() ? status.message : juce::String (fallback); };
    switch (status.state)
    {
        case ms::LoadState::Waiting:
        case ms::LoadState::Loading:   return "Loading...";
        case ms::LoadState::Missing:   return reason ("File missing: use REPLACE FILE");
        case ms::LoadState::Failed:    return reason ("This file can't be loaded");
        case ms::LoadState::NoRoom:    return reason ("No memory left for this sample");
        case ms::LoadState::Cancelled: return "Loading was cancelled";
        case ms::LoadState::Ready:     break;
    }
    for (const auto& issue : instrument().getIssues())
        if (issue.zone == z.id)
            switch (issue.issue)
            {
                case ms::Issue::EmptyRange:         return "Silent: the start is after the end";
                case ms::Issue::LoopTooShort:       return "The loop is too short to play";
                case ms::Issue::RoundRobinMismatch: return "Silent: its range differs from its round-robin partners";
                case ms::Issue::NoAsset:            break;
            }
    if (const auto* a = ms::find (instrument().getModel().assets, z.asset); a != nullptr && a->rate > 0.0)
        return juce::String ((double) a->frames / a->rate, 2) + " s   " + juce::String (a->rate / 1000.0, 1) + " kHz   "
               + (a->channels == 1 ? "mono" : "stereo") + (z.chop >= 0 ? "   chop" : "") + (z.roundRobin != 0 ? "   round robin " + juce::String (turnOf (z).first + 1) + " of " + juce::String (turnOf (z).second) : juce::String());
    return {};
}

void MultiPanel::refresh()
{
    const juce::ScopedValueSetter<bool> guard (refreshing, true);
    const auto& zones = instrument().getModel().zones;
    for (auto it = selection.begin(); it != selection.end();)
        it = ms::find (zones, *it) == nullptr ? selection.erase (it) : std::next (it);
    if (selection.count (lead) == 0)
        lead = selection.empty() ? 0 : *selection.begin();

    // Dim while no sample uses it, as it then does nothing.
    const float shade = usesSelect() ? 1.0f : 0.4f;
    controls[selectKnob].slider.setAlpha (shade);
    controls[selectKnob].label.setAlpha (shade);

    const auto* z = primary();
    for (auto& k : knobs)
    {
        k->slider.setEnabled (z != nullptr);
        if (z != nullptr)
            k->slider.setValue (k->get (*z), juce::dontSendNotification);
    }
    for (auto [b, on] : { std::pair<juce::TextButton*, bool> { &reverseBtn, z != nullptr && z->reverse }, { &loopBtn, z != nullptr && z->loop }, { &oneShotBtn, z != nullptr && z->oneShot },
                          { &muteBtn, z != nullptr && z->mute }, { &soloBtn, z != nullptr && z->solo } })
    {
        b->setEnabled (z != nullptr);
        b->setToggleState (on, juce::dontSendNotification);
    }
    loopBtn.setButtonText (z != nullptr && z->loop && z->pingPong ? "PING-PONG" : "LOOP");
    loopFadeKnob->slider.setEnabled (z != nullptr && z->loop && ! z->pingPong);
    turnsBtn.setEnabled (z != nullptr && (z->roundRobin != 0 || selection.size() > 1));
    turnsBtn.setToggleState (z != nullptr && z->roundRobin != 0, juce::dontSendNotification);
    replaceBtn.setEnabled (z != nullptr && z->chop < 0); // a slice's file is the chopper's track
    editSliceBtn.setEnabled (z != nullptr && z->chop >= 0);
    const bool stacked = z != nullptr && stackOf (*z).size() > 1;
    prevBtn.setEnabled (stacked);
    nextBtn.setEnabled (stacked);
    deleteBtn.setEnabled (z != nullptr);
    clearBtn.setEnabled (! zones.empty());
    distributeBtn.setEnabled (zones.size() > 1);
    zoneLabel.setText (z == nullptr ? juce::String ("No zone selected")
                                    : juce::String::fromUTF8 (z->name.c_str())
                                          + (selection.size() > 1 ? "  + " + juce::String ((int) selection.size() - 1) + " more" : juce::String()),
                       juce::dontSendNotification);
    zoneInfo.setText (z == nullptr ? juce::String ("Click a zone in the map") : describe (*z), juce::dontSendNotification);
    shownRevision = instrument().getRevision();
    map->repaint();
    list->update();
    keyboard->repaint();
    wave->repaint();
    padsChanged();
}

void MultiPanel::tick()
{
    followPadSelection();
    followPadModes();
    followPads();
    releaseKeys (false);
    // A preview that ended on its own (a one-shot reaching its end) or was stolen leaves no
    // head behind: drop its marker rather than pointing at a silent zone for ever. The grace
    // period covers the moments between asking for the preview and its first rendered block.
    if (auditioningId != 0 && juce::Time::getMillisecondCounter() > auditionStartedMs + 200)
    {
        bool shown = false;
        for (const auto& h : proc.getMultiHeads())
            shown = shown || h.zone.load (std::memory_order_relaxed) == auditioningId;
        if (! shown)
        {
            auditioningId = 0;
            map->repaint();
            list->repaint();
        }
    }
    const bool loading = instrument().isLoading();
    if (loading || wasLoading || shownRevision != instrument().getRevision())
        refresh();
    wasLoading = loading;

    std::vector<float> heads;
    if (const auto* z = primary())
    {
        for (const auto& h : proc.getMultiHeads())
            if (h.zone.load (std::memory_order_relaxed) == z->id)
                heads.push_back (h.frame.load (std::memory_order_relaxed));
        // A slice is the chopper's voice, so its position is the chopper's playhead.
        const auto* sample = proc.getPadSample (z->chop);
        if (z->chop >= 0 && sample != nullptr && proc.padOnScreen (z->chop) && proc.sampler.activeVoices() > 0)
            if (const double at = proc.getPlayhead() * sample->fileRate; at >= (double) z->start && (z->end < 0 || at <= (double) z->end))
                heads.push_back ((float) at);
    }
    wave->setHeads (std::move (heads));

    bool moved = false;
    for (size_t k = 0; k < shownKeys.size(); ++k)
    {
        const bool down = proc.multiKeysDown[k].load (std::memory_order_relaxed);
        moved = moved || down != shownKeys[k];
        shownKeys[k] = down;
    }
    if (moved)
    {
        keyboard->repaint();
        padsChanged();
    }
}

void MultiPanel::paint (juce::Graphics& g)
{
    drawPanel (g, toolArea, cardRadius, false, &proc.theme);
    drawPanel (g, zoneArea, cardRadius, false, &proc.theme);
}

void MultiPanel::resized()
{
    auto r = getLocalBounds();
    auto placeKnob = [] (Knob& k, juce::Rectangle<int> cell) {
        k.label.setBounds (cell.removeFromTop (12));
        k.slider.setBounds (cell);
    };

    toolArea = r.removeFromTop (72);
    auto tools = toolArea.reduced (12, 6);
    auto side = tools.removeFromRight (148).withSizeKeepingCentre (148, 60);
    side = side.withSizeKeepingCentre (side.getWidth(), 28);
    monoBtn.setBounds (side.removeFromLeft (54));
    liveBtn.setBounds (side.withTrimmedLeft (4));
    tools.removeFromRight (8);
    auto mains = tools.removeFromRight (66 * (int) controls.size());
    for (auto& k : controls)
        placeKnob (k, mains.removeFromLeft (66).reduced (1, 0));
    tools.removeFromRight (6);
    tools = tools.withSizeKeepingCentre (tools.getWidth(), 52);
    auto labels = tools.removeFromTop (22);
    addBtn.setBounds (tools.removeFromLeft (118).reduced (0, 1));
    tools.removeFromLeft (8);
    importMode.setBounds (tools.removeFromLeft (juce::jlimit (60, 250, tools.getWidth() - 246)).reduced (0, 1));
    tools.removeFromLeft (8);
    deleteBtn.setBounds (tools.removeFromLeft (70).reduced (0, 1));
    tools.removeFromLeft (6);
    clearBtn.setBounds (tools.removeFromLeft (62).reduced (0, 1));
    tools.removeFromLeft (6);
    distributeBtn.setBounds (tools.removeFromLeft (94).reduced (0, 1));
    importLabel.setBounds (labels.withTrimmedLeft (122).withWidth (110));
    auto views = labels.withLeft (deleteBtn.getX()).withRight (distributeBtn.getRight()).withTrimmedBottom (3);
    mapBtn.setBounds (views.removeFromLeft (views.getWidth() / 2 - 3));
    views.removeFromLeft (6);
    listBtn.setBounds (views);

    r.removeFromTop (gap);
    zoneArea = r.removeFromBottom (juce::jlimit (190, 310, r.getHeight() * 52 / 100));
    r.removeFromBottom (gap);
    auto keyRow = r.removeFromBottom (38);
    map->setBounds (r);
    list->setBounds (r);
    if (list->isVisible())
        keyRow = keyRow.withX (r.getX() + list->keyColumn().getX()).withWidth (list->keyColumn().getWidth());
    keyboard->setBounds (keyRow);

    auto zone = zoneArea.reduced (12, 8);
    auto header = zone.removeFromTop (28);
    for (auto* b : { &replaceBtn, &turnsBtn, &soloBtn, &muteBtn, &oneShotBtn, &loopBtn, &reverseBtn, &editSliceBtn })
    {
        b->setBounds (header.removeFromRight (b == &replaceBtn || b == &turnsBtn ? 108 : b == &editSliceBtn ? 92 : 74).reduced (0, 1));
        header.removeFromRight (6);
    }
    prevBtn.setBounds (header.removeFromLeft (26).reduced (0, 1));
    header.removeFromLeft (4);
    nextBtn.setBounds (header.removeFromLeft (26).reduced (0, 1));
    header.removeFromLeft (4);
    zoneLabel.setBounds (header.removeFromLeft (header.getWidth() * 45 / 100));
    zoneInfo.setBounds (header);
    zone.removeFromTop (6);
    auto rows = zone.removeFromBottom (72);
    zone.removeFromBottom (6);
    wave->setBounds (zone);
    const int count = (int) knobs.size();
    for (int i = 0; i < count; ++i)
        placeKnob (*knobs[(size_t) i], { rows.getX() + rows.getWidth() * i / count, rows.getY(), rows.getWidth() / count, rows.getHeight() });
}
} // namespace ui
