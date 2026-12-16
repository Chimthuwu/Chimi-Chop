#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "stems/Stems.h"

#include <juce_cryptography/juce_cryptography.h>
#include <set>

using namespace chop;

namespace
{
// What the LFOs and randoms can move, as their parameters end.
constexpr std::array<const char*, chop::ms::numModTargets> kModTargetIds { "Volume", "Pan", "Cutoff", "Pitch", "Play", "Select", "Glide" };
// What they can move in the step row (not part of an Osc: saved pad mods keep their own numbering).
constexpr std::array<const char*, chop::ms::Mods::numStepTargets> kStepTargetIds { "Pad", "Note", "Velocity" };

// The envelope numbers each note can spread, at random: a parameter each, "sp" + the name of the
// one it spreads, and where it is in Shape::values().
struct SpreadParam
{
    const char *id, *name;
    int index;
};
constexpr std::array<SpreadParam, 16> kSpreadParams { {
    { "spAttack", "Amp Attack", 0 }, { "spDecay", "Amp Decay", 1 }, { "spSustain", "Amp Sustain", 2 }, { "spRelease", "Amp Release", 3 },
    { "spFilterAttack", "Filter Attack", 4 }, { "spFilterDecay", "Filter Decay", 5 }, { "spFilterSustain", "Filter Sustain", 6 }, { "spFilterRelease", "Filter Release", 7 },
    { "spPitchAttack", "Pitch Attack", 8 }, { "spPitchDecay", "Pitch Decay", 9 }, { "spPitchSustain", "Pitch Sustain", 10 }, { "spPitchRelease", "Pitch Release", 11 },
    { "spCutoff", "Cutoff", 12 }, { "spResonance", "Resonance", 13 }, { "spFilterEnv", "Filter Env Amount", 15 }, { "spPitchEnv", "Pitch Env Amount", 16 },
} };

// A pad's own envelopes, LFO and random as text, for projects and kits: "index:value" for each of
// their numbers that isn't the default, so that a pad near the defaults costs a few bytes.
template <size_t N>
juce::String numbersToString (const std::array<float, N>& v, const std::array<float, N>& d)
{
    juce::StringArray parts;
    for (size_t i = 0; i < N; ++i)
        if (v[i] != d[i])
            parts.add (juce::String ((int) i) + ":" + juce::String (v[i])); // as short as it can be and still the same number
    return parts.joinIntoString (" ");
}
template <size_t N>
std::array<float, N> numbersFromString (const juce::String& text, std::array<float, N> v)
{
    juce::StringArray parts;
    parts.addTokens (text, " ", "");
    for (const auto& part : parts)
        if (const int i = part.upToFirstOccurrenceOf (":", false, false).getIntValue(); part.containsChar (':') && juce::isPositiveAndBelow (i, (int) N))
            v[(size_t) i] = part.fromFirstOccurrenceOf (":", false, false).getFloatValue();
    return v;
}
juce::String envToString (const chop::ms::Shape& e) { return numbersToString (e.values(), chop::ms::Shape {}.values()); }
chop::ms::Shape envFromString (const juce::String& text) { return chop::ms::Shape::fromValues (numbersFromString (text, chop::ms::Shape {}.values())); }
chop::ms::Mods modsFromString (const juce::String& text) { return chop::ms::Mods::fromValues (numbersFromString (text, chop::ms::Mods {}.values())); }

// 1.3 and earlier gave every pad its own attack and release, and GLOBAL added an offset to all of them.
// Since then a pad follows the instrument's amp envelope unless it has an envelope of its own. A pad
// from then keeps the sound it had: the envelope most pads used becomes the instrument's, and a pad
// that differed gets its own.
struct LegacyAmp { float attack = 1.0f, release = 40.0f; };

bool hasLegacyEnvelope (const juce::ValueTree& pad)
{
    return pad.hasType ("Pad") && ! pad.hasProperty ("env") && (pad.hasProperty ("attack") || pad.hasProperty ("release"));
}

LegacyAmp legacyAmpOf (const juce::ValueTree& pad, float globalAttack, float globalRelease)
{
    auto number = [] (const juce::var& v, float fallback) {
        const auto x = (float) (double) v;
        return std::isfinite (x) ? x : fallback;
    };
    // The ranges of the instrument's amp envelope (msAttack, msRelease).
    return { juce::jlimit (1.0f, 2000.0f, number (pad.getProperty ("attack", 1.0f), 1.0f) + globalAttack),
             juce::jlimit (1.0f, 4000.0f, number (pad.getProperty ("release", 40.0f), 40.0f) + globalRelease) };
}

bool anyLegacyEnvelope (const juce::ValueTree& sample)
{
    for (const auto& pad : sample)
        if (hasLegacyEnvelope (pad))
            return true;
    return false;
}

// The envelope most chopped pads used (any pad's when none is chopped), or the old default.
LegacyAmp commonLegacyAmp (const juce::ValueTree& sample, float globalAttack, float globalRelease)
{
    std::vector<std::pair<LegacyAmp, int>> counts;
    for (const bool chopped : { true, false })
    {
        for (const auto& pad : sample)
        {
            if (! hasLegacyEnvelope (pad) || (chopped && ! ((double) pad.getProperty ("cue", -1.0) >= 0.0)))
                continue;
            const auto a = legacyAmpOf (pad, globalAttack, globalRelease);
            auto it = std::find_if (counts.begin(), counts.end(),
                                    [&] (const auto& c) { return c.first.attack == a.attack && c.first.release == a.release; });
            if (it == counts.end())
                counts.push_back ({ a, 1 });
            else
                ++it->second;
        }
        if (! counts.empty())
            break;
    }
    if (counts.empty())
        return legacyAmpOf (juce::ValueTree ("Pad"), globalAttack, globalRelease);
    return std::max_element (counts.begin(), counts.end(), [] (const auto& x, const auto& y) { return x.second < y.second; })->first;
}

// Rewrites the pads of a raw (not yet cleaned) Sample tree: an old attack/release that differs from
// the instrument's becomes the pad's own envelope; the old properties go either way.
void migrateLegacyEnvelopes (juce::ValueTree& sample, float globalAttack, float globalRelease, LegacyAmp instrument)
{
    for (auto pad : sample)
    {
        if (! hasLegacyEnvelope (pad))
            continue;
        const auto a = legacyAmpOf (pad, globalAttack, globalRelease);
        if (std::abs (a.attack - instrument.attack) > 0.05f || std::abs (a.release - instrument.release) > 0.05f)
        {
            chop::ms::Shape env;
            env.amp.attackMs = a.attack;
            env.amp.releaseMs = a.release;
            pad.setProperty ("env", envToString (env), nullptr);
        }
        pad.removeProperty ("attack", nullptr);
        pad.removeProperty ("release", nullptr);
    }
}

// The step row as text: a step is "pad,note,velocity,length,gate,chance", a space between steps. A
// whole step goes in one property and stays one number, so damage is a step at a time. Projects
// saved before per-step gate have four fields (they follow the global gate, gate -1), and before
// per-step chance five (they always play).
juce::String sequenceToString (const chop::Sequence& s)
{
    juce::StringArray parts;
    for (const auto& st : s.steps)
        parts.add (juce::String ((int) st.pad) + "," + juce::String ((int) st.note) + "," + juce::String ((int) st.velocity)
                   + "," + juce::String ((int) st.length) + "," + juce::String ((int) st.gate) + "," + juce::String ((int) st.chance));
    return parts.joinIntoString (" ");
}
chop::Sequence sequenceFromString (const juce::String& text)
{
    chop::Sequence s;
    juce::StringArray parts;
    parts.addTokens (text, " ", "");
    for (int i = 0; i < chop::Sequence::numSteps && i < parts.size(); ++i)
    {
        juce::StringArray f;
        f.addTokens (parts[i], ",", "");
        if (f.size() < 4 || f.size() > 6)
            continue;
        chop::Step st;
        st.pad = (int8_t) juce::jlimit (-1, 127, f[0].getIntValue());
        st.note = (int8_t) juce::jlimit (-1, 127, f[1].getIntValue());
        st.velocity = (uint8_t) juce::jlimit (0, 127, f[2].getIntValue());
        st.length = (uint8_t) juce::jlimit (1, chop::Step::maxLength, f[3].getIntValue());
        st.gate = f.size() >= 5 ? (int8_t) juce::jlimit (-1, 100, f[4].getIntValue()) : (int8_t) -1;
        st.chance = f.size() >= 6 ? (uint8_t) juce::jlimit (0, 100, f[5].getIntValue()) : (uint8_t) 100;
        st.sanitise();
        s.steps[(size_t) i] = st;
    }
    return s;
}

const juce::StringArray kTempoModes { "Original", "Host Sync", "Manual" };
const juce::StringArray kQuantize { "Off", "1/32", "1/16", "1/8", "1/4", "1/2", "1 Bar" };
const double kQuantizeBeats[] = { 0.0, 0.125, 0.25, 0.5, 1.0, 2.0, 4.0 };

// Appearance values come from project files anyone can edit. Parse strictly, refuse non-finite
// values ("nan", "inf", 1e999) and clamp to the supported range; absence means the default.
bool readAppearance (const juce::ValueTree& ui, const char* name, float lo, float hi, float& out)
{
    const auto v = ui.getProperty (name);
    if (v.isVoid())
        return false;
    float d = 0.0f;
    if (v.isDouble() || v.isInt() || v.isInt64())
        d = (float) (double) v;
    else
    {
        const auto s = v.toString().trim();
        if (s.isEmpty() || ! s.containsOnly ("0123456789+-.eE") || ! s.containsAnyOf ("0123456789"))
            return false;
        d = (float) s.getDoubleValue();
    }
    if (! std::isfinite (d))
        return false;
    out = juce::jlimit (lo, hi, d);
    return true;
}

// Tempo and key again, from the separated parts: drums for the beat, bass and the rest for the key.
analysis::Result analyseFromStems (const LoadedSample& s, const std::vector<StereoPtr>& stems, const juce::StringArray& names)
{
    const int n = s.original->size();
    const auto mix = monoMix (*s.original);
    std::vector<float> drums, bass, harmonic ((size_t) n, 0.0f);
    bool anyHarmonic = false;
    for (int i = 0; i < names.size() && i < (int) stems.size(); ++i)
    {
        const auto m = monoMix (*stems[(size_t) i]);
        const auto name = names[i].toLowerCase();
        if (name.contains ("drum"))
            drums = m;
        else if (name.contains ("bass"))
            bass = m;
        else
        {
            for (int k = 0; k < n; ++k)
                harmonic[(size_t) k] += m[(size_t) k];
            anyHarmonic = true;
        }
    }
    return analysis::analyseWithStems (mix.data(), drums.empty() ? nullptr : drums.data(), bass.empty() ? nullptr : bass.data(),
                                       anyHarmonic ? harmonic.data() : nullptr, n, s.fileRate);
}

Pad sanitise (Pad p, double lengthSec)
{
    auto clampF = [] (float v, float lo, float hi, float fallback) { return std::isfinite (v) ? juce::jlimit (lo, hi, v) : fallback; };
    if (! std::isfinite (p.cue) || p.cue >= lengthSec)
        p.cue = -1.0;
    if (! std::isfinite (p.end) || p.end <= p.cue || p.end > lengthSec)
        p.end = -1.0;
    p.gainDb = clampF (p.gainDb, -24.0f, 12.0f, 0.0f);
    p.pan = clampF (p.pan, -1.0f, 1.0f, 0.0f);
    p.keyShift = clampF (p.keyShift, -Pad::maxKeyShift, Pad::maxKeyShift, 0.0f);
    p.stretch = clampF (p.stretch, -75.0f, 300.0f, 0.0f);
    p.filter = clampF (p.filter, -1.0f, 1.0f, 0.0f);
    p.env = chop::ms::Shape::fromValues (p.env.values());
    p.mods = chop::ms::Mods::fromValues (p.mods.values());
    p.mode = (PadMode) juce::jlimit (0, 2, (int) p.mode);
    p.choke = juce::jlimit (0, 8, p.choke);
    p.fx.sanitise();
    return p;
}

juce::String padName (int i)
{
    return juce::String::charToString ((juce::juce_wchar) ('A' + i / kPadsPerBank)) + juce::String (i % kPadsPerBank + 1);
}
} // namespace

// The worker's own thread, with a stack size we choose: decoders and parsers run here on files from
// anywhere, and a std::thread gets the platform's secondary-thread default (512 KB on macOS), which a
// crafted file once overflowed through JUCE's recursive XML parser.
class FlayrChopProcessor::JobThread final : private juce::Thread
{
public:
    explicit JobThread (std::function<void()> fn) : juce::Thread ("ChimiChop worker", 8 * 1024 * 1024), body (std::move (fn))
    {
        if (! startThread())
            throw std::runtime_error ("can't start the worker thread");
    }
    ~JobThread() override { waitForThreadToExit (-1); } // jobs stop on cancelJob; never killed

private:
    void run() override { body(); }
    std::function<void()> body;
};

// One main stereo output, plus 15 optional stereo outputs a pad can be routed to. The extras are
// off until the host enables them (FL Studio: right-click the plug-in's output in the mixer routing
// menu; Ableton: the "Activate" extra outputs; Bitwig: the plug-in's multi-out), so a plain
// instrument track behaves exactly as before.
juce::AudioProcessor::BusesProperties FlayrChopProcessor::makeBuses()
{
    auto buses = BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true);
    for (int b = 2; b <= chop::kMaxOutputBuses; ++b)
        buses = buses.withOutput ("Out " + juce::String (b), juce::AudioChannelSet::stereo(), false);
    return buses;
}

FlayrChopProcessor::FlayrChopProcessor()
    : AudioProcessor (makeBuses()),
      apvts (*this, nullptr, "FlayrChop", createLayout())
{
    // Pads listen to C1 upwards until the user maps them elsewhere.
    for (int i = 0; i < kNumPads; ++i)
        padNote[(size_t) i] = kFirstPadNote + i;

    // One-time move of the old product folders (samples, stem cache, model, device settings).
    migrateLegacyProductFolders();

    rawVolume = apvts.getRawParameterValue ("volume");
    rawOtt = apvts.getRawParameterValue ("ott");
    rawPan = apvts.getRawParameterValue ("pan");
    for (size_t i = 0; i < kSpreadParams.size(); ++i)
        rawSpread[i] = apvts.getRawParameterValue (kSpreadParams[i].id);
    rawPerNote = apvts.getRawParameterValue ("rndPerNote");
    rawFilter = apvts.getRawParameterValue ("filter");
    rawMono = apvts.getRawParameterValue ("mono");
    rawKeys = apvts.getRawParameterValue ("keys");
    rawQuantize = apvts.getRawParameterValue ("quantize");
    rawMultiGain = apvts.getRawParameterValue ("msGain");
    rawMultiSelect = apvts.getRawParameterValue ("msSelect");
    rawMultiPlay = apvts.getRawParameterValue ("msPlay");
    rawMultiVelocity = apvts.getRawParameterValue ("msVelocity");
    for (size_t o = 0; o < 2; ++o)
    {
        const juce::String prefix (o == 0 ? "lfo" : "rnd");
        auto& r = rawMods[o];
        r.wave = apvts.getRawParameterValue ("lfoWave");
        r.rate = apvts.getRawParameterValue (prefix + "Rate");
        r.sync = apvts.getRawParameterValue (prefix + "Sync");
        r.division = apvts.getRawParameterValue (prefix + "Div");
        r.smooth = apvts.getRawParameterValue ("rndSmooth");
        for (size_t t = 0; t < kModTargetIds.size(); ++t)
            r.to[t] = apvts.getRawParameterValue (prefix + kModTargetIds[t]);
        for (size_t t = 0; t < kStepTargetIds.size(); ++t)
            r.steps[t] = apvts.getRawParameterValue (prefix + kStepTargetIds[t]);
    }
    rawMultiMono = apvts.getRawParameterValue ("msMono");
    rawMultiGlide = apvts.getRawParameterValue ("msGlide");
    rawMultiBend = apvts.getRawParameterValue ("msBend");
    rawMultiLive = apvts.getRawParameterValue ("msLiveSelect");
    for (size_t i = 0; i < rawMultiShape.size(); ++i)
        rawMultiShape[i] = apvts.getRawParameterValue (kMultiShapeIds[i]);
    rawMultiPitch = apvts.getRawParameterValue ("msPitch");
    rawMultiAttack = apvts.getRawParameterValue ("msAttack");
    rawMultiRelease = apvts.getRawParameterValue ("msRelease");
    for (int s = 0; s < kMaxStems; ++s)
    {
        rawStemLevel[(size_t) s] = apvts.getRawParameterValue (stemLevelId (s));
        rawStemMute[(size_t) s] = apvts.getRawParameterValue (stemMuteId (s));
        rawStemSolo[(size_t) s] = apvts.getRawParameterValue (stemSoloId (s));
    }
    publishPads();
    refreshStateSnapshot();
    startTimerHz (30);
#if FLAYR_CHOP_TEST_HOOKS
    // Local UI tests only (never in release builds): load a track at start-up.
    if (const auto* path = std::getenv ("FLAYR_CHOP_AUTOLOAD"))
        loadFile (juce::File (juce::String::fromUTF8 (path)));
    // Or a folder into the multisampler, which has no editor yet: one file plays across the keyboard,
    // from C3 (60); several get a key each, from C2 (48) up.
    // Later, because the standalone app restores its last session right after this.
    juce::MessageManager::callAsync ([this, alive = std::weak_ptr<int> (lifetime)] {
        const auto* path = std::getenv ("FLAYR_CHOP_AUTOLOAD_MULTI");
        if (path == nullptr || alive.expired())
            return;
        auto files = juce::File (juce::String::fromUTF8 (path)).findChildFiles (juce::File::findFiles, false);
        files.sort();
        const auto assets = multisampler.importFiles (files).assets;
        for (int i = 0; i < (int) assets.size() && 48 + i < 128; ++i)
        {
            chop::ms::Zone z;
            z.asset = assets[(size_t) i];
            if (assets.size() > 1)
                z.key.lo = z.key.hi = z.root = 48 + i;
            multisampler.addZone (z);
        }
        multisampler.setEngine (chop::ms::Engine::Multisampler);
    });
#endif
}

FlayrChopProcessor::~FlayrChopProcessor()
{
    lifetime.reset(); // queued state restores see this and do nothing
    stopTimer();
    cancelJob = true;
    worker.reset(); // waits for a running job
}

juce::AudioProcessorValueTreeState::ParameterLayout FlayrChopProcessor::createLayout()
{
    using namespace juce;
    std::vector<std::unique_ptr<RangedAudioParameter>> p;
    auto pct = AudioParameterFloatAttributes().withLabel ("%");

    p.push_back (std::make_unique<AudioParameterInt> (ParameterID { "keyShift", 1 }, "Key Shift", -12, 12, 0,
                                                      AudioParameterIntAttributes().withLabel ("st")));
    p.push_back (std::make_unique<AudioParameterBool> (ParameterID { "stretch", 1 }, "HQ Stretch", true));
    p.push_back (std::make_unique<AudioParameterBool> (ParameterID { "formant", 1 }, "Keep Formants", false));
    p.push_back (std::make_unique<AudioParameterChoice> (ParameterID { "tempoMode", 1 }, "Tempo Mode", kTempoModes, 1));
    p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "tempo", 1 }, "Tempo",
                                                        NormalisableRange<float> (40.0f, 250.0f, 0.01f), 120.0f,
                                                        AudioParameterFloatAttributes().withLabel ("BPM")));
    p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "volume", 1 }, "Volume",
                                                        NormalisableRange<float> (-48.0f, 12.0f, 0.1f, 2.0f), 0.0f,
                                                        AudioParameterFloatAttributes().withLabel ("dB")));
    // One-knob OTT-style multiband compression on the output; 0 % is off.
    p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "pan", 3 }, "Pan", NormalisableRange<float> (-100.0f, 100.0f, 0.1f), 0.0f, pct));
    p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "ott", 1 }, "OTT",
                                                        NormalisableRange<float> (0.0f, 100.0f, 0.1f), 0.0f, pct));
    p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "filter", 1 }, "Filter",
                                                        NormalisableRange<float> (-100.0f, 100.0f, 0.1f), 0.0f, pct));
    p.push_back (std::make_unique<AudioParameterBool> (ParameterID { "mono", 1 }, "Mono", true));
    p.push_back (std::make_unique<AudioParameterBool> (ParameterID { "keys", 1 }, "Keys Mode", false));
    p.push_back (std::make_unique<AudioParameterChoice> (ParameterID { "quantize", 1 }, "Quantize", kQuantize, 0));

    for (int s = 0; s < kMaxStems; ++s)
    {
        const String n ("Stem " + String (s + 1));
        p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { stemLevelId (s), 1 }, n + " Level",
                                                            NormalisableRange<float> (0.0f, 100.0f, 0.1f), 100.0f, pct));
        p.push_back (std::make_unique<AudioParameterBool> (ParameterID { stemMuteId (s), 1 }, n + " Mute", false));
        p.push_back (std::make_unique<AudioParameterBool> (ParameterID { stemSoloId (s), 1 }, n + " Solo", false));
    }

    // The multisampler's own. Version hint 2: Audio Unit hosts keep the order of the ones above.
    const auto ms = AudioParameterFloatAttributes().withLabel ("ms");
    p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "msGain", 2 }, "Multi Volume", NormalisableRange<float> (-48.0f, 12.0f, 0.1f, 2.0f), 0.0f,
                                                        AudioParameterFloatAttributes().withLabel ("dB")));
    p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "msSelect", 2 }, "Multi Select", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 0.0f, pct));
    p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "msPitch", 2 }, "Multi Pitch", NormalisableRange<float> (-24.0f, 24.0f, 0.01f), 0.0f,
                                                        AudioParameterFloatAttributes().withLabel ("st")));
    p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "msAttack", 2 }, "Amp Attack", NormalisableRange<float> (1.0f, 2000.0f, 0.1f, 0.4f), 1.0f, ms));
    p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "msRelease", 2 }, "Amp Release", NormalisableRange<float> (1.0f, 4000.0f, 0.1f, 0.4f), 50.0f, ms));
    p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "msPlay", 2 }, "Multi Play Start", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 0.0f, pct));

    // Its envelopes and filter, in the order of kMultiShapeIds.
    const auto semitones = AudioParameterFloatAttributes().withLabel ("st");
    auto add = [&p] (const char* id, const char* name, NormalisableRange<float> range, float value, const AudioParameterFloatAttributes& a) {
        p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { id, 2 }, name, range, value, a));
    };
    const NormalisableRange<float> times (0.0f, 4000.0f, 0.1f, 0.35f), percent (0.0f, 100.0f, 0.1f);
    add ("msDecay", "Amp Decay", times, 300.0f, ms);
    add ("msSustain", "Amp Sustain", percent, 100.0f, pct);
    add ("msCutoff", "Filter Cutoff", NormalisableRange<float> (20.0f, 20000.0f, 1.0f, 0.25f), 20000.0f, AudioParameterFloatAttributes().withLabel ("Hz"));
    add ("msResonance", "Filter Resonance", percent, 0.0f, pct);
    p.push_back (std::make_unique<AudioParameterBool> (ParameterID { "msHighPass", 2 }, "Filter High Pass", false));
    add ("msFilterEnv", "Filter Env Amount", NormalisableRange<float> (-96.0f, 96.0f, 0.1f), 0.0f, semitones);
    add ("msFilterAttack", "Filter Attack", times, 0.0f, ms);
    add ("msFilterDecay", "Filter Decay", times, 300.0f, ms);
    add ("msFilterSustain", "Filter Sustain", percent, 0.0f, pct);
    add ("msFilterRelease", "Filter Release", times, 50.0f, ms);
    add ("msPitchEnv", "Pitch Env Amount", NormalisableRange<float> (-48.0f, 48.0f, 0.1f), 0.0f, semitones);
    add ("msPitchAttack", "Pitch Attack", times, 0.0f, ms);
    add ("msPitchDecay", "Pitch Decay", times, 100.0f, ms);
    add ("msPitchSustain", "Pitch Sustain", percent, 0.0f, pct);
    add ("msPitchRelease", "Pitch Release", times, 50.0f, ms);
    add ("msVelocity", "Velocity Sensitivity", percent, 50.0f, pct); // every voice's

    // How far each envelope number differs from one note to the next.
    for (const auto& sp : kSpreadParams)
        p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { sp.id, 3 }, juce::String ("Per Note ") + sp.name, NormalisableRange<float> (0.0f, 100.0f, 0.1f), 0.0f, pct));

    // The instrument's LFO and random, and how far each moves what.
    {
        const NormalisableRange<float> rate (0.01f, 40.0f, 0.01f, 0.3f), depth (-100.0f, 100.0f, 0.1f);
        const juce::StringArray divisions { "4 bars", "2 bars", "1 bar", "1/2", "1/4", "1/8", "1/16", "1/32" };
        const auto hz = AudioParameterFloatAttributes().withLabel ("Hz");
        for (const auto* prefix : { "lfo", "rnd" })
        {
            const juce::String id (prefix), name (juce::String (prefix) == "lfo" ? "LFO" : "Random");
            if (id == "lfo")
                p.push_back (std::make_unique<AudioParameterChoice> (ParameterID { "lfoWave", 3 }, "LFO Wave", juce::StringArray { "Sine", "Triangle", "Saw", "Square" }, 0));
            p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { id + "Rate", 3 }, name + " Rate", rate, id == "lfo" ? 2.0f : 4.0f, hz));
            p.push_back (std::make_unique<AudioParameterBool> (ParameterID { id + "Sync", 3 }, name + " Sync", false));
            p.push_back (std::make_unique<AudioParameterChoice> (ParameterID { id + "Div", 3 }, name + " Note", divisions, 4));
            if (id == "rnd")
                p.push_back (std::make_unique<AudioParameterBool> (ParameterID { "rndPerNote", 3 }, "Random Per Note", false));
            if (id == "rnd")
                p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "rndSmooth", 3 }, "Random Smooth", NormalisableRange<float> (0.0f, 100.0f, 0.1f), 0.0f, pct));
            for (const auto* target : kModTargetIds)
                p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { id + target, 3 }, name + " to " + juce::String (target), depth, 0.0f, pct));
            for (const auto* target : kStepTargetIds)
                p.push_back (std::make_unique<AudioParameterFloat> (ParameterID { id + target, 3 }, name + " to Step " + juce::String (target), depth, 0.0f, pct));
        }
    }
    p.push_back (std::make_unique<AudioParameterBool> (ParameterID { "msMono", 2 }, "Multi Mono", false));
    add ("msGlide", "Multi Glide", NormalisableRange<float> (0.0f, 2000.0f, 0.1f, 0.4f), 0.0f, ms);
    add ("msBend", "Multi Bend Range", NormalisableRange<float> (0.0f, 24.0f, 1.0f), 2.0f, semitones);
    p.push_back (std::make_unique<AudioParameterBool> (ParameterID { "msLiveSelect", 2 }, "Multi Live Select", false));
    return { p.begin(), p.end() };
}

