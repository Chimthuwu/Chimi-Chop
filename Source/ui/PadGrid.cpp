#include "PadGrid.h"

using namespace chop;

namespace ui
{
namespace
{
const char* const padKeys = "awsedftgyhujkol;";
constexpr int bankRowHeight = 24;
constexpr int minBankWidth = 280;
constexpr int minBankHeight = 224;
constexpr int bankNavigationHeight = 26;
constexpr int bankSpacing = 8;
} // namespace

juce::String padKeyName (int pad)
{
    return juce::String::charToString ((juce::juce_wchar) padKeys[pad % kPadsPerBank]).toUpperCase();
}

void paintPadWave (juce::Graphics& g, juce::Rectangle<float> area, const Theme& theme, juce::Colour tint, const std::vector<float>& lows,
                   const std::vector<float>& highs, int a, int e, bool reverse)
{
    const int n = (int) juce::jmin (lows.size(), highs.size());
    const int steps = juce::jlimit (8, 56, area.getWidth() > 0 ? (int) area.getWidth() / 2 : 8);

    // The slice is scaled to its own peak, so quiet material still reads as a waveform instead of a
    // flat line and every pad thumbnail is legible without lying about relative level.
    std::array<float, 56> peaks {};
    float loudest = 0.0f;
    for (int k = 0; k < steps; ++k)
    {
        const int b0 = a + (e - a) * k / steps;
        const int b1 = juce::jmax (b0 + 1, a + (e - a) * (k + 1) / steps);
        for (int b = b0; b < b1 && b < n; ++b)
            peaks[(size_t) k] = juce::jmax (peaks[(size_t) k], juce::jmax (std::abs (lows[(size_t) b]),
                                                                        std::abs (highs[(size_t) b])));
        loudest = juce::jmax (loudest, peaks[(size_t) k]);
    }
    const float scale = loudest > 1.0e-4f ? 1.0f / loudest : 0.0f;

    juce::Path shape;
    const float mid = area.getCentreY();
    const float amp = area.getHeight() * 0.46f;
    shape.startNewSubPath (area.getX(), mid);
    for (int k = 0; k < steps; ++k)
    {
        const float x = area.getX() + area.getWidth() * (float) k / (float) (steps - 1);
        shape.lineTo (x, mid - juce::jlimit (0.0f, 1.0f, peaks[(size_t) (reverse ? steps - 1 - k : k)] * scale) * amp);
    }
    shape.lineTo (area.getRight(), mid);

    juce::Path filled (shape);
    filled.lineTo (area.getRight(), mid);
    filled.lineTo (area.getX(), mid);
    filled.closeSubPath();

    // The thumbnail keeps the pad's identity but borrows the waveform gradient, so the grid and the
    // main view read as the same instrument.
    juce::ColourGradient grad (tint.withAlpha (0.30f), area.getX(), area.getCentreY(),
                               theme.waveformAt (0.72f).withAlpha (0.18f), area.getRight(), area.getCentreY(),
                               false);
    g.setGradientFill (grad);
    g.fillPath (filled);
    g.setColour (tint.withAlpha (0.85f));
    g.strokePath (shape, juce::PathStrokeType (1.0f));
}

void paintPadFace (juce::Graphics& g, juce::Rectangle<float> b, const PadFace& face, const Theme& theme)
{
    const auto tint = face.tint;
    const bool primary = face.primary, selected = face.selected;

    // Selected pads get a restrained neon halo, not a glowing card.
    if (primary && theme.glow() > 0.01f)
    {
        g.setColour (theme.accent().withAlpha (0.09f * theme.glow()));
        g.fillRoundedRectangle (b.expanded (1.5f), 7.0f);
    }

    juce::Colour fill = face.filled ? surfaceRaised : surface;
    if (face.hovered)
        fill = fill.brighter (0.05f);
    g.setColour (fill);
    g.fillRoundedRectangle (b, 6.0f);

    if (face.filled)
    {
        // A restrained identity strip, not a saturated gradient.
        g.setColour (tint.withAlpha (primary ? 0.85f : 0.45f));
        g.fillRoundedRectangle (b.withHeight (2.5f).reduced (1.0f, 0.0f), 1.2f);
    }

    if (face.dropHighlighted)
    {
        g.setColour (theme.accent().withAlpha (0.18f));
        g.fillRoundedRectangle (b, 6.0f);
    }

    // Live activity: a soft inner lift and a level bar along the bottom.
    if (face.level > 0.01f)
    {
        g.setColour (theme.accent().withAlpha (0.10f * face.level));
        g.fillRoundedRectangle (b, 6.0f);
        g.setColour (theme.accent().withAlpha (0.55f * face.level));
        g.fillRoundedRectangle (b.withTop (b.getBottom() - 2.0f).reduced (2.0f, 0.0f), 1.0f);
    }

    g.setColour (selected ? theme.accent()
                          : (face.filled ? theme.border().brighter (0.30f) : theme.border()));
    g.drawRoundedRectangle (b.reduced (0.5f), 6.0f, primary ? 2.0f : (selected ? 1.5f : 1.0f));

    if (face.focused)
    {
        g.setColour (textMid);
        g.drawRoundedRectangle (b.reduced (3.0f), 4.0f, 1.0f);
    }

    if (primary)
    {
        // A corner marker so selection survives a monochrome display.
        juce::Path corner;
        const float m = 9.0f;
        corner.addTriangle (b.getX() + 1.0f, b.getY() + 1.0f, b.getX() + 1.0f + m, b.getY() + 1.0f,
                            b.getX() + 1.0f, b.getY() + 1.0f + m);
        g.setColour (theme.accent());
        g.fillPath (corner);
    }

    // Text grows gently with the pad, so metadata stays legible in large banks.
    const float k = juce::jlimit (1.0f, 1.35f, juce::jmin (b.getWidth() / 70.0f, b.getHeight() / 52.0f));
    const bool narrow = b.getWidth() < 64.0f;
    auto inner = b.reduced (narrow ? 5.0f : 8.0f, 5.0f);
    auto top = inner.removeFromTop (19.0f * k);
    g.setColour (face.filled ? text : dim);
    g.setFont (font (13.5f * k, true));
    g.drawText (face.label, top.removeFromLeft (narrow ? 27.0f : 32.0f * k), juce::Justification::topLeft, false);

    // Keyboard key and MIDI note stack in the corner: both readable, neither competing with the
    // pad's identity.
    auto corner = top.removeFromRight (juce::jmax (18.0f, top.getWidth()));
    g.setFont (font (10.0f * k, true));
    g.setColour (face.filled ? textMid : dim.withAlpha (0.75f));
    if (face.key.isNotEmpty())
        g.drawText (face.key, corner.removeFromTop (11.5f * k), juce::Justification::topRight, false);
    g.setFont (font (9.5f * k));
    g.setColour (dim);
    g.drawText (face.note,
                corner.removeFromTop (10.5f * k), juce::Justification::topRight, false);

    if (! face.filled)
    {
        g.setColour (dim.withAlpha (0.7f));
        g.setFont (font (11.0f * k));
        g.drawText ("empty", inner, juce::Justification::bottomLeft, false);
        return;
    }

    const auto bottom = inner.removeFromBottom (14.0f * k);
    if (inner.getHeight() >= 7.0f && face.paintThumbnail)
        face.paintThumbnail (inner.reduced (0.0f, 1.0f).toNearestInt());

    auto duration = bottom;
    if (face.favorite)
    {
        g.setColour (warn);
        g.setFont (font (9.0f, true));
        g.drawText (juce::String::fromUTF8 ("\xe2\x98\x85"), duration.removeFromLeft (11.0f),
                    juce::Justification::bottomLeft, false);
    }
    g.setColour (text);
    g.setFont (monoFont (11.5f * k, true));
    g.drawText (face.length, duration.removeFromLeft (narrow ? juce::jmin (36.0f, duration.getWidth()) : 42.0f * k), juce::Justification::bottomLeft, false);

    if (face.badges.isNotEmpty())
    {
        g.setColour (face.strongBadges ? theme.accent().withAlpha (0.75f) : dim);
        g.setFont (font (9.5f * k, true));
        g.drawText (face.badges, duration, juce::Justification::bottomRight, false);
    }
}

PadCell::PadCell (FlayrChopProcessor& p, int absolutePad) : proc (p), pad (absolutePad)
{
    setWantsKeyboardFocus (true);
    setTitle ("Pad " + padLabel (pad));
    setDescription ("Enter triggers or selects. Shift and Enter extends selection. Shift and F10 opens pad actions."
                    " Drag to move, Alt-drag or Ctrl-drag to copy. Hold Alt and Shift to move between windows.");
}

PadCell::~PadCell()
{
    stopNote();
}

void PadCell::drawThumbnail (juce::Graphics& g, juce::Rectangle<float> area, int sliceIndex) const
{
    const auto* s = proc.getPadSample (sliceIndex);
    if (s == nullptr)
        return;
    const auto& ov = s->overview;
    const int n = (int) ov.mx.size();
    if (n <= 1)
        return;

    const auto p = proc.getPad (sliceIndex);
    const double len = juce::jmax (1e-9, s->lengthSec());
    const double end = proc.padEnd (sliceIndex);
    const double from = juce::jlimit (0.0, len, p.cue);
    const double to = juce::jlimit (from, len, end);
    const int a = juce::jlimit (0, n - 1, (int) (from / len * n));
    const int e = juce::jlimit (a + 1, n, (int) (to / len * n));
    paintPadWave (g, area, proc.theme, proc.theme.padColour (sliceIndex), ov.mn, ov.mx, a, e, p.reverse);
}

void PadCell::paintThumbnail (juce::Graphics& g, juce::Rectangle<int> area)
{
    const auto* sample = proc.getPadSample (pad);
    if (sample == nullptr || area.isEmpty())
        return;
    const auto p = proc.getPad (pad);
    const auto end = proc.padEnd (pad);
    const int theme = proc.theme.version();
    if (! thumbnail.isValid() || thumbnail.getWidth() != area.getWidth() || thumbnail.getHeight() != area.getHeight()
        || sample != thumbnailSample || p.cue != thumbnailStart || end != thumbnailEnd
        || theme != thumbnailTheme || p.reverse != thumbnailReversed)
    {
        thumbnail = juce::Image (juce::Image::ARGB, area.getWidth(), area.getHeight(), true);
        juce::Graphics imageGraphics (thumbnail);
        drawThumbnail (imageGraphics, thumbnail.getBounds().toFloat(), pad);
        thumbnailSample = sample;
        thumbnailStart = p.cue;
        thumbnailEnd = end;
        thumbnailTheme = theme;
        thumbnailReversed = p.reverse;
    }
    g.drawImageAt (thumbnail, area.getX(), area.getY());
}

void PadCell::paint (juce::Graphics& g)
{
    const auto p = proc.getPad (pad);
    PadFace face;
    face.label = padLabel (pad);
    if (proc.bank == pad / kPadsPerBank)
        face.key = padKeyName (pad);
    face.note = proc.getPadNote (pad) >= 0 ? noteName (proc.getPadNote (pad)) : juce::String ("--");
    face.tint = proc.theme.padColour (pad);
    face.filled = p.hasCue();
    face.primary = proc.selectedPad == pad;
    face.selected = proc.isSelected (pad) || face.primary;
    face.hovered = isMouseOver (true);
    face.focused = hasKeyboardFocus (false);
    face.dropHighlighted = dropHighlighted;
    face.level = level;
    if (proc.getMultisampler().getEngine() == chop::ms::Engine::Multisampler && proc.multiPadFace)
    {
        proc.multiPadFace (pad, face, g);
        paintPadFace (g, getLocalBounds().toFloat().reduced (2.0f), face, proc.theme);
        return;
    }
    if (p.hasCue())
    {
        face.length = juce::String (proc.padEnd (pad) - p.cue, 2) + "s";
        face.favorite = p.favorite;
        if (p.mode == PadMode::Gate) face.badges << "G ";
        if (p.mode == PadMode::Loop) face.badges << "L ";
        if (p.reverse) face.badges << "REV ";
        if (p.repitch) face.badges << "RP ";
        if (p.stemMask != 0xffffffffu && proc.numStems() > 0) face.badges << "STEM ";
        if (const auto tracks = proc.getTracks(); tracks.size() > 1) // whose slice: the track's number
            for (size_t t = 0; t < tracks.size(); ++t)
                if (tracks[t].id == p.track)
                    face.badges << "T" << (int) t + 1 << " ";
        face.badges = face.badges.trim();
        face.strongBadges = p.mode != PadMode::Trigger || p.reverse;
        face.paintThumbnail = [this, &g] (juce::Rectangle<int> area) { paintThumbnail (g, area); };
    }
    paintPadFace (g, getLocalBounds().toFloat().reduced (2.0f), face, proc.theme);
}

void PadCell::select (bool additive)
{
    if (! additive && ! proc.padOnScreen (pad) && proc.getMultisampler().getEngine() != chop::ms::Engine::Multisampler)
        proc.showTrack (proc.trackOfPad (pad)); // its track on screen, to edit the slice
    proc.select (pad, additive);
    if (onSelect) onSelect();
}

void PadCell::startNote()
{
    if (! auditioning && (proc.getPad (pad).hasCue() || proc.getMultisampler().getEngine() == chop::ms::Engine::Multisampler))
    {
        proc.triggerPadFromUI (pad, true);
        auditioning = true;
    }
}

void PadCell::stopNote()
{
    if (auditioning)
        proc.triggerPadFromUI (pad, false);
    auditioning = false;
}

void PadCell::showMenu()
{
    if (! proc.isSelected (pad))
        select (false);
    const auto sel = proc.getSelection();
    const auto p = proc.getPad (pad);
    const auto what = sel.size() > 1 ? juce::String ((int) sel.size()) + " pads" : padLabel (pad);
    juce::PopupMenu m;
    if (p.hasCue())
    {
        m.addItem (5, "Reverse " + padLabel (pad) + " (R for selection)", true, p.reverse);
        m.addItem (2, p.favorite ? "Remove favorite" : "Make favorite");
        m.addItem (3, "Duplicate " + what + " to next available slots",
                   sel.back() - sel.front() < kPadsPerBank);
        m.addItem (4, "Spread " + padLabel (pad) + " across the bank in key (-7..+8)");
        m.addItem (7, "Copy " + what);
        m.addSeparator();
        m.addItem (1, "Delete " + what);
    }
    else
        m.addItem (6, "Create Slice at Playhead", proc.hasSample());
    m.addItem (8, "Paste here (replace destination)", proc.canPastePadsAt (pad));

    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (this),
                     [cell = juce::Component::SafePointer<PadCell> (this), sel, p] (int r) {
        if (cell == nullptr || r == 0)
            return;
        auto& proc = cell->proc;
        const int i = cell->pad;
        const int bank = i / kPadsPerBank;
        if (r == 1) proc.deletePads (sel);
        if (r == 2) proc.updatePads (sel, [p] (Pad& q) { q.favorite = ! p.favorite; }, "Favorite");
        if (r == 3)
        {
            const int first = bank * kPadsPerBank;
            const int span = sel.back() - sel.front();
            for (int to = first; to + span < first + kPadsPerBank; ++to)
                if (std::all_of (sel.begin(), sel.end(), [&proc, to, base = sel.front()] (int from) {
                    return ! proc.getPad (to + from - base).hasCue();
                }))
                {
                    proc.movePads (sel, to, true);
                    break;
                }
        }
        if (r == 4) proc.keyShiftPad (i, bank * kPadsPerBank);
        if (r == 5) proc.reverseSlices ({ i });
        if (r == 6) proc.createSliceAtPlayhead (i);
        if (r == 7) proc.copyPadsToClipboard (sel);
        if (r == 8) proc.pastePadsAt (i);
        if (cell->onSelect) cell->onSelect();
    });
}

