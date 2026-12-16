#include "GlobalPanel.h"

using namespace chop;

namespace ui
{
GlobalPanel::GlobalPanel (FlayrChopProcessor& p) : proc (p)
{
    setupKnob (volume, "VOLUME", "volume");
    setupKnob (pan, "PAN", "pan");
    pan.slider.getProperties().set ("bipolar", true);
    pan.slider.setTextValueSuffix (" %");
    pan.slider.setTooltip ("The whole instrument, left to right. The LFO and random can move it, or with PER NOTE put every hit somewhere else.");
    setupKnob (filter, "FILTER", "filter");
    filter.slider.getProperties().set ("bipolar", true);
    filter.slider.setTooltip ("Left: low-pass. Right: high-pass.");
    volume.slider.setTextValueSuffix (" dB");
    filter.slider.setTextValueSuffix (" %");

    setupKnob (ott, "OTT", "ott");
    ott.slider.setTextValueSuffix (" %");
    ott.slider.setTooltip ("One-knob multiband compression: lifts the quiet parts of the lows and highs, tames only the loudest peaks. 0 % is off.");

    setupKnob (pitch, "PITCH", "keyShift");
    pitch.slider.setTextValueSuffix (" st");
    pitch.slider.setTooltip ("Transpose every pad (the same control as the key target)");
    pitch.slider.getProperties().set ("bipolar", true);

    addAndMakeVisible (monoBtn);
    monoBtn.setClickingTogglesState (true);
    monoBtn.setTooltip ("One pad at a time");
    monoAtt = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (proc.apvts, "mono", monoBtn);

    addAndMakeVisible (keysBtn);
    keysBtn.setClickingTogglesState (true);
    keysBtn.setTooltip ("Play the selected pad across the keyboard (C3 = original). HQ Stretch keeps every note the same length.");
    keysAtt = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (proc.apvts, "keys", keysBtn);

    addAndMakeVisible (followBtn);
    followBtn.setButtonText ("FOLLOW");
    followBtn.setClickingTogglesState (true);
    followBtn.setTooltip ("On: a pad played from your controller or the DAW becomes the selected pad. Off (the default): notes play pads without changing the one you're editing.");
    followBtn.onClick = [this] { proc.followMidiUI = followBtn.getToggleState(); };

    addAndMakeVisible (repitchBtn);
    repitchBtn.setClickingTogglesState (false);
    repitchBtn.setTooltip ("Every slice: STRETCH keeps its length when pitched or sped up, REPITCH changes pitch with speed (tape). Click to switch all slices.");
    repitchBtn.onClick = [this] {
        std::vector<int> all;
        for (int i = 0; i < chop::kNumPads; ++i)
            all.push_back (i);
        proc.toggleSliceRepitch (all);
        refresh();
        if (onChanged) onChanged();
    };

    addAndMakeVisible (quantizeLabel);
    quantizeLabel.setFont (font (11.0f, true));
    quantizeLabel.setColour (juce::Label::textColourId, dim);
    quantizeLabel.setText ("QUANTIZE", juce::dontSendNotification);
    addAndMakeVisible (quantize);
    quantize.addItemList ({ "Off", "1/32", "1/16", "1/8", "1/4", "1/2", "1 Bar" }, 1);
    quantizeAtt = std::make_unique<juce::AudioProcessorValueTreeState::ComboBoxAttachment> (proc.apvts, "quantize", quantize);

    addAndMakeVisible (chopLabel);
    chopLabel.setFont (font (11.0f, true));
    chopLabel.setColour (juce::Label::textColourId, dim);
    chopLabel.setText ("AUTO-CHOP", juce::dontSendNotification);

    addAndMakeVisible (chopMode);
    chopMode.addItemList ({ "Find samples", "Every beat", "Every 2 beats", "Every bar", "Even", "Slicer from playhead",
                            "Random", "Key shift pad" }, 1);
    chopMode.onChange = [this] {
        proc.chopModeUI = juce::jmax (0, chopMode.getSelectedId() - 1);
        const bool slicer = proc.chopModeUI == 5;
        chopSpacing.setVisible (slicer);
        chopCount.setVisible (! slicer && proc.chopModeUI != 7);
        resized();
        if (onChanged) onChanged();
    };

    addChildComponent (chopSpacing);
    for (auto [name, beats] : std::initializer_list<std::pair<const char*, int>> { { "1/16", 1 }, { "1/8", 2 }, { "1/4 (beat)", 4 },
                                                                                   { "1/2 bar", 8 }, { "1 bar", 16 }, { "2 bars", 32 }, { "4 bars", 64 } })
        chopSpacing.addItem (juce::String ("Every ") + name, beats);
    chopSpacing.setSelectedId (4, juce::dontSendNotification);

    addAndMakeVisible (chopCount);
    for (int c : { 4, 8, 16, 32, 64 })
        chopCount.addItem (juce::String (c) + " pads", c);
    chopCount.onChange = [this] { proc.chopCountUI = chopCount.getSelectedId(); };

    addAndMakeVisible (chopBtn);
    chopBtn.setTooltip ("Chop again, starting at the current bank");
    chopBtn.getProperties().set ("primary", true);
    chopBtn.onClick = [this] { if (onRunChop) onRunChop(); };
}

void GlobalPanel::setupKnob (Knob& k, const juce::String& name, const juce::String& paramId)
{
    addAndMakeVisible (k.slider);
    k.slider.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 84, 16);
    addAndMakeVisible (k.label);
    k.label.setText (name, juce::dontSendNotification);
    k.label.setFont (font (11.5f, true));
    k.label.setColour (juce::Label::textColourId, dim);
    k.label.setJustificationType (juce::Justification::centred);
    k.attachment = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (proc.apvts, paramId, k.slider);
}

