#include "Envelopes.h"
#include "StepSequencer.h"

namespace ui
{
namespace
{
constexpr std::array<const char*, Envelopes::numIds> ids {
    "msAttack", "msDecay", "msSustain", "msRelease", "msVelocity",
    "msCutoff", "msResonance", "msFilterEnv", "msFilterAttack", "msFilterDecay", "msFilterSustain", "msFilterRelease",
    "msPitchEnv", "msPitchAttack", "msPitchDecay", "msPitchSustain", "msPitchRelease", "msBend",
    "msHighPass",
};
} // namespace

const char* Envelopes::paramId (int id) { return ids[(size_t) id]; }

float Envelopes::valueOf (const chop::ms::Shape& s, int id)
{
    switch (id)
    {
        case Attack: return s.amp.attackMs;
        case Decay: return s.amp.decayMs;
        case Sustain: return s.amp.sustain * 100.0f;
        case Release: return s.amp.releaseMs;
        case Cutoff: return s.cutoff;
        case Resonance: return s.resonance * 100.0f;
        case FilterAmount: return s.filterSemis;
        case FilterAttack: return s.filter.attackMs;
        case FilterDecay: return s.filter.decayMs;
        case FilterSustain: return s.filter.sustain * 100.0f;
        case FilterRelease: return s.filter.releaseMs;
        case PitchAmount: return s.pitchSemis;
        case PitchAttack: return s.pitch.attackMs;
        case PitchDecay: return s.pitch.decayMs;
        case PitchSustain: return s.pitch.sustain * 100.0f;
        case PitchRelease: return s.pitch.releaseMs;
        case HighPass: return s.highPass ? 1.0f : 0.0f;
        default: return 0.0f;
    }
}

void Envelopes::setValue (chop::ms::Shape& s, int id, float v)
{
    switch (id)
    {
        case Attack: s.amp.attackMs = v; break;
        case Decay: s.amp.decayMs = v; break;
        case Sustain: s.amp.sustain = v / 100.0f; break;
        case Release: s.amp.releaseMs = v; break;
        case Cutoff: s.cutoff = v; break;
        case Resonance: s.resonance = v / 100.0f; break;
        case FilterAmount: s.filterSemis = v; break;
        case FilterAttack: s.filter.attackMs = v; break;
        case FilterDecay: s.filter.decayMs = v; break;
        case FilterSustain: s.filter.sustain = v / 100.0f; break;
        case FilterRelease: s.filter.releaseMs = v; break;
        case PitchAmount: s.pitchSemis = v; break;
        case PitchAttack: s.pitch.attackMs = v; break;
        case PitchDecay: s.pitch.decayMs = v; break;
        case PitchSustain: s.pitch.sustain = v / 100.0f; break;
        case PitchRelease: s.pitch.releaseMs = v; break;
        case HighPass: s.highPass = v >= 0.5f; break;
        default: break;
    }
    s = chop::ms::Shape::fromValues (s.values()); // within range
}

//==============================================================================
// An envelope's outline. Its corners can be dragged: attack, decay with sustain, and release.
class Envelopes::Graph : public juce::Component, public juce::SettableTooltipClient
{
public:
    // attack, decay, sustain, release, and the amount or -1
    Graph (Envelopes& e, std::array<int, 5> which) : owner (e), at (which)
    {
        setTooltip ("Drag the corners: attack, then decay and sustain, then release");
    }

    void paint (juce::Graphics& g) override
    {
        const auto& theme = owner.proc.theme;
        const auto r = getLocalBounds().toFloat();
        g.setColour (theme.panelSunken());
        g.fillRoundedRectangle (r, 5.0f);
        const float amount = amountNow();
        const auto c = corners();
        const bool used = amount != 0.0f;
        const auto colour = used && ! owner.binding.following() ? theme.accent() : dim;
        const float base = yOf (0.0f);
        juce::Path line;
        line.startNewSubPath (area().getX(), base);
        line.lineTo (c[0]);
        curve (line, c[0], c[1]);
        line.lineTo (c[2]);
        curve (line, c[2], { c[3].x, base });
        auto fill = line;
        fill.closeSubPath();
        g.setColour (colour.withAlpha (0.15f));
        g.fillPath (fill);
        g.setColour (colour.withAlpha (used ? 1.0f : 0.5f));
        g.strokePath (line, juce::PathStrokeType (1.8f));
        for (int i : { 0, 1, 3 })
        {
            const auto dot = juce::Rectangle<float> (8.0f, 8.0f).withCentre (c[(size_t) i]);
            g.setColour (theme.panelSunken());
            g.fillEllipse (dot);
            g.setColour (i == held ? text : colour);
            g.drawEllipse (dot.reduced (0.5f), 1.6f);
        }
        if (! used)
        {
            g.setColour (textMid);
            g.setFont (font (textSmall));
            g.drawText ("Off: turn up AMOUNT", getLocalBounds().reduced (8, 5), juce::Justification::topRight);
        }
    }

