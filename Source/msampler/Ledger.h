#pragma once

#include <array>
#include <cstdint>
#include <utility>

// Which note-off belongs to which note-on. A note-off names only a channel and a key, so repeated
// notes on one key queue up and are released oldest first. Fixed size; audio thread only.
namespace chop::ms
{
class Ledger
{
public:
    static constexpr int kSize = 256;
    using Trigger = uint64_t; // one per note-on, counting up; 0 is none

    Ledger() { clear(); }

    void clear()
    {
        for (auto& e : entries)
            e = {};
        for (int i = 0; i < kSize; ++i)
            entries[(size_t) i].next = (int16_t) (i + 1 < kSize ? i + 1 : -1);
        firstFree = 0;
        used = 0;
        queues.fill ({});
        pedals.fill (false);
    }

    int size() const { return used; }
    bool pedal (int channel) const { return pedals[(size_t) channel]; }

    // Channels are 0..15. False if the ledger is full of notes that can't be given up: then the note
    // must not sound, and its note-off will find nothing to release.
    //
    // A host that never sends note-offs fills the ledger with notes that ended long ago. The oldest of
    // those at the front of its queue makes way, and its note-off, should it come, is swallowed.
    bool add (int channel, int note, Trigger trigger)
    {
        if (firstFree < 0 && ! evict())
            return false;
        const int i = firstFree;
        auto& e = entries[(size_t) i];
        firstFree = e.next;
        e = { trigger, (uint8_t) channel, (uint8_t) note, State::Down, true, -1 };
        auto& q = queue (channel, note);
        (q.first < 0 ? q.first : entries[(size_t) q.last].next) = (int16_t) i;
        q.last = (int16_t) i;
        ++used;
        return true;
    }

    // The note has no voices (any more): finished, stolen, or it never had one. Its entry stays until
    // its note-off, or that would release another note.
    void silent (Trigger trigger)
    {
        for (int i = 0; i < kSize; ++i)
            if (auto& e = entries[(size_t) i]; e.state != State::Free && e.trigger == trigger)
            {
                e.sounding = false;
                if (e.state == State::Pedal)
                    free (i);
                return;
            }
    }

    // Both return the trigger to release now, or 0.
    Trigger noteOff (int channel, int note)
    {
        auto& q = queue (channel, note);
        if (q.owed > 0)
        {
            --q.owed;
            return 0;
        }
        const int i = q.first;
        if (i < 0)
            return 0;
        auto& e = entries[(size_t) i];
        q.first = e.next;
        if (q.first < 0)
            q.last = -1;
        if (pedals[(size_t) channel] && e.sounding)
        {
            e.state = State::Pedal;
            return 0;
        }
        const auto t = e.sounding ? e.trigger : 0;
        free (i);
        return t;
    }

    template <typename Release>
    void setPedal (int channel, bool down, Release&& release)
    {
        if (std::exchange (pedals[(size_t) channel], down) && ! down)
            for (int i = 0; i < kSize; ++i)
                if (const auto e = entries[(size_t) i]; e.state == State::Pedal && e.channel == channel)
                {
                    free (i);
                    release (e.trigger);
                }
    }

    // Every note of a channel, whatever the pedal says.
    void clearChannel (int channel)
    {
        for (int i = 0; i < kSize; ++i)
            if (entries[(size_t) i].state != State::Free && entries[(size_t) i].channel == channel)
                free (i);
        for (int n = 0; n < 128; ++n)
            queue (channel, n) = {};
    }

private:
    enum class State : uint8_t { Free, Down, Pedal };
    struct Entry
    {
        Trigger trigger = 0;
        uint8_t channel = 0, note = 0;
        State state = State::Free;
        bool sounding = false;
        int16_t next = -1; // in its key's queue, or in the free list
    };
    struct Queue
    {
        int16_t first = -1, last = -1;
        uint16_t owed = 0; // note-offs of notes that were evicted
    };
    Queue& queue (int channel, int note) { return queues[(size_t) (channel * 128 + note)]; }

    void free (int i)
    {
        entries[(size_t) i] = {};
        entries[(size_t) i].next = (int16_t) firstFree;
        firstFree = i;
        --used;
    }

    bool evict()
    {
        int best = -1;
        for (int i = 0; i < kSize; ++i)
            if (const auto& e = entries[(size_t) i]; e.state == State::Down && ! e.sounding && queue (e.channel, e.note).first == i
                                                     && (best < 0 || e.trigger < entries[(size_t) best].trigger))
                best = i;
        if (best < 0)
            return false;
        const auto e = entries[(size_t) best];
        auto& q = queue (e.channel, e.note);
        q.first = e.next;
        if (q.first < 0)
            q.last = -1;
        if (q.owed < 0xffff)
            ++q.owed;
        free (best);
        return true;
    }

    std::array<Entry, kSize> entries;
    std::array<Queue, 16 * 128> queues;
    std::array<bool, 16> pedals {};
    int firstFree = 0, used = 0;
};
} // namespace chop::ms