bool FlayrChopProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    // Mono and stereo tracks both work: mono hosts get the stereo mix summed to one channel.
    if (layouts.outputBuses.isEmpty())
        return false;
    const auto out = layouts.getMainOutputChannelSet();
    if (out != juce::AudioChannelSet::stereo() && out != juce::AudioChannelSet::mono())
        return false;
    // The extra outputs (one per pad group) are stereo pairs, or switched off.
    for (int b = 1; b < layouts.outputBuses.size(); ++b)
        if (! layouts.outputBuses[b].isDisabled() && layouts.outputBuses[b] != juce::AudioChannelSet::stereo())
            return false;
    return true;
}

void FlayrChopProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    sampler.prepare (sampleRate);
    hostRate = sampleRate;
    monoScratch.assign ((size_t) juce::jmax (1024, samplesPerBlock), 0.0f);
    tailEstimate.store (0.0, std::memory_order_relaxed);
    for (auto& p : pending)
        p = Pending {};
    held.fill (false);
    multiPlayer.prepare (sampleRate);
    multiMidi.ensureSize (4096);
}

//==============================================================================
Globals FlayrChopProcessor::readGlobals() const
{
    // Parameters can be set by hosts and automation; a non-finite one must not reach the audio.
    auto finiteOr = [] (float v, float fallback) { return std::isfinite (v) ? v : fallback; };
    Globals g;
    g.gain = juce::Decibels::decibelsToGain (finiteOr (rawVolume->load(), 0.0f), -47.9f);
    g.filter = juce::jlimit (-1.0f, 1.0f, finiteOr (rawFilter->load(), 0.0f) / 100.0f);
    const auto controls = readMultiControls(); // one instrument: the envelopes and velocity are every voice's
    g.velocity = controls.velocity;
    g.shape = controls.shape;
    g.ott = juce::jlimit (0.0f, 1.0f, finiteOr (rawOtt->load(), 0.0f) * 0.01f);
    g.mono = rawMono->load() > 0.5f;
    g.keysMode = rawKeys->load() > 0.5f;
    g.keysPad = keysPadAudio.load (std::memory_order_relaxed);
    g.numStems = numStemsAudio.load (std::memory_order_relaxed);
    bool anySolo = false;
    for (int s = 0; s < g.numStems; ++s)
        anySolo = anySolo || rawStemSolo[(size_t) s]->load() > 0.5f;
    for (int s = 0; s < kMaxStems; ++s)
    {
        float v = juce::jlimit (0.0f, 1.0f, finiteOr (rawStemLevel[(size_t) s]->load(), 100.0f) / 100.0f);
        if (rawStemMute[(size_t) s]->load() > 0.5f || (anySolo && rawStemSolo[(size_t) s]->load() < 0.5f))
            v = 0.0f;
        g.stemGain[(size_t) s] = v;
    }
    return g;
}

//==============================================================================
// The step row

void FlayrChopProcessor::setSequence (const chop::Sequence& s)
{
    for (size_t i = 0; i < s.steps.size(); ++i)
        sequenceData[i].store (chop::Sequence::pack (s.steps[i]), std::memory_order_relaxed);
    sequencePreset.store (-1);
}

chop::Sequence FlayrChopProcessor::getSequence() const
{
    chop::Sequence s;
    for (size_t i = 0; i < s.steps.size(); ++i)
        s.steps[i] = chop::Sequence::unpack (sequenceData[i].load (std::memory_order_relaxed));
    return s;
}

void FlayrChopProcessor::setStep (int index, const chop::Step& step)
{
    if (! juce::isPositiveAndBelow (index, chop::Sequence::numSteps))
        return;
    sequenceData[(size_t) index].store (chop::Sequence::pack (step), std::memory_order_relaxed);
    sequencePreset.store (-1);
}

chop::Step FlayrChopProcessor::getStep (int index) const
{
    if (! juce::isPositiveAndBelow (index, chop::Sequence::numSteps))
        return {};
    return chop::Sequence::unpack (sequenceData[(size_t) index].load (std::memory_order_relaxed));
}

void FlayrChopProcessor::applySequencePreset (int index)
{
    if (index < 0 || index >= (int) chop::builtInPatterns().size())
    {
        sequencePreset.store (-1);
        return;
    }
    refreshSequencePads();
    setSequence (chop::presetSequence (index, getSequencePads()));
    sequencePreset.store (index);
}

void FlayrChopProcessor::setSequenceRunning (bool shouldRun)
{
    if (shouldRun)
    {
        refreshSequencePads();
        if (! getSequence().used()) // nothing programmed yet: start from the preset on show
            applySequencePreset (juce::jmax (0, getSequencePreset()));
    }
    sequenceRunning.store (shouldRun);
}

void FlayrChopProcessor::setSequenceRate (int index)
{
    sequenceRate.store (juce::jlimit (0, (int) chop::patternRates().size() - 1, index));
}

void FlayrChopProcessor::setSequenceGate (float fraction)
{
    sequenceGate.store (juce::jlimit (0.1f, 1.0f, fraction));
}

void FlayrChopProcessor::refreshSequencePads()
{
    std::vector<int> v;
    for (int i = 0; i < kNumPads; ++i)
        if (selection.test ((size_t) i) && pads[(size_t) i].hasCue())
            v.push_back (i);
    if (v.size() < 2)
    {
        v.clear();
        for (int i = bank * kPadsPerBank; i < (bank + 1) * kPadsPerBank; ++i)
            if (pads[(size_t) i].hasCue())
                v.push_back (i);
    }
    for (size_t i = 0; i < v.size(); ++i)
        sequencePads[i].store (v[i], std::memory_order_relaxed);
    sequencePadCount.store ((int) v.size(), std::memory_order_release);
}

std::vector<int> FlayrChopProcessor::getSequencePads() const
{
    std::vector<int> v;
    const int count = juce::jlimit (0, kNumPads, sequencePadCount.load (std::memory_order_acquire));
    for (int i = 0; i < count; ++i)
        v.push_back (sequencePads[(size_t) i].load (std::memory_order_relaxed));
    return v;
}

void FlayrChopProcessor::generateSequence (juce::MidiBuffer& midi, int n, double hostBpmNow, double ppq, bool sync,
                                           const Context& c, const chop::ms::Mods& mods)
{
    constexpr int channel = 16; // its own channel: step notes never collide with played ones
    const bool run = sequenceRunning.load() && ! c.g.keysMode;
    if (! run)
    {
        if (sequenceWasRunning)
        {
            // Its notes went to the engine that was selected while it ran; release both.
            midi.addEvent (juce::MidiMessage::allNotesOff (channel), 0);
            multiMidi.addEvent (juce::MidiMessage::allNotesOff (channel), 0);
            for (auto& o : stepOffs)
                o = StepOff {};
            sequenceWasRunning = false;
            sequenceStep.store (-1);
        }
        return;
    }

    const int spb = chop::patternRates()[(size_t) juce::jlimit (0, (int) chop::patternRates().size() - 1, sequenceRate.load())].stepsPerBeat;
    const float gate = sequenceGate.load();
    const double sr = hostRate.load() > 0.0 ? hostRate.load() : (getSampleRate() > 0.0 ? getSampleRate() : 48000.0);
    double bpmNow = hostBpmNow > 0.0 ? hostBpmNow : getTargetBpm();
    if (! (bpmNow > 0.0) || ! std::isfinite (bpmNow))
        bpmNow = 120.0;
    const double beatsPerSample = bpmNow / 60.0 / sr;

    if (! sequenceWasRunning)
    {
        sequenceFreeBeat = 0.0; // a freshly started row begins on its first step
        sequenceWasRunning = true;
    }
    const double b0 = sync ? ppq : sequenceFreeBeat;
    const double b1 = b0 + n * beatsPerSample;

    // Note-offs that came due in this block (or move one block closer).
    for (auto& o : stepOffs)
        if (o.note >= 0)
        {
            if (o.left < n)
            {
                auto& buf = o.multi ? multiMidi : midi;
                buf.addEvent (juce::MidiMessage::noteOff (channel, o.note), (int) juce::jmax<int64_t> (0, o.left));
                o = StepOff {};
            }
            else
                o.left -= n;
        }

    // What the instrument's LFO and random add to the row: which pad, which note, how loud. Sampled
    // once a block, which is far shorter than a step, and their own runners so that moving a step
    // never disturbs the ones shaping the sound.
    float padAmount = 0.0f, noteAmount = 0.0f, velocityAmount = 0.0f;
    if (mods.stepUsed())
    {
        if (mods.lfo.sync && sync && bpmNow > 0.0)
            stepLfo.setPhase (ppq / chop::ms::kSyncBeats[(size_t) mods.lfo.division], mods.lfo, false);
        if (mods.random.sync && sync && bpmNow > 0.0)
            stepRandom.setPhase (ppq / chop::ms::kSyncBeats[(size_t) mods.random.division], mods.random, true);
        const float vL = stepLfo.value (mods.lfo, false), vR = stepRandom.value (mods.random, true);
        padAmount = mods.lfoSteps[0] * vL + mods.randomSteps[0] * vR;
        noteAmount = mods.lfoSteps[1] * vL + mods.randomSteps[1] * vR;
        velocityAmount = mods.lfoSteps[2] * vL + mods.randomSteps[2] * vR;
        stepLfo.advance (mods.lfo.cyclesPerSecond (bpmNow) * n / sr, mods.lfo, false);
        if (! mods.lfo.used()) // the LFO moves only the row: its runner is the one to show
            lfoPhaseUI.store ((float) stepLfo.phase, std::memory_order_relaxed);
        stepRandom.advance (mods.random.cyclesPerSecond (bpmNow) * n / sr, mods.random, true);
    }

    const auto* padTableNow = c.pads;
    int padCount = 0;
    for (int p = 0; padTableNow != nullptr && p < kNumPads; ++p)
        padCount += padTableNow->pads[(size_t) p].hasCue() ? 1 : 0;

    int64_t s = (int64_t) std::ceil (b0 * spb - 1e-9);
    for (; (double) s / spb < b1 - 1e-12; ++s)
    {
        const int at = juce::jlimit (0, n - 1, (int) (((double) s / spb - b0) / beatsPerSample));
        const int stepInLoop = (int) (((s % chop::Sequence::numSteps) + chop::Sequence::numSteps) % chop::Sequence::numSteps);
        sequenceStep.store (stepInLoop);
        auto st = chop::Sequence::unpack (sequenceData[(size_t) stepInLoop].load (std::memory_order_relaxed));
        if (! st.plays() || ! stepDice.plays (st.chance))
            continue;

        int pad = st.pad, note = st.note;
        int velocity = juce::jlimit (1, 127, (int) st.velocity);

        // A step that names no pad plays its note, which is what the multisampler needs.
        if (pad >= 0 && padCount > 0 && padAmount != 0.0f)
        {
            int ordinal = 0, k = 0;
            for (int p = 0; p < kNumPads; ++p)
                if (padTableNow->pads[(size_t) p].hasCue())
                {
                    if (p == pad)
                        ordinal = k;
                    ++k;
                }
            int chosen = ordinal + (int) std::lround ((double) padAmount * padCount);
            chosen = ((chosen % padCount) + padCount) % padCount;
            for (int p = 0, seen = 0; p < kNumPads; ++p)
                if (padTableNow->pads[(size_t) p].hasCue() && seen++ == chosen)
                {
                    pad = p;
                    break;
                }
        }
        if (noteAmount != 0.0f && pad < 0) // a pad's note is its key: only a note is free to transpose
            note = juce::jlimit (0, 127, note + (int) std::lround ((double) noteAmount * 12.0));
        if (velocityAmount != 0.0f)
            velocity = juce::jlimit (1, 127, velocity + (int) std::lround ((double) velocityAmount * 64.0));

        if (pad >= 0) // a pad (a slice is a pad)
        {
            if (padTableNow == nullptr || pad >= kNumPads || ! padTableNow->pads[(size_t) pad].hasCue())
                continue; // never let an emptied pad turn into a "drop a cue here" hit
            note = padTableNow->note[(size_t) pad];
        }
        if (! juce::isPositiveAndBelow (note, 128))
            continue;

        const bool toMulti = pad < 0; // pad steps play the pad path; note steps play the mappings
        auto& buf = toMulti ? multiMidi : midi;
        for (auto& o : stepOffs)
            if (o.note == note && o.multi == toMulti)
                o = StepOff {}; // a re-trigger replaces the old note's pending release
        buf.addEvent (juce::MidiMessage::noteOn (channel, note, (juce::uint8) velocity), at);

        const int64_t len = juce::jmax<int64_t> (1, (int64_t) std::llround (st.length * st.gateFraction (gate) / spb / beatsPerSample));
        const int64_t off = (int64_t) at + len;
        if (off < n)
            buf.addEvent (juce::MidiMessage::noteOff (channel, note), (int) off);
        else
            for (auto& o : stepOffs)
                if (o.note < 0)
                {
                    o = { note, off - n, toMulti };
                    break;
                }
    }
    if (! sync)
        sequenceFreeBeat = b1;
}

juce::File FlayrChopProcessor::exportSequenceMidi (const juce::File& folder) const
{
    const auto seq = getSequence();
    const int spb = chop::patternRates()[(size_t) juce::jlimit (0, (int) chop::patternRates().size() - 1, sequenceRate.load())].stepsPerBeat;
    const float gate = sequenceGate.load();

    constexpr int ppqn = 960;
    const int stepTicks = ppqn / spb;
    double bpm = hostBpm.load();
    if (! (bpm > 0.0) || ! std::isfinite (bpm))
        bpm = getTargetBpm();
    if (! (bpm > 0.0) || ! std::isfinite (bpm))
        bpm = 120.0;

    juce::MidiMessageSequence notes;
    notes.addEvent (juce::MidiMessage::textMetaEvent (3, "ChimiChop Sequence"));
    notes.addEvent (juce::MidiMessage::tempoMetaEvent ((int) std::llround (60000000.0 / bpm)));
    notes.addEvent (juce::MidiMessage::timeSignatureMetaEvent (4, 4));
    int count = 0;
    for (int s = 0; s < chop::Sequence::numSteps; ++s)
    {
        const auto st = seq.steps[(size_t) s];
        if (! st.plays())
            continue;
        const int note = st.pad >= 0 ? getPadNote (st.pad) : st.note;
        if (! juce::isPositiveAndBelow (note, 128))
            continue;
        const int on = s * stepTicks;
        const int len = juce::jmax (1, (int) std::lround (st.length * st.gateFraction (gate) * stepTicks));
        auto noteOn = juce::MidiMessage::noteOn (1, note, (juce::uint8) juce::jlimit (1, 127, (int) st.velocity));
        noteOn.setTimeStamp (on);
        auto noteOff = juce::MidiMessage::noteOff (1, note);
        noteOff.setTimeStamp (on + len);
        notes.addEvent (noteOn);
        notes.addEvent (noteOff);
        ++count;
    }
    if (count == 0)
        return {}; // an empty row writes nothing rather than an empty file

    auto end = juce::MidiMessage::endOfTrack();
    end.setTimeStamp (chop::Sequence::numSteps * stepTicks);
    notes.addEvent (end);
    notes.sort();
    notes.updateMatchedPairs();

    juce::MidiFile file;
    file.setTicksPerQuarterNote (ppqn);
    file.addTrack (notes);

    folder.createDirectory();
    const auto target = folder.getChildFile (juce::File::createLegalFileName (
        "ChimiChop Sequence (" + juce::String (chop::patternRates()[(size_t) juce::jlimit (0, (int) chop::patternRates().size() - 1, sequenceRate.load())].name).replaceCharacter ('/', '-') + ").mid"));
    target.deleteFile();
    if (auto stream = target.createOutputStream())
        if (file.writeTo (*stream))
        {
            stream->flush();
            return target;
        }
    return {};
}

double FlayrChopProcessor::quantizeGridBeats() const
{
    const float qRaw = rawQuantize->load(); // (int) of a NaN a host set would be undefined
    const int q = std::isfinite (qRaw) ? juce::jlimit (0, kQuantize.size() - 1, (int) qRaw) : 0;
    return kQuantizeBeats[q];
}

void FlayrChopProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    buffer.clear();
    const int n = buffer.getNumSamples();
    // Mono and stereo are both offered (isBusesLayoutSupported), but a host can still hand over no
    // channels (or an empty block): render nothing rather than write through a channel that isn't there.
    if (buffer.getNumChannels() < 1 || n <= 0)
        return;
    routeMidi (midi); // from here on, `midi` is the chopper's

    double bpm = 0.0, ppq = 0.0;
    bool playing = false, hasPpq = false;
    if (auto* head = getPlayHead())
        if (const auto pos = head->getPosition())
        {
            playing = pos->getIsPlaying();
            if (const auto b = pos->getBpm())
                bpm = *b;
            if (const auto q = pos->getPpqPosition())
            {
                ppq = *q;
                hasPpq = true;
            }
        }
    // Host values can be anything (NaN, infinite, absurd): treat those as unknown.
    if (! std::isfinite (bpm) || bpm < 0.0 || bpm > 1000.0)
        bpm = 0.0;
    if (! std::isfinite (ppq))
    {
        hasPpq = false;
        ppq = 0.0;
    }
    hostBpm.store (bpm, std::memory_order_relaxed);
    hostPlaying.store (playing, std::memory_order_relaxed);
    const bool canQuantize = playing && hasPpq && bpm > 0.0;

    Context c;
    c.rendered = rendered.get();
    c.pads = padTable.get();
    c.keys = keysRendered.get();
    c.padRenders = padRendered.get();
    c.g = readGlobals();

    // Transport commands from the editor.
    if (const int cmd = transportCmd.exchange (0))
    {
        if (cmd == 1)
            sampler.startTransport (transportFrom.load(), c);
        else
            sampler.stopTransport();
    }

    // Follow MIDI: the pad the host's last note-on hits gets selected on the message thread (the
    // editor's own notes are merged in below and never move the selection). Raw bytes, so nothing is
    // copied; in keys mode notes are pitches of the selected pad, not pads.
    if (! c.g.keysMode)
    {
        int lastPad = -1;
        for (const auto meta : midi)
            if (meta.numBytes >= 3 && (meta.data[0] & 0xf0) == 0x90 && meta.data[2] > 0 && c.pads != nullptr)
                if (meta.data[1] < 128)
                    if (const int pad = c.pads->noteToPad[(size_t) meta.data[1]]; pad >= 0)
                        lastPad = pad;
        if (lastPad >= 0)
            midiHitPad.store (lastPad, std::memory_order_relaxed);
    }

    // Notes from the editor play at the start of the block.
    {
        const auto scope = uiFifo.read (uiFifo.getNumReady());
        for (int i = 0; i < scope.blockSize1; ++i)
            midi.addEvent (uiNotes[(size_t) (scope.startIndex1 + i)].second
                               ? juce::MidiMessage::noteOn (1, uiNotes[(size_t) (scope.startIndex1 + i)].first, (juce::uint8) 100)
                               : juce::MidiMessage::noteOff (1, uiNotes[(size_t) (scope.startIndex1 + i)].first),
                           0);
        for (int i = 0; i < scope.blockSize2; ++i)
            midi.addEvent (uiNotes[(size_t) (scope.startIndex2 + i)].second
                               ? juce::MidiMessage::noteOn (1, uiNotes[(size_t) (scope.startIndex2 + i)].first, (juce::uint8) 100)
                               : juce::MidiMessage::noteOff (1, uiNotes[(size_t) (scope.startIndex2 + i)].first),
                           0);
    }
    std::array<std::pair<chop::ms::Id, int>, 256> pendingAuditions {};
    int numPendingAuditions = 0;
    {
        // On a channel the host's notes rarely use, so the two don't release each other.
        // Auditions (zone set) are not notes: they are held aside and dispatched to the player
        // between its begin() and end() below.
        const auto scope = uiMultiFifo.read (uiMultiFifo.getNumReady());
        auto add = [&] (int index) {
            const auto [note, velocity, zone] = uiMultiNotes[(size_t) index];
            if (zone != 0)
            {
                if (numPendingAuditions < (int) pendingAuditions.size())
                    pendingAuditions[(size_t) numPendingAuditions++] = { zone, velocity };
            }
            else
                multiMidi.addEvent (velocity > 0 ? juce::MidiMessage::noteOn (16, note, (juce::uint8) velocity)
                                                 : juce::MidiMessage::noteOff (16, note), 0);
        };
        for (int i = 0; i < scope.blockSize1; ++i)
            add (scope.startIndex1 + i);
        for (int i = 0; i < scope.blockSize2; ++i)
            add (scope.startIndex2 + i);
    }

    const int numOut = buffer.getNumChannels();
    const auto* mainBus = getBus (false, 0);
    const bool monoOut = mainBus != nullptr ? mainBus->getNumberOfChannels() == 1 : numOut == 1;
    float* L = buffer.getWritePointer (0);
    float* R = monoOut ? monoScratch.data() : buffer.getWritePointer (juce::jmin (1, numOut - 1));

    // The extra stereo outputs the host has enabled; the rest stay null and their pads play on main.
    const int numBuses = juce::jmin (getBusCount (false), chop::kMaxOutputBuses);
    std::array<chop::Sampler::BusOut, chop::kMaxOutputBuses> busPtrs {};
    for (int b = 1; b < numBuses; ++b)
        if (const auto* bus = getBus (false, b); bus != nullptr && bus->isEnabled() && bus->getNumberOfChannels() >= 2)
        {
            const int ch = getChannelIndexInProcessBlockBuffer (false, b, 0);
            if (ch >= 0 && ch + 1 < numOut)
                busPtrs[(size_t) b] = { buffer.getWritePointer (ch), buffer.getWritePointer (ch + 1) };
        }
    // Mono hosts: render the stereo pair into channel 0 and a scratch tail, then sum. Chunked so a
    // host block larger than the prepared size can never overrun the scratch buffer.
    // The multisampler goes first in each chunk: what it plays on pads goes through their effects.
    const auto multiControls = readMultiControls(); // the one instrument's master controls, for voices of both halves
    auto chopContext = c; // for the slices it plays: always as pads, whatever the chopper's KEYS says
    chopContext.g.keysMode = false;
    struct ChopLink final : chop::ms::Chops
    {
        ChopLink (chop::Sampler& s, const Context& ctx) : sampler (s), context (ctx) {}
        int padOfNote (int note) const override { return context.pads != nullptr ? (int) context.pads->noteToPad[(size_t) note] : -1; }
        void cut() override { sampler.cutSlices(); }
        void choke (int group, uint64_t trigger) override { sampler.chokeSlices (group, trigger); }
        bool padMix (int pad, chop::ms::PadMix& m) const override
        {
            if (context.pads == nullptr || ! juce::isPositiveAndBelow (pad, kNumPads))
                return false;
            const auto& p = context.pads->pads[(size_t) pad];
            m.gain = juce::Decibels::decibelsToGain (p.gainDb);
            m.pan = p.pan;
            m.speed = std::exp2 (p.keyShift / 12.0) * p.speed(); // a sample's own pitch and speed: no stretching here
            m.filter = p.filter;
            m.mods = p.mods;
            m.ownShape = p.ownEnv;
            if (p.ownEnv)
                m.shape = p.env;
            m.choke = p.choke;
            return true;
        }
        bool play (int pad, int note, int channel, const chop::ms::SliceNote& slice) override
        {
            if (context.rendered == nullptr || context.rendered->length() == 0 || context.pads == nullptr || ! context.pads->pads[(size_t) pad].hasCue())
                return false;
            sampler.noteOn (note, 1.0f, context, channel, pad, &slice);
            return true;
        }
        bool input (int pad, float*& l, float*& r) override { return sampler.padInput (pad, l, r); }
        chop::Sampler& sampler;
        const Context& context;
    } chopLink (sampler, chopContext);
    multiPlayer.begin (multisampler.snapshots(), multiControls, &chopLink);
    for (int i = 0; i < numPendingAuditions; ++i)
    {
        const auto [zone, velocity] = pendingAuditions[(size_t) i];
        if (velocity > 0)
            multiPlayer.noteOnZone (zone, velocity);
        else
            multiPlayer.stopAudition(); // stops even with the chopper selected, so no preview can hang
    }
    sampler.setVoiceControls (multiControls.gain, std::exp2 (multiControls.pitch / 12.0), multiControls.shape,
                              multiControls.select, multiControls.live, multiControls.bendRange);

    // The instrument's LFO and random move what it does every few dozen samples.
    const auto globalMods = readGlobalMods();
    const bool modulating = globalMods.used();
    const double modBpm = bpm > 0.0 ? bpm : 120.0;
    const float basePan = juce::jlimit (-1.0f, 1.0f, (std::isfinite (rawPan->load()) ? rawPan->load() : 0.0f) / 100.0f);
    const bool perNote = rawPerNote->load() >= 0.5f && globalMods.random.used(); // each note its own random value
    sampler.setModulation (0.0f, basePan, modBpm, perNote ? &globalMods.random : nullptr);
    chop::ms::ShapeSpread spread;
    for (size_t i = 0; i < kSpreadParams.size(); ++i)
        if (const float v = rawSpread[i]->load(); std::isfinite (v))
            spread.amount[(size_t) kSpreadParams[i].index] = juce::jlimit (0.0f, 1.0f, v / 100.0f);
    sampler.setSpread (spread);
    if (! modulating)
    {
        lfoPhaseUI.store (-1.0f, std::memory_order_relaxed);
        auto ctl = multiControls;
        ctl.bpm = modBpm;
        ctl.pan = basePan;
        ctl.spread = spread;
        multiPlayer.setControls (ctl);
    }
    auto modulate = [&] (int at, int len) {
        chop::ms::ModOut out;
        const double rate = getSampleRate() > 0.0 ? getSampleRate() : 48000.0;
        for (int o = 0; o < 2; ++o)
        {
            const auto& osc = o == 0 ? globalMods.lfo : globalMods.random;
            auto& runner = o == 0 ? globalLfo : globalRandom;
            if (! osc.used())
            {
                const auto& steps = globalMods.lfoSteps;
                if (o == 0 && std::all_of (steps.begin(), steps.end(), [] (float a) { return a == 0.0f; }))
                    lfoPhaseUI.store (-1.0f, std::memory_order_relaxed); // the row's runner shows it otherwise
                continue;
            }
            const bool random = o == 1;
            if (osc.sync && playing && hasPpq && bpm > 0.0) // on the host's beat
                runner.setPhase ((ppq + at * bpm / 60.0 / rate) / chop::ms::kSyncBeats[(size_t) osc.division], osc, random);
            // Per note, each voice has its own value for what moves a voice; the rest moves here.
            out.add (osc, runner.value (osc, random), chop::ms::numModTargets, random && perNote ? chop::ms::numPadModTargets : 0);
            runner.advance (osc.cyclesPerSecond (modBpm) * len / rate, osc, random);
            if (o == 0)
                lfoPhaseUI.store ((float) runner.phase, std::memory_order_relaxed);
        }
        auto ctl = multiControls;
        ctl.gain *= out.gain;
        ctl.pitch += out.pitchSemis;
        ctl.play = juce::jlimit (0.0f, 1.0f, ctl.play + out.play);
        ctl.select = juce::jlimit (0.0f, 1.0f, ctl.select + out.select);
        ctl.glideMs = juce::jlimit (0.0f, 2000.0f, ctl.glideMs + out.glideMs);
        ctl.cutoffSemis = out.cutoffSemis;
        ctl.pan = juce::jlimit (-1.0f, 1.0f, basePan + out.pan);
        ctl.bpm = modBpm;
        ctl.randomPerNote = perNote;
        ctl.noteRandom = globalMods.random;
        ctl.spread = spread;
        multiPlayer.setControls (ctl);
        sampler.setVoiceControls (multiControls.gain * out.gain, std::exp2 ((multiControls.pitch + out.pitchSemis) / 12.0),
                                  multiControls.shape, ctl.select, multiControls.live, multiControls.bendRange);
        sampler.setModulation (out.cutoffSemis, ctl.pan, modBpm, perNote ? &globalMods.random : nullptr);
    };

    auto renderPiece = [&] (int from, int to) {
        while (to > from)
        {
            int chunk = monoOut ? juce::jmin (to - from, (int) monoScratch.size()) : to - from;
            const bool multiSounds = ! multiPlayer.idle();
            auto& ml = multiScratch[0];
            auto& mr = multiScratch[1];
            if (multiSounds)
            {
                chunk = juce::jmin (chunk, (int) ml.size());
                std::fill_n (ml.data(), chunk, 0.0f);
                std::fill_n (mr.data(), chunk, 0.0f);
                multiPlayer.render (ml.data(), mr.data(), chunk);
            }
            else
                multiPlayer.skip (chunk);
            auto buses = busPtrs;
            for (auto& b : buses)
                if (b.l != nullptr)
                {
                    b.l += from;
                    b.r += from;
                }
            buses[0] = { L + from, monoOut ? monoScratch.data() : R + from };
            sampler.renderBuses (buses.data(), juce::jmax (1, numBuses), chunk, c);
            if (monoOut)
                for (int i = 0; i < chunk; ++i)
                    L[from + i] = 0.5f * (L[from + i] + monoScratch[(size_t) i]);
            // The rest is added after the chopper's filter, OTT and volume, which are not for it.
            if (multiSounds)
                for (int i = 0; i < chunk; ++i)
                    if (monoOut)
                        L[from + i] += 0.5f * (ml[(size_t) i] + mr[(size_t) i]);
                    else
                    {
                        L[from + i] += ml[(size_t) i];
                        R[from + i] += mr[(size_t) i];
                    }
            from += chunk;
        }
    };
    auto renderTo = [&] (int from, int to) {
        if (! modulating)
            return renderPiece (from, to);
        while (to > from)
        {
            const int piece = juce::jmin (to, from + 64);
            modulate (from, piece - from);
            renderPiece (from, piece);
            from = piece;
        }
    };

    // The running row adds its own notes to the host's MIDI, so everything downstream (pad
    // lookup, quantize, voices) treats them like played notes.
    generateSequence (midi, n, bpm, ppq, playing && hasPpq && bpm > 0.0, c, globalMods);

    // Events in time order: pending quantized hits and incoming MIDI.
    int cursor = 0;
    auto firePendingUntil = [&] (int until) {
        for (;;)
        {
            int best = -1;
            for (int i = 0; i < (int) pending.size(); ++i)
                if (pending[(size_t) i].note >= 0 && pending[(size_t) i].samplesLeft < until
                    && (best < 0 || pending[(size_t) i].samplesLeft < pending[(size_t) best].samplesLeft))
                    best = i;
            if (best < 0)
                return;
            auto& p = pending[(size_t) best];
            const int at = (int) juce::jlimit<int64_t> (cursor, until, p.samplesLeft);
            renderTo (cursor, at);
            cursor = at;
            sampler.noteOn (p.note, p.velocity, c, p.channel, p.pad);
            if (p.releaseAfter)
                sampler.noteOff (p.note, p.channel);
            p = Pending {};
        }
    };

    auto startNote = [&] (int note, int channel, float velocity, int at, int pad = -1) {
        const double grid = quantizeGridBeats();
        int64_t delay = 0;
        if (grid > 0.0 && canQuantize)
        {
            const double beatsPerSample = bpm / 60.0 / getSampleRate();
            const double now = ppq + at * beatsPerSample;
            const double prev = std::floor (now / grid + 1e-9) * grid;
            const double late = (now - prev) / beatsPerSample;
            // Hits up to 30 ms late snap back to "now" rather than waiting a whole step.
            if (late > 0.03 * getSampleRate())
                delay = (int64_t) std::llround ((prev + grid - now) / beatsPerSample);
        }
        if (delay <= 0)
            sampler.noteOn (note, velocity, c, channel, pad);
        else
            for (auto& p : pending)
                if (p.note < 0)
                {
                    p = { note, velocity, at + delay, false, channel, pad };
                    break;
                }
    };
    auto stopNote = [&] (int note, int channel) {
        bool waiting = false;
        for (auto& p : pending)
            if (p.note == note && p.channel == channel)
            {
                p.releaseAfter = true;
                waiting = true;
            }
        if (! waiting)
            sampler.noteOff (note, channel);
    };

    {
        const auto scope = uiPadFifo.read (uiPadFifo.getNumReady());
        auto auditionPad = [&] (int index) {
            const auto [pad, on] = uiPadHits[(size_t) index];
            // Auditions have stable note/release identities outside the host MIDI channel range.
            const int channel = 17 + pad;
            if (on)
                startNote (kKeysRootNote, channel, 100.0f / 127.0f, 0, pad);
            else
                stopNote (kKeysRootNote, channel);
        };
        for (int i = 0; i < scope.blockSize1; ++i)
            auditionPad (scope.startIndex1 + i);
        for (int i = 0; i < scope.blockSize2; ++i)
            auditionPad (scope.startIndex2 + i);
    }

    // The mappings' events, merged in by time with the pads'.
    const auto& multiEvents = multiMidi;
    auto nextMulti = multiEvents.begin();
    auto playMultiUntil = [&] (int until) {
        for (; nextMulti != multiEvents.end(); ++nextMulti)
        {
            const auto meta = *nextMulti;
            const int at = juce::jlimit (0, n, meta.samplePosition);
            if (at > until)
                return;
            firePendingUntil (at);
            renderTo (cursor, at);
            cursor = at;
            playMultiEvent (meta);
        }
    };

    for (const auto meta : midi)
    {
        const int at = juce::jlimit (0, n, meta.samplePosition);
        playMultiUntil (at);
        firePendingUntil (at);
        renderTo (cursor, at);
        cursor = at;
        const auto msg = meta.getMessage();

        // A host can hand over raw bytes, so a note number can be up to 255; ignore anything the
        // held[] table cannot index.
        if ((msg.isNoteOn() || msg.isNoteOff()) && ! juce::isPositiveAndBelow (msg.getNoteNumber(), (int) held.size()))
            continue;

        if (msg.isNoteOn())
        {
            const int note = msg.getNoteNumber();
            held[(size_t) note] = true;
            // MIDI learn: the next note-on maps to the pad that asked for it.
            if (learnPad.load (std::memory_order_relaxed) >= 0)
                learnedNote.store (note, std::memory_order_relaxed);

            // An empty pad drops a cue at the playhead instead of playing (pads mode only).
            const int padHit = c.pads != nullptr && note >= 0 && note < 128 ? (int) c.pads->noteToPad[(size_t) note] : -1;
            if (! c.g.keysMode && c.pads != nullptr && padHit >= 0 && padHit < kNumPads && ! c.pads->pads[(size_t) padHit].hasCue())
            {
                const float cueAt = sampler.isPreviewing() ? (float) sampler.previewSourceSec() : (float) idlePlayhead.load();
                const auto scope = cueFifo.write (1);
                if (scope.blockSize1 > 0)
                    cueHits[(size_t) scope.startIndex1] = { padHit, cueAt };
                else if (scope.blockSize2 > 0)
                    cueHits[(size_t) scope.startIndex2] = { padHit, cueAt };
                continue;
            }
            const int channel = juce::jlimit (1, 16, msg.getChannel());
            startNote (note, channel, msg.getFloatVelocity(), at);
        }
        else if (msg.isNoteOff())
        {
            const int note = msg.getNoteNumber();
            const int channel = juce::jlimit (1, 16, msg.getChannel());
            held[(size_t) note] = false;
            stopNote (note, channel);
        }
        else if (msg.isControllerOfType (64))
        {
            // Sustain: note-offs are held until the pedal comes up (>= 64 is down, per the MIDI spec).
            sampler.setSustain (msg.getControllerValue() >= 64);
        }
        else if (msg.isAllNotesOff() || msg.isAllSoundOff())
        {
            sampler.allNotesOff (msg.getChannel());
            for (auto& p : pending)
                if (p.channel == msg.getChannel())
                    p = Pending {};
        }
    }
    playMultiUntil (n);
    firePendingUntil (n);
    renderTo (cursor, n);
    multiPlayer.end (multisampler.snapshots());

    // Last line of defence for the host: never hand it NaN, inf or a blast. Anything non-finite is
    // silenced and the filter state (where it would otherwise stick) starts over.
    bool nonFinite = false;
    for (int ch = 0; ch < numOut; ++ch)
    {
        float* x = buffer.getWritePointer (ch);
        for (int i = 0; i < n; ++i)
        {
            if (! std::isfinite (x[i]))
            {
                x[i] = 0.0f;
                nonFinite = true;
            }
            x[i] = juce::jlimit (-4.0f, 4.0f, x[i]);
        }
    }
    if (nonFinite)
        sampler.resetFilter();

    // The playhead rides along with the pad that's playing, and stays where it stopped.
    if (! sampler.isPreviewing())
        if (const int fv = sampler.followVoice.load (std::memory_order_relaxed); fv >= 0)
            if (sampler.views[(size_t) fv].pad.load (std::memory_order_relaxed) >= 0)
                idlePlayhead.store ((double) sampler.views[(size_t) fv].sourceSec.load (std::memory_order_relaxed), std::memory_order_relaxed);

    // What the host should render past a note-off: the longest ringing one-shot plus its release.
    tailEstimate.store (juce::jmax (sampler.tailSeconds(), multiPlayer.tailSeconds()), std::memory_order_relaxed);

    // Hits still waiting move one block closer.
    for (auto& p : pending)
        if (p.note >= 0)
            p.samplesLeft -= n;

    // Tell the publishers what is still being read.
    const uint64_t renderedOldest = std::min (c.rendered != nullptr ? c.rendered->gen : UINT64_MAX, sampler.oldestRenderedInUse());
    rendered.setOldestInUse (renderedOldest == UINT64_MAX ? 0 : renderedOldest);
    const uint64_t keysOldest = std::min (c.keys != nullptr ? c.keys->gen : UINT64_MAX, sampler.oldestKeysInUse());
    keysRendered.setOldestInUse (keysOldest == UINT64_MAX ? 0 : keysOldest);
    padTable.setOldestInUse (c.pads != nullptr ? c.pads->gen : 0);
    const uint64_t padsOldest = std::min (c.padRenders != nullptr ? c.padRenders->gen : UINT64_MAX, sampler.oldestPadRendersInUse());
    padRendered.setOldestInUse (padsOldest == UINT64_MAX ? 0 : padsOldest);

    midi.clear();
    multiMidi.clear();
    multiMidi.swapWith (midi); // each gets its own memory back
}

// Sends the host's notes to both halves of the one instrument: the pads and the key mappings
// alike, so a sample assigned either way is heard from the keyboard. The one case kept single
// is a chop zone: it delegates to its pad (with the pad's own processing), so a note it covers
// is taken out of the pads' copy instead of playing the slice twice. Both buffers are members
// whose capacity is kept between blocks, so steady state allocates nothing here.
void FlayrChopProcessor::routeMidi (juce::MidiBuffer& midi)
{
    multiMidi.clear();
    const auto* snapshot = multisampler.snapshots().begin(); // pinned until end() below
    if (snapshot == nullptr || snapshot->zones.empty())
    {
        multisampler.snapshots().end();
        return; // no mappings: the host buffer stays the pads' alone
    }

    std::array<const chop::ms::PlayZone*, chop::ms::kMaxZones> chopZones {};
    int numChopZones = 0;
    for (const auto& z : snapshot->zones)
        if (z.chop >= 0 && z.audible && numChopZones < (int) chopZones.size())
            chopZones[(size_t) numChopZones++] = &z;

    struct Suppressed { int note, channel; };
    std::array<Suppressed, 128> suppressed {};
    int numSuppressed = 0;

    routeScratch.clear();
    for (const auto meta : midi)
    {
        multiMidi.addEvent (meta.data, meta.numBytes, meta.samplePosition);
        bool suppress = false;
        if (meta.numBytes >= 3 && (meta.data[0] & 0xf0) == 0x90 && meta.data[2] > 0 && meta.data[1] < 128)
        {
            const int note = meta.data[1], velocity = meta.data[2];
            for (int i = 0; i < numChopZones; ++i)
            {
                const auto& z = *chopZones[(size_t) i];
                if (note >= z.key.lo && note <= z.key.hi && velocity >= z.velocity.lo && velocity <= z.velocity.hi)
                {
                    suppress = true;
                    break;
                }
            }
            if (suppress && numSuppressed < (int) suppressed.size())
                suppressed[(size_t) numSuppressed++] = { note, (meta.data[0] & 0x0f) + 1 };
        }
        else if (meta.numBytes >= 3 && ((meta.data[0] & 0xf0) == 0x80 || ((meta.data[0] & 0xf0) == 0x90 && meta.data[2] == 0)))
        {
            const int note = meta.data[1], channel = (meta.data[0] & 0x0f) + 1;
            for (int i = 0; i < numSuppressed; ++i)
                if (suppressed[(size_t) i].note == note && suppressed[(size_t) i].channel == channel)
                {
                    suppress = true;
                    break;
                }
        }
        if (! suppress)
            routeScratch.addEvent (meta.data, meta.numBytes, meta.samplePosition);
    }
    midi.clear();
    midi.swapWith (routeScratch);
    routeScratch.clear();
    multisampler.snapshots().end();
}

chop::ms::Mods FlayrChopProcessor::readGlobalMods() const
{
    chop::ms::Mods m;
    auto value = [] (const std::atomic<float>* a, float lo, float hi, float fallback) {
        const float v = a != nullptr ? a->load (std::memory_order_relaxed) : fallback;
        return std::isfinite (v) ? juce::jlimit (lo, hi, v) : fallback;
    };
    for (size_t o = 0; o < 2; ++o)
    {
        auto& osc = o == 0 ? m.lfo : m.random;
        const auto& r = rawMods[o];
        osc.wave = o == 0 ? (int) value (r.wave, 0.0f, (float) chop::ms::numWaves - 1.0f, 0.0f) : 0;
        osc.rateHz = value (r.rate, 0.01f, 40.0f, 2.0f);
        osc.sync = value (r.sync, 0.0f, 1.0f, 0.0f) >= 0.5f;
        osc.division = (int) value (r.division, 0.0f, (float) chop::ms::kSyncBeats.size() - 1.0f, 4.0f);
        osc.smooth = o == 1 ? value (r.smooth, 0.0f, 100.0f, 0.0f) / 100.0f : 0.0f;
        for (size_t t = 0; t < osc.to.size(); ++t)
            osc.to[t] = value (r.to[t], -100.0f, 100.0f, 0.0f) / 100.0f;
        auto& steps = o == 0 ? m.lfoSteps : m.randomSteps;
        for (size_t t = 0; t < steps.size(); ++t)
            steps[t] = value (r.steps[t], -100.0f, 100.0f, 0.0f) / 100.0f;
    }
    return m;
}