    void mouseMove (const juce::MouseEvent& e) override
    {
        setMouseCursor (cornerAt (e.position) >= 0 ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::NormalCursor);
    }
    void mouseDown (const juce::MouseEvent& e) override
    {
        if (owner.onFocus)
            owner.onFocus();
        held = cornerAt (e.position);
        forHeld ([this] (int id) { owner.binding.gesture (id, true); });
        repaint();
    }
    void mouseDrag (const juce::MouseEvent& e) override
    {
        if (held < 0)
            return;
        const auto c = corners();
        const float part = area().getWidth() * 0.25f;
        const float from = held == 0 ? area().getX() : c[(size_t) held - 1].x;
        owner.setNormalised (at[held == 0 ? 0 : held == 1 ? 1 : 3], juce::jlimit (0.0f, 1.0f, (e.position.x - from) / part));
        if (held == 1)
        {
            const float y = juce::jlimit (0.0f, 1.0f, (area().getBottom() - e.position.y) / area().getHeight());
            owner.setNormalised (at[2], amountNow() < 0.0f ? 1.0f - y : y);
        }
        owner.update();
    }
    void mouseUp (const juce::MouseEvent&) override
    {
        forHeld ([this] (int id) { owner.binding.gesture (id, false); });
        held = -1;
        repaint();
    }

private:
    juce::Rectangle<float> area() const { return getLocalBounds().toFloat().reduced (10.0f, 9.0f); }
    float amountNow() const { return at[4] >= 0 ? owner.binding.get (at[4]) : 1.0f; }
    float yOf (float level) const // a negative amount turns it upside down
    {
        return area().getBottom() - area().getHeight() * (amountNow() < 0.0f ? 1.0f - level : level);
    }
    // The ends of the attack, the decay, the hold and the release. Each takes up to a quarter.
    std::array<juce::Point<float>, 4> corners() const
    {
        const float part = area().getWidth() * 0.25f, sustain = yOf (owner.normalised (at[2]));
        std::array<juce::Point<float>, 4> c;
        c[0] = { area().getX() + part * owner.normalised (at[0]), yOf (1.0f) };
        c[1] = { c[0].x + part * owner.normalised (at[1]), sustain };
        c[2] = { c[1].x + part, sustain };
        c[3] = { c[2].x + part * owner.normalised (at[3]), yOf (0.0f) };
        return c;
    }
    static void curve (juce::Path& p, juce::Point<float> a, juce::Point<float> b)
    {
        for (int i = 1; i <= 16; ++i)
        {
            const float t = (float) i / 16.0f, left = (std::exp (-4.0f * t) - std::exp (-4.0f)) / (1.0f - std::exp (-4.0f));
            p.lineTo (a.x + (b.x - a.x) * t, b.y + (a.y - b.y) * left);
        }
    }
    int cornerAt (juce::Point<float> p) const
    {
        const auto c = corners();
        int best = -1;
        float nearest = 14.0f;
        for (int i : { 1, 0, 3 })
            if (const float d = c[(size_t) i].getDistanceFrom (p); d < nearest)
            {
                nearest = d;
                best = i;
            }
        return best;
    }
    template <typename F>
    void forHeld (F&& f)
    {
        if (held < 0)
            return;
        f (at[held == 0 ? 0 : held == 1 ? 1 : 3]);
        if (held == 1)
            f (at[2]);
    }

    Envelopes& owner;
    std::array<int, 5> at;
    int held = -1;
};

//==============================================================================
Envelopes::Envelopes (FlayrChopProcessor& p, Binding& b, bool instrumentWide) : proc (p), binding (b)
{
    for (int i = 0; i < numIds; ++i)
        if (auto* param = dynamic_cast<juce::RangedAudioParameter*> (proc.apvts.getParameter (ids[(size_t) i])))
            ranges[(size_t) i] = param->getNormalisableRange();

    struct Shaper
    {
        size_t card;
        int id;
        const char *name, *unit, *tip;
    };
    const Shaper shapers[] = {
        { 0, Attack, "ATTACK", " ms", "How long a note takes to reach full level" },
        { 0, Decay, "DECAY", " ms", "How long it then takes to fall to the sustain level" },
        { 0, Sustain, "SUSTAIN", " %", "The level it stays at while the key is held" },
        { 0, Release, "RELEASE", " ms", "How long it takes to fade once the key is let go" },
        { 0, Velocity, "VELOCITY", " %", "How much harder hits are louder: at 0 every hit is as loud" },
        { 1, Cutoff, "CUTOFF", " Hz", "Where the filter starts to cut" },
        { 1, Resonance, "RESO", " %", "Boosts the sound around the cutoff" },
        { 1, FilterAmount, "AMOUNT", " st", "How far the envelope moves the cutoff, up or down" },
        { 1, FilterAttack, "ATTACK", " ms", "How long the cutoff takes to get there" },
        { 1, FilterDecay, "DECAY", " ms", "How long it then takes to fall to the sustain level" },
        { 1, FilterSustain, "SUSTAIN", " %", "How much of the amount stays while the key is held" },
        { 1, FilterRelease, "RELEASE", " ms", "How long it takes to go back once the key is let go" },
        { 2, PitchAmount, "AMOUNT", " st", "How far the envelope moves the pitch, up or down" },
        { 2, PitchAttack, "ATTACK", " ms", "How long the pitch takes to get there: 0 starts there" },
        { 2, PitchDecay, "DECAY", " ms", "How long it then takes to fall to the sustain level" },
        { 2, PitchSustain, "SUSTAIN", " %", "How much of the amount stays while the key is held" },
        { 2, PitchRelease, "RELEASE", " ms", "How long it takes to go back once the key is let go" },
        { 2, Wheel, "WHEEL", " st", "How far the keyboard's pitch wheel bends, up and down" },
    };
    for (const auto& s : shapers)
    {
        if (! instrumentWide && (s.id == Velocity || s.id == Wheel))
            continue;
        knobs[s.card].push_back (std::make_unique<Knob>());
        auto& k = *knobs[s.card].back();
        k.id = s.id;
        const auto& r = ranges[(size_t) s.id];
        k.slider.setNormalisableRange ({ (double) r.start, (double) r.end, (double) r.interval, (double) r.skew });
        if (auto* param = dynamic_cast<juce::RangedAudioParameter*> (proc.apvts.getParameter (ids[(size_t) s.id])))
            k.slider.setDoubleClickReturnValue (true, (double) param->convertFrom0to1 (param->getDefaultValue()));
        k.slider.setTitle (s.name);
        k.slider.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 66, 15);
        k.slider.setTextValueSuffix (s.unit);
        k.slider.setTooltip (s.tip);
        k.unit = s.unit;
        k.bipolar = s.id == FilterAmount || s.id == PitchAmount;
        if (k.bipolar)
            k.slider.getProperties().set ("bipolar", true);
        const int id = s.id;
        k.slider.onValueChange = [this, &k, id] {
            if (! updating)
                binding.set (spreadMode ? id + spreadIds : id, (float) k.slider.getValue());
        };
        k.slider.onDragStart = [this, id] { binding.gesture (spreadMode ? id + spreadIds : id, true); };
        k.slider.onDragEnd = [this, id] { binding.gesture (spreadMode ? id + spreadIds : id, false); };
        addAndMakeVisible (k.slider);
        k.label.setText (s.name, juce::dontSendNotification);
        k.label.setFont (font (textMicro + 0.5f, true));
        k.label.setColour (juce::Label::textColourId, dim);
        k.label.setJustificationType (juce::Justification::centred);
        k.label.setBorderSize ({});
        k.label.setInterceptsMouseClicks (false, false);
        addAndMakeVisible (k.label);
    }
    graphs[0] = std::make_unique<Graph> (*this, std::array<int, 5> { Attack, Decay, Sustain, Release, -1 });
    graphs[1] = std::make_unique<Graph> (*this, std::array<int, 5> { FilterAttack, FilterDecay, FilterSustain, FilterRelease, FilterAmount });
    graphs[2] = std::make_unique<Graph> (*this, std::array<int, 5> { PitchAttack, PitchDecay, PitchSustain, PitchRelease, PitchAmount });
    const char* names[] = { "AMP", "FILTER", "PITCH" };
    for (size_t i = 0; i < graphs.size(); ++i)
    {
        addAndMakeVisible (*graphs[i]);
        titles[i].setFont (font (textBody + 1.0f, true));
        titles[i].setColour (juce::Label::textColourId, text);
        titles[i].setText (names[i], juce::dontSendNotification);
        titles[i].setInterceptsMouseClicks (false, false);
        addAndMakeVisible (titles[i]);
    }
    addAndMakeVisible (filterType);
    filterType.setClickingTogglesState (true);
    filterType.setTooltip ("Low pass takes away the highs, high pass the lows");
    filterType.onClick = [this] {
        if (updating)
            return;
        binding.gesture (HighPass, true);
        binding.set (HighPass, filterType.getToggleState() ? 1.0f : 0.0f);
        binding.gesture (HighPass, false);
        update();
    };
    shown.fill (std::numeric_limits<float>::quiet_NaN());
    update();
    startTimerHz (20);
}

