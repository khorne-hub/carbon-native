// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// nfsc-android: NFS: Carbon's Smooth Motion core (game/carbon/hfr_core.h) on
// a made-up guest memory: the in-between picture's blends and cuts, what it
// puts back, a step's own picture drawn between, the fractions, the load
// check's ladder and the overruns. No game needed.
//   c++ -std=c++20 -O2 -UNDEBUG -I runtime tests/carbon_hfr_core_test.cpp
#include <game/carbon/hfr_core.h>

#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace hfr::core;
namespace blend = hfr::blend;

namespace
{
    int s_failures = 0;
    void Check(bool ok, const char* what)
    {
        if (!ok)
        {
            fprintf(stderr, "FAIL: %s\n", what);
            s_failures++;
        }
    }
    bool Near(float a, float b, float eps = 1e-3f) { return std::fabs(a - b) <= eps; }

    // A world matrix: turned `deg` about y, at (x, y, z) (row vectors: row 3 the position).
    void World(float m[16], float deg, float x, float y, float z)
    {
        const float r = deg * 3.14159265f / 180.0f, c = std::cos(r), s = std::sin(r);
        const float v[16] = { c, 0, -s, 0, 0, 1, 0, 0, s, 0, c, 0, x, y, z, 1 };
        memcpy(m, v, sizeof(v));
    }
    // The view matrix of a camera at p with world matrix w (rows: axes): v = (x - p) R^T.
    void View(float m[16], float deg, float x, float y, float z)
    {
        float w[16];
        World(w, deg, x, y, z);
        float v[16] = {};
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++)
                v[i * 4 + j] = w[j * 4 + i];
        for (int j = 0; j < 3; j++)
            v[12 + j] = -(x * v[0 * 4 + j] + y * v[1 * 4 + j] + z * v[2 * 4 + j]);
        v[15] = 1;
        memcpy(m, v, sizeof(v));
    }

    constexpr Layout kLayout{ .carMatrix = 0x100, .cameraFov = 196, .cameraBytes = 680, .cameraState = 224, .cameraHistory = 224, .particlePosition = 80 };
    constexpr uint32_t kCar = 0x1000, kCamera = 0x2000, kParticle = 0x3000, kParticle2 = 0x3100, kPerRender = 0x4000;
}

