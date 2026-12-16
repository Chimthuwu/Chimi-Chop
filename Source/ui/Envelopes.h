#pragma once

#include "PluginProcessor.h"
#include "StepSequencer.h"
#include "Theme.h"

#include <array>
#include <functional>
#include <memory>
#include <vector>

namespace ui
{
// The amp, filter and pitch envelopes: three cards, each a graph whose corners can be dragged and a
// row of knobs. The GLOBAL tab shows the instrument's and a pad's ENV page its own: one editor, two
// bindings.
class Envelopes : public juce::Component, private juce::Timer
{
public:
    enum Id
    {
        Attack, Decay, Sustain, Release, Velocity,
        Cutoff, Resonance, FilterAmount, FilterAttack, FilterDecay, FilterSustain, FilterRelease,
        PitchAmount, PitchAttack, PitchDecay, PitchSustain, PitchRelease, Wheel,
        HighPass,
        numIds
    };
    static const char* paramId (int id);
    // In the parameters' units (sustain and resonance in %). Velocity and Wheel are only the instrument's.
    static float valueOf (const chop::ms::Shape&, int id);
    static void setValue (chop::ms::Shape&, int id, float);

    struct Binding
    {
        virtual ~Binding() = default;
        virtual float get (int id) const = 0;
        virtual void set (int id, float value) = 0;
        virtual void gesture (int /*id*/, bool /*starting*/) {}
        virtual bool following() const { return false; } // the values shown are someone else's
    };

    // instrumentWide: with VELOCITY and the pitch WHEEL, which a pad has none of.
    Envelopes (FlayrChopProcessor&, Binding&, bool instrumentWide);
    ~Envelopes() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    void update(); // takes in the values, if they changed
    std::function<void()> onFocus;  // a click on a graph
    // The knobs set how far each number differs from one note to the next, at random (ids + spreadIds).
    static constexpr int spreadIds = 100;
    void setSpreadMode (bool);
    bool inSpreadMode() const { return spreadMode; }

private:
    class Graph;
    struct Knob
    {
        juce::Slider slider { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
        juce::Label label;
        int id = 0;
        juce::String unit;
        bool bipolar = false;
    };
    void timerCallback() override { update(); }
    float normalised (int id) const;
    void setNormalised (int id, float);

    FlayrChopProcessor& proc;
    Binding& binding;
    std::array<juce::NormalisableRange<float>, numIds> ranges;
    std::array<std::vector<std::unique_ptr<Knob>>, 3> knobs;
    std::array<std::unique_ptr<Graph>, 3> graphs;
    std::array<juce::Label, 3> titles;
    std::array<juce::Rectangle<int>, 3> cards;
    juce::TextButton filterType { "LOW PASS" };
    std::array<float, numIds> shown {}, shownSpread {};
    bool wasFollowing = false, updating = false, spreadMode = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Envelopes)
};

// The instrument's own: the plug-in's parameters.
class InstrumentEnvelopes final : public Envelopes::Binding
{
public:
    explicit InstrumentEnvelopes (juce::AudioProcessorValueTreeState& s) : state (s) {}
    float get (int id) const override;
    void set (int id, float value) override;
    void gesture (int id, bool starting) override;
    chop::ms::Shape shape() const; // all of them together

private:
    juce::AudioProcessorValueTreeState& state;
};

// An LFO and a random (sample and hold), and how far each moves what: two cards. The instrument's
// move VOLUME, PAN, CUTOFF, PITCH, PLAY START, SELECT and GLIDE, and the step row's PAD, NOTE and
// VELOCITY; a pad's the first four of those.
class Modulators : public juce::Component, private juce::Timer
{
public:
    // Of each: its fields in the order of chop::ms::Mods::values(), the LFO's then the random's.
    // The row's amounts come after both, where Mods keeps them.
    static constexpr int perOsc = chop::ms::Mods::perOsc, numIds = chop::ms::Mods::numValues;
    enum Field { Wave, Rate, Sync, Division, Smooth, To };
    static int idOf (int osc, int field) { return osc * perOsc + field; }
    static constexpr int stepIdOf (int osc, int target)
    {
        return chop::ms::Mods::legacyValues + osc * chop::ms::Mods::numStepTargets + target;
    }
    // In the units the knobs show: Hz, 0/1, an index, %; amounts in % of full depth.
    static float valueOf (const chop::ms::Mods&, int id);
    static void setValue (chop::ms::Mods&, int id, float);