Envelopes::~Envelopes() = default;

float Envelopes::normalised (int id) const { return ranges[(size_t) id].convertTo0to1 (ranges[(size_t) id].snapToLegalValue (binding.get (id))); }

void Envelopes::setNormalised (int id, float v) { binding.set (id, ranges[(size_t) id].convertFrom0to1 (juce::jlimit (0.0f, 1.0f, v))); }

void Envelopes::setSpreadMode (bool on)
{
    if (spreadMode == on)
        return;
    spreadMode = on;
    const juce::ScopedValueSetter<bool> guard (updating, true);
    for (auto& card : knobs)
        for (auto& k : card)
        {
            const bool spreads = k->id != Velocity && k->id != Wheel;
            if (on)
            {
                k->slider.setNormalisableRange ({ 0.0, 100.0, 0.1 });
                k->slider.setTextValueSuffix ({});
                k->slider.getProperties().remove ("bipolar"); // the look and feel asks whether it is there
                k->slider.textFromValueFunction = [] (double v) { return v > 0.0 ? juce::String::fromUTF8 ("\xc2\xb1") + juce::String (juce::roundToInt (v)) + " %" : juce::String ("off"); };
                k->slider.setDoubleClickReturnValue (true, 0.0);
            }
            else
            {
                const auto& r = ranges[(size_t) k->id];
                k->slider.setNormalisableRange ({ (double) r.start, (double) r.end, (double) r.interval, (double) r.skew });
                k->slider.setTextValueSuffix (k->unit);
                if (k->bipolar)
                    k->slider.getProperties().set ("bipolar", true);
                k->slider.textFromValueFunction = nullptr;
                if (auto* param = dynamic_cast<juce::RangedAudioParameter*> (proc.apvts.getParameter (ids[(size_t) k->id])))
                    k->slider.setDoubleClickReturnValue (true, (double) param->convertFrom0to1 (param->getDefaultValue()));
            }
            k->slider.setEnabled (! on || spreads);
            k->slider.updateText();
        }
    shown.fill (std::numeric_limits<float>::quiet_NaN());
    update();
}

void Envelopes::update()
{
    std::array<float, numIds> now {};
    for (int i = 0; i < numIds; ++i)
        now[(size_t) i] = binding.get (i);
    std::array<float, numIds> spread {};
    if (spreadMode)
        for (int i = 0; i < numIds; ++i)
            spread[(size_t) i] = binding.get (i + spreadIds);
    const bool following = binding.following();
    if (now == shown && following == wasFollowing && spread == shownSpread)
        return;
    shown = now;
    shownSpread = spread;
    wasFollowing = following;
    const juce::ScopedValueSetter<bool> guard (updating, true);
    for (auto& card : knobs)
        for (auto& k : card)
        {
            k->slider.setValue (spreadMode ? spread[(size_t) k->id] : now[(size_t) k->id], juce::dontSendNotification);
            k->slider.setAlpha (following ? 0.55f : (spreadMode && (k->id == Velocity || k->id == Wheel)) ? 0.3f : 1.0f);
        }
    const bool high = now[HighPass] >= 0.5f;
    filterType.setToggleState (high, juce::dontSendNotification);
    filterType.setButtonText (high ? "HIGH PASS" : "LOW PASS");
    for (auto& g : graphs)
        g->repaint();
}

