#include "TransportBar.h"
#include <ChimChopsAssets.h>

using namespace chop;

namespace ui
{
namespace
{
// The master volume slider shown in a call-out from the header: the same "volume" parameter as the
// GLOBAL knob, so it automates and saves identically.
constexpr int edgePad = 14;
constexpr int logoWidth = 92;
constexpr int playWidth = 88;
constexpr int engineWidth = 84;
}

TransportBar::TransportBar (FlayrChopProcessor& p) : proc (p)
{
    logo.setImage (juce::ImageCache::getFromMemory (ChimChopsAssets::chimchopslogo_png,
                                                  ChimChopsAssets::chimchopslogo_pngSize));
    logo.setTitle ("ChimiChop");
    logo.setInterceptsMouseClicks (false, false);
    addAndMakeVisible (logo);

    addAndMakeVisible (loadBtn);
    loadBtn.onClick = [this] { if (onLoad) onLoad(); };
    loadBtn.setTooltip ("Load a track to chop, in place of this one");

    addAndMakeVisible (archiveBtn);
    archiveBtn.getProperties().set ("outline", true);
    archiveBtn.setClickingTogglesState (false); // the editor owns the state so the button can also be closed elsewhere
    archiveBtn.onClick = [this] { if (onYouTube) onYouTube(); };
    archiveBtn.setTooltip ("Load a track from the Internet Archive: browse, pick a recording, grab its audio");
    addAndMakeVisible (exportBtn);
    exportBtn.getProperties().set ("outline", true);
    exportBtn.onClick = [this] { if (onExport) onExport(); };
    exportBtn.setTooltip ("Export the track, its stems or a bank of slices");
    addAndMakeVisible (kitBtn);
    kitBtn.onClick = [this] { if (onKit) onKit(); };
    kitBtn.setTooltip ("Kits: save or load a pad layout, reset the MIDI note map");

    addAndMakeVisible (playBtn);
    playBtn.getProperties().set ("primary", true);
    playBtn.setClickingTogglesState (false);
    playBtn.setTooltip ("Play or stop the chopped result (space)");
    playBtn.onClick = [this] { if (onPlayToggle) onPlayToggle(); };

    for (auto* b : { &chopBtn, &multiBtn })
    {
        addAndMakeVisible (*b);
        b->onClick = [this, b] { if (onView) onView (b == &multiBtn); };
    }
    chopBtn.setTooltip ("Pads: slices, pad processing and the track waveform");
    multiBtn.setTooltip ("Keymap: samples mapped across the keyboard — the same samples, the other view");
    chopBtn.setToggleState (true, juce::dontSendNotification);

    addAndMakeVisible (fileLabel);
    fileLabel.setFont (font (textBody + 2.0f, true));
    fileLabel.setColour (juce::Label::textColourId, text);
    fileLabel.setJustificationType (juce::Justification::centredLeft);
    fileLabel.setMinimumHorizontalScale (0.75f);

    addAndMakeVisible (metaLabel);
    metaLabel.setFont (font (textMeta));
    metaLabel.setColour (juce::Label::textColourId, dim);
    metaLabel.setJustificationType (juce::Justification::centredLeft);
    metaLabel.setMinimumHorizontalScale (0.8f);

    addAndMakeVisible (statusLabel);
    statusLabel.setFont (font (textSmall));
    statusLabel.setColour (juce::Label::textColourId, dim);
    statusLabel.setJustificationType (juce::Justification::centredLeft);

    addAndMakeVisible (timeLabel);
    timeLabel.setFont (monoFont (15.0f, true));
    timeLabel.setColour (juce::Label::textColourId, text);
    timeLabel.setJustificationType (juce::Justification::centredLeft);

    addChildComponent (progressBar);
    progressBar.setColour (juce::ProgressBar::backgroundColourId, lineSoft);
    progressBar.setColour (juce::ProgressBar::foregroundColourId, proc.theme.accent());
    addChildComponent (cancelBtn);
    cancelBtn.getProperties().set ("danger", true);
    cancelBtn.onClick = [this] { if (onCancel) onCancel(); };

    addAndMakeVisible (undoBtn);
    undoBtn.onClick = [this] { if (onUndo) onUndo(); };
    addAndMakeVisible (redoBtn);
    redoBtn.onClick = [this] { if (onRedo) onRedo(); };
    // The master volume is a knob that is always on show, not a slider behind a click.
    volume.setTitle ("Master volume");
    volume.setTooltip ("Master volume (double-click: 0 dB)");
    volume.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 62, 14);
    volume.setTextValueSuffix (" dB");
    volume.setNumDecimalPlacesToDisplay (1);
    volume.setDoubleClickReturnValue (true, 0.0);
    volume.setColour (juce::Slider::textBoxTextColourId, textMid);
    addAndMakeVisible (volume);
    addAndMakeVisible (volumeLabel);
    volumeLabel.setText ("VOLUME", juce::dontSendNotification);
    volumeLabel.setFont (font (textCaption, true));
    volumeLabel.setColour (juce::Label::textColourId, dim);
    volumeLabel.setJustificationType (juce::Justification::centred);
    volumeLabel.setInterceptsMouseClicks (false, false);

