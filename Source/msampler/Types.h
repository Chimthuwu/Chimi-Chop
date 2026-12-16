#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

// The multisampler's model: what the user edits and a project saves. Framework-free, and separate
// from the pad chopper in Sampler.h: the two engines share no zones, pads, voices or state.
// Everything here belongs to the message thread; the audio thread reads a Snapshot built from it.
namespace chop::ms
{
constexpr int kMaxAssets = 128;
constexpr int kMaxZones = 256;
constexpr int kMaxGroups = 128;   // of each kind
constexpr int kMaxNameBytes = 96; // zone, group, asset and instrument display names, in UTF-8
constexpr int64_t kPoolBytes = (int64_t) 1 << 30; // all multisampler audio of one plug-in instance
constexpr int64_t kMaxFrame = (int64_t) 20 * 60 * 192000; // the loader's own limit
constexpr int kMinLoopFrames = 64;

// Identity of an asset, zone or group. Counted up per kind, saved, never reused. 0 means none.
using Id = uint32_t;

struct Range // of keys or velocities, both ends included; fades are measured inward from each end
{
    int lo = 0, hi = 127, fadeIn = 0, fadeOut = 0;
    bool operator== (const Range& o) const { return lo == o.lo && hi == o.hi && fadeIn == o.fadeIn && fadeOut == o.fadeOut; }
    bool operator!= (const Range& o) const { return ! (*this == o); }
};

struct SelectRange // of the instrument-wide Select control, 0..1
{
    float lo = 0.0f, hi = 1.0f, fadeIn = 0.0f, fadeOut = 0.0f;
    bool operator== (const SelectRange& o) const { return lo == o.lo && hi == o.hi && fadeIn == o.fadeIn && fadeOut == o.fadeOut; }
    bool operator!= (const SelectRange& o) const { return ! (*this == o); }
};

struct Zone
{
    Id id = 0, asset = 0;
    Id uiGroup = 0, mappingGroup = 0, roundRobin = 0, layer = 0; // no round robin = always plays
    std::string name;
    uint32_t colour = 0; // 0xRRGGBB; 0 = automatic

    Range key, velocity { 1, 127, 0, 0 }; // velocity 0 is a note-off
    SelectRange select;
    int root = 60;
    float semis = 0.0f; // coarse tune, whole semitones (-24..24)
    float cents = 0.0f; // fine tune
    float tracking = 1.0f; // 1 = one semitone per key

    float gainDb = 0.0f, pan = 0.0f;
    int64_t start = 0, end = -1; // frames at the file's own rate; a negative end is the file's end
    bool reverse = false;
    bool loop = false;
    int64_t loopStart = 0, loopEnd = -1;
    bool pingPong = false;  // the loop goes back and forth
    float loopFade = 0.0f;  // of the seam, 0..1 of the longest there is audio for (see loopFade())
    bool oneShot = false;   // plays to its end whatever the key does, and never loops
    int pad = -1;           // whose settings and effects it goes through; -1: the pad of its key, if it has one key
    bool mute = false, solo = false;
    // The chopper's pad this is a slice of, or -1. The chopper then plays it, with all that pad does;
    // the rest here is a copy, for display and for when there is no such slice.
    int chop = -1;

    // Where a note starts playing, between start and end. -1: from the start (backwards: from the end).
    int64_t play = -1;

    bool operator== (const Zone& o) const
    {
        return id == o.id && asset == o.asset && uiGroup == o.uiGroup && mappingGroup == o.mappingGroup && roundRobin == o.roundRobin
               && layer == o.layer && name == o.name && colour == o.colour && key == o.key && velocity == o.velocity && select == o.select
               && root == o.root && semis == o.semis && cents == o.cents && tracking == o.tracking && gainDb == o.gainDb && pan == o.pan && start == o.start
               && end == o.end && reverse == o.reverse && loop == o.loop && loopStart == o.loopStart && loopEnd == o.loopEnd
               && mute == o.mute && solo == o.solo && chop == o.chop && play == o.play
               && pingPong == o.pingPong && loopFade == o.loopFade && oneShot == o.oneShot && pad == o.pad;
    }
};

// Four unrelated ideas that all get called "group". Only Ui groups have a mute, solo and colour.
enum class GroupKind : int { Ui = 0, Mapping, RoundRobin, Layer };
constexpr int kGroupKinds = 4;

struct Group
{
    Id id = 0;
    std::string name;
    uint32_t colour = 0;
    bool mute = false, solo = false;
    bool operator== (const Group& o) const { return id == o.id && name == o.name && colour == o.colour && mute == o.mute && solo == o.solo; }
};

// What is saved about a file. Whether it is loaded, and why not, is kept apart (see AssetStatus).
struct Asset
{
    Id id = 0;
    std::string name;      // for display; may be shortened
    std::string path;      // the file the user chose: never shortened
    std::string hash, ext; // SHA-256 and extension: names the copy in the sample library
    double rate = 0.0;     // of the file, once it has been read
    int64_t frames = 0;
    int channels = 0;
    bool operator== (const Asset& o) const
    {
        return id == o.id && name == o.name && path == o.path && hash == o.hash && ext == o.ext && rate == o.rate && frames == o.frames
               && channels == o.channels;
    }
};

struct Model
{
    std::string name;
    std::vector<Asset> assets;
    std::array<std::vector<Group>, kGroupKinds> groups;
    std::vector<Zone> zones;
    Id nextAsset = 1, nextZone = 1;
    std::array<Id, kGroupKinds> nextGroup { 1, 1, 1, 1 };

