#include "msampler/State.h"

#include <set>

#include "msampler/Assets.h"

namespace chop::ms
{
const juce::Identifier kStateTag ("Multisampler");

namespace
{
constexpr int kMaxPathBytes = 32767 * 3; // the longest path any supported OS allows, in UTF-8
constexpr int kAssetFields = 8, kGroupFields = 6, kZoneFields = 33, kInstrumentFields = 7;
constexpr char kAlphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

//==============================================================================
// Writing

std::string base64 (const std::string& s)
{
    std::string out;
    out.reserve ((s.size() + 2) / 3 * 4);
    for (size_t i = 0; i < s.size(); i += 3)
    {
        const size_t n = std::min<size_t> (3, s.size() - i);
        uint32_t v = 0;
        for (size_t k = 0; k < 3; ++k)
            v = v << 8 | (k < n ? (unsigned char) s[i + k] : 0u);
        for (size_t k = 0; k <= n; ++k)
            out += kAlphabet[v >> (18 - 6 * k) & 63];
    }
    return out;
}

struct Writer
{
    std::string text;
    explicit Writer (size_t count) : text (std::to_string (count)) {}
    void record() { text += ';'; first = true; }
    void raw (const std::string& s)
    {
        if (! first)
            text += ',';
        first = false;
        text += s;
    }
    void num (int64_t v) { raw (std::to_string (v)); }
    void steps (double v, double perUnit) { num (std::llround (v * perUnit)); }
    void string (const std::string& s) { raw (base64 (s)); }
    void range (const Range& r)
    {
        num (r.lo);
        num (r.hi);
        num (r.fadeIn);
        num (r.fadeOut);
    }
    bool first = true;
};

std::string writeAssets (const Model& m, const std::set<Id>& withoutPath)
{
    Writer w (m.assets.size());
    for (const auto& a : m.assets)
    {
        w.record();
        w.num (a.id);
        w.string (a.name);
        w.string (withoutPath.count (a.id) > 0 ? std::string() : a.path);
        w.raw (a.hash);
        w.raw (a.ext);
        w.steps (a.rate, 1000.0);
        w.num (a.frames);
        w.num (a.channels);
    }
    return w.text;
}

std::string writeGroups (const Model& m)
{
    size_t count = 0;
    for (const auto& g : m.groups)
        count += g.size();
    Writer w (count);
    for (int kind = 0; kind < kGroupKinds; ++kind)
        for (const auto& g : m.groups[(size_t) kind])
        {
            w.record();
            w.num (kind);
            w.num (g.id);
            w.string (g.name);
            w.num (g.colour);
            w.num (g.mute);
            w.num (g.solo);
        }
    return w.text;
}

std::string writeZones (const Model& m)
{
    Writer w (m.zones.size());
    for (const auto& z : m.zones)
    {
        w.record();
        for (const auto id : { z.id, z.asset, z.uiGroup, z.mappingGroup, z.roundRobin, z.layer })
            w.num (id);
        w.string (z.name);
        w.num (z.colour);
        w.range (z.key);
        w.range (z.velocity);
        for (const auto v : { z.select.lo, z.select.hi, z.select.fadeIn, z.select.fadeOut })
            w.steps (v, kUnitSteps);
        w.num (z.root);
        w.steps (z.cents, kCentSteps);
        w.steps (z.tracking, kUnitSteps);
        w.steps (z.gainDb, kGainSteps);
        w.steps (z.pan, kUnitSteps);
        w.num (z.start);
        w.num (z.end);
        w.num (z.reverse);
        w.num (z.loop);
        w.num (z.loopStart);
        w.num (z.loopEnd);
        w.num (z.mute);
        w.num (z.solo);
    }
    return w.text;
}

//==============================================================================
// Reading. Any mistake throws, and the whole state is refused.

struct Malformed
{
};

int64_t parseNumber (const std::string& s)
{
    const size_t digits = ! s.empty() && s[0] == '-' ? 1 : 0;
    if (s.size() <= digits || s.size() - digits > 18 || s.find_first_not_of ("0123456789", digits) != std::string::npos)
        throw Malformed();
    int64_t v = 0;
    for (size_t i = digits; i < s.size(); ++i)
        v = v * 10 + (s[i] - '0');
    return digits > 0 ? -v : v;
}

std::string parseBase64 (const std::string& s, size_t maxBytes)
{
    if (s.size() % 4 == 1 || s.size() > (maxBytes + 2) / 3 * 4)
        throw Malformed();
    std::string out;
    out.reserve (s.size() / 4 * 3 + 2);
    uint32_t v = 0;
    int bits = 0;
    for (const char c : s)
    {
        const auto* p = std::char_traits<char>::find (kAlphabet, 64, c);
        if (p == nullptr)
            throw Malformed();
        v = (v << 6 | (uint32_t) (p - kAlphabet)) & 0xffffffu;
        bits += 6;
        if (bits >= 8)
        {
            bits -= 8;
            out += (char) (v >> bits & 0xff);
        }
    }
    return out;
}

// Splits a section into records of exactly `fields` fields. The stated count is checked against the
// limit and against the records really there before any is read.
struct Reader
{
    Reader (const juce::ValueTree& t, const char* section, size_t maxRecords, int fieldsPerRecord) : fields (fieldsPerRecord)
    {
        const auto value = t.getProperty (section);
        if (! value.isString())
            throw Malformed();
        text = value.toString().toStdString();
        const auto head = text.find (';');
        const auto n = parseNumber (text.substr (0, head));
        const auto separators = (int64_t) std::count (text.begin(), text.end(), ';');
        if (n < 0 || n > (int64_t) maxRecords || n != separators)
            throw Malformed();
        count = (size_t) n;
        pos = head == std::string::npos ? text.size() : head + 1;
    }
    void record()
    {
        if (next != 0 && next != fields)
            throw Malformed();
        next = 0;
    }
    std::string raw()
    {
        if (next >= fields || pos > text.size())
            throw Malformed();
        const char wanted = ++next < fields ? ',' : ';';
        const auto end = text.find_first_of (",;", pos);
        if (end == std::string::npos ? next < fields : text[end] != wanted)
            throw Malformed();
        auto s = text.substr (pos, end == std::string::npos ? std::string::npos : end - pos);
        pos = end == std::string::npos ? text.size() + 1 : end + 1;
        return s;
    }
    int64_t num() { return parseNumber (raw()); }
    int small() { return (int) std::clamp<int64_t> (num(), -1000000000, 1000000000); } // sanitised later
    float steps (double perUnit) { return (float) ((double) num() / perUnit); }
    bool flag() { return num() != 0; }
    Id id()
    {
        const auto v = num();
        if (v < 0 || v > (int64_t) std::numeric_limits<Id>::max())
            throw Malformed();
        return (Id) v;
    }
    std::string name (const char* fallback) { return cleanName (parseBase64 (raw(), (size_t) kMaxNameBytes), fallback); }
    Range range()
    {
        Range r;
        r.lo = small();
        r.hi = small();
        r.fadeIn = small();
        r.fadeOut = small();
        return r;
    }
    std::string text;
    size_t pos = 0, count = 0;
    int fields, next = 0;
};

// IDs are never handed out twice, so the next one must be past every one in use.
template <typename T>
void fixNext (Id& next, const std::vector<T>& items)
{
    for (const auto& x : items)
        if (x.id >= next)
            next = x.id < std::numeric_limits<Id>::max() ? x.id + 1 : x.id;
    next = std::max (next, (Id) 1);
}

void parse (const juce::ValueTree& t, Model& m, Engine& engine, juce::StringArray& notes)
{
    const auto engineName = t.getProperty ("engine").toString();
    if (engineName != "chopper" && engineName != "multisampler")
        throw Malformed();
    engine = engineName == "multisampler" ? Engine::Multisampler : Engine::Chopper;
    {
        Reader r (t, "instrument", 1, kInstrumentFields);
        if (r.count != 1)
            throw Malformed();
        m.name = r.name ("");
        m.nextAsset = r.id();
        m.nextZone = r.id();
        for (auto& n : m.nextGroup)
            n = r.id();
        r.record();
    }
    {
        Reader r (t, "assets", (size_t) kMaxAssets, kAssetFields);
        for (size_t i = 0; i < r.count; ++i)
        {
            Asset a;
            a.id = r.id();
            a.name = r.name ("Sample");
            a.path = parseBase64 (r.raw(), (size_t) kMaxPathBytes);
            a.hash = r.raw();
            a.ext = r.raw();
            const auto rate = (double) r.num() / 1000.0;
            const auto frames = r.num();
            const auto channels = r.num();
            r.record();
            if ((! a.hash.empty() && ! isContentHash (a.hash)) || ! isLibraryExtension (a.ext) || ! isValidUtf8 (a.path))
                throw Malformed();
            // Only a hint until the file has been read again.
            if (rate >= 1.0 && rate <= 1.0e6 && frames > 0 && frames <= kMaxFrame && channels > 0 && channels <= 1024)
            {
                a.rate = rate;
                a.frames = frames;
                a.channels = (int) channels;
            }
            if (a.id == 0 || find (m.assets, a.id) != nullptr)
            {
                notes.add ("A sample was listed twice and was left out");
                continue;
            }
            m.assets.push_back (std::move (a));
        }
    }
    {
        Reader r (t, "groups", (size_t) (kMaxGroups * kGroupKinds), kGroupFields);
        for (size_t i = 0; i < r.count; ++i)
        {
            const auto kind = r.num();
            if (kind < 0 || kind >= kGroupKinds)
                throw Malformed();
            auto& groups = m.groups[(size_t) kind];
            Group g;
            g.id = r.id();
            g.name = r.name ("Group");
            g.colour = (uint32_t) (r.num() & 0xffffff);
            g.mute = r.flag();
            g.solo = r.flag();
            r.record();
            if (g.id == 0 || find (groups, g.id) != nullptr)
            {
                notes.add ("A group was listed twice and was left out");
                continue;
            }
            if (groups.size() >= (size_t) kMaxGroups)
                throw Malformed();
            sanitise (g);
            groups.push_back (std::move (g));
        }
    }
    {
        Reader r (t, "zones", (size_t) kMaxZones, kZoneFields);
        int cleared = 0;
        for (size_t i = 0; i < r.count; ++i)
        {
            Zone z;
            z.id = r.id();
            z.asset = r.id();
            std::array<Id*, kGroupKinds> groupIds { &z.uiGroup, &z.mappingGroup, &z.roundRobin, &z.layer };
            for (auto* g : groupIds)
                *g = r.id();
            z.name = r.name ("Zone");
            z.colour = (uint32_t) (r.num() & 0xffffff);
            z.key = r.range();
            z.velocity = r.range();
            z.select.lo = r.steps (kUnitSteps);
            z.select.hi = r.steps (kUnitSteps);
            z.select.fadeIn = r.steps (kUnitSteps);
            z.select.fadeOut = r.steps (kUnitSteps);
            z.root = r.small();
            z.cents = r.steps (kCentSteps);
            z.tracking = r.steps (kUnitSteps);
            z.gainDb = r.steps (kGainSteps);
            z.pan = r.steps (kUnitSteps);
            z.start = r.num();
            z.end = r.num();
            z.reverse = r.flag();
            z.loop = r.flag();
            z.loopStart = r.num();
            z.loopEnd = r.num();
            z.mute = r.flag();
            z.solo = r.flag();
            r.record();
            sanitise (z);
            if (z.id == 0 || find (m.zones, z.id) != nullptr)
            {
                notes.add ("A zone was listed twice and was left out");
                continue;
            }
            if (z.asset != 0 && find (m.assets, z.asset) == nullptr)
            {
                z.asset = 0;
                ++cleared;
            }
            for (int kind = 0; kind < kGroupKinds; ++kind)
                if (*groupIds[(size_t) kind] != 0 && find (m.groups[(size_t) kind], *groupIds[(size_t) kind]) == nullptr)
                {
                    *groupIds[(size_t) kind] = 0;
                    ++cleared;
                }
            m.zones.push_back (std::move (z));
        }
        if (cleared > 0)
            notes.add (juce::String (cleared) + " zone settings pointed at samples or groups that aren't in the project");
    }
    if (t.hasProperty ("chops"))
    {
        Reader r (t, "chops", (size_t) kMaxZones, 2);
        for (size_t i = 0; i < r.count; ++i)
        {
            const auto id = r.id();
            const int pad = r.small();
            r.record();
            if (auto* z = find (m.zones, id))
            {
                z->chop = pad;
                sanitise (*z);
            }
        }
    }
    if (t.hasProperty ("plays"))
    {
        Reader r (t, "plays", (size_t) kMaxZones, 2);
        for (size_t i = 0; i < r.count; ++i)
        {
            const auto id = r.id();
            const auto play = r.num();
            r.record();
            if (auto* z = find (m.zones, id))
            {
                z->play = play;
                sanitise (*z);
            }
        }
    }
    if (t.hasProperty ("loops"))
    {
        Reader r (t, "loops", (size_t) kMaxZones, 4);
        for (size_t i = 0; i < r.count; ++i)
        {
            const auto id = r.id();
            const bool pingPong = r.flag();
            const float fade = r.steps (kUnitSteps);
            const bool oneShot = r.flag();
            r.record();
            if (auto* z = find (m.zones, id))
            {
                z->pingPong = pingPong;
                z->loopFade = fade;
                z->oneShot = oneShot;
                sanitise (*z);
            }
        }
    }
    if (t.hasProperty ("tunes"))
    {
        Reader r (t, "tunes", (size_t) kMaxZones, 2);
        for (size_t i = 0; i < r.count; ++i)
        {
            const auto id = r.id();
            const int semis = r.small();
            r.record();
            if (auto* z = find (m.zones, id))
            {
                z->semis = (float) semis;
                sanitise (*z);
            }
        }
    }
    if (t.hasProperty ("pads"))
    {
        Reader r (t, "pads", (size_t) kMaxZones, 2);
        for (size_t i = 0; i < r.count; ++i)
        {
            const auto id = r.id();
            const int pad = r.small();
            r.record();
            if (auto* z = find (m.zones, id))
            {
                z->pad = pad;
                sanitise (*z);
            }
        }
    }
    fixNext (m.nextAsset, m.assets);
    fixNext (m.nextZone, m.zones);
    for (int kind = 0; kind < kGroupKinds; ++kind)
        fixNext (m.nextGroup[(size_t) kind], m.groups[(size_t) kind]);
}
} // namespace

int stateTextSize (const juce::ValueTree& t)
{
    int n = 0;
    for (int i = 0; i < t.getNumProperties(); ++i)
    {
        const auto name = t.getPropertyName (i);
        n += name.toString().length() + 4 + (int) t.getProperty (name).toString().getNumBytesAsUTF8();
    }
    return n;
}

juce::ValueTree encodeState (const Model& m, Engine engine, int quota, int* pathsLeftOut)
{
    juce::ValueTree t (kStateTag);
    t.setProperty ("format", kStateFormat, nullptr);
    t.setProperty ("engine", engine == Engine::Multisampler ? "multisampler" : "chopper", nullptr);
    Writer w (1);
    w.record();
    w.string (m.name);
    w.num (m.nextAsset);
    w.num (m.nextZone);
    for (const auto n : m.nextGroup)
        w.num (n);
    t.setProperty ("instrument", juce::String (w.text), nullptr);
    t.setProperty ("groups", juce::String (writeGroups (m)), nullptr);
    t.setProperty ("zones", juce::String (writeZones (m)), nullptr);
    t.setProperty ("assets", juce::String (writeAssets (m, {})), nullptr);
    // Apart from the zones, so that their format stays as it is. Left out when there are none.
    const auto numChops = std::count_if (m.zones.begin(), m.zones.end(), [] (const Zone& z) { return z.chop >= 0; });
    if (numChops > 0)
    {
        Writer chops ((size_t) numChops);
        for (const auto& z : m.zones)
            if (z.chop >= 0)
            {
                chops.record();
                chops.num (z.id);
                chops.num (z.chop);
            }
        t.setProperty ("chops", juce::String (chops.text), nullptr);
    }
    const auto numPlays = std::count_if (m.zones.begin(), m.zones.end(), [] (const Zone& z) { return z.play >= 0; });
    if (numPlays > 0)
    {
        Writer plays ((size_t) numPlays);
        for (const auto& z : m.zones)
            if (z.play >= 0)
            {
                plays.record();
                plays.num (z.id);
                plays.num (z.play);
            }
        t.setProperty ("plays", juce::String (plays.text), nullptr);
    }
    // Coarse tune is a table of its own, so states from before it (and without it) read the same.
    const auto numTunes = std::count_if (m.zones.begin(), m.zones.end(), [] (const Zone& z) { return z.semis != 0.0f; });
    if (numTunes > 0)
    {
        Writer tunes ((size_t) numTunes);
        for (const auto& z : m.zones)
            if (z.semis != 0.0f)
            {
                tunes.record();
                tunes.num (z.id);
                tunes.num ((int64_t) std::lround (z.semis));
            }
        t.setProperty ("tunes", juce::String (tunes.text), nullptr);
    }
    const auto numPads = std::count_if (m.zones.begin(), m.zones.end(), [] (const Zone& z) { return z.pad >= 0; });
    if (numPads > 0)
    {
        Writer pads ((size_t) numPads);
        for (const auto& z : m.zones)
            if (z.pad >= 0)
            {
                pads.record();
                pads.num (z.id);
                pads.num (z.pad);
            }
        t.setProperty ("pads", juce::String (pads.text), nullptr);
    }
    const auto hasLoopExtras = [] (const Zone& z) { return z.pingPong || z.loopFade > 0.0f || z.oneShot; };
    const auto numLoops = std::count_if (m.zones.begin(), m.zones.end(), hasLoopExtras);
    if (numLoops > 0)
    {
        Writer loops ((size_t) numLoops);
        for (const auto& z : m.zones)
            if (hasLoopExtras (z))
            {
                loops.record();
                loops.num (z.id);
                loops.num (z.pingPong);
                loops.steps (z.loopFade, kUnitSteps);
                loops.num (z.oneShot);
            }
        t.setProperty ("loops", juce::String (loops.text), nullptr);
    }

    std::set<Id> left;
    int over = stateTextSize (t) - quota;
    if (over > 0)
    {
        std::vector<const Asset*> byCost;
        for (const auto& a : m.assets)
            if (! a.path.empty())
                byCost.push_back (&a);
        std::stable_sort (byCost.begin(), byCost.end(), [] (const Asset* a, const Asset* b) {
            return a->hash.empty() != b->hash.empty() ? ! a->hash.empty() : a->path.size() > b->path.size();
        });
        for (const auto* a : byCost)
        {
            if (over <= 0)
                break;
            over -= (int) base64 (a->path).size();
            left.insert (a->id);
        }
        t.setProperty ("assets", juce::String (writeAssets (m, left)), nullptr);
    }
    if (pathsLeftOut != nullptr)
        *pathsLeftOut = (int) left.size();
    return t;
}

StateResult decodeState (const juce::ValueTree& t, Model& model, Engine& engine, juce::StringArray& notes)
{
    if (! t.isValid())
        return StateResult::None;
    try
    {
        const auto format = parseNumber (t.getProperty ("format").toString().toStdString());
        if (format > kStateFormat)
            return StateResult::Newer;
        if (format < 1 || t.getNumChildren() > 0)
            return StateResult::Malformed;
        Model m;
        Engine e = Engine::Chopper;
        juce::StringArray n;
        parse (t, m, e, n);
        model = std::move (m);
        engine = e;
        n.removeDuplicates (false);
        notes.addArray (n);
        return StateResult::Ok;
    }
    catch (const Malformed&)
    {
        return StateResult::Malformed;
    }
}

// It is written back into every later save, so nothing in it may count towards the loader's limits on
// entities, attributes and elements, or the saved project could be refused when it is next opened.
juce::ValueTree preservableState (const juce::ValueTree& t)
{
    constexpr const char* plain = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_,;.|+/";
    if (! t.hasType (kStateTag) || t.getNumChildren() > 0 || t.getNumProperties() > 32 || stateTextSize (t) > kStateQuota)
        return {};
    juce::ValueTree out (kStateTag);
    for (int i = 0; i < t.getNumProperties(); ++i)
    {
        const auto name = t.getPropertyName (i);
        const auto value = t.getProperty (name).toString();
        if (name.toString().length() > 32 || ! name.toString().containsOnly ("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz")
            || ! value.containsOnly (plain))
            return {};
        out.setProperty (name, value, nullptr);
    }
    return out;
}
} // namespace chop::ms
