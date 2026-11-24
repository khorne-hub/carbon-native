// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// nfsc-android: NFS: Carbon's Smooth Motion hooks (game/carbon/hfr.cpp), the
// part that needs the game. Each entry is Most Wanted's (game/hfr.cpp) with
// what Carbon's equivalent must do; the XEX tells where it is
// (our notes on Smooth Motion, section 4: how to find each one).
//
// Until every function below is found SB_CARBON_HFR_HOOKS stays 0: none of
// the hooks is compiled, hfr::Enabled() is false for every run, and the game
// runs exactly as without Smooth Motion (the engine's callers take their
// 60-pictures path). With the disk: fill the names and the data, build with
// -DSB_CARBON_HFR_HOOKS=1 (or set it here), run with NFSMW_HFR=1.
//
// Already known in Carbon (upstream SpeedBreaker: Carbon's own hooks):
//   - the frame sub_82452D78 (called at 0x824532A4 from the main loop
//     sub_82453158); the world's accumulator sub_82529BE0, whose step count
//     game/carbon/frame_time.cpp sees (WorldStepCount): the world step
//     counter Smooth Motion needs is that count (hfr::carbon::WorldSteps);
//   - the car's CarRenderInfo at its render connection's +64, and its
//     nitrous-trail ring at +576..+819 (game/carbon/light_trails.h; written
//     by RenderFlares sub_825AA5E0 through the matrix copy sub_8216DB60);
//   - D3D's device (VdGlobalDevice, 0x82000988), its swap sub_826E3348 and
//     the swap's interrupt callback sub_826E31B0 (game/carbon/movie_pacing.cpp:
//     the frame's address, interval code and "immediate" threshold in its
//     argument; the last frame's target vblank at device +16180, the vblank
//     count at +16172): an in-between picture's swap is made immediate there
//     (hfr::carbon::SwapCallback), no new hook needed;
//   - the deferred render-callback queue at 0x82B8C764 (game/carbon/render_queue.cpp).
#pragma once
#include "hfr_core.h"

#include <cstdint>

#ifndef SB_CARBON_HFR_HOOKS
#define SB_CARBON_HFR_HOOKS 1
#endif

