#include "Theme.h"

namespace ui
{
namespace
{
// The accent family is rotated, saturated and brightened as a group; the graphite surfaces only
// follow the contrast setting, so a rotated hue never turns the background green.
juce::Colour tone (juce::Colour c, const ThemeSettings& s)
{
    auto out = c.withRotatedHue (juce::jlimit (0.0f, 1.0f, s.hue / 360.0f));
    out = out.withSaturation (juce::jlimit (0.0f, 1.0f, out.getSaturation() * s.saturation / 100.0f));
    return out.withMultipliedBrightness (juce::jlimit (0.85f, 1.18f, s.contrast / 100.0f));
}

juce::Colour surfaceTone (juce::Colour c, const ThemeSettings& s)
{
    return c.withMultipliedBrightness (juce::jlimit (0.75f, 1.30f, s.contrast / 100.0f));
}
} // namespace

ThemeSettings ThemeSettings::sanitised (ThemeSettings s)
{
    const auto fix = [] (float v, float lo, float hi, float def)
    { return std::isfinite (v) ? juce::jlimit (lo, hi, v) : def; };
    s.hue = fix (s.hue, hueMin, hueMax, 0.0f);
    s.saturation = fix (s.saturation, saturationMin, saturationMax, 100.0f);
    s.contrast = fix (s.contrast, contrastMin, contrastMax, 100.0f);
    s.glow = fix (s.glow, glowMin, glowMax, 35.0f);
    return s;
}

void Theme::setSettings (const ThemeSettings& s)
{
    const auto clean = ThemeSettings::sanitised (s);
    if (clean == settings)
        return;
    settings = clean;
    rebuild();
    ++revision;
}

void Theme::rebuild()
{
    accentColour = tone (accentBase, settings);
    accentSoftColour = tone (accentSoftBase, settings);

    panelColour = surfaceTone (surface, settings);
    sunkenColour = surfaceTone (surfaceSunken, settings);
    borderColour = surfaceTone (line, settings);
    borderSoftColour = surfaceTone (lineSoft, settings);

    // Muted identities: enough difference to follow a slice across waveform and pads, nowhere near
    // the saturation of the old rainbow.
    static const juce::uint32 hues[8] = { 0xff4fb8a8, 0xff6f8fd0, 0xff9b86c9, 0xffc97e9b,
                                          0xffc2a06a, 0xff87b277, 0xff67a8bf, 0xffc98872 };
    for (size_t i = 0; i < padColours.size(); ++i)
        padColours[i] = tone (juce::Colour (hues[i]), settings);

    // Semantic stem colours stay distinct from each other under any hue rotation.
    stemColours = { tone (stemVocalsBase, settings), tone (stemDrumsBase, settings),
                    tone (stemBassBase, settings), tone (stemGuitarBase, settings),
                    tone (stemPianoBase, settings), tone (stemOtherBase, settings) };

    stepGateColour = tone (juce::Colour (0xffb45cf0), settings); // between the gradient's violet and magenta
    stepNoteColour = tone (juce::Colour (0xffff7ab8), settings); // the gradient's pink end

    // Electric cyan -> turquoise -> blue-violet -> magenta -> pink.
    if (settings.multicolour)
        waveColours = { tone (juce::Colour (0xff22dcff), settings), tone (juce::Colour (0xff2ff0c8), settings),
                        tone (juce::Colour (0xff6f6cff), settings), tone (juce::Colour (0xffff5cd2), settings),
                        tone (juce::Colour (0xffff9ac4), settings) };
    else // calm: cyan and teal only, so cue markers, slices and pad colours stay the loudest things
        waveColours = { tone (juce::Colour (0xff2cc4ea), settings), tone (juce::Colour (0xff2fd4d2), settings),
                        tone (juce::Colour (0xff34dcc0), settings), tone (juce::Colour (0xff2fd0cc), settings),
                        tone (juce::Colour (0xff2cc0e6), settings) };
}

juce::Colour Theme::padColour (int pad) const
{
    return padColours[(size_t) (((pad % 8) + 8) % 8)];
}

juce::Colour Theme::stemColour (const juce::String& name, int index) const
{
    const auto n = name.toLowerCase();
    if (n.contains ("vocal")) return stemColours[0];
    if (n.contains ("drum")) return stemColours[1];
    if (n.contains ("bass")) return stemColours[2];
    if (n.contains ("guitar") || n == "music" || n.contains ("melod")) return stemColours[3];
    if (n.contains ("piano")) return stemColours[4];
    if (n.contains ("other")) return stemColours[5];
    juce::ignoreUnused (index);
    return textMid;
}

juce::Colour Theme::waveformAt (float t) const
{
    t = juce::jlimit (0.0f, 1.0f, t);
    for (size_t i = 1; i < waveStops.size(); ++i)
    {
        if (t <= waveStops[i])
        {
            const float span = juce::jmax (1e-6f, waveStops[i] - waveStops[i - 1]);
            return waveColours[i - 1].interpolatedWith (waveColours[i], (t - waveStops[i - 1]) / span);
        }
    }
    return waveColours.back();
}

std::vector<juce::Colour> Theme::waveformLut (int entries) const
{
    // Built once per cached waveform rebuild, never inside the per-pixel loop.
    std::vector<juce::Colour> lut ((size_t) juce::jmax (2, entries));
    for (size_t i = 0; i < lut.size(); ++i)
        lut[i] = waveformAt ((float) i / (float) (lut.size() - 1));
    return lut;
}

juce::Colour Theme::lit (juce::Colour c) const
{
    return c.withAlpha (0.10f + 0.42f * glow());
}

//==============================================================================
juce::Font font (float size, bool bold)
{
    return juce::Font (juce::FontOptions (size, bold ? juce::Font::bold : juce::Font::plain));
}

juce::Font monoFont (float size, bool bold)
{
    return juce::Font (juce::FontOptions (juce::Font::getDefaultMonospacedFontName(), size,
                                          bold ? juce::Font::bold : juce::Font::plain));
}

juce::String padLabel (int pad, int padsPerBank)
{
    return juce::String::charToString ((juce::juce_wchar) ('A' + pad / padsPerBank))
           + juce::String (pad % padsPerBank + 1);
}

juce::juce_wchar padKeyChar (int slot)
{
    static const char* const keys = "awsedftgyhujkol;";
    return (juce::juce_wchar) keys[(slot % 16 + 16) % 16];
}

juce::String timeString (double s)
{
    s = juce::jmax (0.0, s);
    const int m = (int) (s / 60.0);
    return juce::String (m) + ":" + juce::String (s - m * 60.0, 2).paddedLeft ('0', 5);
}

juce::String noteName (int midiNote)
{
    return juce::MidiMessage::getMidiNoteName (midiNote, true, true, 3);
}

float waveformDisplayGain (const std::vector<float>& mn, const std::vector<float>& mx)
{
    float peak = 0.0f;
    const auto n = juce::jmin (mn.size(), mx.size());
    for (size_t i = 0; i < n; ++i)
        peak = juce::jmax (peak, juce::jmax (std::abs (mn[i]), std::abs (mx[i])));
    // Quiet material still reads as audio; genuinely loud tracks are left exactly as they are.
    return peak > 0.02f ? juce::jlimit (1.0f, 5.0f, 0.92f / peak) : 1.0f;
}

void drawPanel (juce::Graphics& g, juce::Rectangle<int> area, float rounded, bool sunken, const Theme* theme)
{
    const auto b = area.toFloat().reduced (0.5f);
    g.setColour (sunken ? (theme ? theme->panelSunken() : surfaceSunken) : (theme ? theme->panel() : surface));
    g.fillRoundedRectangle (b, rounded);
    g.setColour (theme ? theme->borderSoft() : lineSoft);
    g.drawRoundedRectangle (b, rounded, 1.0f);
}

void drawCaption (juce::Graphics& g, juce::Rectangle<int> area, const juce::String& s, juce::Justification j)
{
    g.setColour (dim);
    g.setFont (font (textCaption, true));
    g.drawText (s, area, j, true);
}

void drawReadout (juce::Graphics& g, juce::Rectangle<int> area, const juce::String& s, float size,
                  juce::Colour c, juce::Justification j, bool bold)
{
    g.setColour (c);
    g.setFont (monoFont (size, bold));
    g.drawText (s, area, j, false);
}

void drawDot (juce::Graphics& g, juce::Point<float> centre, float diameter, juce::Colour c)
{
    g.setColour (c);
    g.fillEllipse (centre.x - diameter * 0.5f, centre.y - diameter * 0.5f, diameter, diameter);
}

//==============================================================================
LookAndFeel::LookAndFeel()
{
    refreshColours();
}

void LookAndFeel::setTheme (const Theme& t)
{
    theme = &t;
    refreshColours();
}

void LookAndFeel::refreshColours()
{
    const auto acc = theme ? theme->accent() : accentBase;
    const auto accSoft = theme ? theme->accentSoft() : accentSoftBase;
    const auto panel = theme ? theme->panel() : surface;
    const auto sunken = theme ? theme->panelSunken() : surfaceSunken;
    const auto raised = theme ? panel.brighter (0.07f) : surfaceRaised;
    const auto border = theme ? theme->border() : line;
    const auto borderSoft = theme ? theme->borderSoft() : lineSoft;

    setColour (juce::Slider::textBoxTextColourId, textMid);
    setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    setColour (juce::Slider::textBoxBackgroundColourId, juce::Colours::transparentBlack);
    setColour (juce::Slider::textBoxHighlightColourId, acc.withAlpha (0.25f));
    setColour (juce::Slider::trackColourId, acc);
    setColour (juce::Slider::backgroundColourId, border);
    setColour (juce::Slider::thumbColourId, text);

    setColour (juce::Label::textColourId, text);
    setColour (juce::Label::textWhenEditingColourId, text);
    setColour (juce::Label::backgroundWhenEditingColourId, raised);
    setColour (juce::Label::outlineWhenEditingColourId, acc.withAlpha (0.6f));

    setColour (juce::TextEditor::backgroundColourId, sunken);
    setColour (juce::TextEditor::textColourId, text);
    setColour (juce::TextEditor::highlightColourId, acc.withAlpha (0.28f));
    setColour (juce::TextEditor::outlineColourId, border);

    setColour (juce::ComboBox::backgroundColourId, raised);
    setColour (juce::ComboBox::outlineColourId, border);
    setColour (juce::ComboBox::textColourId, textMid);
    setColour (juce::ComboBox::arrowColourId, dim);
    setColour (juce::ComboBox::buttonColourId, juce::Colours::transparentBlack);

    setColour (juce::PopupMenu::backgroundColourId, raised);
    setColour (juce::PopupMenu::textColourId, text);
    setColour (juce::PopupMenu::headerTextColourId, dim);
    setColour (juce::PopupMenu::highlightedBackgroundColourId, acc.withAlpha (0.16f));
    setColour (juce::PopupMenu::highlightedTextColourId, acc);

    setColour (juce::TextButton::buttonColourId, raised);
    setColour (juce::TextButton::buttonOnColourId, acc);
    setColour (juce::TextButton::textColourOffId, textMid);
    setColour (juce::TextButton::textColourOnId, acc);

    setColour (juce::ProgressBar::backgroundColourId, borderSoft);
    setColour (juce::ProgressBar::foregroundColourId, acc);

    setColour (juce::ScrollBar::thumbColourId, border.brighter (0.15f));
    setColour (juce::ScrollBar::trackColourId, juce::Colours::transparentBlack);

    setColour (juce::ResizableWindow::backgroundColourId, bg);
    juce::ignoreUnused (accSoft);
}

void LookAndFeel::drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos,
                                    float start, float end, juce::Slider& s)
{
    const auto acc = theme ? theme->accent() : accentBase;
    const auto border = theme ? theme->border() : line;
    const auto borderHot = theme ? theme->border().brighter (0.25f) : lineStrong;
    const auto raised = theme ? theme->panel().brighter (0.07f) : surfaceRaised;
    const float glowAmount = theme ? theme->glow() : 0.35f;

    auto b = juce::Rectangle<float> ((float) x, (float) y, (float) w, (float) h);
    // JUCE already excludes the value text box from these bounds, so the cap uses all of them.
    b.reduce (3.0f, 3.0f);
    const float r = juce::jmin (b.getWidth(), b.getHeight()) * 0.5f;
    if (r < 3.0f)
        return;
    const auto c = b.getCentre();
    const float ang = start + pos * (end - start);
    const float thick = juce::jlimit (2.5f, 5.0f, r * 0.13f);
    const bool bipolar = s.getProperties().contains ("bipolar");
    const float zero = s.getMinimum() < 0.0 && s.getMaximum() > 0.0
                           ? (float) s.valueToProportionOfLength (0.0) : 0.5f;
    const float from = bipolar ? start + zero * (end - start) : start;
    const auto accentColour = s.getProperties().contains ("colour")
                                  ? juce::Colour ((juce::uint32) (juce::int64) s.getProperties()["colour"])
                                  : acc;
    const float alpha = s.isEnabled() ? 1.0f : 0.35f;
    const bool hot = s.isMouseOverOrDragging();

    juce::Path track;
    track.addCentredArc (c.x, c.y, r - thick, r - thick, 0.0f, start, end, true);
    g.setColour ((hot ? borderHot : border).withMultipliedAlpha (alpha));
    g.strokePath (track, { thick, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });

    if (std::abs (ang - from) > 0.01f)
    {
        juce::Path value;
        value.addCentredArc (c.x, c.y, r - thick, r - thick, 0.0f, juce::jmin (from, ang),
                             juce::jmax (from, ang), true);
        if (glowAmount > 0.01f)
        {
            g.setColour (accentColour.withAlpha (0.12f * glowAmount * alpha));
            g.strokePath (value, { thick + 3.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
        }
        g.setColour (accentColour.withMultipliedAlpha (alpha));
        g.strokePath (value, { thick, juce::PathStrokeType::curved, juce::PathStrokeType::rounded });
    }

    // A flat cap that belongs to the same material family as the buttons and panels.
    const float kr = r - thick * 2.35f;
    g.setColour ((hot ? raised.brighter (0.06f) : raised).withMultipliedAlpha (alpha));
    g.fillEllipse (c.x - kr, c.y - kr, kr * 2.0f, kr * 2.0f);
    g.setColour ((hot ? borderHot : border).withMultipliedAlpha (alpha));
    g.drawEllipse (c.x - kr, c.y - kr, kr * 2.0f, kr * 2.0f, 1.0f);

    juce::Path pointer;
    pointer.addRoundedRectangle (-1.1f, -kr + 3.2f, 2.2f, juce::jmax (3.0f, kr * 0.44f), 1.1f);
    g.setColour ((hot ? text : textMid).withMultipliedAlpha (alpha));
    g.fillPath (pointer, juce::AffineTransform::rotation (ang).translated (c.x, c.y));
}

void drawBeveledButton (juce::Graphics& g, juce::Rectangle<float> bounds, bool on, bool over, bool down, bool enabled,
                        juce::Colour accent, juce::Colour panel)
{
    const float alpha = enabled ? 1.0f : 0.4f;
    const float rad = juce::jlimit (4.0f, 9.0f, bounds.getHeight() * 0.22f);
    auto r = bounds.reduced (1.0f);

    // Face: a soft vertical gradient, tinted with the accent while the button is on.
    auto top = panel.brighter (down ? 0.02f : 0.14f);
    auto bottom = panel.darker (0.35f);
    if (on)
    {
        top = top.interpolatedWith (accent, 0.30f);
        bottom = bottom.interpolatedWith (accent, 0.12f);
    }
    if (over && ! down)
    {
        top = top.brighter (0.07f);
        bottom = bottom.brighter (0.05f);
    }
    g.setGradientFill (juce::ColourGradient (top.withMultipliedAlpha (alpha), 0.0f, r.getY(), bottom.withMultipliedAlpha (alpha), 0.0f, r.getBottom(), false));
    g.fillRoundedRectangle (r, rad);

    // Bevel: lit edge on top, shade on the bottom (swapped while pressed).
    auto lit = juce::Colours::white.withAlpha (down ? 0.04f : 0.16f * alpha);
    auto shade = juce::Colours::black.withAlpha ((down ? 0.10f : 0.40f) * alpha);
    g.setColour (lit);
    g.drawRoundedRectangle (r.reduced (1.0f).withBottom (r.getBottom() - r.getHeight() * 0.5f), rad - 1.0f, 1.0f);
    g.setColour (shade);
    g.drawLine (r.getX() + rad, r.getBottom() - 1.5f, r.getRight() - rad, r.getBottom() - 1.5f, 1.2f);

    // Border: black outline, with an accent ring on the active button.
    g.setColour (juce::Colours::black.withAlpha (0.85f * alpha));
    g.drawRoundedRectangle (bounds.reduced (0.5f), rad + 1.0f, 1.3f);
    if (on)
    {
        g.setColour (accent.withAlpha (0.9f * alpha));
        g.drawRoundedRectangle (bounds.reduced (1.6f), rad, 1.4f);
    }
}

void drawSkyText (juce::Graphics& g, const juce::String& label, juce::Rectangle<int> bounds, const juce::Font& f, bool bright, bool enabled)
{
    const auto white = juce::Colours::white;
    const auto sky = juce::Colour (0xff6fc8ff);
    const float alpha = enabled ? 1.0f : 0.4f;
    const float t = (float) bounds.getY(), h = (float) juce::jmax (1, bounds.getHeight());
    g.setGradientFill (juce::ColourGradient ((bright ? white : white.withAlpha (0.82f)).withMultipliedAlpha (alpha), 0.0f, t + h * 0.25f,
                                             (bright ? sky : sky.withAlpha (0.78f)).withMultipliedAlpha (alpha), 0.0f, t + h * 0.85f, false));
    g.setFont (f);
    g.drawText (label, bounds, juce::Justification::centred, true);
}

void LookAndFeel::drawButtonBackground (juce::Graphics& g, juce::Button& b, const juce::Colour&, bool over, bool down)
{
    if (b.getProperties().contains ("workspacetab"))
    {
        drawBeveledButton (g, b.getLocalBounds().toFloat(), b.getToggleState(), over, down, b.isEnabled(),
                           theme ? theme->accent() : accentBase, theme ? theme->panel().brighter (0.07f) : surfaceRaised);
        return;
    }

    const auto acc = theme ? theme->accent() : accentBase;
    const auto borderC = theme ? theme->border() : line;
    const auto borderStrong = theme ? theme->border().brighter (0.22f) : lineStrong;
    const auto raised = theme ? theme->panel().brighter (0.07f) : surfaceRaised;
    const float glowAmount = theme ? theme->glow() : 0.35f;

    auto r = b.getLocalBounds().toFloat().reduced (0.5f);
    const bool on = b.getToggleState();
    const bool primary = b.getProperties().contains ("primary");
    const bool outline = b.getProperties().contains ("outline");
    const bool isDanger = b.getProperties().contains ("danger");
    const auto semantic = b.getProperties().contains ("colour")
                              ? juce::Colour ((juce::uint32) (juce::int64) b.getProperties()["colour"])
                              : acc;
    const float alpha = b.isEnabled() ? 1.0f : 0.32f;

    juce::Colour fill = raised, border = borderC;
    if (primary)
    {
        fill = acc;
        border = acc.brighter (0.15f);
    }
    else if (outline)
    {
        // A bordered accent action: clear priority without competing with the solid play button.
        fill = acc.withAlpha (0.14f);
        border = acc.withAlpha (0.85f);
    }
    else if (isDanger)
    {
        fill = on ? ui::danger.withAlpha (0.18f) : raised;
        border = on ? ui::danger : borderC;
    }
    else if (on)
    {
        fill = semantic.withAlpha (0.14f);
        border = semantic.withAlpha (0.85f);
    }
    if (over && ! primary)
        fill = fill.brighter (0.07f);
    if (down)
        fill = fill.brighter (0.10f);

    if (on && glowAmount > 0.01f)
    {
        g.setColour (semantic.withAlpha (0.10f * glowAmount * alpha));
        g.fillRoundedRectangle (r.expanded (1.5f), 6.0f);
    }

    g.setColour (fill.withMultipliedAlpha (alpha));
    g.fillRoundedRectangle (r, 5.0f);
    g.setColour (border.withMultipliedAlpha (alpha));
    g.drawRoundedRectangle (r, 5.0f, on ? 1.4f : 1.0f);

    if (static_cast<bool> (b.getProperties()["mixed"]))
    {
        g.setColour (warn.withMultipliedAlpha (alpha));
        g.fillRoundedRectangle (r.withTop (r.getBottom() - 2.0f).reduced (3.0f, 0.0f), 1.0f);
    }

    if (b.hasKeyboardFocus (false))
    {
        g.setColour (acc.withAlpha (0.8f * alpha));
        g.drawRoundedRectangle (r.reduced (1.5f), 4.0f, 1.0f);
    }
    juce::ignoreUnused (borderStrong);
}

void LookAndFeel::drawButtonText (juce::Graphics& g, juce::TextButton& b, bool, bool)
{
    if (b.getProperties().contains ("workspacetab"))
    {
        drawSkyText (g, b.getButtonText(), b.getLocalBounds().reduced (6, 1), font (textSmall + 2.0f, true), b.getToggleState(), b.isEnabled());
        return;
    }
    const bool primary = b.getProperties().contains ("primary");
    const bool isDanger = b.getProperties().contains ("danger");
    const bool on = b.getToggleState();
    auto c = b.findColour (on ? juce::TextButton::textColourOnId : juce::TextButton::textColourOffId);
    if (primary)
        c = bgDeep;
    else if (b.getProperties().contains ("outline"))
        c = theme ? theme->accent() : accentBase;
    else if (isDanger && on)
        c = ui::danger;
    else if (on && b.getProperties().contains ("colour"))
        c = juce::Colour ((juce::uint32) (juce::int64) b.getProperties()["colour"]);
    g.setColour (c.withMultipliedAlpha (b.isEnabled() ? 1.0f : 0.4f));
    g.setFont (font (textSmall, primary || on));
    g.drawText (b.getButtonText(), b.getLocalBounds().reduced (6, 1), juce::Justification::centred, true);
}

void LookAndFeel::drawLinearSlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float, float,
                                    juce::Slider::SliderStyle style, juce::Slider& s)
{
    const auto acc = theme ? theme->accent() : accentBase;
    const auto borderC = theme ? theme->border() : line;
    const float glowAmount = theme ? theme->glow() : 0.35f;

    if (style == juce::Slider::LinearVertical || style == juce::Slider::LinearBarVertical)
    {
        // The channel fader: a narrow neon rail with a clear draggable cap and a unity notch.
        const float cx = (float) x + (float) w * 0.5f;
        const float railW = 4.0f;
        const auto c = s.getProperties().contains ("colour")
                           ? juce::Colour ((juce::uint32) (juce::int64) s.getProperties()["colour"])
                           : acc;
        const float alpha = s.isEnabled() ? 1.0f : 0.4f;
        const bool hot = s.isMouseOverOrDragging();
        const auto top = (float) y + 4.0f, bottom = (float) y + (float) h - 4.0f;

        g.setColour (borderC.withMultipliedAlpha (alpha));
        g.fillRoundedRectangle (cx - railW * 0.5f, top, railW, bottom - top, railW * 0.5f);

        g.setColour (c.withAlpha (0.85f * alpha));
        g.fillRoundedRectangle (cx - railW * 0.5f, juce::jmin (pos, bottom), railW,
                                std::abs (bottom - juce::jmin (pos, bottom)), railW * 0.5f);

        if (glowAmount > 0.01f)
        {
            g.setColour (c.withAlpha (0.16f * glowAmount * alpha));
            g.fillRoundedRectangle (cx - railW * 0.5f - 1.5f, juce::jmin (pos, bottom), railW + 3.0f,
                                    std::abs (bottom - juce::jmin (pos, bottom)), 3.0f);
        }

        const float capH = 7.0f;
        const auto capArea = juce::Rectangle<float> (cx - 9.0f, pos - capH * 0.5f, 18.0f, capH);
        g.setColour ((hot ? text : textMid).withMultipliedAlpha (alpha));
        g.fillRoundedRectangle (capArea, 2.5f);
        g.setColour (c.withMultipliedAlpha (alpha));
        g.drawLine (cx - 7.0f, pos, cx + 7.0f, pos, 1.2f);
        return;
    }

    if (style != juce::Slider::LinearHorizontal)
    {
        LookAndFeel_V4::drawLinearSlider (g, x, y, w, h, pos, 0, 0, style, s);
        return;
    }

    const auto track = juce::Rectangle<float> ((float) x, y + h * 0.5f - 2.0f, (float) w, 4.0f);
    g.setColour (borderC);
    g.fillRoundedRectangle (track, 2.0f);

    // A unity reference and quarter marks, so the level rail reads like hardware, not a scrollbar.
    if (s.getProperties().contains ("unity"))
    {
        for (int q = 1; q <= 4; ++q)
        {
            const float qx = (float) x + (float) w * (float) q / 4.0f;
            g.setColour ((q == 4 ? textMid : dim).withAlpha (q == 4 ? 0.65f : 0.35f));
            g.drawVerticalLine ((int) qx, track.getY() - 4.0f, track.getY() - 1.0f);
        }
    }
    const auto c = s.findColour (juce::Slider::trackColourId);
    g.setColour (c.withMultipliedAlpha (s.isEnabled() ? 1.0f : 0.35f));
    g.fillRoundedRectangle (track.withRight (pos), 2.0f);
    const auto cy = (float) y + h * 0.5f;

    if (glowAmount > 0.01f && s.isMouseOverOrDragging())
    {
        g.setColour (c.withAlpha (0.22f * glowAmount));
        g.fillEllipse (pos - 8.0f, cy - 8.0f, 16.0f, 16.0f);
    }
    g.setColour (text);
    g.fillEllipse (pos - 4.5f, cy - 4.5f, 9.0f, 9.0f);
    g.setColour (surfaceSunken);
    g.fillEllipse (pos - 2.2f, cy - 2.2f, 4.4f, 4.4f);
}

void LookAndFeel::drawComboBox (juce::Graphics& g, int w, int h, bool isButtonDown, int, int,
                                int, int, juce::ComboBox& box)
{
    const auto raised = theme ? theme->panel().brighter (0.07f) : surfaceRaised;
    const auto borderC = theme ? theme->border() : line;

    auto r = juce::Rectangle<float> (0.0f, 0.0f, (float) w, (float) h).reduced (0.5f);
    const bool hot = box.isMouseOverOrDragging() || isButtonDown;
    g.setColour ((hot ? raised.brighter (0.06f) : raised).withMultipliedAlpha (box.isEnabled() ? 1.0f : 0.4f));
    g.fillRoundedRectangle (r, 4.0f);
    g.setColour ((hot ? borderC.brighter (0.22f) : borderC).withMultipliedAlpha (box.isEnabled() ? 1.0f : 0.4f));
    g.drawRoundedRectangle (r, 4.0f, 1.0f);

    juce::Path arrow;
    const float cx = (float) w - 14.0f, cy = (float) h * 0.5f;
    arrow.addTriangle (cx - 4.0f, cy - 2.0f, cx + 4.0f, cy - 2.0f, cx, cy + 3.0f);
    g.setColour (dim);
    g.fillPath (arrow);
}

void LookAndFeel::drawDocumentWindowTitleBar (juce::DocumentWindow& window, juce::Graphics& g,
                                              int width, int height, int titleX, int titleWidth,
                                              const juce::Image*, bool leftAligned)
{
    g.fillAll (theme != nullptr ? theme->panel() : surface);
    g.setColour (theme != nullptr ? theme->border() : line);
    g.drawHorizontalLine (height - 1, 0.0f, (float) width);
    g.setColour (window.isActiveWindow() ? text : textMid);
    g.setFont (font (textSmall + 1.0f, true));
    g.drawText (window.getName(), juce::Rectangle<int> (titleX + 9, 0, juce::jmax (0, titleWidth - 18), height),
                leftAligned ? juce::Justification::centredLeft : juce::Justification::centred, true);
}

juce::Button* LookAndFeel::createDocumentWindowButton (int buttonType)
{
    if (buttonType != juce::DocumentWindow::closeButton)
        return LookAndFeel_V4::createDocumentWindowButton (buttonType);
    auto* close = new juce::ShapeButton ("Close", textMid, text, danger);
    juce::Path cross;
    cross.addLineSegment ({ 0.0f, 0.0f, 10.0f, 10.0f }, 1.4f);
    cross.addLineSegment ({ 10.0f, 0.0f, 0.0f, 10.0f }, 1.4f);
    close->setShape (cross, false, true, false);
    close->setBorderSize ({ 7, 7, 7, 7 });
    close->setTooltip ("Close and reattach bank");
    return close;
}

juce::Font LookAndFeel::getTextButtonFont (juce::TextButton&, int)
{
    return font (textSmall, true);
}
} // namespace ui