    addAndMakeVisible (gear);
    gear.onClick = [this] { if (onAppearance) onAppearance(); };

    addAndMakeVisible (initBtn);
    initBtn.getProperties().set ("outline", true);
    initBtn.setTooltip ("Initialize the plug-in: clear the tracks, pads, step row and multisampler, and reset every control");
    initBtn.onClick = [this] { if (onInit) onInit(); };
}

void TransportBar::setKeymapView (bool on)
{
    keymapView = on;
    chopBtn.setToggleState (! on, juce::dontSendNotification);
    multiBtn.setToggleState (on, juce::dontSendNotification);
    for (juce::Component* c : std::initializer_list<juce::Component*> { &playBtn, &archiveBtn, &exportBtn, &kitBtn, &volume, &volumeLabel, &timeLabel })
        c->setVisible (! on);
    loadBtn.setTooltip (on ? "Add samples (or drop files and folders on the keymap)" : "Load a track to chop, in place of this one");
    if (on)
    {
        progressBar.setVisible (false);
        cancelBtn.setVisible (false);
        loadBtn.setEnabled (true);
    }
    refresh();
    resized();
}

void TransportBar::refresh()
{
    if (keymapView)
    {
        auto& instrument = proc.getMultisampler();
        const auto& m = instrument.getModel();
        const auto name = m.zones.empty() ? juce::String ("No samples mapped") : juce::String ("Keymap");
        const auto meta = m.zones.empty() ? juce::String ("Drop samples, or press LOAD")
                                          : juce::String (m.zones.size()) + (m.zones.size() == 1 ? " zone   " : " zones   ")
                                                + juce::String (m.assets.size()) + (m.assets.size() == 1 ? " sample" : " samples");
        fileLabel.setText (name, juce::dontSendNotification);
        fileLabel.setColour (juce::Label::textColourId, m.zones.empty() ? textMid : text);
        fileLabel.setTooltip ({});
        metaLabel.setText (meta, juce::dontSendNotification);
        statusLabel.setText (instrument.isLoading() ? juce::String ("Loading samples...") : proc.getStatus(), juce::dontSendNotification);
        undoBtn.setEnabled (instrument.canUndo());
        redoBtn.setEnabled (instrument.canRedo());
        return;
    }
    const bool loaded = proc.hasSample();
    const juce::String name = (loaded || proc.isFileMissing()) ? proc.getFileName() : juce::String ("No track loaded");
    if (fileLabel.getText() != name)
        fileLabel.setText (name, juce::dontSendNotification);
    fileLabel.setColour (juce::Label::textColourId, loaded ? text : textMid);
    fileLabel.setTooltip (loaded ? proc.getSample()->file.getFullPathName() : juce::String ("Load a track, or drop one anywhere"));

    juce::String meta = "Drop a track, or press LOAD";
    if (const auto* s = proc.getSample())
    {
        juce::StringArray bits;
        bits.add (timeString (s->lengthSec()).upToLastOccurrenceOf (".", false, false));
        bits.add (juce::String (s->fileRate / 1000.0, 1) + " kHz");
        if (proc.numStems() > 0)
            bits.add (juce::String (proc.numStems()) + (proc.numStems() == 1 ? " stem" : " stems"));
        meta = bits.joinIntoString ("   ");
    }
    else if (proc.isFileMissing())
    {
        meta = "The project's file is missing: reload it";
    }
    if (metaLabel.getText() != meta)
        metaLabel.setText (meta, juce::dontSendNotification);

    const auto busy = proc.getBusy();
    const bool cancellable = busy == FlayrChopProcessor::Busy::Separating || busy == FlayrChopProcessor::Busy::Exporting;
    const bool working = busy != FlayrChopProcessor::Busy::None;
    progressValue = cancellable ? proc.getProgress() : -1.0;
    if (progressBar.isVisible() != working)
    {
        progressBar.setVisible (working);
        resized();
    }
    if (cancelBtn.isVisible() != cancellable)
    {
        cancelBtn.setVisible (cancellable);
        resized();
    }
    if (progressBar.isVisible())
        progressBar.repaint();

    if (statusLabel.getText() != proc.getStatus())
        statusLabel.setText (proc.getStatus(), juce::dontSendNotification);

    const bool playing = proc.isPlaying();
    playBtn.setButtonText (playing ? "STOP" : "PLAY");
    playBtn.setToggleState (playing, juce::dontSendNotification);
    exportBtn.setEnabled (proc.currentRender() != nullptr);
    undoBtn.setEnabled (proc.canUndo());
    redoBtn.setEnabled (proc.canRedo());
    loadBtn.setEnabled (busy != FlayrChopProcessor::Busy::Loading);
}