    using Binding = Envelopes::Binding;
    Modulators (FlayrChopProcessor&, Binding&, bool instrumentWide);
    juce::TextButton perNote { "PER NOTE" }; // the instrument's random only
    ~Modulators() override;
    void paint (juce::Graphics&) override;
    void resized() override;
    void update();

private:
    struct Knob
    {
        juce::Slider slider { juce::Slider::RotaryHorizontalVerticalDrag, juce::Slider::TextBoxBelow };
        juce::Label label;
        int id = 0;
    };
    struct Card
    {
        juce::Label title;
        std::array<juce::TextButton, chop::ms::numWaves> waves;
        juce::TextButton sync { "SYNC" };
        juce::ComboBox division;
        std::vector<std::unique_ptr<Knob>> knobs; // rate (and smooth), then the amounts
        juce::Rectangle<int> area;
        juce::Rectangle<int> scope; // the LFO's: its wave, scrolling past while it runs
    };
    void timerCallback() override;
    void paintScope (juce::Graphics&, const Card&);
    Knob& addKnob (Card&, int id, const juce::String& name, juce::NormalisableRange<double>, const juce::String& unit, const juce::String& tip);

    FlayrChopProcessor& proc;
    Binding& binding;
    bool wide;
    std::array<Card, 2> cards;
    std::array<float, numIds> shown {};
    float shownPhase = -2.0f; // the instrument LFO's place last painted; -1 while it isn't running
    bool updating = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Modulators)
};

// The instrument's LFO and random: the plug-in's parameters.
class InstrumentModulators final : public Envelopes::Binding
{
public:
    explicit InstrumentModulators (juce::AudioProcessorValueTreeState& s) : state (s) {}
    float get (int id) const override;
    void set (int id, float value) override;
    void gesture (int id, bool starting) override;

private:
    juce::RangedAudioParameter* param (int id) const;
    juce::AudioProcessorValueTreeState& state;
};

// ENVELOPES or LFO + RANDOM, switched at the top.
class ShapingTabs : public juce::Component
{
public:
    ShapingTabs();
    void resized() override;
    bool showingMods() const { return mods; }
    void setMods (bool);
    std::function<void()> onSwitch;
    static constexpr int height = 26;

private:
    juce::TextButton envBtn { "ENVELOPES" }, modBtn { "LFO + RANDOM" };
    bool mods = false;
};

// The GLOBAL tab's: the step row, then the instrument's envelopes, LFO and random.
class GlobalShaping final : public juce::Component
{
public:
    explicit GlobalShaping (FlayrChopProcessor&);
    void resized() override;
    void showMods (bool);
    void showSpread (bool on) { spreadBtn.setToggleState (on, juce::dontSendNotification); envelopes.setSpreadMode (on); }
    void refresh() { sequencer.refresh(); }
    void tick() { if (sequencer.isVisible()) sequencer.tick(); }

    std::function<void()> onChanged, onDragOut; // the step row's

private:
    StepSequencer sequencer;
    InstrumentEnvelopes envBinding;
    InstrumentModulators modBinding;
    ShapingTabs tabs;
    juce::TextButton spreadBtn { "+/- PER NOTE" };
    Envelopes envelopes;
    Modulators modulators;
    std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment> perNoteAttachment;
};

// A pad's ENV page: the selected pads' own envelopes (or the instrument's until one is changed), and
// their LFO and random, on top of the instrument's.
class PadEnvelopes final : public juce::Component, public Envelopes::Binding, private juce::Timer
{
public:
    explicit PadEnvelopes (FlayrChopProcessor&);
    void resized() override;
    float get (int id) const override;
    void set (int id, float value) override;
    bool following() const override;
    std::function<void()> onChanged;
    void showMods (bool);

private:
    // Its LFO and random.
    struct ModBinding final : Envelopes::Binding
    {
        explicit ModBinding (PadEnvelopes& p) : owner (p) {}
        float get (int id) const override;
        void set (int id, float value) override;
        PadEnvelopes& owner;
    };
    void timerCallback() override;
    std::vector<int> targets() const;

    FlayrChopProcessor& proc;
    InstrumentEnvelopes instrument;
    ModBinding modBinding { *this };
    juce::Label title;
    juce::TextButton followBtn { "FOLLOW GLOBAL" };
    ShapingTabs tabs;
    Envelopes editor;
    Modulators modulators;
    juce::String shownTitle;
};
} // namespace ui
