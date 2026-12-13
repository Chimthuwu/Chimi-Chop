// Engine tests: HQ Stretch accuracy, the draft/final renders, and pad playback.
#include "../Source/Renderer.cpp"

#include <chrono>
#include <cstdio>
#include <thread>

using namespace chop;

static int failures = 0;
#define CHECK(cond, ...)                                    \
    do {                                                    \
        if (! (cond)) {                                     \
            ++failures;                                     \
            std::printf ("FAIL %s:%d: ", __FILE__, __LINE__); \
            std::printf (__VA_ARGS__);                      \
            std::printf ("\n");                             \
        }                                                   \
    } while (0)

static constexpr double kSr = 48000.0;
static constexpr double kPi = 3.14159265358979323846;

static StereoPtr tone (double hz, double seconds, double amp = 0.3)
{
    auto s = std::make_shared<Stereo>();
    s->resize ((int) (seconds * kSr));
    for (int i = 0; i < s->size(); ++i)
        s->l[(size_t) i] = s->r[(size_t) i] = (float) (amp * std::sin (2 * kPi * hz * i / kSr));
    return s;
}

// Frequency by zero crossings over the middle of a buffer.
static double frequency (const std::vector<float>& x, int from, int to)
{
    int crossings = 0, first = -1, last = -1;
    for (int i = std::max (1, from); i < to; ++i)
        if (x[(size_t) i - 1] <= 0.0f && x[(size_t) i] > 0.0f)
        {
            ++crossings;
            if (first < 0) first = i;
            last = i;
        }
    return crossings > 1 ? (crossings - 1) * kSr / (last - first) : 0.0;
}

static double rms (const std::vector<float>& x, int from, int to)
{
    double e = 0;
    for (int i = from; i < to; ++i)
        e += (double) x[(size_t) i] * x[(size_t) i];
    return std::sqrt (e / std::max (1, to - from));
}

static void testStretchAccuracy()
{
    const auto in = tone (440.0, 6.0);
    for (float semis : { -7.0f, 3.0f, 12.0f })
        for (double speed : { 0.8, 1.0, 1.25 })
        {
            Stereo out;
            const int len = (int) std::llround (in->size() / speed);
            stretchBuffer (*in, out, len, kSr, semis, false);
            CHECK (out.size() == len, "length %d != %d", out.size(), len);
            const double f = frequency (out.l, len / 4, 3 * len / 4);
            const double want = 440.0 * std::pow (2.0, semis / 12.0);
            CHECK (std::abs (f - want) / want < 0.003, "semis %.0f speed %.2f: %.2f Hz, want %.2f", semis, speed, f, want);
            const double level = rms (out.l, len / 4, 3 * len / 4);
            CHECK (std::abs (level - 0.3 / std::sqrt (2.0)) < 0.04, "level %.3f", level);
        }
}

static void testChunkedMatchesFull()
{
    // 40 s of a chord: the parallel draft must sound like the full render (same pitch, level, length,
    // no holes at the seams).
    auto in = std::make_shared<Stereo>();
    in->resize ((int) (40 * kSr));
    for (int i = 0; i < in->size(); ++i)
    {
        const double t = i / kSr;
        const float v = (float) (0.15 * std::sin (2 * kPi * 220 * t) + 0.1 * std::sin (2 * kPi * 277.18 * t)
                                 + 0.1 * std::sin (2 * kPi * 329.63 * t));
        in->l[(size_t) i] = in->r[(size_t) i] = v;
    }
    const int len = (int) std::llround (in->size() / 1.1);
    Stereo full, draft;
    auto t0 = std::chrono::steady_clock::now();
    stretchBuffer (*in, full, len, kSr, 2.0f, false);
    auto t1 = std::chrono::steady_clock::now();
    stretchBufferChunked (*in, draft, len, kSr, 2.0f, false);
    auto t2 = std::chrono::steady_clock::now();
    std::printf ("40 s stereo: full %.2f s, draft %.2f s\n", std::chrono::duration<double> (t1 - t0).count(),
                 std::chrono::duration<double> (t2 - t1).count());
    CHECK (draft.size() == len, "draft length");
    // Level in 50 ms windows never collapses (a seam hole or doubled overlap would show up here).
    const double ref = rms (full.l, len / 4, 3 * len / 4);
    const int win = (int) (0.05 * kSr);
    double worst = 1.0;
    for (int a = win * 4; a + win < len - win * 4; a += win / 2)
        worst = std::min (worst, rms (draft.l, a, a + win) / ref);
    CHECK (worst > 0.6, "draft level dips to %.2f of the full render", worst);
}

