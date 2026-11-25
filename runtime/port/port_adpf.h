// SPDX-License-Identifier: GPL-3.0-or-later
// nfsc-android: Android's performance hints (ADPF: APerformanceHint, Android 13+), the thermal headroom (Android 11+)
// and the GPU's clock (kgsl devfreq), for the frame-rate target and Smooth Motion (game/carbon/hfr.cpp).
#pragma once
#include <cstdint>

namespace port::adpf
{
    // Once at launch: a thread finds the game's heavy threads (the command processor, the game's main and render
    // threads) and puts them in a performance hint session, renewed as they change.
    void Start();
    // The command processor thread, at each real picture's swap (a world step, with its in-between pictures): the
    // command processor's busy time for the step, the GPU's execution time (0: not measured) and the step's
    // period, all in ns. The session's target is a share of the period; the system sets the clocks to meet it.
    void ReportStep(int64_t cpuNs, int64_t gpuNs, int64_t periodNs);
    // The clock of the CPU the calling thread runs on, and the GPU's, against a reference clock: refShare of their
    // top clocks, or the cap the system sets now (thermal limits, a game profile) when that is lower (0: unknown).
    double CpuClockFactor(double refShare);
    double GpuClockFactor(double refShare);
    // The GPU's clock now and its top clock (Hz; 0: unknown).
    uint64_t GpuHz();
    uint64_t GpuMaxHz();
    // The thermal headroom forecast `seconds` ahead (1.0: the device throttles hard; < 0: unknown) and the thermal
    // status (0 none .. 6 shutdown; -1 unknown). Both read at most once a second (cached).
    float ThermalHeadroom();
    int ThermalStatus();
}
