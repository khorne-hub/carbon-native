// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// nfsc-android: the game's own graphics options our settings offer (Settings >
// Graphics > The game's, port/port_settings.h game_*), where Carbon's code
// decides them. Only Android has those settings; elsewhere the game runs as is.
//
//   - Motion blur: the pass (sub_825070F0, entered from 0x824ED9AC and
//     0x8251F12C) draws only when sub_82506AA0 says so: that function weighs
//     the player's camera speed (its view's camera state, 480 bytes a player
//     at 0x82C72000 + 8656) against the thresholds at 0x82C65324/+28 and
//     returns a bool in r3 (its blur parameters into r5). Off: it says no,
//     and the pass returns at once (0x8250711C).
//
//   - The engine's views (eView, constructed by sub_824DC640): 28 of 0x70
//     bytes at 0x82FD7090, in the order of the EVIEW_* names table at
//     0x82B73B90 (FLAILER, PLAYER1, PLAYER2, PLAYER1_RVM, PLAYER1_REFLECTION,
//     ... ENVMAP0F..ENVMAP0D = 22..27). +0x04 the name, +0x08 the id, +0x0C
//     Active (a byte), +0x2C PixelMinSize. The frame's render list is built
//     by sub_824F00E0 (main thread): what we change, we change at its start.
//
//   - The cars keep the game's own PixelMinSize. A car's draw, sub_825A4278
//     (CarRenderInfo::Render: r3 the car's render info, r4 the view; Most
//     Wanted's CarRender.cpp), skips a car that covers fewer pixels than the
//     view's PixelMinSize (eView::GetPixelSize, sub_822C99A0: radius x H /
//     distance; the compare at 0x825A43E0-0x825A4438), and so does its
//     lights' draw (RenderFlares, sub_825AA5E0, r3 the view, through
//     sub_825A3718). The world detail raises PixelMinSize for the scenery;
//     at Low (40 px) or Very low (64) that also hid every car until it was
//     some 40 or 25 m away: traffic, rivals and cops appeared in front of
//     the player out of nothing (the game's 12 px draws a car from ~130 m).
//     Both draws now run with the game's value (put back right after).
//
//   - Shadows: the players' render list (sub_824EDFE0) records some draws
//     straight into numbered buckets of the frame's command list (begin
//     sub_825047B0, end sub_82504978) and queues a command that draws a bucket
//     on the render thread (sub_8251BF58 -> sub_8251F0F8, whose record holds
//     +8 the view, +12 the bucket's name, +16 its number): "WorldModelShadow"
//     (the world models' shadows, sub_825C4898) and "WorldModelShadowRVM" (the
//     mirror's, sub_824EFA40). Off: those buckets aren't drawn (the next frame
//     records them afresh). The shadow under each car: a car's draw
//     (sub_825A4278, CarRenderInfo::Render) calls sub_825A7338 for it, the
//     car's "CARSHADOW" texture (its render info +1020) on the ground, outside
//     reflections (Most Wanted's DrawAmbientShadow); off, it returns at once.
//
//   - Bloom: the visual treatment (sub_82507908, the frame's last pass of the
//     game) adds the bloom picture times fBloomScale (visualtreatment.fx: its
//     handle at +136 of the effect at 0x82C652C4; the effect's SetFloat is
//     sub_824EAE88). Off: 0 there, and the post-processing chain
//     (sub_824ECBE8) skips the "DownScaleForBloom" downscales that make it
//     (sub_8250C588; not those of the speed blur's own chain, sub_82506580).
//
//   - Particles: the emitters' draw (sub_824E0190, its "EMITTER_SYSTEM"
//     texture pages: smoke, sparks, dust, rain) and the next effects list
//     (sub_82510160, also skipped while the game pauses its rendering: the
//     byte at 0x82C65044). Off: neither draws.
#include <stdafx.h>
#include <kernel/function.h>
#include <game/hfr.h>
#include <game/hud_layout.h>
#include <gpu/command_processor.h>
#include "car_cube.h"
#include "scenery_detail.h"

#ifdef __ANDROID__
#include <port/port_settings.h>
#include <video/frame_rate.h>
#include <video/presenter.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>
#endif

extern "C" PPC_FUNC(__imp__sub_82506AA0);
extern "C" PPC_FUNC(__imp__sub_824F00E0);
extern "C" PPC_FUNC(__imp__sub_825A4278);
extern "C" PPC_FUNC(__imp__sub_825AA5E0);
extern "C" PPC_FUNC(__imp__sub_822C99A0);
extern "C" PPC_FUNC(__imp__sub_8236AAE8);
extern "C" PPC_FUNC(__imp__sub_8231DEC8);
extern "C" PPC_FUNC(__imp__sub_8251F0F8);
extern "C" PPC_FUNC(__imp__sub_825A7338);
extern "C" PPC_FUNC(__imp__sub_824ECBE8);
extern "C" PPC_FUNC(__imp__sub_82506580);
extern "C" PPC_FUNC(__imp__sub_8250C588);
extern "C" PPC_FUNC(__imp__sub_82507908);
extern "C" PPC_FUNC(__imp__sub_824EAE88);
extern "C" PPC_FUNC(__imp__sub_824E0190);
extern "C" PPC_FUNC(__imp__sub_82510160);

PPC_FUNC(sub_82506AA0)
{
#ifdef __ANDROID__
    if (port::P().gameMotionBlur == 0)
    {
        ctx.r3.u64 = 0;
        return;
    }
#endif
    __imp__sub_82506AA0(ctx, base);
}

