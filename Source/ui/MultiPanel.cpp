#include "MultiPanel.h"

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
        setTooltip ("Drag a zone to move it, or an edge to resize it. Alt-drag keeps its root key. Drag from an empty spot to select several, or Ctrl/Shift-click them.");
    }

    float xOf (int key) const { return (float) key * (float) getWidth() / (float) kKeys; }
    float yOf (int velocity) const { return (1.0f - (float) velocity / 127.0f) * (float) getHeight(); } // top edge
    int keyAt (float x) const { return juce::jlimit (0, 127, (int) (x * (float) kKeys / (float) juce::jmax (1, getWidth()))); }
    int velocityAt (float y) const { return juce::jlimit (1, 127, 127 - (int) (y * 127.0f / (float) juce::jmax (1, getHeight()))); }
    juce::Rectangle<float> boxOf (const Zone& z) const
    {
        return juce::Rectangle<float>::leftTopRightBottom (xOf (z.key.lo), yOf (z.velocity.hi), xOf (z.key.hi + 1), yOf (z.velocity.lo - 1));
    }

    // Round-robin partners cover the same keys, so each is shown as a slice of the box.
    juce::Rectangle<float> sliceOf (const Zone& z) const
    {
        const auto [turn, turns] = owner.turnOf (z);
        const auto box = boxOf (z);
        const float h = box.getHeight() / (float) turns;
        return box.withY (box.getY() + h * (float) turn).withHeight (h);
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
        setTooltip ("Drag the start and end in the upper half, the loop in the lower half. Anywhere else, drag up or down to zoom and sideways to move. Double-click shows everything.");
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
        const float mid = (float) getHeight() * 0.5f;
        const float scale = waveformDisplayGain (file.overviewMin, file.overviewMax) * mid * 0.95f;
        const double perPixel = viewLen / juce::jmax (1, getWidth());
        const auto colour = owner.colourOf (*z);
        const float from = xOf (z->start), to = xOf (endOf (*z));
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
            g.setColour (colour.withAlpha (inside ? 0.95f : 0.25f));
            g.drawVerticalLine (x, juce::jmax (0.0f, mid - hi * scale - 0.5f), juce::jmin ((float) getHeight(), mid - lo * scale + 0.5f));
        }
        if (z->loop)
        {
            const float a = xOf (z->loopStart), b = xOf (loopEndOf (*z));
            g.setColour (theme.accent().withAlpha (0.13f));
            g.fillRect (juce::Rectangle<float>::leftTopRightBottom (a, mid, b, (float) getHeight()));
            marker (g, a, theme.accent(), false, true);
            marker (g, b, theme.accent(), false, false);
        }
        marker (g, from, text, true, true);
        marker (g, to, text, true, false);
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        setMouseCursor (handleAt (e.position) != none ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::NormalCursor);
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        owner.focusEditor();
        handle = handleAt (e.position);
        if (handle != none)
            owner.checkpoint();
        viewLenFrom = viewLen;
        grabbed = viewStart + e.position.x * viewLen / juce::jmax (1, getWidth());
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
        const auto at = juce::jlimit<int64_t> (0, frames, (int64_t) (viewStart + e.position.x * viewLen / juce::jmax (1, getWidth())));
        const int64_t gap = juce::jmin<int64_t> (ms::kMinLoopFrames, frames);
        const auto end = endOf (z), loopEnd = loopEndOf (z);
        if (handle == start) z.start = juce::jlimit<int64_t> (0, juce::jmax<int64_t> (0, end - gap), at);
        if (handle == finish) z.end = at >= frames ? -1 : juce::jmax<int64_t> (z.start + gap, at);
        if (handle == loopStart) z.loopStart = juce::jlimit<int64_t> (z.start, juce::jmax<int64_t> (z.start, loopEnd - gap), at);
        if (handle == loopFinish) z.loopEnd = at >= end ? -1 : juce::jmax<int64_t> (juce::jmax (z.start, z.loopStart) + gap, at);
        owner.setZones ({ z });
    }

    void mouseUp (const juce::MouseEvent&) override { handle = none; }
    void mouseDoubleClick (const juce::MouseEvent&) override
    {
        shownAsset = 0;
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
    enum Handle { none, start, finish, loopStart, loopFinish };

    void follow (const Zone& z, int length)
    {
        if (z.asset == shownAsset && length == frames)
            return;
        shownAsset = z.asset;
        frames = length;
        viewStart = 0.0;
        viewLen = juce::jmax (1.0, (double) frames);
    }
    void clampView() { viewStart = juce::jlimit (0.0, juce::jmax (0.0, (double) frames - viewLen), viewStart); }
    float xOf (int64_t frame) const { return (float) (((double) frame - viewStart) / viewLen * getWidth()); }
    int64_t endOf (const Zone& z) const { return z.end < 0 ? frames : juce::jmin (z.end, frames); }
    int64_t loopEndOf (const Zone& z) const { return z.loopEnd < 0 ? endOf (z) : juce::jmin (z.loopEnd, endOf (z)); }

    Handle handleAt (juce::Point<float> p) const
    {
        const auto* z = owner.primary();
        if (z == nullptr || frames <= 0 || z->asset != shownAsset)
            return none;
        const bool lower = z->loop && p.y > (float) getHeight() * 0.5f;
        const float a = std::abs (p.x - xOf (lower ? z->loopStart : z->start)), b = std::abs (p.x - xOf (lower ? loopEndOf (*z) : endOf (*z)));
        if (juce::jmin (a, b) > 9.0f)
            return none;
        return a <= b ? (lower ? loopStart : start) : (lower ? loopFinish : finish);
    }

    void marker (juce::Graphics& g, float x, juce::Colour c, bool upper, bool opening) const
    {
        x = opening ? x : x - 2.0f;
        const float h = (float) getHeight();
        g.setColour (c);
        g.fillRect (x, upper ? 0.0f : h * 0.5f, 2.0f, upper ? h : h * 0.5f);
        g.fillRect (opening ? x : x - 6.0f, upper ? 0.0f : h - 12.0f, 8.0f, 12.0f);
    }

    MultiPanel& owner;
    Id shownAsset = 0;
    int64_t frames = 0;
    double viewStart = 0.0, viewLen = 1.0, viewLenFrom = 1.0, grabbed = 0.0;
    Handle handle = none;
};

