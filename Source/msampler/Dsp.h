#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#if defined(__SSE2__) || defined(_M_X64) || defined(_M_AMD64)
 #include <emmintrin.h>
 #define CHOP_MS_SSE 1
#elif defined(__aarch64__) || defined(_M_ARM64)
 #include <arm_neon.h>
 #define CHOP_MS_NEON 1
#endif

#include "msampler/Audio.h"

// Reads original-rate audio at any pitch: windowed-sinc kernels whose cutoff follows the reading
// speed, so what the host's rate can't hold is filtered out rather than folded back. Framework-free.
namespace chop::ms
{
constexpr int kMaxTaps = 32;

struct Kernel // at 256 positions between two samples, interpolated linearly
{
    static constexpr int kPhases = 256;
    int taps = 0;
    std::vector<float> t; // (kPhases + 1) rows of taps
};

class KernelBank
{
public:
    // Built once for the process, off the audio thread (see Player's constructor).
    static const KernelBank& get()
    {
        static const KernelBank bank;
        return bank;
    }

    // For a reading speed in samples per output sample, up to 2. Faster reading aliases.
    const Kernel& forSpeed (double speed) const
    {
        if (! (speed > 1.0001))
            return kernels[0];
        return kernels[(size_t) std::min (kSteps, (int) std::ceil (kSteps * std::log2 (speed) - 1.0e-6))];
    }

private:
    static constexpr int kSteps = 8; // per octave

    KernelBank()
    {
        for (int k = 0; k <= kSteps; ++k)
            kernels[(size_t) k] = k == 0 ? make (16, 1.0, 7.5) : make (32, 0.92 / std::pow (2.0, (double) k / kSteps), 7.0);
    }

    static double bessel (double x)
    {
        double sum = 1.0, term = 1.0;
        for (int k = 1; k < 40; ++k)
        {
            term *= (x / 2.0 / k) * (x / 2.0 / k);
            sum += term;
        }
        return sum;
    }

    static Kernel make (int taps, double cutoff, double beta)
    {
        constexpr double pi = 3.14159265358979323846;
        Kernel k;
        k.taps = taps;
        k.t.resize ((size_t) ((Kernel::kPhases + 1) * taps));
        std::vector<double> row ((size_t) taps);
        for (int p = 0; p <= Kernel::kPhases; ++p)
        {
            double sum = 0.0;
            for (int i = 0; i < taps; ++i)
            {
                const double x = i - (taps / 2 - 1) - (double) p / Kernel::kPhases, u = x / (taps / 2.0);
                const double window = std::abs (u) >= 1.0 ? 0.0 : bessel (beta * std::sqrt (1.0 - u * u)) / bessel (beta);
                const double c = pi * cutoff * x;
                sum += row[(size_t) i] = (std::abs (c) < 1.0e-9 ? 1.0 : std::sin (c) / c) * window;
            }
            for (int i = 0; i < taps; ++i)
                k.t[(size_t) (p * taps + i)] = (float) (row[(size_t) i] / sum);
        }
        return k;
    }

    std::array<Kernel, kSteps + 1> kernels;
};

// l and r point at the first of the kernel's samples; `fraction` is the position past its middle.
inline void readKernel (const Kernel& kernel, const float* l, const float* r, double fraction, float& outL, float& outR)
{
    const double f = fraction * Kernel::kPhases;
    const int phase = std::min ((int) f, Kernel::kPhases - 1);
    const float a = (float) (f - phase);
    const float* k0 = kernel.t.data() + (size_t) (phase * kernel.taps);
    const float* k1 = k0 + kernel.taps;
#if CHOP_MS_SSE
    const __m128 blend = _mm_set1_ps (a);
    __m128 sumL = _mm_setzero_ps(), sumR = sumL;
    for (int i = 0; i < kernel.taps; i += 4)
    {
        __m128 c = _mm_loadu_ps (k0 + i);
        c = _mm_add_ps (c, _mm_mul_ps (blend, _mm_sub_ps (_mm_loadu_ps (k1 + i), c)));
        sumL = _mm_add_ps (sumL, _mm_mul_ps (c, _mm_loadu_ps (l + i)));
        sumR = _mm_add_ps (sumR, _mm_mul_ps (c, _mm_loadu_ps (r + i)));
    }
    const auto total = [] (__m128 v) {
        const __m128 s = _mm_add_ps (v, _mm_movehl_ps (v, v));
        return _mm_cvtss_f32 (_mm_add_ss (s, _mm_shuffle_ps (s, s, 1)));
    };
    outL = total (sumL);
    outR = total (sumR);
#elif CHOP_MS_NEON
    float32x4_t sumL = vdupq_n_f32 (0.0f), sumR = sumL;
    for (int i = 0; i < kernel.taps; i += 4)
    {
        float32x4_t c = vld1q_f32 (k0 + i);
        c = vmlaq_n_f32 (c, vsubq_f32 (vld1q_f32 (k1 + i), c), a);
        sumL = vmlaq_f32 (sumL, c, vld1q_f32 (l + i));
        sumR = vmlaq_f32 (sumR, c, vld1q_f32 (r + i));
    }
    outL = vaddvq_f32 (sumL);
    outR = vaddvq_f32 (sumR);
#else
    float sumL = 0.0f, sumR = 0.0f;
    for (int i = 0; i < kernel.taps; ++i)
    {
        const float c = k0[i] + a * (k1[i] - k0[i]);
        sumL += c * l[i];
        sumR += c * r[i];
    }
    outL = sumL;
    outR = sumR;
#endif
}

//==============================================================================
// Where a voice reads: a range of the original audio, forwards or backwards, with an optional loop.
// Positions are in frames of the original, whichever copy is being read.
struct Playhead
{
    const PreparedAsset* audio = nullptr;
    double pos = 0.0;
    int start = 0, end = 0, loopStart = 0, loopEnd = 0;
    bool reverse = false, looped = false; // reverse: now, for a loop that goes back and forth
    bool pingPong = false;
    double fade = 0.0; // frames: see loopFade()