static void testRendererPublishes()
{
    Published<Rendered> rendered;
    Published<KeysRender> keys;
    Published<PadRenders> padRenders;
    Renderer r (rendered, keys, padRenders);

    auto src = std::make_shared<Source>();
    src->id = 1;
    src->sampleRate = kSr;
    src->full = tone (440.0, 30.0);
    RenderSettings s;
    s.source = src;
    s.speed = 1.2;
    s.semis = -2.0f;
    r.request (s);
    auto t0 = std::chrono::steady_clock::now();
    bool sawDraft = false;
    while (r.busy || rendered.get() == nullptr || rendered.get()->draft)
    {
        r.request (s); // the plug-in re-requests every UI tick; that must not restart the render
        if (auto* cur = rendered.get(); cur != nullptr && cur->draft && ! sawDraft)
        {
            sawDraft = true;
            std::printf ("30 s draft after %.2f s\n", std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count());
        }
        std::this_thread::sleep_for (std::chrono::milliseconds (5));
    }
    std::printf ("30 s final after %.2f s\n", std::chrono::duration<double> (std::chrono::steady_clock::now() - t0).count());
    const auto* cur = rendered.get();
    CHECK (cur != nullptr && ! cur->draft && cur->stretched, "final render");
    CHECK (cur->length() == (int) std::llround (30 * kSr / 1.2), "rendered length %d", cur->length());
    CHECK (std::abs (cur->positionsPerSecond - kSr / 1.2) < 1e-6, "positions per second");

    // Keys mode slice.
    KeysSettings k;
    k.pad = 3;
    k.startSec = 2.0;
    k.endSec = 4.0;
    r.requestKeys (k);
    while (r.busy)
        std::this_thread::sleep_for (std::chrono::milliseconds (5));
    const auto* kr = keys.get();
    CHECK (kr != nullptr && kr->pad == 3 && kr->renderedGen == cur->gen, "keys render");
    if (kr != nullptr)
    {
        const auto& up = *kr->notes[(size_t) (kKeysRange + 5)];
        const double f = frequency (up.l, up.size() / 4, 3 * up.size() / 4);
        const double want = 440.0 * std::pow (2.0, (5 - 2) / 12.0);
        CHECK (std::abs (f - want) / want < 0.004, "keys +5 on top of -2: %.2f Hz, want %.2f", f, want);
        CHECK (std::abs (up.size() - 2.0 * kSr / 1.2) < 2, "keys slice length %d", up.size());
    }

    // Tape mode: no processing, speed and pitch move together.
    s.hqStretch = false;
    r.request (s);
    while (r.busy)
        std::this_thread::sleep_for (std::chrono::milliseconds (5));
    cur = rendered.get();
    CHECK (! cur->stretched && cur->full == src->full, "tape mode plays the source");
    CHECK (std::abs (cur->rate - 1.2 * std::pow (2.0, -2.0 / 12.0)) < 1e-9, "tape rate %.4f", cur->rate);

    rendered.setOldestInUse (cur->gen);
    rendered.collect();
    CHECK (rendered.count() == 1, "old renders freed (%zu left)", rendered.count());
}

static void testPads()
{
    Published<Rendered> rendered;
    auto r = std::make_unique<Rendered>();
    // Four 0.5 s tones at different pitches = four slices.
    auto buf = std::make_shared<Stereo>();
    buf->resize ((int) (2.0 * kSr));
    const double hz[] = { 200, 300, 400, 500 };
    for (int i = 0; i < buf->size(); ++i)
        buf->l[(size_t) i] = buf->r[(size_t) i] = (float) (0.3 * std::sin (2 * kPi * hz[i / (int) (0.5 * kSr)] * i / kSr));
    r->full = buf;
    r->positionsPerSecond = kSr;
    rendered.publish (std::move (r));

    PadTable t;
    for (int i = 0; i < 4; ++i)
    {
        t.pads[(size_t) i].cue = 0.5 * i;
        t.pads[(size_t) i].mode = PadMode::Trigger; // this test is about one-shot playback; new pads default to Gate
    }
    resolveEnds (t, 2.0);
    CHECK (std::abs (t.endSec[0] - 0.5) < 1e-9 && std::abs (t.endSec[3] - 2.0) < 1e-9, "ends resolve to the next cue");

    Sampler smp;
    smp.prepare (kSr);
    Context c;
    c.rendered = rendered.get();
    c.pads = &t;
    c.g.velocity = 0.0f;

    // Pad 3 (note 38) plays the 400 Hz slice for 0.5 s then stops by itself.
    std::vector<float> l ((size_t) kSr), rr ((size_t) kSr);
    smp.noteOn (kFirstPadNote + 2, 1.0f, c);
    smp.noteOff (kFirstPadNote + 2); // Trigger mode ignores the release
    smp.render (l.data(), rr.data(), (int) kSr, c);
    const double f = frequency (l, 1000, (int) (0.45 * kSr));
    CHECK (std::abs (f - 400.0) < 2.0, "pad 3 plays 400 Hz, got %.1f", f);
    CHECK (rms (l, (int) (0.52 * kSr), (int) kSr) < 1e-6, "slice stops at its end");
    CHECK (smp.activeVoices() == 0, "voice freed");

    // Mono: a second pad cuts the first within a few ms.
    std::fill (l.begin(), l.end(), 0.0f);
    std::fill (rr.begin(), rr.end(), 0.0f);
    smp.noteOn (kFirstPadNote, 1.0f, c);
    smp.render (l.data(), rr.data(), 4800, c);
    smp.noteOn (kFirstPadNote + 3, 1.0f, c);
    smp.render (l.data() + 4800, rr.data() + 4800, 4800, c);
    const double f2 = frequency (l, 4800 + 600, 9600);
    CHECK (std::abs (f2 - 500.0) < 3.0, "mono choke: only pad 4 after the cut, got %.1f Hz", f2);

    // Gate + reverse: plays backwards while held, fades on release.
    t.pads[1].mode = PadMode::Gate;
    t.pads[1].reverse = true;
    smp.prepare (kSr);
    std::fill (l.begin(), l.end(), 0.0f);
    smp.noteOn (kFirstPadNote + 1, 1.0f, c);
    smp.render (l.data(), rr.data(), 4800, c);
    smp.noteOff (kFirstPadNote + 1);
    smp.render (l.data() + 4800, rr.data() + 4800, 9600, c);
    CHECK (std::abs (frequency (l, 100, 4700) - 300.0) < 3.0, "reverse slice pitch");
    CHECK (rms (l, 4800 + 4000, 4800 + 9600) < 1e-6, "gate released");

    // Empty pads do nothing.
    smp.noteOn (kFirstPadNote + 20, 1.0f, c);
    CHECK (smp.activeVoices() == 0, "empty pad stays silent");
}