void PadCell::mouseDown (const juce::MouseEvent& e)
{
    dragging = keepSelection = false;
    dropTarget = -1;
    grabKeyboardFocus();
    if (e.mods.isPopupMenu())
    {
        showMenu();
        return;
    }
    if (! e.mods.isLeftButtonDown())
        return;
    if (! e.mods.isAltDown() && e.mods.isShiftDown() && ! e.mods.isCommandDown())
    {
        // Shift-click: every pad from the last one clicked to this one.
        proc.selectRange (pad);
        if (onSelect) onSelect();
        return;
    }
    if (! e.mods.isAltDown() && e.mods.isCommandDown())
    {
        select (true); // Ctrl/Cmd-click toggles one pad
        return;
    }
    keepSelection = proc.isSelected (pad) && proc.getSelection().size() > 1;
    if (! keepSelection)
        select (false);
    else if (proc.selectedPad != pad)
        proc.select (pad, false, true);
    startNote();
}

void PadCell::mouseDrag (const juce::MouseEvent& e)
{
    if (dragging || ! e.mods.isLeftButtonDown() || e.mods.isPopupMenu()
        || (e.mods.isShiftDown() && ! e.mods.isAltDown()) || ! proc.getPad (pad).hasCue() || e.getDistanceFromDragStart() < 5)
        return;
    stopNote();
    const int over = padAtScreen ? padAtScreen (e.getScreenPosition()) : -1;
    const bool copyGesture = e.mods.isAltDown() || e.mods.isCtrlDown() || e.mods.isCommandDown();
    if (over < 0 && ! juce::Rectangle<int> (getTopLevelComponent()->getScreenBounds()).expanded (8).contains (e.getScreenPosition())
        && onDragOut && ! copyGesture)
    {
        dragging = true;
        if (onHoverPad) onHoverPad (-1);
        onDragOut (e);
        return;
    }
    dropTarget = over;
    if (onHoverPad) onHoverPad (over == pad ? -1 : over);
}

