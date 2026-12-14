#pragma once

#include "msampler/Assets.h"
#include "msampler/Snapshot.h"
#include "msampler/State.h"

// The multisampler as the rest of the plug-in sees it: the model with its edits, the audio it needs,
// its saved state, and the snapshots for the audio thread. Message thread only, except snapshots().
namespace chop::ms
{
class Instrument
{
public:
    explicit Instrument (int64_t poolBytes = kPoolBytes) : registry (poolBytes) {}

    const Model& getModel() const { return model; }
    // Goes up with every change that a save would see.
    uint64_t getRevision() const { return revision; }

    // Which engine plays the host's notes. Saved with the project; not a host parameter.
    Engine getEngine() const { return engine; } // any thread
    void setEngine (Engine);

    //==============================================================================
    // Samples. Importing starts loading at once and never disturbs what is already there.
    struct ImportResult
    {
        std::vector<Id> assets;
        juce::StringArray rejected; // "name: why"; files that fail while loading are in statusOf()
    };
    ImportResult importFiles (const juce::Array<juce::File>&);
    bool relink (Id asset, const juce::File&); // zones keep pointing at the asset
    bool reload (Id asset);                    // after making room, say
    bool removeAsset (Id);                     // false while a zone uses it
    void cancelLoading() { registry.cancelLoading(); }
    bool isLoading() const { return registry.isLoading(); }
    AssetStatus statusOf (Id asset) const;
    float progressOf (Id asset) const;
    PreparedPtr getAudio (Id asset) const { return registry.get (asset); }

    // Zones and groups. Values are brought into range; references to things that don't exist are
    // cleared. Adding returns 0 at the limit.
    Id addZone (Zone);
    bool setZone (const Zone&); // by its ID
    void removeZones (const std::vector<Id>&);
    Id addGroup (GroupKind, const std::string& name);
    bool setGroup (GroupKind, const Group&);
    void removeGroup (GroupKind, Id); // its zones stay, ungrouped
    void setName (const std::string&);
    void clear(); // back to a new, empty instrument
    const std::vector<ZoneIssue>& getIssues() const { return issues; }
    void removeUnusedAssets();

    // Undo, for this session only. Call checkpoint() before an edit (or a gesture's first one).
    void checkpoint();
    bool undo() { return step (undoStack, redoStack); }
    bool redo() { return step (redoStack, undoStack); }
    bool canUndo() const { return ! undoStack.empty(); }
    bool canRedo() const { return ! redoStack.empty(); }

    //==============================================================================
    // Call about 30 times a second: takes in loaded files, publishes edits (one snapshot a call at
    // most) and frees what nothing uses any more. True if something changed.
    // The instrument's pitch control only decides which lower-rate copies are worth having.
    bool update (double hostRate, double pitch = 0.0);

    juce::ValueTree saveState (int quota = kStateQuota) const;
    // Replaces everything. The chopper is selected unless the state is valid and says otherwise.
    // Never throws. A state this version can't use is kept, and saved back until something is edited.
    StateResult restoreState (const juce::ValueTree&) noexcept;
    const juce::StringArray& getRestoreNotes() const { return restoreNotes; } // what went wrong, if anything

    SnapshotChannel& snapshots() { return channel; }
    Registry& getRegistry() { return registry; }

private:
    void changed (bool playback = true);
    void startLoad (const Asset&, bool fromProject);
    void cleanReferences (Zone&) const;
    bool step (std::vector<Model>& from, std::vector<Model>& to);
    void setModel (Model);

    Model model;
    std::vector<Model> undoStack, redoStack; // newest last
    std::atomic<Engine> engine { Engine::Chopper };
    uint32_t instrumentNumber = 1; // see Snapshot::instrument
    std::map<Id, AssetStatus> status;
    std::vector<ZoneIssue> issues;
    juce::StringArray restoreNotes;
    juce::ValueTree preserved; // a state this version couldn't use (see restoreState)
    uint64_t revision = 1;
    bool publishNeeded = true;
    double lastHostRate = 0.0, lastPitch = 0.0;

    Registry registry;
    SnapshotChannel channel; // after the registry: the snapshots go first

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Instrument)
};
} // namespace chop::ms
