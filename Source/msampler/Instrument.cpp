#include "msampler/Instrument.h"

namespace chop::ms
{
namespace
{
// A counter that has reached the end stays there: better no new zone than a second one with an old ID.
Id takeId (Id& next)
{
    return next < std::numeric_limits<Id>::max() ? next++ : 0;
}
} // namespace

void Instrument::changed (bool playback)
{
    preserved = {}; // the user has started on something new
    ++revision;
    publishNeeded = publishNeeded || playback;
}

void Instrument::setEngine (Engine e)
{
    if (e == engine)
        return;
    engine = e;
    ++revision;
}

//==============================================================================
Instrument::ImportResult Instrument::importFiles (const juce::Array<juce::File>& files)
{
    ImportResult result;
    for (const auto& file : files)
    {
        const auto name = file.getFileName();
        if (! isAudioFile (file))
        {
            result.rejected.add (name + ": not an audio file this plug-in can read");
            continue;
        }
        // One asset per file: importing the same path again reuses the asset (and its zones)
        // instead of decoding a second copy under a new identity.
        const auto path = file.getFullPathName().toStdString();
        const Asset* existing = nullptr;
        for (const auto& a : model.assets)
            if (a.path == path)
            {
                existing = &a;
                break;
            }
        if (existing != nullptr)
        {
            result.assets.push_back (existing->id);
            const auto st = statusOf (existing->id);
            if (st.state == LoadState::Failed || st.state == LoadState::Missing
                || st.state == LoadState::Cancelled || st.state == LoadState::NoRoom)
                startLoad (*existing, false); // a fresh attempt at a file that would not load before
            continue;
        }
        if (model.assets.size() >= (size_t) kMaxAssets)
        {
            result.rejected.add (name + ": the instrument already has " + juce::String (kMaxAssets) + " samples");
            continue;
        }
        Asset a;
        a.id = takeId (model.nextAsset);
        if (a.id == 0)
        {
            result.rejected.add (name + ": no more samples can be added");
            continue;
        }
        a.name = cleanName (file.getFileNameWithoutExtension().toStdString(), "Sample");
        a.path = file.getFullPathName().toStdString();
        model.assets.push_back (a);
        startLoad (a, false);
        result.assets.push_back (a.id);
    }
    if (! result.assets.empty())
        changed();
    return result;
}

void Instrument::startLoad (const Asset& a, bool fromProject)
{
    Registry::Request r;
    r.asset = a.id;
    r.shownPath = juce::String::fromUTF8 (a.path.c_str());
    if (r.shownPath.isEmpty())
        r.shownPath = juce::String::fromUTF8 (a.name.c_str());
    r.hash = a.hash;
    r.ext = a.ext;
    // A path from a project is opened, or even looked at, only under the chopper's rules for one.
    const auto path = fromProject ? remapLegacyProductPath (r.shownPath) : r.shownPath;
    if (! a.path.empty() && (! fromProject || isSafeProjectPath (path)))
        r.file = juce::File (path);
    status[a.id] = {};
    registry.load (std::move (r));
}

bool Instrument::relink (Id id, const juce::File& file)
{
    auto* a = find (model.assets, id);
    if (a == nullptr || ! isAudioFile (file))
        return false;
    a->path = file.getFullPathName().toStdString();
    a->hash.clear(); // the user wants this file now, not the contents of the old one
    a->ext.clear();
    startLoad (*a, false);
    changed();
    return true;
}

bool Instrument::reload (Id id)
{
    const auto* a = find (model.assets, id);
    if (a == nullptr)
        return false;
    startLoad (*a, true); // the path may have come with a project
    changed();
    return true;
}

bool Instrument::removeAsset (Id id)
{
    if (find (model.assets, id) == nullptr
        || std::any_of (model.zones.begin(), model.zones.end(), [id] (const Zone& z) { return z.asset == id; }))
        return false;
    registry.forget (id);
    status.erase (id);
    model.assets.erase (std::remove_if (model.assets.begin(), model.assets.end(), [id] (const Asset& a) { return a.id == id; }), model.assets.end());
    changed();
    return true;
}

AssetStatus Instrument::statusOf (Id id) const
{
    const auto s = status.find (id);
    auto result = s != status.end() ? s->second : AssetStatus {};
    float progress = 0.0f;
    if (result.state == LoadState::Waiting && registry.isLoading (id, progress))
        result.state = LoadState::Loading;
    return result;
}

float Instrument::progressOf (Id id) const
{
    float progress = 0.0f;
    return registry.isLoading (id, progress) ? progress : statusOf (id).state == LoadState::Ready ? 1.0f : 0.0f;
}

//==============================================================================
void Instrument::cleanReferences (Zone& z) const
{
    auto check = [] (Id& id, const auto& items) {
        if (find (items, id) == nullptr)
            id = 0;
    };
    check (z.asset, model.assets);
    check (z.uiGroup, model.groups[(size_t) GroupKind::Ui]);
    check (z.mappingGroup, model.groups[(size_t) GroupKind::Mapping]);
    check (z.roundRobin, model.groups[(size_t) GroupKind::RoundRobin]);
    check (z.layer, model.groups[(size_t) GroupKind::Layer]);
}

Id Instrument::addZone (Zone z)
{
    if (model.zones.size() >= (size_t) kMaxZones || (z.id = takeId (model.nextZone)) == 0)
        return 0;
    sanitise (z);
    cleanReferences (z);
    model.zones.push_back (z);
    changed();
    return z.id;
}

bool Instrument::setZone (const Zone& z)
{
    auto* old = find (model.zones, z.id);
    if (old == nullptr)
        return false;
    auto clean = z;
    sanitise (clean);
    cleanReferences (clean);
    if (! (clean == *old))
    {
        *old = clean;
        changed();
    }
    return true;
}

void Instrument::removeZones (const std::vector<Id>& ids)
{
    const auto before = model.zones.size();
    model.zones.erase (std::remove_if (model.zones.begin(), model.zones.end(),
                                       [&] (const Zone& z) { return std::find (ids.begin(), ids.end(), z.id) != ids.end(); }),
                       model.zones.end());
    if (model.zones.size() != before)
        changed();
}

Id Instrument::addGroup (GroupKind kind, const std::string& name)
{
    auto& groups = model.groups[(size_t) kind];
    Group g;
    if (groups.size() >= (size_t) kMaxGroups || (g.id = takeId (model.nextGroup[(size_t) kind])) == 0)
        return 0;
    g.name = name;
    sanitise (g);
    groups.push_back (g);
    changed();
    return g.id;
}

bool Instrument::setGroup (GroupKind kind, const Group& g)
{
    auto* old = find (model.groups[(size_t) kind], g.id);
    if (old == nullptr)
        return false;
    auto clean = g;
    sanitise (clean);
    if (! (clean == *old))
    {
        *old = clean;
        changed();
    }
    return true;
}

void Instrument::removeGroup (GroupKind kind, Id id)
{
    auto& groups = model.groups[(size_t) kind];
    if (find (groups, id) == nullptr)
        return;
    groups.erase (std::remove_if (groups.begin(), groups.end(), [id] (const Group& g) { return g.id == id; }), groups.end());
    for (auto& z : model.zones)
        cleanReferences (z);
    changed();
}

void Instrument::setName (const std::string& name)
{
    model.name = cleanName (name, model.name);
    changed (false);
}

void Instrument::clear()
{
    registry.forgetAll();
    model = {};
    undoStack.clear();
    redoStack.clear();
    status.clear();
    ++instrumentNumber;
    changed();
}

void Instrument::removeUnusedAssets()
{
    const auto all = model.assets;
    for (const auto& a : all)
        removeAsset (a.id); // refuses while a zone uses it
}

//==============================================================================
// Undo
namespace
{
constexpr size_t kMaxUndo = 50;

// What an edit changes. An asset's rate, length and hash arrive whenever its file has loaded.
bool sameEdit (const Model& a, const Model& b)
{
    return a.name == b.name && a.zones == b.zones && a.groups == b.groups
           && std::equal (a.assets.begin(), a.assets.end(), b.assets.begin(), b.assets.end(),
                          [] (const Asset& x, const Asset& y) { return x.id == y.id && x.path == y.path; });
}
} // namespace

void Instrument::checkpoint()
{
    redoStack.clear();
    if (! undoStack.empty() && sameEdit (undoStack.back(), model))
        return;
    undoStack.push_back (model);
    if (undoStack.size() > kMaxUndo)
        undoStack.erase (undoStack.begin());
}

bool Instrument::step (std::vector<Model>& from, std::vector<Model>& to)
{
    while (! from.empty() && sameEdit (from.back(), model))
        from.pop_back(); // a checkpoint whose edit changed nothing
    if (from.empty())
        return false;
    auto target = std::move (from.back());
    from.pop_back();
    to.push_back (model);
    setModel (std::move (target));
    return true;
}

void Instrument::setModel (Model m)
{
    std::vector<Asset> toLoad;
    for (auto& a : m.assets)
    {
        const auto* now = find (model.assets, a.id);
        if (now != nullptr && now->path == a.path)
            a = *now; // keeps what loading it has found out
        else
            toLoad.push_back (a);
    }
    for (const auto& a : model.assets)
        if (find (m.assets, a.id) == nullptr)
        {
            registry.forget (a.id);
            status.erase (a.id);
        }
    // IDs are never reused, not even those of what was just undone.
    m.nextAsset = std::max (m.nextAsset, model.nextAsset);
    m.nextZone = std::max (m.nextZone, model.nextZone);
    for (size_t k = 0; k < m.nextGroup.size(); ++k)
        m.nextGroup[k] = std::max (m.nextGroup[k], model.nextGroup[k]);
    model = std::move (m);
    for (const auto& a : toLoad)
        startLoad (a, true);
    changed();
}

//==============================================================================
bool Instrument::update (double hostRate, double pitch)
{
    pitch = std::isfinite (pitch) ? std::ceil (std::max (0.0, pitch)) : 0.0;
    std::vector<Registry::Result> results;
    bool any = registry.update (results);
    publishNeeded = publishNeeded || any;
    for (const auto& r : results)
    {
        any = true;
        status[r.asset] = r.status;
        auto* a = find (model.assets, r.asset);
        if (a == nullptr || r.status.state != LoadState::Ready)
            continue;
        auto loaded = *a;
        loaded.hash = r.hash;
        loaded.ext = r.ext;
        loaded.rate = std::round (r.rate * 1000.0) / 1000.0; // as it will be saved
        loaded.frames = r.frames;
        loaded.channels = r.channels;
        if (! (loaded == *a))
        {
            *a = loaded;
            ++revision;
        }
    }

    if (publishNeeded || hostRate != lastHostRate || pitch != lastPitch)
    {
        std::map<Id, int> levels;
        for (const auto& z : model.zones)
            if (const auto* a = find (model.assets, z.asset))
                levels[a->id] = std::max (levels[a->id], levelsNeeded (z, a->rate, hostRate, pitch));
        for (const auto& a : model.assets)
            registry.setLevelsNeeded (a.id, levels[a.id]);
        lastHostRate = hostRate;
        lastPitch = pitch;
    }
    if (publishNeeded)
    {
        auto s = buildSnapshot (model, [this] (Id id) { return registry.get (id); }, issues);
        s->instrument = instrumentNumber;
        channel.publish (std::move (s));
        publishNeeded = false;
        any = true;
    }
    channel.collect();
    registry.reclaim();
    return any;
}

juce::ValueTree Instrument::saveState (int quota) const
{
    // A state this version couldn't read is the project's, whatever its size was when it came in.
    if (preserved.isValid() && stateTextSize (preserved) <= quota)
        return preserved.createCopy();
    return encodeState (model, engine, quota);
}

StateResult Instrument::restoreState (const juce::ValueTree& t) noexcept
{
    // First and on its own: whatever the project holds, it doesn't start out on the last one's engine.
    engine = Engine::Chopper;
    auto result = StateResult::Malformed;
    auto& notes = restoreNotes;
    try
    {
        notes.clear();
        clear();
        Model m;
        Engine e = Engine::Chopper;
        result = decodeState (t, m, e, notes);
        if (result == StateResult::Ok)
        {
            model = std::move (m);
            engine = e;
            for (const auto& a : model.assets)
                startLoad (a, true);
        }
        else if (result != StateResult::None)
        {
            preserved = preservableState (t);
            notes.add (result == StateResult::Newer ? "The multisampler's part of this project needs a newer version of ChimiChop"
                                                    : "The multisampler's part of this project is damaged and wasn't loaded");
        }
    }
    catch (...) // out of memory, at worst: the chopper's part of the project must still open
    {
        registry.forgetAll();
        model = {};
        engine = Engine::Chopper;
        result = StateResult::Malformed;
    }
    return result;
}
} // namespace chop::ms
