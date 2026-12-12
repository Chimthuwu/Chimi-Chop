// The standalone app: JUCE's stock standalone shell, with a dark title bar, cooler window buttons
// and no "Options" button. The audio / MIDI settings it held now live in the appearance panel
// (FlayrChopProcessor::showAudioSettings), so they stay one click away.
//
// Built only into the Standalone target, which defines JUCE_USE_CUSTOM_PLUGIN_STANDALONE_APP so
// JUCE does not also provide its own application class.
#include <juce_core/system/juce_TargetPlatform.h>

#if JucePlugin_Build_Standalone

#include <juce_audio_plugin_client/detail/juce_CheckSettingMacros.h>
#include <juce_audio_plugin_client/detail/juce_IncludeSystemHeaders.h>
#include <juce_audio_plugin_client/detail/juce_IncludeModuleHeaders.h>
#include <juce_gui_basics/native/juce_WindowsHooks_windows.h>
#include <juce_audio_plugin_client/detail/juce_PluginUtilities.h>

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_audio_plugin_client/Standalone/juce_StandaloneFilterWindow.h>

#include "PluginProcessor.h"

namespace juce
{
namespace
{
const Colour kBarTop (0xff10141b), kBarBottom (0xff07090d), kEdge (0xff000000), kAccent (0xff3ce6c5), kSky (0xff6fc8ff);

// A dark, slim title bar with the title in the same white-to-sky tint as the app's buttons.
class ChimiWindowLookAndFeel final : public LookAndFeel_V4
{
public:
    ChimiWindowLookAndFeel()
    {
        setColour (ResizableWindow::backgroundColourId, kBarBottom);
        setColour (DocumentWindow::textColourId, Colours::white);
    }

    void drawDocumentWindowTitleBar (DocumentWindow& w, Graphics& g, int width, int height, int, int, const Image*, bool) override
    {
        g.setGradientFill (ColourGradient (kBarTop, 0.0f, 0.0f, kBarBottom, 0.0f, (float) height, false));
        g.fillRect (0, 0, width, height);
        g.setColour (Colours::white.withAlpha (0.06f));
        g.drawHorizontalLine (0, 0.0f, (float) width);
        g.setColour (kAccent.withAlpha (0.35f));
        g.drawHorizontalLine (height - 1, 0.0f, (float) width);

        g.setGradientFill (ColourGradient (Colours::white, 0.0f, (float) height * 0.25f, kSky, 0.0f, (float) height * 0.9f, false));
        g.setFont (Font (FontOptions ((float) height * 0.46f, Font::bold)));
        g.drawText (w.getName().toUpperCase(), 0, 0, width, height, Justification::centred, true);
    }

    Button* createDocumentWindowButton (int buttonType) override
    {
        struct WindowButton final : Button
        {
            WindowButton (int t) : Button (t == DocumentWindow::closeButton ? "close" : "minimise"), type (t) {}
            void paintButton (Graphics& g, bool over, bool down) override
            {
                const bool isClose = type == DocumentWindow::closeButton;
                auto r = getLocalBounds().toFloat().reduced (3.0f, 4.0f);
                const auto hot = isClose ? Colour (0xffff4d5e) : kAccent;
                // A small beveled plate: dark face, black outline, a lit top edge; it glows on hover.
                g.setGradientFill (ColourGradient ((down ? hot.darker (0.5f) : Colour (0xff222a36)).brighter (over ? 0.15f : 0.0f), 0.0f, r.getY(),
                                                   Colour (0xff0d1118), 0.0f, r.getBottom(), false));
                g.fillRoundedRectangle (r, 5.0f);
                g.setColour (Colours::white.withAlpha (0.12f));
                g.drawRoundedRectangle (r.reduced (1.0f).withBottom (r.getCentreY()), 4.0f, 1.0f);
                g.setColour (over ? hot : Colours::black.withAlpha (0.9f));
                g.drawRoundedRectangle (r, 5.0f, over ? 1.4f : 1.2f);

                const auto c = r.getCentre();
                const auto ink = over ? hot.brighter (0.4f) : Colour (0xffcfe9ff);
                g.setColour (ink);
                if (isClose)
                {
                    Path x;
                    x.startNewSubPath (c.x - 4.5f, c.y - 4.5f);
                    x.lineTo (c.x + 4.5f, c.y + 4.5f);
                    x.startNewSubPath (c.x + 4.5f, c.y - 4.5f);
                    x.lineTo (c.x - 4.5f, c.y + 4.5f);
                    g.strokePath (x, PathStrokeType (1.7f, PathStrokeType::curved, PathStrokeType::rounded));
                }
                else
                    g.fillRoundedRectangle (c.x - 5.0f, c.y + 2.5f, 10.0f, 2.0f, 1.0f);
            }
            int type;
        };
        return new WindowButton (buttonType);
    }

