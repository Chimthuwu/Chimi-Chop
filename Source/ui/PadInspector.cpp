#include "PadInspector.h"

using namespace chop;

namespace ui
{
namespace
{
constexpr int mixedId = 100;
constexpr int insetX = 12, insetY = 9;
constexpr int knobRowHeight = 82, actionRowHeight = 26, stemRowHeight = 24;
constexpr int stemCaptionHeight = 12, stemGap = 7, footerHeight = 22;

int knobRows (int) { return 2; } // seven knobs and the FX button: two rows of four
int actionRows (int) { return 1; } // Reverse, Stretch and Favorite always fit one row
int stemColumns (int width) { return width >= 414 ? kMaxStems : 3; }
}

void PadInspector::FxToggle::paintButton (juce::Graphics& g, bool over, bool down)
{
    const auto& theme = proc.theme;
    const bool on = getToggleState();
    const auto bounds = getLocalBounds().toFloat();
    drawBeveledButton (g, bounds, on, over, down, isEnabled(), theme.accent(), theme.panel().brighter (0.07f));

    const float h = bounds.getHeight();
    const auto c = bounds.getCentre();
    if (on)
    {
        // A return arrow: back to the normal pad controls. Drawn in the same white-to-sky tint as the text.
        const float s = juce::jlimit (0.5f, 1.8f, h / 44.0f);
        juce::Path hook;
        hook.startNewSubPath (c.x + 9.0f * s, c.y + 8.0f * s);
        hook.lineTo (c.x + 9.0f * s, c.y - 1.0f * s);
        hook.quadraticTo (c.x + 9.0f * s, c.y - 7.0f * s, c.x + 3.0f * s, c.y - 7.0f * s);
        hook.lineTo (c.x - 6.0f * s, c.y - 7.0f * s);
        g.setGradientFill (juce::ColourGradient (juce::Colours::white, 0.0f, c.y - 12.0f * s, juce::Colour (0xff6fc8ff), 0.0f, c.y + 8.0f * s, false));
        g.strokePath (hook, juce::PathStrokeType (juce::jmax (2.0f, 2.8f * s), juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        juce::Path head;
        head.addTriangle (c.x - 13.0f * s, c.y - 7.0f * s, c.x - 5.0f * s, c.y - 13.0f * s, c.x - 5.0f * s, c.y - 1.0f * s);
        g.fillPath (head);
    }
    else
    {
        drawSkyText (g, getName(), getLocalBounds(), font (juce::jlimit (11.0f, 24.0f, h * 0.36f), true), true, isEnabled());
        if (hasEffects)
        {
            g.setColour (theme.accent());
            g.fillEllipse (bounds.getRight() - 12.0f, bounds.getY() + 7.0f, 5.5f, 5.5f);
        }
    }
}

PadInspector::PadInspector (FlayrChopProcessor& processor, EqEditor& eqEditor) : proc (processor), eq (eqEditor)
{
    addAndMakeVisible (fxBtn);
    addAndMakeVisible (fxCaption);
    fxCaption.setFont (font (9.5f, true));
    fxCaption.setColour (juce::Label::textColourId, dim);
    fxCaption.setJustificationType (juce::Justification::centred);
    fxCaption.setInterceptsMouseClicks (false, false);
    fxBtn.setClickingTogglesState (false);
    fxBtn.setTitle ("Pad FX");
    fxBtn.onClick = [this] { setFxMode (! fxMode); };
    addAndMakeVisible (envBtn);
    addAndMakeVisible (envCaption);
    envCaption.setFont (font (9.5f, true));
    envCaption.setColour (juce::Label::textColourId, dim);
    envCaption.setJustificationType (juce::Justification::centred);
    envCaption.setInterceptsMouseClicks (false, false);
    envBtn.setClickingTogglesState (false);
    envBtn.setTitle ("Pad envelopes");
    envBtn.onClick = [this] { setEnvMode (! envMode); };

    eq.onNodeMoved = [this] (int b, float hz, float db) {
        editFx ([=] (PadFx& f) { f.eqFreq[(size_t) b] = hz; f.eqGain[(size_t) b] = db; }, "Pad EQ");
    };
    eq.onQChanged = [this] (int b, float q) { editFx ([=] (PadFx& f) { f.eqQ[(size_t) b] = q; }, "Pad EQ bandwidth"); };
    eq.onBandReset = [this] (int b) {
        editFx ([=] (PadFx& f) {
            const PadFx d;
            f.eqFreq[(size_t) b] = d.eqFreq[(size_t) b];
            f.eqGain[(size_t) b] = 0.0f;
            f.eqQ[(size_t) b] = d.eqQ[(size_t) b];
        }, "Flatten EQ band");
    };
    eq.onResetAll = [this] {
        editFx ([] (PadFx& f) { const PadFx d; f.eqFreq = d.eqFreq; f.eqGain = d.eqGain; f.eqQ = d.eqQ; }, "Reset EQ");
    };

    setupFxKnob (fxDrive, "DRIVE", 0.0, 1.0, 0.01);
    fxDrive.slider.onValueChange = [this] { editFx ([this] (PadFx& f) { f.drive = (float) fxDrive.slider.getValue(); }, "Pad drive"); };
    setupFxKnob (fxCrush, "CRUSH", 0.0, 1.0, 0.01);
    fxCrush.slider.onValueChange = [this] { editFx ([this] (PadFx& f) { f.crush = (float) fxCrush.slider.getValue(); }, "Pad crush"); };
    setupFxKnob (fxChorus, "CHORUS", 0.0, 1.0, 0.01);
    fxChorus.slider.onValueChange = [this] { editFx ([this] (PadFx& f) { f.chorus = (float) fxChorus.slider.getValue(); }, "Pad chorus"); };
    setupFxKnob (fxDelayMix, "DELAY", 0.0, 1.0, 0.01);
    fxDelayMix.slider.onValueChange = [this] { editFx ([this] (PadFx& f) { f.delayMix = (float) fxDelayMix.slider.getValue(); }, "Pad delay"); };
    setupFxKnob (fxDelayTime, "TIME", PadFx::delayMinMs, PadFx::delayMaxMs, 1.0, " ms");
    fxDelayTime.slider.setSkewFactorFromMidPoint (250.0);
    fxDelayTime.slider.setDoubleClickReturnValue (true, 250.0);
    fxDelayTime.slider.onValueChange = [this] { editFx ([this] (PadFx& f) { f.delayMs = (float) fxDelayTime.slider.getValue(); }, "Pad delay time"); };
    setupFxKnob (fxDelayFeedback, "FEEDBACK", 0.0, 0.9, 0.01);
    fxDelayFeedback.slider.setDoubleClickReturnValue (true, 0.35);
    fxDelayFeedback.slider.onValueChange = [this] { editFx ([this] (PadFx& f) { f.delayFeedback = (float) fxDelayFeedback.slider.getValue(); }, "Pad delay feedback"); };
    setupFxKnob (fxReverbMix, "REVERB", 0.0, 1.0, 0.01);
    fxReverbMix.slider.onValueChange = [this] { editFx ([this] (PadFx& f) { f.reverbMix = (float) fxReverbMix.slider.getValue(); }, "Pad reverb"); };
    setupFxKnob (fxReverbSize, "SIZE", 0.0, 1.0, 0.01);
    fxReverbSize.slider.setDoubleClickReturnValue (true, 0.5);
    fxReverbSize.slider.onValueChange = [this] { editFx ([this] (PadFx& f) { f.reverbSize = (float) fxReverbSize.slider.getValue(); }, "Pad reverb size"); };

    addChildComponent (outCaption);
    outCaption.setText ("OUTPUT", juce::dontSendNotification);
    outCaption.setFont (font (textCaption, true));
    outCaption.setColour (juce::Label::textColourId, dim);
    addChildComponent (padOut);
    padOut.addItem ("Main (1-2)", 1);
    for (int o = 2; o <= kMaxOutputBuses; ++o)
        padOut.addItem ("Out " + juce::String (o) + "  (" + juce::String (2 * o - 1) + "-" + juce::String (2 * o) + ")", o);
    padOut.setTooltip ("Send this pad to its own stereo output so your DAW can mix it on a separate channel. "
                       "Enable the extra outputs in the host first; a pad on a disabled output plays on Main.");
    padOut.onChange = [this] {
        if (updating || padOut.getSelectedId() <= 0)
            return;
        const int o = padOut.getSelectedId() - 1;
        editFx ([o] (PadFx& f) { f.out = o; }, "Pad output");
    };
    addChildComponent (resetFxBtn);
    resetFxBtn.setTooltip ("Switch off every effect on the selected pads (the EQ has its own reset)");
    resetFxBtn.onClick = [this] {
        editFx ([] (PadFx& f) {
            const PadFx d;
            f.drive = d.drive; f.crush = d.crush; f.chorus = d.chorus;
            f.delayMix = d.delayMix; f.delayMs = d.delayMs; f.delayFeedback = d.delayFeedback;
            f.reverbMix = d.reverbMix; f.reverbSize = d.reverbSize;
        }, "Reset effects");
    };

    addAndMakeVisible (title);
    title.setFont (font (textValue, true));
    title.setColour (juce::Label::textColourId, text);
    addAndMakeVisible (info);
    info.setFont (font (textSmall));
    info.setColour (juce::Label::textColourId, dim);

    addAndMakeVisible (clearBtn);
    clearBtn.setTooltip ("Reset every selected pad");
    clearBtn.onClick = [this] { editPad ([] (Pad& p) { p = Pad {}; }, "Reset pads"); };
    addAndMakeVisible (favoriteBtn);
    favoriteBtn.setClickingTogglesState (true);
    favoriteBtn.getProperties().set ("colour", (juce::int64) warn.getARGB());
    favoriteBtn.setTooltip ("Favourites survive auto-chop");
    favoriteBtn.onClick = [this] { editPad ([this] (Pad& p) { p.favorite = favoriteBtn.getToggleState(); }, "Favorite"); };

    addAndMakeVisible (noteBtn);
    noteBtn.setTooltip ("MIDI note: click, then play a note to map this pad to it");
    noteBtn.onClick = [this] {
        if (proc.isMidiLearning())
            proc.cancelMidiLearn();
        else
            proc.startMidiLearn (primaryPad());
        refresh();
    };

    setupKnob (padGain, "LEVEL");
    padGain.slider.setRange (-24.0, 12.0, 0.1);
    padGain.slider.setTextValueSuffix (" dB");
    padGain.slider.setDoubleClickReturnValue (true, 0.0);
    padGain.slider.onValueChange = [this] { editPad ([this] (Pad& p) { p.gainDb = (float) padGain.slider.getValue(); }, "Pad level"); };

    setupKnob (padPan, "PAN");
    padPan.slider.setRange (-1.0, 1.0, 0.01);
    padPan.slider.getProperties().set ("bipolar", true);
    padPan.slider.setDoubleClickReturnValue (true, 0.0);
    padPan.slider.onValueChange = [this] { editPad ([this] (Pad& p) { p.pan = (float) padPan.slider.getValue(); }, "Pad pan"); };

    setupKnob (padFilter, "FILTER");
    padFilter.slider.setRange (-1.0, 1.0, 0.01);
    padFilter.slider.getProperties().set ("bipolar", true);
    padFilter.slider.setTooltip ("Left: low-pass. Right: high-pass.");
    padFilter.slider.setDoubleClickReturnValue (true, 0.0);
    padFilter.slider.onValueChange = [this] { editPad ([this] (Pad& p) { p.filter = (float) padFilter.slider.getValue(); }, "Pad filter"); };

    setupKnob (padKey, "PITCH");
    padKey.slider.setRange (-Pad::maxKeyShift, Pad::maxKeyShift, 1.0);
    padKey.slider.setTextValueSuffix (" st");
    padKey.slider.getProperties().set ("bipolar", true);
    padKey.slider.setTooltip ("Transpose selected slices with Page Up or Page Down. Hold Shift for an octave.");
    padKey.slider.setDoubleClickReturnValue (true, 0.0);
    padKey.slider.onValueChange = [this] { editPad ([this] (Pad& p) { p.keyShift = (float) padKey.slider.getValue(); }, "Pad pitch"); };

    setupKnob (padStretch, "SPEED");
    padStretch.slider.setRange (Pad::minSpeed, Pad::maxSpeed, 0.001);
    padStretch.slider.setSkewFactorFromMidPoint (1.0);
    padStretch.slider.setTextValueSuffix ("x");
    padStretch.slider.setNumDecimalPlacesToDisplay (2);
    padStretch.slider.getProperties().set ("bipolar", true);
    padStretch.slider.setTooltip ("Numpad + doubles slice speed. Numpad - halves it.");
    padStretch.slider.setDoubleClickReturnValue (true, 1.0);
    padStretch.slider.onValueChange = [this] {
        editPad ([this] (Pad& p) { p.stretch = Pad::stretchForSpeed (padStretch.slider.getValue()); }, "Pad speed");
    };

    addAndMakeVisible (playbackCaption);
    playbackCaption.setText ("PLAYBACK", juce::dontSendNotification);
    playbackCaption.setFont (font (textCaption, true));
    playbackCaption.setColour (juce::Label::textColourId, dim);

    addAndMakeVisible (padMode);
    padMode.addItemList ({ "Trigger", "Gate", "Loop" }, 1);
    padMode.addItem ("Mixed", mixedId);
    padMode.setItemEnabled (mixedId, false);
    padMode.onChange = [this] {
        if (updating || padMode.getSelectedId() <= 0 || padMode.getSelectedId() == mixedId)
            return;
        editPad ([this] (Pad& p) { p.mode = (PadMode) (padMode.getSelectedId() - 1); }, "Playback mode");
    };
    addAndMakeVisible (padChoke);
    padChoke.addItem ("No choke", 1);
    for (int c = 1; c <= 8; ++c)
        padChoke.addItem ("Choke " + juce::String (c), c + 1);
    padChoke.addItem ("Mixed", mixedId);
    padChoke.setItemEnabled (mixedId, false);
    padChoke.onChange = [this] {
        if (updating || padChoke.getSelectedId() <= 0 || padChoke.getSelectedId() == mixedId)
            return;
        editPad ([this] (Pad& p) { p.choke = padChoke.getSelectedId() - 1; }, "Choke group");
    };

    addAndMakeVisible (padReverse);
    padReverse.setToggleable (true);
    padReverse.setTooltip ("Reverse slice (R). Applies to all populated pads in the selection.");
    padReverse.setDescription (padReverse.getTooltip());
    padReverse.onClick = [this] {
        if (proc.reverseSlices (proc.getSelection()) && onChanged)
            onChanged();
    };

    addAndMakeVisible (speedMode);
    speedMode.setToggleable (true);
    speedMode.setTitle ("Slice speed mode");
    speedMode.setTooltip ("Toggle Stretch and Repitch (numpad *). Repitch makes pitch follow playback speed.");
    speedMode.setDescription (speedMode.getTooltip());
    speedMode.onClick = [this] {
        if (proc.toggleSliceRepitch (proc.getSelection()) && onChanged)
            onChanged();
    };

    addChildComponent (createSlice);
    createSlice.getProperties().set ("outline", true);
    createSlice.onClick = [this] {
        proc.createSliceAtPlayhead (primaryPad());
        if (onChanged) onChanged();
    };
    addChildComponent (assignRange);
    assignRange.setTooltip ("Shift-drag on the waveform to select a range. Assign it to this pad.");
    assignRange.onClick = [this] { if (onAssignRange) onAssignRange (primaryPad()); };

    for (int i = 0; i < kMaxStems; ++i)
    {
        auto& b = padStems[(size_t) i];
        b.setClickingTogglesState (true);
        b.onClick = [this, i] {
            editPad ([this, i] (Pad& p) {
                if (padStems[(size_t) i].getToggleState()) p.stemMask |= (1u << i);
                else p.stemMask &= ~(1u << i);
            }, "Stem mask");
        };
        addChildComponent (b);
    }
}

void PadInspector::setupKnob (Knob& k, const juce::String& name)
{
    addAndMakeVisible (k.slider);
    k.slider.setTitle (name.toLowerCase());
    k.slider.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 80, 15);
    k.slider.setColour (juce::Slider::textBoxTextColourId, textMid);
    addAndMakeVisible (k.label);
    k.label.setText (name, juce::dontSendNotification);
    k.label.setFont (font (9.5f, true));
    k.label.setColour (juce::Label::textColourId, dim);
    k.label.setJustificationType (juce::Justification::centred);
}

void PadInspector::setupFxKnob (Knob& k, const juce::String& name, double lo, double hi, double step, const juce::String& suffix)
{
    setupKnob (k, name);
    k.slider.setRange (lo, hi, step);
    k.slider.setTextValueSuffix (suffix);
    k.slider.setDoubleClickReturnValue (true, lo);
    if (suffix.isEmpty())
        k.slider.textFromValueFunction = [] (double v) { return juce::String (juce::roundToInt (v * 100.0)) + "%"; };
    k.slider.updateText();
    k.slider.setVisible (false);
    k.label.setVisible (false);
}

void PadInspector::editFx (const std::function<void (PadFx&)>& fn, const juce::String& editName)
{
    editPad ([fn] (Pad& p) { fn (p.fx); p.fx.sanitise(); }, editName);
}

void PadInspector::setEnvMode (bool on)
{
    if (envMode == on)
        return;
    envMode = on;
    if (on)
        fxMode = false;
    fxBtn.setToggleState (fxMode, juce::dontSendNotification);
    refresh();
    resized();
    repaint();
    if (onFxModeChanged)
        onFxModeChanged();
}

void PadInspector::setFxMode (bool on)
{
    if (fxMode == on)
        return;
    fxMode = on;
    if (on)
        envMode = false;
    fxBtn.setToggleState (on, juce::dontSendNotification);
    refresh();
    resized();
    repaint();
    if (onFxModeChanged)
        onFxModeChanged();
}

void PadInspector::setMixed (Knob& k, bool mixed)
{
    if (k.slider.mixed != mixed)
    {
        k.slider.mixed = mixed;
        k.slider.setColour (juce::Slider::textBoxTextColourId, mixed ? warn : textMid);
        k.slider.updateText();
        k.slider.repaint();
    }
    k.label.setColour (juce::Label::textColourId, mixed ? warn : dim);
}

bool PadInspector::valueIsMixed (const std::function<float (const Pad&)>& get) const
{
    const auto sel = proc.getSelection();
    bool first = true;
    float firstValue = 0.0f;
    for (int i : sel)
    {
        const float v = get (proc.getPad (i));
        if (first)
        {
            firstValue = v;
            first = false;
        }
        else if (std::abs (v - firstValue) > 1e-3f)
            return true;
    }
    return false;
}

void PadInspector::editPad (const std::function<void (Pad&)>& fn, const juce::String& editName)
{
    if (updating)
        return;
    // Every selected pad gets the same change, empty pads included: their settings are real pad
    // state (saved with the project), and the selection must mean what it shows. One snapshot is
    // published for the whole gesture, and it is one undo step.
    auto selection = proc.getSelection();
    if (selection.empty())
        selection.push_back (primaryPad());
    proc.updatePads (selection, fn, editName);
    refresh();
    if (onChanged) onChanged();
}

void PadInspector::refresh()
{
    const juce::ScopedValueSetter<bool> guard (updating, true);
    const auto sel = proc.getSelection();
    const int i = primaryPad();
    const auto p = proc.getPad (i);
    const auto& names = proc.getStemNames();

    const bool gainMixed = valueIsMixed ([] (const Pad& q) { return q.gainDb; });
    const bool panMixed = valueIsMixed ([] (const Pad& q) { return q.pan; });
    const bool filterMixed = valueIsMixed ([] (const Pad& q) { return q.filter; });
    const bool keyMixed = valueIsMixed ([] (const Pad& q) { return q.keyShift; });
    const bool stretchMixed = valueIsMixed ([] (const Pad& q) { return q.stretch; });
    const bool modeMixed = valueIsMixed ([] (const Pad& q) { return (float) q.mode; });
    const bool chokeMixed = valueIsMixed ([] (const Pad& q) { return (float) q.choke; });
    bool hasForward = false, hasReversed = false, hasStretch = false, hasRepitch = false;
    multiSamples = false;
    for (const auto pad : sel)
    {
        const auto slice = proc.getPad (pad);
        if (proc.padPlaysMulti (pad))
            multiSamples = true;
        if (slice.hasCue())
        {
            hasForward |= ! slice.reverse;
            hasReversed |= slice.reverse;
            hasStretch |= ! slice.repitch;
            hasRepitch |= slice.repitch;
        }
    }
    const bool reverseMixed = hasForward && hasReversed;
    sliceOnPad = hasForward || hasReversed;
    editingSlices = sliceOnPad || multiSamples;
    const bool favoriteMixed = valueIsMixed ([] (const Pad& q) { return q.favorite ? 1.0f : 0.0f; });

    const bool anyMixed = gainMixed || panMixed || filterMixed || keyMixed
                          || stretchMixed || modeMixed || chokeMixed || reverseMixed || favoriteMixed
                          || (hasStretch && hasRepitch);

    if (sel.size() > 1)
    {
        title.setText (juce::String ((int) sel.size()) + " PADS", juce::dontSendNotification);
        title.setColour (juce::Label::textColourId, anyMixed ? warn : text);
        juce::StringArray banks;
        for (const int pad : sel)
            banks.addIfNotAlreadyThere (juce::String::charToString ('A' + pad / kPadsPerBank));
        auto summary = (banks.size() > 1 ? "Banks " : "Bank ") + banks.joinIntoString (", ");
        summary += anyMixed ? "  /  Mixed values" : "  /  Shared edits";
        info.setText (summary, juce::dontSendNotification);
        info.setColour (juce::Label::textColourId, dim);
    }
    else
    {
        title.setText ("PAD " + padLabel (i), juce::dontSendNotification);
        title.setColour (juce::Label::textColourId, p.hasCue() || multiSamples ? text : dim);
        if (multiSamples)
            info.setText ("Multisampler: its samples on this pad   note " + (proc.getPadNote (i) >= 0 ? noteName (proc.getPadNote (i)) : juce::String ("none")),
                          juce::dontSendNotification);
        else if (p.hasCue())
        {
            const int note = proc.getPadNote (i);
            info.setText (timeString (p.cue) + "   " + juce::String (proc.padEnd (i) - p.cue, 2) + " s   "
                              + padLabel (i) + "   note " + (note >= 0 ? noteName (note) : juce::String ("none")),
                          juce::dontSendNotification);
        }
        else
            info.setText (proc.hasSample() ? "Empty pad" : "Load a sample to create a slice.",
                          juce::dontSendNotification);
        info.setColour (juce::Label::textColourId, p.hasCue() ? dim : dim.withAlpha (0.8f));
    }

    padGain.slider.setValue (p.gainDb, juce::dontSendNotification);
    padPan.slider.setValue (p.pan, juce::dontSendNotification);
    padFilter.slider.setValue (p.filter, juce::dontSendNotification);
    padKey.slider.setValue (p.keyShift, juce::dontSendNotification);
    padStretch.slider.setValue (p.speed(), juce::dontSendNotification);
    setMixed (padGain, gainMixed);
    setMixed (padPan, panMixed);
    setMixed (padFilter, filterMixed);
    setMixed (padKey, keyMixed);
    setMixed (padStretch, stretchMixed);

    padMode.setSelectedId (modeMixed ? mixedId : (int) p.mode + 1, juce::dontSendNotification);
    padChoke.setSelectedId (chokeMixed ? mixedId : p.choke + 1, juce::dontSendNotification);
    padReverse.setToggleState (hasReversed && ! hasForward, juce::dontSendNotification);
    padReverse.setButtonText (hasReversed && ! hasForward ? "Reversed" : "Reverse");
    speedMode.setToggleState (hasRepitch && ! hasStretch, juce::dontSendNotification);
    speedMode.setButtonText (hasRepitch ? (hasStretch ? "Mixed mode" : "Repitch") : "Stretch");
    if (hasStretch && hasRepitch) speedMode.getProperties().set ("mixed", true);
    else speedMode.getProperties().remove ("mixed");
    if (reverseMixed) padReverse.getProperties().set ("mixed", true); else padReverse.getProperties().remove ("mixed");
    favoriteBtn.setToggleState (p.favorite, juce::dontSendNotification);
    if (favoriteMixed) favoriteBtn.getProperties().set ("mixed", true); else favoriteBtn.getProperties().remove ("mixed");
    favoriteBtn.setButtonText (p.favorite ? juce::String::fromUTF8 ("\xe2\x98\x85 FAVORITE")
                                          : juce::String::fromUTF8 ("\xe2\x98\x86 FAVORITE"));

    const int note = proc.getPadNote (i);
    const bool learning = proc.getMidiLearnPad() == i;
    noteBtn.setButtonText (learning ? "PLAY..." : (note >= 0 ? noteName (note) : juce::String ("--")));
    noteBtn.setColour (juce::TextButton::textColourOffId, learning ? warn : textMid);
    noteBtn.setTooltip (learning ? "Waiting for a note... click to cancel"
                                 : "MIDI note: click, then play a note to map this pad to it");
    clearBtn.setEnabled (! sel.empty());

    // FX state of the primary pad (the controls edit every selected pad).
    fxBtn.hasEffects = p.fx.active();
    fxBtn.setTooltip (fxMode ? "Back to the pad controls" : "Open this pad's EQ and effects");
    fxBtn.repaint();
    envBtn.hasEffects = p.ownEnv || p.mods.used();
    envBtn.setToggleState (envMode, juce::dontSendNotification);
    envBtn.setTooltip (envMode ? "Back to the pads" : "This pad's amp, filter and pitch envelopes, LFO and random");
    envBtn.repaint();
    fxDrive.slider.setValue (p.fx.drive, juce::dontSendNotification);
    fxCrush.slider.setValue (p.fx.crush, juce::dontSendNotification);
    fxChorus.slider.setValue (p.fx.chorus, juce::dontSendNotification);
    fxDelayMix.slider.setValue (p.fx.delayMix, juce::dontSendNotification);
    fxDelayTime.slider.setValue (p.fx.delayMs, juce::dontSendNotification);
    fxDelayFeedback.slider.setValue (p.fx.delayFeedback, juce::dontSendNotification);
    fxReverbMix.slider.setValue (p.fx.reverbMix, juce::dontSendNotification);
    fxReverbSize.slider.setValue (p.fx.reverbSize, juce::dontSendNotification);
    padOut.setSelectedId (p.fx.out + 1, juce::dontSendNotification);
    eq.setFx (p.fx, (sel.size() > 1 ? juce::String ((int) sel.size()) + " PADS" : "PAD " + padLabel (i)) + "  EQ");

    const int stemCount = names.size();
    for (int st = 0; st < kMaxStems; ++st)
    {
        auto& b = padStems[(size_t) st];
        const bool visible = st < stemCount && advancedOpen && ! fxMode;
        b.setVisible (visible);
        if (! visible)
            continue;
        const bool stemMixed = valueIsMixed ([st] (const Pad& q) { return (float) ((q.stemMask >> st) & 1u); });
        b.setButtonText (names[st].toUpperCase());
        b.getProperties().set ("colour", (juce::int64) proc.theme.stemColour (names[st], st).getARGB());
        if (stemMixed) b.getProperties().set ("mixed", true); else b.getProperties().remove ("mixed");
        b.setToggleState ((p.stemMask >> st) & 1u, juce::dontSendNotification);
    }

    updateContext();
    repaint();
    if (stemCount != lastStemCount)
    {
        // A new stem set changes the secondary row; do the structural relayout once, not on every
        // pad edit or selection change.
        lastStemCount = stemCount;
        resized();
    }
}

void PadInspector::setAdvancedOpen (bool shouldBeOpen)
{
    advancedOpen = shouldBeOpen;
    refresh();
    resized();
    repaint();
}

int PadInspector::minimumHeightForWidth (int width)
{
    const int stemRows = kMaxStems / stemColumns (width);
    const int header = 2 * insetY + 24 + 16 + 6 + 1 + 6;
    const int playback = 13 + 26 + stemGap + stemCaptionHeight + stemRows * stemRowHeight;
    return header + actionRows (width) * actionRowHeight + 4 + knobRows (width) * knobRowHeight + 5 + playback + footerHeight;
}

void PadInspector::setRangeAvailable (bool available)
{
    rangeAvailable = available;
    assignRange.setEnabled (rangeAvailable);
}

void PadInspector::updateContext()
{
    const bool empty = ! editingSlices;
    // Reverse, stretch and favourite are a slice's: in the multisampler each sample has its own.
    for (auto* c : std::initializer_list<juce::Component*> { &clearBtn, &favoriteBtn, &padReverse, &speedMode })
        c->setVisible (! empty && ! fxMode && (c == &clearBtn || ! multiSamples));
    envBtn.setVisible (! empty && ! fxMode);
    envCaption.setVisible (! empty && ! fxMode);
    envCaption.setText (envMode ? "BACK" : "ENV", juce::dontSendNotification);
    for (auto* k : { &padGain, &padPan, &padFilter, &padKey, &padStretch })
    {
        k->label.setVisible (! empty && ! fxMode);
        k->slider.setVisible (! empty && ! fxMode);
    }
    for (auto* k : { &fxDrive, &fxCrush, &fxChorus, &fxDelayMix, &fxDelayTime, &fxDelayFeedback, &fxReverbMix, &fxReverbSize })
    {
        k->label.setVisible (fxMode);
        k->slider.setVisible (fxMode);
    }
    for (auto* c : std::initializer_list<juce::Component*> { &outCaption, &padOut, &resetFxBtn })
        c->setVisible (fxMode);
    fxCaption.setVisible (fxMode || ! empty);
    fxCaption.setText (fxMode ? "BACK" : "FX / EQ", juce::dontSendNotification);
    createSlice.setVisible (empty && ! fxMode);
    createSlice.setEnabled (proc.hasSample());
    assignRange.setVisible (empty && ! fxMode && proc.hasSample());
    assignRange.setEnabled (rangeAvailable);
    resized();
}

void PadInspector::layoutKnobs (juce::Rectangle<int> area)
{
    const int count = 5;
    const int perRow = 4;
    const int rows = 2;
    const int kw = area.getWidth() / perRow;
    const int kh = area.getHeight() / rows;

    Knob* knobs[] = { &padGain, &padPan, &padFilter, &padKey, &padStretch };
    for (int n = 0; n < count; ++n)
    {
        const int row = n / perRow, col = n % perRow;
        auto c = juce::Rectangle<int> (area.getX() + col * kw, area.getY() + row * kh, kw, kh).reduced (2, 0);
        knobs[n]->label.setBounds (c.removeFromTop (13));
        knobs[n]->slider.setBounds (c);
    }

    // ENV and FX are the last two cells of the second row, as big as a knob.
    placeFxButton (juce::Rectangle<int> (area.getX() + 3 * kw, area.getY() + kh, kw, kh).reduced (2, 0));
    {
        auto cell = juce::Rectangle<int> (area.getX() + 2 * kw, area.getY() + kh, kw, kh).reduced (2, 0);
        envCaption.setBounds (cell.removeFromTop (13));
        cell.removeFromTop (6);
        const int side = juce::jmax (24, juce::jmin (cell.getWidth() - 4, cell.getHeight() - 15 - 2));
        envBtn.setBounds (cell.withSizeKeepingCentre (side, side).withY (cell.getY() + 1));
    }
}

void PadInspector::placeFxButton (juce::Rectangle<int> cell)
{
    fxCaption.setBounds (cell.removeFromTop (13));
    // A little air under the caption, so the button does not sit right against it.
    constexpr int gapBelowCaption = 6;
    cell.removeFromTop (gapBelowCaption);
    const int side = juce::jmax (24, juce::jmin (cell.getWidth() - 4, cell.getHeight() - 15 - 2));
    fxBtn.setBounds (cell.withSizeKeepingCentre (side, side).withY (cell.getY() + 1));
}

void PadInspector::layoutFx (juce::Rectangle<int> area)
{
    // Eight effect knobs and the return button in a 3 x 3 grid (the return arrow sits in the last
    // cell, the corner the FX button was in), then the output routing and the effects reset.
    auto bottom = area.removeFromBottom (30);
    area.removeFromBottom (6);
    const int kw = area.getWidth() / 3;
    const int kh = juce::jlimit (70, 124, area.getHeight() / 3);
    Knob* knobs[] = { &fxDrive, &fxCrush, &fxChorus, &fxDelayMix, &fxDelayTime, &fxDelayFeedback, &fxReverbMix, &fxReverbSize };
    for (int n = 0; n < 8; ++n)
    {
        auto c = juce::Rectangle<int> (area.getX() + (n % 3) * kw, area.getY() + (n / 3) * kh, kw, kh).reduced (2, 2);
        knobs[n]->label.setBounds (c.removeFromTop (14));
        knobs[n]->slider.setBounds (c);
    }
    placeFxButton (juce::Rectangle<int> (area.getX() + 2 * kw, area.getY() + 2 * kh, kw, kh).reduced (2, 2));
    outCaption.setBounds (bottom.removeFromLeft (52));
    resetFxBtn.setBounds (bottom.removeFromRight (82).reduced (0, 2));
    bottom.removeFromRight (6);
    padOut.setBounds (bottom.reduced (0, 2));
}

void PadInspector::resized()
{
    auto r = getLocalBounds().reduced (insetX, insetY);

    auto header = r.removeFromTop (24);
    if (clearBtn.isVisible())
    {
        clearBtn.setBounds (header.removeFromRight (55).reduced (0, 1));
        header.removeFromRight (6);
    }
    title.setBounds (header);
    auto infoRow = r.removeFromTop (16);
    noteBtn.setBounds (infoRow.removeFromRight (62));
    info.setBounds (infoRow);
    r.removeFromTop (6);

    r.removeFromTop (1);
    r.removeFromTop (6);

    if (fxMode)
    {
        for (auto* c : std::initializer_list<juce::Component*> { &playbackCaption, &padMode, &padChoke })
            c->setVisible (false);
        for (auto& b : padStems)
            b.setVisible (false);
        layoutFx (r);
        return;
    }

    if (! editingSlices)
    {
        for (auto* c : std::initializer_list<juce::Component*> { &playbackCaption, &padMode, &padChoke })
            c->setVisible (false);
        for (auto& b : padStems)
            b.setVisible (false);
        auto row = r.removeFromTop (26);
        fxBtn.setBounds (row.removeFromRight (52).reduced (0, 0));
        fxCaption.setBounds ({});
        createSlice.setBounds (row.removeFromLeft (juce::jmin (170, row.getWidth() / 2)).reduced (0, 1));
        assignRange.setBounds (row.removeFromLeft (164).reduced (2, 1));
        return;
    }

    auto actions = r.removeFromTop (actionRowHeight);
    padReverse.setBounds (actions.removeFromLeft (83).reduced (0, 1));
    speedMode.setBounds (actions.removeFromLeft (84).reduced (2, 1));
    favoriteBtn.setBounds (actions.removeFromLeft (juce::jmax (91, juce::jmin (130, actions.getWidth()))).reduced (3, 1));
    r.removeFromTop (4);

    layoutKnobs (r.removeFromTop (knobRows (getWidth()) * knobRowHeight));

    r.removeFromTop (5);
    secondaryArea = r.withTrimmedBottom (footerHeight);

    if (! advancedOpen)
    {
        for (auto* c : std::initializer_list<juce::Component*> { &playbackCaption, &padMode, &padChoke })
            c->setVisible (false);
        for (auto& b : padStems)
            b.setVisible (false);
        return;
    }

    for (auto* c : std::initializer_list<juce::Component*> { &playbackCaption, &padMode, &padChoke })
        c->setVisible (true);

    playbackCaption.setBounds (secondaryArea.removeFromTop (13));
    auto row = secondaryArea.removeFromTop (26);
    padMode.setBounds (row.removeFromLeft (row.getWidth() / 2).reduced (1, 1));
    padChoke.setBounds (row.reduced (1, 1));

    const auto& names = proc.getStemNames();
    if (names.isEmpty())
    {
        // A resize must not resurrect the old stem filters after the processor has removed stems.
        for (auto& b : padStems)
            b.setVisible (false);
        return;
    }

    secondaryArea.removeFromTop (stemGap + stemCaptionHeight);
    const int count = juce::jmin (kMaxStems, names.size());
    const int cols = juce::jmin (count, stemColumns (getWidth()));
    for (int i = 0; i < count; ++i)
    {
        const int x = secondaryArea.getX() + (i % cols) * secondaryArea.getWidth() / cols;
        const int xNext = secondaryArea.getX() + (i % cols + 1) * secondaryArea.getWidth() / cols;
        const int y = secondaryArea.getY() + i / cols * stemRowHeight;
        padStems[(size_t) i].setBounds (juce::Rectangle<int> (x, y, xNext - x, stemRowHeight).reduced (1, 1));
    }
}

void PadInspector::paint (juce::Graphics& g)
{
    // The workspace provides the surface; the inspector only draws its own hairlines.

    // Hairline under the header.
    const int y = 9 + 24 + 16 + 6;
    g.setColour (lineSoft);
    g.drawHorizontalLine (y, 12.0f, (float) getWidth() - 12.0f);

    if (fxMode || ! editingSlices)
        return;

    if (advancedOpen)
    {
        if (! proc.getStemNames().isEmpty() && padStems[0].isVisible())
        {
            g.setFont (font (textCaption, true));
            g.setColour (dim);
            g.drawText ("PLAYS STEMS", padStems[0].getX(), padStems[0].getY() - stemCaptionHeight, 200, stemCaptionHeight,
                        juce::Justification::left, false);
        }
    }
    else
    {
        const auto p = proc.getPad (primaryPad());
        juce::String summary = p.mode == PadMode::Gate ? "GATE" : p.mode == PadMode::Loop ? "LOOP" : "TRIGGER";
        if (p.reverse) summary << "  /  REVERSE";
        summary << "  /  " << (p.stemMask == 0xffffffffu || proc.numStems() == 0 ? "ALL STEMS" : "SELECTED STEMS");
        g.setColour (dim);
        g.setFont (font (textSmall));
        g.drawText (summary, secondaryArea.getX(), secondaryArea.getY(), secondaryArea.getWidth(), 20,
                    juce::Justification::left, false);
    }

    if (getHeight() >= 240)
    {
        g.setColour (dim.withAlpha (0.65f));
        g.setFont (font (9.5f));
        g.drawText ("Drag any pad into your DAW or Finder to export its slice.",
                    getLocalBounds().removeFromBottom (20).reduced (14, 0), juce::Justification::bottomLeft, false);
    }
}
} // namespace ui
