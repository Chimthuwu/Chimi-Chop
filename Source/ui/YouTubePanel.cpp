#include "YouTubePanel.h"

#include <cmath>
#include <cstring>

#include "PluginProcessor.h"

using namespace chop;

namespace ui
{
namespace
{
constexpr int headerHeight = 34;
constexpr int compactHeaderHeight = 28;
constexpr int captionLeft = 64;
constexpr int captionWidth = 58;
constexpr int controlsWidth = 104;
constexpr int browserGraceMs = 9000;

constexpr auto archiveUrl = "https://archive.org/details/audio";

constexpr auto pageUserAgent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) "
    "Chrome/131.0.0.0 Safari/537.36";

// Reports the address whenever it changes: YouTube navigates without reloading the page, so the
// page-finished callback alone would miss every click on a video.
constexpr auto urlRelayScript = R"JS(
(function () {
  if (window.__chimiYtRelay) return;
  window.__chimiYtRelay = true;
  var last = '', lastTitle = '';
  var report = function () {
    var title = document.title;
    if (location.href === last && title === lastTitle) return;
    last = location.href;
    lastTitle = title;
    try { window.__JUCE__.backend.emitEvent ('ytpage', { url: location.href, title: document.title }); }
    catch (e) {}
  };
  setInterval (report, 500);
  window.addEventListener ('popstate', report);
  report ();
}) ();
)JS";

