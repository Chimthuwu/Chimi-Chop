#include "WaveformView.h"

using namespace chop;

namespace ui
{
namespace
{
// The waveform is the track on screen's: slices of the other tracks aren't on it.
chop::Pad shownPad (const FlayrChopProcessor& proc, int pad) { return proc.padOnScreen (pad) ? proc.getPad (pad) : chop::Pad {}; }

constexpr float flagHeight = 16.0f;
constexpr float rulerHeight = 22.0f;
constexpr float footerHeight = 18.0f;
} // namespace

//==============================================================================
Waveform::Waveform (FlayrChopProcessor& p) : proc (p)
{
    setWantsKeyboardFocus (true);
    setTitle ("Waveform and slice editor");
    setDescription ("Shift-drag to select a range. Alt-drag a slice to an empty pad. Enter auditions the selected slice."
                    " Shift and F10 opens actions at the playhead.");
}

Waveform::~Waveform()
{
    timerCallback();
}

void Waveform::timerCallback()
{
    stopTimer();
    if (auditionPad >= 0)
        proc.triggerPadFromUI (auditionPad, false);
    auditionPad = -1;
}

void Waveform::audition (int pad)
{
    if (! shownPad (proc, pad).hasCue())
        return;
    timerCallback();
    proc.select (pad, false);
    auditionPad = pad;
    proc.triggerPadFromUI (pad, true);
    startTimer (250);
}

void Waveform::clearRange()
{
    range = {};
    rangeAnchor = -1.0;
    invalidateBase();
}

void Waveform::assignRange (int pad)
{
    if (! hasRange())
        return;
    proc.assignSliceRange (pad, range.getStart(), range.getEnd());
    if (onSelectionChanged) onSelectionChanged();
}

bool Waveform::keyPressed (const juce::KeyPress& key)
{
    if (key.getKeyCode() == juce::KeyPress::F10Key && key.getModifiers().isShiftDown())
    {
        if (proc.hasSample())
            showMenu (proc.getPlayhead(), proc.selectedPad, false);
        return true;
    }
    if (key.getKeyCode() == juce::KeyPress::returnKey && shownPad (proc, proc.selectedPad).hasCue())
    {
        if (! isTimerRunning())
            audition (proc.selectedPad);
        return true;
    }
    if (key == juce::KeyPress::escapeKey && (hasRange() || rangeAnchor >= 0.0))
    {
        clearRange();
        if (onSelectionChanged) onSelectionChanged();
        return true;
    }
    return false;
}

double Waveform::timeAt (float x) const { return viewStart + (double) x / juce::jmax (1, getWidth()) * viewLen; }
float Waveform::xAt (double t) const { return (float) ((t - viewStart) / juce::jmax (1e-9, viewLen) * getWidth()); }

void Waveform::resetView()
{
    viewStart = 0.0;
    viewLen = proc.getSample() ? proc.getSample()->lengthSec() : 0.0;
    invalidateBase();
    if (onViewChanged) onViewChanged();
    repaint();
}

void Waveform::clampView()
{
    const auto* s = proc.getSample();
    if (s == nullptr)
        return;
    const double len = s->lengthSec();
    viewLen = juce::jlimit (juce::jmin (0.05, len), len, viewLen);
    viewStart = juce::jlimit (0.0, juce::jmax (0.0, len - viewLen), viewStart);
}

void Waveform::zoomAround (double t, double factor)
{
    const double frac = (t - viewStart) / juce::jmax (1e-9, viewLen);
    viewLen *= factor;
    clampView();
    viewStart = t - frac * viewLen;
    clampView();
    invalidateBase();
    if (onViewChanged) onViewChanged();
    repaint();
}

void Waveform::invalidateBase()
{
    baseValid = false;
    repaint();
}

void Waveform::setStemView (bool shouldShowStems)
{
    if (stemView == shouldShowStems)
        return;
    stemView = shouldShowStems;
    invalidateBase();
}

int Waveform::flagAt (juce::Point<float> p) const
{
    int best = -1;
    float bestD = 1e9f;
    for (int i = 0; i < kNumPads; ++i)
    {
        const auto pad = shownPad (proc, i);
        if (! pad.hasCue())
            continue;
        const float x = xAt (pad.cue);
        const bool inBank = i / kPadsPerBank == proc.bank;
        float d = 1e9f;
        if (p.y <= rulerHeight && p.x >= x - 3.0f && p.x <= x + 26.0f)
            d = std::abs (p.x - (x + 11.0f)) * 0.5f;
        else if (std::abs (p.x - x) <= 5.0f)
            d = std::abs (p.x - x);
        if (! inBank && i != proc.selectedPad)
            d += 3.0f;
        if (d < bestD)
        {
            bestD = d;
            best = i;
        }
    }
    return best;
}

int Waveform::endHandleAt (juce::Point<float> p) const
{
    if (p.y < (float) getHeight() - 20.0f)
        return -1;
    for (int i : proc.getSelection())
    {
        if (! shownPad (proc, i).hasCue())
            continue;
        const float x = xAt (proc.padEnd (i));
        if (p.x >= x - 14.0f && p.x <= x + 4.0f)
            return i;
    }
    return -1;
}

void Waveform::drawCueFlags (juce::Graphics& g, bool inBankPass)
{
    const int sel = proc.selectedPad;
    for (int i = 0; i < kNumPads; ++i)
    {
        const bool inBank = i / kPadsPerBank == proc.bank;
        const bool active = i == sel || proc.isSelected (i);
        if ((inBank || active) != inBankPass)
            continue;
        auto pad = shownPad (proc, i);
        if (i == draggingPad)
            pad.cue = dragTime;
        if (! pad.hasCue())
            continue;
        const float x = xAt (pad.cue);
        if (x < -30.0f || x > getWidth() + 2.0f)
            continue;

        const auto tint = proc.theme.padColour (i);
        const float a = active ? 1.0f : (inBank ? 0.55f : 0.16f);

        g.setColour (tint.withAlpha (active ? 0.95f : (inBank ? 0.55f : 0.22f)));
        g.fillRect (x, 0.0f, active ? 1.8f : 1.0f, (float) getHeight());

        if (! (inBank || active))
            continue;

        const juce::Rectangle<float> flag (x, 3.0f, 24.0f, flagHeight);
        if (active)
        {
            g.setColour (proc.theme.accent());
            g.fillRoundedRectangle (flag, 3.0f);
            g.setColour (bgDeep);
        }
        else
        {
            g.setColour (surfaceRaised);
            g.fillRoundedRectangle (flag, 3.0f);
            g.setColour ((i == hoverFlag) ? text : tint.withAlpha (a));
            g.drawRoundedRectangle (flag.reduced (0.5f), 3.0f, 1.0f);
        }
        g.setFont (font (9.5f, true));
        g.drawText (padLabel (i), flag, juce::Justification::centred, false);
    }
}

void Waveform::paintBase (juce::Graphics& g)
{
    const auto b = getLocalBounds().toFloat();
    g.setColour (surfaceSunken);
    g.fillRoundedRectangle (b, 7.0f);
    g.setColour (lineSoft);
    g.drawRoundedRectangle (b.reduced (0.5f), 7.0f, 1.0f);

    const auto* s = proc.getSample();
    if (s == nullptr || viewLen <= 0.0)
    {
        const bool missing = proc.isFileMissing();
        g.setColour (missing ? warn : textMid);
        g.setFont (font (15.0f, true));
        g.drawText (missing ? "Missing: " + proc.getMissingFile().getFileName()
                            : "Drop a track here, or press LOAD",
                    getLocalBounds().withTrimmedBottom (20), juce::Justification::centred);
        g.setColour (dim);
        g.setFont (font (textSmall));
        g.drawText (missing ? "Drop the file here to relink"
                            : "WAV   AIFF   FLAC   MP3   M4A",
                    getLocalBounds().withTrimmedTop (getHeight() / 2 + 12), juce::Justification::centred);
        return;
    }

    const float h = b.getHeight();
    const float top = rulerHeight;
    const float bottom = h - footerHeight;
    const float mid = top + (bottom - top) * 0.5f;
    const float displayGain = waveformDisplayGain (s->overview.mn, s->overview.mx);
    const float amp = ((bottom - top) * 0.5f - 2.0f) * displayGain;

    const int sel = proc.selectedPad;
    const auto selection = proc.getSelection();

    // Selected slices sit behind the waveform, tinted only enough to read as a region.
    for (int i : selection)
    {
        const auto p = shownPad (proc, i);
        if (! p.hasCue())
            continue;
        const double endT = i == draggingEnd ? dragTime : proc.padEnd (i);
        const float x0 = xAt (i == draggingPad ? dragTime : p.cue), x1 = xAt (endT);
        const bool primary = i == sel;
        g.setColour (proc.theme.padColour (i).withAlpha (primary ? 0.17f : 0.10f));
        g.fillRect (juce::Rectangle<float> (x0, top, x1 - x0, bottom - top));
        if (primary)
        {
            g.setColour (proc.theme.accent().withAlpha (0.7f));
            g.drawVerticalLine ((int) x0, top, bottom);
            g.drawVerticalLine ((int) x1, top, bottom);
        }
    }

    // Beat grid, with bars clearly brighter than beats.
    const double bpm = proc.getSampleBpm();
    if (bpm > 0)
    {
        const double beat = 60.0 / bpm;
        const double first = s->analysis.firstBeatSec;
        const double pxPerBeat = beat / viewLen * getWidth();
        if (pxPerBeat > 5.0)
        {
            const int k0 = (int) std::floor ((viewStart - first) / beat);
            for (int k = k0; first + k * beat < viewStart + viewLen; ++k)
            {
                const float x = xAt (first + k * beat);
                const bool bar = (k % 4) == 0;
                g.setColour (bar ? lineStrong.withAlpha (0.75f) : line.withAlpha (0.5f));
                g.drawVerticalLine ((int) x, top, bottom);
            }
        }
    }

    // Waveform. Monochrome body with a faint proc.theme.accent() lift on the loudest material keeps the surface
    // calm while still reading as audio.
    const auto& ov = s->overview;
    const int buckets = (int) ov.mx.size();
    const double len = s->lengthSec();
    const auto& L = s->original->l;
    const auto& R = s->original->r;
    const int total = s->original->size();
    // STEMS: one lane per separated stem, drawn from its own precomputed envelope. Muted stems are
    // dimmed, soloed stems lifted, and the time axis, grid and cues stay shared with the mix view.
    const auto* src = proc.getSource();
    const int lanes = src != nullptr ? juce::jmin ((int) src->stemEnvelopes.size(), proc.numStems()) : 0;
    const bool showStems = stemView && lanes > 0;
    if (showStems)
    {
        const float laneH = (bottom - top) / (float) lanes;
        const float glowAmount = proc.theme.glow();
        const double stemLen = juce::jmax (1e-9, src->lengthSec());

        for (int i = 0; i < lanes; ++i)
        {
            const auto& env = src->stemEnvelopes[(size_t) i];
            const int nb = (int) env.mx.size();
            const auto laneTop = top + laneH * (float) i;
            const float laneMid = laneTop + laneH * 0.5f;
            const float laneAmp = laneH * 0.42f * displayGain;
            const auto laneColour = proc.theme.stemColour (proc.getStemNames()[i], i);
            const bool muted = proc.apvts.getRawParameterValue (FlayrChopProcessor::stemMuteId (i))->load() > 0.5f;
            const bool solo = proc.apvts.getRawParameterValue (FlayrChopProcessor::stemSoloId (i))->load() > 0.5f;

            g.setColour (surfaceRaised.withAlpha (muted ? 0.10f : 0.16f + (i % 2) * 0.05f));
            g.fillRect (juce::Rectangle<float> (0.0f, laneTop, (float) getWidth(), laneH));
            g.setColour (proc.theme.borderSoft());
            g.drawHorizontalLine ((int) laneTop, 0.0f, (float) getWidth());

            for (int x = 0; x < getWidth() && nb > 0; ++x)
            {
                const double t0 = timeAt ((float) x), t1 = timeAt ((float) x + 1.0f);
                if (t1 <= 0.0 || t0 >= stemLen)
                    continue;
                const int b0 = juce::jlimit (0, nb - 1, (int) (t0 / stemLen * nb));
                const int b1 = juce::jlimit (b0 + 1, nb, (int) (t1 / stemLen * nb) + 1);
                float mn = 0.0f, mx = 0.0f;
                for (int k = b0; k < b1; ++k)
                {
                    mn = juce::jmin (mn, env.mn[(size_t) k]);
                    mx = juce::jmax (mx, env.mx[(size_t) k]);
                }
                const float peak = juce::jlimit (0.0f, 1.0f, juce::jmax (std::abs (mn), std::abs (mx)));
                auto c = laneColour.interpolatedWith (
                    proc.theme.waveformAt ((float) x / juce::jmax (1.0f, (float) getWidth() - 1.0f)), 0.24f);
                if (solo)
                    c = c.brighter (0.18f);
                const float y0 = laneMid - mx * laneAmp, y1 = laneMid - mn * laneAmp;
                const float hgt = juce::jmax (1.0f, y1 - y0);
                if (glowAmount > 0.01f && ! muted)
                {
                    g.setColour (c.withAlpha ((0.05f + 0.15f * peak) * glowAmount));
                    g.fillRect ((float) x - 1.0f, y0, 3.0f, hgt);
                }
                g.setColour (c.withAlpha (muted ? 0.24f : 0.45f + 0.45f * peak));
                g.fillRect ((float) x, y0, 1.0f, hgt);
            }

            // A small dark pill keeps the lane name legible wherever the audio is loudest.
            const auto nameArea = juce::Rectangle<int> (7, (int) (laneTop + laneH * 0.5f) - 6, 62, 12);
            g.setColour (surfaceSunken.withAlpha (0.75f));
            g.fillRoundedRectangle (nameArea.toFloat(), 2.0f);
            g.setColour (laneColour.withAlpha (muted ? 0.55f : 0.95f));
            g.setFont (font (8.5f, true));
            g.drawText (proc.getStemNames()[i].toUpperCase(), nameArea.reduced (4, 0),
                        juce::Justification::centredLeft, false);
        }
    }
    else
    {
    // One gradient lookup table per cached rebuild; the per-pixel loop only indexes it.
    const auto lut = proc.theme.waveformLut (512);
    for (int x = 0; x < getWidth(); ++x)
    {
        const double t0 = timeAt ((float) x), t1 = timeAt ((float) x + 1.0f);
        if (t1 < 0 || t0 > len)
            continue;
        const int bk = juce::jlimit (0, buckets - 1, (int) (t0 / len * buckets));
        float mn = 0.0f, mx = 0.0f;
        const double samplesPerPx = (t1 - t0) * s->fileRate;
        if (samplesPerPx * buckets > total * 1.0)
        {
            const int bk1 = juce::jlimit (bk, buckets - 1, (int) (t1 / len * buckets));
            for (int k = bk; k <= bk1; ++k)
            {
                mn = juce::jmin (mn, ov.mn[(size_t) k]);
                mx = juce::jmax (mx, ov.mx[(size_t) k]);
            }
        }
        else
        {
            const int a = juce::jlimit (0, total - 1, (int) (t0 * s->fileRate));
            const int e = juce::jlimit (a + 1, total, (int) (t1 * s->fileRate) + 1);
            mn = 1.0f, mx = -1.0f;
            const int step = juce::jmax (1, (e - a) / 64);
            for (int i = a; i < e; i += step)
            {
                const float v = 0.5f * (L[(size_t) i] + R[(size_t) i]);
                mn = juce::jmin (mn, v);
                mx = juce::jmax (mx, v);
            }
        }
        const float peak = juce::jlimit (0.0f, 1.0f, juce::jmax (std::abs (mn), std::abs (mx)));
        const auto lutIndex = juce::jlimit (0, 511, (int) ((float) x / juce::jmax (1.0f, (float) getWidth() - 1.0f) * 511.0f));
        const auto c = lut[(size_t) lutIndex].interpolatedWith (juce::Colours::white, 0.22f * peak);
        const float y0 = mid - juce::jlimit (0.0f, 1.0f, mx) * amp, y1 = mid - juce::jlimit (-1.0f, 0.0f, mn) * amp;
        const float hgt = juce::jmax (1.0f, y1 - y0);
        const float glowAmount = proc.theme.glow();
        if (glowAmount > 0.01f)
        {
            // Restrained halo: one wider, much fainter bar behind the column. No blur passes.
            g.setColour (c.withAlpha ((0.05f + 0.18f * peak) * glowAmount));
            g.fillRect ((float) x - 1.0f, y0, 3.0f, hgt);
        }
        g.setColour (c.withAlpha (0.40f + 0.50f * peak));
        g.fillRect ((float) x, y0, 1.0f, hgt);
    }

    g.setColour (proc.theme.border().withAlpha (0.7f));
    g.drawHorizontalLine ((int) mid, top, bottom);
    }

    // Transient candidates: quiet ticks, strong hits slightly brighter.
    const auto& onsets = s->analysis.onsetsSec;
    const auto& strengths = s->analysis.onsetStrength;
    for (size_t i = 0; i < onsets.size(); ++i)
    {
        const float x = xAt (onsets[i]);
        if (x < 0.0f || x > (float) getWidth())
            continue;
        const float strength = i < strengths.size() ? juce::jlimit (0.0f, 1.0f, strengths[i]) : 0.5f;
        g.setColour (proc.theme.accent().withAlpha (0.12f + 0.30f * strength));
        const float tick = 2.0f + 5.0f * strength;
        g.fillRect (x, top, 1.0f, tick);
    }

    drawCueFlags (g, false);
    drawCueFlags (g, true);

    if (hasRange())
    {
        const float w = b.getWidth();
        const float left = juce::jlimit (0.0f, w, xAt (range.getStart()));
        const float right = juce::jlimit (0.0f, w, xAt (range.getEnd()));
        g.setColour (text.withAlpha (0.12f));
        g.fillRect (left, top, right - left, bottom - top);
        g.setColour (text.withAlpha (0.8f));
        if (left > 0.0f)
            g.fillRect (left, top, 1.0f, bottom - top);
        if (right < w)
            g.fillRect (right, top, 1.0f, bottom - top);
    }

    // Slice end handles.
    for (int i : selection)
    {
        if (! shownPad (proc, i).hasCue())
            continue;
        const float x = xAt (i == draggingEnd ? dragTime : proc.padEnd (i));
        const bool explicitEnd = shownPad (proc, i).end >= 0.0;
        juce::Path tab;
        tab.addTriangle (x, bottom, x, h, x - 11.0f, h);
        g.setColour ((i == sel ? proc.theme.accent() : proc.theme.padColour (i)).withAlpha (explicitEnd ? 0.95f : 0.55f));
        g.fillPath (tab);
        g.fillRect (x - 1.0f, top, 1.0f, h - top);
    }

    g.setColour (dim);
    g.setFont (monoFont (9.5f));
    g.drawText (timeString (viewStart) + "  -  " + timeString (viewStart + viewLen),
                getLocalBounds().removeFromBottom (16).reduced (8, 0), juce::Justification::bottomRight);
    g.setFont (font (9.0f, true));
    g.setColour (dim.withAlpha (0.8f));
    auto footer = getLocalBounds().removeFromBottom (16).reduced (8, 0);
    g.drawText ("BARS", footer, juce::Justification::bottomLeft);
    g.drawText (hasRange() ? "RANGE  " + timeString (range.getStart()) + " - " + timeString (range.getEnd())
                           : juce::String ("Shift-drag to select a range  /  Alt-drag to copy a slice"),
                footer, juce::Justification::centred);
}

void Waveform::rebuildCacheIfNeeded()
{
    if (baseValid && base.isValid() && base.getWidth() == getWidth() && base.getHeight() == getHeight())
        return;
    if (getWidth() <= 0 || getHeight() <= 0)
        return;
    base = juce::Image (juce::Image::ARGB, getWidth(), getHeight(), true);
    juce::Graphics ig (base);
    paintBase (ig);
    baseValid = true;
}

void Waveform::paint (juce::Graphics& g)
{
    rebuildCacheIfNeeded();
    if (base.isValid())
        g.drawImageAt (base, 0, 0);

    const auto* s = proc.getSample();
    if (s == nullptr || viewLen <= 0.0)
        return;

    const float h = (float) getHeight();
    const float top = rulerHeight;
    const float bottom = h - footerHeight;

    // Other pads still ringing (poly mode): thin lines. The followed voice is the playhead.
    const int followed = proc.isPlaying() ? -1 : proc.sampler.followVoice.load();
    for (size_t i = 0; i < dynamicVoices.size(); ++i)
    {
        const auto& [pad, t] = dynamicVoices[i];
        if (pad < 0 || (int) i == followed)
            continue;
        const float x = xAt (t);
        if (x < -2.0f || x > (float) getWidth() + 2.0f)
            continue;
        g.setColour (text.withAlpha (0.55f));
        g.fillRect (x - 0.5f, top, 1.0f, bottom - top);
    }

    if (dynamicTransport >= 0.0)
    {
        const float x = xAt (dynamicTransport);
        if (x >= -8.0f && x <= (float) getWidth() + 8.0f)
        {
            g.setColour (proc.theme.accent());
            g.fillRect (x - 1.0f, 0.0f, 2.0f, h);
            juce::Path head;
            head.addTriangle (x - 5.0f, 0.0f, x + 5.0f, 0.0f, x, 7.0f);
            g.fillPath (head);
        }
    }
}

void Waveform::repaintAt (double seconds, float halfWidth)
{
    if (viewLen <= 0.0 || getWidth() <= 0)
        return;
    const float x = xAt (seconds);
    if (x < -halfWidth || x > (float) getWidth() + halfWidth)
        return;
    repaint ((int) std::floor (x - halfWidth), 0, (int) std::ceil (halfWidth * 2.0f) + 2, getHeight());
}

void Waveform::updateTransport (double seconds, const std::vector<std::pair<int, double>>& voices)
{
    if (seconds == dynamicTransport && voices == dynamicVoices)
        return;

    // Repaint only the old and new playhead / voice columns.
    repaintAt (dynamicTransport, 6.0f);
    for (const auto& v : dynamicVoices)
        repaintAt (v.second, 2.0f);

    dynamicTransport = seconds;
    dynamicVoices = voices;

    repaintAt (dynamicTransport, 6.0f);
    for (const auto& v : dynamicVoices)
        repaintAt (v.second, 2.0f);
}

//==============================================================================
void Waveform::mouseMove (const juce::MouseEvent& e)
{
    const int f = flagAt (e.position);
    const int h = endHandleAt (e.position);
    if (f != hoverFlag)
    {
        hoverFlag = f;
        invalidateBase();
    }
    setMouseCursor (f >= 0 || h >= 0 ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::NormalCursor);
}

void Waveform::showMenu (double t, int target, bool atPointer)
{
    const int sel = target >= 0 ? target : proc.selectedPad;
    const auto slice = shownPad (proc, sel);
    if (target >= 0 && slice.hasCue())
    {
        proc.select (sel, false, true);
    }

    juce::PopupMenu m;
    const int empty = proc.firstEmptyPad (proc.bank);
    if (target >= 0 && slice.hasCue())
    {
        m.addItem (7, "Reverse " + padLabel (sel) + " (R for selection)", true, slice.reverse);
        m.addItem (8, "Audition " + padLabel (sel));
        m.addSeparator();
    }
    m.addItem (1, empty >= 0 ? "Add cue here (" + padLabel (empty) + ")" : "Add cue (all pads used)", empty >= 0);
    if (slice.hasCue())
        m.addItem (2, "Move " + padLabel (sel) + " cue here");
    if (slice.hasCue())
        m.addItem (3, "Set " + padLabel (sel) + " end here", t > slice.cue);
    if (slice.end >= 0.0)
        m.addItem (4, "Clear " + padLabel (sel) + " end");
    m.addSeparator();
    m.addItem (9, "Mark range start here");
    m.addItem (10, "Mark range end here", rangeAnchor >= 0.0);
    m.addItem (11, "Clear range", hasRange() || rangeAnchor >= 0.0);
    m.addItem (5, "Zoom to fit");
    m.addSeparator();
    m.addItem (6, "Delete " + padLabel (sel), slice.hasCue());

    auto options = juce::PopupMenu::Options().withTargetComponent (this);
    if (atPointer)
        options = options.withMousePosition();
    m.showMenuAsync (options, [wave = juce::Component::SafePointer<Waveform> (this),
                               sampleId = proc.getSample(), t, sel, empty] (int r) {
        if (wave == nullptr || r == 0 || wave->proc.getSample() != sampleId)
            return;
        auto& proc = wave->proc;
        if (r == 1 && empty >= 0 && ! proc.getPad (empty).hasCue())
        {
            proc.setCue (empty, t);
            proc.select (empty, false);
        }
        // The menu may have been open a while: re-check the target before touching it.
        const auto current = proc.getPad (sel);
        if (r == 2 && current.hasCue()) proc.setCue (sel, t);
        if (r == 3 && current.hasCue() && t > current.cue) proc.setEnd (sel, t);
        if (r == 4 && current.hasCue() && current.end >= 0.0) proc.setEnd (sel, -1.0);
        if (r == 5) wave->resetView();
        if (r == 6) proc.deletePads ({ sel });
        if (r == 7) proc.reverseSlices ({ sel });
        if (r == 8) wave->audition (sel);
        if (r == 9) { wave->clearRange(); wave->rangeAnchor = t; }
        if (r == 10) wave->range = { juce::jmin (wave->rangeAnchor, t), juce::jmax (wave->rangeAnchor, t) };
        if (r == 11) wave->clearRange();
        if (wave->onSelectionChanged) wave->onSelectionChanged();
        wave->invalidateBase();
    });
}

void Waveform::mouseDown (const juce::MouseEvent& e)
{
    if (! proc.hasSample())
        return;
    grabKeyboardFocus();
    const double t = juce::jlimit (0.0, proc.getSample()->lengthSec(), timeAt (e.position.x));
    const int flag = flagAt (e.position);
    const int target = flag >= 0 ? flag : proc.padAtTime (t);
    if (e.mods.isPopupMenu())
    {
        showMenu (t, target, true);
        return;
    }
    if (! e.mods.isLeftButtonDown())
        return;
    if (e.mods.isAltDown() && target >= 0)
    {
        copyingPad = target;
        movedSinceDown = false;
        return;
    }

    downTime = t;
    movedSinceDown = false;
    creating = false;
    draggingEnd = endHandleAt (e.position);
    draggingPad = draggingEnd >= 0 ? -1 : flag;
    selectingRange = e.mods.isShiftDown() && draggingPad < 0 && draggingEnd < 0;
    if (draggingEnd >= 0)
    {
        dragTime = proc.padEnd (draggingEnd);
        proc.select (draggingEnd, false, true);
        if (onSelectionChanged) onSelectionChanged();
        return;
    }
    if (draggingPad >= 0)
    {
        dragTime = shownPad (proc, draggingPad).cue;
        proc.select (draggingPad, e.mods.isShiftDown());
        if (onSelectionChanged) onSelectionChanged();
        invalidateBase();
    }
}

void Waveform::mouseDrag (const juce::MouseEvent& e)
{
    if (! proc.hasSample() || e.mods.isPopupMenu() || ! e.mods.isLeftButtonDown())
        return;
    if (e.getDistanceFromDragStart() > 3)
        movedSinceDown = true;
    const double t = juce::jlimit (0.0, proc.getSample()->lengthSec(), timeAt (e.position.x));

    if (copyingPad >= 0)
    {
        const int pad = findDropTarget ? findDropTarget (e.getScreenPosition()) : -1;
        if (onHoverPad) onHoverPad (pad >= 0 && ! proc.getPad (pad).hasCue() ? pad : -1);
        return;
    }
    if (selectingRange)
    {
        if (movedSinceDown)
        {
            rangeAnchor = downTime;
            range = { juce::jmin (downTime, t), juce::jmax (downTime, t) };
            invalidateBase();
        }
        return;
    }

    if (draggingEnd >= 0 || draggingPad >= 0)
    {
        if (dragTime != t)
        {
            dragTime = t;
            invalidateBase();
        }
        return;
    }
    // Dragging empty waveform pulls out a new cue on the next free pad.
    if (movedSinceDown && ! creating)
    {
        const int empty = proc.firstEmptyPad (proc.bank);
        if (empty >= 0)
        {
            creating = true;
            draggingPad = empty;
            proc.setCue (empty, downTime);
            proc.select (empty, false);
            dragTime = t;
            if (onSelectionChanged) onSelectionChanged();
            invalidateBase();
        }
    }
}

void Waveform::mouseUp (const juce::MouseEvent& e)
{
    if (e.mods.isPopupMenu())
        return;
    if (copyingPad >= 0)
    {
        const int source = std::exchange (copyingPad, -1);
        const int pad = movedSinceDown && findDropTarget ? findDropTarget (e.getScreenPosition()) : -1;
        if (onHoverPad) onHoverPad (-1);
        if (pad >= 0 && ! proc.getPad (pad).hasCue() && proc.getPad (source).hasCue())
        {
            auto slice = proc.getPad (source);
            slice.end = proc.padEnd (source);
            proc.setPad (pad, slice, "Copy waveform slice");
            proc.select (pad, false);
            if (onSelectionChanged) onSelectionChanged();
        }
        else if (! movedSinceDown)
            audition (source);
        return;
    }
    if (selectingRange)
    {
        selectingRange = false;
        if (movedSinceDown)
        {
            if (onSelectionChanged) onSelectionChanged();
            return;
        }
    }
    if (draggingEnd >= 0)
    {
        if (movedSinceDown)
            proc.setEnd (draggingEnd, dragTime);
        draggingEnd = -1;
    }
    else if (draggingPad >= 0)
    {
        if (movedSinceDown || creating)
            proc.setCue (draggingPad, dragTime);
        draggingPad = -1;
    }
    else if (! movedSinceDown && proc.getSample() != nullptr && ! e.mods.isPopupMenu())
    {
        // A plain click moves the playhead there (and the music, if it's playing).
        proc.setPlayhead (downTime);
        const int p = proc.padAtTime (downTime);
        if (p >= 0 && ! e.mods.isShiftDown())
        {
            proc.select (p, false);
        }
        if (onSelectionChanged) onSelectionChanged();
    }
    creating = false;
    invalidateBase();
}

void Waveform::mouseDoubleClick (const juce::MouseEvent& e)
{
    if (proc.getSample() == nullptr || e.mods.isPopupMenu() || e.mods.isShiftDown() || e.mods.isAltDown()
        || flagAt (e.position) >= 0)
        return;
    const int empty = proc.firstEmptyPad (proc.bank);
    if (empty < 0)
        return;
    proc.setCue (empty, timeAt (e.position.x));
    proc.select (empty, false);
    if (onSelectionChanged) onSelectionChanged();
    invalidateBase();
}

void Waveform::mouseWheelMove (const juce::MouseEvent& e, const juce::MouseWheelDetails& w)
{
    if (proc.getSample() == nullptr)
        return;
    if (std::abs (w.deltaX) > std::abs (w.deltaY) || e.mods.isShiftDown())
    {
        const float d = std::abs (w.deltaX) > std::abs (w.deltaY) ? w.deltaX : w.deltaY;
        viewStart -= d * viewLen * 0.5;
        clampView();
        invalidateBase();
        if (onViewChanged) onViewChanged();
        repaint();
        return;
    }
    zoomAround (timeAt (e.position.x), std::pow (0.5, w.deltaY * 2.0));
}

void Waveform::mouseMagnify (const juce::MouseEvent& e, float scale)
{
    if (proc.getSample() != nullptr && scale > 0.0f)
        zoomAround (timeAt (e.position.x), 1.0 / scale);
}

//==============================================================================
void Overview::invalidateBase()
{
    baseValid = false;
    repaint();
}

void Overview::paintBase (juce::Graphics& g)
{
    const auto b = getLocalBounds().toFloat();
    g.setColour (surfaceSunken);
    g.fillRoundedRectangle (b, 5.0f);
    g.setColour (lineSoft);
    g.drawRoundedRectangle (b.reduced (0.5f), 5.0f, 1.0f);

    const auto* s = proc.getSample();
    if (s == nullptr)
        return;
    const auto& ov = s->overview;
    const int n = (int) ov.mx.size();
    const float mid = b.getCentreY(), amp = b.getHeight() * 0.42f;
    g.setColour (dim.withAlpha (0.65f));
    for (int x = 0; x < getWidth(); ++x)
    {
        const int a = x * n / getWidth(), e = juce::jmax (a + 1, (x + 1) * n / getWidth());
        float mn = 0, mx = 0;
        for (int k = a; k < e && k < n; ++k)
        {
            mn = juce::jmin (mn, ov.mn[(size_t) k]);
            mx = juce::jmax (mx, ov.mx[(size_t) k]);
        }
        g.fillRect ((float) x, mid - mx * amp, 1.0f, juce::jmax (1.0f, (mx - mn) * amp));
    }
    const double len = s->lengthSec();
    for (int i = 0; i < kNumPads; ++i)
    {
        const auto p = shownPad (proc, i);
        if (! p.hasCue())
            continue;
        const bool inBank = i / kPadsPerBank == proc.bank;
        g.setColour (proc.theme.padColour (i).withAlpha (inBank ? 0.8f : 0.22f));
        g.fillRect ((float) (p.cue / len * getWidth()), 0.0f, 1.0f, b.getHeight());
    }
    const float x0 = (float) (wave.viewStart / len * getWidth()), w = (float) (wave.viewLen / len * getWidth());
    g.setColour (proc.theme.accent().withAlpha (0.07f));
    g.fillRect (x0, 0.0f, w, b.getHeight());
    g.setColour (proc.theme.accent().withAlpha (0.55f));
    g.drawRect (x0, 0.0f, juce::jmax (3.0f, w), b.getHeight(), 1.0f);
}

void Overview::paint (juce::Graphics& g)
{
    if (! baseValid || ! base.isValid() || base.getWidth() != getWidth() || base.getHeight() != getHeight())
    {
        if (getWidth() <= 0 || getHeight() <= 0)
            return;
        base = juce::Image (juce::Image::ARGB, getWidth(), getHeight(), true);
        juce::Graphics ig (base);
        paintBase (ig);
        baseValid = true;
    }
    g.drawImageAt (base, 0, 0);

    const auto* s = proc.getSample();
    if (s == nullptr)
        return;
    const double len = juce::jmax (1e-9, s->lengthSec());
    const float h = (float) getHeight();
    const int followed = proc.isPlaying() ? -1 : proc.sampler.followVoice.load();
    for (size_t i = 0; i < dynamicVoices.size(); ++i)
    {
        if (dynamicVoices[i].first < 0 || (int) i == followed)
            continue;
        g.setColour (text.withAlpha (0.55f));
        g.fillRect ((float) (dynamicVoices[i].second / len * getWidth()), 0.0f, 1.0f, h);
    }
    if (dynamicTransport >= 0.0)
    {
        g.setColour (proc.theme.accent());
        g.fillRect ((float) (dynamicTransport / len * getWidth()) - 0.5f, 0.0f, 2.0f, h);
    }
}

void Overview::repaintAt (double seconds, float halfWidth)
{
    const auto* s = proc.getSample();
    if (s == nullptr || getWidth() <= 0)
        return;
    const float x = (float) (seconds / juce::jmax (1e-9, s->lengthSec()) * getWidth());
    if (x < -halfWidth || x > (float) getWidth() + halfWidth)
        return;
    repaint ((int) std::floor (x - halfWidth), 0, (int) std::ceil (halfWidth * 2.0f) + 2, getHeight());
}

void Overview::updateTransport (double seconds, const std::vector<std::pair<int, double>>& voices)
{
    if (seconds == dynamicTransport && voices == dynamicVoices)
        return;
    repaintAt (dynamicTransport, 3.0f);
    for (const auto& v : dynamicVoices)
        repaintAt (v.second, 2.0f);
    dynamicTransport = seconds;
    dynamicVoices = voices;
    repaintAt (dynamicTransport, 3.0f);
    for (const auto& v : dynamicVoices)
        repaintAt (v.second, 2.0f);
}

void Overview::moveTo (float x)
{
    const auto* s = proc.getSample();
    if (s == nullptr)
        return;
    wave.viewStart = x / juce::jmax (1, getWidth()) * s->lengthSec() - wave.viewLen * 0.5;
    wave.viewStart = juce::jlimit (0.0, juce::jmax (0.0, s->lengthSec() - wave.viewLen), wave.viewStart);
    wave.invalidateBase();
    invalidateBase();
}
} // namespace ui
