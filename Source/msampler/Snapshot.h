#pragma once

#include <bitset>
#include <functional>
#include <limits>

#include "msampler/Audio.h"
#include "msampler/Types.h"

// What the audio thread knows of the instrument: built from the model on the message thread,
// immutable once published, and used only within one block. Framework-free.
namespace chop::ms
{
struct PlayZone
{
    Id id = 0; // finds the zone again in a later snapshot, whatever moved
    const PreparedAsset* audio = nullptr; // owned by the snapshot; null until it has loaded
    Range key, velocity;
    SelectRange select;
    // Semitones from the audio's own pitch: (note - root) * tracking + tune.
    int root = 60;
    float tracking = 1.0f, tune = 0.0f;
    float gain = 1.0f, pan = 0.0f;
    int play = -1;                  // see Zone
    int start = 0, end = 0;         // frames of the original audio, checked against its length
    int loopStart = 0, loopEnd = 0; // equal: no loop
    bool reverse = false;
    int8_t chop = -1;     // see Zone
    bool audible = true; // after mutes and solos, its own and its group's
    int16_t mapping = -1, roundRobin = -1, layer = -1; // dense slots, -1 for none
    bool pingPong = false, oneShot = false; // see Zone
    int8_t pad = -1;                        // likewise
    float loopFade = 0.0f;
};

struct Snapshot
{
    uint64_t gen = 0;            // set by Published
    uint32_t instrument = 0;     // changes when another instrument replaces this one: IDs start again
    std::vector<PlayZone> zones; // in order of zone ID, which is also the round-robin order
    // The zones each key could start: loaded, audible, and with a consistent round-robin group.
    std::array<std::bitset<(size_t) kMaxZones>, 128> zonesOfKey;
    std::vector<Id> roundRobinIds; // of each slot, so a sequence carries on after an edit
    int mappingSlots = 0, layerSlots = 0;
    std::vector<PreparedPtr> owned; // keeps the zones' audio alive
};

// Why a zone can't sound, or not as set. For the editor; the audio thread never sees these.
enum class Issue { NoAsset, EmptyRange, LoopTooShort, RoundRobinMismatch };
struct ZoneIssue
{
    Id zone = 0;
    Issue issue = Issue::NoAsset;
};

// Round-robin members stand in for one another, so they must cover the same notes in the same way.
// The member with the lowest ID sets the standard.
inline bool sameRegion (const Zone& a, const Zone& b)
{
    return a.key == b.key && a.velocity == b.velocity && a.select == b.select && a.mappingGroup == b.mappingGroup && a.layer == b.layer;
}

inline std::unique_ptr<Snapshot> buildSnapshot (const Model& model, const std::function<PreparedPtr (Id)>& audioOf, std::vector<ZoneIssue>& issues)
{
    issues.clear();
    auto s = std::make_unique<Snapshot>();
    std::vector<Zone> zones = model.zones;
    std::sort (zones.begin(), zones.end(), [] (const Zone& a, const Zone& b) { return a.id < b.id; });
    zones.resize (std::min (zones.size(), (size_t) kMaxZones));

    const auto& uiGroups = model.groups[(size_t) GroupKind::Ui];
    const bool anySolo = std::any_of (zones.begin(), zones.end(), [] (const Zone& z) { return z.solo; })
                         || std::any_of (uiGroups.begin(), uiGroups.end(), [] (const Group& g) { return g.solo; });

    std::vector<Id> mappingIds, layerIds;
    auto slotOf = [] (std::vector<Id>& ids, Id id) -> int16_t {
        if (id == 0)
            return -1;
        auto it = std::find (ids.begin(), ids.end(), id);
        if (it == ids.end())
            it = ids.insert (ids.end(), id);
        return (int16_t) (it - ids.begin());
    };

    for (size_t i = 0; i < zones.size(); ++i)
    {
        Zone& z = zones[i];
        sanitise (z);
        PlayZone p;
        p.id = z.id;
        p.key = z.key;
        p.velocity = z.velocity;
        p.select = z.select;
        p.root = z.root;
        p.tracking = z.tracking;
        p.tune = z.semis + z.cents / 100.0f;
        p.gain = std::pow (10.0f, z.gainDb / 20.0f);
        p.pan = z.pan;
        p.reverse = z.reverse;
        p.pingPong = z.pingPong;
        p.loopFade = z.loopFade;
        p.oneShot = z.oneShot;
        p.pad = (int8_t) z.pad;
        p.chop = (int8_t) z.chop;
        p.mapping = slotOf (mappingIds, z.mappingGroup);
        p.layer = slotOf (layerIds, z.layer);
        p.roundRobin = slotOf (s->roundRobinIds, z.roundRobin);

        const auto* group = find (uiGroups, z.uiGroup);
        p.audible = ! z.mute && ! (group != nullptr && group->mute) && (! anySolo || z.solo || (group != nullptr && group->solo));

        bool playable = p.audible;
        if (z.roundRobin != 0)
        {
            const auto first = std::find_if (zones.begin(), zones.end(), [&] (const Zone& o) { return o.roundRobin == z.roundRobin; });
            if (! sameRegion (*first, z))
            {
                issues.push_back ({ z.id, Issue::RoundRobinMismatch });
                playable = false;
            }
        }

        const auto audio = audioOf (z.asset);
        if (audio == nullptr)
        {
            issues.push_back ({ z.id, Issue::NoAsset });
            playable = false;
        }
        else
        {
            const int64_t frames = audio->decoded->pcm.frames();
            p.audio = audio.get();
            p.end = (int) (z.end < 0 ? frames : std::min (z.end, frames));
            p.start = (int) std::min<int64_t> (z.start, p.end);
            p.play = (int) std::min<int64_t> (z.play, frames);
            if (p.start >= p.end)
            {
                issues.push_back ({ z.id, Issue::EmptyRange });
                playable = false;
            }
            else if (z.loop)
            {
                const int from = (int) std::clamp<int64_t> (z.loopStart, p.start, p.end);
                const int to = (int) (z.loopEnd < 0 ? p.end : std::clamp<int64_t> (z.loopEnd, p.start, p.end));
                if (to - from >= kMinLoopFrames)
                {
                    p.loopStart = from;
                    p.loopEnd = to;
                }
                else
                    issues.push_back ({ z.id, Issue::LoopTooShort });
            }
            if (std::find (s->owned.begin(), s->owned.end(), audio) == s->owned.end())
                s->owned.push_back (audio);
        }
        s->zones.push_back (p);
        if (playable)
            for (int k = z.key.lo; k <= z.key.hi; ++k)
                s->zonesOfKey[(size_t) k].set (i);
    }
    s->mappingSlots = (int) mappingIds.size();
    s->layerSlots = (int) layerIds.size();
    return s;
}

// The lower-rate copies a zone needs so that no key reads its audio faster than two frames a sample.
inline int levelsNeeded (const Zone& z, double fileRate, double hostRate, double pitch = 0.0)
{
    if (! (fileRate > 0.0) || ! (hostRate > 0.0))
        return 0;
    const double semis = std::max ((z.key.hi - z.root) * z.tracking, (z.key.lo - z.root) * z.tracking) + z.semis + z.cents / 100.0 + pitch;
    const double octaves = std::log2 (fileRate / hostRate) + semis / 12.0;
    return std::clamp ((int) std::ceil (octaves - 1.0 - 1.0e-6), 0, PreparedAsset::kMaxLevels);
}

//==============================================================================
// Hands snapshots to the audio thread. Between blocks the audio thread reads nothing, and says so:
// then every old snapshot can go, even if the host never processes another block.
class SnapshotChannel
{
public:
    SnapshotChannel() { published.setOldestInUse (kIdle); }

    // Audio thread. What begin() returns is valid until end().
    const Snapshot* begin()
    {
        published.setOldestInUse (0); // everything is in use until it is known which one is
        std::atomic_thread_fence (std::memory_order_seq_cst); // pairs with the one in collect()
        const auto* s = published.get();
        if (s != nullptr)
            published.setOldestInUse (s->gen);
        return s;
    }
    void end() { published.setOldestInUse (kIdle); }

    // Message thread. The fence puts publishing the replacement before the look at what is in use:
    // either the audio thread got the replacement, or this sees that it is busy and frees nothing.
    void publish (std::unique_ptr<Snapshot> s) { published.publish (std::move (s)); }
    void collect()
    {
        std::atomic_thread_fence (std::memory_order_seq_cst);
        published.collect();
    }
    const Snapshot* latest() const { return published.get(); }
    size_t count() const { return published.count(); }

private:
    static constexpr uint64_t kIdle = std::numeric_limits<uint64_t>::max();
    Published<Snapshot> published;
};
} // namespace chop::ms
