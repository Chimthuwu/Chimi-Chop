#pragma once

#include <juce_core/juce_core.h>

#include <deque>
#include <map>

#include "SampleLoader.h"
#include "msampler/Audio.h"
#include "msampler/Types.h"

// The multisampler's audio: files decoded once at their own rate, shared by every zone (and by every
// asset with the same contents), charged to one memory pool, and freed only when nothing can still
// be reading them.
namespace chop::ms
{
enum class LoadState { Waiting, Loading, Ready, Missing, Failed, NoRoom, Cancelled };

struct AssetStatus
{
    LoadState state = LoadState::Waiting;
    juce::String message; // why it isn't ready, or a note about one that is
};

bool isContentHash (const std::string&);      // 64 lowercase hex digits
bool isLibraryExtension (const std::string&); // what libraryCopyOf keeps: up to 7 letters and digits, or none

//==============================================================================
// Loads files on its own worker and keeps the results. Message thread only, apart from the worker.
class Registry
{
public:
    explicit Registry (int64_t poolBytes = kPoolBytes);
    ~Registry();

    // A file to load: its library copy if that still holds `hash`, else `file`.
    struct Request
    {
        Id asset = 0;
        juce::File file;        // empty: there is nothing that may be opened
        juce::String shownPath; // for messages
        std::string hash, ext;
    };
    struct Result
    {
        Id asset = 0;
        AssetStatus status;
        std::string hash, ext; // empty if the file could not be copied to the library
        double rate = 0.0;
        int64_t frames = 0;
        int channels = 0;
    };

    void load (Request);       // replaces whatever the asset had, or was loading
    void forget (Id);          // its audio is retired, unless another asset shares it
    void forgetAll();
    void cancelLoading();      // files that aren't in yet become Cancelled
    bool isLoading() const;    // any file
    bool isBusy() const { return ! jobs.empty(); } // files, or copies at lower rates
    bool isLoading (Id, float& progress) const;

    PreparedPtr get (Id) const; // null until it is ready
    // How many copies at lower rates this asset's zones need (see PreparedAsset). They are made once
    // all files are in, if the pool has room, and given up again when a file needs the space.
    void setLevelsNeeded (Id, int levels);

    // Takes in finished work; call it regularly. True if any get() may now return something else.
    bool update (std::vector<Result>& results);
    // Frees replaced audio that no snapshot and no voice uses. Call after collecting snapshots.
    void reclaim();

    Pool& getPool() const { return *pool; }
    size_t numRetired() const { return retired.size(); }

private:
    struct Job
    {
        Request request;       // a file to load ...
        std::string reduceKey; // ... or the audio to make lower-rate copies of
        std::shared_ptr<const DecodedAsset> source;
        std::array<std::shared_ptr<const Pcm>, PreparedAsset::kMaxLevels> reduced;
        int levels = 0;
        std::atomic<bool> cancelled { false };
        std::atomic<bool> started { false };
        std::atomic<float> progress { 0.0f };
        bool unwanted = false; // the asset was replaced or removed (message thread)
        // Written by the worker, read once it hands the job back.
        Result result;
        std::shared_ptr<const DecodedAsset> decoded;
        std::string key;
        bool isFile() const { return reduceKey.empty(); }
    };
    using JobPtr = std::shared_ptr<Job>;
    struct Entry // one per distinct file contents
    {
        PreparedPtr prepared;
        int triedLevels = 0; // asked for already, whether or not there was room
    };
    class Worker;

    void start (const JobPtr&);
    void retire (Entry&);
    void dropUnused();
    bool dropReduced();
    void requestReduced();
    // Worker thread.
    void work (Job&);
    void loadFile (Job&);
    void reduce (Job&);
    Charge reserve (int64_t bytes, const Job&); // may wait for space that is being freed

    std::shared_ptr<Pool> pool;
    std::map<std::string, Entry> entries; // by content
    std::map<Id, std::string> keyOf;      // asset -> content
    std::map<Id, int> levelsNeeded;
    std::vector<PreparedPtr> retired;
    std::vector<JobPtr> jobs;                // everything not handed back yet
    std::atomic<bool> spaceWanted { false }; // a file is waiting for room
    std::atomic<bool> freeing { false };     // retired audio or lower-rate copies are still resident

    std::mutex mutex; // the rest is shared with the worker
    std::deque<JobPtr> queue, finished;
    std::map<std::string, std::weak_ptr<const DecodedAsset>> resident;
    std::unique_ptr<Worker> worker; // last, so it is stopped first

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Registry)
};
} // namespace chop::ms