//==============================================================================
// The same pads as the chopper's, on the same notes: hit them to play, drop samples on them.
class MultiPanel::PadStrip : public juce::Component, public juce::SettableTooltipClient
{
public:
    explicit PadStrip (MultiPanel& p) : owner (p)
    {
        setTooltip ("Click a pad to play it. Drop samples on it: the first fills it, the next ones take turns (round robin).");
    }

    int padAt (juce::Point<int> p) const
    {
        for (int i = 0; i < kPadsPerBank; ++i)
            if (cellOf (i).contains (p))
                return owner.proc.bank * kPadsPerBank + i;
        return -1;
    }

    void setHover (int pad)
    {
        if (std::exchange (hover, pad) != pad)
            repaint();
    }

    void paint (juce::Graphics& g) override
    {
        const auto& theme = owner.proc.theme;
        const auto accent = theme.accent();
        for (int b = 0; b < kNumBanks; ++b)
        {
            const bool on = b == owner.proc.bank;
            const auto r = bankCell (b).toFloat().reduced (1.0f);
            g.setColour (on ? accent.withAlpha (0.25f) : theme.panel());
            g.fillRoundedRectangle (r, 3.0f);
            g.setColour (on ? accent : textMid);
            g.setFont (font (textMeta, true));
            g.drawText (juce::String::charToString ((juce::juce_wchar) ('A' + b)), r, juce::Justification::centred);
        }
        for (int i = 0; i < kPadsPerBank; ++i)
        {
            const int pad = owner.proc.bank * kPadsPerBank + i, note = owner.proc.getPadNote (pad);
            const auto* z = ms::find (owner.instrument().getModel().zones, owner.zoneOnKey (note, false));
            const auto r = cellOf (i).toFloat().reduced (1.5f);
            const bool down = juce::isPositiveAndBelow (note, kKeys) && owner.shownKeys[(size_t) note];
            const bool chosen = z != nullptr && owner.selection.count (z->id) > 0;
            const auto colour = z != nullptr ? owner.colourOf (*z) : theme.border();
            g.setColour (hover == pad ? accent.withAlpha (0.45f) : down ? colour.withAlpha (0.8f) : z != nullptr ? colour.withAlpha (0.25f) : theme.panel());
            g.fillRoundedRectangle (r, 5.0f);
            g.setColour (hover == pad ? accent : chosen ? text : colour.withAlpha (0.8f));
            g.drawRoundedRectangle (r, 5.0f, chosen || hover == pad ? 2.0f : 1.0f);
            auto inner = r.reduced (5.0f, 4.0f);
            auto top = inner.removeFromTop (13.0f);
            g.setFont (font (textSmall, true));
            g.setColour (text);
            g.drawText (padLabel (pad), top, juce::Justification::centredLeft);
            g.setFont (font (textMicro));
            g.setColour (textMid);
            g.drawText (note >= 0 ? noteName (note) : juce::String ("-"), top, juce::Justification::centredRight);
            g.drawText (z != nullptr ? juce::String::fromUTF8 (z->name.c_str()) : juce::String ("empty"), inner.removeFromTop (13.0f), juce::Justification::centredLeft);
            if (z != nullptr && z->roundRobin != 0)
            {
                g.setColour (accent);
                g.setFont (font (textMicro, true));
                g.drawText ("RR x" + juce::String (owner.turnOf (*z).second), inner, juce::Justification::centredLeft);
            }
        }
    }