static void testRepitchSpeed()
{
    Rendered r;
    r.full = tone (220.0, 2.0);
    r.positionsPerSecond = kSr;
    PadTable pads;
    auto& pad = pads.pads[0];
    pad.cue = 0.25;
    pad.end = 1.25;
    pad.repitch = true;
    resolveEnds (pads, 2.0);

    Context c;
    c.pads = &pads;
    c.rendered = &r;
    c.g.velocity = 0.0f;

    for (const double speed : { 2.0, 0.5 })
    {
        pad.stretch = Pad::stretchForSpeed (speed);
        CHECK (! pad.needsRender(), "neutral Repitch uses the existing buffer");
        Sampler sampler;
        sampler.prepare (kSr);
        const int duration = (int) (kSr / speed);
        const int n = duration + 1024;
        std::vector<float> left ((size_t) n), right ((size_t) n);
        sampler.noteOn (kFirstPadNote, 1.0f, c);
        sampler.render (left.data(), right.data(), n, c);
        const auto measured = frequency (left, 200, duration - 200);
        CHECK (std::abs (measured - 220.0 * speed) < 1.0, "Repitch at %.2fx played %.2f Hz", speed, measured);
        CHECK (rms (left, duration - 4096, duration - 1024) > 0.1
               && rms (left, duration + 2, n) < 1e-6 && sampler.activeVoices() == 0,
               "Repitch at %.2fx plays exactly to the slice boundary", speed);
    }
}

static void testReverseBoundaries()
{
    auto audio = std::make_shared<Stereo> (*tone (200.0, 0.1));
    // Only the neighbouring material has energy. A reverse fractional read must stay silent.
    const int a = 240, b = 420;
    for (int i = a + 1; i <= b; ++i)
        audio->l[(size_t) i] = audio->r[(size_t) i] = 0.0f;
    Rendered rendered;
    rendered.full = audio;
    rendered.positionsPerSecond = kSr;
    rendered.rate = 1.7;

    PadTable pads;
    pads.pads[0].cue = (a + 0.25) / kSr;
    pads.pads[0].end = (b + 0.8) / kSr;
    pads.pads[0].reverse = true;
    pads.pads[0].mode = PadMode::Loop;
    resolveEnds (pads, 0.1);

    Sampler sampler;
    sampler.prepare (kSr);
    Context c;
    c.pads = &pads;
    c.rendered = &rendered;
    float left[512] {}, right[512] {};
    sampler.noteOn (kFirstPadNote, 1.0f, c);
    sampler.render (left, right, 512, c);
    CHECK (sampler.activeVoices() == 1, "reverse loop continues after several wraps");
    for (float frame : left)
        if (std::abs (frame) > 1e-7f)
        {
            CHECK (false, "reverse interpolation read outside the slice");
            break;
        }
    sampler.noteOff (kFirstPadNote);
    for (int b = 0; b < 8; ++b) // it loops on through the instrument's release
        sampler.render (left, right, 512, c);
    CHECK (sampler.activeVoices() == 0, "reverse loop releases");
}

