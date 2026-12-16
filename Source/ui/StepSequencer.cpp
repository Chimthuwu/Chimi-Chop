#include "StepSequencer.h"

#include <algorithm>
#include <cmath>

using namespace chop;

namespace ui
{
namespace
{
constexpr int headerHeight = 26, editorHeight = 26, rowGap = 4;
} // namespace

//==============================================================================
class StepSequencer::DragChip : public juce::Component, public juce::SettableTooltipClient
{
public:
    explicit DragChip (FlayrChopProcessor& p) : proc (p)
    {
        setTitle ("Drag the sequence into your piano roll");
        setTooltip ("Drag this into your DAW's piano roll or a MIDI track: the steps as MIDI notes on the pads' keys");
        setMouseCursor (juce::MouseCursor::DraggingHandCursor);
    }

    std::function<void()> onDrag;

    void paint (juce::Graphics& g) override
    {
        const auto& theme = proc.theme;
        const bool ready = proc.getSequence().used();
        const auto b = getLocalBounds().toFloat().reduced (1.0f);
        g.setColour (theme.panel().brighter (ready && isMouseOver() ? 0.10f : 0.05f));
        g.fillRoundedRectangle (b, 7.0f);
        // A dashed outline reads as "pick this up".
        juce::Path outline;
        outline.addRoundedRectangle (b.reduced (0.5f), 7.0f);
        juce::Path dashed;
        const float dashes[] = { 4.0f, 3.0f };
        juce::PathStrokeType (1.2f).createDashedStroke (dashed, outline, dashes, 2);
        g.setColour (ready ? theme.accent().withAlpha (0.8f) : theme.border());
        g.fillPath (dashed);

        g.setColour (ready ? text : dim);
        g.setFont (font (textBody, true));
        auto r = getLocalBounds().reduced (10, 6);
        g.drawText ("DRAG MIDI", r.removeFromTop (r.getHeight() / 2 + 4), juce::Justification::centredBottom, false);
        g.setColour (dim);
        g.setFont (font (textMeta));
        g.drawText (ready ? "into the piano roll" : "no steps yet", r, juce::Justification::centredTop, false);
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (! dragging && e.getDistanceFromDragStart() > 5 && proc.getSequence().used())
        {
            dragging = true;
            if (onDrag)
                onDrag();
        }
    }
    void mouseUp (const juce::MouseEvent&) override { dragging = false; }
    void mouseEnter (const juce::MouseEvent&) override { repaint(); }
    void mouseExit (const juce::MouseEvent&) override { repaint(); }

private:
    FlayrChopProcessor& proc;
    bool dragging = false;
};

//==============================================================================
StepSequencer::StepSequencer (FlayrChopProcessor& p) : proc (p)
{
    setTitle ("Step sequencer");

    addAndMakeVisible (runBtn);
    runBtn.getProperties().set ("primary", true);
    runBtn.setClickingTogglesState (false);
    runBtn.setTooltip ("Start or stop the row. It follows the host tempo and position when the host is playing.");
    runBtn.onClick = [this] {
        proc.setSequenceRunning (! proc.isSequenceRunning());
        refresh();
        if (onChanged) onChanged();
    };

    addAndMakeVisible (preset);
    preset.setTooltip ("A built-in rhythm to fill the row with, or the row as you have edited it");
    preset.onChange = [this] {
        if (updating)
            return;
        const int n = (int) builtInPatterns().size();
        const int id = preset.getSelectedId();
        if (id >= 1 && id <= n)
            proc.applySequencePreset (id - 1);
        updatePresetBox();
        refreshEditors();
        repaint();
        if (onChanged) onChanged();
    };

    for (auto* l : { &rateLabel, &gateLabel, &stepLabel, &padCaption, &noteCaption, &velCaption, &lenCaption })
    {
        addAndMakeVisible (*l);
        l->setFont (font (textSmall, true));
        l->setColour (juce::Label::textColourId, dim);
    }
    rateLabel.setText ("RATE", juce::dontSendNotification);
    gateLabel.setText ("GATE", juce::dontSendNotification);
    padCaption.setText ("PAD", juce::dontSendNotification);
    noteCaption.setText ("NOTE", juce::dontSendNotification);
    velCaption.setText ("VEL", juce::dontSendNotification);
    lenCaption.setText ("LENGTH", juce::dontSendNotification);
    stepLabel.setFont (font (textSmall, true));
    stepLabel.setColour (juce::Label::textColourId, textMid);

    addAndMakeVisible (rate);
    for (int i = 0; i < (int) patternRates().size(); ++i)
        rate.addItem (patternRates()[(size_t) i].name, i + 1);
    rate.setSelectedId (proc.getSequenceRate() + 1, juce::dontSendNotification);
    rate.setTooltip ("Step length");
    rate.onChange = [this] { proc.setSequenceRate (rate.getSelectedId() - 1); };

    addAndMakeVisible (gate);
    gate.setRange (10.0, 100.0, 1.0);
    gate.setValue (proc.getSequenceGate() * 100.0, juce::dontSendNotification);
    gate.setTextValueSuffix (" %");
    gate.setTextBoxStyle (juce::Slider::TextBoxRight, false, 48, 20);
    gate.setDoubleClickReturnValue (true, 80.0);
    gate.setTooltip ("Default gate: how much of each step a note is held, for steps without their own (drag a step in GATE mode to give it one)");
    gate.onValueChange = [this] {
        proc.setSequenceGate ((float) gate.getValue() / 100.0f);
        refreshGateReadout();
    };

    const char* modeNames[] = { "VELOCITY", "PAD / KEY", "GATE", "CHANCE" };
    const char* modeTips[] = { "Drag up and down on a step to change its velocity",
                               "Drag up and down on a step to scrub through its pads and mapped keys",
                               "Drag up and down on a step to change how long it is held (its gate)",
                               "Drag up and down on a step to change how likely it is to play each time round: 100 % always, 50 % one time in two" };
    for (int i = 0; i < (int) modeBtns.size(); ++i)
    {
        auto& b = modeBtns[(size_t) i];
        addAndMakeVisible (b);
        b.setButtonText (modeNames[i]);
        b.setRadioGroupId (7);
        b.setClickingTogglesState (true);
        b.setTooltip (modeTips[i]);
        b.onClick = [this, i] {
            dragMode = (DragMode) i;
            repaint();
        };
    }
    modeBtns[0].setToggleState (true, juce::dontSendNotification);

    addAndMakeVisible (padBox);
    padBox.setTooltip ("Which pad this step plays, or NOTE for a MIDI note (the multisampler's key)");
    padBox.onChange = [this] {
        if (updating)
            return;
        editSelected ([this] (Step& st) {
            const int id = padBox.getSelectedId();
            if (id <= 1)
            {
                st.pad = -1;
                if (st.note < 0)
                    st.note = 60;
            }
            else
                st.pad = (int8_t) (id - 2);
            if (st.velocity == 0)
                st.velocity = 100;
        });
    };

    addAndMakeVisible (noteBox);
    noteBox.setTooltip ("The note this step plays when it plays no pad");
    for (int n = 0; n < 128; ++n)
        noteBox.addItem (noteName (n), n + 1);
    noteBox.onChange = [this] {
        if (updating)
            return;
        editSelected ([this] (Step& st) {
            st.pad = -1;
            st.note = (int8_t) juce::jlimit (0, 127, noteBox.getSelectedId() - 1);
            if (st.velocity == 0)
                st.velocity = 100;
        });
    };

    addAndMakeVisible (velocity);
    velocity.setRange (1.0, 127.0, 1.0);
    velocity.setValue (100.0, juce::dontSendNotification);
    velocity.setTextBoxStyle (juce::Slider::TextBoxRight, false, 40, 20);
    velocity.setDoubleClickReturnValue (true, 100.0);
    velocity.setTooltip ("How loud this step is");
    velocity.onValueChange = [this] {
        if (updating)
            return;
        editSelected ([this] (Step& st) { st.velocity = (uint8_t) juce::jlimit (1, 127, (int) velocity.getValue()); });
    };

    addAndMakeVisible (lengthBox);
    for (int i = 1; i <= Step::maxLength; ++i)
        lengthBox.addItem (i == 1 ? "1 step" : juce::String (i) + " steps", i);
    lengthBox.setTooltip ("How many steps this one is held for");
    lengthBox.onChange = [this] {
        if (updating)
            return;
        editSelected ([this] (Step& st) {
            st.length = (uint8_t) juce::jlimit (1, Step::maxLength, lengthBox.getSelectedId());
            if (st.velocity == 0)
                st.velocity = 100;
        });
    };

    chip = std::make_unique<DragChip> (proc);
    chip->onDrag = [this] { if (onDragOut) onDragOut(); };
    addAndMakeVisible (*chip);

    refresh();
}

StepSequencer::~StepSequencer() = default;

void StepSequencer::refresh()
{
    proc.refreshSequencePads();
    const bool running = proc.isSequenceRunning();
    runBtn.setToggleState (running, juce::dontSendNotification);
    runBtn.setButtonText (running ? "STOP" : "START");
    rate.setSelectedId (proc.getSequenceRate() + 1, juce::dontSendNotification);
    gate.setValue (proc.getSequenceGate() * 100.0, juce::dontSendNotification);
    updatePresetBox();
    refreshEditors();
    chip->repaint();
    repaint();
}

void StepSequencer::updatePresetBox()
{
    const int n = (int) builtInPatterns().size();
    if (preset.getNumItems() != n + 1)
    {
        preset.clear (juce::dontSendNotification);
        for (int i = 0; i < n; ++i)
            preset.addItem (builtInPatterns()[(size_t) i].name, i + 1);
        preset.addItem ("CUSTOM", n + 1);
    }
    const int p = proc.getSequencePreset();
    preset.setSelectedId (p >= 0 && p < n ? p + 1 : n + 1, juce::dontSendNotification);
}

void StepSequencer::refreshGateReadout()
{
    const auto st = proc.getStep (selected);
    const int gatePct = st.gate >= 0 ? (int) st.gate : (int) std::lround (proc.getSequenceGate() * 100.0f);
    const juce::String marked = st.gate >= 0 ? juce::String() : "*";
    stepLabel.setText (narrowLayout ? "STEP " + juce::String (selected + 1) + " · " + juce::String (gatePct) + "%" + marked
                                    : "STEP " + juce::String (selected + 1) + " · GATE " + juce::String (gatePct) + "%" + marked,
                       juce::dontSendNotification);
    stepLabel.setTooltip (st.gate >= 0 ? "This step's own gate"
                                       : "Gate follows the global GATE slider (*). Drag this step in GATE mode to give it its own.");
}

void StepSequencer::refreshEditors()
{
    const auto st = proc.getStep (selected);
    const juce::ScopedValueSetter<bool> guard (updating, true);
    refreshGateReadout();
    rebuildPadCombo();
    noteBox.setSelectedId (juce::jlimit (0, 127, st.pad >= 0 ? proc.getPadNote (st.pad) : (int) st.note) + 1,
                           juce::dontSendNotification);
    noteBox.setEnabled (st.pad < 0);
    velocity.setValue (st.velocity > 0 ? st.velocity : 100, juce::dontSendNotification);
    velocity.setEnabled (st.plays());
    lengthBox.setSelectedId (juce::jlimit (1, Step::maxLength, (int) st.length), juce::dontSendNotification);
    lengthBox.setEnabled (st.plays());
}

void StepSequencer::rebuildPadCombo()
{
    const auto st = proc.getStep (selected);
    padBox.clear (juce::dontSendNotification);
    padBox.addItem ("NOTE", 1);
    for (int p = 0; p < kNumPads; ++p)
        if (proc.getPad (p).hasCue() || p == st.pad)
            padBox.addItem (padLabel (p), p + 2);
    padBox.setSelectedId (st.pad >= 0 ? st.pad + 2 : 1, juce::dontSendNotification);
}

void StepSequencer::select (int index)
{
    selected = juce::jlimit (0, Sequence::numSteps - 1, index);
    refreshEditors();
    repaint();
}

void StepSequencer::edit (const Step& st)
{
    proc.setStep (selected, st);
    updatePresetBox();
    refreshEditors();
    repaint();
    if (onChanged) onChanged();
}

void StepSequencer::editSelected (std::function<void (Step&)> change)
{
    auto st = proc.getStep (selected);
    change (st);
    edit (st);
}

int StepSequencer::cellAt (juce::Point<int> p) const
{
    for (int i = 0; i < Sequence::numSteps; ++i)
        if (cells[(size_t) i].contains (p))
            return i;
    return -1;
}

void StepSequencer::buildDragTargets()
{
    dragTargets.clear();
    for (int p = 0; p < kNumPads; ++p)
        if (proc.getPad (p).hasCue())
            dragTargets.push_back ({ p, -1 });
    for (const auto& z : proc.getMultisampler().getModel().zones)
    {
        if (z.chop >= 0)
            continue; // a chop zone is its pad, already listed above
        const std::pair<int, int> t { -1, (int) z.root };
        if (std::find (dragTargets.begin(), dragTargets.end(), t) == dragTargets.end())
            dragTargets.push_back (t);
    }
    if (dragTargets.empty())
        dragTargets.push_back ({ -1, 60 });
}

void StepSequencer::mouseDown (const juce::MouseEvent& e)
{
    const int i = cellAt (e.getPosition());
    if (i < 0)
        return;
    select (i);
    pressed = i;
    auto st = proc.getStep (i);
    wasPlaying = st.plays();

    if (dragMode == DragMode::Gate)
        return; // a gate drag only sets the gate: it never starts or removes a step

    if (dragMode == DragMode::PadKey)
        buildDragTargets();

    if (! wasPlaying)
    {
        // A rest starts playing what the editors show: the selected pad, the first pad with a cue,
        // or C3 for the multisampler.
        if (st.pad < 0 && st.note < 0)
        {
            if (juce::isPositiveAndBelow (proc.selectedPad, kNumPads) && proc.getPad (proc.selectedPad).hasCue())
                st.pad = (int8_t) proc.selectedPad;
            else
            {
                const auto pads = proc.getSequencePads();
                st.pad = pads.empty() ? -1 : (int8_t) pads.front();
                if (st.pad < 0)
                    st.note = 60;
            }
        }
        st.velocity = 100;
        st.length = (uint8_t) juce::jlimit (1, Step::maxLength, (int) st.length);
        edit (st);
    }

    if (dragMode == DragMode::PadKey)
    {
        const auto now = proc.getStep (i);
        const std::pair<int, int> wanted { now.pad >= 0 ? (int) now.pad : -1, now.pad >= 0 ? -1 : (int) now.note };
        const auto found = std::find (dragTargets.begin(), dragTargets.end(), wanted);
        dragStartIndex = found != dragTargets.end() ? (int) (found - dragTargets.begin()) : 0;
    }
}

void StepSequencer::mouseDrag (const juce::MouseEvent& e)
{
    if (pressed < 0 || e.getDistanceFromDragStart() < 2)
        return;
    const auto cell = cells[(size_t) pressed];
    if (cell.getHeight() <= 0)
        return;

    if (dragMode == DragMode::Chance)
    {
        // Only the chance moves; a rest stays a rest.
        const float fraction = juce::jlimit (0.0f, 1.0f, 1.0f - (float) (e.position.y - cell.getY()) / (float) cell.getHeight());
        editSelected ([fraction] (Step& st) { st.chance = (uint8_t) juce::jlimit (0, 100, (int) std::lround (100.0 * fraction)); });
        return;
    }

    if (dragMode == DragMode::Gate)
    {
        // Only the gate moves: velocity, target and length are untouched, rests stay rests.
        const float fraction = juce::jlimit (0.0f, 1.0f, 1.0f - (float) (e.position.y - cell.getY()) / (float) cell.getHeight());
        editSelected ([fraction] (Step& st) { st.gate = (int8_t) juce::jlimit (0, 100, (int) std::lround (100.0 * fraction)); });
        return;
    }

    if (dragMode == DragMode::PadKey)
    {
        if (dragTargets.empty())
            buildDragTargets();
        const int offset = (int) std::lround (-(double) e.getDistanceFromDragStartY() / 10.0);
        const int index = juce::jlimit (0, (int) dragTargets.size() - 1, dragStartIndex + offset);
        const auto target = dragTargets[(size_t) index];
        auto st = proc.getStep (pressed);
        const bool same = st.pad == target.first && (target.first >= 0 || st.note == target.second);
        if (same && st.plays())
            return;
        st.pad = (int8_t) target.first;
        st.note = (int8_t) target.second;
        if (! st.plays())
        {
            st.velocity = 100;
            st.length = (uint8_t) juce::jlimit (1, Step::maxLength, (int) st.length);
        }
        edit (st);
        return;
    }

    auto st = proc.getStep (pressed);
    if (! st.plays())
    {
        st.velocity = 100;
        if (st.pad < 0 && st.note < 0)
            st.note = 60;
    }
    const float fraction = 1.0f - (float) (e.position.y - cell.getY()) / (float) cell.getHeight();
    st.velocity = (uint8_t) juce::jlimit (1, 127, (int) std::lround (127.0 * fraction));
    edit (st);
}

void StepSequencer::mouseUp (const juce::MouseEvent& e)
{
    if (pressed >= 0 && dragMode != DragMode::Gate && dragMode != DragMode::Chance && ! e.mouseWasDraggedSinceMouseDown() && wasPlaying)
    {
        auto st = proc.getStep (pressed);
        st.velocity = 0;
        edit (st);
    }
    pressed = -1;
}

void StepSequencer::tick()
{
    const int step = proc.isSequenceRunning() ? proc.getSequenceStep() : -1;
    if (step != lastStep)
    {
        lastStep = step;
        repaint (stepArea);
    }
}

void StepSequencer::resized()
{
    auto r = getLocalBounds().reduced (10, 6);

    // At the narrowest window the GLOBAL column is only ~560 px: give the preset and the step
    // editors room by taking it from the gate slider, the drag chip and the wide editors.
    const bool narrow = r.getWidth() < 620;

    auto head = r.removeFromTop (headerHeight);
    runBtn.setBounds (head.removeFromLeft (72).reduced (0, 1));
    head.removeFromLeft (8);
    chip->setBounds (head.removeFromRight (narrow ? 88 : 116).reduced (0, 1));
    head.removeFromRight (narrow ? 6 : 10);
    gate.setBounds (head.removeFromRight (narrow ? 100 : 132));
    gateLabel.setBounds (head.removeFromRight (36));
    head.removeFromRight (6);
    rate.setBounds (head.removeFromRight (narrow ? 70 : 82));
    rateLabel.setBounds (head.removeFromRight (36));
    head.removeFromRight (6);
    preset.setBounds (head);

    narrowLayout = narrow;
    r.removeFromTop (rowGap);
    auto modes = r.removeFromTop (20);
    for (auto& b : modeBtns)
    {
        b.setBounds (modes.removeFromLeft (narrow ? 76 : 88).reduced (0, 1));
        modes.removeFromLeft (4);
    }

    r.removeFromTop (rowGap);
    auto row = r.removeFromBottom (editorHeight);
    const int gapW = narrow ? 4 : 6;
    stepLabel.setBounds (row.removeFromLeft (narrow ? 84 : 104));
    padCaption.setBounds (row.removeFromLeft (28));
    padBox.setBounds (row.removeFromLeft (narrow ? 72 : 88).reduced (0, 2));
    row.removeFromLeft (gapW);
    noteCaption.setBounds (row.removeFromLeft (36));
    noteBox.setBounds (row.removeFromLeft (narrow ? 72 : 88).reduced (0, 2));
    row.removeFromLeft (gapW);
    velCaption.setBounds (row.removeFromLeft (28));
    velocity.setBounds (row.removeFromLeft (narrow ? 80 : 100).reduced (0, 2));
    row.removeFromLeft (gapW);
    lenCaption.setBounds (row.removeFromLeft (44));
    lengthBox.setBounds (row.removeFromLeft (narrow ? 72 : 80).reduced (0, 2));
    refreshGateReadout();

    r.removeFromBottom (rowGap);
    stepArea = r;

    // Sixteen cells, sharing the width and separated by a hairline: steps 1, 5, 9 and 13 heavier.
    const float w = (float) stepArea.getWidth() / (float) Sequence::numSteps;
    for (int i = 0; i < Sequence::numSteps; ++i)
        cells[(size_t) i] = juce::Rectangle<int> (stepArea.getX() + (int) std::floor (w * i), stepArea.getY(),
                                                  (int) std::floor (w * (i + 1)) - (int) std::floor (w * i), stepArea.getHeight())
                                .reduced (1, 0);
}

void StepSequencer::paint (juce::Graphics& g)
{
    drawPanel (g, getLocalBounds(), cardRadius, false, &proc.theme);
    const auto& theme = proc.theme;
    const int active = proc.isSequenceRunning() ? proc.getSequenceStep() : -1;
    const float globalGate = proc.getSequenceGate();
    const auto velColour = theme.accent(), gateColour = theme.stepGate(), noteColour = theme.stepNote();

    // Pitch of every playing step (a pad's own note, or the step's note), so the pink dashes span the
    // row's lowest to highest note like a piano roll.
    std::array<int, Sequence::numSteps> pitch {};
    int lo = 128, hi = -1;
    for (int s = 0; s < Sequence::numSteps; ++s)
    {
        const auto st = proc.getStep (s);
        pitch[(size_t) s] = st.pad >= 0 ? proc.getPadNote (st.pad) : (int) st.note;
        if (st.plays())
        {
            lo = juce::jmin (lo, pitch[(size_t) s]);
            hi = juce::jmax (hi, pitch[(size_t) s]);
        }
    }

    // All three lanes show at once; the one the current drag mode edits is drawn brightest.
    const bool velFocus = dragMode == DragMode::Velocity, keyFocus = dragMode == DragMode::PadKey,
               gateFocus = dragMode == DragMode::Gate;

    for (int s = 0; s < Sequence::numSteps; ++s)
    {
        const auto st = proc.getStep (s);
        const bool plays = st.plays();
        const auto b = cells[(size_t) s].toFloat().reduced (1.0f, 1.0f);
        if (b.isEmpty())
            continue;

        g.setColour (plays ? (s == active ? velColour.withAlpha (0.16f) : surfaceSunken.brighter (0.06f)) : surfaceSunken);
        g.fillRoundedRectangle (b, 4.0f);

        const auto body = b.reduced (2.0f);
        const float gateH = juce::jlimit (3.0f, 6.0f, body.getHeight() * 0.07f);
        auto lanes = body.withTrimmedBottom (gateH + 2.0f);
        // Rows from the top: the step number, the name, then the pitch lane down to the gate bar.
        const auto inner = b.reduced (4.0f, 2.0f);
        const auto numberRow = inner.withHeight (10.0f);
        const auto nameRow = inner.withTrimmedTop (numberRow.getHeight()).withHeight (13.0f);
        const float nameBottom = nameRow.getBottom();

        if (plays)
        {
            // Velocity: a fill rising from the bottom.
            const float vh = lanes.getHeight() * (0.15f + 0.85f * (float) st.velocity / 127.0f);
            const float va = s == active ? 0.55f : (velFocus ? 0.34f : 0.2f);
            g.setColour (velColour.withAlpha (va));
            g.fillRoundedRectangle (lanes.withTop (lanes.getBottom() - vh), 3.0f);

            // Gate: a bar along the bottom, as long as the note is held. Following the global gate
            // draws it a little softer than a step's own.
            const auto track = body.withTop (body.getBottom() - gateH);
            g.setColour (theme.borderSoft());
            g.fillRoundedRectangle (track, gateH * 0.5f);
            const float gf = juce::jlimit (0.0f, 1.0f, st.gateFraction (globalGate));
            const float ga = (gateFocus ? 1.0f : 0.8f) * (st.gate >= 0 ? 1.0f : 0.7f);
            g.setColour (gateColour.withAlpha (ga));
            g.fillRoundedRectangle (track.withWidth (juce::jmax (gateH, track.getWidth() * gf)), gateH * 0.5f);

            // Pad / key: a pink dash at the step's pitch within the row's range, below the name.
            const auto band = lanes.withTrimmedTop (nameBottom - lanes.getY()).reduced (0.0f, 2.0f);
            const float t = hi > lo ? (float) (pitch[(size_t) s] - lo) / (float) (hi - lo) : 0.5f;
            const float y = band.getBottom() - t * band.getHeight();
            const float dashH = keyFocus ? 4.0f : 3.0f;
            g.setColour (noteColour.withAlpha (keyFocus ? 1.0f : 0.85f));
            g.fillRoundedRectangle (juce::Rectangle<float> (band.getX() + 2.0f, y - dashH * 0.5f, band.getWidth() - 4.0f, dashH),
                                    dashH * 0.5f);
        }

        g.setColour (s == selected ? theme.accent() : (s % 4 == 0 ? theme.border() : theme.borderSoft()));
        g.drawRoundedRectangle (b.reduced (0.5f), 4.0f, s == selected ? 2.0f : 1.0f);

        const auto microFont = font (textMicro - 0.5f, true);
        g.setFont (microFont);
        // A step that may not play says how likely it is, in the corner (brighter while CHANCE is the
        // mode). Where the cell is too narrow for both, the chance wins over the step number.
        const bool showChance = plays && (st.chance < 100 || dragMode == DragMode::Chance);
        const juce::String chanceText = juce::String ((int) st.chance) + "%", numberText (s + 1);
        const bool roomForBoth = juce::GlyphArrangement::getStringWidth (microFont, chanceText)
                                     + juce::GlyphArrangement::getStringWidth (microFont, numberText) + 3.0f
                                 <= numberRow.getWidth();
        if (! showChance || roomForBoth)
        {
            g.setColour (dim.withAlpha (0.75f));
            g.drawText (numberText, numberRow, juce::Justification::topLeft, false);
        }
        if (showChance)
        {
            g.setColour (warn.withAlpha (dragMode == DragMode::Chance ? 1.0f : 0.85f));
            g.drawText (chanceText, numberRow, roomForBoth ? juce::Justification::topRight : juce::Justification::centredTop, false);
        }

        g.setFont (font (plays ? 11.0f : 9.5f, plays));
        const juce::String name = st.pad >= 0 ? padLabel (st.pad) : noteName (juce::jlimit (0, 127, (int) st.note));
        const auto label = plays ? name : juce::String ("+");
        const auto labelArea = plays ? nameRow : inner;
        if (plays) // a dark halo keeps the name readable over the velocity fill
        {
            g.setColour (bgDeep.withAlpha (0.7f));
            g.drawText (label, labelArea.translated (1.0f, 1.0f), juce::Justification::centred, true);
        }
        g.setColour (plays ? text : dim);
        g.drawText (label, labelArea, juce::Justification::centred, true);
    }
}

void StepSequencer::paintOverChildren (juce::Graphics& g)
{
    // Each drag-mode button carries its lane's colour, so the buttons double as the legend.
    const juce::Colour colours[] = { proc.theme.accent(), proc.theme.stepNote(), proc.theme.stepGate(), warn };
    for (size_t i = 0; i < modeBtns.size(); ++i)
    {
        const auto r = modeBtns[i].getBounds().toFloat();
        if (r.isEmpty() || ! modeBtns[i].isVisible())
            continue;
        g.setColour (colours[i].withAlpha (modeBtns[i].getToggleState() ? 1.0f : 0.55f));
        g.fillRoundedRectangle (r.getX() + 8.0f, r.getBottom() - 4.0f, r.getWidth() - 16.0f, 2.0f, 1.0f);
    }
}
} // namespace ui