    void mouseDown (const juce::MouseEvent& e) override
    {
        owner.focusEditor();
        for (int b = 0; b < kNumBanks; ++b)
            if (bankCell (b).contains (e.getPosition()))
            {
                owner.proc.bank = b;
                repaint();
                return;
            }
        const int pad = padAt (e.getPosition());
        if (pad < 0)
            return;
        note = owner.proc.getPadNote (pad);
        if (note < 0)
            return;
        owner.play (note, 100);
        owner.select (owner.zoneOnKey (note, false), false);
    }
    void mouseUp (const juce::MouseEvent&) override { release(); }
    void release()
    {
        if (const int old = std::exchange (note, -1); old >= 0)
            owner.stop (old);
    }

private:
    static constexpr int bankWidth = 44;
    juce::Rectangle<int> bankCell (int b) const
    {
        const int w = bankWidth / 2 - 1, h = getHeight() / 2;
        return { (b % 2) * w, (b / 2) * h, w, h };
    }
    juce::Rectangle<int> cellOf (int i) const
    {
        const int w = getWidth() - bankWidth, x = bankWidth + w * i / kPadsPerBank;
        return { x, 0, bankWidth + w * (i + 1) / kPadsPerBank - x, getHeight() };
    }

    MultiPanel& owner;
    int hover = -1, note = -1;
};