void TransportBar::updatePosition (double seconds, double length)
{
    const auto s = timeString (seconds) + " / " + timeString (length);
    if (timeLabel.getText() != s)
        timeLabel.setText (s, juce::dontSendNotification);
}

void TransportBar::setYouTubeOpen (bool open)
{
    if (archiveBtn.getToggleState() == open)
        return;

    archiveBtn.setToggleState (open, juce::dontSendNotification);
    archiveBtn.repaint();
}

void TransportBar::resized()
{
    auto area = getLocalBounds().reduced (edgePad, 0);

    gear.setBounds (area.removeFromRight (28).withSizeKeepingCentre (28, 28));
    area.removeFromRight (8);
    initBtn.setBounds (area.removeFromRight (52).withSizeKeepingCentre (52, 36));
    area.removeFromRight (10);
    exportBtn.setBounds (area.removeFromRight (94).withSizeKeepingCentre (94, 36));
    area.removeFromRight (8);
    auto volumeArea = area.removeFromRight (66).withSizeKeepingCentre (66, 62);
    volumeLabel.setBounds (volumeArea.removeFromTop (12));
    volume.setBounds (volumeArea);
    area.removeFromRight (8);
    redoBtn.setBounds (area.removeFromRight (30).withSizeKeepingCentre (30, 30));
    area.removeFromRight (2);
    undoBtn.setBounds (area.removeFromRight (30).withSizeKeepingCentre (30, 30));
    area.removeFromRight (12);

    const int detailsWidth = juce::jlimit (150, 290, getWidth() * 19 / 100);
    auto details = area.removeFromRight (detailsWidth).withSizeKeepingCentre (detailsWidth, 44);
    fileLabel.setBounds (details.removeFromTop (23));
    metaLabel.setBounds (details.removeFromTop (17));
    area.removeFromRight (14);
    auto files = area.removeFromRight (64).withSizeKeepingCentre (64, keymapView ? 28 : 60);
    loadBtn.setBounds (files.removeFromTop (28));
    files.removeFromTop (4);
    kitBtn.setBounds (files);
    area.removeFromRight (10);
    detailsDividerX = area.getRight();
    area.removeFromRight (11);

    logo.setBounds (area.removeFromLeft (logoWidth).reduced (0, 2));
    logoDividerX = area.getX() + 3;
    area.removeFromLeft (16);
    auto engines = area.removeFromLeft (engineWidth).withSizeKeepingCentre (engineWidth, 60);
    chopBtn.setBounds (engines.removeFromTop (28));
    engines.removeFromTop (4);
    multiBtn.setBounds (engines);
    area.removeFromLeft (10);
    if (keymapView)
    {
        statusLabel.setBounds (area.reduced (4, 0).withSizeKeepingCentre (juce::jmax (0, area.getWidth() - 8), 24));
        return;
    }
    playBtn.setBounds (area.removeFromLeft (playWidth).withSizeKeepingCentre (playWidth, 42));
    area.removeFromLeft (6);
    archiveBtn.setBounds (area.removeFromLeft (playWidth).withSizeKeepingCentre (playWidth, 42)); // sits beside PLAY, same size
    area.removeFromLeft (14);

    auto readout = area.withSizeKeepingCentre (area.getWidth(), 48);
    timeLabel.setBounds (readout.removeFromTop (23));
    auto statusRow = readout.removeFromTop (22);
    if (cancelBtn.isVisible())
    {
        cancelBtn.setBounds (statusRow.removeFromRight (60).reduced (0, 1));
        statusRow.removeFromRight (8);
    }
    statusLabel.setBounds (statusRow);
    if (progressBar.isVisible())
        progressBar.setBounds (statusRow.getX(), readout.getY(), statusRow.getWidth(), 3);
}