void Envelopes::paint (juce::Graphics& g)
{
    for (const auto& card : cards)
        drawPanel (g, card, cardRadius, false, &proc.theme);
}

void Envelopes::resized()
{
    const auto area = getLocalBounds();
    auto placeKnob = [] (Knob& k, juce::Rectangle<int> cell) {
        k.label.setBounds (cell.removeFromTop (12));
        k.slider.setBounds (cell);
    };
    int total = 0;
    for (const auto& k : knobs)
        total += (int) k.size();
    constexpr int knobWidth = 60, spacing = 8;
    const bool wide = area.getWidth() >= total * knobWidth + 2 * 18 + 24;
    auto r = area;
    for (size_t i = 0; i < graphs.size(); ++i)
    {
        const int n = (int) knobs[i].size();
        auto card = wide ? r.removeFromLeft (i + 1 == graphs.size() ? r.getWidth() : (area.getWidth() - 2 * spacing) * n / total)
                         : r.removeFromTop (i + 1 == graphs.size() ? r.getHeight() : (area.getHeight() - 2 * spacing) / 3);
        (wide ? r.removeFromLeft (spacing) : r.removeFromTop (spacing));
        cards[i] = card;
        auto inner = card.reduced (10, 6);
        juce::Rectangle<int> row;
        if (wide)
        {
            row = inner.removeFromBottom (72);
            inner.removeFromBottom (6);
        }
        else
        {
            row = inner.removeFromRight (juce::jmin (n * knobWidth, inner.getWidth() * 70 / 100));
            row = row.withSizeKeepingCentre (row.getWidth(), juce::jmin (72, row.getHeight()));
            inner.removeFromRight (10);
        }
        auto head = inner.removeFromTop (22);
        titles[i].setBounds (head.removeFromLeft (64));
        if (i == 1)
            filterType.setBounds (head.removeFromLeft (92).reduced (0, 1));
        inner.removeFromTop (4);
        graphs[i]->setBounds (inner);
        for (int k = 0; k < n; ++k)
            placeKnob (*knobs[i][(size_t) k], { row.getX() + row.getWidth() * k / n, row.getY(), row.getWidth() / n, row.getHeight() });
    }
}

//==============================================================================
namespace
{
// Its parameter: the envelope number's, or (from spreadIds on) how far notes spread it: "sp" + the name.
juce::String instrumentParam (int id)
{
    if (id >= Envelopes::spreadIds)
        return "sp" + juce::String (Envelopes::paramId (id - Envelopes::spreadIds)).substring (2);
    return Envelopes::paramId (id);
}
} // namespace

float InstrumentEnvelopes::get (int id) const
{
    const auto* v = state.getRawParameterValue (instrumentParam (id));
    return v != nullptr ? v->load() : 0.0f;
}

void InstrumentEnvelopes::set (int id, float value)
{
    if (auto* p = state.getParameter (instrumentParam (id)))
        p->setValueNotifyingHost (p->convertTo0to1 (value));
}

void InstrumentEnvelopes::gesture (int id, bool starting)
{
    if (auto* p = state.getParameter (instrumentParam (id)))
        starting ? p->beginChangeGesture() : p->endChangeGesture();
}

chop::ms::Shape InstrumentEnvelopes::shape() const
{
    chop::ms::Shape s;
    for (int i = 0; i < Envelopes::numIds; ++i)
        Envelopes::setValue (s, i, get (i));
    return s;
}

//==============================================================================
float Modulators::valueOf (const chop::ms::Mods& m, int id)
{
    if (id >= chop::ms::Mods::legacyValues)
    {
        const int o = (id - chop::ms::Mods::legacyValues) / chop::ms::Mods::numStepTargets;
        const int t = (id - chop::ms::Mods::legacyValues) % chop::ms::Mods::numStepTargets;
        return (o == 0 ? m.lfoSteps[(size_t) t] : m.randomSteps[(size_t) t]) * 100.0f;
    }
    const auto& o = id < perOsc ? m.lfo : m.random;
    const int f = id % perOsc;
    switch (f)
    {
        case Wave: return (float) o.wave;
        case Rate: return o.rateHz;
        case Sync: return o.sync ? 1.0f : 0.0f;
        case Division: return (float) o.division;
        case Smooth: return o.smooth * 100.0f;
        default: return o.to[(size_t) (f - To)] * 100.0f;
    }
}

void Modulators::setValue (chop::ms::Mods& m, int id, float v)
{
    if (id >= chop::ms::Mods::legacyValues)
    {
        const int o = (id - chop::ms::Mods::legacyValues) / chop::ms::Mods::numStepTargets;
        const int t = (id - chop::ms::Mods::legacyValues) % chop::ms::Mods::numStepTargets;
        (o == 0 ? m.lfoSteps[(size_t) t] : m.randomSteps[(size_t) t]) = v / 100.0f;
        m = chop::ms::Mods::fromValues (m.values()); // within range
        return;
    }
    auto& o = id < perOsc ? m.lfo : m.random;
    const int f = id % perOsc;
    switch (f)
    {
        case Wave: o.wave = (int) v; break;
        case Rate: o.rateHz = v; break;
        case Sync: o.sync = v >= 0.5f; break;
        case Division: o.division = (int) v; break;
        case Smooth: o.smooth = v / 100.0f; break;
        default: o.to[(size_t) (f - To)] = v / 100.0f; break;
    }
    m = chop::ms::Mods::fromValues (m.values()); // within range
}

