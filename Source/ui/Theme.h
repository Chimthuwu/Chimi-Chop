#pragma once

#include <juce_audio_utils/juce_audio_utils.h>

#include <array>
#include <vector>

// The editor's design system: one place for colour, type, spacing and the look of every control.
// Components use these tokens instead of local paint constants, so the instrument keeps one
// material language as it grows.
namespace ui
{
// Surfaces: near-black graphite with a small number of distinct levels. These stay neutral when the
// appearance settings change, so text and backgrounds never drift out of legibility.
inline const juce::Colour bg           { 0xff0a0c10 };
inline const juce::Colour bgDeep       { 0xff07090c };
inline const juce::Colour surface      { 0xff12151b };
inline const juce::Colour surfaceRaised{ 0xff181c23 };
inline const juce::Colour surfaceSunken{ 0xff0c0f14 };
inline const juce::Colour hover        { 0xff1e232c };

// Hairlines instead of a card around every group.
inline const juce::Colour line         { 0xff242a33 };
inline const juce::Colour lineSoft     { 0xff1b2028 };
inline const juce::Colour lineStrong   { 0xff343c49 };

inline const juce::Colour text         { 0xffe8ecf2 };
inline const juce::Colour textMid      { 0xffa6afbd };
inline const juce::Colour dim          { 0xff707a89 };

// The stock accent (the Flayr cyan/seafoam identity). Live colours come from Theme::accent().
inline const juce::Colour accentBase   { 0xff3ce6c5 };
inline const juce::Colour accentSoftBase { 0xff1b6f61 };
inline const juce::Colour warn         { 0xfff0b457 }; // low confidence / favourites
inline const juce::Colour danger       { 0xffff647c };

// Semantic stem identities, before the appearance settings are applied.
inline const juce::Colour stemVocalsBase { 0xffff6f9c };
inline const juce::Colour stemDrumsBase  { 0xffe7c654 };
inline const juce::Colour stemBassBase   { 0xff6f8dff };
inline const juce::Colour stemGuitarBase { 0xff8fd06a };
inline const juce::Colour stemPianoBase  { 0xffb58cff };
inline const juce::Colour stemOtherBase  { 0xffe6916e };

// Type scale, from quiet metadata up to the transport readout.
constexpr float textMicro   = 9.0f;  // group captions
constexpr float textMeta    = 10.0f; // source metadata, hints
constexpr float textCaption = 10.5f; // section captions
constexpr float textSmall   = 11.0f; // control labels
constexpr float textBody    = 12.5f; // labels and menu items
constexpr float textLabel   = 11.5f; // pad and control emphasis
constexpr float textValue   = 17.0f; // large numerals
constexpr float textTitle   = 20.0f;
constexpr float textDisplay = 26.0f; // primary readouts

// Spacing, control heights and shape: one rhythm for the whole editor.
constexpr int gutter = 12;
constexpr int gap = 8;
constexpr int gapLarge = 14;
constexpr int controlH = 28;
constexpr int controlHSmall = 24;
constexpr int rowH = 30;
constexpr int sectionH = 22;
constexpr float radius = 7.0f;
constexpr float cardRadius = 10.0f;

juce::Font font (float size, bool bold = false);
juce::Font monoFont (float size, bool bold = false);

// A beveled, bordered button face (dark outline, lit top edge, shaded bottom edge), and text filled
// with a white-to-sky-blue gradient. Used by the workspace tabs and the pad FX button.
void drawBeveledButton (juce::Graphics&, juce::Rectangle<float> bounds, bool on, bool over, bool down, bool enabled,
                        juce::Colour accent, juce::Colour panel);
void drawSkyText (juce::Graphics&, const juce::String& label, juce::Rectangle<int> bounds, const juce::Font&, bool bright, bool enabled = true);

juce::String padLabel (int pad, int padsPerBank = 16);
juce::juce_wchar padKeyChar (int slot); // A W S E D F T G Y H U J K O L ;
juce::String timeString (double seconds);
juce::String noteName (int midiNote);

// Display gain that fills the waveform area for quiet material. The shape is untouched; only the
// vertical scale changes, and the result marks every relative level consistently across the mix,
// the stem lanes and the channel previews.
float waveformDisplayGain (const std::vector<float>& mn, const std::vector<float>& mx);

//==============================================================================
// The saved appearance. Ranges are the supported ones; anything restored from a project is clamped
// to them, and non-finite values fall back to the default.
struct ThemeSettings
{
    float hue = 0.0f;          // degrees: rotates the accent, stems and waveform
    float saturation = 100.0f; // percent
    float contrast = 100.0f;   // percent: how far surfaces, borders and accents separate
    float glow = 35.0f;        // percent: illuminated highlights
    bool multicolour = true;   // waveform: the full cyan-to-pink gradient (off = calm cyan/teal)

    static constexpr float hueMin = 0.0f, hueMax = 360.0f;
    static constexpr float saturationMin = 50.0f, saturationMax = 160.0f;
    static constexpr float contrastMin = 75.0f, contrastMax = 130.0f;
    static constexpr float glowMin = 0.0f, glowMax = 100.0f;