void IconButton::paintButton (juce::Graphics& g, bool over, bool down)
{
    const auto& theme = proc.theme;
    auto r = getLocalBounds().toFloat().reduced (0.5f);
    if (isEnabled() && (over || down))
    {
        g.setColour (theme.panel().brighter (down ? 0.12f : 0.06f));
        g.fillRoundedRectangle (r, 5.0f);
        g.setColour (down ? theme.accent() : theme.border());
        g.drawRoundedRectangle (r, 5.0f, 1.0f);
    }

    const auto ink = ! isEnabled() ? dim.withAlpha (0.45f) : (over || down ? theme.accent() : textMid);
    g.setColour (ink);
    const auto c = r.getCentre();
    // Undo / redo: a hooked arrow, mirrored for redo.
    const float s = kind == Kind::Undo ? 1.0f : -1.0f;
    juce::Path hook;
    hook.startNewSubPath (c.x - 5.0f * s, c.y - 1.0f);
    hook.quadraticTo (c.x - 1.0f * s, c.y - 7.0f, c.x + 4.0f * s, c.y - 2.5f);
    hook.quadraticTo (c.x + 7.5f * s, c.y + 1.0f, c.x + 3.5f * s, c.y + 5.5f);
    g.strokePath (hook, juce::PathStrokeType (1.8f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    juce::Path head;
    head.addTriangle (c.x - 8.2f * s, c.y - 1.2f, c.x - 2.6f * s, c.y - 5.2f, c.x - 2.6f * s, c.y + 3.0f);
    g.fillPath (head);
}

void GearButton::paintButton (juce::Graphics& g, bool over, bool down)
{
    const auto& theme = proc.theme;
    auto r = getLocalBounds().toFloat().reduced (0.5f);
    if (over || down)
    {
        g.setColour (theme.panel().brighter (down ? 0.12f : 0.06f));
        g.fillRoundedRectangle (r, 5.0f);
        g.setColour (down ? theme.accent() : theme.border());
        g.drawRoundedRectangle (r, 5.0f, 1.0f);
    }

    const auto c = getLocalBounds().toFloat().getCentre();
    const float R = 6.4f;
    g.setColour (over || down ? theme.accent() : textMid);
    g.drawEllipse (c.x - R * 0.48f, c.y - R * 0.48f, R * 0.96f, R * 0.96f, 1.5f);
    for (int i = 0; i < 8; ++i)
    {
        const float a = (float) i * juce::MathConstants<float>::twoPi / 8.0f;
        const float ca = std::cos (a), sa = std::sin (a);
        g.drawLine (c.x + ca * R * 0.74f, c.y + sa * R * 0.74f, c.x + ca * R, c.y + sa * R, 2.0f);
    }
    g.fillEllipse (c.x - 1.1f, c.y - 1.1f, 2.2f, 2.2f);
}

void TransportBar::paint (juce::Graphics& g)
{
    const auto& theme = proc.theme;
    const auto bounds = getLocalBounds().toFloat();
    g.setColour (theme.panel());
    g.fillRoundedRectangle (bounds, 10.0f);
    g.setColour (theme.borderSoft());
    g.drawRoundedRectangle (bounds.reduced (0.5f), 10.0f, 1.0f);

    // A lit top edge marks the instrument's header without filling it with colour.
    g.setColour (proc.theme.accent().withAlpha (0.35f));
    g.fillRoundedRectangle (bounds.reduced (16.0f, 0.0f).withHeight (1.5f), 0.75f);

    g.setColour (lineSoft);
    g.drawVerticalLine (logoDividerX, 12.0f, (float) getHeight() - 12.0f);
    g.drawVerticalLine (detailsDividerX, 12.0f, (float) getHeight() - 12.0f);
}
} // namespace ui
