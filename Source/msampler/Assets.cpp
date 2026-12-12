#include "msampler/Assets.h"

#include "stems/Resampler.h"
#include "stems/Stems.h"

namespace chop::ms
{
namespace
{
constexpr int kReadBlock = 1 << 16; // readAll's: it asks whether it was cancelled once per block
constexpr int64_t kReadScratch = 2 * (int64_t) kReadBlock * (int64_t) sizeof (float);
constexpr double kMaxWaitMs = 5000.0;

// Straight from the decoded audio: a full-length mono copy just for the display would be one more
// large buffer to account for.
void makeOverview (DecodedAsset& d)
{
    const int n = d.pcm.frames();
    const int points = juce::jmin (kOverviewPoints, n);
    d.overviewMin.resize ((size_t) points);
    d.overviewMax.resize ((size_t) points);
    const float* l = d.pcm.left();
    const float* r = d.pcm.right();
    for (int p = 0; p < points; ++p)
    {
        const int a = (int) ((int64_t) n * p / points), b = (int) ((int64_t) n * (p + 1) / points);
        float lo = 0.5f * (l[a] + r[a]), hi = lo;
        for (int i = a + 1; i < b; ++i)
        {
            const float v = 0.5f * (l[i] + r[i]);
            lo = juce::jmin (lo, v);
            hi = juce::jmax (hi, v);
        }
        d.overviewMin[(size_t) p] = lo;
        d.overviewMax[(size_t) p] = hi;
    }
}
} // namespace

bool isContentHash (const std::string& s)
{
    return s.size() == 64 && s.find_first_not_of ("0123456789abcdef") == std::string::npos;
}

bool isLibraryExtension (const std::string& s)
{
    return s.size() <= 7 && s.find_first_not_of ("abcdefghijklmnopqrstuvwxyz0123456789") == std::string::npos;
}

//==============================================================================
// One thread and one file at a time, so loading needs at most one file's worth of extra memory. The
// same 8 MB stack as the chopper's worker: decoders run here on files from anywhere.
class Registry::Worker final : private juce::Thread
{
public:
    explicit Worker (Registry& r) : juce::Thread ("ChimiChop multisampler loader", 8 * 1024 * 1024), registry (r)
    {
        if (! startThread())
            throw std::runtime_error ("can't start the loader thread");
    }
    ~Worker() override
    {
        signalThreadShouldExit();
        wake.signal();
        waitForThreadToExit (-1); // its job has been cancelled; never killed
    }
    juce::WaitableEvent wake;

private:
    void run() override
    {
        while (! threadShouldExit())
        {
            JobPtr job;
            {
                std::lock_guard<std::mutex> lock (registry.mutex);
                if (! registry.queue.empty())
                {
                    job = std::move (registry.queue.front());
                    registry.queue.pop_front();
                }
            }
            if (job == nullptr)
            {
                wake.wait (-1);
                continue;
            }
            registry.work (*job);
            std::lock_guard<std::mutex> lock (registry.mutex);
            registry.finished.push_back (std::move (job));
        }
    }
    Registry& registry;
};

Registry::Registry (int64_t poolBytes) : pool (std::make_shared<Pool> (poolBytes)) {}

Registry::~Registry()
{
    for (auto& j : jobs)
        j->cancelled = true;
    worker.reset();
}

void Registry::start (const JobPtr& job)
{
    jobs.push_back (job);
    try
    {
        if (worker == nullptr)
            worker = std::make_unique<Worker> (*this);
    }
    catch (...) // no thread: the file fails, not the host
    {
        job->result.status = { LoadState::Failed, "Couldn't start a background job" };
        std::lock_guard<std::mutex> lock (mutex);
        finished.push_back (job);
        return;
    }
    {
        std::lock_guard<std::mutex> lock (mutex);
        queue.push_back (job);
    }
    worker->wake.signal();
}

void Registry::load (Request r)
{
    const auto needed = levelsNeeded.find (r.asset);
    const int levels = needed != levelsNeeded.end() ? needed->second : 0;
    forget (r.asset);
    levelsNeeded[r.asset] = levels;
    auto job = std::make_shared<Job>();
    job->result.asset = r.asset;
    job->request = std::move (r);
    start (job);
}

void Registry::forget (Id asset)
{
    // A cancelled job stays listed until the worker hands it back, and is then ignored.
    for (auto& j : jobs)
        if (j->isFile() && j->request.asset == asset)
            j->cancelled = j->unwanted = true;
    levelsNeeded.erase (asset);
    if (keyOf.erase (asset) > 0)
        dropUnused();
}

void Registry::forgetAll()
{
    for (auto& j : jobs)
        j->cancelled = j->unwanted = true;
    levelsNeeded.clear();
    keyOf.clear();
    dropUnused();
}

void Registry::cancelLoading()
{
    for (auto& j : jobs)
        if (j->isFile())
            j->cancelled = true;
}

bool Registry::isLoading() const
{
    return std::any_of (jobs.begin(), jobs.end(), [] (const JobPtr& j) { return j->isFile() && ! j->unwanted; });
}

bool Registry::isLoading (Id asset, float& progress) const
{
    for (const auto& j : jobs)
        if (j->isFile() && ! j->unwanted && j->request.asset == asset && j->started)
        {
            progress = j->progress.load();
            return true;
        }
    return false;
}

PreparedPtr Registry::get (Id asset) const
{
    const auto k = keyOf.find (asset);
    if (k == keyOf.end())
        return {};
    const auto e = entries.find (k->second);
    return e != entries.end() ? e->second.prepared : nullptr;
}

void Registry::setLevelsNeeded (Id asset, int levels)
{
    levelsNeeded[asset] = juce::jlimit (0, PreparedAsset::kMaxLevels, levels);
}

void Registry::retire (Entry& e)
{
    if (e.prepared != nullptr)
    {
        retired.push_back (std::move (e.prepared));
        freeing = true;
    }
    e.prepared = nullptr;
}

void Registry::dropUnused()
{
    for (auto e = entries.begin(); e != entries.end();)
    {
        if (std::any_of (keyOf.begin(), keyOf.end(), [&] (const auto& k) { return k.second == e->first; }))
        {
            ++e;
            continue;
        }
        retire (e->second);
        e = entries.erase (e);
    }
}

bool Registry::dropReduced()
{
    bool any = false;
    for (auto& [key, e] : entries)
        if (e.prepared->levels() > 0)
        {
            auto plain = std::make_shared<PreparedAsset>();
            plain->decoded = e.prepared->decoded;
            retire (e);
            e.prepared = plain;
            e.triedLevels = 0;
            any = true;
        }
    return any;
}

void Registry::requestReduced()
{
    for (auto& [key, e] : entries)
    {
        int want = 0;
        for (const auto& [asset, k] : keyOf)
            if (k == key)
                want = juce::jmax (want, levelsNeeded[asset]);
        if (want <= juce::jmax (e.triedLevels, e.prepared->levels()))
            continue;
        e.triedLevels = want;
        auto job = std::make_shared<Job>();
        job->reduceKey = key;
        job->source = e.prepared->decoded;
        job->reduced = e.prepared->reduced;
        job->levels = want;
        start (job);
    }
}

bool Registry::update (std::vector<Result>& results)
{
    bool changed = false;
    std::deque<JobPtr> done;
    {
        std::lock_guard<std::mutex> lock (mutex);
        done.swap (finished);
    }
    for (auto& job : done)
    {
        jobs.erase (std::remove (jobs.begin(), jobs.end(), job), jobs.end());
        if (! job->isFile())
        {
            // Only if the audio is still in use, is still what the copies were made from, and there
            // was room for any: an unchanged result must not look like a change.
            const auto e = entries.find (job->reduceKey);
            if (job->cancelled || e == entries.end() || e->second.prepared->decoded != job->source)
                continue;
            auto p = std::make_shared<PreparedAsset>();
            p->decoded = job->source;
            p->reduced = job->reduced;
            if (p->levels() <= e->second.prepared->levels())
                continue;
            retire (e->second);
            e->second.prepared = p;
            changed = true;
            continue;
        }
        if (job->unwanted)
            continue;
        auto& r = job->result;
        if (job->cancelled)
            r.status = { LoadState::Cancelled, "Loading was cancelled" };
        else if (job->decoded != nullptr)
        {
            auto& e = entries[job->key];
            if (e.prepared == nullptr)
            {
                auto p = std::make_shared<PreparedAsset>();
                p->decoded = job->decoded;
                e.prepared = p;
            }
            keyOf[r.asset] = job->key;
            changed = true;
        }
        results.push_back (std::move (r));
    }
    done.clear();
    if (spaceWanted && dropReduced())
        changed = true;
    if (jobs.empty()) // copies at lower rates come after every file: the files matter more
        requestReduced();
    return changed;
}

void Registry::reclaim()
{
    // A pin is taken while a snapshot still protects the asset, and that snapshot is destroyed only
    // after the block that took the pin has ended. So once only this reference is left, every pin
    // there will ever be is visible here.
    const auto before = retired.size();
    retired.erase (std::remove_if (retired.begin(), retired.end(),
                                   [] (const PreparedPtr& p) { return p.use_count() == 1 && p->pins.load (std::memory_order_acquire) == 0; }),
                   retired.end());
    if (retired.size() != before) // there is room again: copies that didn't fit get another chance
        for (auto& [key, e] : entries)
            e.triedLevels = e.prepared->levels();
    freeing = ! retired.empty() || std::any_of (entries.begin(), entries.end(), [] (const auto& e) { return e.second.prepared->levels() > 0; });
}

//==============================================================================
// Worker thread from here on.

void Registry::work (Job& job)
{
    job.started = true;
    if (job.cancelled)
        return;
    try
    {
        if (job.isFile())
            loadFile (job);
        else
            reduce (job);
        return;
    }
    catch (const std::bad_alloc&)
    {
        job.result.status = { LoadState::Failed, "Not enough memory for that file" };
    }
    catch (const std::exception& e)
    {
        job.result.status = { LoadState::Failed, "Something went wrong: " + juce::String (e.what()) };
    }
    catch (...)
    {
        job.result.status = { LoadState::Failed, "Something went wrong" };
    }
    job.decoded = nullptr;
}

// Opening a project leaves the last one's audio to be freed over the next few ticks. A file that fits
// once that is gone waits for it, rather than being refused because of a project already closed.
Charge Registry::reserve (int64_t bytes, const Job& job)
{
    auto c = Charge::reserve (pool, bytes);
    if (c || bytes > pool->limit)
        return c;
    spaceWanted = true; // the message thread gives up the lower-rate copies
    const auto t0 = juce::Time::getMillisecondCounterHiRes();
    while (! c && ! job.cancelled && freeing && juce::Time::getMillisecondCounterHiRes() - t0 < kMaxWaitMs)
    {
        juce::Thread::sleep (10);
        c = Charge::reserve (pool, bytes);
    }
    if (! c) // what it was waiting for may have been freed just before it stopped looking
        c = Charge::reserve (pool, bytes);
    spaceWanted = false;
    return c;
}

void Registry::loadFile (Job& job)
{
    auto& result = job.result;
    const auto& request = job.request;
    const auto cancelled = [&job] { return job.cancelled.load(); };
    const auto shownName = request.shownPath.replaceCharacter ('\\', '/').fromLastOccurrenceOf ("/", false, false);

    // The library copy holds exactly what the project was saved with, and a sandboxed host can read
    // it. It is used only if it is still a plain file with those contents.
    juce::File file;
    if (isContentHash (request.hash) && isLibraryExtension (request.ext))
    {
        const auto copy = sampleLibraryFolder().getChildFile (juce::String (request.hash)
                                                              + (request.ext.empty() ? juce::String() : "." + juce::String (request.ext)));
        std::string hash;
        if (isPlainFile (copy) && stems::sha256File (copy.getFullPathName().toStdString(), hash, cancelled) && hash == request.hash)
        {
            file = copy;
            result.hash = request.hash;
            result.ext = request.ext;
        }
    }
    juce::String error;
    int frames = 0;
    if (file == juce::File())
    {
        if (cancelled())
            return;
        if (request.file == juce::File() || ! request.file.existsAsFile())
        {
            result.status = { LoadState::Missing, "Missing file: " + request.shownPath };
            return;
        }
        // Checked before it is copied, so a file that is no use doesn't end up in the library.
        if (detail::openChecked (request.file, frames, error) == nullptr)
        {
            result.status = { LoadState::Failed, error };
            return;
        }
        file = libraryCopyOf (request.file, cancelled);
        if (cancelled())
            return;
        const auto hash = file.getFileNameWithoutExtension().toStdString();
        if (file != juce::File() && isContentHash (hash))
        {
            result.hash = hash;
            result.ext = file.getFileExtension().substring (1).toStdString();
        }
        else
            file = request.file; // no copy (a full disk, say): it still plays, but isn't shared
        if (! request.hash.empty() && ! result.hash.empty() && result.hash != request.hash)
            result.status.message = shownName + " has changed since the project was saved";
    }

    // The same contents again: the audio is already here. Two formats of one recording are two files.
    job.key = result.hash.empty() ? "asset " + std::to_string (result.asset) : result.hash;
    std::shared_ptr<const DecodedAsset> decoded;
    if (! result.hash.empty())
    {
        std::lock_guard<std::mutex> lock (mutex);
        if (const auto r = resident.find (result.hash); r != resident.end())
            decoded = r->second.lock();
    }
    if (decoded == nullptr)
    {
        auto reader = detail::openChecked (file, frames, error);
        if (reader == nullptr)
        {
            result.status = { LoadState::Failed, error.replace (file.getFileName(), shownName) };
            return;
        }
        // readAll always makes two channels, so for a moment a mono file needs twice its final size.
        auto charge = reserve ((int64_t) frames * 2 * (int64_t) sizeof (float) + kReadScratch, job);
        if (cancelled())
            return;
        if (! charge)
        {
            result.status = { LoadState::NoRoom, shownName + " doesn't fit: the multisampler holds at most "
                                                     + juce::File::descriptionOfSizeInBytes (pool->limit) + " of audio" };
            return;
        }
        int blocks = 0;
        auto samples = detail::readAll (*reader, frames, [&] {
            job.progress = juce::jmin (1.0f, (float) blocks++ * (float) kReadBlock / (float) frames);
            return job.cancelled.load();
        });
        if (cancelled())
            return;
        if (samples == nullptr)
        {
            result.status = { LoadState::Failed, "Can't read " + shownName + " (the file is damaged or cut short)" };
            return;
        }
        auto d = std::make_shared<DecodedAsset>();
        d->rate = reader->sampleRate;
        d->channels = (int) reader->numChannels;
        d->pcm.samples = std::move (*samples);
        if (d->channels == 1)
            std::vector<float>().swap (d->pcm.samples.r);
        d->pcm.charge = std::move (charge);
        d->pcm.charge.shrinkTo (d->pcm.bytes());
        makeOverview (*d);
        decoded = d;
        if (! result.hash.empty())
        {
            std::lock_guard<std::mutex> lock (mutex);
            for (auto r = resident.begin(); r != resident.end();)
                r = r->second.expired() ? resident.erase (r) : std::next (r);
            resident[result.hash] = decoded;
        }
    }
    result.rate = decoded->rate;
    result.frames = decoded->pcm.frames();
    result.channels = decoded->channels;
    result.status.state = LoadState::Ready;
    job.progress = 1.0f;
    job.decoded = std::move (decoded);
}

// Each copy is made from the one before: half the rate, its sample i at the time of sample 2i.
void Registry::reduce (Job& job)
{
    const stems::detail::SincResampler half (2.0, 1.0);
    for (int level = 0; level < job.levels; ++level)
    {
        if (job.reduced[(size_t) level] != nullptr)
            continue;
        const Pcm& from = level == 0 ? job.source->pcm : *job.reduced[(size_t) level - 1];
        const int n = (from.frames() + 1) / 2;
        const bool mono = from.samples.r.empty();
        auto to = std::make_shared<Pcm>();
        // Never worth waiting for: without it the zone only aliases more when pitched far up.
        to->charge = Charge::reserve (pool, (int64_t) n * (mono ? 1 : 2) * (int64_t) sizeof (float));
        if (! to->charge)
            return;
        to->samples.l.resize ((size_t) n);
        if (! mono)
            to->samples.r.resize ((size_t) n);
        constexpr int block = 1 << 15;
        for (int pos = 0; pos < n; pos += block)
        {
            if (job.cancelled)
                return;
            const int end = juce::jmin (n, pos + block);
            half.processRange (from.left(), from.frames(), to->samples.l.data() + pos, pos, end);
            if (! mono)
                half.processRange (from.right(), from.frames(), to->samples.r.data() + pos, pos, end);
        }
        job.reduced[(size_t) level] = to;
    }
}
} // namespace chop::ms