chop::ms::Controls FlayrChopProcessor::readMultiControls() const
{
    auto value = [] (const std::atomic<float>* raw, float lo, float hi, float fallback) {
        const float v = raw->load (std::memory_order_relaxed);
        return std::isfinite (v) ? juce::jlimit (lo, hi, v) : fallback;
    };
    chop::ms::Controls c;
    c.gain = juce::Decibels::decibelsToGain (value (rawMultiGain, -48.0f, 12.0f, 0.0f), -47.9f);
    c.select = value (rawMultiSelect, 0.0f, 100.0f, 0.0f) / 100.0f;
    c.play = value (rawMultiPlay, 0.0f, 100.0f, 0.0f) / 100.0f;
    c.velocity = value (rawMultiVelocity, 0.0f, 100.0f, 50.0f) / 100.0f;
    c.mono = value (rawMultiMono, 0.0f, 1.0f, 0.0f) >= 0.5f;
    c.glideMs = value (rawMultiGlide, 0.0f, 2000.0f, 0.0f);
    c.bendRange = value (rawMultiBend, 0.0f, 24.0f, 2.0f);
    c.live = value (rawMultiLive, 0.0f, 1.0f, 0.0f) >= 0.5f;
    c.pitch = value (rawMultiPitch, -24.0f, 24.0f, 0.0f);
    auto& s = c.shape;
    size_t next = 0; // in the order of kMultiShapeIds
    auto shape = [&] (float lo, float hi, float fallback) { return value (rawMultiShape[next++], lo, hi, fallback); };
    auto percent = [&] (float fallback) { return shape (0.0f, 100.0f, fallback) / 100.0f; };
    s.amp.attackMs = value (rawMultiAttack, 1.0f, 2000.0f, 1.0f);
    s.amp.releaseMs = value (rawMultiRelease, 1.0f, 4000.0f, 50.0f);
    s.amp.decayMs = shape (0.0f, 4000.0f, 300.0f);
    s.amp.sustain = percent (100.0f);
    s.cutoff = shape (20.0f, 20000.0f, 20000.0f);
    s.resonance = percent (0.0f);
    s.highPass = shape (0.0f, 1.0f, 0.0f) >= 0.5f;
    s.filterSemis = shape (-96.0f, 96.0f, 0.0f);
    s.filter.attackMs = shape (0.0f, 4000.0f, 0.0f);
    s.filter.decayMs = shape (0.0f, 4000.0f, 300.0f);
    s.filter.sustain = percent (0.0f);
    s.filter.releaseMs = shape (0.0f, 4000.0f, 50.0f);
    s.pitchSemis = shape (-48.0f, 48.0f, 0.0f);
    s.pitch.attackMs = shape (0.0f, 4000.0f, 0.0f);
    s.pitch.decayMs = shape (0.0f, 4000.0f, 100.0f);
    s.pitch.sustain = percent (0.0f);
    s.pitch.releaseMs = shape (0.0f, 4000.0f, 50.0f);
    return c;
}

void FlayrChopProcessor::playMultiEvent (const juce::MidiMessageMetadata& meta)
{
    if (meta.numBytes < 2 || meta.data[0] < 0x80 || meta.data[0] >= 0xf0)
        return;
    const int kind = meta.data[0] & 0xf0, channel = (meta.data[0] & 0x0f) + 1, a = meta.data[1], b = meta.numBytes > 2 ? meta.data[2] : 0;
    const bool pedal = kind == 0xb0 && a == 64;
    const auto bend = [&] (float value) {
        multiPlayer.setBend (channel, value);
        sampler.setBend (channel, value);
    };
    if (kind == 0xe0)
    {
        const int at = (a | b << 7) - 8192;
        return bend ((float) at / (at < 0 ? 8192.0f : 8191.0f));
    }
    if (pedal)
        multiPlayer.setPedal (channel, b >= 64);
    else if (kind == 0x90 || kind == 0x80)
    {
        if (kind == 0x90 && b > 0)
            multiPlayer.noteOn (channel, a, b);
        else
        {
            multiPlayer.noteOff (channel, a);
            sampler.noteOff (a, channel); // slices are the chopper's voices
        }
        if (a < 128)
            multiKeysDown[(size_t) a].store (kind == 0x90 && b > 0, std::memory_order_relaxed);
    }
    else if (kind == 0xb0 && a == 120)
    {
        multiPlayer.allSoundOff (channel);
        sampler.allNotesOff (channel);
        for (auto& key : multiKeysDown)
            key.store (false, std::memory_order_relaxed);
    }
    else if (kind == 0xb0 && a == 121) // reset all controllers: the pedal and the pitch wheel are two
    {
        multiPlayer.setPedal (channel, false);
        bend (0.0f);
    }
    else if (kind == 0xb0 && a == 123)
    {
        multiPlayer.allNotesOff (channel);
        sampler.allNotesOff (channel);
        for (auto& key : multiKeysDown)
            key.store (false, std::memory_order_relaxed);
    }
}

//==============================================================================
void FlayrChopProcessor::triggerFromUI (int note, bool on)
{
    const auto scope = uiFifo.write (1);
    if (scope.blockSize1 > 0)
        uiNotes[(size_t) scope.startIndex1] = { note, on };
    else if (scope.blockSize2 > 0)
        uiNotes[(size_t) scope.startIndex2] = { note, on };
}

void FlayrChopProcessor::triggerMultiFromUI (int note, int velocity)
{
    if (! juce::isPositiveAndBelow (note, 128))
        return;
    const auto scope = uiMultiFifo.write (1);
    if (scope.blockSize1 + scope.blockSize2 > 0)
        uiMultiNotes[(size_t) (scope.blockSize1 > 0 ? scope.startIndex1 : scope.startIndex2)] = { note, juce::jlimit (0, 127, velocity), 0 };
}

void FlayrChopProcessor::triggerMultiAudition (chop::ms::Id zone, int velocity)
{
    if (zone == 0)
        return;
    const auto scope = uiMultiFifo.write (1);
    if (scope.blockSize1 + scope.blockSize2 > 0)
        uiMultiNotes[(size_t) (scope.blockSize1 > 0 ? scope.startIndex1 : scope.startIndex2)] = { 0, juce::jlimit (0, 127, velocity), zone };
}

bool FlayrChopProcessor::padPlaysMulti (int pad) const
{
    if (! juce::isPositiveAndBelow (pad, kNumPads))
        return false;
    const int note = getPadNote (pad);
    for (const auto& z : multisampler.getModel().zones)
        if (z.pad == pad || (z.pad < 0 && note >= z.key.lo && note <= z.key.hi))
            return true;
    return false;
}

void FlayrChopProcessor::triggerPadFromUI (int pad, bool on)
{
    if (! juce::isPositiveAndBelow (pad, kNumPads))
        return;
    const auto scope = uiPadFifo.write (1);
    if (scope.blockSize1 > 0)
        uiPadHits[(size_t) scope.startIndex1] = { pad, on };
    else if (scope.blockSize2 > 0)
        uiPadHits[(size_t) scope.startIndex2] = { pad, on };
}

void FlayrChopProcessor::publishPads()
{
    // An empty pad belongs to no track; a new slice to the track on screen.
    for (auto& p : pads)
        p.track = ! p.hasCue() ? -1 : p.track < 0 ? activeTrack : p.track;
    auto t = std::make_unique<PadTable>();
    t->pads = pads;
    t->activeTrack = activeTrack;
    t->activeSource = source != nullptr ? source->id : 0;
    t->renderKey = publishedKeys = renderKeys();
    publishedSource = t->activeSource;
    t->note = padNote;
    t->hasNoteMap = true;
    for (int i = 0; i < kNumPads; ++i)
        if (juce::isPositiveAndBelow (padNote[(size_t) i], 128))
            t->noteToPad[(size_t) padNote[(size_t) i]] = (int8_t) i;
    resolveEnds (*t, [this] (int track) { return trackLength (track); });
    padTable.publish (std::move (t));
    keysPadAudio = selectedPad;
    sendChangeMessage();
}

static float keyShiftOf (const juce::AudioProcessorValueTreeState&);

//==============================================================================
// Tracks.
FlayrChopProcessor::Track FlayrChopProcessor::parkActive()
{
    Track t;
    t.id = activeTrack;
    t.sample = std::move (sample);
    t.source = std::move (source);
    t.stemNames = stemNames;
    t.bpm = sampleBpm;
    t.firstBeat = sampleFirstBeat;
    t.sourceRate = sourceRate;
    t.key = sampleKey;
    t.minor = sampleMinor;
    t.bpmFromUser = bpmFromUser;
    t.keyFromUser = keyFromUser;
    t.refinedFromStems = refinedFromStems;
    t.original = sampleOriginal;
    t.library = sampleLibrary;
    t.missing = missingFile;
    sample = nullptr;
    source = nullptr;
    stemNames.clear();
    numStemsAudio = 0;
    sampleOriginal = sampleLibrary = missingFile = juce::File();
    return t;
}

void FlayrChopProcessor::unpark (Track&& t)
{
    activeTrack = t.id;
    sample = std::move (t.sample);
    source = std::move (t.source);
    stemNames = t.stemNames;
    numStemsAudio = stemNames.size();
    sampleBpm = t.bpm;
    sampleFirstBeat = t.firstBeat;
    sourceRate = t.sourceRate;
    sampleKey = t.key;
    sampleMinor = t.minor;
    bpmFromUser = t.bpmFromUser;
    keyFromUser = t.keyFromUser;
    refinedFromStems = t.refinedFromStems;
    sampleOriginal = t.original;
    sampleLibrary = t.library;
    missingFile = t.missing;
}

const FlayrChopProcessor::Track* FlayrChopProcessor::findParked (int id) const
{
    for (const auto& t : parked)
        if (t.id == id)
            return &t;
    return nullptr;
}

double FlayrChopProcessor::trackLength (int id) const
{
    if (id == activeTrack)
        return sample != nullptr ? sample->lengthSec() : 1.0e9;
    const auto* t = findParked (id);
    return t != nullptr && t->sample != nullptr ? t->sample->lengthSec() : 1.0e9; // not loaded yet: keep its times
}

const LoadedSample* FlayrChopProcessor::getTrackSample (int id) const
{
    if (id == activeTrack)
        return sample.get();
    const auto* t = findParked (id);
    return t != nullptr ? t->sample.get() : nullptr;
}

const LoadedSample* FlayrChopProcessor::getPadSample (int pad) const
{
    if (! juce::isPositiveAndBelow (pad, kNumPads) || ! pads[(size_t) pad].hasCue())
        return sample.get();
    return getTrackSample (pads[(size_t) pad].track);
}

bool FlayrChopProcessor::padOnScreen (int pad) const
{
    return juce::isPositiveAndBelow (pad, kNumPads) && (! pads[(size_t) pad].hasCue() || pads[(size_t) pad].track == activeTrack || pads[(size_t) pad].track < 0);
}

// What a pad of this track renders from, at this tempo and key: its render matches while this does.
uint64_t FlayrChopProcessor::renderKeyOf (const Track& t) const
{
    if (t.source == nullptr)
        return 0;
    uint64_t h = 1469598103934665603ull;
    const auto mix = [&h] (uint64_t v) { h = (h ^ v) * 1099511628211ull; };
    const auto bits = [] (double d) { uint64_t u; std::memcpy (&u, &d, sizeof u); return u; };
    mix (t.source->id);
    mix (bits (std::round (speedFor (t.bpm) * 1.0e6)));
    mix (bits (std::round (keyShiftOf (apvts) * 1.0e4)));
    mix (apvts.getRawParameterValue ("stretch")->load() > 0.5f ? 1 : 2);
    mix (apvts.getRawParameterValue ("formant")->load() > 0.5f ? 3 : 4);
    for (const float g : readGlobals().stemGain)
        mix (bits (std::round ((double) g * 1.0e4)));
    return h == 0 ? 1 : h;
}

std::array<uint64_t, kNumPads> FlayrChopProcessor::renderKeys() const
{
    std::array<uint64_t, kNumPads> keys {};
    // The track on screen's own key too: just after a switch its pads play from these until the main render lands.
    Track shown;
    shown.source = source;
    shown.bpm = sampleBpm;
    const auto shownKey = renderKeyOf (shown);
    for (int i = 0; i < kNumPads; ++i)
        if (const auto& p = pads[(size_t) i]; p.hasCue())
        {
            if (p.track == activeTrack || p.track < 0)
                keys[(size_t) i] = shownKey;
            else if (const auto* t = findParked (p.track))
                keys[(size_t) i] = renderKeyOf (*t);
        }
    return keys;
}

std::vector<FlayrChopProcessor::TrackInfo> FlayrChopProcessor::getTracks() const
{
    std::vector<TrackInfo> out;
    const auto nameOf = [] (const std::shared_ptr<LoadedSample>& s, const juce::File& original, const juce::File& missing) {
        return (s != nullptr ? original : missing).getFileNameWithoutExtension();
    };
    if (sample != nullptr || missingFile != juce::File())
        out.push_back ({ activeTrack, sample != nullptr ? nameOf (sample, sampleOriginal, missingFile) : missingFile.getFileNameWithoutExtension(), true,
                         sample == nullptr && missingFile != juce::File(), sample == nullptr && missingFile == juce::File() });
    for (const auto& t : parked)
        out.push_back ({ t.id, nameOf (t.sample, t.original, t.missing), false, t.sample == nullptr, false });
    for (const auto& t : pendingTracks)
        out.push_back ({ (int) t.getProperty ("id"), juce::File (t.getProperty ("path").toString()).getFileNameWithoutExtension(), false, false, true });
    std::sort (out.begin(), out.end(), [] (const TrackInfo& a, const TrackInfo& b) { return a.id < b.id; });
    return out;
}

bool FlayrChopProcessor::showTrack (int id)
{
    if (id == activeTrack)
        return true;
    const auto it = std::find_if (parked.begin(), parked.end(), [id] (const Track& t) { return t.id == id; });
    if (it == parked.end() || busy != Busy::None || pendingPadState != nullptr)
        return false;
    auto next = std::move (*it);
    parked.erase (it);
    if (auto shown = parkActive(); shown.sample != nullptr || shown.missing != juce::File())
        parked.push_back (std::move (shown));
    unpark (std::move (next));
    bool hasSlices = false;
    for (const auto& p : pads)
        hasSlices = hasSlices || (p.hasCue() && p.track == activeTrack);
    if (! hasSlices && sample != nullptr)
    {
        publishPads(); // its pads' track first: the new chops are the one on screen's
        chopOntoEmptyBank();
    }
    else if (selection.count() <= 1 && (! pads[(size_t) selectedPad].hasCue() || pads[(size_t) selectedPad].track != activeTrack))
        for (int i = 0; i < kNumPads; ++i) // its first slice selected, and its bank shown
            if (pads[(size_t) i].hasCue() && pads[(size_t) i].track == activeTrack)
            {
                selectedPad = i;
                bank = i / kPadsPerBank;
                selection.reset();
                selection.set ((size_t) i);
                break;
            }
    stop();
    setPlayhead (0.0);
    padClipboard.clear();
    status = {};
    if (source != nullptr)
        renderer.request (currentRenderSettings());
    publishPads();
    return true;
}

void FlayrChopProcessor::removeTrack (int id)
{
    if (busy != Busy::None || pendingPadState != nullptr)
        return;
    if (id != activeTrack && findParked (id) == nullptr)
        return;
    juce::String name;
    for (const auto& t : getTracks())
        if (t.id == id)
            name = t.name;
    // One undo step: the track (kept in memory, audio and all) and its pads come back together.
    lastEditName.clear(); // never joins the step before
    beginEdit ("Close " + name);
    undoStack.back().reopenTrack = id;
    lastEditName.clear();
    closeTrackNow (id);
    pruneClosedTracks();
    setStatus ("Closed " + name + ". Undo brings it back");
}

void FlayrChopProcessor::closeTrackNow (int id)
{
    for (auto& p : pads)
        if (p.hasCue() && p.track == id)
            p = Pad {};
    ClosedTrack closed;
    if (id == activeTrack)
    {
        closed.wasActive = true;
        closed.track = parkActive();
        if (! parked.empty())
        {
            auto next = std::move (parked.front());
            parked.erase (parked.begin());
            unpark (std::move (next));
        }
        stop();
        setPlayhead (0.0);
        if (source != nullptr)
            renderer.request (currentRenderSettings());
    }
    else
    {
        const auto it = std::find_if (parked.begin(), parked.end(), [id] (const Track& t) { return t.id == id; });
        if (it == parked.end())
            return;
        closed.track = std::move (*it);
        parked.erase (it);
    }
    closedTracks[id] = std::move (closed);
    publishPads();
}

void FlayrChopProcessor::reopenTrack (int id)
{
    const auto it = closedTracks.find (id);
    if (it == closedTracks.end())
        return;
    auto closed = std::move (it->second);
    closedTracks.erase (it);
    if (closed.wasActive) // back on screen, where it was
    {
        if (auto shown = parkActive(); shown.sample != nullptr || shown.missing != juce::File())
            parked.push_back (std::move (shown));
        unpark (std::move (closed.track));
        stop();
        setPlayhead (0.0);
        if (source != nullptr)
            renderer.request (currentRenderSettings());
    }
    else
        parked.push_back (std::move (closed.track));
}

void FlayrChopProcessor::pruneClosedTracks()
{
    std::set<int> wanted;
    for (const auto* stack : { &undoStack, &redoStack })
        for (const auto& e : *stack)
        {
            wanted.insert (e.reopenTrack);
            wanted.insert (e.closeTrack);
        }
    for (auto it = closedTracks.begin(); it != closedTracks.end();)
        it = wanted.count (it->first) > 0 ? std::next (it) : closedTracks.erase (it);
}

juce::ValueTree FlayrChopProcessor::trackState (const Track& t) const
{
    juce::ValueTree s ("Track");
    s.setProperty ("id", t.id, nullptr);
    s.setProperty ("path", (t.sample != nullptr ? t.original : t.missing).getFullPathName(), nullptr);
    if (t.sample != nullptr && t.library != juce::File())
        s.setProperty ("libraryPath", t.library.getFullPathName(), nullptr);
    s.setProperty ("bpm", t.bpm, nullptr);
    s.setProperty ("firstBeat", t.firstBeat, nullptr);
    s.setProperty ("key", t.key, nullptr);
    s.setProperty ("minor", t.minor, nullptr);
    s.setProperty ("bpmFromUser", t.bpmFromUser, nullptr);
    s.setProperty ("keyFromUser", t.keyFromUser, nullptr);
    return s;
}

// A project or a kit: its track on screen keeps the id it had, the others load after it.
void FlayrChopProcessor::restoreTracks (const juce::ValueTree& s)
{
    parked.clear();
    pendingTracks.clear();
    activeTrack = juce::jlimit (0, 1 << 20, (int) s.getProperty ("track", 0));
    nextTrackId = activeTrack + 1;
    std::set<int> ids { activeTrack };
    for (const auto& t : s)
        if (t.hasType ("Track"))
        {
            const int id = juce::jlimit (0, 1 << 20, (int) t.getProperty ("id", -1));
            if (! ids.insert (id).second || t.getProperty ("path").toString().isEmpty())
                continue;
            auto copy = t.createCopy();
            copy.setProperty ("id", id, nullptr);
            pendingTracks.push_back (copy);
            nextTrackId = juce::jmax (nextTrackId, id + 1);
        }
}

// The saved tracks not on screen, one at a time on the worker: each a track beside the others, or a missing one.
void FlayrChopProcessor::loadNextTrack()
{
    if (pendingTracks.empty() || busy != Busy::None || loadingTrack)
        return;
    const auto t = pendingTracks.front();
    const auto path = remapLegacyProductPath (t.getProperty ("path").toString());
    const auto libraryPath = remapLegacyProductPath (t.getProperty ("libraryPath").toString());
    std::vector<juce::File> candidates;
    if (isSafeProjectPath (path))
        candidates.push_back (juce::File (path));
    if (isSafeProjectPath (libraryPath))
        if (const juce::File f (libraryPath); f.isAChildOf (sampleLibraryFolder()))
            candidates.push_back (f);
    const double rate = hostRate.load() > 0.0 ? hostRate.load() : 48000.0;
    const auto generation = loadGeneration;
    busy = Busy::Loading;
    runJob ([this, t, candidates, path, rate, generation] {
        auto loaded = std::make_shared<LoadedSample>();
        bool ok = false;
        for (const auto& f : candidates)
        {
            juce::String why;
            if (loadSample (f, *loaded, why, [this] { return cancelJob.load(); }))
            {
                ok = true;
                break;
            }
        }
        std::vector<StereoPtr> stems;
        juce::StringArray names;
        SourcePtr src;
        juce::File library;
        if (ok)
        {
            library = isInLibrary (loaded->file) ? (loaded->file.isAChildOf (sampleLibraryFolder()) ? loaded->file : juce::File())
                                                 : libraryCopyOf (loaded->file, [this] { return cancelJob.load(); });
            loaded->cacheFile = library != juce::File() ? library : loaded->file;
            loadCachedStems (loaded->cacheFile, loaded->original->size(), stems, names);
            src = buildSource (*loaded, stems, rate, (uint64_t) juce::Time::currentTimeMillis() + (uint64_t) (int) t.getProperty ("id"));
        }
        std::lock_guard<std::mutex> lock (inboxMutex);
        inbox.push_back ([this, t, ok, loaded, names, src, rate, library, path, generation] {
            loadingTrack = false;
            busy = Busy::None;
            if (generation != loadGeneration || pendingTracks.empty() || pendingTracks.front() != t)
                return; // another project or kit took over
            pendingTracks.erase (pendingTracks.begin());
            Track track;
            track.id = (int) t.getProperty ("id");
            const auto finiteOr = [] (double v, double fallback) { return std::isfinite (v) ? v : fallback; };
            const auto& a = loaded->analysis; // a track just added has nothing saved yet
            track.bpm = juce::jlimit (20.0, 400.0, finiteOr (t.getProperty ("bpm", ok && a.bpm > 0 ? a.bpm : 120.0), 120.0));
            track.firstBeat = juce::jmax (0.0, finiteOr (t.getProperty ("firstBeat", ok ? a.firstBeatSec : 0.0), 0.0));
            track.key = ((int) t.getProperty ("key", ok ? a.key : 0) % 12 + 12) % 12;
            track.minor = t.getProperty ("minor", ok && a.minor);
            track.bpmFromUser = t.getProperty ("bpmFromUser", false);
            track.keyFromUser = t.getProperty ("keyFromUser", false);
            track.original = juce::File::isAbsolutePath (path) ? juce::File (path) : juce::File();
            if (ok)
            {
                track.sample = loaded;
                track.source = src;
                track.stemNames = names;
                track.sourceRate = rate;
                track.library = library;
            }
            else
                track.missing = track.original;
            const auto shownId = track.id;
            parked.push_back (std::move (track));
            for (auto& p : pads) // its pads, now that its length is known
                if (p.hasCue() && p.track == (int) t.getProperty ("id"))
                    p = sanitise (p, trackLength (p.track));
            publishPads();
            if ((bool) t.getProperty ("show", false))
                showTrack (shownId);
            loadNextTrack();
        });
    });
    loadingTrack = true; // after runJob, which ends any job before it
}