#ifdef __ANDROID__
namespace
{
    constexpr uint32_t kViews = 0x82FD7090;
    constexpr uint32_t kViewSize = 0x70;
    constexpr uint32_t kViewCount = 28;
    constexpr uint32_t View(uint32_t id) { return kViews + id * kViewSize; }

    // Development: poke.txt beside nfsc-port.ini, re-read when it changes: lines "ADDR b|w|f VALUE [PERIOD PHASE]"
    // written at the start of every render list (with a period: only on frames where frame % PERIOD == PHASE),
    // and "views" to log the views' Active flags and PixelMinSize every 5 s.
    struct Poke { uint32_t addr; char kind; uint32_t value; uint32_t period, phase; };
    std::vector<Poke> s_pokes;
    bool s_logViews = false;
    std::filesystem::file_time_type s_pokeTime{};
    bool s_pokeFile = false;
    uint64_t s_frame = 0;
    // Real pictures only (Smooth Motion's in-between ones leave the cube alone): the cube's faces in turn.
    uint64_t s_realFrame = 0;
    // NFSC_POKE=1 (env.txt): read poke.txt.
    const bool s_pokeDev = [] { const char* v = std::getenv("NFSC_POKE"); return v && v[0] == '1'; }();
    float s_carLodPoke = 0.0f;  // "set carlod N" (tenths: 25 = x2.5), measuring; 0: the world detail's (ApplyCarLod)
    float s_copLodPoke = 0.0f;  // "set coplod N" (tenths), measuring; 0: the world detail's (CopLodFactor)
    bool s_flaresOff = false;   // "set flares 0": the cars' lights not drawn (measuring only)
    float s_racerLodPoke = 0.0f;  // "set racerlod N" (tenths): the same for the racing cars, the player's too (pictures only)
    // The rear-view mirror is off in this port, always (the owner's call, 2026-11-25: the look-back button covers it):
    // "set mirror 1" (measuring only) gives the game its own way again.
    bool s_mirrorGame = false;
    // "set envoff N" (measuring only), the cars' reflections Off another way: 1 the faces never drawn again (the cars
    // keep reading the cube as it last was: frozen with what it showed, the garage's in a race), 2 drawn whole as usual
    // when the game turns the cube on or Off starts, then frozen (a snapshot of that place); 0 the option's own (the
    // same faces, their draws left out: a cube of one plain colour, car_cube.h).
    int s_envOffMode = 0;
    bool s_cubeBlank = false;  // the option Off (mode 0): the renderer leaves out the draws into the cube's faces
    // Measuring the parts of Shadows, Bloom and Particles off: "set shadowparts N" (bit 0 the world models', bit 1 the
    // cars' own, bit 2 the whole CarAmbientShadow bucket: the cars' draws issued straight, not only the shadow), "set
    // bloomchain 1" (bloom off leaves out the downscales too: NOT exact, see sub_8250C588), "set fx2 0" (particles off
    // keeps the second list).
    int s_shadowParts = 3;
    bool s_bloomChain = false, s_fx2 = true;

    void ReadPokes()
    {
        std::error_code ec;
        const auto path = port::DataDir() / "poke.txt";
        const auto t = std::filesystem::last_write_time(path, ec);
        if (ec)
        {
            if (s_pokeFile)
                fprintf(stderr, "[detail] poke.txt gone: no pokes\n");
            s_pokes.clear();
            s_logViews = false;
            s_pokeFile = false;
            return;
        }
        if (s_pokeFile && t == s_pokeTime)
            return;
        s_pokeFile = true;
        s_pokeTime = t;
        s_pokes.clear();
        s_logViews = false;
        FILE* f = std::fopen(path.c_str(), "r");
        if (!f)
            return;
        char line[256];
        while (std::fgets(line, sizeof(line), f))
        {
            if (std::strncmp(line, "views", 5) == 0)
            {
                s_logViews = true;
                continue;
            }
            char key[32] = {};
            int iv = 0;
            if (std::sscanf(line, "set %31s %d", key, &iv) == 2)  // "set world|env|road|mirror|blur|scale|rate|tone|ui|carlod N", live
            {
                port::Prefs& pr = port::P();
                if (!std::strcmp(key, "world")) pr.gameWorldDetail = iv;
                else if (!std::strcmp(key, "env")) pr.gameCarReflections = iv;
                else if (!std::strcmp(key, "road")) pr.gameRoadReflection = iv != 0;
                else if (!std::strcmp(key, "mirror")) s_mirrorGame = iv != 0;
                else if (!std::strcmp(key, "envoff")) s_envOffMode = iv;
                else if (!std::strcmp(key, "blur")) pr.gameMotionBlur = iv;
                else if (!std::strcmp(key, "shadows")) pr.gameShadows = iv != 0;
                else if (!std::strcmp(key, "bloom")) pr.gameBloom = iv != 0;
                else if (!std::strcmp(key, "particles")) pr.gameParticles = iv != 0;
                else if (!std::strcmp(key, "lowend")) pr.lowEnd = iv;  // (Brick's textures: live)
                else if (!std::strcmp(key, "hue")) pr.hue = float(iv);
                else if (!std::strcmp(key, "tint")) pr.tint = float(iv) / 100.0f;
                else if (!std::strcmp(key, "shadowparts")) s_shadowParts = iv;
                else if (!std::strcmp(key, "bloomchain")) s_bloomChain = iv != 0;
                else if (!std::strcmp(key, "fx2")) s_fx2 = iv != 0;
                // (Measuring: the 3D resolution, live at the next swap; the frame rate forced, 0 lets go; the
                // presenter's tone pass and UI, video::SetPresentDev.)
                else if (!std::strcmp(key, "scale")) pr.sceneScale = iv;
                else if (!std::strcmp(key, "rate")) video::SetFrameRateOverride(iv);
                else if (!std::strcmp(key, "tone")) video::SetPresentDev(iv, -2);
                else if (!std::strcmp(key, "ui")) video::SetPresentDev(-2, iv);
                else if (!std::strcmp(key, "carlod")) s_carLodPoke = float(iv) / 10.0f;
                else if (!std::strcmp(key, "coplod")) s_copLodPoke = float(iv) / 10.0f;
                else if (!std::strcmp(key, "flares")) s_flaresOff = iv == 0;
                else if (!std::strcmp(key, "racerlod")) s_racerLodPoke = float(iv) / 10.0f;
                else if (game::scenery::Poke(key, iv)) {}  // "scnlod N" / "scnmin N" (scenery_detail.cpp)
                fprintf(stderr, "[detail] set %s %d\n", key, iv);
                continue;
            }
            Poke p{};
            char kind = 0;
            char value[64] = {};
            unsigned period = 0, phase = 0;
            const int n = std::sscanf(line, "%x %c %63s %u %u", &p.addr, &kind, value, &period, &phase);
            if (n < 3)
                continue;
            p.kind = kind;
            if (kind == 'f')
            {
                float v = std::strtof(value, nullptr);
                std::memcpy(&p.value, &v, 4);
            }
            else
                p.value = uint32_t(std::strtoul(value, nullptr, 0));
            p.period = n >= 4 ? period : 0;
            p.phase = n >= 5 ? phase : 0;
            s_pokes.push_back(p);
        }
        std::fclose(f);
        fprintf(stderr, "[detail] poke.txt: %zu pokes%s\n", s_pokes.size(), s_logViews ? ", views logged" : "");
        for (const Poke& p : s_pokes)
            fprintf(stderr, "[detail]   %08X %c %#x every %u (+%u)\n", p.addr, p.kind, p.value, p.period, p.phase);
    }