void PadCell::mouseUp (const juce::MouseEvent& e)
{
    stopNote();
    const int to = dropTarget >= 0 && padAtScreen ? padAtScreen (e.getScreenPosition()) : -1;
    if (onHoverPad) onHoverPad (-1);
    if (! dragging && to >= 0 && to != pad && onDropOnPad)
        onDropOnPad (to, (e.mods.isAltDown() || e.mods.isCtrlDown() || e.mods.isCommandDown()) && ! e.mods.isShiftDown());
    else if (! dragging && keepSelection && e.getDistanceFromDragStart() < 5)
        select (false);
    keepSelection = dragging = false;
    dropTarget = -1;
}

bool PadCell::keyPressed (const juce::KeyPress& key)
{
    if (key.getKeyCode() == juce::KeyPress::F10Key && key.getModifiers().isShiftDown())
    {
        showMenu();
        return true;
    }
    if (key.getKeyCode() == juce::KeyPress::returnKey)
    {
        if (! keyboardAudition)
        {
            keyboardAudition = true;
            select (key.getModifiers().isShiftDown());
            if (! key.getModifiers().isShiftDown())
                startNote();
        }
        return true;
    }
    return false;
}

bool PadCell::keyStateChanged (bool)
{
    if (keyboardAudition && ! juce::KeyPress::isKeyCurrentlyDown (juce::KeyPress::returnKey))
    {
        stopNote();
        keyboardAudition = false;
    }
    return false;
}