void GlobalPanel::refresh()
{
    const int mode = juce::jmax (0, proc.chopModeUI);
    chopMode.setSelectedId (mode + 1, juce::dontSendNotification);
    chopCount.setSelectedId (proc.chopCountUI, juce::dontSendNotification);
    const bool slicer = mode == 5;
    chopSpacing.setVisible (slicer);
    chopCount.setVisible (! slicer && mode != 7);
    resized(); // the auto-chop row re-shares its width with the visible combos
    followBtn.setToggleState (proc.followMidiUI, juce::dontSendNotification);
    const bool repitch = proc.allSlicesRepitch();
    repitchBtn.setToggleState (repitch, juce::dontSendNotification);
    repitchBtn.setButtonText (repitch ? "REPITCH" : "STRETCH");
    chopBtn.setEnabled (proc.hasSample());
    chopBtn.setButtonText (proc.hasSample() ? "AUTO-CHOP" : "LOAD A TRACK");
}

void GlobalPanel::resized()
{
    auto r = getLocalBounds().reduced (14, 10);

    // Fixed minimums for every group; whatever is left over is shared by importance (knobs first,
    // then the auto-chop action) up to a sensible cap per group.
    constexpr int rowGap = 8;
    // One row of five knobs: each can be as big as its column allows (the envelopes have their own page).
    const int knobCol = juce::jmin (96, r.getWidth() / 5); // the envelopes' size, near enough
    int knobH = 100, toggleH = 32, quantH = 30, chopLabelH = 16, comboH = 30, chopBtnH = 36;
    const int knobCap = juce::jmax (0, juce::jmin (knobCol - 4 + 32, 104) - knobH); // label 16 + value box 16, so the cap fits its column
    const int minimum = knobH + toggleH + quantH + chopLabelH + comboH + chopBtnH + rowGap * 5;
    int spare = juce::jmax (0, r.getHeight() - minimum);
    auto give = [&spare] (int& value, int share, int cap) {
        const int add = juce::jmin (spare, cap, spare * share / 100 + 1);
        value += juce::jmax (0, add);
        spare -= juce::jmax (0, add);
    };
    give (knobH, 70, knobCap);
    give (chopBtnH, 40, 30);
    give (toggleH, 40, 12);
    give (comboH, 50, 8);
    give (quantH, 50, 8);
    knobH += juce::jmin (spare / 2, juce::jmax (0, knobCap - (knobH - 100))); // leftovers: bigger knobs, up to what the width allows

    {
        auto knobs = r.removeFromTop (knobH).withSizeKeepingCentre (knobCol * 5, knobH);
        for (auto* k : { &volume, &pan, &filter, &ott, &pitch })
        {
            auto c = knobs.removeFromLeft (knobCol).reduced (2, 0);
            k->label.setBounds (c.removeFromTop (16));
            k->slider.setBounds (c);
        }
    }
    r.removeFromTop (rowGap);
    auto row = r.removeFromTop (toggleH);
    const int bw = row.getWidth() / 4;
    monoBtn.setBounds (row.removeFromLeft (bw).reduced (3, 0));
    keysBtn.setBounds (row.removeFromLeft (bw).reduced (3, 0));
    followBtn.setBounds (row.removeFromLeft (bw).reduced (3, 0));
    repitchBtn.setBounds (row.reduced (3, 0));

    r.removeFromTop (rowGap);
    auto q = r.removeFromTop (quantH);
    quantizeLabel.setBounds (q.removeFromLeft (84).withTrimmedLeft (3));
    quantize.setBounds (q.reduced (3, 0));

    r.removeFromTop (rowGap);
    chopLabel.setBounds (r.removeFromTop (chopLabelH).withTrimmedLeft (3));
    // Only the combos that apply to the current mode are on screen, so the row shares its width
    // between them instead of leaving a blank slot.
    auto c1 = r.removeFromTop (comboH);
    constexpr int gapW = 6;
    juce::Component* cells[] = { &chopMode, &chopCount, &chopSpacing };
    int visible = 0;
    for (auto* c : cells)
        visible += c->isVisible() ? 1 : 0;

    const int weightSum = visible >= 3 ? 4 : (visible == 2 ? 2 : 1);
    const int available = c1.getWidth() - gapW * juce::jmax (0, visible - 1);
    auto place = [&] (juce::Component& c, int weight) {
        if (! c.isVisible() || weightSum == 0)
            return;
        c.setBounds (c1.removeFromLeft (available * weight / weightSum).reduced (3, 0));
        c1.removeFromLeft (gapW);
    };
    place (chopMode, visible >= 3 ? 2 : 1);
    place (chopCount, 1);
    place (chopSpacing, 1);

    r.removeFromTop (rowGap);
    chopBtn.setBounds (r.removeFromTop (chopBtnH).reduced (3, 0));
}

void GlobalPanel::paint (juce::Graphics& g)
{
    // The workspace tab already names this section; no second heading inside it.
    juce::ignoreUnused (g);
}
} // namespace ui