// Note identity is channel + note, and CC64 sustains until the pedal comes up (audit #6, #7).
static void testNoteIdentityAndSustain()
{
    Published<Rendered> rendered;
    auto r = std::make_unique<Rendered>();
    r->full = tone (300.0, 2.0, 0.3);
    r->positionsPerSecond = kSr;
    rendered.publish (std::move (r));

    PadTable t;
    t.pads[0].cue = 0.0;
    t.pads[0].mode = PadMode::Gate; // so a note-off releases it
    t.pads[0].ownEnv = true; t.pads[0].env.amp.releaseMs = 1.0f;
    resolveEnds (t, 2.0);

    Sampler smp;
    smp.prepare (kSr);
    Context c;
    c.rendered = rendered.get();
    c.pads = &t;
    c.g.velocity = 0.0f;

    std::vector<float> l ((size_t) kSr), rr ((size_t) kSr);
    const int note = kFirstPadNote;
    auto render = [&] (int n) {
        std::fill (l.begin(), l.begin() + n, 0.0f);
        std::fill (rr.begin(), rr.begin() + n, 0.0f);
        smp.render (l.data(), rr.data(), n, c);
    };

    // The same note on two channels: releasing one leaves the other ringing.
    smp.noteOn (note, 1.0f, c, 1);
    smp.noteOn (note, 1.0f, c, 2);
    CHECK (smp.activeVoices() == 2, "two channels, %d voices", smp.activeVoices());
    render (4800);
    smp.noteOff (note, 1);
    render (9600);
    CHECK (smp.activeVoices() == 1, "channel 2's note-off released channel 1's voice (%d left)", smp.activeVoices());
    CHECK (rms (l, 4800, 9600) > 0.01, "channel 2 still sounding, rms %.4f", rms (l, 4800, 9600));

    // All-notes-off only obeys the channel it was sent on.
    smp.allNotesOff (1);
    render (9600);
    CHECK (rms (l, 0, 9600) > 0.01, "all-notes-off on channel 1 silenced channel 2");
    smp.noteOff (note, 2);
    render (4800);
    CHECK (smp.activeVoices() == 0, "both voices released (%d left)", smp.activeVoices());

    // Sustain holds a note after its note-off, and releases it when the pedal comes up.
    smp.prepare (kSr);
    smp.noteOn (note, 1.0f, c, 1);
    smp.setSustain (true);
    smp.noteOff (note, 1);
    render (9600);
    CHECK (smp.activeVoices() == 1 && rms (l, 4800, 9600) > 0.01, "the pedal should hold the note");
    smp.setSustain (false);
    render (4800);
    CHECK (smp.activeVoices() == 0, "pedal up should release (%d left)", smp.activeVoices());

    // Host tail reporting: nothing ringing reports nothing, a one-shot reports what is left.
    CHECK (std::abs (smp.tailSeconds()) < 1e-9, "idle tail %.3f", smp.tailSeconds());
    smp.noteOn (note, 1.0f, c, 1);
    const double tail = smp.tailSeconds();
    CHECK (tail > 1.0 && tail < 2.5, "tail estimate %.3f s for a 2 s gate pad", tail);
}

static void testStemsAndKeys()
{
    // Two stems: 300 Hz "bass" and 1200 Hz "vocals". The full mix has both.
    auto bass = tone (300.0, 2.0, 0.2), vox = tone (1200.0, 2.0, 0.2);
    auto full = std::make_shared<Stereo>();
    full->resize (bass->size());
    for (int i = 0; i < full->size(); ++i)
        full->l[(size_t) i] = full->r[(size_t) i] = bass->l[(size_t) i] + vox->l[(size_t) i];

    Published<Rendered> rendered;
    auto r = std::make_unique<Rendered>();
    r->full = full;
    r->stems = { bass, vox };
    r->positionsPerSecond = kSr;
    rendered.publish (std::move (r));

    PadTable t;
    t.pads[0].cue = 0.0;
    t.pads[0].stemMask = 0b10; // vocals only
    t.pads[1].cue = 1.0;
    resolveEnds (t, 2.0);

    Sampler smp;
    smp.prepare (kSr);
    Context c;
    c.rendered = rendered.get();
    c.pads = &t;
    c.g.velocity = 0.0f;
    c.g.numStems = 2;

    std::vector<float> l (24000), rr (24000);
    smp.noteOn (kFirstPadNote, 1.0f, c);
    smp.render (l.data(), rr.data(), 24000, c);
    CHECK (std::abs (frequency (l, 1000, 20000) - 1200.0) < 5.0, "vocals-only pad plays only the vocal stem (%.1f Hz)",
           frequency (l, 1000, 20000));

    // Global stem level applies too: muting vocals silences that pad.
    smp.prepare (kSr);
    std::fill (l.begin(), l.end(), 0.0f);
    c.g.stemGain[1] = 0.0f;
    smp.noteOn (kFirstPadNote, 1.0f, c);
    smp.render (l.data(), rr.data(), 24000, c);
    CHECK (rms (l, 0, 24000) < 1e-6, "muted stem is silent");
    c.g.stemGain[1] = 1.0f;

    // Keys mode: note 67 (C3 + 7) plays the +7 render of the selected pad, same length.
    auto keys = std::make_unique<KeysRender>();
    keys->renderedGen = c.rendered->gen;
    keys->pad = 1;
    keys->startPos = kSr;
    keys->endPos = 2 * kSr;
    for (int k = 0; k < 2 * kKeysRange + 1; ++k)
        keys->notes[(size_t) k] = tone (100.0 + 10.0 * k, 1.0);
    Published<KeysRender> keysPub;
    keysPub.publish (std::move (keys));
    c.keys = keysPub.get();
    c.g.keysMode = true;
    c.g.keysPad = 1;
    smp.prepare (kSr);
    std::vector<float> kl ((size_t) kSr), kr ((size_t) kSr);
    smp.noteOn (kKeysRootNote + 7, 1.0f, c);
    smp.render (kl.data(), kr.data(), (int) kSr, c);
    const double want = 100.0 + 10.0 * (kKeysRange + 7);
    CHECK (std::abs (frequency (kl, 1000, 40000) - want) < 2.0, "keys note +7 plays its render (%.1f Hz, want %.1f)",
           frequency (kl, 1000, 40000), want);
    // The playhead maps back into the source.
    CHECK (smp.views[0].sourceSec.load() > 1.0f || smp.activeVoices() == 0, "keys playhead inside the pad's slice");
}