void PadCell::focusGained (FocusChangeType)
{
    repaint();
}

void PadCell::focusLost (FocusChangeType)
{
    stopNote();
    keyboardAudition = false;
    repaint();
}

//==============================================================================
PadGrid::PadGrid (FlayrChopProcessor& p, int bankIndex) : proc (p), bank (bankIndex)
{
    setTitle ("Bank " + juce::String::charToString ('A' + bank));
    addAndMakeVisible (keyboardBank);
    keyboardBank.setButtonText (getTitle().toUpperCase());
    keyboardBank.setTitle ("Make " + getTitle() + " the computer keyboard bank");
    keyboardBank.setTooltip (keyboardBank.getTitle());
    keyboardBank.onClick = [this] {
        proc.bank = bank;
        proc.sendChangeMessage();
        if (onChanged) onChanged();
    };
    addAndMakeVisible (action);
    addAndMakeVisible (hide);
    addAndMakeVisible (menu);
    menu.setTitle (getTitle() + " actions");
    menu.setTooltip (menu.getTitle());
    menu.onClick = [this] { showBankMenu(); };
    for (int i = 0; i < kPadsPerBank; ++i)
    {
        auto cell = std::make_unique<PadCell> (proc, bank * kPadsPerBank + i);
        cell->onSelect = [this] { if (onChanged) onChanged(); };
        cell->padAtScreen = [this] (juce::Point<int> screen) {
            return findDropTarget ? findDropTarget (screen) : padAtScreen (screen);
        };
        cell->onHoverPad = [this] (int pad) { if (onHoverPad) onHoverPad (pad); };
        cell->onDropOnPad = [this, from = cell->index()] (int to, bool copy) {
            auto sel = proc.getSelection();
            if (std::find (sel.begin(), sel.end(), from) == sel.end())
                sel = { from };
            proc.movePads (sel, to - (from - sel.front()), copy);
            if (onChanged) onChanged();
        };
        cell->onDragOut = [this] (const juce::MouseEvent& e) { if (onDragOut) onDragOut (e); };
        addAndMakeVisible (*cell);
        cells.push_back (std::move (cell));
    }
}