    void ApplyPokes(uint8_t* base)
    {
        for (const Poke& p : s_pokes)
        {
            if (p.period > 1 && s_frame % p.period != p.phase)
                continue;
            if (p.kind == 'b')
                PPC_STORE_U8(p.addr, uint8_t(p.value));
            else
                PPC_STORE_U32(p.addr, p.value);
        }
    }

    // The settings (port::P(), Settings > Graphics > The game's detail), at the start of each render list:
    //   - World detail: the players' views' PixelMinSize (the smallest object, in pixels, they still draw; the game
    //     sets 12 for PLAYER1): raised to kWorldDetailPixels. Written to stay (the culling may run after the list
    //     is built); the game's own value is kept, and taken again whenever the game changes it.
    //   - The cars' reflection cube: its six views (ENVMAP0F..D) are only built while Active (sub_824EF700 checks
    //     +0x0C of each): we leave some out each frame, in turn; the cube keeps their last picture. Off: all six,
    //     the cube made one plain colour first (car_cube.h).
    //   - The road's reflection (PLAYER1_REFLECTION, sub_824EEC30) and the rear-view mirror (PLAYER1_RVM,
    //     sub_824EFA40): left out the same way.
    //   Active is put back right after the list is built (RestoreActive): the game's own logic only sees its values.
    constexpr uint32_t kPlayer1 = 1, kPlayer2 = 2, kRvm = 3, kReflection = 4, kEnvFirst = 22;
    uint32_t s_pmsGame[3] = {}, s_pmsWritten[3] = {};
    uint8_t s_activeGame[kViewCount] = {};

    void SetPixelMin(uint8_t* base, uint32_t view, uint32_t pixels)
    {
        const uint32_t a = View(view) + 0x2C, cur = PPC_LOAD_U32(a);
        if (cur != s_pmsWritten[view])
            s_pmsGame[view] = cur;  // the game's (it set it, or this is the first time)
        const uint32_t want = std::max(s_pmsGame[view], pixels);
        if (want != cur)
            PPC_STORE_U32(a, want);
        s_pmsWritten[view] = want;
    }

    // Original reflections as on the console (Prefs::gameCarReflectionsConsole, nfsc-gpu4): three faces a real
    // picture while the game draws more than ~30 of them a second (on at 32, off at 28: no back and forth at the
    // edge), each face 30 times a second at 60 (the 360's own rate: the game runs at 30 there). The owner asked for it
    // on whenever the game goes above ~30: a race at 120 on the Galaxy (~44 real a second) sat on the old 45 and the
    // cube went back to 6 faces (+0.8-1.2 ms a picture). Galaxy S25 Ultra at 120 in the city: GPU -0.9 ms a picture,
    // +6 FPS shown. NFSC_ENV_HALF=0|1 overrides the option; =alt: on in odd 120-frame windows (A/B).
    const int s_envHalf = [] {
        const char* v = std::getenv("NFSC_ENV_HALF");
        return !v ? -1 : std::strcmp(v, "alt") == 0 ? 2 : v[0] == '1' ? 1 : 0;
    }();
    // The real pictures' interval, smoothed (ms), and the split on (above ~30 a second, with hysteresis).
    float s_realInterval = 33.3f;
    bool s_envSplitOn = false;