    bool operator== (const Model& o) const
    {
        return name == o.name && assets == o.assets && groups == o.groups && zones == o.zones && nextAsset == o.nextAsset
               && nextZone == o.nextZone && nextGroup == o.nextGroup;
    }
};

// The item with this id in a vector of assets, zones or groups, or nullptr.
template <typename T>
auto find (T& items, Id id) -> decltype (&*items.begin())
{
    const auto it = std::find_if (items.begin(), items.end(), [id] (const auto& x) { return x.id == id; });
    return id != 0 && it != items.end() ? &*it : nullptr;
}

//==============================================================================
// Text

inline bool isValidUtf8 (const std::string& s)
{
    for (size_t i = 0; i < s.size();)
    {
        const auto c = (unsigned char) s[i];
        const int extra = c < 0x80 ? 0 : c >= 0xc2 && c < 0xe0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : c >= 0xf0 && c < 0xf5 ? 3 : -1;
        if (extra < 0 || c == 0 || s.size() - i <= (size_t) extra)
            return false;
        uint32_t code = extra == 0 ? c : c & (0x3fu >> extra);
        for (int k = 1; k <= extra; ++k)
        {
            const auto n = (unsigned char) s[i + (size_t) k];
            if ((n & 0xc0) != 0x80)
                return false;
            code = code << 6 | (n & 0x3fu);
        }
        // Overlong forms, surrogates and codes past the end of Unicode.
        if ((extra == 2 && (code < 0x800 || (code >= 0xd800 && code < 0xe000))) || (extra == 3 && (code < 0x10000 || code > 0x10ffff)))
            return false;
        i += (size_t) extra + 1;
    }
    return true;
}

// A display name: at most kMaxNameBytes, cut only between whole characters. Invalid text is replaced
// as a whole, never repaired. Paths and file metadata must not go through here.
inline std::string cleanName (std::string s, const std::string& fallback)
{
    if (! isValidUtf8 (s))
        return fallback;
    for (auto& c : s)
        if ((unsigned char) c < 0x20 || c == 0x7f)
            c = ' ';
    if (s.size() > (size_t) kMaxNameBytes)
    {
        auto n = (size_t) kMaxNameBytes;
        while (n > 0 && ((unsigned char) s[n] & 0xc0) == 0x80)
            --n;
        s.resize (n);
    }
    return s;
}

//==============================================================================
// Sanitising. Decimals sit on the grid they are saved with, so a reopened project equals the live one.

constexpr double kGainSteps = 1000.0, kCentSteps = 100.0, kUnitSteps = 10000.0; // per dB, per cent, per 1.0

inline float onGrid (float v, float lo, float hi, float fallback, double steps)
{
    if (! std::isfinite (v))
        v = fallback;
    return (float) ((double) std::llround ((double) std::clamp (v, lo, hi) * steps) / steps);
}

inline void sanitise (Range& r, int lowest)
{
    r.lo = std::clamp (r.lo, lowest, 127);
    r.hi = std::clamp (r.hi, r.lo, 127);
    r.fadeIn = std::clamp (r.fadeIn, 0, r.hi - r.lo);
    r.fadeOut = std::clamp (r.fadeOut, 0, r.hi - r.lo);
}

inline void sanitise (SelectRange& r)
{
    r.lo = onGrid (r.lo, 0.0f, 1.0f, 0.0f, kUnitSteps);
    r.hi = onGrid (r.hi, r.lo, 1.0f, 1.0f, kUnitSteps);
    const float width = onGrid (r.hi - r.lo, 0.0f, 1.0f, 0.0f, kUnitSteps);
    r.fadeIn = onGrid (r.fadeIn, 0.0f, width, 0.0f, kUnitSteps);
    r.fadeOut = onGrid (r.fadeOut, 0.0f, width, 0.0f, kUnitSteps);
}

// Everything that can be checked without the audio. References are checked by the caller, and
// positions against the real length by the snapshot builder: the file may be missing for now, and
// the saved positions must survive that.
inline void sanitise (Zone& z)
{
    z.name = cleanName (z.name, "Zone");
    z.colour &= 0xffffffu;
    sanitise (z.key, 0);
    sanitise (z.velocity, 1);
    sanitise (z.select);
    z.root = std::clamp (z.root, 0, 127);
    z.chop = z.chop >= 0 && z.chop < 64 ? z.chop : -1;
    z.pad = z.pad >= 0 && z.pad < 64 ? z.pad : -1;
    z.semis = onGrid (z.semis, -24.0f, 24.0f, 0.0f, 1.0);
    z.cents = onGrid (z.cents, -100.0f, 100.0f, 0.0f, kCentSteps);
    z.tracking = onGrid (z.tracking, 0.0f, 2.0f, 1.0f, kUnitSteps);
    z.gainDb = onGrid (z.gainDb, -60.0f, 24.0f, 0.0f, kGainSteps);
    z.pan = onGrid (z.pan, -1.0f, 1.0f, 0.0f, kUnitSteps);
    z.start = std::clamp<int64_t> (z.start, 0, kMaxFrame);
    z.end = z.end < 0 ? -1 : std::min (z.end, kMaxFrame);
    z.play = z.play < 0 ? -1 : std::min (z.play, kMaxFrame);
    z.loopStart = std::clamp<int64_t> (z.loopStart, 0, kMaxFrame);
    z.loopEnd = z.loopEnd < 0 ? -1 : std::min (z.loopEnd, kMaxFrame);
    z.loopFade = onGrid (z.loopFade, 0.0f, 1.0f, 0.0f, kUnitSteps);
    z.loop = z.loop && ! z.oneShot;
}

// How loud a zone is for where Select stands. A range ends just before its upper edge, so that
// neighbours don't both play on it; one that reaches the top includes it.
inline float fadeWeight (const SelectRange& r, float v)
{
    if (v < r.lo || v > r.hi || (v == r.hi && r.hi < 1.0f && r.hi > r.lo))
        return 0.0f;
    return (r.fadeIn > 0.0f ? std::min (1.0f, (v - r.lo) / r.fadeIn) : 1.0f) * (r.fadeOut > 0.0f ? std::min (1.0f, (r.hi - v) / r.fadeOut) : 1.0f);
}

// Where a zone sits among the zones it exactly covers: same keys, velocities and Select range,
// not in a round robin. Those always play together as layers, and in the editor's map they
// would draw the identical box, so the box is sliced between them instead. Round-robin and
// Select partners are sliced by their own place already; exact-cover layers are what is left.
inline std::pair<int, int> layerPlaceOf (const std::vector<Zone>& zones, const Zone& zone)
{
    if (zone.roundRobin != 0 || zone.select.lo > 0.0f || zone.select.hi < 1.0f)
        return { 0, 1 };
    int turn = 0, turns = 0;
    for (const auto& z : zones)
        if (z.roundRobin == 0 && z.select.lo <= 0.0f && z.select.hi >= 1.0f && z.key == zone.key && z.velocity == zone.velocity)
        {
            turn += z.id < zone.id ? 1 : 0;
            ++turns;
        }
    return { turn, std::max (1, turns) };
}

// A loop's crossfade: its last `frames` blend into what comes before its start, so that the jump back
// lands where the blend has got to. `outside` is how much audio there is before the start (backwards:
// after the end). Where that is too little, the start moves in by `shorten`.
struct LoopFade
{
    double frames = 0.0, shorten = 0.0;
};
inline LoopFade loopFade (double outside, double length, double amount)
{
    const double frames = std::clamp (amount, 0.0, 1.0) * (outside >= length ? length : (outside + length) * 0.5);
    return { frames, std::max (0.0, frames - outside) };
}

// The frame a note starts from, given the checked ends of the zone. `offset` (0..1) moves it on towards
// the end it plays to.
inline double playFrom (int64_t play, int64_t start, int64_t end, bool reverse, double offset)
{
    const auto first = (double) start, last = (double) std::max (start, end - 1);
    const double at = play < 0 ? (reverse ? last : first) : std::clamp ((double) play, first, last);
    return at + ((reverse ? first : last) - at) * std::clamp (offset, 0.0, 1.0);
}

inline void sanitise (Group& g)
{
    g.name = cleanName (g.name, "Group");
    g.colour &= 0xffffffu;
}
} // namespace chop::ms