// Served at the provider root. It fetches the audio the panel downloaded, decodes it with the
// browser's own decoder (AAC and Opus, neither of which JUCE's readers handle), writes a 16 bit
// WAV and hands it back in base64 chunks, one acknowledgement at a time.
constexpr auto decoderPage = R"HTML(<!doctype html>
<html><head><meta charset="utf-8"><title>ChimiChop</title>
<style>
  html, body { margin: 0; height: 100%; background: #0a0c10; color: #e8ecf2;
               font: 12px/1.5 "Segoe UI", -apple-system, sans-serif; display: grid; place-items: center; }
  #box { width: min(360px, 78%); text-align: center; }
  h1 { font-size: 10px; letter-spacing: .18em; color: #707a89; margin: 0 0 10px; font-weight: 700; }
  #title { font-size: 13px; color: #a6afbd; margin: 0 0 12px; overflow-wrap: anywhere; }
  #bar { height: 3px; background: #242a33; border-radius: 2px; overflow: hidden; margin: 0 0 12px; }
  #fill { height: 100%; width: 0; background: #3ce6c5; transition: width .12s linear; }
  #state { font-size: 11px; color: #707a89; margin: 0; }
  .bad #fill { background: #ff647c; }
</style></head>
<body><div id="box">
  <h1>ARCHIVE &#8594; SAMPLE</h1>
  <p id="title"></p>
  <div id="bar"><div id="fill"></div></div>
  <p id="state">Preparing&#8230;</p>
</div>
<script>
(function () {
  var box = document.getElementById ('box');
  var state = document.getElementById ('state');
  var fill = document.getElementById ('fill');
  var title = document.getElementById ('title');
  var post = function (id, payload) { window.__JUCE__.backend.emitEvent (id, payload); };

  var waiting = null;
  window.__JUCE__.backend.addEventListener ('ytack', function () {
    if (waiting) { var go = waiting; waiting = null; go (); }
  });
  window.__JUCE__.backend.addEventListener ('ytinfo', function (info) {
    if (info && info.title) title.textContent = info.title;
  });

  function say (text) { state.textContent = text; }

  function bar (fraction) {
    fill.style.width = Math.round (fraction * 100) + '%';
    post ('ytbar', { progress: fraction });
  }

  function base64 (bytes) {
    var out = '';
    for (var i = 0; i < bytes.length; i += 0x8000)
      out += String.fromCharCode.apply (null, bytes.subarray (i, i + 0x8000));
    return btoa (out);
  }

  function wav (buffer) {
    var channels = buffer.numberOfChannels, frames = buffer.length, rate = buffer.sampleRate;
    var size = frames * channels * 2;
    var bytes = new Uint8Array (44 + size);
    var view = new DataView (bytes.buffer);
    var tag = function (at, text) { for (var i = 0; i < text.length; i++) view.setUint8 (at + i, text.charCodeAt (i)); };
    tag (0, 'RIFF'); view.setUint32 (4, 36 + size, true); tag (8, 'WAVE');
    tag (12, 'fmt '); view.setUint32 (16, 16, true); view.setUint16 (20, 1, true);
    view.setUint16 (22, channels, true); view.setUint32 (24, rate, true);
    view.setUint32 (28, rate * channels * 2, true); view.setUint16 (32, channels * 2, true);
    view.setUint16 (34, 16, true); tag (36, 'data'); view.setUint32 (40, size, true);
    var data = [];
    for (var c = 0; c < channels; c++) data.push (buffer.getChannelData (c));
    var at = 44;
    for (var f = 0; f < frames; f++)
      for (var c2 = 0; c2 < channels; c2++) {
        var sample = Math.max (-1, Math.min (1, data[c2][f]));
        view.setInt16 (at, sample < 0 ? sample * 0x8000 : sample * 0x7fff, true);
        at += 2;
      }
    return bytes;
  }

  function run () {
    say ('Fetching the audio\u2026');
    bar (0.02);
    return fetch ('ytaudio')
      .then (function (response) {
        if (! response.ok) throw new Error ('the audio request failed (' + response.status + ')');
        return response.arrayBuffer ();
      })
      .then (function (container) {
        say ('Decoding\u2026');
        bar (0.08);
        return new OfflineAudioContext (1, 1, 44100).decodeAudioData (container);
      })
      .then (function (decoded) {
        say ('Writing ' + Math.round (decoded.duration) + ' s, ' + decoded.numberOfChannels + ' channel(s)');
        var bytes = wav (decoded);
        var encoded = base64 (bytes);
        var chunk = 800000;
        var count = Math.ceil (encoded.length / chunk);
        var chain = Promise.resolve ();
        var send = function (index) {
          chain = chain.then (function () {
            return new Promise (function (resolve) {
              waiting = resolve;
              post ('ytwav', { index: index, count: count, data: encoded.slice (index * chunk, (index + 1) * chunk) });
            }).then (function () { bar (0.1 + 0.9 * (index + 1) / count); });
          });
        };
        for (var i = 0; i < count; i++) send (i);
        return chain.then (function () { post ('ytready', { bytes: bytes.length, chunks: count }); });
      })
      .then (function () { say ('Done'); })
      .catch (function (error) {
        box.className = 'bad';
        say (String (error && error.message ? error.message : error));
        post ('ytfail', { message: String (error && error.message ? error.message : error) });
      });
  }

  run ();
}) ();
</script></body></html>)HTML";

std::vector<std::byte> asBytes (const juce::MemoryBlock& block)
{
    const auto* start = static_cast<const std::byte*> (block.getData());
    return { start, start + block.getSize() };
}

std::vector<std::byte> asBytes (const char* characters)
{
    const auto* start = reinterpret_cast<const std::byte*> (characters);
    return { start, start + (size_t) std::strlen (characters) };
}
} // namespace

//==============================================================================
// The browser itself: a thin shell that forwards what it sees to the panel.
class YouTubePanel::Browser final : public juce::WebBrowserComponent
{
public:
    Browser (YouTubePanel& o, const Options& options) : juce::WebBrowserComponent (options), owner (o) {}

    void pageFinishedLoading (const juce::String& url) override
    {
        owner.pageLoaded (url, {});
    }

    // YouTube opens some links (channel pages, playlists) in a new window; keep them in the panel.
    void newWindowAttemptingToLoad (const juce::String& url) override
    {
        goToURL (url);
    }