    // The cars' reflection cube Off (Prefs::gameCarReflections -1, for the smallest phones; nfsc-cubo): its six views
    // are left out, and the cube the cars' paint reads is made one plain colour first, so it never shows somewhere
    // else (left alone it keeps what it last showed: the garage's walls in a race). Each time Off starts or the game
    // turns the cube on (a race, the city, the garage), its faces are built for 3 frames with their draws left out
    // by the renderer (car_cube.h): cleared and resolved only. Then nothing: no list, no draw, no clear, no resolve.
    // (The game's own switch, EnableEnvMap at 0x82C65368, read only by the car's draw at 0x825A4634 as in Most
    // Wanted's CarRender.cpp, "EnableEnvMap == 0 || car_pixel_size < 5": its render flag changes nothing on the 360's
    // car shaders, the same picture with it at 0 (Moto g06, garage and city): not used.)

    bool EnvFaceThisFrame(uint32_t face, int level)
    {
        switch (level)
        {
        case 0: return s_realFrame % 12 == face * 2;      // a face every 2 frames: the cube in 12
        case 1: return s_realFrame % 6 == face;           // a face a frame: in 6
        case 2: return s_realFrame % 3 == face / 2;       // two a frame: in 3
        case 3: return s_realFrame % 2 == face % 2;       // three a frame: in 2 (NFSC_ENV_HALF)
        default: return true;                         // the game's: all six
        }
    }

    // The cars' models by size on screen (CarRenderInfo::Render, as Most Wanted's decomp has it: a car's body and
    // tires step down a LOD, to the simplest, for each threshold its size in pixels is below; culling is PixelMinSize's):
    // the racing cars' thresholds at 0x8205DBF0 {120, 25, 20, 10, 0} and the traffic's at 0x8205DC08 {80, 40, 20,
    // 10, 0}, read-only data the game only reads. With the world detail Low / Very low they're raised (x1.5 / x2.5;
    // NFSC_CAR_LOD=<factor> overrides): cars that look the same at the 3D resolution take their simpler models
    // sooner, with fewer draws. The racing cars' first one stays: the player's car (~300 px behind it) keeps its
    // whole model. Checked against the game's values first; anything else: left alone.
    constexpr uint32_t kCarLod = 0x8205DBF0, kTrafficLod = 0x8205DC08;
    const float kCarLodGame[2][4] = { { 120.0f, 25.0f, 20.0f, 10.0f }, { 80.0f, 40.0f, 20.0f, 10.0f } };
    int s_carLodState = 0;  // 0 unchecked, 1 the game's values, -1 not them (off)
    void ApplyCarLod(uint8_t* base, int world)
    {
        const auto& kGame = kCarLodGame;
        static const float envFactor = [] { const char* v = std::getenv("NFSC_CAR_LOD"); return v ? float(std::atof(v)) : 0.0f; }();
        int& state = s_carLodState;
        static float applied = 1.0f;
        auto load = [&](uint32_t a) { const uint32_t w = PPC_LOAD_U32(a); float f; std::memcpy(&f, &w, 4); return f; };
        auto store = [&](uint32_t a, float f) { uint32_t w; std::memcpy(&w, &f, 4); PPC_STORE_U32(a, w); };
        if (state == 0)
        {
            state = 1;
            for (int t = 0; t < 2; t++)
                for (int i = 0; i < 4; i++)
                    if (load((t ? kTrafficLod : kCarLod) + i * 4) != kGame[t][i])
                        state = -1;
            fprintf(stderr, "[detail] cars' LOD thresholds %s\n", state > 0 ? "found" : "not the expected ones: left alone");
        }
        if (state < 0)
            return;
        const float factor = s_carLodPoke > 0.0f ? s_carLodPoke : envFactor > 0.0f ? envFactor : world == 0 ? 2.5f : world == 1 ? 1.5f : 1.0f;
        if (factor == applied)
            return;
        applied = factor;
        for (int i = 0; i < 4; i++)
        {
            store(kCarLod + i * 4, i == 0 ? kGame[0][0] : kGame[0][i] * factor);
            store(kTrafficLod + i * 4, kGame[1][i] * factor);
        }
        fprintf(stderr, "[detail] cars' LOD thresholds x%.2f\n", factor);
    }