//==============================================================================
MultiPanel::MultiPanel (FlayrChopProcessor& p)
    : proc (p), map (std::make_unique<Map> (*this)), keyboard (std::make_unique<Keyboard> (*this)), wave (std::make_unique<Wave> (*this)),
      strip (std::make_unique<PadStrip> (*this))
{
    typedNotes.fill (-1);
    addAndMakeVisible (*map);
    addAndMakeVisible (*keyboard);
    addAndMakeVisible (*wave);
    addAndMakeVisible (*strip);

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
    importMode.addItem ("Note in file name (middle C = C3)", (int) ImportMode::NamesC3);
    importMode.addItem ("Note in file name (middle C = C4)", (int) ImportMode::NamesC4);
    importMode.addItem ("One key each", (int) ImportMode::OneKeyEach);
    importMode.addItem ("Split by velocity", (int) ImportMode::VelocitySplit);
    importMode.addItem ("Layer (all together)", (int) ImportMode::Layers);
    importMode.addItem ("Round robin (take turns)", (int) ImportMode::RoundRobin);
    importMode.setSelectedId ((int) ImportMode::NamesC3, juce::dontSendNotification);
    importMode.setTooltip ("Where new samples go. Files without a note in their name get one key each.");

    addAndMakeVisible (replaceBtn);
    replaceBtn.setTooltip ("Use another file for this sample, or find a missing one");
    replaceBtn.onClick = [this] { replaceFile(); };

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
    setUpToggle (loopBtn, &Zone::loop, "Repeat the loop while the note is held: set it in the waveform's lower half");
    setUpToggle (muteBtn, &Zone::mute, "Silence this zone");
    setUpToggle (soloBtn, &Zone::solo, "Hear only soloed zones");
    addAndMakeVisible (turnsBtn);
    turnsBtn.setTooltip ("The selected zones take turns, one a note, on the keys of the last one clicked. Click again to split them up.");
    turnsBtn.onClick = [this] { toggleRoundRobin(); };

    const std::pair<const char*, const char*> params[] = { { "VOLUME", "msGain" }, { "SELECT", "msSelect" }, { "PITCH", "msPitch" },
                                                           { "ATTACK", "msAttack" }, { "RELEASE", "msRelease" } };
    const char* units[] = { " dB", " %", " st", " ms", " ms" };
    for (size_t i = 0; i < controls.size(); ++i)
    {
        setUpKnob (controls[i], params[i].first);
        controls[i].attachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (proc.apvts, params[i].second, controls[i].slider);
        controls[i].slider.setTextValueSuffix (units[i]);
    }
    controls[1].slider.setTooltip ("Moves between zones by their Select range");
    controls[2].slider.getProperties().set ("bipolar", true);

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
    addKnob ("FINE TUNE", -100, 100, 0.1, 0, false, [] (const Zone& z) { return z.cents; }, [] (Zone& z, double v) { z.cents = (float) v; }, "In cents");
    knobs.back()->slider.getProperties().set ("bipolar", true);
    addKnob ("KEY TRACK", 0, 200, 1, 100, false, [] (const Zone& z) { return z.tracking * 100.0; }, [] (Zone& z, double v) { z.tracking = (float) (v / 100.0); },
             "How far the pitch follows the keyboard: 0 plays every key at the same pitch");
    addKnob ("KEY FADE L", 0, 127, 1, 0, true, [] (const Zone& z) { return z.key.fadeIn; }, [] (Zone& z, double v) { z.key.fadeIn = (int) v; }, "Fades in over this many keys");
    addKnob ("KEY FADE R", 0, 127, 1, 0, true, [] (const Zone& z) { return z.key.fadeOut; }, [] (Zone& z, double v) { z.key.fadeOut = (int) v; }, "Fades out over this many keys");
    addKnob ("VEL FADE L", 0, 126, 1, 0, true, [] (const Zone& z) { return z.velocity.fadeIn; }, [] (Zone& z, double v) { z.velocity.fadeIn = (int) v; }, "Fades in over this many velocities");
    addKnob ("VEL FADE H", 0, 126, 1, 0, true, [] (const Zone& z) { return z.velocity.fadeOut; }, [] (Zone& z, double v) { z.velocity.fadeOut = (int) v; }, "Fades out over this many velocities");
    addKnob ("SELECT LO", 0, 100, 1, 0, true, [] (const Zone& z) { return z.select.lo * 100.0; }, [=] (Zone& z, double v) { moveLo (z.select, (float) (v / 100.0)); }, "Plays while the Select knob is at least here");
    addKnob ("SELECT HI", 0, 100, 1, 100, true, [] (const Zone& z) { return z.select.hi * 100.0; }, [=] (Zone& z, double v) { moveHi (z.select, (float) (v / 100.0)); }, "Plays while the Select knob is at most here");
    refresh();
}