void PadGrid::showBankMenu()
{
    std::vector<int> populated;
    const int first = bank * kPadsPerBank;
    for (int i = first; i < first + kPadsPerBank; ++i)
        if (proc.getPad (i).hasCue())
            populated.push_back (i);

    juce::PopupMenu items;
    items.addItem (1, "Select All in " + getTitle(), ! populated.empty());
    items.addSeparator();
    items.addItem (2, "Clear " + getTitle(), ! populated.empty());
    items.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&menu),
                         [grid = juce::Component::SafePointer<PadGrid> (this), populated] (int result) {
        if (grid == nullptr || result == 0)
            return;
        if (result == 1)
            grid->proc.selectAll (grid->bank);
        if (result == 2)
            grid->proc.updatePads (populated, [] (Pad& pad) { pad = {}; }, "Clear bank");
        if (grid->onChanged) grid->onChanged();
    });
}

int PadGrid::padAtScreen (juce::Point<int> screen) const
{
    if (! isShowing())
        return -1;
    for (auto* c = static_cast<const juce::Component*> (this); c != nullptr; c = c->getParentComponent())
        if (! c->getScreenBounds().contains (screen))
            return -1;
    const auto local = getLocalPoint (nullptr, screen);
    for (const auto& c : cells)
        if (c->getBounds().contains (local))
            return c->index();
    return -1;
}