    // Returns the views left out this frame (bit per view id), to put back after the list is built.
    uint32_t ApplyDetail(uint8_t* base)
    {
        const port::Prefs& p = port::P();
        const int world = std::clamp(p.gameWorldDetail, 0, 3);
        ApplyCarLod(base, world);
        for (uint32_t v : { kPlayer1, kPlayer2 })
            SetPixelMin(base, v, uint32_t(port::kWorldDetailPixels[world]));
        uint32_t mask = 0;
        auto leaveOut = [&](uint32_t v) {
            const uint32_t a = View(v) + 0x0C;
            const uint8_t cur = PPC_LOAD_U8(a);
            if (!cur)
                return;
            s_activeGame[v] = cur;
            PPC_STORE_U8(a, 0);
            mask |= 1u << v;
        };
        // The cube's first frames whole (a race or the garage that has just turned it on): no face shows what it
        // held before.
        static bool envWas = false;
        static int envWhole = 0;
        const bool envOn = PPC_LOAD_U8(View(kEnvFirst) + 0x0C) != 0;
        if (envOn && !envWas)
            envWhole = 3;
        envWas = envOn;
        const int env = std::clamp(p.gameCarReflections, -1, 3);
        // Off (-1): the cube made plain once, then no face (above). Turned on again: the whole cube first, as at a
        // race's start.
        static int envPrev = env;
        if ((envPrev < 0) != (env < 0))
            envWhole = 3;
        envPrev = env;
        s_cubeBlank = env < 0 && s_envOffMode == 0;
        // Smooth Motion's in-between pictures (game/carbon/hfr.cpp) draw the scene, its shadows and the HUD again
        // from the blended poses; what only feeds them keeps the real picture's, as the cube's faces left out
        // below do: the cars' reflection cube and the road's reflection (NFSC_HFR_LITE_VIEWS: a mask of view ids).
        // Half a step (8 ms) old, they can't be told apart; an in-between picture draws ~25 % fewer draws and
        // takes the GPU ~1 ms less (Galaxy S25 Ultra, Main Street).
        static const uint32_t lite = [] {
            const char* v = std::getenv("NFSC_HFR_LITE_VIEWS");
            return v ? uint32_t(std::strtoul(v, nullptr, 0)) : uint32_t((0x3Fu << kEnvFirst) | (1u << kReflection));
        }();
        const bool between = hfr::InBetween();
        if (between && lite)
        {
            for (uint32_t v = 0; v < kViewCount; v++)
                if (lite & (1u << v))
                    leaveOut(v);
        }
        if (env < 0 && (envWhole == 0 || s_envOffMode == 1))
        {
            for (uint32_t f = 0; f < 6; f++)
                leaveOut(kEnvFirst + f);
        }
        else if (envWhole > 0)
        {
            if (!between)
                envWhole--;
        }
        else if (env < 3 || (env == 3 && !between && s_envSplitOn &&
                     (s_envHalf == 1 || (s_envHalf == 2 && gpu::FrameCount() / 120 % 2 == 1) || (s_envHalf < 0 && p.gameCarReflectionsConsole))))
            for (uint32_t f = 0; f < 6; f++)
                if (!EnvFaceThisFrame(f, env))
                    leaveOut(kEnvFirst + f);
        if (!p.gameRoadReflection)
            leaveOut(kReflection);
        if (!s_mirrorGame)
            leaveOut(kRvm);
        if (!between)
        {
            s_realFrame++;
            static auto last = std::chrono::steady_clock::now();
            const auto now = std::chrono::steady_clock::now();
            const float ms = std::chrono::duration<float, std::milli>(now - last).count();
            last = now;
            s_realInterval += (std::min(ms, 200.0f) - s_realInterval) * 0.05f;
            const bool was = s_envSplitOn;
            if (s_realInterval < 1000.0f / 32.0f)
                s_envSplitOn = true;
            else if (s_realInterval > 1000.0f / 28.0f)
                s_envSplitOn = false;
            static int lines = 0;
            if (was != s_envSplitOn && env == 3 && lines < 20)
                fprintf(stderr, "[detail] the cars' reflection cube as on the console: %s (%.1f real pictures a second)\n",
                    s_envSplitOn ? "on" : "off", double(1000.0f / s_realInterval)), lines++;
        }
        return mask;
    }

    void RestoreActive(uint8_t* base, uint32_t mask)
    {
        for (uint32_t v = 0; mask; v++, mask >>= 1)
            if (mask & 1)
                PPC_STORE_U8(View(v) + 0x0C, s_activeGame[v]);
    }

    // The cars' draws (sub_825A4278, sub_825AA5E0) with the game's own PixelMinSize on a player's view whose
    // value the world detail raised: returns the view to put ours back on (0: nothing changed).
    // NFSC_CAR_PIXELMIN=0 (env.txt): the cars culled with the world detail's value too, as before (an A/B switch);
    // NFSC_CAR_STATS=1: every 5 s, the cars' draws on PLAYER1 and how many were drawn (not culled).
    const bool s_carsGamePixelMin = [] { const char* v = std::getenv("NFSC_CAR_PIXELMIN"); return !(v && v[0] == '0'); }();
    const bool s_carStats = [] { const char* v = std::getenv("NFSC_CAR_STATS"); return v && v[0] == '1'; }();
    // NFSC_CAR_STATS: the model each cop took on PLAYER1 (0 the whole one .. 4), from its size as the draw saw it.
    uint64_t s_copModels[5] = {}, s_copModelsGame[5] = {};
    int ModelOf(uint8_t* base, int32_t size)
    {
        // The draw's choice (0x825A4688): the whole model from 120 px (a literal), then the racing table's entries.
        if (float(size) >= 120.0f)
            return 0;
        int lod = 0;
        for (int i = 1; i < 4; i++)
        {
            const uint32_t w = PPC_LOAD_U32(kCarLod + i * 4);
            float t;
            std::memcpy(&t, &w, 4);
            if (float(size) < t)
                lod = i;
        }
        return lod + 1 > 4 ? 4 : lod + 1;
    }

