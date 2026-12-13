#pragma once

#include "msampler/Snapshot.h"

// Which zones a note starts, and how loud. Bounded, deterministic and without allocation.
//
// Fades are linear and measured inward from a range's edge. Over keys and velocities a fade of n steps
// goes 1/(n+1), 2/(n+1) .. 1, so two zones that overlap by n and fade by n always add up to 1. Select is
// continuous: its fade starts from nothing at the edge. Velocity never changes a level otherwise.
//
// Within a mapping group, levels that add up to more than 1 are scaled down to 1; less is left alone,
// so a zone fading out at the edge of the map still fades. Nothing else affects another zone's level.
namespace chop::ms
{
constexpr int kMaxZonesPerNote = 8;

struct Resolved
{
    struct Item
    {
        const PlayZone* zone = nullptr;
        float weight = 0.0f;
        float base = 0.0f; // without Select and the scaling down
    };
    std::array<Item, kMaxZonesPerNote> items;
    int count = 0;
    int dropped = 0; // zones beyond the limit: the quietest ones
};

// The last zone played by each round-robin group. Keyed by the group's ID, so that it survives edits.
class RoundRobin
{
public:
    void clear() { count = 0; }

    // Call when the snapshot changes. Groups it has no zones for are forgotten.
    void follow (const Snapshot& s)
    {
        std::array<Entry, kMaxGroups> next;
        const int n = std::min ((int) s.roundRobinIds.size(), kMaxGroups);
        for (int i = 0; i < n; ++i)
        {
            next[(size_t) i] = { s.roundRobinIds[(size_t) i], 0 };
            for (int k = 0; k < count; ++k)
                if (entries[(size_t) k].group == next[(size_t) i].group)
                    next[(size_t) i].last = entries[(size_t) k].last;
        }
        entries = next;
        count = n;
    }
    Id& last (int slot) { return entries[(size_t) slot].last; }

private:
    struct Entry
    {
        Id group = 0, last = 0;
    };
    std::array<Entry, kMaxGroups> entries;
    int count = 0;
};

inline float fadeWeight (const Range& r, int v)
{
    if (v < r.lo || v > r.hi)
        return 0.0f;
    return std::min (1.0f, (float) (v - r.lo + 1) / (float) (r.fadeIn + 1)) * std::min (1.0f, (float) (r.hi - v + 1) / (float) (r.fadeOut + 1));
}

// How far Select is from a range.
inline float distance (const SelectRange& r, float v) { return std::max (0.0f, std::max (r.lo - v, v - r.hi)); }

// With `live`, Select goes on changing levels while the note sounds: then the zones it leaves silent
// start too, the nearest first.
// Mutes, solos, missing audio and inconsistent round-robin members are already out of zonesOfKey.
inline Resolved resolve (const Snapshot& s, int note, int velocity, float select, RoundRobin& roundRobin, bool live = false)
{
    struct Choice
    {
        int first = -1, next = -1; // the group's first eligible zone, and the first after the last played
    };
    std::array<Choice, kMaxGroups> choices;
    std::array<float, (size_t) kMaxZones> weights, bases;
    const auto& onKey = s.zonesOfKey[(size_t) note];
    const int zones = (int) s.zones.size();

    for (int i = 0; i < zones; ++i)
    {
        weights[(size_t) i] = 0.0f;
        if (! onKey.test ((size_t) i))
            continue;
        const auto& z = s.zones[(size_t) i];
        const float base = fadeWeight (z.key, note) * fadeWeight (z.velocity, velocity), now = base * fadeWeight (z.select, select), w = live ? base : now;
        bases[(size_t) i] = base;
        weights[(size_t) i] = now;
        if (w > 0.0f && z.roundRobin >= 0)
        {
            auto& c = choices[(size_t) z.roundRobin];
            if (c.first < 0)
                c.first = i;
            if (c.next < 0 && z.id > roundRobin.last (z.roundRobin))
                c.next = i;
        }
    }

    Resolved r;
    for (int i = 0; i < zones; ++i)
    {
        if (! onKey.test ((size_t) i))
            continue;
        const float w = weights[(size_t) i];
        if (! ((live ? bases[(size_t) i] : w) > 0.0f))
            continue;
        const auto& z = s.zones[(size_t) i];
        const float away = distance (z.select, select);
        if (z.roundRobin >= 0)
        {
            const auto& c = choices[(size_t) z.roundRobin];
            if (i != (c.next >= 0 ? c.next : c.first))
                continue;
        }
        // Loudest first; the older zone wins a tie.
        int at = r.count;
        while (at > 0 && (r.items[(size_t) at - 1].weight < w
                          || (r.items[(size_t) at - 1].weight == w && distance (r.items[(size_t) at - 1].zone->select, select) > away)))
            --at;
        if (r.count == kMaxZonesPerNote)
            ++r.dropped;
        else
            ++r.count;
        for (int k = r.count - 1; k > at; --k)
            r.items[(size_t) k] = r.items[(size_t) k - 1];
        if (at < kMaxZonesPerNote)
            r.items[(size_t) at] = { &z, w, bases[(size_t) i] };
    }
    for (int i = 0; i < zones; ++i) // each group that could play moves on, once
        if (const auto g = s.zones[(size_t) i].roundRobin; g >= 0)
            if (auto& c = choices[(size_t) g]; c.first >= 0)
            {
                roundRobin.last (g) = s.zones[(size_t) (c.next >= 0 ? c.next : c.first)].id;
                c = {};
            }

    std::array<float, kMaxZonesPerNote> scale;
    for (int i = 0; i < r.count; ++i)
    {
        float total = 0.0f;
        const auto group = r.items[(size_t) i].zone->mapping;
        for (int k = 0; group >= 0 && k < r.count; ++k)
            if (r.items[(size_t) k].zone->mapping == group)
                total += r.items[(size_t) k].weight;
        scale[(size_t) i] = 1.0f / std::max (1.0f, total);
    }
    for (int i = 0; i < r.count; ++i)
        r.items[(size_t) i].weight *= scale[(size_t) i];
    return r;
}
} // namespace chop::ms