    void send (const juce::Identifier& eventId, const juce::var& payload)
    {
        emitEventIfBrowserIsVisible (eventId, payload);
    }

private:
    YouTubePanel& owner;
};

//==============================================================================
YouTubePanel::YouTubePanel (FlayrChopProcessor& p) : proc (p)
{
    addAndMakeVisible (backBtn);
    backBtn.onClick = [this] { if (onClose) onClose(); };
    backBtn.setTooltip ("Back to the waveform");

    addAndMakeVisible (grabBtn);
    grabBtn.getProperties().set ("primary", true);
    grabBtn.setTooltip ("Download this video's audio as a sample");
    grabBtn.onClick = [this] { startGrab(); };

    addChildComponent (cancelBtn);
    cancelBtn.getProperties().set ("danger", true);
    cancelBtn.setTooltip ("Stop the download");
    cancelBtn.onClick = [this] { cancelWork(); };

    addAndMakeVisible (status);
    status.setFont (font (textSmall));
    status.setColour (juce::Label::textColourId, dim);
    status.setJustificationType (juce::Justification::centredLeft);
    status.setMinimumHorizontalScale (0.7f);

    setStatus ("Pick a recording");

    browser = std::make_unique<Browser> (*this, makeOptions());
    addChildComponent (*browser);
}

YouTubePanel::~YouTubePanel()
{
    ++generation;
    if (browser != nullptr)
        browser.reset();
}

juce::WebBrowserComponent::Options YouTubePanel::makeOptions()
{
    using Options = juce::WebBrowserComponent::Options;

    auto options = Options()
                       .withNativeIntegrationEnabled()
                       .withKeepPageLoadedWhenBrowserIsHidden()
                       .withUserAgent (pageUserAgent)
                       .withUserScript (urlRelayScript)
                       .withEventListener ("ytpage", [this] (juce::var payload) {
                           pageLoaded (payload["url"].toString(), payload["title"].toString());
                       })
                       .withEventListener ("ytbar", [this] (juce::var payload) {
                           pendingProgress = (double) payload["progress"];
                       })
                       .withEventListener ("ytwav", [this] (juce::var payload) { receiveChunk (payload); })
                       .withEventListener ("ytready", [this] (juce::var) { finish(); })
                       .withEventListener ("ytfail", [this] (juce::var payload) {
                           fail (payload["message"].toString());
                       })
                       .withResourceProvider ([this] (const juce::String& path) { return provideResource (path); });

#if JUCE_WINDOWS && JUCE_USE_WIN_WEBVIEW2
    options = options.withBackend (Options::Backend::webview2)
                     .withWinWebView2Options (Options::WinWebView2()
                                                  .withUserDataFolder (webViewFolder())
                                                  .withBuiltInErrorPageDisabled()
                                                  .withStatusBarDisabled());
#endif

    return options;
}

std::optional<juce::WebBrowserComponent::Resource> YouTubePanel::provideResource (const juce::String& path)
{
    const auto file = path.startsWithChar ('/') ? path.substring (1) : path;

    if (file.isEmpty() || file.startsWith ("index"))
        return juce::WebBrowserComponent::Resource { asBytes (decoderPage), "text/html" };

    if (file == "ytaudio")
    {
        std::cerr << "[yt] serving ytaudio " << (int) audioBytes.getSize() << std::endl;

        if (audioBytes.getSize() == 0)
            return std::nullopt;
        return juce::WebBrowserComponent::Resource { asBytes (audioBytes), track.mime.isNotEmpty() ? track.mime
                                                                                                  : "application/octet-stream" };
    }

    return std::nullopt;
}

juce::File YouTubePanel::webViewFolder()
{
    auto folder = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                      .getChildFile ("ChimChops")
                      .getChildFile ("Browser");
    folder.createDirectory();
    return folder;
}