    void NoteCarDraw(uint8_t* base, uint32_t view, bool drawn, int usage)
    {
        if (!s_carStats || view != View(kPlayer1))
            return;
        static uint64_t calls = 0, shown = 0, byUsage[4] = {}, shownByUsage[4] = {};
        static auto last = std::chrono::steady_clock::now();
        calls++;
        shown += drawn;
        const int u = std::clamp(usage, 0, 3);
        byUsage[u]++;
        shownByUsage[u] += drawn;
        const auto now = std::chrono::steady_clock::now();
        if (now - last >= std::chrono::seconds(5))
        {
            fprintf(stderr, "[detail] cars on PLAYER1: %llu draws, %llu drawn (%llu not: too small or out of view) in 5 s; PixelMinSize the game's %u, "
                "world detail's %u, the cars' %s; by usage (racing/cop/traffic/other) drawn %llu/%llu/%llu/%llu of %llu/%llu/%llu/%llu\n",
                (unsigned long long)calls, (unsigned long long)shown,
                (unsigned long long)(calls - shown), s_pmsGame[kPlayer1], s_pmsWritten[kPlayer1],
                s_carsGamePixelMin ? "the game's" : "the world detail's (NFSC_CAR_PIXELMIN=0)",
                (unsigned long long)shownByUsage[0], (unsigned long long)shownByUsage[1], (unsigned long long)shownByUsage[2],
                (unsigned long long)shownByUsage[3], (unsigned long long)byUsage[0], (unsigned long long)byUsage[1],
                (unsigned long long)byUsage[2], (unsigned long long)byUsage[3]);
            if (s_copModelsGame[0] + s_copModelsGame[1] + s_copModelsGame[2] + s_copModelsGame[3] + s_copModelsGame[4])
                fprintf(stderr, "[detail] cops' models 0..4 (0 the whole one): taken %llu/%llu/%llu/%llu/%llu, the game's choice %llu/%llu/%llu/%llu/%llu\n",
                    (unsigned long long)s_copModels[0], (unsigned long long)s_copModels[1], (unsigned long long)s_copModels[2],
                    (unsigned long long)s_copModels[3], (unsigned long long)s_copModels[4], (unsigned long long)s_copModelsGame[0],
                    (unsigned long long)s_copModelsGame[1], (unsigned long long)s_copModelsGame[2], (unsigned long long)s_copModelsGame[3],
                    (unsigned long long)s_copModelsGame[4]);
            for (int i = 0; i < 5; i++)
                s_copModels[i] = s_copModelsGame[i] = 0;
            calls = shown = 0;
            for (int i = 0; i < 4; i++)
                byUsage[i] = shownByUsage[i] = 0;
            last = now;
        }
    }

    // A car's usage, as the car draw has it (sub_825A4278: the car's render info +1016, its type info, +148; Most
    // Wanted's CarUsageType): 0 racing (the player's car, rivals), 1 cop (the draw counts these on its view at +84),
    // 2 traffic (its own LOD table), else other; -1 none.
    int CarUsage(uint8_t* base, uint32_t info)
    {
        if (info < 0x40000000u)
            return -1;
        const uint32_t type = PPC_LOAD_U32(info + 1016);
        if (type < 0x40000000u)
            return -1;
        const uint32_t u = PPC_LOAD_U32(type + 148);
        return u < 3 ? int(u) : 3;
    }

    // The cops' models in a pursuit (a car draw with usage 1): the car draw picks a car's model by its size on
    // screen (eView::GetPixelSize, sub_822C99A0, called at its start: the whole model from 120 px, a literal at
    // 0x82062AD8 the code loads, not the table's first entry; then the table from 0x8205DBF0 + 4 for the smaller
    // ones). While a cop is drawn its size comes back divided by this factor (never below what the draw culls at:
    // PixelMinSize + 10), so it takes each simpler model that much sooner: through the 3D resolution's scale where
    // it shows no more of it. The player's car and the rivals keep theirs; the culling doesn't change.
    constexpr float kCopLodMax = 2.5f;
    float CopLodFactor()
    {
        static const float env = [] { const char* v = std::getenv("NFSC_COP_LOD"); return v ? float(std::atof(v)) : 0.0f; }();
        if (s_copLodPoke > 0.0f)
            return s_copLodPoke;
        if (env > 0.0f)
            return env;
        // Of factory in the low-end mode: by the 3D resolution (per axis), up to 2.5 (25 %: the Moto g06's Auto),
        // 2 at 50 %; at full resolution (the Galaxy) the game's.
        if (!port::LowEndActive())
            return 1.0f;
        return std::clamp(100.0f / float(std::max(port::SceneScalePercent(), 1)), 1.0f, kCopLodMax);
    }

    // The factor GetPixelSize divides by on this thread (the car draw's), 0 none; the car's usage while it is drawn.
    thread_local float t_carPixelScale = 0.0f;
    thread_local int t_carUsage = -1;

    uint32_t CarsWithGamePixelMin(uint8_t* base, uint32_t view)
    {
        if (!s_carsGamePixelMin)
            return 0;
        for (uint32_t v : { kPlayer1, kPlayer2 })
        {
            if (view != View(v))
                continue;
            const uint32_t a = view + 0x2C;
            if (s_pmsWritten[v] && PPC_LOAD_U32(a) == s_pmsWritten[v] && s_pmsGame[v] < s_pmsWritten[v])
            {
                PPC_STORE_U32(a, s_pmsGame[v]);
                return view;
            }
        }
        return 0;
    }

    void CarsDone(uint8_t* base, uint32_t view)
    {
        for (uint32_t v : { kPlayer1, kPlayer2 })
            if (view == View(v))
                PPC_STORE_U32(view + 0x2C, s_pmsWritten[v]);
    }

    void LogViews(uint8_t* base)
    {
        static auto last = std::chrono::steady_clock::now();
        const auto now = std::chrono::steady_clock::now();
        if (now - last < std::chrono::seconds(5))
            return;
        last = now;
        std::string s;
        for (uint32_t v = 0; v < kViewCount; v++)
        {
            // +0x04: the view's name (EVIEW_*), a string in the game's data.
            std::string name;
            const uint32_t at = PPC_LOAD_U32(View(v) + 0x04);
            if (at >= 0x82000000 && at < 0x84000000)
                for (uint32_t i = 0; i < 24; i++)
                {
                    const uint8_t c = PPC_LOAD_U8(at + i);
                    if (c < 32 || c > 126)
                        break;
                    name += char(c);
                }
            char b[64];
            snprintf(b, sizeof(b), " %u:%s:%u/%u", v, name.c_str(), PPC_LOAD_U8(View(v) + 0x0C), PPC_LOAD_U32(View(v) + 0x2C));
            s += b;
        }
        fprintf(stderr, "[detail] views (id:name:active/pixelmin):%s\n", s.c_str());
    }
}
#endif