int main()
{
    std::vector<uint8_t> memory(0x10000, 0);
    const Mem m{ memory.data() };

    // Big-endian words.
    m.SetU32(0x10, 0x11223344);
    Check(memory[0x10] == 0x11 && memory[0x13] == 0x44 && m.U32(0x10) == 0x11223344, "big-endian u32");
    m.SetF32(0x20, 1.5f);
    Check(m.F32(0x20) == 1.5f && memory[0x20] == 0x3F, "big-endian float");

    // Journal: newest last, a range saved twice ends as before the first save.
    m.SetU32(kPerRender, 7);
    Journal j;
    j.Save(m, kPerRender, 4);
    m.SetU32(kPerRender, 8);
    j.Save(m, kPerRender, 4);
    m.SetU32(kPerRender, 9);
    j.RestoreAll(m);
    Check(m.U32(kPerRender) == 7 && j.Size() == 0, "journal restores the first save");

    // A car moving 1 m and turning 2 degrees in a step; a camera following it.
    Poses poses(kLayout);
    float a[16], b[16];
    World(a, 0, 10, 0, 0);
    m.SetMatrix(kCar + kLayout.carMatrix, a);
    poses.CarBefore(m, kCar);
    World(b, 2, 11, 0, 0);
    m.SetMatrix(kCar + kLayout.carMatrix, b);
    poses.CarAfter(m, kCar, 5);
    View(a, 0, 0, 2, -5);
    m.SetMatrix(kCamera, a);
    m.SetU16(kCamera + kLayout.cameraFov, 10000);
    poses.CameraUsed(m, kCamera, 4);  // the last real picture's (step 4)
    View(b, 0, 1, 2, -5);
    m.SetMatrix(kCamera, b);
    m.SetU16(kCamera + kLayout.cameraFov, 10400);
    // Particles: one that moved 0.5 m since the last step, one that jumped 20 m (a reused slot).
    auto particles = [&](auto&& fn) {
        fn(kParticle);
        fn(kParticle2);
    };
    const float p0[3] = { 1, 1, 1 }, q0[3] = { 0, 0, 0 };
    m.SetVec(kParticle + 80, p0);
    m.SetVec(kParticle2 + 80, q0);
    poses.TrackParticles(m, 4, particles);
    const float p1[3] = { 1.5f, 1, 1 }, q1[3] = { 20, 0, 0 };
    m.SetVec(kParticle + 80, p1);
    m.SetVec(kParticle2 + 80, q1);
    poses.TrackParticles(m, 5, particles);

    std::vector<uint8_t> before = memory;
    Journal jb;
    std::unordered_set<uint32_t> saved;
    BlendStats st;
    poses.Between(m, 0.5f, 5, jb, saved, {}, st);
    float got[16], v[3];
    m.Matrix(kCar + kLayout.carMatrix, got);
    Check(Near(got[12], 10.5f) && Near(got[13], 0) && Near(got[14], 0), "car halfway");
    Check(Near(std::atan2(-got[2], got[0]) * 180.0f / 3.14159265f, 1.0f, 0.01f), "car turned halfway");
    m.Matrix(kCamera, got);
    const blend::V3 pos = blend::ViewPosition(got);
    Check(Near(pos.x, 0.5f) && Near(pos.y, 2) && Near(pos.z, -5), "camera halfway");
    Check(m.U16(kCamera + kLayout.cameraFov) == 10200, "FOV halfway");
    m.Vec(kParticle + 80, v);
    Check(Near(v[0], 1.25f), "particle halfway");
    m.Vec(kParticle2 + 80, v);
    Check(Near(v[0], 20), "a jumped particle drawn where it is");
    Check(st.cars == 1 && st.cameras == 1 && st.particlesBlended == 1 && st.particles == 2 && saved.count(kCamera), "blend stats");
    jb.RestoreAll(m);
    Check(memory == before, "everything put back after the in-between picture");

    // A teleport (a reset): not blended.
    World(a, 0, 11, 0, 0);
    m.SetMatrix(kCar + kLayout.carMatrix, a);
    poses.CarBefore(m, kCar);
    World(b, 0, 40, 0, 0);
    m.SetMatrix(kCar + kLayout.carMatrix, b);
    poses.CarAfter(m, kCar, 6);
    BlendStats st2;
    Journal jc;
    poses.Between(m, 0.5f, 6, jc, saved, { true, false, false }, st2);
    m.Matrix(kCar + kLayout.carMatrix, got);
    Check(st2.carCuts == 1 && Near(got[12], 40), "a car's teleport is a cut");
    // A camera cut (a half turn).
    poses.CameraUsed(m, kCamera, 5);
    View(b, 180, 1, 2, -5);
    m.SetMatrix(kCamera, b);
    BlendStats st3;
    poses.Between(m, 0.5f, 6, jc, saved, { false, true, false }, st3);
    Check(st3.cameraCuts == 1 && st3.cameras == 0, "a camera cut is drawn as it is");
    jc.RestoreAll(m);

    // A step's own picture drawn between: the camera's state and history are
    // the step's afterwards, the next in-between picture starts from it; a
    // particle the render moved keeps its move.
    {
        Poses own(kLayout);
        View(a, 0, 0, 2, -5);
        m.SetMatrix(kCamera, a);
        own.CameraUsed(m, kCamera, 9);
        View(b, 0, 2, 2, -5);
        m.SetMatrix(kCamera, b);
        const float r0[3] = { 0, 0, 0 }, r1[3] = { 1, 0, 0 };
        auto one = [&](auto&& fn) { fn(kParticle); };
        m.SetVec(kParticle + 80, r0);
        own.TrackParticles(m, 9, one);
        m.SetVec(kParticle + 80, r1);
        own.TrackParticles(m, 10, one);
        std::vector<uint8_t> state(memory.begin() + kCamera, memory.begin() + kCamera + 224);
        own.BeginOwn(m, 0.75f, 10, {});
        m.Matrix(kCamera, got);
        Check(Near(blend::ViewPosition(got).x, 1.5f), "own picture's camera at 3/4");
        m.Vec(kParticle + 80, v);
        Check(Near(v[0], 0.75f), "own picture's particle at 3/4");
        // The render moves the particle 0.1 and runs the camera's update (state -> history).
        const float moved[3] = { 0.85f, 0, 0 };
        m.SetVec(kParticle + 80, moved);
        memcpy(memory.data() + kCamera + 224, memory.data() + kCamera, 224);
        own.EndOwn(m);
        Check(!memcmp(memory.data() + kCamera, state.data(), 224) && !memcmp(memory.data() + kCamera + 224, state.data(), 224),
            "own picture: the camera's state and history are the step's");
        m.Vec(kParticle + 80, v);
        Check(Near(v[0], 1.1f), "own picture: the render's own move kept");
        // The next in-between picture starts from the step's real pose (x 2).
        View(a, 0, 3, 2, -5);
        m.SetMatrix(kCamera, a);
        Journal jo;
        BlendStats so;
        own.Between(m, 0.5f, 11, jo, saved, {}, so);
        m.Matrix(kCamera, got);
        Check(Near(blend::ViewPosition(got).x, 2.5f), "after an own picture, blends from the step's pose");
        jo.RestoreAll(m);
    }

    // Fractions.
    {
        Fractions f;
        FractionInput in;
        float fr[4];
        int64_t tg[4];
        bool settled = false;
        in.nowNs = 1'000'000'000;
        in.enabled = false;
        Check(f.Next(in, fr, tg, settled) == 2 && fr[0] == 0.5f && fr[1] == 1.0f, "RENDER2: 1/2, 1");
        in.enabled = true;
        in.picturesPerStep = 2;
        in.nowNs += 16'666'667;
        Check(f.Next(in, fr, tg, settled) == 2 && fr[0] == 0.5f && fr[1] == 1.0f, "120 Hz: 1/2, 1");
        in.picturesPerStep = 4;
        in.nowNs += 16'666'667;
        Check(f.Next(in, fr, tg, settled) == 4 && Near(fr[0], 0.25f) && fr[3] == 1.0f, "240 Hz: four");
        in.overloaded = true;
        in.nowNs += 16'666'667;
        Check(f.Next(in, fr, tg, settled) == 1 && fr[0] == 1.0f, "overloaded: the real picture only");
        in.overloaded = false;
        in.picturesPerStep = 2;
        in.nowNs += 300'000'000;  // a load
        Check(f.Next(in, fr, tg, settled) == 1 && settled, "after a load: settle");
        int ones = 1;
        for (int i = 0; i < 100; i++)
        {
            in.nowNs += 16'666'667;
            if (f.Next(in, fr, tg, settled) == 1)
                ones++;
        }
        Check(ones == Fractions::kSettleSteps, "settle: 60 steps without pictures between");
        // A 90 Hz grid: 3 pictures every 2 steps, fractions under 1 on alternate steps.
        Fractions g;
        FractionInput gi;
        gi.enabled = true;
        gi.settleOn = false;
        gi.grid = true;
        gi.gridPeriodNs = 1e9 / 90.0;
        gi.gridNs = 0;
        int total = 0, own = 0;
        for (int i = 0; i < 60; i++)
        {
            gi.lastVblankNs = int64_t(i * 1e9 / 60.0);
            gi.nowNs = gi.lastVblankNs + 2'000'000;
            const int n = g.Next(gi, fr, tg, settled);
            total += n;
            own += fr[n - 1] < 0.999f;
            for (int k = 0; k < n; k++)
                Check(tg[k] > 0 && fr[k] > 0 && fr[k] <= 1.0f, "90 Hz: targets and fractions");
        }
        Check(total >= 88 && total <= 92 && own >= 25, "90 Hz: 1.5 pictures a step, half the steps drawn only between");
    }

    // The load check's ladder.
    {
        LoadCheck lc({ true, true, true });
        std::vector<std::string> lines;
        auto log = [&](const std::string& s) { lines.push_back(s); };
        int64_t now = 1'000'000'000;
        for (int i = 0; i < 8; i++, now += 16'666'667)
            lc.Note(10, 9, true, now, log);
        Check(lc.Level() == 0 && !lc.Overloaded() && lines.empty(), "cheap frames: full in-between pictures");
        for (int i = 0; i < 4; i++, now += 16'666'667)
            lc.Note(25, 9, true, now, log);
        Check(lc.Level() == 1 && !lc.Overloaded() && lines.size() == 1, "4 of 8 over budget: lite");
        for (int i = 0; i < 8; i++, now += 16'666'667)
            lc.Note(25, 9, true, now, log);
        Check(lc.Overloaded(), "lite over budget: an even 60");
        // Cheap again (real pictures alone, 6 ms): back after the hold, lite.
        for (int i = 0; i < 400 && lc.Overloaded(); i++, now += 16'666'667)
            lc.Note(6, 5, false, now, log);
        Check(!lc.Overloaded() && lc.Level() == 1, "back, lite, once affordable");
        // Lite and cheap: full again after the lite hold (or when affordable).
        for (int i = 0; i < 2000 && lc.Level() == 1; i++, now += 16'666'667)
            lc.Note(6, 5, true, now, log);
        Check(lc.Level() == 0, "full again");
        // A ghost: an even 60 at once.
        lc.NoteLatePicture();
        lc.Note(6, 5, true, now, log);
        Check(lc.Overloaded(), "a ghost: an even 60 at once");
        // Disabled: nothing.
        LoadCheck off({ false, true, true });
        for (int i = 0; i < 20; i++)
            off.Note(40, 40, true, now, log);
        Check(!off.Overloaded() && off.Level() == 0, "NFSMW_HFR_LOAD=0: no check");
    }

    // Overruns: two within 2 s, after a second of steady frames.
    {
        Overruns o;
        int64_t now = 10'000'000'000;
        uint64_t frames = 0, multi = 0;
        for (int i = 0; i < 70; i++, now += 16'666'667)
            Check(!o.Note(++frames, multi, 0, true, now, 0), "steady frames: no overrun");
        Check(!o.Note(++frames, ++multi, 0, true, now, 0), "a lone overrun doesn't count");
        for (int i = 0; i < 70; i++)
        {
            now += 16'666'667;
            o.Note(++frames, multi, 0, true, now, 0);
        }
        now += 16'666'667;
        Check(o.Note(++frames, ++multi, 0, true, now, 0), "a second within 2 s counts");
    }

    Check(ParseSkip("env,mirror") == (kSkipEnv | kSkipMirror) && SkipNames(kSkipLum) == "the luminance measurement", "pass names");

    printf("%s (%d failures)\n", s_failures ? "FAILED" : "carbon_hfr_core_test: all passed", s_failures);
    return s_failures ? 1 : 0;
}
