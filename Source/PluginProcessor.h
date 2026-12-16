#pragma once

#include <juce_audio_processors/juce_audio_processors.h>

#include <bitset>
#include <map>
#include <set>

#include "Pattern.h"
#include "Sequence.h"
#include "Renderer.h"
#include "SampleLoader.h"
#include "msampler/Instrument.h"
#include "msampler/Player.h"
#include "ui/Theme.h"

namespace ui { struct PadFace; }

class FlayrChopProcessor : public juce::AudioProcessor,
                           public juce::ChangeBroadcaster,
                           private juce::Timer
{
public:
    FlayrChopProcessor();
    ~FlayrChopProcessor() override;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override { multiPlayer.reset(); }
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    // A pad in Trigger mode keeps sounding after note-off, so the host is told how much audio can
    // still come out (updated from the voices on the audio thread, capped).
    double getTailLengthSeconds() const override { return tailEstimate.load (std::memory_order_relaxed); }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    // A saved state as XML, or nullptr if it breaks any limit untrusted project data must keep to
    // (size, nesting, no DTDs). Pure; safe on any thread.
    static std::unique_ptr<juce::XmlElement> parseState (const void* data, int sizeInBytes);
    // Projects past this are refused unread. A full chopper project is ~30 KB; a full keymap (256
    // samples, longest names, every per-sample setting) with the longest file paths comes to ~260 KB.
    static constexpr int kMaxStateBytes = 320 * 1024;
    static constexpr int kMaxStateElements = 512;    // a full project is ~100
    static constexpr int kMaxStateDepth = 8;         // a full project is 3
    static constexpr int kMaxStateEntities = 4096;   // '&': a full project has one per '&', '<', '"' in its paths
    static constexpr int kMaxStateAttributes = 4096; // '=': a full project has ~1,100

    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
    static BusesProperties makeBuses();
    static juce::String stemLevelId (int s) { return "stemLevel" + juce::String (s); }
    static juce::String stemMuteId (int s) { return "stemMute" + juce::String (s); }
    static juce::String stemSoloId (int s) { return "stemSolo" + juce::String (s); }

    //==============================================================================
    // Message thread API for the editor.
    enum class Busy { None, Loading, Separating, Exporting };

    void loadFile (const juce::File&);
    void separateStems();
    void cancelStems();
    void removeStems();
    void chop (chop::analysis::ChopMode, int count, int firstPad, double beatsPerCue = 1.0);
    void clearPads (int firstPad, int count);

    // Auto-chop modes beyond chop(): favorites are always left alone.
    void slicerFromPlayhead (int firstPad, int count, double beatsApart);
    void randomCues (int firstPad, int count);
    void keyShiftPad (int sourcePad, int firstPad); // copies one pad across a bank, -7..+8 semitones

    // Transport: plays the whole track from the playhead (independent of the DAW's transport).
    void play();
    void stop();
    bool isPlaying() const { return sampler.isPreviewing(); }
    double getPlayhead() const; // seconds into the source
    void setPlayhead (double seconds);

    // Cues. An empty pad hit (click, key or MIDI) drops a cue at the playhead.
    void setCueAtPlayhead (int pad);
    void createSliceAtPlayhead (int pad);
    void assignSliceRange (int pad, double start, double end);
    bool reverseSlices (const std::vector<int>& which);
    bool transposeSlices (const std::vector<int>& which, int semitones);
    bool scaleSliceSpeed (const std::vector<int>& which, double factor);
    bool toggleSliceRepitch (const std::vector<int>& which);
    bool allSlicesRepitch() const; // every populated pad plays in Repitch (tape) mode
    void nudge (const std::vector<int>& pads, double seconds);
    void setEnd (int pad, double seconds);
    void deletePads (const std::vector<int>& pads);
    void movePads (const std::vector<int>& from, int toFirst, bool copy); // keeps their layout
    void copyPadsToClipboard (const std::vector<int>& from);
    bool canPastePadsAt (int toFirst) const;
    void pastePadsAt (int toFirst);
    int firstEmptyPad (int bankHint) const;

    // Selection (message thread). selectedPad is the primary one the inspector shows.
    std::vector<int> getSelection() const;
    bool isSelected (int pad) const { return selection.test ((size_t) pad); }
    void select (int pad, bool additive, bool keepGroup = false);
    void selectAll (int bank);             // every populated pad in a bank; bank < 0: in every bank
    void selectRange (int pad);            // shift-click: everything from the anchor pad to this one

    // Tracks: every sample loaded into the chopper. One is on screen (the waveform, tempo, key, stems and
    // everything above edit it); the pads of the others keep playing, each from its own track.
    static constexpr int kMaxTracks = 16;
    struct TrackInfo
    {
        int id = 0;
        juce::String name;
        bool onScreen = false, missing = false, loading = false;
    };
    std::vector<TrackInfo> getTracks() const; // by id: the order they came in
    int getActiveTrack() const { return activeTrack; }
    bool showTrack (int id);                  // puts it on screen; false while a job runs
    void removeTrack (int id);                // and clears its pads; one undo step brings both back
    void addTrack (const juce::File&);        // a new track beside the others
    void addTracks (const juce::Array<juce::File>&); // several: loaded one after another, the first shown
    const chop::LoadedSample* getTrackSample (int id) const; // nullptr while missing or loading
    const chop::LoadedSample* getPadSample (int pad) const;  // of the pad's track
    bool padOnScreen (int pad) const;         // a slice of the track on screen
    int trackOfPad (int pad) const { return juce::isPositiveAndBelow (pad, chop::kNumPads) ? pads[(size_t) pad].track : -1; }

    bool hasSample() const { return sample != nullptr; }
    const chop::LoadedSample* getSample() const { return sample.get(); }
    // The resampled source (mix and stems) with its immutable display envelopes. Message thread;
    // nullptr until a track has loaded.
    const chop::Source* getSource() const { return source.get(); }
    juce::String getFileName() const { return sample ? sampleOriginal.getFileNameWithoutExtension() : missingFile.getFileNameWithoutExtension(); }
    juce::File getLibraryCopy() const { return sampleLibrary; }
    bool isFileMissing() const { return sample == nullptr && missingFile != juce::File(); }
    juce::File getMissingFile() const { return missingFile; }
    Busy getBusy() const { return busy; }
    float getProgress() const { return progress.load(); }
    juce::String getStatus() const { return status; }
    void setStatus (const juce::String& s) { status = s; sendChangeMessage(); }
    bool isRendering() const { return renderer.busy.load(); }
    bool isDraft() const { const auto* r = rendered.get(); return r != nullptr && r->draft; }

    const juce::StringArray& getStemNames() const { return stemNames; }
    int numStems() const { return stemNames.size(); }

    chop::Pad getPad (int i) const { return pads[(size_t) i]; }
    void setPad (int i, const chop::Pad&, const juce::String& editName = "Change pad");
    // Applies one edit to every pad in the list and publishes a single snapshot: a multi-pad
    // gesture must not allocate and notify once per pad.
    void updatePads (const std::vector<int>& which, const std::function<void (chop::Pad&)>& edit,
                     const juce::String& editName = "Change pads");
    // Generation of the published pad table: one batch edit is one publication.
    uint64_t padPublicationGen() const { const auto* t = padTable.get(); return t != nullptr ? t->gen : 0; }

    // Session undo history (pad layout and processing, tempo/key, MIDI note map). A gesture that
    // repeats the same edit within a second is coalesced into one step, so a slider drag is one undo.
    void beginEdit (const juce::String& name);
    bool undo();
    bool redo();
    bool canUndo() const { return ! undoStack.empty(); }
    bool canRedo() const { return ! redoStack.empty(); }
    juce::String undoName() const { return undoStack.empty() ? juce::String() : undoStack.back().name; }
    juce::String redoName() const { return redoStack.empty() ? juce::String() : redoStack.back().name; }
    void clearHistory();

    // INIT: back to how the plug-in starts — no track loaded, default pads, notes, parameters,
    // step row and an empty multisampler on the chopper engine. The appearance theme is kept.
    // A running job (tracks loading, stems, an export) is cancelled first; INIT doesn't wait.
    bool initialise();

    // MIDI note each pad listens to (default C1 + pad). Notes stay unique: assigning one that another
    // pad uses swaps the two.
    int getPadNote (int pad) const;
    void setPadNote (int pad, int note);
    void resetPadNotes();
    void startMidiLearn (int pad); // the next incoming note-on is assigned to this pad
    void cancelMidiLearn();
    bool isMidiLearning() const { return learnPad.load (std::memory_order_relaxed) >= 0; }
    int getMidiLearnPad() const { return learnPad.load (std::memory_order_relaxed); }

    // Kits: a playable pad layout (cues, processing, note map, tempo/key and source path) saved
    // separately from a DAW project. Referenced, not embedded: the source audio stays where it is.
    bool saveKit (const juce::File&, juce::String& error);
    bool loadKit (const juce::File&, juce::String& error);
    void setCue (int pad, double seconds); // snaps to the nearest transient when snap is on
    double padEnd (int pad) const;          // resolved end in seconds
    int padAtTime (double seconds) const;   // which pad's slice contains this time (-1 none)

    double getSampleBpm() const { return sampleBpm; }
    void setSampleBpm (double, bool fromUser = true);
    float getBpmConfidence() const { return sample ? sample->analysis.bpmConfidence : 0.0f; }
    float getKeyConfidence() const { return sample ? sample->analysis.keyConfidence : 0.0f; }
    bool isBpmFromUser() const { return bpmFromUser; }
    bool isKeyFromUser() const { return keyFromUser; }
    bool isRefinedFromStems() const { return refinedFromStems; }
    int getSampleKey() const { return sampleKey; }
    bool isSampleMinor() const { return sampleMinor; }
    void setSampleKey (int key, bool minor, bool fromUser = true);
    int getTargetKey() const; // sample key + key shift
    double getTargetBpm() const;
    double getSpeed() const;
    double getHostBpm() const { return hostBpm.load(); }

    void triggerFromUI (int note, bool on); // computer-keyboard performance keys
    // The keymap editor's own notes; velocity 0 releases.
    void triggerMultiFromUI (int note, int velocity);
    // Audition one zone on its own (the editor's double-click): exactly that zone sounds, at its
    // root pitch. Velocity 0 stops the preview.
    void triggerMultiAudition (chop::ms::Id zone, int velocity);
    // Which editor view is showing (the editor writes it; pad faces read it).
    std::atomic<bool> keymapView { false };
    bool isKeymapView() const { return keymapView.load (std::memory_order_relaxed); }
    void setKeymapView (bool on) { keymapView.store (on, std::memory_order_relaxed); }
    // Keys held on the multisampler, from anywhere: for display.
    std::array<std::atomic<bool>, 128> multiKeysDown {};
    const auto& getMultiHeads() const { return multiPlayer.shownHeads; } // where its voices are, for display
    bool multiListView = false; // the multisampler shows rows instead of the map
    // While the multisampler plays, a pad shows its samples: set by its editor (message thread).
    std::function<void (int pad, ui::PadFace&, juce::Graphics&)> multiPadFace;
    void triggerPadFromUI (int pad, bool on); // absolute pad audition
    bool padPlaysMulti (int pad) const;        // a key mapping plays on this pad's note (or names this pad)

    // Current audio for exports and drag-out (message thread).
    const chop::Rendered* currentRender() const { return rendered.get(); }
    // One pad, rendered through the same sampler the plug-in plays with (so the file sounds like what
    // was auditioned) and written block by block. Synchronous: used by drag-to-export.
    juce::File exportSlice (int pad, const juce::File& folder);
    // Track and bank exports run on the worker when async is true, with progress and cancellation.
    bool exportAll (const juce::File& folder, bool stems, bool async = false);
    bool exportBank (const juce::File& folder, int bankIndex, bool async = false);
    void cancelWork();

    // The second engine: an instrument of zones, with its own samples, memory and saved state. It
    // shares nothing with the pads. Nothing plays it yet.
    chop::ms::Instrument& getMultisampler() { return multisampler; }

    // UI state, saved with the project.
    int selectedPad = 0;
    int selectionAnchor = 0; // where a shift-click range starts: the last pad picked without shift
    int bank = 0;
    int chopModeUI = 0, chopCountUI = 16;
    bool snapUI = true;
    // Follow MIDI: a pad played from the host's MIDI becomes the selected pad. Off by default, so a
    // playing pattern doesn't pull the editor away from the pad being tweaked.
    bool followMidiUI = false;
    // The instrument LFO's place in its cycle (0..1), for the editor's scope; -1 while it moves nothing
    // and so doesn't run. Written by the audio thread every block.
    std::atomic<float> lfoPhaseUI { -1.0f };

    // The live palette for this instance. Message thread only: it is written by the appearance panel
    // and the project-state restore, read by every UI component and by the LookAndFeel.
    ui::Theme theme;

    // Set by the standalone app (it owns the audio device); empty inside a plug-in host.
    static inline std::function<void()> showAudioSettings;

    juce::AudioProcessorValueTreeState apvts;
    chop::Sampler sampler;
    std::atomic<double> hostBpm { 0.0 };
    std::atomic<bool> hostPlaying { false };
    std::atomic<double> tailEstimate { 0.0 };
    // The step row: one bar of sixteen steps that play a pad (a slice is a pad) or a note. Set from
    // the message thread; the audio thread generates the notes. Its pads: two or more selected pads,
    // else every pad in the bank, for the presets to fill with.
    void setSequence (const chop::Sequence&);
    chop::Sequence getSequence() const;
    void setStep (int index, const chop::Step&);
    chop::Step getStep (int index) const;
    void applySequencePreset (int index); // fills the row from a built-in rhythm (-1: custom)
    int getSequencePreset() const { return sequencePreset.load(); }
    void setSequenceRunning (bool);
    bool isSequenceRunning() const { return sequenceRunning.load(); }
    void setSequenceRate (int index);
    int getSequenceRate() const { return sequenceRate.load(); }
    void setSequenceGate (float fraction); // 0.1 .. 1.0 of each step
    float getSequenceGate() const { return sequenceGate.load(); }
    void refreshSequencePads();
    std::vector<int> getSequencePads() const;
    int getSequenceStep() const { return sequenceStep.load(); } // -1 when stopped
    // Writes the row, as played on its pads, to a .mid file (empty File if there is nothing to write).
    juce::File exportSequenceMidi (const juce::File& folder) const;

    std::atomic<int> learnPad { -1 };
    std::atomic<int> learnedNote { -1 };

    // Mono output is rendered here and mixed down; sized in prepareToPlay, never on the audio thread.
    std::vector<float> monoScratch;

private:
    void timerCallback() override;
    void publishPads();
    void publishSource (std::vector<chop::StereoPtr> stemsAtFileRate, juce::StringArray names);
    chop::RenderSettings currentRenderSettings() const;
    chop::Globals readGlobals() const;
    void runJob (std::function<void()> job);
    bool runExportJob (std::function<bool()> body, const juce::File& folder);

    struct HistoryEntry
    {
        int track = 0; // whose tempo and key these are
        std::array<chop::Pad, chop::kNumPads> pads {};
        std::array<int, chop::kNumPads> notes {};
        double bpm = 120.0, firstBeat = 0.0;
        int key = 0;
        bool minor = false, bpmFromUser = false, keyFromUser = false;
        juce::String name;
        int reopenTrack = -1; // applying this entry brings back that closed track (undoing a close); ids start at 0
        int closeTrack = -1;  // applying this entry closes that track again (redoing a close)
    };
    std::array<int, chop::kNumPads> padNote {};
    std::vector<HistoryEntry> undoStack, redoStack;
    juce::String lastEditName;
    double lastEditTime = 0.0;
    bool restoringHistory = false;
    HistoryEntry captureHistory (const juce::String& name) const;
    void applyHistory (const HistoryEntry&);
    void applyPadState (const juce::ValueTree& sample);
    void applyLoaded (std::shared_ptr<chop::LoadedSample>, bool keepPads);
    void applyRefined (const std::shared_ptr<chop::LoadedSample>&, const chop::analysis::Result&);
    void handleMidi (const juce::MidiMessage&, int sampleOffset, double ppqAtBlock, double bpm, bool playing, int blockSize);
    void fireNote (int note, float velocity);
    double quantizeGridBeats() const;

    // Audio data published to the audio thread.
    chop::Published<chop::Rendered> rendered;
    chop::Published<chop::KeysRender> keysRendered;
    chop::Published<chop::PadRenders> padRendered;
    chop::Published<chop::PadTable> padTable;
    chop::Renderer renderer { rendered, keysRendered, padRendered };
    std::bitset<chop::kNumPads> selection;
    std::vector<std::pair<int, chop::Pad>> padClipboard;
    double playheadSec = 0.0;

    // Transport commands into the audio thread, and cue hits coming back from MIDI.
    std::atomic<int> transportCmd { 0 };   // 1 play, 2 stop
    std::atomic<double> transportFrom { 0.0 };
    std::atomic<double> idlePlayhead { 0.0 }; // where play starts when stopped
    juce::AbstractFifo cueFifo { 64 };
    std::array<std::pair<int, float>, 64> cueHits {};
    bool toggleSliceFlag (const std::vector<int>& which, bool chop::Pad::* flag, const juce::String& editName);
    void drainCueHits();
    std::atomic<int> midiHitPad { -1 }; // the pad the host's last note-on hit, for Follow MIDI
    void followMidiHit();

    // Message-thread model.
    std::shared_ptr<chop::LoadedSample> sample;
    chop::SourcePtr source;
    juce::StringArray stemNames;
    std::array<chop::Pad, chop::kNumPads> pads {};
    double sampleBpm = 120.0, sampleFirstBeat = 0.0;
    bool bpmFromUser = false, keyFromUser = false, refinedFromStems = false;
    int sampleKey = 0;
    bool sampleMinor = false;
    juce::File missingFile;
    juce::File sampleOriginal, sampleLibrary; // what the loaded sample saves as "path" and "libraryPath"
    uint64_t loadGeneration = 0;              // only the newest load's result is applied
    void restoreSample (const juce::String& path, const juce::String& libraryPath);
    enum class LoadInto { Screen, NewTrack };
    void loadCandidates (const juce::File& original, std::vector<juce::File> candidates, const juce::File& knownLibraryCopy, LoadInto = LoadInto::Screen);

    // The tracks not on screen, with everything the members above hold for the one that is.
    struct Track
    {
        int id = 0;
        std::shared_ptr<chop::LoadedSample> sample;
        chop::SourcePtr source;
        juce::StringArray stemNames;
        double bpm = 120.0, firstBeat = 0.0, sourceRate = 0.0;
        int key = 0;
        bool minor = false, bpmFromUser = false, keyFromUser = false, refinedFromStems = false;
        juce::File original, library, missing;
    };
    std::vector<Track> parked;
    // Closed tracks, audio and all, kept while an undo or redo step can still bring them back.
    struct ClosedTrack
    {
        Track track;
        bool wasActive = false;
    };
    std::map<int, ClosedTrack> closedTracks;
    void closeTrackNow (int id);
    void reopenTrack (int id);
    void pruneClosedTracks();
    int activeTrack = 0, nextTrackId = 1;
    std::vector<juce::ValueTree> pendingTracks; // saved ones still to load, one after another
    bool loadingTrack = false;
    Track parkActive();
    void unpark (Track&&);
    const Track* findParked (int id) const;
    double trackLength (int id) const;
    double speedFor (double bpm) const;
    double targetBpmFor (double bpm) const;
    uint64_t renderKeyOf (const Track&) const;
    std::array<uint64_t, chop::kNumPads> renderKeys() const;
    std::array<uint64_t, chop::kNumPads> publishedKeys {};
    uint64_t publishedSource = 0;
    void restoreTracks (const juce::ValueTree& sampleState); // a project's or a kit's
    void loadNextTrack();
    void chopOntoEmptyBank();
    juce::ValueTree trackState (const Track&) const;
    Busy busy = Busy::None;
    std::atomic<float> progress { 0.0f };
    juce::String status;
    uint64_t sourceCounter = 0;
    std::atomic<double> hostRate { 0.0 };
    double sourceRate = 0.0;

    // Background work: one job at a time; results come back through the inbox on the timer.
    class JobThread;
    std::unique_ptr<JobThread> worker;
    std::atomic<bool> cancelJob { false };
    std::mutex inboxMutex;
    std::vector<std::function<void()>> inbox;
    std::unique_ptr<juce::ValueTree> pendingPadState; // pads restored with a project, applied after load

    // Project state across threads (see getStateInformation).
    void restoreState (const void* data, int sizeInBytes);
    void applyState (const juce::XmlElement&);
    static juce::ValueTree cleanSampleState (const juce::ValueTree&);
    juce::ValueTree cleanParameterState (const juce::ValueTree&) const;
    juce::ValueTree buildSampleState() const;
    juce::ValueTree buildUiState() const;
    int multisamplerQuota() const;
    void refreshStateSnapshot();
    std::mutex stateMutex;
    juce::ValueTree snapshotSample { "Sample" }, snapshotUi { "UI" }, snapshotMultisampler { chop::ms::kStateTag };
    std::pair<uint64_t, int> multisamplerSaved {}; // the revision and quota that one was made with
    std::unique_ptr<juce::MemoryBlock> pendingState; // restored off the message thread, not applied yet
    uint64_t stateGeneration = 0;
    int snapshotTicks = 0;
    std::shared_ptr<int> lifetime = std::make_shared<int> (0);

    // The key mappings beside the pads: one instrument. The host's notes go to both (see
    // routeMidi), and both always render.
    chop::ms::Instrument multisampler;
    chop::ms::Player multiPlayer; // after the instrument: its voices go first
    juce::MidiBuffer multiMidi;   // the host's notes for the mappings, plus the row's note steps
    juce::MidiBuffer routeScratch; // routeMidi's filtered pad copy, kept for its capacity
    std::array<std::array<float, 256>, 2> multiScratch {};
    std::atomic<float>*rawMultiGain = nullptr, *rawMultiSelect = nullptr, *rawMultiPlay = nullptr, *rawMultiVelocity = nullptr, *rawMultiMono = nullptr, *rawMultiGlide = nullptr, *rawMultiBend = nullptr, *rawMultiLive = nullptr, *rawMultiPitch = nullptr, *rawMultiAttack = nullptr, *rawMultiRelease = nullptr;
    static constexpr std::array<const char*, 15> kMultiShapeIds { "msDecay", "msSustain", "msCutoff", "msResonance", "msHighPass", "msFilterEnv", "msFilterAttack",
                                                                  "msFilterDecay", "msFilterSustain", "msFilterRelease", "msPitchEnv", "msPitchAttack",
                                                                  "msPitchDecay", "msPitchSustain", "msPitchRelease" };
    std::array<std::atomic<float>*, 15> rawMultiShape {};
    chop::ms::Controls readMultiControls() const;
    chop::ms::Mods readGlobalMods() const;
    struct RawOsc
    {
        std::atomic<float>*wave = nullptr, *rate = nullptr, *sync = nullptr, *division = nullptr, *smooth = nullptr;
        std::array<std::atomic<float>*, chop::ms::numModTargets> to {};
        std::array<std::atomic<float>*, chop::ms::Mods::numStepTargets> steps {}; // the row's pad, note, velocity
    };
    std::array<RawOsc, 2> rawMods {}; // the LFO's, the random's
    chop::ms::ModRunner globalLfo, globalRandom; // audio thread
    void routeMidi (juce::MidiBuffer&);
    void playMultiEvent (const juce::MidiMessageMetadata&);

    // UI note queue into the audio thread.
    juce::AbstractFifo uiFifo { 256 };
    std::array<std::pair<int, bool>, 256> uiNotes {};
    juce::AbstractFifo uiMultiFifo { 256 };
    struct MultiUiNote
    {
        int note = 0, velocity = 0;
        chop::ms::Id zone = 0; // audition this zone instead of resolving the note, when set
    };
    std::array<MultiUiNote, 256> uiMultiNotes {};
    juce::AbstractFifo uiPadFifo { 256 };
    std::array<std::pair<int, bool>, 256> uiPadHits {};

    // Quantized hits waiting for the grid.
    struct Pending
    {
        int note = -1;
        float velocity = 0.0f;
        int64_t samplesLeft = 0;
        bool releaseAfter = false;
        int channel = 1;
        int pad = -1;
    };
    std::array<Pending, 64> pending {};

    // Step playback (audio thread state, plus the settings the UI writes).
    void generateSequence (juce::MidiBuffer&, int numSamples, double hostBpm, double ppq, bool sync,
                           const chop::Context&, const chop::ms::Mods&);
    struct StepOff { int note = -1; int64_t left = 0; bool multi = false; };
    std::atomic<int> sequencePreset { 0 }, sequenceRate { 1 }, sequenceStep { -1 }, sequencePadCount { 0 };
    std::atomic<bool> sequenceRunning { false };
    std::atomic<float> sequenceGate { 0.8f };
    std::array<std::atomic<uint64_t>, chop::Sequence::numSteps> sequenceData {};
    static_assert (std::atomic<uint64_t>::is_always_lock_free, "a step is read on the audio thread");
    chop::StepDice stepDice; // audio thread: each step's CHANCE
    std::array<std::atomic<int>, chop::kNumPads> sequencePads {};
    std::array<StepOff, 64> stepOffs {};
    chop::ms::ModRunner stepLfo, stepRandom; // the instrument's, sampled for the row
    double sequenceFreeBeat = 0.0;
    bool sequenceWasRunning = false;
    std::array<bool, 128> held {};

    std::atomic<float>* rawVolume = nullptr;
    std::atomic<float>* rawOtt = nullptr;
    std::atomic<float>*rawPan = nullptr, *rawPerNote = nullptr;
    std::array<std::atomic<float>*, 16> rawSpread {}; // per note, see kSpreadParams
    std::atomic<float>* rawFilter = nullptr;
    std::atomic<float>* rawMono = nullptr;
    std::atomic<float>* rawKeys = nullptr;
    std::atomic<float>* rawQuantize = nullptr;
    std::array<std::atomic<float>*, chop::kMaxStems> rawStemLevel {}, rawStemMute {}, rawStemSolo {};
    std::atomic<int> keysPadAudio { 0 };
    std::atomic<int> numStemsAudio { 0 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (FlayrChopProcessor)
};