PPC_FUNC(sub_824F00E0)
{
#ifdef __ANDROID__
    s_frame++;
    if (s_pokeDev && s_frame % 30 == 1)
        ReadPokes();
    if (s_logViews)
        LogViews(base);
    const uint32_t mask = ApplyDetail(base);
    ApplyPokes(base);
    __imp__sub_824F00E0(ctx, base);
    RestoreActive(base, mask);
#else
    __imp__sub_824F00E0(ctx, base);
#endif
}

// A car's draw and its lights' (the header): the game's PixelMinSize, not the world detail's.
PPC_FUNC(sub_825A4278)
{
#ifdef __ANDROID__
    const uint32_t drawView = ctx.r4.u32;
    const int usage = CarUsage(base, ctx.r3.u32);
    const float copLod = usage == 1 ? CopLodFactor() : usage == 0 ? s_racerLodPoke : 0.0f;
    t_carUsage = drawView == View(kPlayer1) ? usage : -1;
    if (copLod > 1.0f)
    {
        t_carPixelScale = copLod;
        static float logged = 0.0f;
        if (copLod != logged)
        {
            logged = copLod;
            fprintf(stderr, "[detail] cops' models: their size on screen / %.2f for the model they take\n", copLod);
        }
    }
    if (const uint32_t view = CarsWithGamePixelMin(base, drawView))
    {
        __imp__sub_825A4278(ctx, base);
        CarsDone(base, view);
    }
    else
        __imp__sub_825A4278(ctx, base);
    t_carPixelScale = 0.0f;
    t_carUsage = -1;
    NoteCarDraw(base, drawView, ctx.r3.u32 != 0, usage);  // 0: culled (0x825A7270)
#else
    __imp__sub_825A4278(ctx, base);
#endif
}

// The rear-view mirror (Android: always off). sub_8236AAE8 is Carbon's "should the rear-view mirror be visible" (Most
// Wanted's FEngHud::ShouldRearViewMirrorBeVisible: the local player's HUD asked through two virtual calls; the argument,
// the view, unused): the frame's render flags take it for the mirror's quad on screen (sub_824EDFE0 at 0x824EEBA8 ->
// byte 11 of the players' render task -> sub_824ECBE8 draws sub_825053A8 only then), the view mode takes it for
// EVIEWMODE_ONE_RVM (sub_8250A820, which turns PLAYER1_RVM's view on), and sub_824287F8 asks it too. No: the mirror's
// quad isn't drawn, the view stays off (and ApplyDetail leaves it out besides), the HUD's mode is the one without it,
// as in free roam. The look-back camera is the main view turned around: not this.
PPC_FUNC(sub_8236AAE8)
{
#ifdef __ANDROID__
    if (!s_mirrorGame)
    {
        ctx.r3.u64 = 0;
        return;
    }
#endif
    __imp__sub_8236AAE8(ctx, base);
}

// The mirror's frame on the HUD follows the camera, not that: sub_8231DEC8 reads the camera's "MIRROR" attribute (the
// string at 0x8207E6BC, hashed, looked up in the camera's attributes at +24 by sub_825B2248: "this camera shows the
// rear-view mirror"; the camera menu's MIRROR_HELP_ON/OFF line asks it too, sub_82661940). With only the hook above
// the race HUD still drew the empty frame (Moto, Beachfront, 2026-11-25). No here as well: no camera has a mirror.
// (Neither took the frame away: it is the HUD's top-level group MIRROR_FADER, 7FAC287B, drawn whatever these say;
// game/carbon/hud_layout.cpp leaves it out with MirrorFromGame below.)
PPC_FUNC(sub_8231DEC8)
{
#ifdef __ANDROID__
    if (!s_mirrorGame)
    {
        ctx.r3.u64 = 0;
        return;
    }
#endif
    __imp__sub_8231DEC8(ctx, base);
}

namespace game::car_cube
{
    bool Blank()
    {
#ifdef __ANDROID__
        return s_cubeBlank;
#else
        return false;
#endif
    }
}

namespace game::hud
{
    bool MirrorFromGame()
    {
#ifdef __ANDROID__
        return s_mirrorGame;
#else
        return true;
#endif
    }
}

// eView::GetPixelSize (r3 the view, r4 the position, f1 the radius; the size in pixels in r3, 0 behind): while a cop
// is drawn (t_carPixelScale), divided for its model's choice (CopLodFactor).
PPC_FUNC(sub_822C99A0)
{
#ifdef __ANDROID__
    const float k = t_carPixelScale;
    const uint32_t view = ctx.r3.u32;
    __imp__sub_822C99A0(ctx, base);
    const int32_t size = ctx.r3.s32;
    const int32_t keep = int32_t(PPC_LOAD_U32(view + 0x2C)) + 10;  // the draw culls below PixelMinSize (+10 in a case)
    if (k > 1.0f && size > keep)
        ctx.r3.u64 = uint64_t(uint32_t(std::max(keep, int32_t(float(size) / k))));
    if (s_carStats && t_carUsage == 1 && size >= keep)
    {
        s_copModelsGame[ModelOf(base, size)]++;
        s_copModels[ModelOf(base, ctx.r3.s32)]++;
    }
#else
    __imp__sub_822C99A0(ctx, base);
#endif
}

