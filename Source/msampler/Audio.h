#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "Sampler.h" // Stereo

// The multisampler's audio buffers and the memory they are charged for. Framework-free: the audio
// thread reads a PreparedAsset, and Assets.h makes them.
namespace chop::ms
{
// The memory pool. A Charge is held by whatever owns the memory, so the total is what is really
// resident: replaced audio that still sounds and half-loaded files included.
class Pool
{
public:
    explicit Pool (int64_t bytes) : limit (bytes) {}
    bool take (int64_t bytes)
    {
        auto now = used.load();
        do
            if (bytes < 0 || bytes > limit.load() - now)
                return false;
        while (! used.compare_exchange_weak (now, now + bytes));
        auto p = peak.load();
        while (p < now + bytes && ! peak.compare_exchange_weak (p, now + bytes)) {}
        return true;
    }
    void give (int64_t bytes) { used -= bytes; }
    int64_t inUse() const { return used.load(); }
    int64_t highest() const { return peak.load(); }
    void resetHighest() { peak = used.load(); }

    std::atomic<int64_t> limit;

private:
    std::atomic<int64_t> used { 0 }, peak { 0 };
};

class Charge
{
public:
    Charge() = default;
    static Charge reserve (const std::shared_ptr<Pool>& p, int64_t bytes)
    {
        Charge c;
        if (p->take (bytes))
        {
            c.pool = p;
            c.bytes = bytes;
        }
        return c;
    }
    Charge (Charge&& o) noexcept : pool (std::move (o.pool)), bytes (std::exchange (o.bytes, 0)) {}
    Charge& operator= (Charge&& o) noexcept
    {
        std::swap (pool, o.pool);
        std::swap (bytes, o.bytes);
        return *this;
    }
    ~Charge()
    {
        if (pool != nullptr)
            pool->give (bytes);
    }
    explicit operator bool() const { return pool != nullptr; }
    void shrinkTo (int64_t b)
    {
        if (pool != nullptr && b < bytes)
        {
            pool->give (bytes - b);
            bytes = b;
        }
    }

private:
    std::shared_ptr<Pool> pool;
    int64_t bytes = 0;
};

// Audio and the memory it is charged for. Mono keeps one channel: right() is then the left one.
struct Pcm
{
    Charge charge; // declared first: given back only after the samples are gone
    Stereo samples;
    int frames() const { return samples.size(); }
    const float* left() const { return samples.l.data(); }
    const float* right() const { return samples.r.empty() ? samples.l.data() : samples.r.data(); }
    int64_t bytes() const { return (int64_t) (samples.l.size() + samples.r.size()) * (int64_t) sizeof (float); }
};

// A file's audio, unchanged, at its own sample rate.
constexpr int kOverviewPoints = 2048; // 16 KB an asset, 2 MB an instrument; not charged to the pool
struct DecodedAsset
{
    Pcm pcm;
    double rate = 44100.0;
    int channels = 2;                            // of the file
    std::vector<float> overviewMin, overviewMax; // display only, at most kOverviewPoints each
};

// What the audio thread plays from: the decoded audio itself, plus copies at 1/2, 1/4 and 1/8 of its
// rate for zones pitched up by more than an octave. Immutable but for the pin count.
struct PreparedAsset
{
    static constexpr int kMaxLevels = 3;
    std::shared_ptr<const DecodedAsset> decoded;
    std::array<std::shared_ptr<const Pcm>, kMaxLevels> reduced;
    int levels() const
    {
        int n = 0;
        while (n < kMaxLevels && reduced[(size_t) n] != nullptr)
            ++n;
        return n;
    }
    // Sounding voices, counted by the audio thread. It never owns a PreparedAsset: the registry keeps
    // one until this is zero and no snapshot holds it.
    mutable std::atomic<int> pins { 0 };
};
using PreparedPtr = std::shared_ptr<const PreparedAsset>;
} // namespace chop::ms