    bool operator== (const ThemeSettings& o) const
    {
        return hue == o.hue && saturation == o.saturation && contrast == o.contrast && glow == o.glow
            && multicolour == o.multicolour;
    }
    bool operator!= (const ThemeSettings& o) const { return ! (*this == o); }

    static ThemeSettings sanitised (ThemeSettings s);
};

// One live palette per processor (and therefore per editor). Nothing here is global: every component
// reads the same instance, the LookAndFeel reads it too, and setSettings() bumps version() so static
// caches (the waveform image, the stem envelopes) can tell that they are stale.
class Theme
{
public:
    Theme() { rebuild(); }

    void setSettings (const ThemeSettings&);
    const ThemeSettings& getSettings() const noexcept { return settings; }

    int version() const noexcept { return revision; }

    juce::Colour accent() const { return accentColour; }
    juce::Colour accentSoft() const { return accentSoftColour; }
    juce::Colour padColour (int pad) const;
    juce::Colour stemColour (const juce::String& name, int index) const;

    // The waveform gradient: by default electric cyan -> turquoise -> blue-violet -> magenta -> pink;
    // optionally a calmer cyan -> teal.
    juce::Colour waveformAt (float proportion) const;
    std::vector<juce::Colour> waveformLut (int entries) const;

    // The step row's three lanes, told apart at a glance whatever the waveform setting: velocity is
    // the accent, gate the gradient's purple-pink, the pad/key the gradient's pink.
    juce::Colour stepGate() const { return stepGateColour; }
    juce::Colour stepNote() const { return stepNoteColour; }

    // Surfaces and hairlines after the contrast setting; the graphite hue stays put.
    juce::Colour panel() const { return panelColour; }
    juce::Colour panelSunken() const { return sunkenColour; }
    juce::Colour border() const { return borderColour; }
    juce::Colour borderSoft() const { return borderSoftColour; }

    float glow() const noexcept { return juce::jlimit (0.0f, 1.0f, settings.glow / 100.0f); }
    juce::Colour lit (juce::Colour c) const; // c carrying the glow's alpha, for halos

private:
    void rebuild();

    ThemeSettings settings;
    int revision = 0;

    juce::Colour accentColour, accentSoftColour;
    juce::Colour panelColour, sunkenColour, borderColour, borderSoftColour;
    std::array<juce::Colour, 8> padColours {};
    std::array<juce::Colour, 6> stemColours {};
    std::array<juce::Colour, 5> waveColours {};
    juce::Colour stepGateColour, stepNoteColour;
    static constexpr std::array<float, 5> waveStops { 0.0f, 0.3f, 0.6f, 0.85f, 1.0f };
};

//==============================================================================
// Shared painting helpers. Pass the live theme to get contrast-adjusted panels and borders; passing
// nothing keeps the neutral graphite tokens.
void drawPanel (juce::Graphics&, juce::Rectangle<int>, float rounded = radius, bool sunken = false,
                const Theme* = nullptr);
void drawCaption (juce::Graphics&, juce::Rectangle<int>, const juce::String&,
                  juce::Justification = juce::Justification::centredLeft);
void drawReadout (juce::Graphics&, juce::Rectangle<int>, const juce::String&, float size,
                  juce::Colour, juce::Justification = juce::Justification::centredLeft, bool bold = true);
void drawDot (juce::Graphics&, juce::Point<float>, float diameter, juce::Colour);

class LookAndFeel : public juce::LookAndFeel_V4
{
public:
    LookAndFeel();

    // Colours are re-read from the theme here, so a live appearance change reaches every JUCE control.
    void setTheme (const Theme&);
    void refreshColours();

    void drawRotarySlider (juce::Graphics&, int x, int y, int w, int h, float pos,
                           float start, float end, juce::Slider&) override;
    void drawButtonBackground (juce::Graphics&, juce::Button&, const juce::Colour&, bool over, bool down) override;
    void drawButtonText (juce::Graphics&, juce::TextButton&, bool over, bool down) override;
    void drawLinearSlider (juce::Graphics&, int x, int y, int w, int h, float pos, float min, float max,
                           juce::Slider::SliderStyle, juce::Slider&) override;
    void drawComboBox (juce::Graphics&, int w, int h, bool isButtonDown, int buttonX, int buttonY,
                       int buttonW, int buttonH, juce::ComboBox&) override;
    void drawDocumentWindowTitleBar (juce::DocumentWindow&, juce::Graphics&, int width, int height,
                                     int titleX, int titleWidth, const juce::Image*, bool leftAligned) override;
    juce::Button* createDocumentWindowButton (int buttonType) override;
    juce::Font getTextButtonFont (juce::TextButton&, int height) override;
    juce::Font getComboBoxFont (juce::ComboBox&) override { return font (textSmall + 0.5f); }
    juce::Font getPopupMenuFont() override { return font (textSmall + 0.5f); }
    juce::Font getLabelFont (juce::Label&) override { return font (textBody); }

private:
    const Theme* theme = nullptr;
};
} // namespace ui