void FlayrChopProcessor::setPad (int i, const Pad& p, const juce::String& editName)
{
    if (! juce::isPositiveAndBelow (i, kNumPads))
        return;
    beginEdit (editName);
    pads[(size_t) i] = p;
    publishPads();
}

void FlayrChopProcessor::updatePads (const std::vector<int>& which, const std::function<void (Pad&)>& edit,
                                     const juce::String& editName)
{
    beginEdit (editName);
    bool any = false;
    for (int i : which)
    {
        if (! juce::isPositiveAndBelow (i, kNumPads))
            continue;
        auto p = pads[(size_t) i];
        edit (p);
        pads[(size_t) i] = sanitise (p, trackLength (p.track < 0 ? activeTrack : p.track));
        any = true;
    }
    if (any)
        publishPads(); // one immutable snapshot and one notification for the whole gesture
}

//==============================================================================
FlayrChopProcessor::HistoryEntry FlayrChopProcessor::captureHistory (const juce::String& name) const
{
    HistoryEntry e;
    e.track = activeTrack;
    e.pads = pads;
    e.notes = padNote;
    e.bpm = sampleBpm;
    e.firstBeat = sampleFirstBeat;
    e.key = sampleKey;
    e.minor = sampleMinor;
    e.bpmFromUser = bpmFromUser;
    e.keyFromUser = keyFromUser;
    e.name = name;
    return e;
}

void FlayrChopProcessor::beginEdit (const juce::String& name)
{
    if (restoringHistory)
        return;
    const double now = juce::Time::getMillisecondCounterHiRes();
    // A continuous gesture (a slider drag, a repeated nudge) is one undo step: the same edit within a
    // second joins the step already at the top of the stack.
    if (! undoStack.empty() && name == lastEditName && now - lastEditTime < 1000.0 && redoStack.empty())
    {
        lastEditTime = now;
        return;
    }
    undoStack.push_back (captureHistory (name));
    if (undoStack.size() > 64)
        undoStack.erase (undoStack.begin());
    redoStack.clear();
    pruneClosedTracks(); // a closed track no step can bring back lets its audio go
    lastEditName = name;
    lastEditTime = now;
}

void FlayrChopProcessor::applyHistory (const HistoryEntry& e)
{
    const juce::ScopedValueSetter<bool> guard (restoringHistory, true);
    if (e.reopenTrack >= 0)
        reopenTrack (e.reopenTrack);
    if (e.closeTrack >= 0)
        closeTrackNow (e.closeTrack);
    pads = e.pads;
    padNote = e.notes;
    if (e.track == activeTrack) // the tempo and key of the track on screen then
    {
        sampleBpm = e.bpm;
        sampleFirstBeat = e.firstBeat;
        sampleKey = e.key;
        sampleMinor = e.minor;
        bpmFromUser = e.bpmFromUser;
        keyFromUser = e.keyFromUser;
    }
    publishPads();
    sendChangeMessage();
}

bool FlayrChopProcessor::undo()
{
    if (undoStack.empty())
        return false;
    auto e = undoStack.back();
    if ((e.reopenTrack >= 0 || e.closeTrack >= 0) && (busy != Busy::None || pendingPadState != nullptr))
    {
        setStatus ("Wait for the current job to finish, then undo");
        return false;
    }
    undoStack.pop_back();
    if (redoStack.size() < 64)
    {
        auto r = captureHistory (e.name);
        r.closeTrack = e.reopenTrack;
        r.reopenTrack = e.closeTrack;
        redoStack.push_back (std::move (r));
    }
    applyHistory (e);
    pruneClosedTracks();
    lastEditName.clear(); // the next edit starts a new step
    setStatus ("Undo " + e.name);
    return true;
}

bool FlayrChopProcessor::redo()
{
    if (redoStack.empty())
        return false;
    auto e = redoStack.back();
    if ((e.reopenTrack >= 0 || e.closeTrack >= 0) && (busy != Busy::None || pendingPadState != nullptr))
    {
        setStatus ("Wait for the current job to finish, then redo");
        return false;
    }
    redoStack.pop_back();
    if (undoStack.size() < 64)
    {
        auto u = captureHistory (e.name);
        u.reopenTrack = e.closeTrack;
        u.closeTrack = e.reopenTrack;
        undoStack.push_back (std::move (u));
    }
    applyHistory (e);
    pruneClosedTracks();
    lastEditName.clear();
    setStatus ("Redo " + e.name);
    return true;
}

void FlayrChopProcessor::clearHistory()
{
    undoStack.clear();
    redoStack.clear();
    lastEditName.clear();
    closedTracks.clear();
}

bool FlayrChopProcessor::initialise()
{
    // INIT never waits for anything. A running job (a project's tracks loading one after another,
    // stems, an export) is cancelled and its results, which belong to what INIT clears, are dropped.
    // Every job checks cancelJob between stages, so the wait here is short; the destructor stops the
    // worker the same way. A project waiting for a sample that has gone (the standalone reopens the
    // last session at launch) waits for a relink that may never come: INIT clears that too.
    cancelJob = true;
    worker.reset();
    cancelJob = false;
    {
        std::lock_guard<std::mutex> lock (inboxMutex);
        inbox.clear(); // only the worker posts here, and it has stopped
    }
    busy = Busy::None;
    ++loadGeneration;

    const auto savedTheme = theme.getSettings();

    // Unload first: applying an empty project state to a used instance would leave the loaded
    // track and its pads in place (a project restore always starts from a fresh instance).
    stop();
    setPlayhead (0.0);
    (void) parkActive();
    parked.clear();
    pendingTracks.clear();
    loadingTrack = false;
    activeTrack = 0;
    nextTrackId = 1;
    pads = {};
    for (int i = 0; i < kNumPads; ++i)
        padNote[(size_t) i] = kFirstPadNote + i;
    selection.reset();
    selectedPad = 0;
    selectionAnchor = 0;
    bank = 0;
    sampleBpm = 120.0;
    sampleFirstBeat = 0.0;
    sampleKey = 0;
    sampleMinor = false;
    bpmFromUser = keyFromUser = refinedFromStems = false;
    sourceRate = 0.0;
    pendingPadState.reset();
    publishPads();
    renderer.request (currentRenderSettings());

    // Every control, the step row and the multisampler at their starting values: the state of a
    // newly constructed processor, applied through the same path a project restore takes.
    juce::MemoryBlock freshState;
    {
        FlayrChopProcessor fresh;
        fresh.getStateInformation (freshState);
    }
    setStateInformation (freshState.getData(), (int) freshState.getSize());

    theme.setSettings (savedTheme); // INIT resets the instrument, not the user's palette
    setSequenceRunning (false);
    clearHistory(); // the steps before would bring back slices of audio that is gone
    setStatus ("Initialized: load a track to start");
    sendChangeMessage();
    return true;
}

//==============================================================================
int FlayrChopProcessor::getPadNote (int pad) const
{
    return juce::isPositiveAndBelow (pad, kNumPads) ? padNote[(size_t) pad] : -1;
}

void FlayrChopProcessor::setPadNote (int pad, int note)
{
    if (! juce::isPositiveAndBelow (pad, kNumPads) || ! juce::isPositiveAndBelow (note, 128))
        return;
    if (padNote[(size_t) pad] == note)
        return;
    beginEdit ("Map MIDI note");
    // Notes stay unique: the pad that had this one takes this pad's old note.
    for (int i = 0; i < kNumPads; ++i)
        if (i != pad && padNote[(size_t) i] == note)
            padNote[(size_t) i] = padNote[(size_t) pad];
    padNote[(size_t) pad] = note;
    publishPads();
    setStatus ("Pad " + padName (pad) + " plays " + juce::MidiMessage::getMidiNoteName (note, true, true, 3));
}

void FlayrChopProcessor::resetPadNotes()
{
    beginEdit ("Reset MIDI notes");
    for (int i = 0; i < kNumPads; ++i)
        padNote[(size_t) i] = kFirstPadNote + i;
    publishPads();
    setStatus ("MIDI notes reset to C1 upwards");
}

void FlayrChopProcessor::startMidiLearn (int pad)
{
    if (! juce::isPositiveAndBelow (pad, kNumPads))
        return;
    learnPad.store (pad, std::memory_order_relaxed);
    learnedNote.store (-1, std::memory_order_relaxed);
    setStatus ("LEARN: play the note for pad " + padName (pad));
}

void FlayrChopProcessor::cancelMidiLearn()
{
    if (learnPad.exchange (-1, std::memory_order_relaxed) >= 0)
        setStatus ("MIDI learn cancelled");
    learnedNote.store (-1, std::memory_order_relaxed);
}

void FlayrChopProcessor::setCue (int pad, double seconds)
{
    if (! juce::isPositiveAndBelow (pad, kNumPads) || sample == nullptr)
        return;
    seconds = juce::jlimit (0.0, juce::jmax (0.0, sample->lengthSec() - 0.01), seconds);
    if (snapUI)
        seconds = analysis::snapToTransient (sample->analysis, seconds, 0.03);
    auto p = pads[(size_t) pad];
    if (p.track != activeTrack) // a time on the track on screen
        p.end = -1.0;
    p.track = -1;
    p.cue = seconds;
    if (p.end <= p.cue)
        p.end = -1.0;
    setPad (pad, p, "Move slice");
}

double FlayrChopProcessor::padEnd (int pad) const
{
    if (const auto* t = padTable.get())
        return t->endSec[(size_t) juce::jlimit (0, kNumPads - 1, pad)];
    return 0.0;
}

int FlayrChopProcessor::padAtTime (double seconds) const
{
    const auto* t = padTable.get();
    if (t == nullptr)
        return -1;
    int best = -1;
    for (int i = 0; i < kNumPads; ++i)
    {
        const auto& p = t->pads[(size_t) i];
        if (p.hasCue() && p.track == activeTrack && seconds >= p.cue && seconds < t->endSec[(size_t) i])
            if (best < 0 || p.cue > t->pads[(size_t) best].cue)
                best = i;
    }
    return best;
}

void FlayrChopProcessor::chop (analysis::ChopMode mode, int count, int firstPad, double beatsPerCue)
{
    if (sample == nullptr)
        return;
    beginEdit ("Auto-chop");
    count = juce::jlimit (1, kNumPads - firstPad, count);
    auto a = sample->analysis;
    a.bpm = sampleBpm;
    a.firstBeatSec = sampleFirstBeat;
    const auto mono = monoMix (*sample->original);
    const auto cues = analysis::chop (a, mono.data(), (int) mono.size(), sample->fileRate, count, mode, beatsPerCue);
    // Favorites keep their cue; the rest are filled in order with cues not already taken.
    size_t next = 0;
    for (int i = 0; i < count; ++i)
    {
        auto& p = pads[(size_t) (firstPad + i)];
        if (p.favorite)
            continue;
        p = Pad {};
        p.cue = next < cues.size() ? cues[next++] : -1.0;
    }
    publishPads();
}

void FlayrChopProcessor::clearPads (int firstPad, int count)
{
    beginEdit ("Clear pads");
    for (int i = firstPad; i < juce::jmin (kNumPads, firstPad + count); ++i)
        pads[(size_t) i] = Pad {};
    publishPads();
}

void FlayrChopProcessor::setSampleBpm (double bpm, bool fromUser)
{
    if (! std::isfinite (bpm)) // jlimit passes NaN through
        return;
    beginEdit ("Set tempo");
    sampleBpm = juce::jlimit (20.0, 400.0, bpm);
    bpmFromUser = bpmFromUser || fromUser;
    sendChangeMessage();
}

void FlayrChopProcessor::setSampleKey (int key, bool minor, bool fromUser)
{
    beginEdit ("Set key");
    sampleKey = ((key % 12) + 12) % 12;
    sampleMinor = minor;
    keyFromUser = keyFromUser || fromUser;
    sendChangeMessage();
}

// The key shift parameter as a finite, in-range number of semitones (a host can set any float).
static float keyShiftOf (const juce::AudioProcessorValueTreeState& apvts)
{
    const float k = apvts.getRawParameterValue ("keyShift")->load();
    return std::isfinite (k) ? juce::jlimit (-24.0f, 24.0f, k) : 0.0f;
}

int FlayrChopProcessor::getTargetKey() const
{
    const int shift = (int) keyShiftOf (apvts);
    return (((sampleKey + shift) % 12) + 12) % 12;
}

double FlayrChopProcessor::getTargetBpm() const { return targetBpmFor (sampleBpm); }

double FlayrChopProcessor::targetBpmFor (double sampleBpm) const
{
    const float modeRaw = apvts.getRawParameterValue ("tempoMode")->load();
    const int mode = std::isfinite (modeRaw) ? juce::jlimit (0, 2, (int) modeRaw) : 0;
    if (mode == 1)
    {
        const double host = hostBpm.load();
        if (! (host > 0.0) || ! std::isfinite (host)) // NaN fails every comparison: test for the good case
            return sampleBpm;
        // Half/double-time aware: follow the host at whichever octave is closest to the sample.
        double best = host;
        for (double f : { 0.5, 2.0, 0.25, 4.0 })
            if (std::abs (std::log (host * f / sampleBpm)) < std::abs (std::log (best / sampleBpm)))
                best = host * f;
        return best;
    }
    if (mode == 2)
    {
        const double tempo = apvts.getRawParameterValue ("tempo")->load();
        return std::isfinite (tempo) && tempo > 0.0 ? tempo : sampleBpm;
    }
    return sampleBpm;
}

double FlayrChopProcessor::getSpeed() const { return speedFor (sampleBpm); }

double FlayrChopProcessor::speedFor (double sampleBpm) const
{
    const double target = targetBpmFor (sampleBpm);
    if (! (sampleBpm > 0.0) || ! std::isfinite (target) || ! (target > 0.0))
        return 1.0;
    return juce::jlimit (0.25, 4.0, target / sampleBpm);
}

RenderSettings FlayrChopProcessor::currentRenderSettings() const
{
    RenderSettings s;
    s.source = source;
    s.speed = getSpeed();
    s.semis = keyShiftOf (apvts);
    s.hqStretch = apvts.getRawParameterValue ("stretch")->load() > 0.5f;
    s.formant = apvts.getRawParameterValue ("formant")->load() > 0.5f;
    return s;
}

//==============================================================================
void FlayrChopProcessor::runJob (std::function<void()> job)
{
    loadingTrack = false; // a saved track's load it ends is tried again (see timerCallback)
    cancelJob = true;
    worker.reset();
    cancelJob = false;
    // An exception escaping a thread would std::terminate the host (and the user's whole session),
    // so every job ends here: whatever went wrong becomes a status message.
    auto run = [this, body = std::move (job)] {
        juce::String error;
        try
        {
            body();
            return;
        }
        catch (const std::bad_alloc&)
        {
            error = "Not enough memory for that file";
        }
        catch (const std::exception& e)
        {
            error = "Something went wrong: " + juce::String (e.what());
        }
        catch (...)
        {
            error = "Something went wrong";
        }
        std::lock_guard<std::mutex> lock (inboxMutex);
        inbox.push_back ([this, error] {
            busy = Busy::None;
            status = error;
            sendChangeMessage();
        });
    };
    try
    {
        worker = std::make_unique<JobThread> (std::move (run));
    }
    catch (...) // no thread: the job doesn't run, and the user hears why
    {
        busy = Busy::None;
        status = "Couldn't start a background job";
        sendChangeMessage();
    }
}

void FlayrChopProcessor::loadFile (const juce::File& file)
{
    // A relink while a restored project waits: the project now saves with the new path (and the old
    // library copy no longer belongs to it).
    if (pendingPadState != nullptr)
    {
        pendingPadState->setProperty ("path", file.getFullPathName(), nullptr);
        pendingPadState->removeProperty ("libraryPath", nullptr);
    }
    // Beside the others when the track on screen has slices; else in its place.
    bool used = false;
    for (const auto& p : pads)
        used = used || (p.hasCue() && p.track == activeTrack);
    const bool beside = pendingPadState == nullptr && sample != nullptr && used && (int) parked.size() + 1 < kMaxTracks;
    loadCandidates (file, { file }, {}, beside ? LoadInto::NewTrack : LoadInto::Screen);
}

void FlayrChopProcessor::addTracks (const juce::Array<juce::File>& files)
{
    bool first = true;
    for (const auto& f : files)
    {
        if ((int) (parked.size() + pendingTracks.size()) + 1 >= kMaxTracks)
        {
            setStatus ("Up to " + juce::String (kMaxTracks) + " tracks: close one first");
            break;
        }
        juce::ValueTree t ("Track");
        t.setProperty ("id", nextTrackId++, nullptr);
        t.setProperty ("path", f.getFullPathName(), nullptr);
        if (first)
            t.setProperty ("show", true, nullptr); // the first one goes on screen once it's in
        first = false;
        pendingTracks.push_back (t);
    }
    sendChangeMessage();
    loadNextTrack();
}

void FlayrChopProcessor::addTrack (const juce::File& file)
{
    if (sample == nullptr && missingFile == juce::File() && pendingPadState == nullptr)
        return loadFile (file);
    if ((int) parked.size() + 1 >= kMaxTracks)
    {
        setStatus ("Up to " + juce::String (kMaxTracks) + " tracks: close one first");
        return;
    }
    loadCandidates (file, { file }, {}, LoadInto::NewTrack);
}

// Restoring a project: the original path first, then its library copy. Paths from the project that
// point at another machine, or hide where they point ('..', repeated separators, device names), are
// never touched, not even checked for existence (see isSafeProjectPath); the user can relink by hand.
void FlayrChopProcessor::restoreSample (const juce::String& savedPath, const juce::String& savedLibraryPath)
{
    // Projects saved before the rename point into Music/ChimChops; the migration moved those files
    // to Music/ChimChops, so map the directory components before looking anything up.
    const auto path = remapLegacyProductPath (savedPath);
    const auto libraryPath = remapLegacyProductPath (savedLibraryPath);
    const bool absolute = juce::File::isAbsolutePath (path);
    const auto original = absolute ? juce::File (path) : juce::File();
    std::vector<juce::File> candidates;
    if (isSafeProjectPath (path))
        candidates.push_back (original);
    juce::File library;
    if (isSafeProjectPath (libraryPath))
        if (const juce::File f (libraryPath); f.isAChildOf (sampleLibraryFolder()))
            library = f;
    if (library != juce::File())
        candidates.push_back (library);

    if (candidates.empty())
    {
        // A load still running belongs to the old project: drop its result, it must not take this one's pads.
        ++loadGeneration;
        if (busy == Busy::Loading)
        {
            cancelJob = true;
            busy = Busy::None;
        }
        // Keep everything so a relink restores the project as it was.
        missingFile = original;
        status = "Missing file: " + path;
        if (absolute && ! isSafeProjectPath (path))
            status << "  (network locations aren't opened automatically: drop the file here to relink)";
        sendChangeMessage();
        return;
    }
    loadCandidates (original, candidates, library);
}

void FlayrChopProcessor::loadCandidates (const juce::File& original, std::vector<juce::File> candidates,
                                         const juce::File& knownLibraryCopy, LoadInto into)
{
    const auto generation = ++loadGeneration;
    busy = Busy::Loading;
    status = "Loading " + original.getFileName() + "...";
    progress = 0.0f;
    sendChangeMessage();
    const double rate = hostRate.load() > 0.0 ? hostRate.load() : 48000.0;

    runJob ([this, original, candidates, knownLibraryCopy, rate, generation, into] {
        auto loaded = std::make_shared<LoadedSample>();
        juce::String error;
        bool ok = false;
        for (const auto& f : candidates)
        {
            juce::String why;
            if (loadSample (f, *loaded, why, [this] { return cancelJob.load(); }))
            {
                ok = true;
                break;
            }
            if (error.isEmpty())
                error = why;
            if (cancelJob)
                break;
        }
        if (! ok)
        {
            const bool gone = isSafeProjectPath (original.getFullPathName()) && ! original.existsAsFile();
            std::lock_guard<std::mutex> lock (inboxMutex);
            inbox.push_back ([this, error, original, gone, generation, into] {
                if (generation != loadGeneration)
                    return; // a newer load owns the model (and the pending restore) now
                busy = Busy::None;
                status = gone ? "Missing file: " + original.getFullPathName() : error;
                if (sample == nullptr && error.isNotEmpty() && into == LoadInto::Screen)
                    missingFile = original;
                sendChangeMessage();
                loadNextTrack();
            });
            return;
        }

        // A library copy, so a sandboxed host can read the sample next time too (see libraryCopyOf).
        // The project's own copy is only a hint: libraryCopyOf reuses it after checking it's a plain
        // file with this audio (a size match alone let a replaced or linked file stand in).
        juce::ignoreUnused (knownLibraryCopy);
        juce::File library;
        if (isInLibrary (loaded->file)) // already somewhere hosts can read: no copy needed
            library = loaded->file.isAChildOf (sampleLibraryFolder()) && isPlainFile (loaded->file) ? loaded->file : juce::File();
        else
            library = libraryCopyOf (loaded->file, [this] { return cancelJob.load(); });
        loaded->cacheFile = library != juce::File() ? library : loaded->file;

        std::vector<StereoPtr> stems;
        juce::StringArray names;
        if (! loadCachedStems (loaded->cacheFile, loaded->original->size(), stems, names) && loaded->cacheFile != loaded->file)
            loadCachedStems (loaded->file, loaded->original->size(), stems, names);
        const auto id = (uint64_t) juce::Time::currentTimeMillis();
        auto src = buildSource (*loaded, stems, rate, id);
        const auto refined = stems.empty() ? analysis::Result {} : analyseFromStems (*loaded, stems, names);

        std::lock_guard<std::mutex> lock (inboxMutex);
        inbox.push_back ([this, loaded, names, src, rate, refined, original, library, generation, into] {
            if (generation != loadGeneration)
                return; // an older load finishing late must not consume a newer pending restore
            if (into == LoadInto::NewTrack && (sample != nullptr || missingFile != juce::File()))
            {
                parked.push_back (parkActive());
                activeTrack = nextTrackId++;
            }
            applyLoaded (loaded, pendingPadState != nullptr);
            sampleOriginal = original;
            sampleLibrary = library;
            applyRefined (loaded, refined);
            stemNames = names;
            source = src;
            sourceRate = rate;
            numStemsAudio = names.size();
            busy = Busy::None;
            status = names.isEmpty() ? juce::String() : "Stems loaded from cache";
            renderer.request (currentRenderSettings());
            publishPads();
            loadNextTrack();
        });
    });
}