static void testPreviewAndPadRenders()
{
    Published<Rendered> rendered;
    Published<KeysRender> keys;
    Published<PadRenders> padRenders;
    Renderer r (rendered, keys, padRenders);
    auto src = std::make_shared<Source>();
    src->id = 7;
    src->sampleRate = kSr;
    src->full = tone (440.0, 8.0);
    RenderSettings s;
    s.source = src;
    r.request (s);
    while (r.busy || rendered.get() == nullptr)
        std::this_thread::sleep_for (std::chrono::milliseconds (5));

    // The track preview plays from where it's asked and moves along.
    Sampler smp;
    smp.prepare (kSr);
    PadTable t;
    t.pads[0].cue = 2.0;
    t.pads[0].keyShift = 5.0f;
    t.pads[0].stretch = 100.0f; // twice as long
    t.pads[1].cue = 3.0;
    t.pads[1].filter = -0.9f; // dark low-pass
    resolveEnds (t, 8.0);
    Context c;
    c.rendered = rendered.get();
    c.pads = &t;
    c.g.velocity = 0.0f;
    smp.startPreview (1.5, c);
    std::vector<float> l (24000), rr (24000);
    smp.render (l.data(), rr.data(), 24000, c);
    CHECK (smp.isPreviewing() && std::abs (smp.previewSourceSec() - 2.0) < 0.01, "preview at %.3f s", smp.previewSourceSec());
    CHECK (std::abs (frequency (l, 2000, 22000) - 440.0) < 2.0, "preview pitch");
    smp.stopPreview();
    std::fill (l.begin(), l.end(), 0.0f);
    smp.render (l.data(), rr.data(), 24000, c);
    CHECK (! smp.isPreviewing() && rms (l, 2000, 24000) < 1e-6, "preview stops");

    // PLAY cuts a pad still ringing (a slice to the end of the song must not double the track),
    // STOP silences pads too, and in mono a pad hit stops the transport.
    {
        PadTable lone;
        lone.pads[0].cue = 1.0; // only cue: plays to the end of the track
        resolveEnds (lone, 8.0);
        Context lc = c;
        lc.pads = &lone;
        lc.g.mono = false;
        Sampler m;
        m.prepare (kSr);
        m.noteOn (kFirstPadNote, 1.0f, lc);
        m.render (l.data(), rr.data(), 4800, lc);
        m.startTransport (4.0, lc);
        for (int b = 0; b < 4; ++b)
            m.render (l.data(), rr.data(), 4800, lc);
        CHECK (m.isPreviewing() && m.activeVoices() == 0, "PLAY cuts ringing pads (%d left)", m.activeVoices());
        m.noteOn (kFirstPadNote, 1.0f, lc); // poly: layers over the transport
        m.render (l.data(), rr.data(), 4800, lc);
        CHECK (m.isPreviewing() && m.activeVoices() == 1, "poly pad plays over the transport");
        m.stopTransport();
        for (int b = 0; b < 4; ++b)
            m.render (l.data(), rr.data(), 4800, lc);
        CHECK (! m.isPreviewing() && m.activeVoices() == 0, "STOP silences pads too");
        lc.g.mono = true;
        m.startTransport (4.0, lc);
        m.render (l.data(), rr.data(), 4800, lc);
        m.noteOn (kFirstPadNote, 1.0f, lc);
        for (int b = 0; b < 4; ++b)
            m.render (l.data(), rr.data(), 4800, lc);
        CHECK (! m.isPreviewing() && m.activeVoices() == 1, "mono pad takes over from the transport");
    }

    // A pad with its own key shift and stretch gets its own render: +5 st, twice as long.
    PadJob j;
    j.pad = 0;
    j.startSec = 2.0;
    j.endSec = 3.0;
    j.keyShift = 5.0f;
    j.stretch = 100.0f;
    r.requestPads ({ j });
    while (r.busy)
        std::this_thread::sleep_for (std::chrono::milliseconds (5));
    const auto* pr = padRenders.get();
    CHECK (pr != nullptr && pr->pads[0].matches (t.pads[0], t.endSec[0], c.rendered->gen), "pad render published and matching");
    c.padRenders = pr;
    smp.prepare (kSr);
    std::vector<float> pl ((size_t) (3 * kSr)), pr2 ((size_t) (3 * kSr));
    smp.noteOn (kFirstPadNote, 1.0f, c);
    smp.render (pl.data(), pr2.data(), (int) pl.size(), c);
    const double want = 440.0 * std::pow (2.0, 5.0 / 12.0);
    CHECK (std::abs (frequency (pl, 2000, (int) (1.8 * kSr)) - want) < 3.0, "pad key shift %.1f Hz, want %.1f",
           frequency (pl, 2000, (int) (1.8 * kSr)), want);
    CHECK (rms (pl, (int) (1.8 * kSr), (int) (1.95 * kSr)) > 0.1 && rms (pl, (int) (2.05 * kSr), (int) (3 * kSr)) < 1e-6,
           "pad stretched to 2 s");

    // Per-pad low-pass darkens a bright tone.
    auto bright = std::make_shared<Stereo>();
    bright->resize ((int) (8 * kSr));
    for (int i = 0; i < bright->size(); ++i)
        bright->l[(size_t) i] = bright->r[(size_t) i] = (float) (0.3 * std::sin (2 * kPi * 6000.0 * i / kSr));
    auto rb = std::make_unique<Rendered>();
    rb->full = bright;
    rb->positionsPerSecond = kSr;
    Published<Rendered> brightPub;
    brightPub.publish (std::move (rb));
    c.rendered = brightPub.get();
    c.padRenders = nullptr;
    smp.prepare (kSr);
    std::vector<float> fl (24000), fr (24000);
    smp.noteOn (kFirstPadNote + 1, 1.0f, c);
    smp.render (fl.data(), fr.data(), 24000, c);
    CHECK (rms (fl, 4000, 20000) < 0.02, "per-pad low-pass cuts 6 kHz (rms %.3f)", rms (fl, 4000, 20000));
}


