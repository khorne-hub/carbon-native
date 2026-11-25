// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// Which pictures are Smooth Motion's in-between ones (game/hfr.h), for the
// command processor while it draws them (the swap packet that says so comes
// at the picture's end). The swap packets the game writes (VdSwap) are
// counted, and an in-between picture, as it starts (once the pictures before
// it have been played to the GPU's ring), notes that count: the command
// processor draws it after as many swaps, i.e. while the renderer's frame
// number is that count. A small ring of them: the command processor may run a
// few pictures behind the game.
#pragma once
#include <atomic>
#include <cstdint>

namespace gpu::picture_kind
{
    inline std::atomic<uint64_t> g_swapsWritten{ 0 };
    inline std::atomic<uint64_t> g_between[16] = {};

    // VdSwap: one more swap packet in the ring.
    inline void SwapWritten() { g_swapsWritten.fetch_add(1, std::memory_order_acq_rel); }

    // An in-between picture starts (every picture before it already ended with its swap).
    inline void BetweenStarts()
    {
        const uint64_t n = g_swapsWritten.load(std::memory_order_acquire);
        g_between[n & 15].store(n + 1, std::memory_order_release);
    }

    // The command processor's picture after `frame` swaps is an in-between one.
    inline bool IsBetween(uint64_t frame) { return g_between[frame & 15].load(std::memory_order_acquire) == frame + 1; }
}