MultiPanel::~MultiPanel()
{
    strip->release();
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

void MultiPanel::select (Id id, bool add)
{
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
    refresh();
}

void MultiPanel::redo()
{
    gestureOpen = false;
    lastGesture = {};
    instrument().redo();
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
    strip->setHover (strip->getBounds().contains (p) ? strip->padAt (p - strip->getPosition()) : -1);
    const auto now = map->getBounds().contains (p) ? p - map->getPosition() : juce::Point<int> (-1, -1);
    if (now != map->hover)
    {
        map->hover = now;
        map->repaint();
    }
}

void MultiPanel::dropFiles (const juce::StringArray& paths, juce::Point<int> where)
{
    if (strip->getBounds().contains (where))
    {
        const int pad = strip->padAt (where - strip->getPosition());
        setDropHover ({ -1, -1 });
        if (pad >= 0)
            addToPad (paths, pad, false);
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
    return mode == ImportMode::Layers ? Join::Layer : mode == ImportMode::VelocitySplit ? Join::Velocity : Join::RoundRobin;
}

ms::Id MultiPanel::zoneOnKey (int note, bool alone) const
{
    if (note >= 0)
        for (const auto& z : instrument().getModel().zones)
            if (note >= z.key.lo && note <= z.key.hi && (! alone || z.key.lo == z.key.hi))
                return z.id;
    return 0;
}

// Slices go on the pads' notes that nothing plays yet; the needed pad's goes there whatever does.
void MultiPanel::bringInChops (int neededPad)
{
    const auto* sample = proc.getSample();
    if (sample == nullptr)
        return;
    auto& ins = instrument();
    bool anyCue = false;
    for (int i = 0; i < kNumPads; ++i)
        anyCue = anyCue || proc.getPad (i).hasCue();

    Id asset = 0;
    const auto path = sample->file.getFullPathName().toStdString();
    for (const auto& a : ins.getModel().assets)
        if (a.path == path)
            asset = a.id;
    for (int i = 0; i < kNumPads; ++i)
    {
        const auto pad = proc.getPad (i);
        const int note = proc.getPadNote (i);
        const bool needed = i == neededPad;
        if (note < 0 || ! (pad.hasCue() || (! anyCue && i == juce::jmax (0, neededPad)))) // without chops, the whole track
            continue;
        if (zoneOnKey (note, true) != 0 || (! needed && zoneOnKey (note, false) != 0))
            continue;
        if (asset == 0)
        {
            const auto imported = ins.importFiles ({ sample->file });
            if (imported.assets.empty())
            {
                proc.setStatus (imported.rejected.joinIntoString (", "));
                return;
            }
            asset = imported.assets.front();
        }
        clearKey (note);
        Zone z;
        z.asset = asset;
        z.name = (padLabel (i) + " " + sample->file.getFileNameWithoutExtension()).toStdString();
        z.key = { note, note, 0, 0 };
        z.root = juce::jlimit (0, 127, note - juce::roundToInt (pad.keyShift));
        if (pad.hasCue())
        {
            z.start = (int64_t) (pad.cue * sample->fileRate);
            const double end = proc.padEnd (i);
            z.end = end > pad.cue ? (int64_t) (end * sample->fileRate) : -1;
        }
        z.gainDb = pad.gainDb;
        z.pan = pad.pan;
        z.reverse = pad.reverse;
        z.loop = pad.mode == PadMode::Loop;
        z.loopStart = z.start;
        ins.addZone (z);
    }
}

void MultiPanel::startFromChops()
{
    if (! instrument().getModel().zones.empty() || ! proc.hasSample())
        return;
    checkpoint();
    bringInChops (-1);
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
        joinZone (rest, target, z->roundRobin != 0 ? Join::RoundRobin : joinMode());
    }
    proc.bank = pad / kPadsPerBank;
    refresh();
}

void MultiPanel::askJoin (const juce::StringArray& paths, Id target, int key)
{
    const auto* z = ms::find (instrument().getModel().zones, target);
    if (z == nullptr)
        return;
    // No question when the answer is known. Only a zone over several keys leaves one open.
    if (z->roundRobin != 0 || z->key.lo == z->key.hi || joinMode() != Join::RoundRobin
        || (ImportMode) importMode.getSelectedId() == ImportMode::RoundRobin)
        return joinZone (paths, target, z->roundRobin != 0 ? Join::RoundRobin : joinMode());

    juce::PopupMenu m;
    m.addSectionHeader ("Add to " + juce::String::fromUTF8 (z->name.c_str()));
    m.addItem ((int) Join::RoundRobin, "Round robin: take turns");
    m.addItem ((int) Join::Layer, "Layer: play together");
    m.addItem ((int) Join::Velocity, "Velocity: harder hits play the new one");
    if (key >= 0)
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
void MultiPanel::play (int note, int velocity) { proc.triggerMultiFromUI (note, velocity); }
void MultiPanel::stop (int note) { proc.triggerMultiFromUI (note, 0); }

void MultiPanel::setActive (bool on)
{
    if (! on)
    {
        strip->release();
        strip->setHover (-1);
        keyboard->release();
        releaseKeys (true);
        map->hover = { -1, -1 };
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
               + (a->channels == 1 ? "mono" : "stereo") + (z.roundRobin != 0 ? "   round robin " + juce::String (turnOf (z).first + 1) + " of " + juce::String (turnOf (z).second) : juce::String());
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

    const auto* z = primary();
    for (auto& k : knobs)
    {
        k->slider.setEnabled (z != nullptr);
        if (z != nullptr)
            k->slider.setValue (k->get (*z), juce::dontSendNotification);
    }
    for (auto [b, on] : { std::pair<juce::TextButton*, bool> { &reverseBtn, z != nullptr && z->reverse }, { &loopBtn, z != nullptr && z->loop },
                          { &muteBtn, z != nullptr && z->mute }, { &soloBtn, z != nullptr && z->solo } })
    {
        b->setEnabled (z != nullptr);
        b->setToggleState (on, juce::dontSendNotification);
    }
    turnsBtn.setEnabled (z != nullptr && (z->roundRobin != 0 || selection.size() > 1));
    turnsBtn.setToggleState (z != nullptr && z->roundRobin != 0, juce::dontSendNotification);
    replaceBtn.setEnabled (z != nullptr);
    deleteBtn.setEnabled (z != nullptr);
    clearBtn.setEnabled (! zones.empty());
    zoneLabel.setText (z == nullptr ? juce::String ("No zone selected")
                                    : juce::String::fromUTF8 (z->name.c_str())
                                          + (selection.size() > 1 ? "  + " + juce::String ((int) selection.size() - 1) + " more" : juce::String()),
                       juce::dontSendNotification);
    zoneInfo.setText (z == nullptr ? juce::String ("Click a zone in the map") : describe (*z), juce::dontSendNotification);
    shownRevision = instrument().getRevision();
    map->repaint();
    keyboard->repaint();
    wave->repaint();
    strip->repaint();
}

void MultiPanel::tick()
{
    releaseKeys (false);
    const bool loading = instrument().isLoading();
    if (loading || wasLoading || shownRevision != instrument().getRevision())
        refresh();
    wasLoading = loading;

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
        strip->repaint();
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

    toolArea = r.removeFromTop (84);
    auto tools = toolArea.reduced (12, 6);
    auto mains = tools.removeFromRight (74 * (int) controls.size());
    for (auto& k : controls)
        placeKnob (k, mains.removeFromLeft (74).reduced (2, 0));
    tools = tools.withSizeKeepingCentre (tools.getWidth(), 46);
    importLabel.setBounds (tools.removeFromTop (16).withTrimmedLeft (122));
    addBtn.setBounds (tools.removeFromLeft (118).reduced (0, 1));
    tools.removeFromLeft (8);
    importMode.setBounds (tools.removeFromLeft (juce::jmin (250, tools.getWidth() - 160)).reduced (0, 1));
    tools.removeFromLeft (8);
    deleteBtn.setBounds (tools.removeFromLeft (70).reduced (0, 1));
    tools.removeFromLeft (6);
    clearBtn.setBounds (tools.removeFromLeft (62).reduced (0, 1));

    r.removeFromTop (gap);
    zoneArea = r.removeFromBottom (juce::jlimit (236, 300, r.getHeight() * 45 / 100));
    r.removeFromBottom (gap);
    strip->setBounds (r.removeFromBottom (54));
    r.removeFromBottom (6);
    keyboard->setBounds (r.removeFromBottom (44));
    map->setBounds (r);

    auto zone = zoneArea.reduced (12, 8);
    auto header = zone.removeFromTop (28);
    for (auto* b : { &replaceBtn, &turnsBtn, &soloBtn, &muteBtn, &loopBtn, &reverseBtn })
    {
        b->setBounds (header.removeFromRight (b == &replaceBtn || b == &turnsBtn ? 108 : 74).reduced (0, 1));
        header.removeFromRight (6);
    }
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