// Applies a saved Sample subtree (project or kit) to the model: tempo, key, pads and note map.
// Untrusted: every value is finite and in range before it reaches the audio thread.
void FlayrChopProcessor::applyPadState (const juce::ValueTree& st)
{
    const auto& a = sample->analysis;
    auto finiteOr = [] (double v, double fallback) { return std::isfinite (v) ? v : fallback; };
    sampleBpm = juce::jlimit (20.0, 400.0, finiteOr (st.getProperty ("bpm", a.bpm), 120.0));
    sampleFirstBeat = juce::jlimit (0.0, sample->lengthSec(), finiteOr (st.getProperty ("firstBeat", a.firstBeatSec), 0.0));
    sampleKey = ((int) st.getProperty ("key", a.key) % 12 + 12) % 12;
    sampleMinor = st.getProperty ("minor", a.minor);
    bpmFromUser = st.getProperty ("bpmFromUser", false);
    keyFromUser = st.getProperty ("keyFromUser", false);
    padNote.fill (kFirstPadNote); // overwritten below; keeps a malformed kit from leaving note 0 twice
    std::array<bool, 128> used {};
    for (int i = 0; i < kNumPads; ++i)
    {
        const auto t = st.getChildWithProperty ("index", i);
        Pad p;
        int note = kFirstPadNote + i;
        if (t.isValid())
        {
            p.cue = t.getProperty ("cue", -1.0);
            p.end = t.getProperty ("end", -1.0);
            p.gainDb = t.getProperty ("gain", 0.0f);
            p.pan = t.getProperty ("pan", 0.0f);
            // 1.0/1.1 had tape-style "tape" pitch; it becomes the (time-kept) key shift.
            p.keyShift = t.getProperty ("keyShift", t.getProperty ("tape", 0.0f));
            p.stretch = t.getProperty ("stretch", 0.0f);
            p.repitch = t.getProperty ("repitch", false);
            p.filter = t.getProperty ("filter", 0.0f);
            p.favorite = t.getProperty ("favorite", false);
            p.mods = modsFromString (t.getProperty ("mods").toString());
            p.ownEnv = t.hasProperty ("env");
            if (p.ownEnv)
                p.env = envFromString (t.getProperty ("env").toString());
            p.mode = (PadMode) (int) t.getProperty ("mode", (int) Pad {}.mode);
            p.reverse = t.getProperty ("reverse", false);
            p.choke = t.getProperty ("choke", 0);
            p.fx = chop::PadFx::fromString (t.getProperty ("fx", juce::String()).toString().toStdString());
            p.stemMask = (uint32_t) (juce::int64) t.getProperty ("stems", (juce::int64) 0xffffffff);
            note = (int) t.getProperty ("note", kFirstPadNote + i);
            p.track = juce::jlimit (-1, 1 << 20, (int) t.getProperty ("track", -1));
        }
        pads[(size_t) i] = sanitise (p, trackLength (p.track < 0 ? activeTrack : p.track));
        // Duplicate or out-of-range notes fall back to the pad's default, and stay unique.
        if (! juce::isPositiveAndBelow (note, 128) || used[(size_t) note])
            note = kFirstPadNote + i;
        if (used[(size_t) note]) // even the default is taken: leave this pad unmapped rather than shadow it
            note = -1;
        if (note >= 0)
            used[(size_t) note] = true;
        padNote[(size_t) i] = note;
    }
    publishPads();
}

// A track's first chops: onto the first bank with nothing on it, if there is one.
void FlayrChopProcessor::chopOntoEmptyBank()
{
    for (int b = 0; b < kNumBanks; ++b)
    {
        bool empty = true;
        for (int i = 0; i < kPadsPerBank; ++i)
            empty = empty && ! pads[(size_t) (b * kPadsPerBank + i)].hasCue();
        if (! empty)
            continue;
        chop (analysis::ChopMode::Auto, kPadsPerBank, b * kPadsPerBank);
        selectedPad = b * kPadsPerBank;
        bank = b;
        selection.reset();
        selection.set ((size_t) selectedPad);
        return;
    }
}

void FlayrChopProcessor::applyLoaded (std::shared_ptr<LoadedSample> loaded, bool keepPads)
{
    sample = loaded;
    padClipboard.clear(); // copied cues belong to the previous audio
    missingFile = juce::File();
    refinedFromStems = false;
    const auto& a = loaded->analysis;
    if (pendingPadState != nullptr)
    {
        // Restoring a project or a kit: use its tempo, key and pads instead of the fresh analysis.
        applyPadState (*pendingPadState);
        pendingPadState.reset();
    }
    else
    {
        bpmFromUser = keyFromUser = false;
        sampleBpm = a.bpm > 0 ? a.bpm : 120.0;
        sampleFirstBeat = a.firstBeatSec;
        sampleKey = a.key;
        sampleMinor = a.minor;
        if (! keepPads)
        {
            clearHistory(); // a new track starts a new session: the old steps no longer apply
            for (auto& p : pads) // its slices: those of the other tracks stay
                if (p.track == activeTrack || ! p.hasCue())
                    p = Pad {};
            chopOntoEmptyBank();
            publishPads();
        }
    }
}

// Downloads the stem model on first use (checked against its pinned SHA-256).
static bool downloadModel (const std::string& path, std::atomic<float>& progress, const std::atomic<bool>& cancel, juce::String& error)
{
    const juce::File dest { juce::String (path) };
    dest.getParentDirectory().createDirectory();
    // A temp file of our own in the same folder (so the final move is a rename): several plug-in
    // instances can download at once, and they used to write into one shared ".part".
    removeStalePartFiles (dest.getParentDirectory(), dest.getFileName() + ".");
    const auto tmp = dest.getSiblingFile (dest.getFileName() + "." + juce::Uuid().toString() + ".part");
    const juce::int64 expected = stems::defaultModelSize();
    int status = 0;
    auto stream = juce::URL (stems::defaultModelUrl())
                      .createInputStream (juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress)
                                              .withConnectionTimeoutMs (15000)
                                              .withNumRedirectsToFollow (8)
                                              .withStatusCode (&status));
    if (stream == nullptr || (status != 0 && status != 200))
    {
        error = "couldn't reach the model download (HTTP " + juce::String (status) + ")";
#if JUCE_LINUX
        error << ". Run scripts/fetch-model.sh from the ChimiChop source to install it.";
#endif
        return false;
    }
    const auto total = stream->getTotalLength();
    if (total > 0 && total != expected)
    {
        error = "the download server sent an unexpected file (" + juce::String (total) + " bytes)";
        return false;
    }
    juce::int64 done = 0;
    {
        juce::FileOutputStream out (tmp);
        if (out.failedToOpen())
        {
            error = "can't write " + tmp.getFullPathName();
            return false;
        }
        juce::HeapBlock<char> buf (1 << 16);
        while (! stream->isExhausted())
        {
            if (cancel)
            {
                out.flush();
                error = "cancelled";
                break;
            }
            const int n = stream->read (buf.get(), 1 << 16);
            if (n <= 0)
                break;
            done += n;
            if (done > expected)
            {
                error = "the download is bigger than the model should be";
                break;
            }
            if (! out.write (buf.get(), (size_t) n))
            {
                error = "can't write " + tmp.getFullPathName();
                break;
            }
            progress = (float) done / (float) expected;
        }
    }
    if (error.isEmpty() && done != expected)
        error = "the download was incomplete";
    if (error.isEmpty() && ! juce::SHA256 (tmp).toHexString().equalsIgnoreCase (stems::defaultModelSha256()))
        error = "the downloaded model failed its checksum";
    if (error.isNotEmpty())
    {
        tmp.deleteFile();
        return false;
    }
    if (! tmp.moveFileTo (dest))
    {
        tmp.deleteFile();
        error = "can't move the model into " + dest.getParentDirectory().getFullPathName();
        return false;
    }
    return true;
}

void FlayrChopProcessor::applyRefined (const std::shared_ptr<LoadedSample>& s, const analysis::Result& r)
{
    if (sample != s || r.bpm <= 0.0)
        return;
    // Onsets stay from the full mix (cues snap to what you hear); tempo, grid and key come from the stems.
    auto& a = sample->analysis;
    a.bpm = r.bpm;
    a.bpmConfidence = r.bpmConfidence;
    a.firstBeatSec = r.firstBeatSec;
    a.key = r.key;
    a.minor = r.minor;
    a.keyConfidence = r.keyConfidence;
    a.tempoCandidates = r.tempoCandidates;
    a.keyCandidates = r.keyCandidates;
    if (! bpmFromUser)
    {
        sampleBpm = r.bpm;
        sampleFirstBeat = r.firstBeatSec;
    }
    if (! keyFromUser)
    {
        sampleKey = r.key;
        sampleMinor = r.minor;
    }
    refinedFromStems = true;
    sendChangeMessage();
}

void FlayrChopProcessor::separateStems()
{
    if (sample == nullptr || busy != Busy::None)
        return;
    auto modelPath = stems::defaultModelPath();
    if (modelPath.empty()) // no HOME / APPDATA in the host's environment: ask the OS instead
        modelPath = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory)
                        .getChildFile ("ChimChops/models")
                        .getChildFile (stems::defaultModelFileName())
                        .getFullPathName()
                        .toStdString();
    const bool needModel = ! stems::modelAvailable (modelPath);
    busy = Busy::Separating;
    progress = 0.0f;
    status = needModel ? "Downloading the stem model (84 MB, one time)..." : "Separating stems...";
    sendChangeMessage();

    auto s = sample;
    const double rate = sourceRate > 0 ? sourceRate : 48000.0;
    runJob ([this, s, modelPath, rate, needModel] {
        stems::Separated sep;
        std::string err;
        if (needModel)
        {
            juce::String dlError;
            if (! downloadModel (modelPath, progress, cancelJob, dlError))
            {
                std::lock_guard<std::mutex> lock (inboxMutex);
                inbox.push_back ([this, dlError] {
                    busy = Busy::None;
                    status = "Stem model download failed: " + dlError;
                    sendChangeMessage();
                });
                return;
            }
            progress = 0.0f;
            std::lock_guard<std::mutex> lock (inboxMutex);
            inbox.push_back ([this] { status = "Separating stems..."; sendChangeMessage(); });
        }
        // 0 = the engine's own default, which caps workers by RAM (each one peaks around 0.5-0.8 GB).
        const int threads = 0;
        const bool ok = stems::separate (s->original->l.data(), s->original->r.data(), s->original->size(), s->fileRate,
                                         modelPath, sep,
                                         [this] (float p) { progress = p; return ! cancelJob.load(); }, threads, &err);
        stems::releaseCachedModels(); // ~160 MB we don't need until the next separation
        if (! ok)
        {
            std::lock_guard<std::mutex> lock (inboxMutex);
            inbox.push_back ([this, err] {
                busy = Busy::None;
                status = cancelJob ? juce::String ("Stem separation cancelled") : juce::String ("Stem separation failed: ") + err;
                sendChangeMessage();
            });
            return;
        }
        // Separation is only the middle of the job: the stages after it are long too, so Cancel has
        // to be honoured between (and, where it can, inside) them rather than only by libdemucs.
        auto postStatus = [this] (const juce::String& text) {
            std::lock_guard<std::mutex> lock (inboxMutex);
            inbox.push_back ([this, text] {
                status = text;
                sendChangeMessage();
            });
        };
        auto postCancelled = [this, postStatus] {
            postStatus ("Stem separation cancelled");
            std::lock_guard<std::mutex> lock (inboxMutex);
            inbox.push_back ([this] { busy = Busy::None; sendChangeMessage(); });
        };
        if (cancelJob.load())
        {
            postCancelled();
            return;
        }

        postStatus ("Building stems...");
        progress = 0.85f;
        std::vector<StereoPtr> stemBufs;
        juce::StringArray names;
        for (size_t i = 0; i < sep.audio.size() && (int) i < kMaxStems; ++i)
        {
            if (cancelJob.load())
            {
                postCancelled();
                return;
            }
            auto st = std::make_shared<Stereo>();
            st->l = std::move (sep.audio[i][0]);
            st->r = std::move (sep.audio[i][1]);
            stemBufs.push_back (st);
            names.add (sep.names[i]);
        }

        // The cache only ever gains a complete entry: saveCachedStems writes .part files and renames
        // them at the end, so a cancel here leaves nothing that looks like a valid cache.
        postStatus ("Saving stems...");
        progress = 0.9f;
        saveCachedStems (s->cacheFile, s->fileRate, stemBufs, names);
        if (cancelJob.load())
        {
            postCancelled();
            return;
        }

        postStatus ("Building the mix...");
        progress = 0.94f;
        auto src = buildSource (*s, stemBufs, rate, (uint64_t) juce::Time::currentTimeMillis());
        if (cancelJob.load())
        {
            postCancelled();
            return;
        }

        postStatus ("Analysing stems...");
        progress = 0.97f;
        const auto refined = analyseFromStems (*s, stemBufs, names);
        if (cancelJob.load())
        {
            postCancelled();
            return;
        }

        std::lock_guard<std::mutex> lock (inboxMutex);
        inbox.push_back ([this, s, names, src, rate, refined] {
            busy = Busy::None;
            if (sample != s)
                return;
            applyRefined (s, refined);
            stemNames = names;
            source = src;
            sourceRate = rate;
            numStemsAudio = names.size();
            status = "Stems ready";
            renderer.request (currentRenderSettings());
            publishPads();
        });
    });
}

void FlayrChopProcessor::cancelStems()
{
    if (busy == Busy::Separating)
        cancelJob = true;
}

void FlayrChopProcessor::cancelWork()
{
    // The Cancel button serves both long jobs; the worker notices between stages and blocks.
    if (busy == Busy::Separating)
    {
        cancelJob = true;
        setStatus ("Cancelling...");
    }
    else if (busy == Busy::Exporting)
    {
        cancelJob = true;
        setStatus ("Cancelling export...");
    }
}

void FlayrChopProcessor::removeStems()
{
    if (sample == nullptr || busy != Busy::None)
        return;
    stemCacheFolder (sample->cacheFile).deleteRecursively();
    stemCacheFolder (sample->file).deleteRecursively(); // older caches were keyed on the file read
    stemNames.clear();
    numStemsAudio = 0;
    auto s = std::make_shared<Source> (*source);
    s->stems.clear();
    s->id = (uint64_t) juce::Time::currentTimeMillis();
    source = s;
    renderer.request (currentRenderSettings());
    status = "Stems removed"; // the old "Stems ready" line is stale once the mix is gone
    sendChangeMessage();
}

void FlayrChopProcessor::timerCallback()
{
    std::vector<std::function<void()>> todo;
    {
        std::lock_guard<std::mutex> lock (inboxMutex);
        todo.swap (inbox);
    }
    for (auto& f : todo)
        f();

    // A note played while MIDI learn was armed becomes the learned pad's note.
    if (const int note = learnedNote.exchange (-1, std::memory_order_relaxed); note >= 0)
    {
        const int pad = learnPad.exchange (-1, std::memory_order_relaxed);
        if (pad >= 0)
            setPadNote (pad, note);
    }

    // Saves from other threads read this snapshot; a few times a second keeps it current.
    if (! todo.empty() || ++snapshotTicks >= 3)
    {
        snapshotTicks = 0;
        refreshStateSnapshot();
    }

    // The host changed sample rate: rebuild the source at the new rate.
    const double rate = hostRate.load();
    for (auto& t : parked)
        if (t.sample != nullptr && rate > 0.0 && t.source != nullptr && std::abs (t.sourceRate - rate) > 1e-6)
        {
            std::vector<StereoPtr> st;
            juce::StringArray names;
            loadCachedStems (t.sample->cacheFile, t.sample->original->size(), st, names);
            t.source = buildSource (*t.sample, st, rate, (uint64_t) juce::Time::currentTimeMillis() + (uint64_t) t.id);
            t.sourceRate = rate;
        }
    if (sample != nullptr && rate > 0.0 && source != nullptr && std::abs (sourceRate - rate) > 1e-6 && busy == Busy::None)
    {
        busy = Busy::Loading;
        auto s = sample;
        runJob ([this, s, rate] {
            // Stems at the file's rate live in the on-disk cache, not in memory.
            std::vector<StereoPtr> st;
            juce::StringArray names;
            loadCachedStems (s->cacheFile, s->original->size(), st, names);
            auto src = buildSource (*s, st, rate, (uint64_t) juce::Time::currentTimeMillis());
            std::lock_guard<std::mutex> lock (inboxMutex);
            inbox.push_back ([this, src, rate, s] {
                busy = Busy::None;
                if (sample != s)
                    return;
                source = src;
                sourceRate = rate;
            });
        });
    }

    const auto multiControls = readMultiControls();
    multisampler.update (rate > 0.0 ? rate : 48000.0, multiControls.pitch + juce::jmax (0.0f, multiControls.shape.pitchSemis));

    drainCueHits();
    followMidiHit();
    if (busy == Busy::None)
        loadNextTrack(); // saved tracks still to load

    if (renderKeys() != publishedKeys || (source != nullptr ? source->id : 0) != publishedSource)
        publishPads(); // a new tempo, key or stems: the other tracks' pads wait for renders to match
    if (source != nullptr || ! parked.empty())
    {
        if (source != nullptr)
            renderer.request (currentRenderSettings());

        // Pads with their own key shift / stretch get their own renders.
        std::vector<PadJob> jobs;
        const auto stemGains = readGlobals().stemGain;
        const bool formant = apvts.getRawParameterValue ("formant")->load() > 0.5f;
        for (int i = 0; i < kNumPads; ++i)
        {
            const auto& p = pads[(size_t) i];
            if (! p.hasCue() || ! p.needsRender())
                continue;
            PadJob j;
            j.pad = i;
            j.startSec = p.cue;
            j.endSec = padEnd (i);
            j.keyShift = p.keyShift;
            j.stretch = p.renderStretch();
            j.mask = p.stemMask;
            j.stemGain = stemGains;
            j.formant = formant;
            jobs.push_back (j);
        }
        // The other tracks' pads, each from its own track.
        const float semis = keyShiftOf (apvts);
        const bool hq = apvts.getRawParameterValue ("stretch")->load() > 0.5f;
        for (int i = 0; i < kNumPads; ++i)
        {
            const auto& p = pads[(size_t) i];
            const auto* t = p.hasCue() && p.track != activeTrack ? findParked (p.track) : nullptr;
            if (t == nullptr || t->source == nullptr)
                continue;
            PadJob j;
            j.pad = i;
            j.startSec = p.cue;
            j.endSec = padEnd (i);
            j.keyShift = p.keyShift;
            j.stretch = p.renderStretch();
            j.mask = p.stemMask;
            j.stemGain = stemGains;
            j.formant = formant;
            j.source = t->source;
            j.speed = speedFor (t->bpm);
            j.semis = semis;
            j.hqStretch = hq;
            j.key = renderKeyOf (*t);
            jobs.push_back (j);
        }
        renderer.requestPads (jobs);
        keysPadAudio = selectedPad;
        if (apvts.getRawParameterValue ("keys")->load() > 0.5f && pads[(size_t) selectedPad].hasCue() && pads[(size_t) selectedPad].track == activeTrack)
        {
            KeysSettings k;
            k.pad = selectedPad;
            k.startSec = pads[(size_t) selectedPad].cue;
            k.endSec = padEnd (selectedPad);
            const auto& p = pads[(size_t) selectedPad];
            k.keyShift = p.keyShift;
            k.stretch = p.renderStretch();
            k.mask = p.stemMask;
            k.stemGain = readGlobals().stemGain;
            k.formant = apvts.getRawParameterValue ("formant")->load() > 0.5f;
            renderer.requestKeys (k);
        }
    }

    rendered.collect();
    keysRendered.collect();
    padRendered.collect();
    padTable.collect();
}

//==============================================================================
void FlayrChopProcessor::play()
{
    transportFrom = getPlayhead();
    transportCmd = 1;
}

void FlayrChopProcessor::stop()
{
    // Stopping leaves the playhead where the music was, like a DJ deck.
    if (sampler.isPreviewing())
        setPlayhead (sampler.previewSourceSec());
    transportCmd = 2;
}

double FlayrChopProcessor::getPlayhead() const
{
    return sampler.isPreviewing() ? (double) sampler.previewView.sourceSec.load() : idlePlayhead.load();
}

void FlayrChopProcessor::setPlayhead (double seconds)
{
    playheadSec = juce::jlimit (0.0, sample ? sample->lengthSec() : 0.0, seconds);
    sampler.followVoice = -1; // a click takes the playhead off a playing pad
    idlePlayhead = playheadSec;
    if (sampler.isPreviewing())
    {
        transportFrom = playheadSec;
        transportCmd = 1; // jump
    }
}

// Where a live tap really meant: people hit a little late, so look back for the transient.
static double liveCueTime (const analysis::Result& a, double t)
{
    double best = t, bestScore = 0.0;
    for (size_t i = 0; i < a.onsetsSec.size(); ++i)
    {
        const double d = a.onsetsSec[i] - t;
        if (d < -0.12 || d > 0.03)
            continue;
        const double score = (i < a.onsetStrength.size() ? a.onsetStrength[i] : 1.0) * (1.0 - std::abs (d + 0.04) / 0.16);
        if (score > bestScore)
        {
            bestScore = score;
            best = a.onsetsSec[i];
        }
    }
    return best;
}

void FlayrChopProcessor::setCueAtPlayhead (int pad)
{
    if (sample == nullptr || ! juce::isPositiveAndBelow (pad, kNumPads))
        return;
    double t = getPlayhead();
    if (snapUI && sampler.isPreviewing())
        t = liveCueTime (sample->analysis, t);
    auto p = pads[(size_t) pad];
    const bool wasEmpty = ! p.hasCue();
    p.track = -1;
    p.cue = juce::jlimit (0.0, juce::jmax (0.0, sample->lengthSec() - 0.01), t);
    p.end = -1.0;
    // Settings configured on an empty pad (level, pan, filter, ...) stay: only the cue changes.
    setPad (pad, p, wasEmpty ? "Create slice" : "Move cue");
    select (pad, false);
}

void FlayrChopProcessor::createSliceAtPlayhead (int pad)
{
    if (juce::isPositiveAndBelow (pad, kNumPads) && ! pads[(size_t) pad].hasCue())
        setCueAtPlayhead (pad);
}

void FlayrChopProcessor::assignSliceRange (int pad, double start, double end)
{
    if (sample == nullptr || ! juce::isPositiveAndBelow (pad, kNumPads) || pads[(size_t) pad].hasCue()
        || ! std::isfinite (start) || ! std::isfinite (end))
        return;
    const auto length = sample->lengthSec();
    Pad p = pads[(size_t) pad]; // keep whatever was configured on the empty destination
    p.cue = juce::jlimit (0.0, length, start);
    p.end = juce::jlimit (0.0, length, end);
    if (p.end - p.cue < 0.005)
        return;
    setPad (pad, p, "Assign waveform range");
    select (pad, false);
}

bool FlayrChopProcessor::reverseSlices (const std::vector<int>& which)
{
    return toggleSliceFlag (which, &Pad::reverse, "Reverse slices");
}

bool FlayrChopProcessor::allSlicesRepitch() const
{
    bool any = false;
    for (const auto& p : pads)
        if (p.hasCue())
        {
            if (! p.repitch)
                return false;
            any = true;
        }
    return any;
}

bool FlayrChopProcessor::toggleSliceRepitch (const std::vector<int>& which)
{
    return toggleSliceFlag (which, &Pad::repitch, "Change slice speed mode");
}