//==============================================================================
void YouTubePanel::paint (juce::Graphics& g)
{
    g.fillAll (surfaceSunken);

    const auto header = getLocalBounds().removeFromTop (getHeight() < 220 ? compactHeaderHeight : headerHeight);
    g.setColour (surface);
    g.fillRect (header);

    g.setFont (font (textMicro, true));
    g.setColour (dim);
    g.drawText ("ARCHIVE", header.withTrimmedLeft (captionLeft).removeFromLeft (captionWidth),
                juce::Justification::centredLeft, false);

    if (isWorking() && progress >= 0.0)
    {
        g.setColour (proc.theme.accent().withAlpha (0.95f));
        g.fillRect (header.getX(), header.getBottom() - 2,
                    (int) (header.getWidth() * juce::jlimit (0.0, 1.0, progress)), 2);
    }

    g.setColour (line);
    g.drawRect (getLocalBounds(), 1);

    if (! navigated)
    {
        g.setColour (dim);
        g.setFont (font (textSmall));
        g.drawText ("Starting the embedded browser\u2026", getLocalBounds().withTrimmedTop (header.getHeight()),
                    juce::Justification::centred, false);
    }
}

void YouTubePanel::resized()
{
    auto r = getLocalBounds().reduced (1);
    auto header = r.removeFromTop ((getHeight() < 220 ? compactHeaderHeight : headerHeight) - 2);

    backBtn.setBounds (header.removeFromLeft (52).reduced (4, 2));
    header.removeFromLeft (4);

    auto controls = header.removeFromRight (controlsWidth);
    grabBtn.setBounds (controls.reduced (0, 2));
    cancelBtn.setBounds (grabBtn.getBounds());

    header.removeFromLeft (captionWidth + 2);
    status.setBounds (header);

    if (browser != nullptr)
        browser->setBounds (r);
}

//==============================================================================
void YouTubePanel::open()
{
    ++generation;
    mode = Mode::Browsing;
    progress = -1.0;
    pendingProgress = -1.0;
    wavBytes.reset();
    expectedChunks = 0;

    if (browser != nullptr)
        browser->setVisible (true);

    if (! navigated)
    {
        navigated = true;
        browserStartedMs = juce::Time::getMillisecondCounter();
        if (browser != nullptr)
            browser->goToURL (archiveUrl);
    }

    setStatus (itemId.isNotEmpty() ? "Ready to grab" : "Pick a recording");
    refreshButtons();
    startTimerHz (8);
    resized();
    repaint();
}

void YouTubePanel::close()
{
    cancelWork();
    stopTimer();
    progress = -1.0;

    if (browser != nullptr)
    {
        browser->setVisible (false);
        if (restoreUrl.isNotEmpty())
            browser->goToURL (restoreUrl); // land back on the video for next time
    }

    mode = Mode::Browsing;
}

bool YouTubePanel::isWorking() const
{
    return mode == Mode::Resolving || mode == Mode::Downloading || mode == Mode::Decoding;
}

void YouTubePanel::cancelWork()
{
    ++generation;
    audioBytes.reset();
    wavBytes.reset();
    pendingProgress = -1.0;
    progress = -1.0;

    if (mode != Mode::Browsing)
        setMode (Mode::Browsing);

    setStatus (itemId.isNotEmpty() ? "Ready to grab" : "Pick a recording");
    refreshButtons();
    repaint();
}

