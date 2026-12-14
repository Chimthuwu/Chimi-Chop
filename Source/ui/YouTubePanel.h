#pragma once

#include <juce_gui_extra/juce_gui_extra.h>

#include <atomic>
#include <memory>
#include <optional>

#include "Archive.h"
#include "Theme.h"

class FlayrChopProcessor;

namespace ui
{
// The Internet Archive side of the source bar. It stands in for the waveform while a recording is
// picked: a real embedded browser (WebView2 on Windows, WebKitGTK on Linux)
// browsing archive.org, with one button that turns the current item's audio into a sample.
//
// The grab is: read the item's metadata on a worker, download its best audio file, then let the
// browser's own decoder turn it into a WAV (Vorbis and FLAC are not built into AudioFormatManager,
// and the embedded browser reads both). Nothing is written until the whole file is in, so a
// cancelled or failed grab never leaves half a sample behind.
class YouTubePanel : public juce::Component, private juce::Timer
{
public:
    explicit YouTubePanel (FlayrChopProcessor&);
    ~YouTubePanel() override;

    void paint (juce::Graphics&) override;
    void resized() override;

    void open();  // shown: navigate on first use
    void close(); // hidden: stop any work, keep the page for next time

    bool isWorking() const;
    juce::String currentItemId() const { return itemId; }
    juce::String currentStatus() const { return status.getText(); }

    std::function<void (const juce::File&)> onLoaded; // a WAV is ready: the editor loads it
    std::function<void()> onClose;

private:
    enum class Mode { Browsing, Resolving, Downloading, Decoding, Done, Error };

    class Browser;

    juce::WebBrowserComponent::Options makeOptions();
    std::optional<juce::WebBrowserComponent::Resource> provideResource (const juce::String& path);
    void pageLoaded (const juce::String& url, const juce::String& title);
    void startGrab();
    void resolveOnWorker (const juce::String& id);
    void cancelWork();
    void resolved (juce::uint32 id, juce::String error);
    void downloaded (juce::uint32 id, juce::String error);
    void receiveChunk (const juce::var& payload);
    void finish();
    void fail (const juce::String& message);
    void setMode (Mode);
    void setStatus (const juce::String&);
    void refreshButtons();
    void timerCallback() override;

    static juce::File writeSample (const juce::String& title, const juce::MemoryBlock& bytes);
    static juce::File webViewFolder();

    std::unique_ptr<Browser> browser;
    FlayrChopProcessor& proc;
    juce::TextButton backBtn { "BACK" }, grabBtn { "GRAB AUDIO" }, cancelBtn { "CANCEL" };
    juce::Label status;

    Mode mode = Mode::Browsing;
    juce::String pageUrl, itemId, itemTitle, restoreUrl;
    bool sawPage = false;
    double progress = -1.0;
    std::atomic<double> pendingProgress { -1.0 };
    std::atomic<unsigned int> generation { 0 };

    chop::archive::Track track;
    juce::MemoryBlock audioBytes; // downloaded, then served to the decoder page
    juce::MemoryBlock wavBytes;   // reassembled from the decoder page
    int expectedChunks = 0;
    juce::uint32 browserStartedMs = 0;
    bool navigated = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (YouTubePanel)
};
} // namespace ui