Modulators::Modulators (FlayrChopProcessor& p, Binding& b, bool instrumentWide) : proc (p), binding (b), wide (instrumentWide)
{
    const char* waveNames[] = { "SINE", "TRI", "SAW", "SQUARE" };
    const char* targetNames[] = { "VOLUME", "PAN", "CUTOFF", "PITCH", "PLAY START", "SELECT", "GLIDE" };
    const char* targetTips[] = { "Turns the level down and back up: at 100 % all the way to silence",
                                 "Moves it from side to side",
                                 "Moves the filter's cutoff, up to 4 octaves each way (set a cutoff on the FILTER envelope to hear a low pass move)",
                                 "Moves the pitch, up to an octave each way",
                                 "Where each note starts in its sample, read as the note starts",
                                 "Moves the SELECT knob: with the random, a different sample can play on every hit",
                                 "Longer or shorter glides, up to a second" };
    const juce::StringArray divisions { "4 bars", "2 bars", "1 bar", "1/2", "1/4", "1/8", "1/16", "1/32" };
    for (int o = 0; o < 2; ++o)
    {
        auto& c = cards[(size_t) o];
        c.title.setText (o == 0 ? "LFO" : "RANDOM", juce::dontSendNotification);
        c.title.setFont (font (textBody + 1.0f, true));
        c.title.setColour (juce::Label::textColourId, text);
        c.title.setInterceptsMouseClicks (false, false);
        addAndMakeVisible (c.title);
        for (int w = 0; w < chop::ms::numWaves; ++w)
        {
            auto& btn = c.waves[(size_t) w];
            btn.setButtonText (waveNames[w]);
            btn.setClickingTogglesState (false);
            btn.onClick = [this, o, w] {
                binding.gesture (idOf (o, Wave), true);
                binding.set (idOf (o, Wave), (float) w);
                binding.gesture (idOf (o, Wave), false);
                update();
            };
            if (o == 0)
                addAndMakeVisible (btn);
        }
        c.sync.setClickingTogglesState (false);
        c.sync.setTooltip ("Lit: its speed is a note length at the tempo. The instrument's also keeps in step with the host's beat.");
        c.sync.onClick = [this, o] {
            const int id = idOf (o, Sync);
            binding.gesture (id, true);
            binding.set (id, binding.get (id) >= 0.5f ? 0.0f : 1.0f);
            binding.gesture (id, false);
            update();
        };
        addAndMakeVisible (c.sync);
        if (o == 1 && wide)
        {
            perNote.setClickingTogglesState (true);
            perNote.setTooltip ("Lit: every note draws its own value and keeps it, for VOLUME, PAN, CUTOFF and PITCH: each hit somewhere else");
            addAndMakeVisible (perNote);
        }
        c.division.addItemList (divisions, 1);
        c.division.setTooltip ("How long one cycle (or one step of the random) takes");
        c.division.onChange = [this, o] {
            if (updating)
                return;
            const int id = idOf (o, Division);
            binding.gesture (id, true);
            binding.set (id, (float) (cards[(size_t) o].division.getSelectedId() - 1));
            binding.gesture (id, false);
        };
        addChildComponent (c.division);
        addKnob (c, idOf (o, Rate), "RATE", { 0.01, 40.0, 0.01, 0.3 }, " Hz", o == 0 ? "How many times a second it goes round" : "How many new values a second");
        if (o == 1)
            addKnob (c, idOf (o, Smooth), "SMOOTH", { 0.0, 100.0, 0.1 }, " %", "0: it jumps to each new value. Up: it glides there.");
        for (int t = 0; t < (wide ? chop::ms::numModTargets : chop::ms::numPadModTargets); ++t)
        {
            auto& k = addKnob (c, idOf (o, To + t), targetNames[t], { -100.0, 100.0, 0.1 }, " %", targetTips[t]);
            k.slider.getProperties().set ("bipolar", true);
            k.slider.setDoubleClickReturnValue (true, 0.0);
        }
        if (wide) // the step row is the instrument's alone
        {
            const char* stepNames[] = { "PAD", "NOTE", "VELOCITY" };
            const char* stepTips[] = { "Moves which pad each step plays, around the pads with a sample",
                                       "Transposes the steps that play a note, up to an octave each way",
                                       "Makes steps louder or quieter, up to half the range" };
            for (int t = 0; t < chop::ms::Mods::numStepTargets; ++t)
            {
                auto& k = addKnob (c, stepIdOf (o, t), stepNames[t], { -100.0, 100.0, 0.1 }, " %", stepTips[t]);
                k.slider.getProperties().set ("bipolar", true);
                k.slider.setDoubleClickReturnValue (true, 0.0);
            }
        }
    }
    shown.fill (std::numeric_limits<float>::quiet_NaN());
    update();
    startTimerHz (30);
}

Modulators::~Modulators() = default;

void Modulators::timerCallback()
{
    update();
    // The instrument's LFO runs on its own: its scope scrolls with it. A pad's starts again with
    // every note, so its scope shows the shape only.
    if (wide)
        if (const float phase = proc.lfoPhaseUI.load (std::memory_order_relaxed); phase != shownPhase)
        {
            shownPhase = phase;
            repaint (cards[0].scope);
        }
}