#ifdef __ANDROID__
namespace
{
    // The buckets' names (strings in the game's data, the command's +12).
    constexpr uint32_t kWorldModelShadow = 0x8209B478, kCarAmbientShadow = 0x8209B498, kWorldModelShadowRvm = 0x8209B560;
    constexpr uint32_t kVisualTreatmentFx = 0x82C652C4;  // the visual treatment's effect (its fBloomScale handle at +136)
    thread_local int t_postChain = 0;    // in the post-processing chain (sub_824ECBE8), not in the speed blur's (sub_82506580)
    thread_local bool t_visualTreatment = false;

    void LogOnce(bool& done, const char* what)
    {
        if (!done)
        {
            done = true;
            fprintf(stderr, "[detail] %s\n", what);
        }
    }
}
#endif

// A recorded bucket drawn (the render thread): the shadows' left out while Shadows is off.
PPC_FUNC(sub_8251F0F8)
{
#ifdef __ANDROID__
    if (!port::P().gameShadows)
    {
        const uint32_t name = PPC_LOAD_U32(ctx.r3.u32 + 12);
        if (((s_shadowParts & 1) && (name == kWorldModelShadow || name == kWorldModelShadowRvm)) || ((s_shadowParts & 4) && name == kCarAmbientShadow))
        {
            static bool logged = false;
            LogOnce(logged, "shadows off: the world models' shadows not drawn");
            return;
        }
    }
#endif
    __imp__sub_8251F0F8(ctx, base);
}

// The shadow under a car (r3 the car's render info, r4 the view): not while Shadows is off.
PPC_FUNC(sub_825A7338)
{
#ifdef __ANDROID__
    if (!port::P().gameShadows && (s_shadowParts & 2))
    {
        static bool logged = false;
        LogOnce(logged, "shadows off: the cars' shadows not drawn");
        return;
    }
#endif
    __imp__sub_825A7338(ctx, base);
}

PPC_FUNC(sub_824ECBE8)
{
#ifdef __ANDROID__
    t_postChain++;
    __imp__sub_824ECBE8(ctx, base);
    t_postChain--;
#else
    __imp__sub_824ECBE8(ctx, base);
#endif
}

PPC_FUNC(sub_82506580)
{
#ifdef __ANDROID__
    const int was = t_postChain;
    t_postChain = 0;
    __imp__sub_82506580(ctx, base);
    t_postChain = was;
#else
    __imp__sub_82506580(ctx, base);
#endif
}

// DownScale4x4 (r3 the source, r4 the texture it resolves into): the bloom's two in the post-processing chain. Bloom off
// keeps them (only fBloomScale 0): something else in the chain still reads their picture, so leaving them out left it as
// it last was, the race start's cinematic or the GO, a bright still copy over the whole race (the owner, Galaxy S25
// Ultra with Brick; the same race in memory: Bloom on or these kept, none). Only "set bloomchain 1" (measuring) leaves
// them out.
PPC_FUNC(sub_8250C588)
{
#ifdef __ANDROID__
    if (t_postChain > 0 && !port::P().gameBloom && s_bloomChain)
    {
        static bool logged = false;
        LogOnce(logged, "bloom off: its downscales not drawn (set bloomchain 1), fBloomScale 0");
        return;
    }
#endif
    __imp__sub_8250C588(ctx, base);
}

PPC_FUNC(sub_82507908)
{
#ifdef __ANDROID__
    t_visualTreatment = true;
    __imp__sub_82507908(ctx, base);
    t_visualTreatment = false;
#else
    __imp__sub_82507908(ctx, base);
#endif
}

// An effect's SetFloat (r3 the effect's platform part, r4 the parameter's handle, r5 the float): the visual treatment's
// fBloomScale 0 while Bloom is off.
PPC_FUNC(sub_824EAE88)
{
#ifdef __ANDROID__
    if (t_visualTreatment && !port::P().gameBloom)
    {
        const uint32_t fx = PPC_LOAD_U32(kVisualTreatmentFx);
        if (fx >= 0x40000000u && ctx.r4.u32 == PPC_LOAD_U32(fx + 136) && ctx.r5.u32 >= 0x40000000u)
            PPC_STORE_U32(ctx.r5.u32, 0);
    }
#endif
    __imp__sub_824EAE88(ctx, base);
}

// The emitters' draw (r4 the view) and the next effects list: not while Particles is off.
PPC_FUNC(sub_824E0190)
{
#ifdef __ANDROID__
    if (!port::P().gameParticles)
    {
        static bool logged = false;
        LogOnce(logged, "particles off: the emitters not drawn");
        return;
    }
#endif
    __imp__sub_824E0190(ctx, base);
}

PPC_FUNC(sub_82510160)
{
#ifdef __ANDROID__
    if (!port::P().gameParticles && s_fx2)
        return;
#endif
    __imp__sub_82510160(ctx, base);
}

PPC_FUNC(sub_825AA5E0)
{
#ifdef __ANDROID__
    if (s_flaresOff)
        return;
    if (const uint32_t view = CarsWithGamePixelMin(base, ctx.r3.u32))
    {
        __imp__sub_825AA5E0(ctx, base);
        CarsDone(base, view);
        return;
    }
#endif
    __imp__sub_825AA5E0(ctx, base);
}
