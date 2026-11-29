// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: how many in-between pictures a rate the player chose gets (Target FPS 90/120 with Smooth Motion's
// redrawn pictures, game/carbon/hfr.cpp; generated ones at 30, 60 or 120, video/presenter.cpp FrameGenDecide): all
// that fit, decided every half second, and never at the cost of the game's own pictures (the owner, 2026-11-28: "que el
// juego corra a lo que dé el celular"; no going down to 60 for seconds on its own, and no in-between picture that takes
// the game under its own rate: on his Galaxy at 120, its GPU held at 222 MHz by the phone, the redrawn pictures took
// the game's pause menu from ~50 to 30 a second, 43 shown).
//
// A share s of the game's pictures (0-1) gets one; Take spreads it evenly. Each window:
//   - fit: the share the costs leave room for (the caller's measure: the GPU's busy share and a made picture's GPU
//     time, or a frame's costs with and without a redrawn picture), 0-1;
//   - the cap: in a window with in-between pictures where the game ran under its own rate (its full rate, or the
//     rate of its last window without any, the lower) by more than a margin, a step less than what was drawn (half
//     of it when well under); up again a step a window while the game holds its rate, from kHoldNs after a fall
//     (doubled for each fall within kRefallNs of the last one's hold, up to kMaxHoldNs: a scene where they never fit
//     isn't tried twice a second);
//   - s = the lower of the two.
// Not thread-safe: one thread updates it and takes from it.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace video
{
    class BetweenShare
    {
    public:
        static constexpr int64_t kWindowNs = 500'000'000;
        static constexpr double kStep = 0.125;
        static constexpr int64_t kHoldNs = 1'000'000'000, kMaxHoldNs = 16'000'000'000, kRefallNs = 10'000'000'000;
        static constexpr int64_t kBaseNs = 30'000'000'000;  // a rate without in-between pictures older than this: the full rate

        struct Window
        {
            double rate = 0;   // the game's pictures a second
            double full = 60;  // its full rate
            double drawn = 0;  // the share of its pictures that had an in-between picture
            double fit = 1;    // the share the costs leave room for
        };

        // A window's measures; true when the cap fell (FellFrom says from where).
        bool Update(int64_t now, const Window& w)
        {
            const double margin = std::max(2.5, 0.04 * w.full);
            if (w.drawn < 0.02)
                m_base = w.rate, m_baseAt = now;
            const double own = m_baseAt && now - m_baseAt < kBaseNs ? std::min(w.full, m_base) : w.full;
            const bool under = w.rate < own - margin;
            bool fell = false;
            if (w.drawn >= 0.02 && under)
            {
                m_fellFrom = m_cap;
                m_fellRate = w.rate;
                m_fellOwn = own;
                // A little under: a step less than what was drawn; well under: half of it.
                const double from = std::min(m_cap, w.drawn);
                m_cap = w.rate >= own - 3.0 * margin ? std::max(0.0, std::floor(from / kStep + 1e-9) * kStep - kStep)
                                                     : std::floor(from * 0.5 / kStep + 1e-9) * kStep;
                m_hold = m_lastFall && now - m_lastFall < m_hold + kRefallNs ? std::min(m_hold * 2, kMaxHoldNs) : kHoldNs;
                m_lastFall = now;
                m_upAt = now + m_hold;
                m_falls++;
                fell = true;
            }
            else if (!under && now >= m_upAt)
                m_cap = std::min(1.0, m_cap + kStep);
            m_fit = std::clamp(w.fit, 0.0, 1.0);
            m_share = std::min(m_cap, m_fit);
            m_windows++;
            m_shareSum += m_share;
            return fell;
        }

        // A picture (or a world step) that can have an in-between picture: whether it gets one.
        bool Take()
        {
            if (m_share >= 0.999)
                return true;
            m_acc += m_share;
            if (m_acc >= 1.0)
            {
                m_acc -= 1.0;
                return true;
            }
            return false;
        }
        // Whether the next Take will say yes (a picture kept for the next one's).
        bool NextTakes() const { return m_share >= 0.999 || m_acc + m_share >= 1.0; }

        double Share() const { return m_share; }
        double Cap() const { return m_cap; }
        double Fit() const { return m_fit; }
        double FellFrom() const { return m_fellFrom; }
        double FellRate() const { return m_fellRate; }
        double FellOwn() const { return m_fellOwn; }
        double HoldSeconds() const { return double(m_hold) / 1e9; }
        // For the log: windows, the average share and the falls since the last call.
        void TakeStats(uint64_t& windows, double& average, uint64_t& falls)
        {
            windows = m_windows;
            average = m_windows ? m_shareSum / double(m_windows) : 0.0;
            falls = m_falls;
            m_windows = m_falls = 0;
            m_shareSum = 0;
        }

    private:
        double m_share = 1.0, m_cap = 1.0, m_fit = 1.0, m_acc = 0.0;
        double m_base = 0.0, m_fellFrom = 0.0, m_fellRate = 0.0, m_fellOwn = 0.0, m_shareSum = 0.0;
        int64_t m_baseAt = 0, m_lastFall = 0, m_upAt = 0, m_hold = kHoldNs;
        uint64_t m_windows = 0, m_falls = 0;
    };
}