// The functions (sub_<address> as XenonRecomp names them). Most Wanted's in
// brackets.
//   RENDER_ENTRY [sub_823AFC68]: the frame's render entry, called by the frame
//     after the world's steps and the cameras' and cars' updates; skips while
//     a counter is above 0, else calls the render frame [sub_82441050].
//   CAR_UPDATE [sub_824E9C38]: a car's render update (r3: the render object):
//     copies the body's matrix to the object's matrix as drawn (layout.carMatrix).
//   VIEW_SETUP [sub_8243EAC0]: a view's setup (r4: the view; its camera at
//     +viewCamera).
//   CAMERA_UPDATE [sub_82161000]: a camera's update (r3: the camera, f1: dt):
//     keeps its last state as its previous key and derives its velocity.
//   DEVICE_CREATE [sub_82597FF0]: D3D's device creation (r4: its
//     D3DRING_BUFFER_PARAMETERS), for the bigger command buffers. Optional.
//   LUM_READ [sub_82223308]: the eye adaptation's luminance readback (r3 the
//     target, result in f1). Optional (a stall only).
//   LUM_MEASURE [sub_822234F0], SHADOW_PASS [sub_824439B0], SHADOW_FIT_A/B
//     [sub_82454DC8, sub_82456030], MIRROR_PASS [sub_82444178], ENV_PASS
//     [sub_82444520]: passes an in-between picture can leave out. Optional
//     (lite in-between pictures).
// Found in the Collector's Edition's XEX (nfsc-fase2, its FASE2.md):
//   RENDER_ENTRY sub_82452BA0: called by the frame at 0x82453130, after the
//     world's accumulator (0x82452E9C) and the updates; skips while
//     0x82C64E80 > 0 (counted down), else mftb into 0x82C64E68/0x82C64E58,
//     the render frame sub_8250AAB8, mftb into 0x82C64E5C, a float clock
//     0x82C656DC += a constant.
//   VIEW_SETUP sub_822CEA60 (r4 the view, its camera at +64; the views'
//     array 0x82FD7090, 112 bytes each, 28 of them, walked by sub_8250ABC0).
//   CAMERA_UPDATE sub_821A9468, Camera::SetCameraMatrix (r3 the camera, r4
//     the matrix, f1 dt; called twice by the constructor sub_821A91B0):
//     memcpy(this + 240, this, 240) keeps the previous key, dt at +724, the
//     FOV u16 at +228 (read by the view loop as lhz 228); 744 bytes in all.
//   DEVICE_CREATE sub_826DC2C0: D3D's ring buffers (r3 the device, r4 its
//     D3DRING_BUFFER_PARAMETERS: +4 primary, +12 secondary, +20 segments),
//     which calls VdInitializeRingBuffer; called at init with the game's
//     parameters (0x824F3174).
//   CAR_UPDATE: none needed. The car's matrix as drawn is its render
//     connection's +480 (+272 points there; vtable 0x820ADB04 slot 6 copies
//     it out for RenderFlares), and it is not written inside the render
//     (NFSMW_HFR_PROBE=1): the cars are read from the connections' list
//     (Addresses::carList) at the render entry, before the render.
#ifndef SB_CARBON_HFR_RENDER_ENTRY
#define SB_CARBON_HFR_RENDER_ENTRY sub_82452BA0
#define SB_CARBON_HFR_VIEW_SETUP sub_822CEA60
#define SB_CARBON_HFR_CAMERA_UPDATE sub_821A9468
#endif
#define SB_CARBON_HFR_DEVICE_CREATE sub_826DC2C0
// Optional ones not found yet: leave undefined.
// #define SB_CARBON_HFR_CAR_UPDATE sub_...
// #define SB_CARBON_HFR_LUM_READ sub_...
// #define SB_CARBON_HFR_LUM_MEASURE sub_...
// #define SB_CARBON_HFR_SHADOW_PASS sub_...
// #define SB_CARBON_HFR_SHADOW_FIT_A sub_...
// #define SB_CARBON_HFR_SHADOW_FIT_B sub_...
// #define SB_CARBON_HFR_MIRROR_PASS sub_...
// #define SB_CARBON_HFR_ENV_PASS sub_...

namespace hfr::carbon
{
    constexpr bool kHooksReady = SB_CARBON_HFR_HOOKS != 0;