// Per-pad strip: EQ response, effects, state string, and routing to output buses.
static void testPadStrips()
{
    PadFx fx;
    fx.out = 3;
    fx.eqGain = { 3.0f, -4.5f, 6.0f, 0.0f, 1.5f };
    fx.eqFreq[2] = 1234.0f;
    fx.drive = 0.4f;
    fx.delayMix = 0.3f;
    fx.delayMs = 333.0f;
    fx.reverbMix = 0.2f;
    const auto text = fx.toString();
    CHECK (PadFx::fromString (text) == fx, "pad strip survives its state string: %s", text.c_str());
    CHECK (PadFx::fromString ("garbage") == PadFx {} && PadFx::fromString ("") == PadFx {}, "a bad state string is the default strip");
    PadFx wild;
    wild.out = 99;
    wild.eqGain[0] = std::nanf ("");
    wild.eqFreq[1] = -5.0f;
    wild.delayFeedback = 7.0f;
    wild.sanitise();
    CHECK (wild.out == kMaxOutputBuses - 1 && wild.eqGain[0] == 0.0f && wild.eqFreq[1] == 20.0f && wild.delayFeedback == 0.9f,
           "strip values are clamped and NaN falls back");
    CHECK (! PadFx {}.active() && fx.active(), "a default strip is inactive, an edited one is active");

    // EQ response: a +12 dB bell at 1 kHz is +12 dB there and nearly flat far away.
    PadFx bell;
    bell.eqGain[2] = 12.0f;
    CHECK (std::abs (eqResponseDb (bell, 1000.0, kSr) - 12.0) < 0.2, "bell peak %.2f dB", eqResponseDb (bell, 1000.0, kSr));
    CHECK (std::abs (eqResponseDb (bell, 60.0, kSr)) < 1.0 && std::abs (eqResponseDb (bell, 16000.0, kSr)) < 1.0, "bell is local");
    PadFx shelf;
    shelf.eqGain[0] = -12.0f;
    shelf.eqGain[4] = 12.0f;
    CHECK (eqResponseDb (shelf, 25.0, kSr) < -9.0 && eqResponseDb (shelf, 18000.0, kSr) > 9.0 && std::abs (eqResponseDb (shelf, 1000.0, kSr)) < 1.0,
           "shelves cut the lows and boost the highs");

    // The strip itself.
    PadStrip strip;
    strip.prepare (kSr);
    {
        std::vector<float> l (9600), r (9600);
        for (size_t i = 0; i < l.size(); ++i)
            l[i] = r[i] = (float) (0.1 * std::sin (2 * kPi * 1000.0 * (double) i / kSr));
        strip.process (l.data(), r.data(), (int) l.size(), bell);
        const double gain = rms (l, 4800, 9600) / (0.1 / std::sqrt (2.0));
        CHECK (std::abs (gain - 3.98) < 0.25, "EQ boosts 1 kHz by ~12 dB (x%.2f)", gain);
    }
    {
        PadStrip echo;
        echo.prepare (kSr);
        PadFx d;
        d.delayMix = 1.0f;
        d.delayMs = 100.0f;
        d.delayFeedback = 0.0f;
        std::vector<float> l (14400, 0.0f), r (14400, 0.0f);
        l[0] = r[0] = 1.0f;
        echo.process (l.data(), r.data(), (int) l.size(), d);
        float echoPeak = 0.0f;
        for (int i = 4700; i < 4900; ++i)
            echoPeak = std::max (echoPeak, std::abs (r[(size_t) i]));
        CHECK (echoPeak > 0.3f && std::abs (l[2400]) < 1e-6f, "delay repeats once, 100 ms later (%.3f)", echoPeak);
    }
    {
        PadStrip hall;
        hall.prepare (kSr);
        PadFx v;
        v.reverbMix = 1.0f;
        v.reverbSize = 0.9f;
        std::vector<float> l (48000, 0.0f), r (48000, 0.0f);
        l[0] = r[0] = 1.0f;
        hall.process (l.data(), r.data(), (int) l.size(), v);
        CHECK (rms (l, 12000, 24000) > 1e-4 && rms (l, 12000, 24000) < 1.0, "reverb leaves a tail (%.5f)", rms (l, 12000, 24000));
        bool finite = true;
        for (float x : l) finite = finite && std::isfinite (x);
        CHECK (finite, "reverb output is finite");
    }
    {
        PadStrip crusher;
        crusher.prepare (kSr);
        PadFx cr;
        cr.crush = 1.0f;
        std::vector<float> l (4800), r (4800);
        for (size_t i = 0; i < l.size(); ++i)
            l[i] = r[i] = (float) (0.5 * std::sin (2 * kPi * 220.0 * (double) i / kSr));
        crusher.process (l.data(), r.data(), (int) l.size(), cr);
        std::vector<float> distinct;
        for (float x : l)
            if (std::find (distinct.begin(), distinct.end(), x) == distinct.end())
                distinct.push_back (x);
        CHECK (distinct.size() < 40, "bitcrush quantises the signal (%d levels)", (int) distinct.size());
    }

    // Routing through the sampler.
    Published<Rendered> rendered;
    auto rr0 = std::make_unique<Rendered>();
    auto buf = std::make_shared<Stereo>();
    buf->resize ((int) (1.0 * kSr));
    for (int i = 0; i < buf->size(); ++i)
        buf->l[(size_t) i] = buf->r[(size_t) i] = (float) (0.3 * std::sin (2 * kPi * 300.0 * i / kSr));
    rr0->full = buf;
    rr0->positionsPerSecond = kSr;
    rendered.publish (std::move (rr0));
    PadTable t;
    t.pads[0].cue = 0.0;
    resolveEnds (t, 0.25); // a 0.25 s slice
    t.pads[0].fx.out = 1;

    Sampler smp;
    smp.prepare (kSr);
    Context c;
    c.rendered = rendered.get();
    c.pads = &t;
    c.g.velocity = 0.0f;

    const int n = (int) kSr;
    std::vector<float> ml (n), mr (n), al (n), ar (n);
    auto clearAll = [&] {
        for (auto* v : { &ml, &mr, &al, &ar })
            std::fill (v->begin(), v->end(), 0.0f);
    };
    Sampler::BusOut buses[2] = { { ml.data(), mr.data() }, { al.data(), ar.data() } };
    smp.noteOn (kFirstPadNote, 1.0f, c);
    smp.renderBuses (buses, 2, n, c);
    CHECK (rms (al, 100, 11000) > 0.05 && rms (ml, 0, n) < 1e-6, "a pad routed to Out 2 plays there and not on main");

    clearAll();
    Sampler::BusOut offBus[2] = { { ml.data(), mr.data() }, {} };
    smp.noteOn (kFirstPadNote, 1.0f, c);
    smp.renderBuses (offBus, 2, n, c);
    CHECK (rms (ml, 100, 11000) > 0.05, "a pad routed to a disabled output falls back to main");

    // An EQ'd pad goes through its strip and still lands on its bus, level changed as asked.
    t.pads[0].fx = PadFx {};
    t.pads[0].fx.out = 1;
    t.pads[0].fx.eqGain[2] = -12.0f;
    t.pads[0].fx.eqFreq[2] = 300.0f;
    clearAll();
    smp.noteOn (kFirstPadNote, 1.0f, c);
    smp.renderBuses (buses, 2, n, c);
    const double cut = rms (al, 3000, 11000) / (0.3 / std::sqrt (2.0) * 0.7071);
    CHECK (cut > 0.0 && rms (al, 3000, 11000) < 0.3 / std::sqrt (2.0) * 0.5 && rms (ml, 0, n) < 1e-6, "an EQ cut at the pad's pitch lowers its level on its own bus (%.3f)", cut);

    // A delay tail keeps ringing after the slice ends, then the strip goes back to sleep.
    t.pads[0].fx = PadFx {};
    t.pads[0].fx.delayMix = 0.8f;
    t.pads[0].fx.delayMs = 200.0f;
    t.pads[0].fx.delayFeedback = 0.5f;
    smp.prepare (kSr);
    clearAll();
    smp.noteOn (kFirstPadNote, 1.0f, c);
    smp.render (ml.data(), mr.data(), n, c);
    CHECK (rms (ml, (int) (0.26 * kSr), (int) (0.45 * kSr)) > 0.01, "the delay tail rings past the end of the slice");
    CHECK (smp.tailSeconds() >= 3.0 - 1e-9 || rms (ml, (int) (0.9 * kSr), n) < 0.2, "the host is told a tail may be ringing");
    for (int i = 0; i < 20; ++i)
    {
        clearAll();
        smp.render (ml.data(), mr.data(), n, c);
    }
    CHECK (smp.tailSeconds() < 1.0, "the tail dies away and the strip sleeps (%.2f s)", smp.tailSeconds());
}

