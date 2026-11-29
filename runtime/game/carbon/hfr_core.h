// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// nfsc-android: Smooth Motion's game-independent core, for NFS: Carbon
// (game/carbon/hfr.cpp). Most Wanted's design (game/hfr.cpp, path A of the
// 120 fps study) taken apart from Most Wanted's addresses: the world keeps its
// 1/60 s steps and its 60 Hz guest vblank, and each step is drawn as many times
// as the display shows pictures between two guest vblanks, first at fractions
// of the way from the last step to this one (in-between pictures), then as it
// is (the real picture). An in-between picture blends the poses the render
// reads (the cars' render matrices, the cameras' view matrices and FOV, the
// particles' positions) and puts back afterwards everything the render
// changes each time it runs, so the real picture is drawn exactly as at 60 and
// the world never sees an in-between pose.
//
// What is here works on guest memory through Mem and on offsets a game gives
// (Layout); nothing names a game's function or address. Header only:
// tests/carbon_hfr_core_test.cpp checks it with a made-up guest memory.
//   - Mem: big-endian guest memory, as PPC_LOAD_U32/PPC_STORE_U32.
//   - Journal: guest memory saved before an in-between picture, put back
//     after it (newest last).
//   - Poses: the cars' render matrices before and after the frame's update,
//     the cameras as the last real picture used them, the particles at the
//     last step; blends them t of the way for an in-between picture (Between)
//     or for a step's own picture drawn between (BeginOwn / EndOwn), with
//     cut detection (a teleport, a camera cut, a reset: drawn as it is).
//   - Fractions: a step's pictures' fractions (and, on a refresh grid that
//     isn't a multiple of 60 Hz, their refreshes), the settle after a load.
//   - LoadCheck: the ladder full in-between pictures -> lite ones -> an even
//     60, and back, from the command processor's and the GPU's cost per frame,
//     two-step frames (overruns) and pictures shown on the wrong refresh.
//   - Overruns: a frame with in-between pictures that ran two world steps.
// The numbers (budgets, holds, limits) are Most Wanted's as measured there
// (M1-M3 on a Mac, the Steam Machine, the Deck OLED); game/hfr.cpp says why
// each is what it is. Phase 2 measures them again on the S25 Ultra.
#pragma once
#include <game/hfr_blend.h>
#include <game/hfr_grid.h>
#include <game/hfr_late_hold.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace hfr::core
{
    // ---------------------------------------------------------------
    // Guest memory: big-endian words at `base + address`.
    struct Mem
    {
        uint8_t* base = nullptr;

        uint32_t U32(uint32_t a) const
        {
            uint32_t v;
            memcpy(&v, base + a, 4);
            return __builtin_bswap32(v);
        }
        void SetU32(uint32_t a, uint32_t v) const
        {
            v = __builtin_bswap32(v);
            memcpy(base + a, &v, 4);
        }
        uint16_t U16(uint32_t a) const
        {
            uint16_t v;
            memcpy(&v, base + a, 2);
            return __builtin_bswap16(v);
        }
        void SetU16(uint32_t a, uint16_t v) const
        {
            v = __builtin_bswap16(v);
            memcpy(base + a, &v, 2);
        }
        float F32(uint32_t a) const
        {
            const uint32_t bits = U32(a);
            float f;
            memcpy(&f, &bits, 4);
            return f;
        }
        void SetF32(uint32_t a, float f) const
        {
            uint32_t bits;
            memcpy(&bits, &f, 4);
            SetU32(a, bits);
        }
        void Matrix(uint32_t a, float m[16]) const
        {
            for (int i = 0; i < 16; i++)
                m[i] = F32(a + i * 4);
        }
        void SetMatrix(uint32_t a, const float m[16]) const
        {
            for (int i = 0; i < 16; i++)
                SetF32(a + i * 4, m[i]);
        }
        void Vec(uint32_t a, float v[3]) const
        {
            for (int i = 0; i < 3; i++)
                v[i] = F32(a + i * 4);
        }
        void SetVec(uint32_t a, const float v[3]) const
        {
            for (int i = 0; i < 3; i++)
                SetF32(a + i * 4, v[i]);
        }
    };

    // ---------------------------------------------------------------
    // Guest memory put back after an in-between picture (newest last, so a
    // range saved twice ends as it was before the first save).
    class Journal
    {
    public:
        void Save(const Mem& m, uint32_t address, uint32_t size)
        {
            if (!address || !size)
                return;
            m_saved.push_back({ address, std::vector<uint8_t>(m.base + address, m.base + address + size) });
        }
        void RestoreAll(const Mem& m)
        {
            for (auto it = m_saved.rbegin(); it != m_saved.rend(); ++it)
                memcpy(m.base + it->address, it->bytes.data(), it->bytes.size());
            m_saved.clear();
        }
        void Clear() { m_saved.clear(); }
        size_t Size() const { return m_saved.size(); }

    private:
        struct Saved
        {
            uint32_t address;
            std::vector<uint8_t> bytes;
        };
        std::vector<Saved> m_saved;
    };

    // ---------------------------------------------------------------
    // Where a game keeps what the in-between picture blends. 0: not known
    // (that kind isn't blended). Most Wanted's values, for comparison:
    // carMatrix 816, cameraFov 196, cameraBytes 680, cameraState 224,
    // cameraHistory 224, particlePosition 80.
    struct Layout
    {
        uint32_t carMatrix = 0;         // vehicle render object: the body's matrix as drawn (row-major, row vectors)
        uint32_t cameraFov = 0;         // camera object: its FOV, u16 (0: none)
        uint32_t cameraBytes = 0;       // what the camera's update keeps (saved around an in-between picture)
        uint32_t cameraState = 0;       // its current key (+0, this many bytes), which the update copies to...
        uint32_t cameraHistory = 0;     // ... here (its previous key) at each update; 0: none
        uint32_t particlePosition = 0;  // particle: its position (x y z)
    };

    // Beyond one step's motion: a cut, a reset, a teleport (drawn as it is).
    // 200 mph is 1.5 m a step.
    struct Limits
    {
        float carMove = 8.0f, carTurn = 45.0f;
        float cameraMove = 8.0f, cameraTurn = 30.0f;
        float particleMove = 5.0f;
    };

    struct BlendWhat
    {
        bool cars = true, cameras = true, particles = true;
    };

    struct BlendStats
    {
        uint64_t pictures = 0, cars = 0, carCuts = 0, cameras = 0, cameraCuts = 0, particles = 0, particlesBlended = 0;
        // Cameras left as they are, by why: recorded at this step or later, more than 2 steps ago, not moved since.
        uint64_t cameraNewer = 0, cameraOld = 0, cameraSame = 0;
        // One camera watched (the player's view's; 0: none): blended, or why not (not recorded at all).
        uint32_t watch = 0;
        uint64_t watchBlended = 0, watchNewer = 0, watchOld = 0, watchSame = 0, watchCut = 0, watchMissing = 0;
    };

    // ---------------------------------------------------------------
    // The poses the in-between pictures blend (main loop thread only).
    class Poses
    {
    public:
        explicit Poses(Layout layout = {}, Limits limits = {}) : m_layout(layout), m_limits(limits) {}
        const Layout& GetLayout() const { return m_layout; }

        // A car's render update (the game copies the body's matrix to the
        // render object's): its matrix before the update, then after it.
        void CarBefore(const Mem& m, uint32_t object)
        {
            if (!m_layout.carMatrix || !object)
                return;
            m.Matrix(object + m_layout.carMatrix, m_cars[object].before);
        }
        void CarAfter(const Mem& m, uint32_t object, uint32_t step)
        {
            if (!m_layout.carMatrix || !object)
                return;
            Car& c = m_cars[object];
            m.Matrix(object + m_layout.carMatrix, c.after);
            c.step = step;
        }
        // A view of a real picture was set up from `camera` (its view matrix at +0).
        void CameraUsed(const Mem& m, uint32_t camera, uint32_t step)
        {
            if (!camera)
                return;
            Camera& c = m_cameras[camera];
            m.Matrix(camera, c.m);
            c.fov = m_layout.cameraFov ? m.U16(camera + m_layout.cameraFov) : 0;
            c.step = step;
        }
        // The particles now (render entry, the world's step done), against
        // the last step's: `each(fn)` calls fn(particle) for every particle.
        template <typename ForEach>
        void TrackParticles(const Mem& m, uint32_t step, ForEach&& each)
        {
            m_particlesNow.clear();
            if (!m_layout.particlePosition)
                return;
            each([&](uint32_t p) {
                ParticleNow n{ p, {}, {}, false };
                m.Vec(p + m_layout.particlePosition, n.now);
                Particle& last = m_particles[p];
                if (last.step + 1 == step)
                {
                    const float dx = n.now[0] - last.pos[0], dy = n.now[1] - last.pos[1], dz = n.now[2] - last.pos[2];
                    if (dx * dx + dy * dy + dz * dz < m_limits.particleMove * m_limits.particleMove)
                    {
                        memcpy(n.before, last.pos, sizeof(n.before));
                        n.blend = true;
                    }
                }
                memcpy(last.pos, n.now, sizeof(last.pos));
                last.step = step;
                m_particlesNow.push_back(n);
            });
        }

        // An in-between picture at fraction t of step `step`: each car
        // updated this frame t of the way from its matrix before the update,
        // each camera of the last real picture t of the way from it, each
        // particle seen at the last step t of the way from it. The originals
        // go to `j` (and the cameras saved to `saved`, so the camera's own
        // update, which the render may call, isn't saved twice).
        void Between(const Mem& m, float t, uint32_t step, Journal& j, std::unordered_set<uint32_t>& saved, BlendWhat what, BlendStats& st)
        {
            st.pictures++;
            if (what.cars)
                for (auto& [object, car] : m_cars)
                {
                    if (car.step != step)
                        continue;  // not updated this frame (gone, or no world step)
                    float now[16], blended[16];
                    m.Matrix(object + m_layout.carMatrix, now);
                    if (blend::WorldCut(car.before, now, m_limits.carMove, m_limits.carTurn) || !blend::World(car.before, now, t, blended))
                    {
                        st.carCuts++;
                        continue;
                    }
                    j.Save(m, object + m_layout.carMatrix, 64);
                    m.SetMatrix(object + m_layout.carMatrix, blended);
                    st.cars++;
                }
            if (what.cameras)
            {
                if (st.watch && !m_cameras.count(st.watch))
                    st.watchMissing++;
                for (auto& [camera, last] : m_cameras)
                {
                    const bool watched = camera == st.watch;
                    if (last.step >= step || step - last.step > 2)
                    {
                        // no step since (paused), or too old to be the last picture's
                        (last.step >= step ? st.cameraNewer : st.cameraOld)++;
                        if (watched)
                            (last.step >= step ? st.watchNewer : st.watchOld)++;
                        continue;
                    }
                    float now[16], blended[16];
                    m.Matrix(camera, now);
                    if (!memcmp(now, last.m, sizeof(now)))
                    {
                        st.cameraSame++;
                        st.watchSame += watched;
                        continue;
                    }
                    if (blend::ViewCut(last.m, now, m_limits.cameraMove, m_limits.cameraTurn) || !blend::View(last.m, now, t, blended))
                    {
                        st.cameraCuts++;
                        st.watchCut += watched;
                        continue;
                    }
                    j.Save(m, camera, std::max<uint32_t>(m_layout.cameraBytes, 64));
                    saved.insert(camera);
                    m.SetMatrix(camera, blended);
                    BlendFov(m, camera, last.fov, t);
                    st.cameras++;
                    st.watchBlended += watched;
                }
            }
            if (what.particles)
                for (const ParticleNow& n : m_particlesNow)
                {
                    st.particles++;
                    if (!n.blend)
                        continue;
                    float blended[3];
                    for (int i = 0; i < 3; i++)
                        blended[i] = n.before[i] + t * (n.now[i] - n.before[i]);
                    j.Save(m, n.address + m_layout.particlePosition, 12);
                    m.SetVec(n.address + m_layout.particlePosition, blended);
                    st.particlesBlended++;
                }
        }

        // A step's own picture drawn between (a display that isn't a whole
        // multiple of 60 Hz: its last picture of the step falls short of the
        // step): the poses blended as for an in-between picture and put back
        // once it has been played, but what the render changes each time it
        // runs kept, as the real picture's would be. A camera's history (its
        // update copies its state to its previous key at each render) is left
        // as the real picture would leave it, and the cameras' records (the
        // next in-between picture's start) are the step's real poses. A
        // particle the render moved itself keeps its move (Most Wanted's birds
        // at 90 Hz hung in the air otherwise).
        void BeginOwn(const Mem& m, float t, uint32_t step, BlendWhat what)
        {
            m_own.Clear();
            m_ownCameras.clear();
            m_ownParticles.clear();
            if (what.cars)
                for (auto& [object, car] : m_cars)
                {
                    if (car.step != step)
                        continue;
                    float now[16], blended[16];
                    m.Matrix(object + m_layout.carMatrix, now);
                    if (blend::WorldCut(car.before, now, m_limits.carMove, m_limits.carTurn) || !blend::World(car.before, now, t, blended))
                        continue;
                    m_own.Save(m, object + m_layout.carMatrix, 64);
                    m.SetMatrix(object + m_layout.carMatrix, blended);
                }
            if (what.cameras)
                for (auto& [camera, last] : m_cameras)
                {
                    if (last.step >= step || step - last.step > 2)
                        continue;
                    float now[16], blended[16];
                    m.Matrix(camera, now);
                    if (!memcmp(now, last.m, sizeof(now)))
                        continue;
                    if (blend::ViewCut(last.m, now, m_limits.cameraMove, m_limits.cameraTurn) || !blend::View(last.m, now, t, blended))
                        continue;
                    OwnCamera c{ camera, std::vector<uint8_t>(m.base + camera, m.base + camera + StateBytes()) };
                    m_ownCameras.push_back(std::move(c));
                    const uint16_t fov = m_layout.cameraFov ? m.U16(camera + m_layout.cameraFov) : 0;
                    m.SetMatrix(camera, blended);
                    BlendFov(m, camera, last.fov, t);
                    // The next in-between picture starts from this step's real pose.
                    memcpy(last.m, now, sizeof(now));
                    last.fov = fov;
                    last.step = step;
                }
            if (what.particles)
                for (const ParticleNow& n : m_particlesNow)
                {
                    if (!n.blend)
                        continue;
                    float blended[3];
                    for (int i = 0; i < 3; i++)
                        blended[i] = n.before[i] + t * (n.now[i] - n.before[i]);
                    OwnParticle o{ n.address, {}, {} };
                    memcpy(o.now, n.now, sizeof(o.now));
                    memcpy(o.blended, blended, sizeof(o.blended));
                    m_ownParticles.push_back(o);
                    m.SetVec(n.address + m_layout.particlePosition, blended);
                }
        }
        void EndOwn(const Mem& m)
        {
            m_own.RestoreAll(m);
            for (const OwnParticle& o : m_ownParticles)
            {
                float cur[3], put[3];
                m.Vec(o.address + m_layout.particlePosition, cur);
                const bool moved = memcmp(cur, o.blended, sizeof(cur)) != 0;
                for (int i = 0; i < 3; i++)
                    put[i] = moved ? o.now[i] + (cur[i] - o.blended[i]) : o.now[i];
                m.SetVec(o.address + m_layout.particlePosition, put);
                (moved ? m_ownParticlesMoved : m_ownParticlesKept)++;
            }
            m_ownParticles.clear();
            for (const OwnCamera& c : m_ownCameras)
            {
                memcpy(m.base + c.camera, c.state.data(), c.state.size());
                if (m_layout.cameraHistory)
                    memcpy(m.base + c.camera + m_layout.cameraHistory, c.state.data(), c.state.size());
            }
            m_ownCameras.clear();
        }

        // Each car updated at `step` (the trails' rings etc. are saved per car).
        template <typename F>
        void ForEachCarAt(uint32_t step, F&& fn) const
        {
            for (const auto& [object, car] : m_cars)
                if (car.step == step)
                    fn(object);
        }

        // Forget what wasn't seen for a while (render objects are freed and reused).
        void Prune(uint32_t step)
        {
            std::erase_if(m_cars, [&](const auto& kv) { return step - kv.second.step > 300; });
            std::erase_if(m_cameras, [&](const auto& kv) { return step - kv.second.step > 300; });
            std::erase_if(m_particles, [&](const auto& kv) { return step - kv.second.step > 2; });
        }

        size_t Cars() const { return m_cars.size(); }
        size_t Cameras() const { return m_cameras.size(); }
        size_t ParticlesNow() const { return m_particlesNow.size(); }
        std::pair<uint64_t, uint64_t> TakeOwnParticleCounts()
        {
            const auto r = std::pair{ m_ownParticlesMoved, m_ownParticlesKept };
            m_ownParticlesMoved = m_ownParticlesKept = 0;
            return r;
        }

    private:
        uint32_t StateBytes() const { return m_layout.cameraState ? m_layout.cameraState : 64; }
        void BlendFov(const Mem& m, uint32_t camera, uint16_t lastFov, float t) const
        {
            if (!m_layout.cameraFov)
                return;
            const uint16_t fov = m.U16(camera + m_layout.cameraFov);
            if (lastFov && fov && std::abs(int(fov) - int(lastFov)) < 4096)
                m.SetU16(camera + m_layout.cameraFov, uint16_t(std::lround(float(lastFov) + t * float(int(fov) - int(lastFov)))));
        }

        struct Car
        {
            float before[16] = {}, after[16] = {};
            uint32_t step = 0;
        };
        struct Camera
        {
            float m[16] = {};
            uint16_t fov = 0;
            uint32_t step = 0;
        };
        struct Particle
        {
            float pos[3] = {};
            uint32_t step = 0;
        };
        struct ParticleNow
        {
            uint32_t address;
            float now[3], before[3];
            bool blend;
        };
        struct OwnCamera
        {
            uint32_t camera;
            std::vector<uint8_t> state;
        };
        struct OwnParticle
        {
            uint32_t address;
            float now[3], blended[3];
        };
        Layout m_layout;
        Limits m_limits;
        std::unordered_map<uint32_t, Car> m_cars;
        std::unordered_map<uint32_t, Camera> m_cameras;
        std::unordered_map<uint32_t, Particle> m_particles;
        std::vector<ParticleNow> m_particlesNow;
        Journal m_own;
        std::vector<OwnCamera> m_ownCameras;
        std::vector<OwnParticle> m_ownParticles;
        uint64_t m_ownParticlesMoved = 0, m_ownParticlesKept = 0;
    };

    // ---------------------------------------------------------------
    // A step's pictures: their fractions of the way from the last step, in
    // order, the last its own (1: the real picture; less: a step drawn only
    // between). Main loop thread.
    struct FractionInput
    {
        bool enabled = false;          // Smooth Motion (else the RENDER2 diagnostic: 1/2, 1)
        bool overloaded = false;       // LoadCheck: an even 60 for now
        bool settleOn = true;          // the settle after a load or a long hitch
        int settleShortSteps = 0;      // > 0: the settle after a hitch (a gap under kLoadGapNs) or a quiet resume, in steps
        int64_t quietResumeNs = 0;     // the last resume of the guest clocks after which the world is where it was (our screens)
        int forcedPictures = 0;        // NFSMW_HFR_PICTURES (2-4; 0: the display's)
        const std::vector<std::vector<float>>* forced = nullptr;  // NFSMW_HFR_FRACTIONS (DIAGNOSTIC)
        int picturesPerStep = 1;       // video::HfrPicturesPerStep
        bool grid = false;             // video::HfrGrid: a refresh grid that isn't a multiple of 60 Hz
        double gridPeriodNs = 0;
        int64_t gridNs = 0;
        double stepNs = 1e9 / 60.0;    // the guest vblank's period
        int64_t lastVblankNs = 0;      // video::LastGuestVblank
        uint32_t steps = 1;            // world steps since the last real picture
        int64_t nowNs = 0;
    };

    class Fractions
    {
    public:
        static constexpr int64_t kSettleGapNs = 100'000'000;  // a render entry this long after the last: a load, a hitch
        static constexpr int kSettleSteps = 60;               // then this many steps without pictures between
        static constexpr int64_t kLoadGapNs = 1'000'000'000;  // a longer gap: a load (FractionInput::settleShortSteps)
        // How long after the guest vblank that releases a step its last
        // picture is shown on a grid: a step more than the vblank, and the
        // time to draw them.
        static constexpr int64_t kGridLeadNs = 5'000'000;

        // The step's pictures (count 1-4) into f (fractions) and targets (a
        // grid's refreshes, steady ns; 0: the usual way). `settled`: a load
        // or a long hitch was seen just now (its time is the hitch's).
        int Next(const FractionInput& in, float f[4], int64_t targets[4], bool& settled)
        {
            settled = false;
            for (int i = 0; i < 4; i++)
                targets[i] = 0;
            if (!in.enabled)
            {
                f[0] = 0.5f;
                f[1] = 1.0f;
                return 2;
            }
            if (in.settleOn && m_lastEntry && in.nowNs - m_lastEntry > kSettleGapNs)
            {
                if (m_settle == 0)
                    settled = true;
                const bool quiet = in.quietResumeNs > m_lastEntry || in.nowNs - m_lastEntry < kLoadGapNs;
                m_settle = in.settleShortSteps > 0 && quiet ? in.settleShortSteps : kSettleSteps;
            }
            m_lastEntry = in.nowNs;
            if (m_settle > 0)
            {
                m_settle--;
                f[0] = 1.0f;
                return 1;
            }
            if (in.overloaded)
            {
                f[0] = 1.0f;
                return 1;
            }
            if (in.forced && !in.forced->empty())
            {
                const std::vector<float>& step = (*in.forced)[m_cycle++ % in.forced->size()];
                const int n = int(std::min<size_t>(step.size(), 4));
                for (int i = 0; i < n; i++)
                    f[i] = step[i];
                return n;
            }
            const int n = in.forcedPictures ? in.forcedPictures : std::clamp(in.picturesPerStep, 1, 4);
            if (n == 1 && in.grid)
            {
                // A picture for each refresh between the last step's last
                // picture and this step's. `from` moves on a step at a time,
                // so each step's pictures follow the last one's; back on the
                // vblank's when that's more than 1.5 steps off (game/hfr.cpp
                // has the measurements behind it).
                const double byVblank = double(in.lastVblankNs) + 2.0 * in.stepNs + double(kGridLeadNs);
                m_gridFrom += in.stepNs * double(std::max<uint32_t>(in.steps, 1));
                if (!(std::fabs(m_gridFrom - byVblank) <= 1.5 * in.stepNs))
                    m_gridFrom = byVblank;
                if (const int count = grid::Pictures(double(in.gridNs), in.gridPeriodNs, in.stepNs, m_gridFrom, f, targets))
                    return count;
            }
            for (int i = 0; i < n; i++)
                f[i] = float(i + 1) / float(n);
            return n;
        }
        int SettleLeft() const { return m_settle; }

    private:
        int m_settle = 0;
        int64_t m_lastEntry = 0;
        double m_gridFrom = 0;
        uint32_t m_cycle = 0;
    };

    // ---------------------------------------------------------------
    // Render passes an in-between picture can leave out (their targets kept
    // from the real picture). Which passes exist is the game's; the masks
    // and their names are shared.
    enum SkipPass : uint32_t
    {
        kSkipShadow = 1, kSkipMirror = 2, kSkipEnv = 4, kSkipLum = 8
    };
    inline uint32_t ParseSkip(const char* v)
    {
        const std::string s = v ? v : "";
        uint32_t m = 0;
        if (s.find("shadow") != std::string::npos || s == "all")
            m |= kSkipShadow;
        if (s.find("view4") != std::string::npos || s.find("mirror") != std::string::npos || s == "all")
            m |= kSkipMirror;
        if (s.find("env") != std::string::npos || s == "all")
            m |= kSkipEnv;
        if (s.find("lum") != std::string::npos)
            m |= kSkipLum;
        return m;
    }
    inline std::string SkipNames(uint32_t m)
    {
        std::string out;
        for (auto [bit, name] : { std::pair{ kSkipShadow, "the shadow maps" }, std::pair{ kSkipEnv, "the environment map" },
                 std::pair{ kSkipMirror, "the mirror" }, std::pair{ kSkipLum, "the luminance measurement" } })
            if (m & bit)
                out += (out.empty() ? "" : ", ") + std::string(name);
        return out.empty() ? "nothing" : out;
    }

    // ---------------------------------------------------------------
    // An overrun: a game frame right after the last drawn one ran two world
    // steps or more, after a second of frames of one each, while in-between
    // pictures were drawn. Only two within kWindowNs count (one comes with a
    // load's or a pipeline's hitch at 60 too), and none within kGraceNs of a
    // change of the load check's step. Main loop thread.
    class Overruns
    {
    public:
        static constexpr int64_t kWindowNs = 2'000'000'000, kGraceNs = 2'000'000'000;
        // frames / multiStep / noStep: game::FrameTimeStats' counts now.
        // True: an overrun that counts (the load check takes it).
        bool Note(uint64_t frames, uint64_t multiStep, uint64_t noStep, bool lastDrewBetween, int64_t now, int64_t resumedAt)
        {
            bool counts = false;
            const bool next = frames == m_lastFrames + 1, multi = multiStep != m_lastMultiStep;
            if (next && multi && lastDrewBetween && m_steady >= 60 && now - resumedAt >= kGraceNs)
            {
                if (m_lastOverrun && now - m_lastOverrun < kWindowNs)
                    counts = true;
                m_lastOverrun = now;
            }
            m_steady = next && !multi && noStep == m_lastNoStep ? m_steady + 1 : 0;
            m_lastFrames = frames;
            m_lastMultiStep = multiStep;
            m_lastNoStep = noStep;
            return counts;
        }

    private:
        uint64_t m_lastFrames = 0, m_lastMultiStep = 0, m_lastNoStep = 0;
        uint32_t m_steady = 0;
        int64_t m_lastOverrun = 0;
    };

    // ---------------------------------------------------------------
    // The load check (game/hfr.cpp's NoteFrameCost, as a class). Command
    // processor thread: Note at each real picture's swap; main loop thread:
    // Overloaded / Level; any thread: RequestSixty, NoteOverran, NoteHitch.
    //   - full in-between pictures go lite (the lite set of passes left out)
    //     when kLateOfRecent of the last kRecent frames with them cost more
    //     than kBudgetMs, or a counted overrun, or (off Apple's systems) a
    //     sustained average over kSustainMs; lite ones go to none (an even
    //     60) the same way; none come back lite once two pictures a step
    //     would cost < kResumeMs in 90% of kResumeWindow frames (or after
    //     twice the hold), lite go full after their hold or when affordable.
    //   - RequestSixty: an even 60 for at least that long, now: 1 a picture
    //     shown on another refresh than the others (a ghost: its hold from
    //     hfr_late_hold.h), 2 a cut (our settings, a resume, a new grid).
    class LoadCheck
    {
    public:
        static constexpr double kBudgetMs = 19.0, kResumeMs = 16.0, kSustainMs = 17.0;
        static constexpr uint32_t kRecent = 8, kLateOfRecent = 4, kResumeWindow = 120, kSustainFrames = 60;
        static constexpr int64_t kFirstHoldNs = 2'000'000'000, kMaxHoldNs = 16'000'000'000, kRecentResumeNs = 30'000'000'000,
                                 kHoldResetNs = 60'000'000'000;
        static constexpr int64_t kFirstLiteHoldNs = 10'000'000'000, kMaxLiteHoldNs = 120'000'000'000;
        static constexpr int64_t kCutHoldNs = 2'000'000'000;

        struct Config
        {
            bool enabled = true;       // NFSMW_HFR_LOAD=0: no check
            bool sustainCheck = true;  // off Apple's systems
            bool hasLite = true;       // a lite set exists (passes the lite step leaves out)
            // A rate the player chose (Android's Target FPS 90/120): kept whatever the pictures cost (no lite step,
            // no even 60 for the load, an overrun or a ghost); only the cuts' short holds (RequestSixty with why 2,
            // at most kCutHoldNs) stop the in-between pictures, and they come back as soon as the hold is over.
            bool fixed = false;
        };
        LoadCheck() = default;
        explicit LoadCheck(Config c) : m_config(c) {}
        void Configure(Config c) { m_config = c; }

        bool Overloaded() const { return m_overloaded.load(std::memory_order_relaxed); }
        int Level() const { return m_level.load(std::memory_order_relaxed); }  // 0 full, 1 lite
        int64_t ResumedAt() const { return m_resumedNs.load(std::memory_order_relaxed); }
        float BetweenShare() const { return m_betweenShare.load(std::memory_order_relaxed); }
        uint64_t Overloads() const { return m_overloads; }
        void NoteOverran() { m_overran.store(true, std::memory_order_relaxed); }
        void NoteHitch(int64_t now) { m_hitchNs.store(now, std::memory_order_relaxed); }

        void RequestSixty(int64_t holdNs, int why)
        {
            if (!m_config.enabled)
                return;
            int64_t cur = m_forceHoldNs.load(std::memory_order_relaxed);
            while (cur < holdNs && !m_forceHoldNs.compare_exchange_weak(cur, holdNs, std::memory_order_relaxed))
            {
            }
            const int w = m_forceWhy.load(std::memory_order_relaxed);
            if (why == 1 || w == 0)
                m_forceWhy.store(why, std::memory_order_relaxed);
        }
        void NoteLatePicture()
        {
            if (m_config.enabled && !m_config.fixed && !Overloaded())
                RequestSixty(late::kFirstNs, 1);
        }

        // An in-between picture's command-processor time and the real
        // picture's after it (ms): their share (an EMA), the estimate of a
        // step's two pictures while lite or at 60.
        void NotePictureCost(bool between, double cpMs)
        {
            if (between)
                m_lastBetween = cpMs;
            else if (m_lastBetween >= 0)
            {
                m_emaBetween = m_emaBetween ? m_emaBetween * 0.98 + m_lastBetween * 0.02 : m_lastBetween;
                m_emaReal = m_emaReal ? m_emaReal * 0.98 + cpMs * 0.02 : cpMs;
                m_lastBetween = -1;
                if (m_emaReal > 0.5)
                    m_betweenShare.store(float(std::clamp(m_emaBetween / m_emaReal, 0.25, 1.25)), std::memory_order_relaxed);
            }
        }

        // Command processor thread, at a real picture's swap: the frame's
        // command processor and GPU time (ms) since the last one, and
        // whether it had in-between pictures. `log` gets a line at each
        // change of step.
        template <typename Log>
        void Note(double cpMs, double gpuMs, bool hadBetween, int64_t now, Log&& log)
        {
            if (!m_config.enabled)
                return;
            State& l = m_state;
            if (m_config.fixed)
            {
                // The chosen rate: a cut holds the in-between pictures back for its short hold, nothing else does.
                m_overran.store(false, std::memory_order_relaxed);
                if (const int64_t req = m_forceHoldNs.exchange(0, std::memory_order_relaxed))
                {
                    m_forceWhy.store(0, std::memory_order_relaxed);
                    const int64_t hold = std::min(req, kCutHoldNs);
                    if (!Overloaded())
                    {
                        m_overloads++;
                        m_overloaded.store(true, std::memory_order_relaxed);
                        log(Fmt("no in-between pictures for %.0f s: a cut (the settings open or just closed, a resume, the refresh grid "
                                "measured anew); the chosen rate is kept otherwise", double(hold) / 1e9));
                    }
                    l.since = now;
                    l.hold = hold;
                    return;
                }
                if (Overloaded() && now - l.since >= l.hold)
                {
                    m_overloaded.store(false, std::memory_order_relaxed);
                    m_resumedNs.store(now, std::memory_order_relaxed);
                    log("in-between pictures again: the cut's hold is over");
                }
                return;
            }
            const double cost = std::max(cpMs, gpuMs);
            if (const int64_t req = m_forceHoldNs.exchange(0, std::memory_order_relaxed))
            {
                const int why = m_forceWhy.exchange(0, std::memory_order_relaxed);
                int64_t hold = req;
                late::Kind kind = late::Kind::kFirst;
                if (why == 1)
                {
                    kind = late::Next(l.ghost, now, l.resumedAt, m_hitchNs.load(std::memory_order_relaxed));
                    hold = std::max(hold, l.ghost.hold);
                }
                const bool was = Overloaded();
                if (!was || hold > l.hold - (now - l.since))
                {
                    l.since = now;
                    l.hold = hold;
                    l.costCount = l.costNext = 0;
                }
                if (!was)
                {
                    l.overloadedAt = now;
                    l.emaFrames = 0;
                    std::fill(std::begin(l.late), std::end(l.late), false);
                    m_overloads++;
                    m_overloaded.store(true, std::memory_order_relaxed);
                    log(std::string("no in-between pictures for now: ") +
                        (why == 1 ? std::string("a picture was shown on another refresh than the others (a ghost, ") + late::Name(kind) + ")"
                                  : std::string("a cut (the settings open or just closed, a resume, the refresh grid measured anew)")) +
                        Fmt("; back after %.0f s once two pictures a step would take < %.1f ms in 90%% of %u frames", double(hold) / 1e9, kResumeMs,
                            kResumeWindow));
                }
                return;
            }
            if (!Overloaded())
            {
                const bool overran = m_overran.exchange(false, std::memory_order_relaxed);
                if (!hadBetween && !overran)
                    return;
                l.late[l.next++ % kRecent] = cost > kBudgetMs;
                uint32_t late = 0;
                for (bool b : l.late)
                    late += b;
                bool sustained = false;
                if (m_config.sustainCheck && hadBetween)
                {
                    l.ema = l.emaFrames ? l.ema * (29.0 / 30.0) + cost / 30.0 : cost;
                    l.emaFrames++;
                    sustained = l.emaFrames >= kSustainFrames && l.ema > kSustainMs;
                }
                if (late < kLateOfRecent && !overran && !sustained)
                {
                    // Lite: full ones again once a step's two full pictures look
                    // affordable, or as a try after the lite hold.
                    if (const int level = Level(); level >= 1)
                    {
                        const double share = BetweenShare();
                        l.liteCosts[l.liteNext++ % kResumeWindow] = float(cost * 2.0 / (1.0 + share));
                        l.liteCount = std::min(l.liteCount + 1, kResumeWindow);
                        const float p90 = l.liteCount == kResumeWindow ? P90(l.liteCosts) : 1e9f;
                        const bool affordable = p90 < kResumeMs && now - l.liteSince >= kFirstHoldNs;
                        if (affordable || now - l.liteSince >= l.liteHold)
                        {
                            m_level.store(level - 1, std::memory_order_relaxed);
                            l.emaFrames = 0;
                            l.fullTriedAt = now;
                            m_resumedNs.store(now, std::memory_order_relaxed);
                            log(Fmt("full in-between pictures again: %s (lite for %.0f s without an overload; two full pictures a step would have "
                                    "taken %.1f ms or less in 90%% of the last %u frames)", affordable ? "affordable" : "trying",
                                double(now - l.liteSince) / 1e9, double(p90), kResumeWindow));
                        }
                    }
                    return;
                }
                const std::string why = overran ? std::string("a frame with them ran two world steps")
                    : sustained ? Fmt("%.1f ms a frame on average with them", l.ema)
                                : Fmt("%u of the last %u frames with them took more than %.1f ms of the command processor or the GPU", late, kRecent, kBudgetMs);
                // Full ones too heavy: lite ones first.
                if (Level() == 0 && m_config.hasLite)
                {
                    l.emaFrames = 0;
                    if (l.fullTriedAt && now - l.fullTriedAt < kRecentResumeNs)
                        l.liteHold = std::min(l.liteHold * 2, kMaxLiteHoldNs);
                    else if (!l.liteHold || now - l.liteSince >= kHoldResetNs)
                        l.liteHold = kFirstLiteHoldNs;
                    l.liteSince = now;
                    l.liteCount = l.liteNext = 0;
                    std::fill(std::begin(l.late), std::end(l.late), false);
                    m_level.store(1, std::memory_order_relaxed);
                    m_resumedNs.store(now, std::memory_order_relaxed);
                    log(Fmt("lite in-between pictures for now: %s (the last frame: %.1f ms of the command processor, %.1f of the GPU); full ones "
                            "again after %.0f s without an overload", why.c_str(), cpMs, gpuMs, double(l.liteHold) / 1e9));
                    return;
                }
                // Again soon after a resume: twice the hold; a lone overrun a
                // while after the last overload starts it over.
                if (l.resumedAt && now - l.resumedAt < kRecentResumeNs)
                    l.hold = std::min(l.hold * 2, kMaxHoldNs);
                else if (overran && now - l.overloadedAt >= kHoldResetNs)
                    l.hold = kFirstHoldNs;
                l.overloadedAt = now;
                std::fill(std::begin(l.late), std::end(l.late), false);
                l.since = now;
                l.costCount = l.costNext = 0;
                m_overloads++;
                l.emaFrames = 0;
                m_overloaded.store(true, std::memory_order_relaxed);
                log(Fmt("no in-between pictures for now: %s (the last frame: %.1f ms of the command processor, %.1f of the GPU); back when two "
                        "pictures would take < %.1f ms in 90%% of %u frames (an in-between picture %.2f of a real one), after %.0f s at least "
                        "(overload %llu)", why.c_str(), cpMs, gpuMs, kResumeMs, kResumeWindow, double(BetweenShare()), double(l.hold) / 1e9,
                    (unsigned long long)m_overloads));
                return;
            }
            // Overloaded: one picture a step; with its in-between picture
            // the step would take (1 + its share) times this.
            l.costs[l.costNext++ % kResumeWindow] = float((1.0 + BetweenShare()) * cost);
            l.costCount = std::min(l.costCount + 1, kResumeWindow);
            if (l.costCount < kResumeWindow || now - l.since < l.hold)
                return;
            const float p90 = P90(l.costs);
            const bool tryAnyway = now - l.since >= 2 * l.hold;
            if (p90 >= kResumeMs && !tryAnyway)
                return;
            l.resumedAt = now;
            m_resumedNs.store(now, std::memory_order_relaxed);
            if (m_config.hasLite)
            {
                m_level.store(1, std::memory_order_relaxed);
                l.liteSince = now;
                l.liteCount = l.liteNext = 0;
                if (!l.liteHold)
                    l.liteHold = kFirstLiteHoldNs;
            }
            m_overloaded.store(false, std::memory_order_relaxed);
            log(Fmt("in-between pictures again%s: %s (two pictures a step would have taken %.1f ms or less in 90%% of the last %u frames)",
                Level() >= 1 ? ", lite" : "", p90 < kResumeMs ? "affordable" : "trying", double(p90), kResumeWindow));
        }

    private:
        template <typename... A>
        static std::string Fmt(const char* f, A... a)
        {
            char buf[512];
            snprintf(buf, sizeof buf, f, a...);
            return buf;
        }
        static float P90(const float (&v)[kResumeWindow])
        {
            float sorted[kResumeWindow];
            std::copy(std::begin(v), std::end(v), sorted);
            std::nth_element(sorted, sorted + kResumeWindow * 9 / 10, sorted + kResumeWindow);
            return sorted[kResumeWindow * 9 / 10];
        }
        struct State
        {
            bool late[kRecent] = {};
            uint32_t next = 0;
            float costs[kResumeWindow] = {};
            uint32_t costCount = 0, costNext = 0;
            int64_t since = 0, hold = kFirstHoldNs, resumedAt = 0, overloadedAt = 0;
            int64_t liteSince = 0, liteHold = 0, fullTriedAt = 0;
            float liteCosts[kResumeWindow] = {};
            uint32_t liteCount = 0, liteNext = 0;
            double ema = 0;
            uint32_t emaFrames = 0;
            late::Hold ghost;
        };
        Config m_config;
        State m_state;  // command processor thread
        uint64_t m_overloads = 0;
        std::atomic<bool> m_overloaded{ false }, m_overran{ false };
        std::atomic<int> m_level{ 0 };
        std::atomic<int64_t> m_resumedNs{ 0 }, m_hitchNs{ 0 }, m_forceHoldNs{ 0 };
        std::atomic<int> m_forceWhy{ 0 };
        std::atomic<float> m_betweenShare{ 1.0f };
        double m_emaBetween = 0, m_emaReal = 0, m_lastBetween = -1;  // command processor thread
    };
}
