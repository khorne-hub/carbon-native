// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
//
// nfsc-android: generated in-between pictures (Settings > Graphics >
// Presentation > In-between pictures: generated). With Target FPS 120 the
// game draws only its own pictures (Smooth Motion's in-between ones are not
// drawn: game/carbon/hfr.cpp) and the presenter makes the picture between
// each two of them from the two pictures alone, as the MH ports' frame
// generation (the project's own design): a luma pyramid, a block search at
// the coarsest level refined level by level, and each pixel taken from both
// pictures along the motion found. A picture costs a few compute passes, not
// a scene. The game's HUD (game/hud_layout.h's boxes) and pixels the same in
// both pictures are never warped. video/presenter.cpp decides when (120 Hz
// with the guest vblank locked to every 2nd refresh, the HUD up, no menu of
// ours) and shows the made picture a refresh before the game's own, which
// follows a refresh later: one refresh (8.3 ms) more of input delay.
#pragma once
#include <cstdint>
#include <vulkan/vulkan.h>

namespace video::framegen
{
    // The presenter's device.
    struct Gpu
    {
        VkDevice device = VK_NULL_HANDLE;
        VkPhysicalDevice physical = VK_NULL_HANDLE;
        uint32_t queueFamily = 0;
        uint32_t (*memoryType)(uint32_t bits, VkMemoryPropertyFlags flags) = nullptr;
        PFN_vkCmdPushDescriptorSetKHR push = nullptr;
    };

    // This picture's HUD parts, picture pixels (x0, y0, x1, y1).
    struct Hud
    {
        float box[12][4] = {};
        int count = 0;
    };

    // What to present: the made picture (null: none this time) and the game's
    // picture as kept in the history (null: present the game's own image).
    struct Out
    {
        VkImage made = VK_NULL_HANDLE;
        VkImage kept = VK_NULL_HANDLE;
        VkImage more[2] = {};  // more pictures of the pair (Record's moreT), in their order
        int moreCount = 0;
    };

    // Main thread, recording frame slot `slot` (of at most 4) of the
    // presenter's commands: `real` (w x h, RGBA8, VK_IMAGE_LAYOUT_GENERAL,
    // written by earlier work in queue order) into the history; with `make`
    // and the last picture in the history, the picture `t` of the way from it
    // to `real` too. False when nothing could be recorded (the history starts
    // over). `components`: 0, `real` is RGBA8; else viewed as RGBA8 with these
    // components (video::SubmitFrontImage's: a renderer image of guest words).
    // `more` (up to 2) more pictures of the same pair at moreT (each before t:
    // shown before the picture at t, on the refreshes the last game picture
    // would have stayed on screen), from the same motion: one pass each.
    bool Record(const Gpu& gpu, VkCommandBuffer cmd, uint32_t slot, VkImage real, uint32_t w, uint32_t h, bool make, float t,
        const Hud& hud, Out& out, uint32_t components = 0, const float* moreT = nullptr, int more = 0);
    // The history holds the last game picture of this size (a picture can be
    // made with the next).
    bool Paired(uint32_t w, uint32_t h);
    // A picture of this size makes the images again: the caller's frames in
    // flight must be done with the old ones before Record.
    bool SizeChanges(uint32_t w, uint32_t h);
    // The next picture starts the history over (a menu, a cut, a load).
    void Restart();
    // Main thread, once the slot's fence has been waited: its views go, its
    // GPU time is read, its quality sample (tests) saved.
    void SlotDone(uint32_t slot);
    // One of ours (the made picture, a history image).
    bool Owns(VkImage image);
    // The device is idle: everything goes.
    void Shutdown(VkDevice device);

    // For the log: made pictures and their GPU time since the last call.
    struct Stats
    {
        uint64_t made = 0, kept = 0, more = 0;
        double gpuMs = 0.0, gpuMaxMs = 0.0, moreMs = 0.0;  // moreMs: the more pictures' passes (moreN of them timed)
        uint32_t gpuN = 0, moreN = 0;
        double levelsMs = 0.0, fieldMs = 0.0, composeMs = 0.0;  // the made picture's passes (gpuN of them): luma levels, field, picture
    };
    Stats TakeStats();
    // The GPU time of the last made pictures (ms; their passes, from the timestamps), a running average; 0 not yet
    // measured.
    double RecentGpuMs();

    // Tests: quality samples (NFSC_FRAMEGEN_EVAL=<n>: the picture between two
    // pictures two apart against the real one between them) are due now:
    // the presenter presents the game's own picture instead.
    bool EvalDue();
}