void PadGrid::setDropTarget (int target)
{
    for (auto& c : cells)
        c->setDropHighlighted (c->index() == target);
}

void PadGrid::paint (juce::Graphics& g)
{
    const int used = (int) std::count_if (cells.begin(), cells.end(), [this] (const auto& cell) {
        return proc.getPad (cell->index()).hasCue() || proc.padPlaysMulti (cell->index());
    });
    g.setColour (dim);
    g.setFont (monoFont (10.0f));
    g.drawText (juce::String (used) + " / " + juce::String (kPadsPerBank), 66, 0, 52, bankRowHeight,
                juce::Justification::centredLeft, false);
}

void PadGrid::resized()
{
    auto r = getLocalBounds();
    auto header = r.removeFromTop (bankRowHeight);
    keyboardBank.setBounds (header.removeFromLeft (64).reduced (1, 2));
    menu.setBounds (header.removeFromRight (24).reduced (1, 2));
    hide.setBounds (header.removeFromRight (69).reduced (1, 2));
    action.setBounds (header.removeFromRight (juce::jmin (140, header.getWidth() - 51)).reduced (1, 2));
    for (int i = 0; i < kPadsPerBank; ++i)
    {
        const int col = i % 4, row = 3 - i / 4;
        const int x0 = r.getWidth() * col / 4, x1 = r.getWidth() * (col + 1) / 4;
        const int y0 = r.getHeight() * row / 4, y1 = r.getHeight() * (row + 1) / 4;
        cells[(size_t) i]->setBounds (r.getX() + x0, r.getY() + y0, x1 - x0, y1 - y0);
    }
}

void PadGrid::refresh()
{
    keyboardBank.setToggleState (proc.bank == bank, juce::dontSendNotification);
    for (auto& c : cells)
        c->repaint();
    repaint();
}

void PadGrid::updateLevels (const std::array<float, kNumPads>& targets)
{
    if (! isShowing())
        return;
    for (auto& c : cells)
    {
        const float target = targets[(size_t) c->index()];
        const float next = target > c->level ? target : c->level * 0.82f;
        if (std::abs (next - c->level) > 0.005f || (target == 0.0f && next < 0.01f && c->level > 0.0f))
        {
            c->level = next < 0.01f ? 0.0f : next;
            c->repaint();
        }
    }
}