void Modulators::paintScope (juce::Graphics& g, const Card& c)
{
    const auto r = c.scope.toFloat();
    if (r.getWidth() < 40.0f || r.getHeight() < 10.0f)
        return;
    const auto& theme = proc.theme;
    g.setColour (theme.panelSunken());
    g.fillRoundedRectangle (r, 4.0f);
    g.setColour (theme.borderSoft());
    g.drawRoundedRectangle (r.reduced (0.5f), 4.0f, 1.0f);

    chop::ms::Osc osc;
    osc.wave = juce::jlimit (0, chop::ms::numWaves - 1, (int) shown[(size_t) idOf (0, Wave)]);
    osc.rateHz = shown[(size_t) idOf (0, Rate)];
    osc.sync = shown[(size_t) idOf (0, Sync)] >= 0.5f;
    osc.division = juce::jlimit (0, (int) chop::ms::kSyncBeats.size() - 1, (int) shown[(size_t) idOf (0, Division)]);
    const double bpm = proc.getHostBpm() > 0.0 ? proc.getHostBpm() : proc.getTargetBpm() > 0.0 ? proc.getTargetBpm() : 120.0;
    const float phase = wide ? shownPhase : -1.0f;
    const bool running = phase >= 0.0f;
    const auto plot = r.reduced (5.0f, 4.0f);
    const float mid = plot.getCentreY(), amp = plot.getHeight() * 0.5f;
    g.setColour (theme.borderSoft());
    g.drawHorizontalLine ((int) mid, plot.getX(), plot.getRight());

    // One second of it, so the rate shows as how many cycles fit (synced: at the tempo). Running,
    // it scrolls so that the right edge is now; stopped, it starts at 0.
    const double cps = osc.cyclesPerSecond (bpm);
    const double cycles = juce::jlimit (0.05, 40.0, std::isfinite (cps) ? cps : 2.0);
    chop::ms::ModRunner at;
    auto valueAt = [&] (float x) {
        const double t = (x - plot.getX()) / plot.getWidth();
        const double p = running ? phase - cycles * (1.0 - t) : cycles * t;
        at.phase = p - std::floor (p);
        return at.value (osc, false);
    };
    juce::Path wave, fill;
    const int steps = juce::jmax (2, (int) plot.getWidth() * 2); // two points a pixel: fast rates stay crisp
    for (int i = 0; i <= steps; ++i)
    {
        const float x = plot.getX() + plot.getWidth() * (float) i / (float) steps;
        const float y = mid - amp * valueAt (x);
        if (i == 0)
        {
            wave.startNewSubPath (x, y);
            fill.startNewSubPath (x, mid);
        }
        wave.lineTo (x, y);
        fill.lineTo (x, y);
    }
    fill.lineTo (plot.getRight(), mid);
    fill.closeSubPath();
    const auto colour = theme.accent().withAlpha (running ? 1.0f : 0.5f);
    g.setColour (colour.withAlpha (running ? 0.14f : 0.07f));
    g.fillPath (fill);
    g.setColour (colour);
    g.strokePath (wave, juce::PathStrokeType (1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    g.setColour (dim.withAlpha (0.8f));
    g.setFont (font (textMicro - 0.5f, true));
    g.drawText ("1 s", r.reduced (5.0f, 2.0f), juce::Justification::bottomRight, false);
    if (running)
    {
        const juce::Point<float> now (plot.getRight(), mid - amp * valueAt (plot.getRight()));
        g.setColour (theme.lit (theme.accent()));
        g.fillEllipse (juce::Rectangle<float> (12.0f, 12.0f).withCentre (now));
        drawDot (g, now, 6.0f, theme.accent());
    }
}

Modulators::Knob& Modulators::addKnob (Card& c, int id, const juce::String& name, juce::NormalisableRange<double> range, const juce::String& unit,
                                      const juce::String& tip)
{
    c.knobs.push_back (std::make_unique<Knob>());
    auto& k = *c.knobs.back();
    k.id = id;
    k.slider.setNormalisableRange (range);
    k.slider.setTitle (name);
    k.slider.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 66, 15);
    k.slider.setTextValueSuffix (unit);
    k.slider.setTooltip (tip);
    k.slider.onValueChange = [this, &k] {
        if (! updating)
            binding.set (k.id, (float) k.slider.getValue());
    };
    k.slider.onDragStart = [this, &k] { binding.gesture (k.id, true); };
    k.slider.onDragEnd = [this, &k] { binding.gesture (k.id, false); };
    addAndMakeVisible (k.slider);
    k.label.setText (name, juce::dontSendNotification);
    k.label.setFont (font (textMicro + 0.5f, true));
    k.label.setColour (juce::Label::textColourId, dim);
    k.label.setJustificationType (juce::Justification::centred);
    k.label.setBorderSize ({});
    k.label.setInterceptsMouseClicks (false, false);
    addAndMakeVisible (k.label);
    return k;
}

void Modulators::update()
{
    std::array<float, numIds> now {};
    for (int i = 0; i < numIds; ++i)
        now[(size_t) i] = binding.get (i);
    if (now == shown)
        return;
    const bool relayout = shown[(size_t) idOf (0, Sync)] != now[(size_t) idOf (0, Sync)] || shown[(size_t) idOf (1, Sync)] != now[(size_t) idOf (1, Sync)];
    shown = now;
    repaint (cards[0].scope); // its wave, rate or sync may be what changed
    const juce::ScopedValueSetter<bool> guard (updating, true);
    for (int o = 0; o < 2; ++o)
    {
        auto& c = cards[(size_t) o];
        const int wave = (int) now[(size_t) idOf (o, Wave)];
        for (int w = 0; w < chop::ms::numWaves; ++w)
            c.waves[(size_t) w].setToggleState (w == wave, juce::dontSendNotification);
        const bool sync = now[(size_t) idOf (o, Sync)] >= 0.5f;
        c.sync.setToggleState (sync, juce::dontSendNotification);
        c.division.setSelectedId ((int) now[(size_t) idOf (o, Division)] + 1, juce::dontSendNotification);
        c.division.setVisible (sync);
        for (auto& k : c.knobs)
        {
            k->slider.setValue (now[(size_t) k->id], juce::dontSendNotification);
            if (k->id == idOf (o, Rate))
            {
                k->slider.setVisible (! sync);
                k->label.setText (sync ? "NOTE" : "RATE", juce::dontSendNotification);
            }
        }
    }
    if (relayout)
        resized();
}

void Modulators::paint (juce::Graphics& g)
{
    for (const auto& c : cards)
        drawPanel (g, c.area, cardRadius, false, &proc.theme);
    paintScope (g, cards[0]);
}

void Modulators::resized()
{
    constexpr int spacing = 8;
    auto r = getLocalBounds();
    for (int o = 0; o < 2; ++o)
    {
        auto& c = cards[(size_t) o];
        c.area = o == 0 ? r.removeFromTop ((r.getHeight() - spacing) / 2) : r;
        if (o == 0)
            r.removeFromTop (spacing);
        auto inner = c.area.reduced (10, 6);
        // The LFO's header is taller where the card has room, for its scope; its buttons stay 24 high.
        const int headH = o == 0 ? juce::jlimit (24, 52, inner.getHeight() - 4 - 76 - 2) : 24;
        auto tall = inner.removeFromTop (headH);
        auto head = tall.withSizeKeepingCentre (tall.getWidth(), 24);
        c.title.setBounds (head.removeFromLeft (80));
        c.sync.setBounds (head.removeFromRight (64).reduced (0, 1));
        head.removeFromRight (8);
        if (o == 1 && wide)
        {
            perNote.setBounds (head.removeFromRight (84).reduced (0, 1));
            head.removeFromRight (8);
        }
        if (o == 0)
        {
            for (int w = chop::ms::numWaves - 1; w >= 0; --w)
            {
                c.waves[(size_t) w].setBounds (head.removeFromRight (w == 3 ? 64 : 48).reduced (1, 1));
            }
            c.scope = head.withTrimmedRight (10).withSizeKeepingCentre (juce::jmin (300, head.getWidth() - 10), headH - 4);
        }
        inner.removeFromTop (4);
        auto row = inner.withSizeKeepingCentre (inner.getWidth(), juce::jmin (76, inner.getHeight()));
        const int n = (int) c.knobs.size();
        const int w = juce::jmin (72, row.getWidth() / juce::jmax (1, n));
        for (int k = 0; k < n; ++k)
        {
            auto cell = row.removeFromLeft (w);
            auto& knob = *c.knobs[(size_t) k];
            knob.label.setBounds (cell.removeFromTop (12));
            knob.slider.setBounds (cell);
            if (knob.id == idOf (o, Rate))
                c.division.setBounds (cell.withSizeKeepingCentre (cell.getWidth() - 4, 26));
            if (k == (o == 0 ? 0 : 1))
                row.removeFromLeft (16); // the amounts apart from how it moves
        }
    }
}

//==============================================================================
juce::RangedAudioParameter* InstrumentModulators::param (int id) const
{
    static const char* fields[] = { "Wave", "Rate", "Sync", "Div", "Smooth" };
    static const char* targets[] = { "Volume", "Pan", "Cutoff", "Pitch", "Play", "Select", "Glide" };
    static const char* stepTargets[] = { "Pad", "Note", "Velocity" };
    if (id >= chop::ms::Mods::legacyValues)
    {
        const int o = (id - chop::ms::Mods::legacyValues) / chop::ms::Mods::numStepTargets;
        const int t = (id - chop::ms::Mods::legacyValues) % chop::ms::Mods::numStepTargets;
        return state.getParameter ((o == 0 ? juce::String ("lfo") : juce::String ("rnd")) + stepTargets[t]);
    }
    const int o = id / Modulators::perOsc, f = id % Modulators::perOsc;
    const juce::String prefix (o == 0 ? "lfo" : "rnd");
    juce::String name;
    if (f < Modulators::To)
    {
        if ((o == 0 && f == Modulators::Smooth) || (o == 1 && f == Modulators::Wave))
            return nullptr; // the LFO doesn't smooth, the random has no wave
        name = (f == Modulators::Wave ? juce::String ("lfo") : f == Modulators::Smooth ? juce::String ("rnd") : prefix) + fields[f];
    }
    else
        name = prefix + targets[f - Modulators::To];
    return state.getParameter (name);
}

float InstrumentModulators::get (int id) const
{
    if (const auto* p = param (id))
        return p->convertFrom0to1 (p->getValue());
    return 0.0f;
}

void InstrumentModulators::set (int id, float value)
{
    if (auto* p = param (id))
        p->setValueNotifyingHost (p->convertTo0to1 (value));
}

void InstrumentModulators::gesture (int id, bool starting)
{
    if (auto* p = param (id))
        starting ? p->beginChangeGesture() : p->endChangeGesture();
}

//==============================================================================
ShapingTabs::ShapingTabs()
{
    for (auto* b : { &envBtn, &modBtn })
    {
        addAndMakeVisible (*b);
        b->setClickingTogglesState (false);
        b->onClick = [this, b] {
            setMods (b == &modBtn);
            if (onSwitch)
                onSwitch();
        };
    }
    envBtn.setToggleState (true, juce::dontSendNotification);
    envBtn.setTooltip ("Amp, filter and pitch envelopes");
    modBtn.setTooltip ("An LFO and a random (sample and hold), and what they move");
}

void ShapingTabs::setMods (bool on)
{
    mods = on;
    envBtn.setToggleState (! mods, juce::dontSendNotification);
    modBtn.setToggleState (mods, juce::dontSendNotification);
}

void ShapingTabs::resized()
{
    auto r = getLocalBounds();
    envBtn.setBounds (r.removeFromLeft (110).reduced (0, 1));
    r.removeFromLeft (4);
    modBtn.setBounds (r.removeFromLeft (120).reduced (0, 1));
}

//==============================================================================
GlobalShaping::GlobalShaping (FlayrChopProcessor& p)
    : sequencer (p), envBinding (p.apvts), modBinding (p.apvts), envelopes (p, envBinding, true), modulators (p, modBinding, true)
{
    addAndMakeVisible (sequencer);
    sequencer.onChanged = [this] { if (onChanged) onChanged(); };
    sequencer.onDragOut = [this] { if (onDragOut) onDragOut(); };
    addAndMakeVisible (tabs);
    addAndMakeVisible (spreadBtn);
    spreadBtn.setClickingTogglesState (true);
    spreadBtn.setTooltip ("Lit: each knob sets how far that number differs, at random, from one note to the next");
    spreadBtn.onClick = [this] { envelopes.setSpreadMode (spreadBtn.getToggleState()); };
    perNoteAttachment = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (p.apvts, "rndPerNote", modulators.perNote);
    addAndMakeVisible (envelopes);
    addChildComponent (modulators);
    tabs.onSwitch = [this] { showMods (tabs.showingMods()); };
}

void GlobalShaping::showMods (bool on)
{
    tabs.setMods (on);
    envelopes.setVisible (! on);
    modulators.setVisible (on);
    spreadBtn.setVisible (! on);
}

void GlobalShaping::resized()
{
    auto r = getLocalBounds();
    sequencer.setBounds (r.removeFromTop (StepSequencer::minimumHeight));
    r.removeFromTop (4);
    auto head = r.removeFromTop (ShapingTabs::height);
    spreadBtn.setBounds (head.removeFromRight (120).reduced (0, 1));
    tabs.setBounds (head);
    r.removeFromTop (4);
    envelopes.setBounds (r);
    modulators.setBounds (r);
}

//==============================================================================
float PadEnvelopes::ModBinding::get (int id) const { return Modulators::valueOf (owner.proc.getPad (owner.proc.selectedPad).mods, id); }

void PadEnvelopes::ModBinding::set (int id, float value)
{
    owner.proc.updatePads (owner.targets(), [id, value] (chop::Pad& pad) { Modulators::setValue (pad.mods, id, value); }, "Pad LFO / random");
    if (owner.onChanged) owner.onChanged();
}

//==============================================================================
PadEnvelopes::PadEnvelopes (FlayrChopProcessor& p) : proc (p), instrument (p.apvts), editor (p, *this, false), modulators (p, modBinding, false)
{
    addAndMakeVisible (tabs);
    addChildComponent (modulators);
    tabs.onSwitch = [this] { showMods (tabs.showingMods()); };
    title.setFont (font (textBody + 1.0f, true));
    title.setColour (juce::Label::textColourId, text);
    addAndMakeVisible (title);
    addAndMakeVisible (followBtn);
    followBtn.setClickingTogglesState (false);
    followBtn.setTooltip ("Lit: these pads use the envelopes on the GLOBAL tab. Turn any knob here and they get their own.");
    followBtn.onClick = [this] {
        const bool follow = ! following();
        const auto global = instrument.shape();
        proc.updatePads (targets(), [follow, global] (chop::Pad& pad) {
            pad.ownEnv = ! follow;
            if (! follow)
                pad.env = global; // from where they were
        }, follow ? "Pad envelopes: global" : "Pad envelopes: own");
        editor.update();
        if (onChanged) onChanged();
    };
    addAndMakeVisible (editor);
    timerCallback();
    startTimerHz (10);
}

std::vector<int> PadEnvelopes::targets() const
{
    auto selection = proc.getSelection();
    if (selection.empty())
        selection.push_back (proc.selectedPad);
    return selection;
}

float PadEnvelopes::get (int id) const
{
    const auto pad = proc.getPad (proc.selectedPad);
    return pad.ownEnv && id != Envelopes::Velocity && id != Envelopes::Wheel ? Envelopes::valueOf (pad.env, id) : instrument.get (id);
}

void PadEnvelopes::set (int id, float value)
{
    const auto global = instrument.shape();
    proc.updatePads (targets(), [id, value, global] (chop::Pad& pad) {
        if (! pad.ownEnv)
        {
            pad.ownEnv = true;
            pad.env = global;
        }
        Envelopes::setValue (pad.env, id, value);
    }, "Pad envelope");
    if (onChanged) onChanged();
}

bool PadEnvelopes::following() const { return ! proc.getPad (proc.selectedPad).ownEnv; }

void PadEnvelopes::timerCallback()
{
    const auto sel = targets();
    const auto name = sel.size() > 1 ? juce::String (sel.size()) + " PADS" : "PAD " + padLabel (proc.selectedPad);
    if (name != shownTitle)
    {
        shownTitle = name;
        title.setText (name + "  ENVELOPES", juce::dontSendNotification);
    }
    followBtn.setToggleState (following(), juce::dontSendNotification);
}

void PadEnvelopes::showMods (bool on)
{
    tabs.setMods (on);
    editor.setVisible (! on);
    modulators.setVisible (on);
    followBtn.setVisible (! on); // its LFO and random add to the instrument's: nothing to follow
}

void PadEnvelopes::resized()
{
    auto r = getLocalBounds();
    auto head = r.removeFromTop (28);
    followBtn.setBounds (head.removeFromRight (140).reduced (0, 2));
    head.removeFromRight (8);
    tabs.setBounds (head.removeFromRight (234).withSizeKeepingCentre (234, ShapingTabs::height));
    title.setBounds (head);
    r.removeFromTop (6);
    editor.setBounds (r);
    modulators.setBounds (r);
}
} // namespace ui