// OTT: mix 0 is a true bypass; the curve lifts quiet material and barely touches loud material; the
// mids lift less than the lows and highs (the smile).
static void testOtt()
{
    CHECK (Ott::gainFor (0, -40.0f) > 6.0f && Ott::gainFor (2, -40.0f) > 6.0f, "ott: quiet lows and highs are lifted (%.1f / %.1f dB)", Ott::gainFor (0, -40.0f), Ott::gainFor (2, -40.0f));
    CHECK (Ott::gainFor (1, -40.0f) < Ott::gainFor (0, -40.0f) - 1.0f && Ott::gainFor (1, -40.0f) < Ott::gainFor (2, -40.0f) - 1.0f,
           "ott: the mids lift less than the lows and highs (smile)");
    CHECK (std::abs (Ott::gainFor (0, -12.0f)) < 1e-6f && std::abs (Ott::gainFor (1, -20.0f)) < 1e-6f, "ott: mid-level material is left alone");
    CHECK (Ott::gainFor (0, 0.0f) > -3.0f && Ott::gainFor (0, 0.0f) < 0.0f, "ott: loud peaks are only gently reduced (%.2f dB)", Ott::gainFor (0, 0.0f));
    CHECK (Ott::gainFor (0, -120.0f) < 1.0f, "ott: silence is not boosted (%.2f dB)", Ott::gainFor (0, -120.0f));

    auto run = [] (double hz, double amp, float mix, std::vector<float>& l) {
        Ott ott;
        ott.prepare (kSr);
        const int n = (int) kSr;
        l.resize ((size_t) n);
        std::vector<float> r ((size_t) n);
        for (int i = 0; i < n; ++i)
            l[(size_t) i] = r[(size_t) i] = (float) (amp * std::sin (2 * kPi * hz * i / kSr));
        const auto dry = l;
        ott.process (l.data(), r.data(), n, mix);
        return dry;
    };
    std::vector<float> out;
    auto dry = run (440.0, 0.3, 0.0f, out);
    CHECK (out == dry, "ott: mix 0 leaves the signal bit-identical");

    const double quiet = 0.01; // -40 dBFS
    for (double hz : { 60.0, 800.0, 8000.0 })
    {
        dry = run (hz, quiet, 1.0f, out);
        const double gain = rms (out, (int) (0.5 * kSr), (int) kSr) / rms (dry, (int) (0.5 * kSr), (int) kSr);
        CHECK (gain > 1.5 && gain < 12.0, "ott: a quiet %.0f Hz tone is lifted (x%.2f)", hz, gain);
    }
    dry = run (800.0, 0.5, 1.0f, out);
    const double loud = rms (out, (int) (0.5 * kSr), (int) kSr) / rms (dry, (int) (0.5 * kSr), (int) kSr);
    CHECK (loud > 0.6 && loud < 1.2, "ott: a loud tone is changed little (x%.2f)", loud);
    dry = run (80.0, quiet, 1.0f, out);
    const double lowLift = rms (out, (int) (0.5 * kSr), (int) kSr) / rms (dry, (int) (0.5 * kSr), (int) kSr);
    dry = run (800.0, quiet, 1.0f, out);
    const double midLift = rms (out, (int) (0.5 * kSr), (int) kSr) / rms (dry, (int) (0.5 * kSr), (int) kSr);
    CHECK (lowLift > midLift * 1.15, "ott: the smile holds on real audio (low x%.2f, mid x%.2f)", lowLift, midLift);

    dry = run (800.0, quiet, 0.5f, out);
    const double half = rms (out, (int) (0.5 * kSr), (int) kSr) / rms (dry, (int) (0.5 * kSr), (int) kSr);
    CHECK (half > 1.1 && half < midLift, "ott: half mix lifts half as much (x%.2f of x%.2f)", half, midLift);

    // Loud noise through everything stays finite and bounded.
    Ott ott;
    ott.prepare (kSr);
    std::vector<float> l ((size_t) kSr), r ((size_t) kSr);
    unsigned seed = 7;
    for (size_t i = 0; i < l.size(); ++i)
    {
        seed = seed * 1664525u + 1013904223u;
        l[i] = r[i] = ((float) (seed >> 8) / 8388608.0f - 1.0f) * 2.0f;
    }
    ott.process (l.data(), r.data(), (int) l.size(), 1.0f);
    bool ok = true;
    for (float x : l)
        ok = ok && std::isfinite (x) && std::abs (x) <= 2.01f;
    CHECK (ok, "ott: full-scale noise stays finite and bounded");
}