void YouTubePanel::pageLoaded (const juce::String& url, const juce::String& title)
{
    pageUrl = url;
    sawPage = true;

    // The decoder page is served from the provider root and titles itself "ChimiChop": it says
    // nothing about which item is loaded, so it must not overwrite what the details page reported.
    if (url.startsWith (juce::WebBrowserComponent::getResourceProviderRoot()))
        return;

    // "Title : Free Download, Borrow, and Streaming : Internet Archive" is the details page suffix.
    const auto shortTitle = title.upToFirstOccurrenceOf (" : Free Download", false, false)
                                 .upToFirstOccurrenceOf (" : Internet Archive", false, false)
                                 .trim();

    const auto id = archive::itemIdFromUrl (url);
    if (id != itemId)
    {
        itemId = id;
        itemTitle = shortTitle;
        if (id.isNotEmpty())
            restoreUrl = url;
    }
    else if (shortTitle.isNotEmpty())
    {
        itemTitle = shortTitle;
    }

    if (mode == Mode::Browsing)
    {
        if (id.isNotEmpty())
            setStatus (itemTitle.isNotEmpty() ? itemTitle : "Ready to grab");
        else
            setStatus ("Pick a recording");
    }

    refreshButtons();
    repaint();
}

void YouTubePanel::startGrab()
{
    const auto id = archive::itemIdFromUrl (pageUrl);
    if (id.isEmpty() || isWorking())
        return;

    ++generation;
    setMode (Mode::Resolving);
    setStatus ("Reading the item\u2026");
    refreshButtons();

    resolveOnWorker (id);
}

// The metadata read blocks, so it lives on a worker; the panel only ever sees the result.
void YouTubePanel::resolveOnWorker (const juce::String& id)
{
    const auto mine = generation.load();
    juce::Component::SafePointer<YouTubePanel> safe (this);

    juce::Thread::launch ([safe, mine, id] {
        archive::Track result;

        if (safe == nullptr)
            return;

        auto resolvedResult = archive::resolve (id, result);

        juce::MessageManager::callAsync ([safe, mine, resolvedResult, result] {
            if (safe == nullptr || safe->generation.load() != mine)
                return;
            safe->track = result;
            safe->resolved (mine, resolvedResult.getErrorMessage());
        });
    });
}

void YouTubePanel::resolved (juce::uint32 id, juce::String error)
{
    if (id != generation)
        return;

    if (error.isNotEmpty())
    {
        fail (error);
        return;
    }

    itemTitle = track.title;
    setMode (Mode::Downloading);
    setStatus (track.lengthSec > 0.0 ? "Downloading " + juce::String (track.lengthSec, 0) + "s\u2026"
                                     : "Downloading\u2026");

    juce::Component::SafePointer<YouTubePanel> safe (this);
    const auto copy = track;

    juce::Thread::launch ([safe, id, copy] {
        juce::MemoryBlock bytes;

        const auto result = archive::download (
            copy, bytes,
            [safe] (double done) {
                if (safe != nullptr)
                    safe->pendingProgress = done;
            },
            [safe, id] { return safe == nullptr || safe->generation.load() != id; });

        juce::MessageManager::callAsync ([safe, id, result, bytes] {
            if (safe == nullptr || safe->generation.load() != id)
                return;
            if (result.failed())
            {
                if (result.getErrorMessage() != "Cancelled.")
                    safe->fail (result.getErrorMessage());
                return;
            }
            safe->audioBytes = bytes;
            safe->downloaded (id, {});
        });
    });
}

void YouTubePanel::downloaded (juce::uint32 id, juce::String error)
{
    if (id != generation)
        return;

    if (error.isNotEmpty())
    {
        fail (error);
        return;
    }

    setMode (Mode::Decoding);
    setStatus ("Converting\u2026");
    progress = 0.1;
    pendingProgress = 0.1;

    std::cerr << "[archive] " << track.mime << " got " << (int) audioBytes.getSize()
              << " of " << (juce::int64) track.contentLength << " head "
              << juce::String::toHexString (audioBytes.getData(), juce::jmin (8, (int) audioBytes.getSize()))
              << std::endl;

    if (browser != nullptr)
    {
        auto* info = new juce::DynamicObject();
        info->setProperty ("title", itemTitle);
        browser->send ("ytinfo", juce::var (info));
        browser->goToURL (juce::WebBrowserComponent::getResourceProviderRoot());
    }
}