    // Guest data (0: not known; what needs it is left out). Most Wanted's in
    // brackets.
    struct Addresses
    {
        // The render entry's skip counter (> 0: no render this frame, counted
        // down) [0x82A2CC08].
        uint32_t renderSkip = 0x82C64E80;
        // The game renders on two threads (races, cutscenes): nonzero while
        // the passes are played on the render thread [0x828FBB50]; 1 while
        // it plays a frame [0x82A2CF40]. Both 0: one thread (or not found:
        // then in-between pictures are drawn only where it renders on one).
        // Carbon: sub_8250AAB8 sets 0x82B75AF8 to 1 when the game flow
        // (0x82C7B04C +32) is 6 (racing); sub_824E9950 hands the recorded
        // frame over and sets 0x82C651C4 to 1; sub_824E9818, at the next
        // render's start, spins while it is 1.
        uint32_t renderThreaded = 0x82B75AF8, framePlaying = 0x82C651C4;
        // What every render changes and the in-between picture puts back
        // (address, bytes): the render's clock [0x82A2D5E0, 4], the camera
        // update counter [0x82C5E348, 4], the eye adaptation and the post
        // processing after it [0x82908AB8, 0xE8], the luminance targets'
        // ping-pong [0x82A2C480, 0x50], the dynamic vertex buffers' per-frame
        // gate the particles key on [0x82909730, 0x60] (else the real
        // picture draws no particles).
        struct Range
        {
            uint32_t address = 0, bytes = 0;
        };
        // Carbon (static reading of sub_82452BA0, sub_8250AAB8, sub_824E9818):
        // the render entry's clocks 0x82C64E58..0x82C64E6B and its float clock
        // 0x82C656DC; the render's dt 0x82C651B8; the frame counter
        // 0x82C6536C (+1 a render) and the byte after it; 0x82C65548,
        // 0x82C655E4 (cleared a render) and the byte 0x82B74639 (set).
        Range perRender[8] = { { 0x82C64E58, 0x14 }, { 0x82C656DC, 4 }, { 0x82C651B8, 4 }, { 0x82C6536C, 8 }, { 0x82C65548, 4 },
            { 0x82C655E4, 4 }, { 0x82B74639, 1 } };
        // The emitter system (smoke, dust, sparks): > 0 while any particle
        // exists; `lists` circular lists of nodes (8 bytes each from +listHeads)
        // whose +8 is an emitter, its particles a circular list at +particles
        // [0x82A34940, 66 lists at +268, particles at +128].
        uint32_t emitterSystem = 0, emitterLists = 0, emitterListHeads = 0, emitterParticles = 0;
        // The views (eView) [0x82A38070, 112 bytes each, the camera at +64];
        // which of them the shadow maps' and the environment map's passes
        // draw [13-16, 18-23].
        // Carbon: 0x82FD7090, 112, +64; by the names' table at 0x82B73B94
        // (ids from 1): EVIEW_SHADOWMAP1..SHADOWPROJ2 16-19, EVIEW_ENVMAP0F..0D 22-27.
        uint32_t views = 0x82FD7090, viewBytes = 112, viewCamera = 64;
        uint32_t shadowViewFirst = 16, shadowViewLast = 19, envViewFirst = 22, envViewLast = 27;
        // Carbon's cars' render connections (a vector: +4 the first pointer,
        // +12 the count; RenderFlares sub_825AA5E0 walks it), read at the
        // render entry in place of a CAR_UPDATE hook.
        uint32_t carList = 0x83015BDC;
        // The car's CarRenderInfo from its render object [+68]: Carbon's
        // render connection +64 (game/carbon/light_trails.h). Its trail ring
        // [+4512, 248 bytes]: Carbon's +576..+819 (light_trails.h).
        uint32_t carInfo = 64, trailRing = 576, trailRingBytes = 244;
    };
    inline constexpr Addresses kAddr{};

    // Offsets of what is blended (hfr_core.h Layout; Most Wanted's there).
    // Carbon's camera is expected to be Most Wanted's class (its current key,
    // 224 bytes with the FOV at +196, then the previous key; 680 bytes in
    // all), to be checked; the car's matrix as drawn is RenderFlares'
    // source (the matrix copy's r4 at 0x825AA7C4: NFSMW_HFR_PROBE=1 logs it).
    inline constexpr core::Layout kLayout{
        .carMatrix = 480, .cameraFov = 228, .cameraBytes = 744, .cameraState = 240, .cameraHistory = 240, .particlePosition = 0,
    };

    // game/carbon/frame_time.cpp: world steps run since launch (the sum of
    // each frame's k, WorldStepCount), as Most Wanted's stepper's count.
    uint32_t WorldSteps();
    // game/carbon/movie_pacing.cpp, before D3D's swap interrupt callback
    // (sub_826E31B0) runs, with its argument: an in-between picture's swap
    // goes out at once (hfr::InBetween at its VdSwap: no guest vblank waited
    // for), so the guest vblank still releases one swap a step.
    void SwapCallback(uint8_t* base, uint32_t& argument);
    // gpu/imports_video.cpp VdSwap (record time): a swap of `frontVirtual`,
    // in-between or not, in the order the callbacks will see them.
    void NoteSwapRecorded(uint32_t frontVirtual, bool between);
    // game/carbon/light_trails.cpp, every matrix copy (sub_8216DB60), for
    // NFSMW_HFR_PROBE=1 (finds the car's matrix as drawn and its update).
    void ProbeMatrixCopy(uint8_t* base, uint32_t lr, uint32_t dst, uint32_t src);
    void ProbeRingWrite(uint8_t* base, uint32_t info, uint32_t src);
}