bool FlayrChopProcessor::toggleSliceFlag (const std::vector<int>& which, bool Pad::* flag, const juce::String& editName)
{
    std::vector<int> eligible;
    bool allEnabled = true;
    for (int i : which)
    {
        if (! juce::isPositiveAndBelow (i, kNumPads) || ! pads[(size_t) i].hasCue())
            continue;
        eligible.push_back (i);
        allEnabled &= pads[(size_t) i].*flag;
    }
    if (eligible.empty())
        return false;

    // A mode toggle is a discrete undo step. Voices latch it when they start.
    lastEditName.clear();
    updatePads (eligible, [flag, allEnabled] (Pad& p) { p.*flag = ! allEnabled; }, editName);
    return true;
}

bool FlayrChopProcessor::transposeSlices (const std::vector<int>& which, int semitones)
{
    if (sample == nullptr || semitones == 0)
        return false;

    const float step = (float) semitones;
    const auto shiftedPitch = [step] (const Pad& p) {
        return juce::jlimit (-Pad::maxKeyShift, Pad::maxKeyShift, p.keyShift + step);
    };
    std::vector<int> eligible;
    for (int i : which)
        if (juce::isPositiveAndBelow (i, kNumPads))
        {
            const auto& p = pads[(size_t) i];
            if (p.hasCue() && shiftedPitch (p) != p.keyShift)
                eligible.push_back (i);
        }
    if (eligible.empty())
        return false;

    updatePads (eligible, [shiftedPitch] (Pad& p) { p.keyShift = shiftedPitch (p); }, "Transpose slices");
    return true;
}

bool FlayrChopProcessor::scaleSliceSpeed (const std::vector<int>& which, double factor)
{
    if (sample == nullptr || ! std::isfinite (factor) || factor <= 0.0 || factor == 1.0)
        return false;
    const auto scaledStretch = [factor] (const Pad& p) { return Pad::stretchForSpeed (p.speed() * factor); };
    std::vector<int> eligible;
    for (int i : which)
        if (juce::isPositiveAndBelow (i, kNumPads))
        {
            const auto& p = pads[(size_t) i];
            if (p.hasCue() && std::abs (scaledStretch (p) - p.stretch) > 1e-4f)
                eligible.push_back (i);
        }
    if (eligible.empty())
        return false;
    updatePads (eligible, [scaledStretch] (Pad& p) { p.stretch = scaledStretch (p); }, "Change slice speed");
    return true;
}

void FlayrChopProcessor::drainCueHits()
{
    const auto scope = cueFifo.read (cueFifo.getNumReady());
    auto apply = [this] (const std::pair<int, float>& hit) {
        if (sample == nullptr || pads[(size_t) hit.first].hasCue())
            return;
        double t = hit.second;
        if (snapUI && sampler.isPreviewing())
            t = liveCueTime (sample->analysis, t);
        Pad p = pads[(size_t) hit.first];
        p.cue = juce::jlimit (0.0, sample->lengthSec() - 0.01, t);
        p.end = -1.0;
        setPad (hit.first, p);
        selection.reset();
        selection.set ((size_t) hit.first);
        selectedPad = hit.first;
        keysPadAudio = hit.first;
    };
    for (int i = 0; i < scope.blockSize1; ++i)
        apply (cueHits[(size_t) (scope.startIndex1 + i)]);
    for (int i = 0; i < scope.blockSize2; ++i)
        apply (cueHits[(size_t) (scope.startIndex2 + i)]);
}

void FlayrChopProcessor::followMidiHit()
{
    // Always taken, so a hit from while the option was off is never applied when it's switched on.
    const int pad = midiHitPad.exchange (-1, std::memory_order_relaxed);
    if (! followMidiUI || ! juce::isPositiveAndBelow (pad, kNumPads))
        return;
    if (pad == selectedPad && selection.count() == 1 && selection.test ((size_t) pad))
        return; // already showing it: no refresh per hit
    select (pad, false);
}

void FlayrChopProcessor::nudge (const std::vector<int>& which, double seconds)
{
    if (sample == nullptr)
        return;
    for (int i : which)
    {
        auto& p = pads[(size_t) i];
        if (! p.hasCue() || p.track != activeTrack)
            continue;
        p.cue = juce::jlimit (0.0, sample->lengthSec() - 0.01, p.cue + seconds);
        if (p.end >= 0.0 && p.end <= p.cue + 0.005)
            p.end = -1.0;
    }
    publishPads();
}

void FlayrChopProcessor::setEnd (int pad, double seconds)
{
    if (sample == nullptr || ! juce::isPositiveAndBelow (pad, kNumPads) || ! pads[(size_t) pad].hasCue() || pads[(size_t) pad].track != activeTrack)
        return;
    auto p = pads[(size_t) pad];
    // Dragging the end handle onto (or before) the start removes the explicit end.
    p.end = seconds > p.cue + 0.005 ? juce::jmin (seconds, sample->lengthSec()) : -1.0;
    setPad (pad, p);
}

void FlayrChopProcessor::deletePads (const std::vector<int>& which)
{
    for (int i : which)
        if (juce::isPositiveAndBelow (i, kNumPads))
            pads[(size_t) i] = Pad {};
    publishPads();
}

void FlayrChopProcessor::movePads (const std::vector<int>& from, int toFirst, bool copy)
{
    if (from.empty())
        return;
    const int base = from.front();
    std::vector<std::pair<int, Pad>> moves;
    for (int f : from)
    {
        const int to = toFirst + (f - base);
        if (! juce::isPositiveAndBelow (to, kNumPads))
            return; // would fall off the end: refuse rather than drop pads
        moves.push_back ({ to, pads[(size_t) f] });
    }
    beginEdit (copy ? "Copy pads" : "Move pads");
    if (! copy)
        for (int f : from)
            pads[(size_t) f] = Pad {};
    selection.reset();
    for (const auto& [to, p] : moves)
    {
        pads[(size_t) to] = p;
        selection.set ((size_t) to);
    }
    selectedPad = moves.front().first;
    publishPads();
}

void FlayrChopProcessor::copyPadsToClipboard (const std::vector<int>& from)
{
    padClipboard.clear();
    int first = kNumPads;
    for (int i : from)
        if (juce::isPositiveAndBelow (i, kNumPads) && pads[(size_t) i].hasCue())
            first = juce::jmin (first, i);
    if (first == kNumPads)
        return;
    for (int i : from)
        if (juce::isPositiveAndBelow (i, kNumPads) && pads[(size_t) i].hasCue())
            padClipboard.push_back ({ i - first, pads[(size_t) i] });
}

bool FlayrChopProcessor::canPastePadsAt (int toFirst) const
{
    if (sample == nullptr || padClipboard.empty() || ! juce::isPositiveAndBelow (toFirst, kNumPads))
        return false;
    const double length = sample->lengthSec();
    for (const auto& [offset, pad] : padClipboard)
        if (toFirst + offset >= kNumPads || ! (pad.cue < length - 0.01)) // cue must still be inside this audio
            return false;
    return true;
}

void FlayrChopProcessor::pastePadsAt (int toFirst)
{
    if (! canPastePadsAt (toFirst))
        return;
    beginEdit ("Paste pads");
    selection.reset();
    for (const auto& [offset, pad] : padClipboard)
    {
        const int dest = toFirst + offset;
        pads[(size_t) dest] = pad;
        if (pads[(size_t) dest].end > sample->lengthSec())
            pads[(size_t) dest].end = -1.0; // an explicit end past this audio falls back to the automatic one
        selection.set ((size_t) dest);
    }
    selectedPad = toFirst + padClipboard.front().first;
    publishPads();
}

int FlayrChopProcessor::firstEmptyPad (int bankHint) const
{
    for (int k = 0; k < kNumBanks; ++k)
    {
        const int b = (bankHint + k) % kNumBanks;
        for (int i = b * kPadsPerBank; i < (b + 1) * kPadsPerBank; ++i)
            if (! pads[(size_t) i].hasCue())
                return i;
    }
    return -1;
}

std::vector<int> FlayrChopProcessor::getSelection() const
{
    std::vector<int> v;
    for (int i = 0; i < kNumPads; ++i)
        if (selection.test ((size_t) i))
            v.push_back (i);
    if (v.empty())
        v.push_back (selectedPad);
    return v;
}

void FlayrChopProcessor::select (int pad, bool additive, bool keepGroup)
{
    if (! juce::isPositiveAndBelow (pad, kNumPads))
        return;
    if (additive)
    {
        if (selection.none())
            selection.set ((size_t) selectedPad);
        selection.flip ((size_t) pad);
        if (selection.none())
            selection.set ((size_t) pad);
    }
    else if (! keepGroup || ! selection.test ((size_t) pad))
    {
        selection.reset();
        selection.set ((size_t) pad);
    }
    if (! keepGroup)
        selectionAnchor = pad; // a plain or ctrl-click starts a new range
    if (selection.test ((size_t) pad))
        selectedPad = pad;
    else if (! selection.test ((size_t) selectedPad))
        for (int i = 0; i < kNumPads; ++i)
            if (selection.test ((size_t) i))
            {
                selectedPad = i;
                break;
            }
    keysPadAudio = selectedPad;
    sendChangeMessage();
}

void FlayrChopProcessor::selectAll (int bankIndex)
{
    const int first = bankIndex < 0 ? 0 : bankIndex * kPadsPerBank;
    const int last = bankIndex < 0 ? kNumPads : (bankIndex + 1) * kPadsPerBank;
    selection.reset();
    for (int i = first; i < last; ++i)
        if (pads[(size_t) i].hasCue())
            selection.set ((size_t) i);
    if (selection.any() && ! selection.test ((size_t) selectedPad))
        for (int i = first; i < last; ++i)
            if (selection.test ((size_t) i))
            {
                selectedPad = i;
                keysPadAudio = i;
                break;
            }
    sendChangeMessage();
}

void FlayrChopProcessor::selectRange (int pad)
{
    if (! juce::isPositiveAndBelow (pad, kNumPads))
        return;
    const int anchor = juce::isPositiveAndBelow (selectionAnchor, kNumPads) ? selectionAnchor : selectedPad;
    selection.reset();
    for (int i = juce::jmin (anchor, pad); i <= juce::jmax (anchor, pad); ++i)
        selection.set ((size_t) i);
    selectedPad = pad;
    keysPadAudio = pad;
    sendChangeMessage();
}

void FlayrChopProcessor::slicerFromPlayhead (int firstPad, int count, double beatsApart)
{
    if (sample == nullptr || sampleBpm <= 0.0)
        return;
    const double step = beatsApart * 60.0 / sampleBpm;
    double t = getPlayhead();
    for (int i = firstPad; i < juce::jmin (kNumPads, firstPad + count); ++i)
    {
        if (pads[(size_t) i].favorite)
            continue;
        Pad p;
        p.cue = t < sample->lengthSec() - 0.01 ? t : -1.0;
        pads[(size_t) i] = p;
        t += step;
    }
    publishPads();
}

void FlayrChopProcessor::randomCues (int firstPad, int count)
{
    if (sample == nullptr)
        return;
    // Random, but on the beat grid like a producer would pick (whole beats, never the same twice).
    const double beat = 60.0 / juce::jmax (20.0, sampleBpm);
    const int beats = juce::jmax (1, (int) ((sample->lengthSec() - sampleFirstBeat) / beat) - 1);
    juce::Random rng;
    std::set<int> used;
    for (int i = firstPad; i < juce::jmin (kNumPads, firstPad + count); ++i)
    {
        if (pads[(size_t) i].favorite)
            continue;
        int b = rng.nextInt (beats);
        for (int tries = 0; used.count (b) != 0 && tries < 50; ++tries)
            b = rng.nextInt (beats);
        used.insert (b);
        Pad p;
        p.cue = juce::jmax (0.0, sampleFirstBeat + b * beat);
        pads[(size_t) i] = p;
    }
    publishPads();
}

void FlayrChopProcessor::keyShiftPad (int sourcePad, int firstPad)
{
    const auto src = pads[(size_t) juce::jlimit (0, kNumPads - 1, sourcePad)];
    if (! src.hasCue())
        return;
    const double end = padEnd (sourcePad);
    for (int i = 0; i < kPadsPerBank && firstPad + i < kNumPads; ++i)
    {
        auto& p = pads[(size_t) (firstPad + i)];
        if (p.favorite && firstPad + i != sourcePad)
            continue;
        p = src;
        p.end = end; // every copy plays the same slice
        p.keyShift = src.keyShift + (float) (i - 7); // pad 8 is the original
    }
    publishPads();
}

//==============================================================================
namespace
{
// Renders one pad through the *same* sampler the plug-in plays with, block by block. That is what
// keeps an exported slice identical to what was auditioned: key shift / time stretch (the pad's own
// render when it is ready), stem mask and levels, reverse, gain, pan, filter and the attack/release
// envelope all come from one implementation, not two.
// Returns the frames written, or a negative value for "nothing to export", "cancelled" and "write failed".
int renderPadOffline (const Rendered& r, const PadTable& t, const PadRenders* pr, const Globals& g, int pad,
                      const std::atomic<bool>& cancel, const std::function<bool (const float*, const float*, int)>& write)
{
    if (! juce::isPositiveAndBelow (pad, kNumPads) || ! t.pads[(size_t) pad].hasCue() || r.length() == 0)
        return -1;
    const auto& p = t.pads[(size_t) pad];
    const double sliceSec = juce::jmax (0.0, t.endSec[(size_t) pad] - p.cue);
    // Allow slow slices to finish while keeping looped or malformed renders bounded.
    const double factor = p.lengthFactor() / std::max (0.01, r.stretched ? r.speed : r.rate);
    const auto cap = (int64_t) ((sliceSec * std::max (2.0, factor) + 5.0) * r.sampleRate);

    chop::Sampler sampler;
    sampler.prepare (r.sampleRate);
    sampler.setVoiceControls (1.0f, 1.0, g.shape); // the envelopes, as heard
    chop::Context c;
    c.rendered = &r;
    c.pads = &t;
    c.padRenders = pr;
    c.g = g;
    c.g.keysMode = false;
    sampler.noteOn (kFirstPadNote + pad, 1.0f, c, 1, pad);

    constexpr int blockSize = 1024;
    std::vector<float> l ((size_t) blockSize), rr ((size_t) blockSize);
    int64_t done = 0;
    while (sampler.activeVoices() > 0 && done < cap)
    {
        if (cancel.load())
            return -2;
        const int n = (int) std::min<int64_t> (blockSize, cap - done);
        std::fill (l.begin(), l.begin() + n, 0.0f);
        std::fill (rr.begin(), rr.begin() + n, 0.0f);
        sampler.render (l.data(), rr.data(), n, c);
        if (! write (l.data(), rr.data(), n))
            return -3;
        done += n;
    }
    return (int) done;
}

bool writeStereoStreamed (const juce::File& f, const Stereo& s, double rate, const std::atomic<bool>& cancel)
{
    WavStream w (f, rate);
    if (! w.isOpen())
        return false;
    constexpr int block = 1 << 16;
    for (int pos = 0; pos < s.size();)
    {
        if (cancel.load())
            return false; // the partial file is removed by WavStream
        const int n = std::min (block, s.size() - pos);
        if (! w.write (s.l.data() + pos, s.r.data() + pos, n))
            return false;
        pos += n;
    }
    return w.finish();
}
} // namespace

juce::File FlayrChopProcessor::exportSlice (int pad, const juce::File& folder)
{
    const auto* r = rendered.get();
    const auto* t = padTable.get();
    if (r == nullptr || t == nullptr || sample == nullptr || ! juce::isPositiveAndBelow (pad, kNumPads)
        || ! pads[(size_t) pad].hasCue())
        return {};

    // Copies: a published snapshot can be retired by a new render while a long export runs. The audio
    // buffers themselves stay alive through their shared pointers.
    const Rendered rv = *r;
    const PadTable tv = *t;
    const auto* prs = padRendered.get();
    const PadRenders pv = prs != nullptr ? *prs : PadRenders {};

    const auto name = juce::File::createLegalFileName (getFileName() + " - " + padName (pad) + " ("
                                                       + analysis::keyName (getTargetKey(), sampleMinor) + " "
                                                       + juce::String (getTargetBpm(), 1) + " BPM).wav");
    folder.createDirectory();
    const auto f = folder.getChildFile (name);
    WavStream w (f, rv.sampleRate);
    if (! w.isOpen())
        return {};
    const int frames = renderPadOffline (rv, tv, prs != nullptr ? &pv : nullptr, readGlobals(), pad, cancelJob,
                                         [&w] (const float* l, const float* rr, int n) { return w.write (l, rr, n); });
    if (frames <= 0 || ! w.finish())
        return {};
    return f;
}

bool FlayrChopProcessor::runExportJob (std::function<bool()> body, const juce::File& folder)
{
    if (busy != Busy::None)
    {
        setStatus ("Wait for the current job to finish, then export again");
        return false;
    }
    busy = Busy::Exporting;
    progress.store (0.0f);
    setStatus ("Exporting...");
    runJob ([this, body = std::move (body), folder] {
        const bool ok = body();
        {
            std::lock_guard<std::mutex> lock (inboxMutex);
            inbox.push_back ([this, ok, folder] {
                busy = Busy::None;
                progress.store (0.0f);
                setStatus (ok ? "Exported to " + folder.getFullPathName() : "Export failed or cancelled");
            });
        }
    });
    return true;
}

bool FlayrChopProcessor::exportAll (const juce::File& folder, bool withStems, bool async)
{
    if (async)
        return runExportJob ([this, folder, withStems] { return exportAll (folder, withStems, false); }, folder);

    const auto* r = rendered.get();
    if (r == nullptr || sample == nullptr)
        return false;
    const Rendered rv = *r;
    folder.createDirectory();
    const auto tag = " (" + juce::String (analysis::keyName (getTargetKey(), sampleMinor)) + " "
                     + juce::String (getTargetBpm(), 1) + " BPM)";
    const int total = withStems ? 1 + juce::jmin ((int) rv.stems.size(), stemNames.size()) : 1;
    int done = 0;
    bool ok = writeStereoStreamed (folder.getChildFile (juce::File::createLegalFileName (getFileName() + tag + ".wav")),
                                   *rv.full, rv.sampleRate, cancelJob);
    progress.store ((float) ++done / (float) total);
    if (withStems)
        for (int s = 0; s < (int) rv.stems.size() && s < stemNames.size(); ++s)
        {
            if (cancelJob.load())
            {
                progress.store (0.0f);
                return false;
            }
            ok = writeStereoStreamed (folder.getChildFile (juce::File::createLegalFileName (getFileName() + " - " + stemNames[s] + tag + ".wav")),
                                      *rv.stems[(size_t) s], rv.sampleRate, cancelJob)
                 && ok;
            progress.store ((float) ++done / (float) total);
        }
    progress.store (0.0f);
    return ok;
}

bool FlayrChopProcessor::exportBank (const juce::File& folder, int bankIndex, bool async)
{
    if (async)
        return runExportJob ([this, folder, bankIndex] { return exportBank (folder, bankIndex, false); }, folder);

    const int first = juce::jlimit (0, kNumBanks - 1, bankIndex) * kPadsPerBank;
    bool any = false;
    for (int i = first; i < first + kPadsPerBank; ++i)
    {
        if (cancelJob.load())
            break;
        progress.store ((float) (i - first) / (float) kPadsPerBank);
        if (pads[(size_t) i].hasCue() && exportSlice (i, folder).existsAsFile())
            any = true;
    }
    progress.store (0.0f);
    return any;
}

//==============================================================================
bool FlayrChopProcessor::saveKit (const juce::File& file, juce::String& error)
{
    if (sample == nullptr)
    {
        error = "Load a track before saving a kit";
        return false;
    }
    juce::ValueTree root ("FlayrChop");
    root.setProperty ("version", JucePlugin_VersionString, nullptr);
    root.setProperty ("kit", 1, nullptr); // marks it as a kit, not a project
    root.appendChild (buildSampleState(), nullptr);
    const auto xml = root.createXml();
    if (xml == nullptr)
    {
        error = "Couldn't build the kit";
        return false;
    }
    file.getParentDirectory().createDirectory();
    // The same binary XML blob a DAW project uses, so loadKit can run it through the hardened parser.
    juce::MemoryBlock blob;
    juce::AudioProcessor::copyXmlToBinary (*xml, blob);
    const auto tmp = file.getSiblingFile (file.getFileName() + ".part");
    if (! tmp.replaceWithData (blob.getData(), blob.getSize()))
    {
        tmp.deleteFile();
        error = "Couldn't write " + file.getFileName();
        return false;
    }
    if (! tmp.moveFileTo (file))
    {
        tmp.deleteFile();
        error = "Couldn't write " + file.getFileName();
        return false;
    }
    setStatus ("Kit saved: " + file.getFileName());
    return true;
}

bool FlayrChopProcessor::loadKit (const juce::File& file, juce::String& error)
{
    if (busy != Busy::None)
    {
        error = "Wait for the current job to finish, then load the kit";
        return false;
    }
    juce::MemoryBlock data;
    if (! file.loadFileAsData (data) || data.getSize() == 0)
    {
        error = "Couldn't read " + file.getFileName();
        return false;
    }
    auto xml = parseState (data.getData(), (int) data.getSize());
    if (xml == nullptr || ! xml->hasTagName ("FlayrChop"))
    {
        error = "That isn't a ChimiChop kit";
        return false;
    }
    const auto root = juce::ValueTree::fromXml (*xml);
    auto rawSample = root.getChildWithName ("Sample").createCopy();
    if (anyLegacyEnvelope (rawSample)) // a kit from 1.3 or earlier: pads unlike today's envelope keep theirs
        migrateLegacyEnvelopes (rawSample, 0.0f, 0.0f,
                                { apvts.getRawParameterValue ("msAttack")->load(), apvts.getRawParameterValue ("msRelease")->load() });
    const auto s = cleanSampleState (rawSample);
    const auto path = s.getProperty ("path").toString();
    if (! s.isValid() || s.getNumChildren() == 0 || path.isEmpty())
    {
        error = "That kit has no pads";
        return false;
    }
    if (! isSafeProjectPath (path) || ! juce::File (path).existsAsFile())
    {
        error = "The kit's source audio is missing: " + juce::File (path).getFileName();
        return false;
    }

    beginEdit ("Load kit");
    // Same audio already loaded: just take the layout (no reload, no re-render of the source).
    if (sample != nullptr && (sampleOriginal.getFullPathName() == path || sample->file.getFullPathName() == path))
    {
        restoreTracks (s);
        applyPadState (s);
        loadNextTrack();
        setStatus ("Kit loaded: " + file.getFileNameWithoutExtension());
        return true;
    }
    // Different audio: reuse the project-restore path so tempo, key and pads land with the sample.
    restoreTracks (s);
    pendingPadState = std::make_unique<juce::ValueTree> (s.createCopy());
    restoreSample (path, s.getProperty ("libraryPath").toString());
    setStatus ("Loading kit: " + file.getFileNameWithoutExtension());
    return true;
}

//==============================================================================
static bool onMessageThread()
{
    const auto* mm = juce::MessageManager::getInstanceWithoutCreating();
    return mm == nullptr || mm->isThisTheMessageThread();
}