//==============================================================================
PadBanks::PadBanks (FlayrChopProcessor& p) : proc (p)
{
    layout.setTitle ("Pad bank layout");
    addAndMakeVisible (layout);
    layout.addItem ("Single", (int) Layout::Single);
    layout.addItem ("2 Banks", (int) Layout::TwoBanks);
    layout.addItem ("2x2", (int) Layout::Grid);
    layout.addItem ("All Banks", (int) Layout::AllBanks);
    layout.setSelectedId ((int) Layout::TwoBanks, juce::dontSendNotification);
    layout.onChange = [this] { chooseLayout(); };
    for (int b = 0; b < kNumBanks; ++b)
    {
        auto& button = bankButtons[(size_t) b];
        addAndMakeVisible (button);
        button.setButtonText (juce::String::charToString ('A' + b));
        button.setTitle ("Show or hide Bank " + button.getButtonText());
        button.onClick = [this, b] { toggleBank (b); };

        auto& grid = grids[(size_t) b];
        grid = std::make_unique<PadGrid> (proc, b);
        grid->headerAction().setButtonText ("Float Bank");
        grid->headerAction().setTitle ("Open Floating Bank " + button.getButtonText());
        grid->headerAction().setTooltip (grid->headerAction().getTitle());
        grid->headerAction().onClick = [this, b] { if (onOpenBank) onOpenBank (b); };
        grid->visibilityAction().setButtonText ("Hide");
        grid->visibilityAction().setTitle ("Hide Bank " + button.getButtonText());
        grid->visibilityAction().onClick = [this, b] { toggleBank (b); };
        grid->onChanged = [this] { if (onChanged) onChanged(); };
        grid->findDropTarget = [this] (auto screen) { return findDropTarget ? findDropTarget (screen) : padAtScreen (screen); };
        grid->onHoverPad = [this] (int pad) { if (onHoverPad) onHoverPad (pad); };
        grid->onDragOut = [this] (const auto& e) { if (onDragOut) onDragOut (e); };
        addChildComponent (*grid);
    }
    lastKeyboardBank = proc.bank;
    chosen.set (0);
    chosen.set (1);
    refresh();
}

void PadBanks::restorePreferences (int layoutId, int visibilityMask)
{
    layout.setSelectedId (juce::jlimit ((int) Layout::Single, (int) Layout::AllBanks, layoutId),
                          juce::dontSendNotification);
    chosen = std::bitset<kNumBanks> ((unsigned long long) visibilityMask);
    if (chosen.none() && layout.getSelectedId() == (int) Layout::Single)
        chosen.set ((size_t) proc.bank);
    refresh();
}

void PadBanks::chooseLayout()
{
    chosen.reset();
    const auto mode = (Layout) layout.getSelectedId();
    if (mode == Layout::Single || mode == Layout::TwoBanks)
    {
        chosen.set ((size_t) proc.bank);
        if (mode == Layout::TwoBanks)
            chosen.set ((size_t) ((proc.bank + 1) % kNumBanks));
    }
    else
        chosen.set();
    changed();
}

void PadBanks::toggleBank (int bank)
{
    if (detached.test ((size_t) bank))
    {
        if (onOpenBank) onOpenBank (bank);
        return;
    }
    if (layout.getSelectedId() == (int) Layout::Single && ! chosen.test ((size_t) bank))
    {
        proc.bank = bank;
        chosen.reset();
        chosen.set ((size_t) bank);
    }
    else
    {
        chosen.flip ((size_t) bank);
        if (chosen.count() > 2 && layout.getSelectedId() == (int) Layout::TwoBanks)
            layout.setSelectedId ((int) Layout::Grid, juce::dontSendNotification);
    }
    changed();
}

void PadBanks::setDetached (int bank, bool floating)
{
    detached.set ((size_t) bank, floating);
    if (! floating)
    {
        if (layout.getSelectedId() == (int) Layout::Single)
            chosen.reset();
        chosen.set ((size_t) bank);
    }
    changed();
}

bool PadBanks::showsBank (int bank) const
{
    return chosen.test ((size_t) bank) && ! detached.test ((size_t) bank);
}