int main()
{
    // Unbuffered, so a CI log that ends in a crash still shows the last section reached.
    std::setvbuf (stdout, nullptr, _IONBF, 0);
    std::setvbuf (stderr, nullptr, _IONBF, 0);
    std::printf ("-- testPreviewAndPadRenders\n");
    testPreviewAndPadRenders();
    std::printf ("-- testStemsAndKeys\n");
    testStemsAndKeys();
    std::printf ("-- testStretchAccuracy\n");
    testStretchAccuracy();
    std::printf ("-- testChunkedMatchesFull\n");
    testChunkedMatchesFull();
    std::printf ("-- testRendererPublishes\n");
    testRendererPublishes();
    std::printf ("-- testPads\n");
    testPads();
    std::printf ("-- testRepitchSpeed\n");
    testRepitchSpeed();
    std::printf ("-- testReverseBoundaries\n");
    testReverseBoundaries();
    std::printf ("-- testNoteIdentityAndSustain\n");
    testNoteIdentityAndSustain();
    std::printf ("-- testPadStrips\n");
    testPadStrips();
    std::printf ("-- testOtt\n");
    testOtt();
    std::printf (failures == 0 ? "sampler_test: all passed\n" : "sampler_test: %d failure(s)\n", failures);
    return failures == 0 ? 0 : 1;
}