// Hosts may save and restore from any thread, but the model (sample, pads, status, the pending
// restore) belongs to the message thread. The message thread keeps a snapshot of it for saves from
// elsewhere; parameters come from the thread-safe apvts.copyState().
void FlayrChopProcessor::refreshStateSnapshot()
{
    auto sampleTree = buildSampleState();
    auto uiTree = buildUiState();
    // Made again only after a change: a full instrument is over 100 KB of text.
    const std::pair<uint64_t, int> wanted { multisampler.getRevision(), multisamplerQuota() };
    auto multisamplerTree = wanted != multisamplerSaved ? multisampler.saveState (wanted.second) : juce::ValueTree();
    std::lock_guard<std::mutex> lock (stateMutex);
    snapshotSample = sampleTree;
    snapshotUi = uiTree;
    if (multisamplerTree.isValid())
    {
        snapshotMultisampler = multisamplerTree;
        multisamplerSaved = wanted;
    }
}

// What parseState would still accept beside the chopper's part: that is well under 48 KB, except for
// its two paths, which may be any length (and up to ten times longer once escaped).
int FlayrChopProcessor::multisamplerQuota() const
{
    int paths = 0;
    const auto add = [&paths] (const juce::String& path) {
        for (auto p = path.getCharPointer(); ! p.isEmpty();)
            if (const auto c = p.getAndAdvance(); c < 127 && c != '&' && c != '<' && c != '>' && c != '"' && c != '\'')
                ++paths;
            else
                paths += 10;
    };
    if (pendingPadState != nullptr)
    {
        add (pendingPadState->getProperty ("path").toString());
        add (pendingPadState->getProperty ("libraryPath").toString());
    }
    else
    {
        add ((sample != nullptr ? sampleOriginal : missingFile).getFullPathName());
        add (sampleLibrary.getFullPathName());
    }
    for (const auto& t : parked)
    {
        add ((t.sample != nullptr ? t.original : t.missing).getFullPathName());
        add (t.library.getFullPathName());
    }
    for (const auto& t : pendingTracks)
    {
        add (t.getProperty ("path").toString());
        add (t.getProperty ("libraryPath").toString());
    }
    return juce::jlimit (0, chop::ms::kStateQuota, kMaxStateBytes - 48 * 1024 - paths);
}

void FlayrChopProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    juce::ValueTree sampleTree, uiTree, multisamplerTree;
    if (onMessageThread())
        refreshStateSnapshot();
    {
        std::lock_guard<std::mutex> lock (stateMutex);
        // Restored from another thread and not applied yet: that state is the project.
        if (pendingState != nullptr)
        {
            destData = *pendingState;
            return;
        }
        sampleTree = snapshotSample.createCopy();
        uiTree = snapshotUi.createCopy();
        multisamplerTree = snapshotMultisampler.createCopy();
    }

    juce::ValueTree root ("FlayrChop");
    root.setProperty ("version", JucePlugin_VersionString, nullptr);
    root.appendChild (apvts.copyState(), nullptr);
    root.appendChild (sampleTree, nullptr);
    root.appendChild (uiTree, nullptr);
    root.appendChild (multisamplerTree, nullptr);
    if (auto xml = root.createXml())
        copyXmlToBinary (*xml, destData);
}

juce::ValueTree FlayrChopProcessor::buildSampleState() const
{
    juce::ValueTree s ("Sample");
    // "path" stays the file the user chose (older versions read only this); "libraryPath" is the copy
    // a sandboxed host can always read (see libraryCopyOf).
    const auto file = sample ? sampleOriginal : missingFile;
    s.setProperty ("path", file.getFullPathName(), nullptr);
    if (sample != nullptr && sampleLibrary != juce::File())
        s.setProperty ("libraryPath", sampleLibrary.getFullPathName(), nullptr);
    s.setProperty ("bpm", sampleBpm, nullptr);
    s.setProperty ("firstBeat", sampleFirstBeat, nullptr);
    s.setProperty ("key", sampleKey, nullptr);
    s.setProperty ("minor", sampleMinor, nullptr);
    s.setProperty ("bpmFromUser", bpmFromUser, nullptr);
    s.setProperty ("keyFromUser", keyFromUser, nullptr);
    s.setProperty ("track", activeTrack, nullptr);
    for (const auto& t : parked)
        s.appendChild (trackState (t), nullptr);
    for (const auto& t : pendingTracks)
        s.appendChild (t.createCopy(), nullptr);
    // Every pad is saved, not only the ones with a cue: an empty pad can still carry a favourite,
    // a mode, a choke group, gain and the rest, and losing that on save was silent data loss.
    for (int i = 0; i < kNumPads; ++i)
    {
        const auto& p = pads[(size_t) i];
        juce::ValueTree t ("Pad");
        t.setProperty ("index", i, nullptr);
        t.setProperty ("cue", p.cue, nullptr);
        t.setProperty ("end", p.end, nullptr);
        t.setProperty ("gain", p.gainDb, nullptr);
        t.setProperty ("pan", p.pan, nullptr);
        t.setProperty ("keyShift", p.keyShift, nullptr);
        t.setProperty ("stretch", p.stretch, nullptr);
        t.setProperty ("repitch", p.repitch, nullptr);
        t.setProperty ("filter", p.filter, nullptr);
        t.setProperty ("favorite", p.favorite, nullptr);
        if (p.ownEnv)
            t.setProperty ("env", envToString (p.env), nullptr);
        if (p.mods != chop::ms::Mods {})
            t.setProperty ("mods", numbersToString (p.mods.values(), chop::ms::Mods {}.values()), nullptr);
        t.setProperty ("mode", (int) p.mode, nullptr);
        t.setProperty ("reverse", p.reverse, nullptr);
        t.setProperty ("choke", p.choke, nullptr);
        if (p.fx != chop::PadFx {})
            t.setProperty ("fx", juce::String (p.fx.toString()), nullptr);
        t.setProperty ("stems", (juce::int64) p.stemMask, nullptr);
        t.setProperty ("note", padNote[(size_t) i], nullptr);
        if (p.hasCue())
            t.setProperty ("track", p.track, nullptr);
        s.appendChild (t, nullptr);
    }
    // A restored project not applied yet (sample missing or still loading) saves as it came in.
    return pendingPadState != nullptr ? pendingPadState->createCopy() : s;
}

juce::ValueTree FlayrChopProcessor::buildUiState() const
{
    juce::ValueTree ui ("UI");
    ui.setProperty ("selected", selectedPad, nullptr);
    ui.setProperty ("bank", bank, nullptr);
    ui.setProperty ("chopMode", chopModeUI, nullptr);
    ui.setProperty ("sequence", sequenceToString (getSequence()), nullptr);
    ui.setProperty ("sequenceRate", sequenceRate.load(), nullptr);
    ui.setProperty ("sequenceGate", (double) sequenceGate.load(), nullptr);
    ui.setProperty ("sequencePreset", sequencePreset.load(), nullptr);
    ui.setProperty ("chopCount", chopCountUI, nullptr);
    ui.setProperty ("snap", snapUI, nullptr);
    ui.setProperty ("followMidi", followMidiUI, nullptr);

    // Appearance is UI state, not an audio parameter: no host automation, no DSP involvement.
    const auto appearance = theme.getSettings();
    ui.setProperty ("hue", (double) appearance.hue, nullptr);
    ui.setProperty ("saturation", (double) appearance.saturation, nullptr);
    ui.setProperty ("contrast", (double) appearance.contrast, nullptr);
    ui.setProperty ("glow", (double) appearance.glow, nullptr);
    ui.setProperty ("multicolour", appearance.multicolour, nullptr);
    return ui;
}

// Project state comes from files anyone can hand out, and JUCE's XmlDocument recurses per element and
// expands <!DOCTYPE>/<!ENTITY> definitions recursively, so a crafted state could exhaust the stack.
// The checks run on exactly the characters XmlDocument would read and only ever over-count:
//  - the envelope as copyXmlToBinary writes it, the declared length (which getXmlFromBinary uses),
//    no NUL inside it (getXmlFromBinary would stop there) and valid UTF-8;
//  - every '<' not followed by '/' counts as an element, wherever it is (attribute values, text,
//    unterminated quotes: nothing changes the count, and nothing ever decrements it), so the total
//    bounds the nesting XmlDocument can reach no matter how it reads the text;
//  - no '<!' at all (DTDs, entities, comments, CDATA), and '<?' only as the leading declaration;
//  - after parsing, the tree's real depth is checked without recursion before ValueTree::fromXml
//    (which recurses too) sees it.
std::unique_ptr<juce::XmlElement> FlayrChopProcessor::parseState (const void* data, int sizeInBytes)
{
    constexpr juce::uint32 magicXmlNumber = 0x21324356; // AudioProcessor::copyXmlToBinary
    if (data == nullptr || sizeInBytes <= 8 || sizeInBytes > kMaxStateBytes)
        return {};
    const auto* bytes = static_cast<const char*> (data);
    if (juce::ByteOrder::littleEndianInt (bytes) != magicXmlNumber)
        return {};
    const auto declared = (juce::int64) juce::ByteOrder::littleEndianInt (bytes + 4);
    if (declared <= 0 || declared > sizeInBytes - 8)
        return {};
    const int length = (int) declared;
    const char* text = bytes + 8;
    if (std::memchr (text, 0, (size_t) length) != nullptr || ! juce::CharPointer_UTF8::isValidString (text, length))
        return {};

    const auto xmlText = juce::String::fromUTF8 (text, length);
    int elements = 0, entities = 0, equals = 0;
    bool atStart = true;
    juce::juce_wchar previous = 0;
    for (auto p = xmlText.getCharPointer();;)
    {
        const auto c = p.getAndAdvance();
        if (c == 0)
            break;
        if (c == '<')
        {
            const auto next = *p;
            if (next == '!' || (next == '?' && ! atStart))
                return {};
            if (next != '/' && next != '?' && ++elements > kMaxStateElements)
                return {};
        }
        // JUCE's parser appends entity by entity and interns every attribute name in a global pool,
        // both slow enough per item that floods of them stall a host: bounded well above any project.
        if ((c == '&' && ++entities > kMaxStateEntities) || (c == '=' && ++equals > kMaxStateAttributes))
            return {};
        // Attributes named "base64:..." are decoded into binary by ValueTree::fromXml, sized by a
        // number in the attribute itself. This version never writes them.
        if (c == 'b' && juce::CharacterFunctions::isWhitespace (previous) && p.compareUpTo (juce::CharPointer_ASCII ("ase64:"), 6) == 0)
            return {};
        previous = c;
        atStart = false;
    }

    auto xml = juce::parseXML (xmlText);
    if (xml == nullptr)
        return {};
    // The limits again on the tree JUCE actually built (the pre-scan above only has to keep the parse
    // itself cheap; this is what ValueTree::fromXml, which recurses, will see): depth, element and
    // attribute counts, and no attribute name with ':' (fromXml decodes "base64:..." names as binary,
    // sized by the value; JUCE reads a name straight after a closing quote, with no space before it).
    int numElements = 0, numAttributes = 0;
    std::vector<std::pair<const juce::XmlElement*, int>> stack { { xml.get(), 1 } };
    while (! stack.empty())
    {
        const auto [e, depth] = stack.back();
        stack.pop_back();
        if (depth > kMaxStateDepth || ++numElements > kMaxStateElements)
            return {};
        for (int i = 0; i < e->getNumAttributes(); ++i)
            if (++numAttributes > kMaxStateAttributes || e->getAttributeName (i).containsChar (':'))
                return {};
        for (const auto* child : e->getChildIterator())
            stack.push_back ({ child, depth + 1 });
    }
    return xml;
}

void FlayrChopProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    // A host calls this with whatever a project file holds: nothing may escape into the host (an
    // allocation failing inside JUCE's XML or ValueTree code would otherwise end the host process).
    try
    {
        restoreState (data, sizeInBytes);
    }
    catch (...)
    {
        if (onMessageThread()) // the status belongs to the message thread
            status = "This project's ChimiChop state couldn't be read";
    }
}

void FlayrChopProcessor::restoreState (const void* data, int sizeInBytes)
{
    auto xml = parseState (data, sizeInBytes); // pure: fine on any thread
    if (xml == nullptr)
        return;
    if (onMessageThread())
    {
        {
            std::lock_guard<std::mutex> lock (stateMutex);
            pendingState.reset();
            ++stateGeneration;
        }
        applyState (*xml);
        return;
    }

    // Another thread: keep the blob (a save before it's applied returns it unchanged) and apply it
    // on the message thread, unless a newer restore or this processor's destruction comes first.
    uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock (stateMutex);
        pendingState = std::make_unique<juce::MemoryBlock> (data, (size_t) sizeInBytes);
        generation = ++stateGeneration;
    }
    std::shared_ptr<const juce::XmlElement> parsed (xml.release());
    juce::MessageManager::callAsync ([this, alive = std::weak_ptr<int> (lifetime), parsed, generation] {
        if (alive.expired())
            return;
        {
            std::lock_guard<std::mutex> lock (stateMutex);
            if (stateGeneration != generation)
                return;
            pendingState.reset();
        }
        try
        {
            applyState (*parsed);
        }
        catch (...) // same as setStateInformation: never into the message loop
        {
            status = "This project's ChimiChop state couldn't be read";
        }
    });
}

// A restored project is kept (and saved back) until its sample loads, and the parameter tree is
// saved back as restored, so both are rebuilt from only what this version reads: one element per pad
// or parameter, known properties, bounded values. Otherwise extra elements or a huge unknown attribute
// in an accepted project could save back into a state the next reopen refuses (losing the project).
namespace
{
constexpr int kMaxPathChars = 32767;  // the longest path any supported OS allows
constexpr int kMaxValueChars = 64;    // numbers and flags

void copyProperties (const juce::ValueTree& from, juce::ValueTree& to, std::initializer_list<const char*> names, int maxChars)
{
    for (auto* name : names)
        if (from.hasProperty (name))
            if (const auto v = from.getProperty (name); v.toString().length() <= maxChars)
                to.setProperty (name, v, nullptr);
}
} // namespace

juce::ValueTree FlayrChopProcessor::cleanSampleState (const juce::ValueTree& s)
{
    if (! s.isValid())
        return {};
    juce::ValueTree out ("Sample");
    copyProperties (s, out, { "path", "libraryPath" }, kMaxPathChars);
    copyProperties (s, out, { "bpm", "firstBeat", "key", "minor", "bpmFromUser", "keyFromUser", "track" }, kMaxValueChars);
    // The other tracks: as many as there can be, with an id each.
    int tracks = 0;
    for (const auto& t : s)
        if (t.hasType ("Track") && tracks < kMaxTracks - 1)
        {
            juce::ValueTree track ("Track");
            copyProperties (t, track, { "path", "libraryPath" }, kMaxPathChars);
            copyProperties (t, track, { "id", "bpm", "firstBeat", "key", "minor", "bpmFromUser", "keyFromUser" }, kMaxValueChars);
            out.appendChild (track, nullptr);
            ++tracks;
        }
    // The same lookup applyLoaded() makes: the first element whose index matches each pad.
    for (int i = 0; i < kNumPads; ++i)
        if (const auto t = s.getChildWithProperty ("index", i); t.isValid() && t.hasType ("Pad"))
        {
            juce::ValueTree pad ("Pad");
            pad.setProperty ("index", i, nullptr);
            copyProperties (t, pad, { "cue", "end", "gain", "pan", "keyShift", "tape", "stretch", "repitch", "filter", "favorite",
                                      "mode", "reverse", "choke", "stems", "note", "track" },
                            kMaxValueChars);
            copyProperties (t, pad, { "fx" }, 400); // a pad's whole EQ / effects strip in one string
            copyProperties (t, pad, { "env", "mods" }, 400); // and its envelopes, LFO and random
            out.appendChild (pad, nullptr);
        }
    return out;
}

juce::ValueTree FlayrChopProcessor::cleanParameterState (const juce::ValueTree& params) const
{
    if (! params.isValid())
        return {};
    juce::ValueTree out (params.getType());
    std::set<juce::String> seen;
    for (const auto& child : params)
    {
        const auto id = child.getProperty ("id").toString();
        if (child.hasType ("PARAM") && apvts.getParameter (id) != nullptr && seen.insert (id).second)
        {
            juce::ValueTree p ("PARAM");
            p.setProperty ("id", id, nullptr);
            copyProperties (child, p, { "value" }, kMaxValueChars);
            out.appendChild (p, nullptr);
        }
    }
    return out;
}

void FlayrChopProcessor::applyState (const juce::XmlElement& xml)
{
    const auto root = juce::ValueTree::fromXml (xml);
    if (! root.hasType ("FlayrChop"))
        return;

    // Whatever this project holds, and whatever happens below, it starts on the chopper with an empty
    // multisampler. That includes every project from before there was one.
    multisampler.restoreState ({});

    const auto rawParams = root.getChildWithName (apvts.state.getType());
    const auto params = cleanParameterState (rawParams);
    if (params.isValid())
    {
        apvts.replaceState (params);
        // value="nan" (or inf) survives the parameter's range clamp; put such parameters back to default.
        for (auto* param : getParameters())
            if (auto* ranged = dynamic_cast<juce::RangedAudioParameter*> (param))
                if (const auto* raw = apvts.getRawParameterValue (ranged->getParameterID());
                    ! std::isfinite (ranged->getValue()) || (raw != nullptr && ! std::isfinite (raw->load())))
                    ranged->setValueNotifyingHost (ranged->getDefaultValue());
    }

    const auto ui = root.getChildWithName ("UI");
    selectedPad = juce::jlimit (0, kNumPads - 1, (int) ui.getProperty ("selected", 0));
    bank = juce::jlimit (0, kNumBanks - 1, (int) ui.getProperty ("bank", 0));
    chopModeUI = juce::jlimit (0, 7, (int) ui.getProperty ("chopMode", 0)); // the menu has 8 modes
    chopCountUI = juce::jlimit (4, 64, (int) ui.getProperty ("chopCount", 16));
    snapUI = ui.getProperty ("snap", true);
    // FOLLOW is off by default since 1.4: a playing pattern kept moving the selection off the pad being
    // edited. Before that it was on by default, so what older projects saved is that default, not a
    // choice: they open with it off too.
    {
        juce::StringArray v;
        v.addTokens (root.getProperty ("version").toString(), ".", "");
        const bool fromBefore14 = v[0].getIntValue() < 1 || (v[0].getIntValue() == 1 && v[1].getIntValue() < 4);
        followMidiUI = ! fromBefore14 && (bool) ui.getProperty ("followMidi", false);
    }
    const auto stepsText = ui.getProperty ("sequence").toString();
    if (stepsText.isNotEmpty())
    {
        setSequence (sequenceFromString (stepsText));
        sequencePreset.store (juce::jlimit (-1, (int) chop::builtInPatterns().size() - 1, (int) ui.getProperty ("sequencePreset", -1)));
    }
    else
    {
        // Projects from before the row: the pattern they had, on the pads they had.
        std::vector<int> savedPads;
        for (auto pad : root.getChildWithName ("Sample"))
            if ((double) pad.getProperty ("cue", -1.0) >= 0.0)
                savedPads.push_back ((int) pad.getProperty ("index", 0));
        setSequence (chop::presetSequence ((int) ui.getProperty ("pattern", 0), savedPads));
        sequencePreset.store (juce::jlimit (0, (int) chop::builtInPatterns().size() - 1, (int) ui.getProperty ("pattern", 0)));
    }
    setSequenceRate ((int) ui.getProperty ("sequenceRate", ui.getProperty ("patternRate", 1)));
    {
        const double g = (double) ui.getProperty ("sequenceGate", ui.getProperty ("patternGate", 0.8));
        setSequenceGate (std::isfinite (g) ? (float) g : 0.8f);
    }

    // Projects saved before the appearance controls existed keep the stock palette.
    ui::ThemeSettings appearance;
    readAppearance (ui, "hue", ui::ThemeSettings::hueMin, ui::ThemeSettings::hueMax, appearance.hue);
    readAppearance (ui, "saturation", ui::ThemeSettings::saturationMin, ui::ThemeSettings::saturationMax,
                    appearance.saturation);
    readAppearance (ui, "contrast", ui::ThemeSettings::contrastMin, ui::ThemeSettings::contrastMax,
                    appearance.contrast);
    readAppearance (ui, "glow", ui::ThemeSettings::glowMin, ui::ThemeSettings::glowMax, appearance.glow);
    appearance.multicolour = (bool) ui.getProperty ("multicolour", true);
    theme.setSettings (appearance);

    // Projects from 1.3 and earlier: their envelopes and velocity sensitivity, in today's controls.
    auto rawSample = root.getChildWithName ("Sample").createCopy();
    {
        auto oldParam = [&] (const char* id, float& out) {
            const auto c = rawParams.getChildWithProperty ("id", id);
            const auto v = (float) (double) c.getProperty ("value");
            if (! c.hasType ("PARAM") || ! std::isfinite (v))
                return false;
            out = v;
            return true;
        };
        auto setParam = [&] (const char* id, float value) {
            if (auto* prm = apvts.getParameter (id))
                prm->setValueNotifyingHost (prm->convertTo0to1 (value));
        };
        const bool newer = rawParams.getChildWithProperty ("id", "msAttack").isValid();
        float globalAttack = 0.0f, globalRelease = 0.0f, velocity = 0.0f;
        const bool oldOffsets = oldParam ("attack", globalAttack) | oldParam ("release", globalRelease);
        globalAttack = juce::jlimit (0.0f, 1000.0f, globalAttack);
        globalRelease = juce::jlimit (0.0f, 2000.0f, globalRelease);
        if (oldParam ("velocity", velocity) && ! rawParams.getChildWithProperty ("id", "msVelocity").isValid())
            setParam ("msVelocity", juce::jlimit (0.0f, 100.0f, velocity));
        if (oldOffsets || anyLegacyEnvelope (rawSample))
        {
            LegacyAmp instrument;
            if (newer)
            {
                instrument.attack = apvts.getRawParameterValue ("msAttack")->load();
                instrument.release = apvts.getRawParameterValue ("msRelease")->load();
            }
            else
            {
                instrument = commonLegacyAmp (rawSample, globalAttack, globalRelease);
                setParam ("msAttack", instrument.attack);
                setParam ("msRelease", instrument.release);
            }
            migrateLegacyEnvelopes (rawSample, globalAttack, globalRelease, instrument);
        }
    }

    const auto s = cleanSampleState (rawSample);
    const auto path = s.getProperty ("path").toString();
    restoreTracks (s);
    if (s.isValid() && path.isNotEmpty())
    {
        // Kept until the sample loads, so a relink (or a save meanwhile) restores the project as it was.
        pendingPadState = std::make_unique<juce::ValueTree> (s.createCopy());
        restoreSample (path, s.getProperty ("libraryPath").toString());
    }
    else
        loadNextTrack();
    // Last, and it never throws: damage here can't keep the chopper from opening.
    multisampler.restoreState (root.getChildWithName (chop::ms::kStateTag));
    refreshStateSnapshot();
    sendChangeMessage(); // an open editor repaints with the restored appearance
}

juce::AudioProcessorEditor* FlayrChopProcessor::createEditor() { return new FlayrChopEditor (*this); }

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new FlayrChopProcessor(); }