int PadBanks::visibleBankCount() const
{
    return (int) (chosen & ~detached).count();
}

void PadBanks::changed()
{
    refresh();
    if (onChanged) onChanged();
}

void PadBanks::refresh()
{
    if (lastKeyboardBank != proc.bank)
    {
        lastKeyboardBank = proc.bank;
        if (layout.getSelectedId() == (int) Layout::Single)
        {
            chosen.reset();
            chosen.set ((size_t) proc.bank);
        }
    }
    for (int b = 0; b < kNumBanks; ++b)
    {
        auto& button = bankButtons[(size_t) b];
        const bool floating = detached.test ((size_t) b);
        const auto letter = juce::String::charToString ('A' + b);
        button.setButtonText (letter + (floating ? " ^" : ""));
        button.setTitle ((floating ? "Bring floating Bank " : "Show or hide Bank ") + letter);
        button.setTooltip (button.getTitle());
        button.setToggleState (showsBank (b) || floating, juce::dontSendNotification);
        grids[(size_t) b]->setVisible (showsBank (b));
        if (showsBank (b))
            grids[(size_t) b]->refresh();
    }
    resized();
    repaint();
}

void PadBanks::paint (juce::Graphics& g)
{
    if (visibleBankCount() == 0)
    {
        g.setColour (textMid);
        g.setFont (font (textSmall));
        g.drawText ("Use A-D to show a bank or bring its floating window forward.",
                    getLocalBounds().withTrimmedTop (32), juce::Justification::centred);
    }
}

int PadBanks::columnsForWidth (int width, int banks) const
{
    const int maxCols = layout.getSelectedId() == (int) Layout::AllBanks ? kNumBanks : 2;
    return juce::jlimit (1, juce::jmin (banks, maxCols), (width + bankSpacing) / (minBankWidth + bankSpacing));
}

int PadBanks::minimumHeightForWidth (int width) const
{
    const int banks = visibleBankCount();
    if (banks == 0)
        return bankNavigationHeight + 44;
    const int cols = columnsForWidth (width, banks);
    const int rows = (banks + cols - 1) / cols;
    return bankNavigationHeight + rows * minBankHeight + (rows - 1) * bankSpacing;
}

void PadBanks::resized()
{
    auto area = getLocalBounds();
    auto nav = area.removeFromTop (bankNavigationHeight);
    layout.setBounds (nav.removeFromLeft (112).reduced (2, 2));
    for (auto& button : bankButtons)
        button.setBounds (nav.removeFromLeft (36).reduced (1, 2));

    const int count = visibleBankCount();
    if (count == 0)
        return;

    const int cols = columnsForWidth (area.getWidth(), count);
    const int rows = (count + cols - 1) / cols;
    // Every visible bank shares the whole area; the integer remainder is spread over the first
    // rows / columns so no strip is left unused.
    auto edge = [] (int total, int spacing, int n, int i) {
        const int usable = juce::jmax (0, total - spacing * (n - 1));
        return (usable * i) / n + spacing * i;
    };
    int position = 0;
    for (int b = 0; b < kNumBanks; ++b)
        if (showsBank (b))
        {
            const int col = position % cols, row = position / cols;
            const int x0 = edge (area.getWidth(), bankSpacing, cols, col);
            const int x1 = edge (area.getWidth(), bankSpacing, cols, col + 1) - bankSpacing;
            const int y0 = edge (area.getHeight(), bankSpacing, rows, row);
            const int y1 = edge (area.getHeight(), bankSpacing, rows, row + 1) - bankSpacing;
            grids[(size_t) b]->setBounds (area.getX() + x0, area.getY() + y0, x1 - x0, y1 - y0);
            ++position;
        }
}

int PadBanks::padAtScreen (juce::Point<int> screen) const
{
    for (const auto& grid : grids)
        if (const int pad = grid->padAtScreen (screen); pad >= 0)
            return pad;
    return -1;
}

void PadBanks::setDropTarget (int pad)
{
    for (auto& grid : grids)
        grid->setDropTarget (pad);
}

void PadBanks::updateLevels (const std::array<float, kNumPads>& targets)
{
    for (auto& grid : grids)
        grid->updateLevels (targets);
}
} // namespace ui