void YouTubePanel::receiveChunk (const juce::var& payload)
{
    if (mode != Mode::Decoding)
        return;

    // MemoryBlock::fromBase64Encoding expects the "<size>.<data>" form its sibling writes, not a
    // plain base64 string, so decode through Base64 itself.
    juce::MemoryOutputStream part ((size_t) payload["data"].toString().length());
    if (juce::Base64::convertFromBase64 (part, payload["data"].toString()))
        wavBytes.append (part.getData(), part.getDataSize());

    // One chunk at a time: the acknowledgement is what lets the page send the next one.
    if (browser != nullptr)
        browser->send ("ytack", payload["index"]);
}

void YouTubePanel::finish()
{
    setMode (Mode::Done);

    if (wavBytes.getSize() < 44)
    {
        fail ("The decoder returned no audio.");
        return;
    }

    const auto file = writeSample (track.title.isNotEmpty() ? track.title : itemTitle, wavBytes);
    if (! file.existsAsFile())
    {
        fail ("Could not write the sample to the ChimChops folder.");
        return;
    }

    audioBytes.reset();
    wavBytes.reset();

    setStatus ("Loaded \u2014 " + file.getFileName());
    refreshButtons();
    repaint();

    if (onLoaded != nullptr)
        onLoaded (file);

    juce::Component::SafePointer<YouTubePanel> safe (this);
    juce::Timer::callAfterDelay (1400, [safe] {
        if (safe != nullptr && safe->onClose != nullptr)
            safe->onClose();
    });
}

void YouTubePanel::fail (const juce::String& message)
{
    setMode (Mode::Error);
    audioBytes.reset();
    progress = -1.0;
    pendingProgress = -1.0;
    setStatus (message);
    refreshButtons();
    repaint();
}

void YouTubePanel::setMode (Mode newMode)
{
    mode = newMode;
    refreshButtons();
    repaint();
}

void YouTubePanel::setStatus (const juce::String& caption)
{
    if (status.getText() != caption)
        status.setText (caption, juce::dontSendNotification);
    status.setColour (juce::Label::textColourId, mode == Mode::Error ? danger : (isWorking() ? textMid : dim));
}

void YouTubePanel::refreshButtons()
{
    const bool working = isWorking();
    const bool ready = itemId.isNotEmpty() && ! working && mode != Mode::Done;

    grabBtn.setEnabled (ready);
    grabBtn.setVisible (! working);
    cancelBtn.setVisible (working);
    status.repaint();
}

void YouTubePanel::timerCallback()
{
    if (isWorking())
    {
        const auto next = pendingProgress.load();
        if (next >= 0.0 && std::abs (next - progress) > 0.004)
        {
            progress = next;
            repaint();
        }
    }
    else if (mode == Mode::Browsing && ! sawPage
             && juce::Time::getMillisecondCounter() - browserStartedMs > (juce::uint32) browserGraceMs)
    {
        setStatus ("The embedded browser did not start");
    }
}

//==============================================================================
juce::File YouTubePanel::writeSample (const juce::String& title, const juce::MemoryBlock& bytes)
{
    auto folder = juce::File::getSpecialLocation (juce::File::userMusicDirectory)
                      .getChildFile ("ChimChops")
                      .getChildFile ("Internet Archive");
    folder.createDirectory();

    auto name = juce::File::createLegalFileName (title).trim();
    while (name.endsWithChar ('.') || name.endsWithChar (' '))
        name = name.dropLastCharacters (1);
    if (name.isEmpty())
        name = "youtube";
    if (name.length() > 80)
        name = name.substring (0, 80).trim();

    auto file = folder.getChildFile (name + ".wav");
    for (int n = 2; file.existsAsFile() && n < 500; ++n)
        file = folder.getChildFile (name + " " + juce::String (n) + ".wav");

    if (! file.replaceWithData (bytes.getData(), bytes.getSize()))
        return {};
    return file;
}
} // namespace ui