    void positionDocumentWindowButtons (DocumentWindow&, int titleBarX, int titleBarY, int titleBarW, int titleBarH,
                                        Button* minimise, Button*, Button* close, bool) override
    {
        const int size = titleBarH - 4;
        int x = titleBarX + titleBarW - size - 6;
        if (close != nullptr)
        {
            close->setBounds (x, titleBarY + 2, size + 6, size);
            x -= size + 8;
        }
        if (minimise != nullptr)
            minimise->setBounds (x, titleBarY + 2, size + 6, size);
    }
};

class ChimiWindow final : public StandaloneFilterWindow
{
public:
    using StandaloneFilterWindow::StandaloneFilterWindow;

    void setUp()
    {
        setLookAndFeel (&windowLook);
        setBackgroundColour (kBarBottom);
        setTitleBarHeight (30);
        // The base class adds an "Options" button; hide it (its audio settings are in the appearance panel).
        for (auto* child : getChildren())
            if (auto* b = dynamic_cast<TextButton*> (child); b != nullptr && b->getButtonText() == "Options")
                b->setVisible (false);
        lookAndFeelChanged();
        resized();
        repaint();
    }

    ~ChimiWindow() override { setLookAndFeel (nullptr); }

private:
    ChimiWindowLookAndFeel windowLook;
};
} // namespace

class ChimiStandaloneApp final : public JUCEApplication
{
public:
    ChimiStandaloneApp()
    {
        PropertiesFile::Options options;
        options.applicationName = CharPointer_UTF8 (JucePlugin_Name);
#if FLAYR_CHOP_TEST_HOOKS
        options.filenameSuffix = ".test.settings"; // a test build leaves the real app's session alone
#else
        options.filenameSuffix = ".settings";
#endif
        options.osxLibrarySubFolder = "Application Support";
       #if JUCE_LINUX || JUCE_BSD
        options.folderName = "~/.config";
       #else
        options.folderName = "";
       #endif
        appProperties.setStorageParameters (options);
    }

    const String getApplicationName() override { return CharPointer_UTF8 (JucePlugin_Name); }
    const String getApplicationVersion() override { return JucePlugin_VersionString; }
    bool moreThanOneInstanceAllowed() override { return true; }
    void anotherInstanceStarted (const String&) override {}

    std::unique_ptr<StandalonePluginHolder> createPluginHolder()
    {
       #ifdef JucePlugin_PreferredChannelConfigurations
        constexpr StandalonePluginHolder::PluginInOuts channels[] { JucePlugin_PreferredChannelConfigurations };
        const Array<StandalonePluginHolder::PluginInOuts> channelConfig (channels, juce::numElementsInArray (channels));
       #else
        const Array<StandalonePluginHolder::PluginInOuts> channelConfig;
       #endif
        return std::make_unique<StandalonePluginHolder> (appProperties.getUserSettings(), false, String {}, nullptr, channelConfig, false);
    }

    void initialise (const String&) override
    {
        if (Desktop::getInstance().getDisplays().displays.isEmpty())
        {
            pluginHolder = createPluginHolder();
            return;
        }

        mainWindow = std::make_unique<ChimiWindow> (getApplicationName(), kBarBottom, createPluginHolder());
        mainWindow->setUp();
        FlayrChopProcessor::showAudioSettings = [this] {
            if (mainWindow != nullptr && mainWindow->pluginHolder != nullptr)
                mainWindow->pluginHolder->showAudioSettingsDialog();
        };
        mainWindow->setVisible (true);
    }

    void shutdown() override
    {
        FlayrChopProcessor::showAudioSettings = nullptr;
        pluginHolder = nullptr;
        mainWindow = nullptr;
        appProperties.saveIfNeeded();
    }

    void systemRequestedQuit() override
    {
        if (pluginHolder != nullptr)
            pluginHolder->savePluginState();
        if (mainWindow != nullptr)
            mainWindow->pluginHolder->savePluginState();

        if (ModalComponentManager::getInstance()->cancelAllModalComponents())
            Timer::callAfterDelay (100, [] {
                if (auto app = JUCEApplicationBase::getInstance())
                    app->systemRequestedQuit();
            });
        else
            quit();
    }

private:
    ApplicationProperties appProperties;
    std::unique_ptr<ChimiWindow> mainWindow;
    std::unique_ptr<StandalonePluginHolder> pluginHolder;
};
} // namespace juce

START_JUCE_APPLICATION (juce::ChimiStandaloneApp)

#endif