    bool loops() const { return loopEnd > loopStart; }
    bool finished() const { return ! loops() && (reverse ? pos < start : pos >= end); }
    double framesLeft() const { return loops() ? 1.0e18 : reverse ? pos - start : end - pos; }

    void advance (double frames)
    {
        pos += reverse ? -frames : frames;
        if (! loops() || (reverse ? pos >= loopStart : pos < loopEnd - (pingPong ? 1 : 0)))
            return;
        if (pingPong)
        {
            const double turn = loopEnd - 1 - loopStart; // it turns on the last frame, so that none is heard twice
            if (reverse ? pos >= loopStart : pos <= loopEnd - 1)
                return;
            const double way = std::fmod (reverse ? 2.0 * turn + loopStart - pos : pos - loopStart, 2.0 * turn);
            reverse = way > turn;
            pos = loopStart + (reverse ? 2.0 * turn - way : way);
            looped = true;
            return;
        }
        const double length = loopEnd - loopStart;
        double in = std::fmod (pos - loopStart, length);
        if (in < 0.0)
            in += length;
        pos = loopStart + (in < length ? in : 0.0);
        looped = true;
    }
};

// One choice of copy and kernel for a reading speed in frames per output sample.
struct Reader
{
    const float *l = nullptr, *r = nullptr;
    int frames = 0, level = 0;
    double scale = 1.0; // of a position, from the original to this copy
    const Kernel* kernel = nullptr;

    Reader (const KernelBank& bank, const PreparedAsset& a, double speed)
    {
        while (speed > 2.0 && level < PreparedAsset::kMaxLevels && a.reduced[(size_t) level] != nullptr)
        {
            speed *= 0.5;
            scale *= 0.5;
            ++level;
        }
        const Pcm& pcm = level == 0 ? a.decoded->pcm : *a.reduced[(size_t) level - 1];
        l = pcm.left();
        r = pcm.right();
        frames = pcm.frames();
        kernel = &bank.forSpeed (speed);
    }

    void read (const Playhead& h, float& outL, float& outR) const
    {
        if (! (h.fade > 0.0))
            return readAt (h, h.pos, h.loops(), outL, outR);
        // With a crossfade the seam needs no care: what is on either side of it is the same audio.
        readAt (h, h.pos, false, outL, outR);
        const double into = h.reverse ? h.loopStart + h.fade - h.pos : h.pos - (h.loopEnd - h.fade);
        if (! (into > 0.0))
            return;
        const double length = h.loopEnd - h.loopStart;
        const auto share = (float) std::min (1.0, into / h.fade);
        float l2, r2;
        readAt (h, h.pos + (h.reverse ? length : -length), false, l2, r2);
        outL += share * (l2 - outL);
        outR += share * (r2 - outR);
    }

private:
    void readAt (const Playhead& h, double pos, bool seam, float& outL, float& outR) const
    {
        const double at = pos * scale;
        const int whole = (int) std::floor (at), first = whole - (kernel->taps / 2 - 1), last = first + kernel->taps - 1;
        const bool wrapLow = seam && (h.reverse || h.looped), wrapHigh = seam && (! h.reverse || h.looped);
        if (first >= 0 && last < frames && (! wrapLow || first >= h.loopStart * scale) && (! wrapHigh || last < h.loopEnd * scale))
            return readKernel (*kernel, l + first, r + first, at - whole, outL, outR);

        // Near the file's ends there is silence outside; near a loop's seam, the audio across it. That
        // way a loop that is right in the file is right here, however fast it is read.
        std::array<float, kMaxTaps> bufL {}, bufR {};
        for (int i = 0; i < kernel->taps; ++i)
        {
            double f = (double) (first + i) / scale;
            if ((wrapLow && f < h.loopStart) || (wrapHigh && f >= h.loopEnd))
            {
                const double turn = h.loopEnd - 1 - h.loopStart, length = h.pingPong ? 2.0 * turn : h.loopEnd - h.loopStart;
                f = std::fmod (f - h.loopStart, length);
                f = f < 0.0 ? f + length : f;
                f = (h.pingPong && f > turn ? length - f : f) + h.loopStart; // there it is a mirror
                // In a lower-rate copy a loop's length is rarely whole.
                const double w = f * scale;
                const int n = (int) w;
                if (w != n)
                {
                    bufL[(size_t) i] = between (l, n, (float) (w - n));
                    bufR[(size_t) i] = between (r, n, (float) (w - n));
                    continue;
                }
                bufL[(size_t) i] = sample (l, n);
                bufR[(size_t) i] = sample (r, n);
                continue;
            }
            bufL[(size_t) i] = sample (l, first + i);
            bufR[(size_t) i] = sample (r, first + i);
        }
        readKernel (*kernel, bufL.data(), bufR.data(), at - whole, outL, outR);
    }

    float sample (const float* x, int i) const { return i >= 0 && i < frames ? x[i] : 0.0f; }
    float between (const float* x, int i, float t) const // 4-point Hermite
    {
        const float a = sample (x, i - 1), b = sample (x, i), c = sample (x, i + 1), d = sample (x, i + 2);
        const float c1 = 0.5f * (c - a), c2 = a - 2.5f * b + 2.0f * c - 0.5f * d, c3 = 0.5f * (d - a) + 1.5f * (b - c);
        return ((c3 * t + c2) * t + c1) * t + b;
    }
};
} // namespace chop::ms
