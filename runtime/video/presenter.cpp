// SpeedBreaker runtime. GPL-3.0-or-later (see COPYING).
// Tiled addressing follows Xenia's gpu/texture_address.h (BSD license).
#include <stdafx.h>
#include <game/game_info.h>
#include "presenter.h"
#include <bit>
#include <cmath>

#include <kernel/vmem.h>
#include <kernel/dispatcher.h>
#include <hid/input.h>
#include <apu/audio.h>
#include <gpu/renderer.h>
#include <game/ultrawide.h>
#include <game/movie_pacing.h>
#include <game/cover_callers.h>
#include <gpu/covers.h>
#include "gpu_choice.h"
#include <gpu/pcie_link.h>
#include "present_schedule.h"
#include "hfr_schedule.h"
#include <game/hfr.h>
#include "swapchain_use.h"
#include "picture_fit.h"
#include "frame_rate.h"
#include "swapchain_policy.h"
#include "fullscreen_policy.h"
#include <cpu/guest_thread.h>
#include <cpu/guest_time.h>
#include "vblank_lock.h"
#include "refresh_multiple.h"
#include "refresh_notice.h"
#include "display_tone.h"
#include "hdr_output.h"
#include "fsr1.h"
#include "upscale.h"
#include "frame_gen.h"
#include <gpu/render_pass_fallback.h>  // render passes where VK_KHR_dynamic_rendering is missing
#include "between_share.h"
#include <ui/ui.h>
#if defined(__APPLE__) && TARGET_OS_IOS
#include <platform/ios_ui.h>
#endif
#if defined(__APPLE__) && !TARGET_OS_IOS
#include <platform/macos_window.h>
#endif
#include <user/settings.h>
#include <report/report.h>
#include <platform/thermal.h>
#include <platform/quit_signals.h>
#ifdef _WIN32
#include "repeats.h"
#include <platform/timer.h>
#endif
#include <kernel/memory_status.h>
#ifdef __ANDROID__
#include <port/port_look.h>  // the Android port's picture look (colour, sharp pixels, PS1) and its preview
#include <port/port_settings.h>  // its low-end mode
#include "gpu_driver.h"  // the system's GPU driver or the player's own
#include <game/hud_layout.h>  // the HUD's boxes, never warped (video/frame_gen.h)
#endif

#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <format>
#include <iterator>
#include <unordered_set>
#include <condition_variable>
#include <deque>
#include <fstream>
#include <utility>
#include <vulkan/vulkan.h>
#include "gpu/push_fallback.h"

namespace video
{
    namespace
    {
        constexpr uint32_t FRAMES_IN_FLIGHT = 2;

        SDL_Window* s_window = nullptr;
        VkInstance s_instance = VK_NULL_HANDLE;
        VkSurfaceKHR s_surface = VK_NULL_HANDLE;
        VkPhysicalDevice s_physical = VK_NULL_HANDLE;
        VkDevice s_device = VK_NULL_HANDLE;
        uint32_t s_queueFamily = 0;
        VkQueue s_queue = VK_NULL_HANDLE;
#ifdef __ANDROID__
        // A second queue of the same family, for vkQueuePresentKHR alone (its own lock), so a present the driver holds
        // doesn't hold the shared queue's lock and with it the command processor's submits. NFSC_PRESENT_QUEUE=0
        // presents on the shared queue under its lock as before; =alt:<s> in turns (measurements). Null: one queue only.
        VkQueue s_presentQueue = VK_NULL_HANDLE;
        std::mutex s_presentQueueMutex;  // its present and WaitIdle's wait (another thread's)
#endif

        VkSwapchainKHR s_swapchain = VK_NULL_HANDLE;
        VkFormat s_swapFormat = VK_FORMAT_B8G8R8A8_UNORM;
        VkColorSpaceKHR s_swapColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
        // HDR: EDR or HDR10 on a Mac; HDR10 on Linux, SteamOS and Windows
        // (where the surface offers it: the system is in HDR, or gamescope's
        // HDR output is on); not on iOS or Android.
#if (defined(__APPLE__) && TARGET_OS_IOS) || defined(__ANDROID__)
        constexpr bool kHdrOffered = false;
#else
        constexpr bool kHdrOffered = true;
#endif
#if defined(__APPLE__) && !TARGET_OS_IOS
        constexpr bool kEdrOffered = true;
#else
        constexpr bool kEdrOffered = false;
#endif
        constexpr VkFormat kSdrFormat = VK_FORMAT_B8G8R8A8_UNORM;
        bool s_swapchainColorspaceExt = false;  // VK_EXT_swapchain_colorspace enabled
        bool s_hdrSetting = false;              // Settings > Display > HDR Output, this run
        int32_t s_hdrFormat = 0;                // Settings > Display > HDR Format (0 Auto, 1 EDR, 2 HDR10)
        bool s_swapHdr = false;                 // the current swapchain is HDR (either encoding)
        bool s_swapPq = false;                  // ... and HDR10/PQ rather than extended linear
        std::atomic<bool> s_hdrOutputActive{ false };  // s_swapHdr, for other threads (HdrOutputActive)
        bool s_edrUnavailable = false;          // no extended-linear pair on this surface
        bool s_pqUnavailable = false;           // no PQ pair, or no VK_EXT_hdr_metadata
        bool s_hdrMetadataExt = false;          // VK_EXT_hdr_metadata enabled
        PFN_vkSetHdrMetadataEXT s_setHdrMetadata = nullptr;
        int32_t s_hdrStrength = 2;              // Settings > Display > HDR Strength (2, 3, or 4)
        float s_hdrPaperWhite = 100.0f;         // HDR10's SDR white in nits (Settings > Display > HDR Paper White)
        float s_hdrHeadroom = 1.0f;
        float s_hdrPeakBase = 1.0f;             // strength, or the EDR headroom when smaller
        float s_hdrPeak = 1.0f;                 // after the frame-average limiter
        std::string s_hdrStatus = "Standard range";  // for the settings help

        // The format every picture/UI pass renders into: the swapchain itself
        // in SDR, or the 8-bit offscreen targets in HDR.
        VkFormat TargetFormat() { return s_swapHdr ? kSdrFormat : s_swapFormat; }
        VkExtent2D s_swapExtent{};
        // The last swapchain's extent (width << 32 | height), for FrameRegion
        // on other threads: the renderer's Auto internal resolution follows it.
        std::atomic<uint64_t> s_regionExtent{ 0 };
        std::vector<VkImage> s_swapImages;
        std::vector<VkImageView> s_swapViews;  // for the post-processing pass
        bool s_swapReadable = false;
        // The present scale (iOS): Settings > Display > Screen Resolution's
        // 100% or 75%, or NFSMW_PRESENT_SCALE=<0.5..1> (an experiment for
        // phones, which wins). The drawables at that fraction of the screen's
        // pixels each way, which Core Animation scales up to the screen: the
        // scale pass and the UI draw (and store) fewer pixels. That upscale's
        // cost, if the GPU composites it, is outside this app's GPU timers,
        // and the picture is resampled twice: judge it by late frames, fps
        // and a look on the phone, not post-processing ms. A change applies
        // live, as V-Sync's does: a new swapchain between two frames, with
        // the view's scale set first (CreateSwapchain). Main thread.
#if defined(__APPLE__) && TARGET_OS_IOS
        const float s_envPresentScale = [] {
            const char* v = std::getenv("NFSMW_PRESENT_SCALE");
            float s = v ? std::strtof(v, nullptr) : 0.0f;
            return s >= 0.5f && s <= 1.0f ? s : 0.0f;
        }();
        float s_presentScale = 1.0f;
        // The view's scale was changed from the screen's: from then on each
        // swapchain sets it, at 1 too (back to the screen's own).
        bool s_viewScaled = false;

        float WantedPresentScale()
        {
            return s_envPresentScale > 0.0f ? s_envPresentScale : float(settings::GetInt(settings::Id::PresentScale)) / 100.0f;
        }
#else
        const float s_presentScale = 1.0f;
#endif

        VkCommandPool s_commandPool = VK_NULL_HANDLE;
        // A region capture (CaptureRegion, RecordRegionCapture): its readback buffer.
        struct RegionCapture
        {
            VkBuffer buffer = VK_NULL_HANDLE;
            VkDeviceMemory memory = VK_NULL_HANDLE;
            uint32_t width = 0, height = 0;
            VkFormat format = VK_FORMAT_UNDEFINED;
        };
        struct Frame
        {
            VkCommandBuffer cmd = VK_NULL_HANDLE;
            VkSemaphore imageAvailable = VK_NULL_HANDLE;
            VkFence inFlight = VK_NULL_HANDLE;
            VkFence acquired = VK_NULL_HANDLE;  // Android: its image's buffer free (AcquireFence)
            bool acquiredPending = false;       // `acquired` given to an acquire and not yet waited for
            uint64_t presentSeq = 0;            // Android: the present thread's job that waits on `inFlight` (PresentFenceFree)
            VkBuffer staging = VK_NULL_HANDLE;
            VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
            void* stagingMapped = nullptr;
            VkDeviceSize stagingSize = 0;
            VkImageView sourceView = VK_NULL_HANDLE;  // this frame's view of the presented image
            VkImageView aaOnceView = VK_NULL_HANDLE;  // this frame's view of the game's picture for the AA once (NFSC_FRAMEGEN_AA_ONCE)
            bool timed = false;                       // wrote its post-processing timestamps
            upscale::Pass pass = upscale::Pass::Bicubic;  // the pass it drew with (NFSMW_UPSCALE_AB)
            // Region captures (CaptureRegion) recorded into this slot's commands: read back at the slot's next
            // use, once its fence says they're done (waiting right after the present stalled the frames behind it).
            std::vector<std::pair<RegionCapture, std::promise<CapturedFrame>>> pendingRegions;
        } s_frames[FRAMES_IN_FLIGHT];
        // NFSMW_GPU_TIMING=1: 3 timestamps per frame slot around the
        // post-processing (before, after AA, after the scale and UI pass).
        VkQueryPool s_timestamps = VK_NULL_HANDLE;
        double s_timestampPeriod = 1.0;
        std::atomic<uint64_t> s_postFrames{ 0 }, s_postAaNs{ 0 }, s_postNs{ 0 };
        // NFSMW_UPSCALE_AB=1 (a diagnostic, with NFSMW_GPU_TIMING=1): frames
        // the FSR 1 setting enlarges alternate between FSR 1 and bicubic, one
        // frame each, and an [upscale-ab] line every 600 timed frames gives
        // each pass's post-processing GPU time per frame (anti-aliasing and
        // the UI included, as in [perf]): the same scenes, the same clocks.
        const bool s_upscaleAb = [] { const char* v = std::getenv("NFSMW_UPSCALE_AB"); return v && v[0] == '1'; }();
        // Development (Android's poke.txt, SetPresentDev): the tone pass left out (0; -1/1: the setting's) and the UI
        // left out (0), to measure their share of the pass (MALI.md round 8).
        std::atomic<int> s_devTone{ -1 }, s_devUi{ -1 };
        uint64_t s_abFrames[3]{}, s_abNs[3]{}, s_abAaNs[3]{};  // by upscale::Pass; main thread
        std::vector<VkSemaphore> s_renderDone;  // one per swapchain image
        std::mutex s_queueMutex;
        VulkanContext s_context{};
        bool s_contextReady = false;
        // The Vulkan version the instance asks for: what a device's features are used up to (its own version, at most
        // this). NFSMW_VULKAN_1_1=1 (testing, env.txt): 1.1, and render passes (gpu/render_pass_fallback.h): a newer
        // device used as a Vulkan 1.1 driver is, so the validation layer checks what such a driver gets.
        const bool s_vulkan11Test = [] { const char* v = std::getenv("NFSMW_VULKAN_1_1"); return v && v[0] == '1'; }();
        const uint32_t s_appApi = s_vulkan11Test ? VK_API_VERSION_1_1 : VK_API_VERSION_1_2;
        uint32_t UsableApi(uint32_t deviceApi) { return std::min(deviceApi, s_appApi); }
        uint32_t s_frameIndex = 0;

        // The source image the front buffer is copied into before scaling.
        VkImage s_source = VK_NULL_HANDLE;
        VkDeviceMemory s_sourceMemory = VK_NULL_HANDLE;
        uint32_t s_sourceWidth = 0, s_sourceHeight = 0;

        // Latest front buffer from the command processor, as BGRA8.
        std::mutex s_pendingMutex;
        std::vector<uint32_t> s_pending;
        uint32_t s_pendingWidth = 0, s_pendingHeight = 0;
        uint32_t s_pendingAspectW = 0, s_pendingAspectH = 0;  // the frame's shape (0: the image's)
        // How to view a renderer image (SubmitFrontImage's `components`: 0 = RGBA8 as it is, alpha one).
        uint32_t s_pendingComponents = 0, s_betweenComponents = 0, s_lastComponents = 0, s_frameComponents = 0;
        bool s_pendingNew = false;
        // Or a GPU image from the renderer (VK_IMAGE_LAYOUT_GENERAL, written by
        // an earlier queue submission).
        VkImage s_pendingImage = VK_NULL_HANDLE;
        // The same picture in floats (SubmitFrontImage's hdrImage/hdrView;
        // null: none), sampled in VK_IMAGE_LAYOUT_GENERAL.
        struct FloatFrame
        {
            VkImage image = VK_NULL_HANDLE;
            VkImageView view = VK_NULL_HANDLE;
        };
        FloatFrame s_pendingFloat, s_betweenFloat;
        int64_t s_pendingVblank = 0;  // the guest vblank the frame followed
        float s_pendingShift = 0.0f;  // shown that much of a vblank early (game/hfr.h: a step's own picture drawn between)
        // The world steps the pending picture shows (NoteSwapGameSteps; the game-time pace), and whether they are known.
        uint32_t s_pendingSteps = 0;
        bool s_pendingHasSteps = false;
        // The command processor's note for the swap under way (its thread; NoteSwapGameSteps -> SubmitFrontImage).
        std::atomic<uint64_t> s_swapSteps{ 0 };  // bit 32: known; low 32: the steps
        int64_t s_pendingTarget = 0;  // when to show it (game/hfr.h on a grid that isn't a multiple of 60 Hz; 0: the usual way)
        // An in-between picture (game/hfr.h: drawn between two world steps,
        // presented before the real picture of the later one) from the
        // renderer, with its fraction of the step; shown before s_pending*.
        VkImage s_betweenImage = VK_NULL_HANDLE;
        uint32_t s_betweenWidth = 0, s_betweenHeight = 0, s_betweenAspectW = 0, s_betweenAspectH = 0;
        int64_t s_betweenVblank = 0;  // the guest vblank before it
        float s_betweenT = 0.0f;
        int64_t s_betweenTarget = 0;
        bool s_betweenNew = false;
        // Off Apple's systems: the order the two were handed over in (each
        // SubmitFrontImage numbers its picture; under s_pendingMutex), and
        // the time the last real picture was held to (VblankLock::PresentAt;
        // main thread). There the presenter waits for each picture's refresh,
        // so with both pending it shows the older first: an in-between
        // picture handed over after a real one is the next step's. Taken
        // first, it was held to its refresh, two at 120 Hz, while the real
        // one behind it was replaced by the next: the Steam Machine (nested
        // gamescope at 120 Hz, 2026-10-24) showed only in-between pictures,
        // 60 a second, every real one dropped. And an in-between picture is
        // shown its fraction of the vblank's refreshes after the last real
        // picture's refresh (one at 120 Hz), not after the target of the
        // vblank it was handed over in: with the real picture of its step
        // handed over in the same vblank, that would be after it.
        uint64_t s_submitSeq = 0, s_pendingSeq = 0, s_betweenSeq = 0;
#ifdef __ANDROID__
        // NFSC_FRONT_WAIT=1 (alt:<s> in turns): the command processor, having handed over a game picture, waits (up to a
        // vblank) for the main thread's submit of what it makes of it, so that work goes to the GPU before the game's
        // next frame instead of behind it (with presents no longer holding the queue's lock the game's frames filled the
        // GPU's queue and the pictures shown fell behind). The picture's seq taken and submitted (under s_frontWaitMutex).
        std::mutex s_frontWaitMutex;
        std::condition_variable s_frontWaitCv;
        uint64_t s_frontSubmittedSeq = 0;
        std::atomic<bool> s_ownQueueNow{ false };  // the main thread's last present was on the present queue (from its thread)
        std::atomic<uint64_t> s_frontWaitNs{ 0 }, s_frontWaits{ 0 }, s_frontWaitTimeouts{ 0 };
        bool FrontWaitOn()
        {
            static double alt = 0.0;
            static const bool on = [] {
                const char* v = std::getenv("NFSC_FRONT_WAIT");
                if (v && std::strncmp(v, "alt:", 4) == 0)
                {
                    alt = std::max(2.0, std::atof(v + 4));
                    return true;
                }
                return v ? v[0] == '1' : true;
            }();
            if (alt <= 0.0)
                return on && s_presentQueue && s_ownQueueNow.load(std::memory_order_relaxed);
            static const auto start = std::chrono::steady_clock::now();
            static int last = -1;
            const bool now = int64_t(std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() / alt) % 2 == 0;
            if (int(now) != last)
            {
                last = int(now);
                fprintf(stderr, "[ritmo] the game waits for its picture's submit: %s (NFSC_FRONT_WAIT alt)\n", now ? "on" : "off");
            }
            return now;
        }
#endif
#if !defined(__APPLE__)
        int64_t s_lastRealAt = 0;
#endif
#ifdef __ANDROID__
        // Generated in-between pictures (video/frame_gen.h; RunFrame): the game's picture after its made picture was
        // presented, from the history's copy, to follow it a refresh later (under s_pendingMutex). It is shown before
        // a newer picture from the renderer, which waits for it (measured on the Galaxy S25 Ultra at 342 MHz: while
        // a newer picture replaced it, 29 % of the game's pictures were never shown, 38 a second of 54). Main thread:
        // the made picture's present time (VblankLock::PresentAt, moved for the display's deadline as a game
        // picture's) and the last game picture's; the HUD's boxes of the last picture (a part's box this picture and
        // the last, both never warped); the counts for the [framegen] line.
        struct FollowPicture
        {
            VkImage image = VK_NULL_HANDLE;
            uint32_t width = 0, height = 0, aspectW = 0, aspectH = 0;
            int64_t vblank = 0, target = 0;
            float shift = 0.0f;
        } s_follow;
        int64_t s_fgMadeAt = 0, s_fgRealAt = 0;
        // Frame generation at 60 (FrameGen60Now): the game picture's present time when none is made before it
        // (FrameGenDecide; taken by its present), and whether the last made picture and the game's after it are
        // placed that way (on a 60 Hz display the lock gives no present time of its own).
        int64_t s_fg60RealAt = 0;
        bool s_fg60Pair = false;
        bool s_fg60Planned = false;  // FrameGenDecide: this picture's made one placed that way
        bool s_fg60Hold = false;     // FrameGenDecide: the game's pictures held past their earliest (at 60)
        int64_t s_fg60MadeNs = 0;    // when the last made picture at 60 was presented
        int64_t s_fgMadeNs = 0;      // when the last made picture (at 60 or 120) was presented
        // Fill (NFSC_FRAMEGEN_FILL): more made pictures of a pair on the refreshes the last game picture would have
        // stayed on screen (a game picture 2 vblanks after the last: 3 refreshes with one made picture), presented
        // before the pair's own made picture, each at its refresh (under s_pendingMutex, before s_follow).
        struct QueuedMade
        {
            VkImage image = VK_NULL_HANDLE, kept = VK_NULL_HANDLE;  // kept: the game's picture, for the pair's own made one
            uint8_t made = 0;  // 3 a fill picture, 1 the pair's own made picture
            int64_t at = 0;    // its present time (as VblankLock::PresentAt's)
            uint32_t width = 0, height = 0, aspectW = 0, aspectH = 0;
            int64_t vblank = 0, target = 0;
            float shift = 0.0f;
        };
        QueuedMade s_fgQueue[3];
        int s_fgQueued = 0;
        int64_t s_fgPlannedAt = 0;  // FrameGenDecide: the pair's made picture's present time (the fill's go before it)
        float s_fgMoreT[2] = {};
        int s_fgMore = 0;           // FrameGenDecide: fill pictures asked for this pair
        framegen::Hud s_fgLastHud;
        struct FrameGenCounts
        {
            uint64_t pictures = 0, made = 0, followed = 0, replaced = 0, warm = 0, chosen = 0, menu = 0, settings = 0, format = 0, gap = 0;
            uint64_t inTime = 0, noRoom = 0;  // at 60: the game's picture on the refresh after the last one's (none needed); no room on the GPU
            uint64_t late60 = 0;  // at 60: a refresh the game left, with no made picture ready for it in time
            uint64_t noRoom120 = 0, off120 = 0;  // at 120: no room on the GPU (FgGpuRoom); none in NFSC_FRAMEGEN120's turns without
            uint64_t shareOut = 0;  // a chosen rate: left out of the share that fits (FgShare)
            uint64_t more = 0, moreAsked = 0, moreDeadline = 0;  // fill pictures made, asked for, left out for the display's deadline
            double tSum = 0.0;
        } s_fgCounts;
        int64_t s_fgLogAt = 0;
        std::atomic<int64_t> s_fgMakingUntil{ 0 };  // FrameGenMaking: the HUD was up for frame generation until then
        uint64_t s_fgPacingMade = 0;  // ReadAndroidTimings: made pictures seen on screen
        // The [framegen] window lines (FrameGenLog): what the driver says was shown since the window began
        // (ReadAndroidTimings): every present, made pictures, Smooth Motion's in-between ones, the game's own.
        struct FrameGenWindow
        {
            int64_t since = 0, firstOn = 0, lastOn = 0;
            int chosen = -1;
            uint64_t shown = 0, made = 0, between = 0, game = 0, gaps[6] = {};
        } s_fgWin;
#endif
        std::atomic<uint64_t> s_betweenDropped{ 0 }, s_betweenShown{ 0 }, s_betweenPresented{ 0 };
        // Off Apple's systems: Smooth Motion pictures ready too late for their
        // refresh (main thread), and shown on another refresh than the others
        // (the waiter: against the median of the last 64 pictures' distance
        // from their refresh, as the present wait returns a fixed time after it).
        std::atomic<uint64_t> s_lateReady{ 0 }, s_offRefresh{ 0 };
        std::atomic<uint64_t> s_dropped{ 0 };  // frames replaced here before they were shown
        std::atomic<uint64_t> s_repeated{ 0 }, s_shown{ 0 };  // see PresentStats
        std::atomic<int64_t> s_guestVblank{ 0 };
        std::atomic<uint64_t> s_guestVblanks{ 0 };

        // The last frame shown, drawn again under the UI while the game
        // presents nothing new (null image: the CPU path's, in s_source).
        // Main thread, under s_frontUseMutex.
        VkImage s_lastImage = VK_NULL_HANDLE;
        uint32_t s_lastWidth = 0, s_lastHeight = 0, s_lastAspectW = 0, s_lastAspectH = 0;
        FloatFrame s_lastFloat;
        // This frame's float picture and where the picture sits in the
        // swapchain (uv origin, then uv to picture uv), for the HDR composite.
        FloatFrame s_frameFloat;
        float s_framePicture[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
        // Held from taking the renderer's image until the frame using it is
        // submitted, so ReleaseFrontImage can make it safe to destroy.
        std::mutex s_frontUseMutex;
        std::chrono::steady_clock::time_point s_lastPresent{};
        std::chrono::steady_clock::time_point s_lastGameFrame{};

        bool s_uiReady = false;
        // The view scales the last new frame was rendered with (Hor+ or Vert+;
        // 1, 1: 16:9, letterboxed): a redraw keeps its picture's shape.
        float s_lastScaleX = 1.0f, s_lastScaleY = 1.0f;
        bool s_lastFreshImage = false;  // the frame being drawn is a new GPU frame
        std::string s_resolutionHint;  // Game Mode below the monitor's resolution
#ifdef _WIN32
        // The display the window is on, as SDL reports it (NoteDisplay): its
        // refresh as a period, for the waiter thread's repeat count (0:
        // unknown), and what was last logged. Main thread, but for the period.
        std::atomic<double> s_panelPeriodNs{ 0.0 };
        SDL_DisplayID s_notedDisplay = 0;
        int s_notedW = 0, s_notedH = 0;
        float s_notedHz = -1.0f;
        // The system summary's "Present" (and bug reports'): the swapchain's
        // present mode and images, and present timing's extensions.
        std::string s_presentText, s_timingText;
        void NoteDisplay(const char* why);
        // NFSMW_TEST_DISPLAY_HZ=<hz>: the rate the display is taken to run at
        // instead of SDL's (0: unset), for the log, the repeat count, the
        // refresh multiple and the refresh-rate notice, tested on a 60 Hz
        // laptop.
        float TestDisplayHz()
        {
            static const float hz = [] {
                const char* v = std::getenv("NFSMW_TEST_DISPLAY_HZ");
                return v ? float(std::atof(v)) : 0.0f;
            }();
            return hz;
        }
#endif
        std::atomic<bool> s_focused{ true };
        std::atomic<bool> s_visible{ true };  // not minimized, hidden or covered
        // The app is inactive or in the background (iOS, and other systems
        // that send SDL's app events): no GPU work may start. Changed under
        // s_queueMutex (WaitForeground waits on s_foreground for it); RunFrame
        // reads it without the lock.
        std::atomic<bool> s_background{ false };
        std::condition_variable s_foreground;
        bool SDLCALL OnAppEvent(void*, SDL_Event* e);
        // Main thread: RunFrame stopped the controller's rumble for the
        // suspension (hid::Suspend).
        bool s_inputSuspended = false;
        // When the swapchain is built again, and at what size (main thread;
        // swapchain_policy.h): not while the app is inactive, the surface
        // watched after a resume, a size event or a new swapchain,
        // SUBOPTIMAL/OUT_OF_DATE followed, SDL's view fitted back to its
        // window on iOS, and no portrait swapchain on a landscape iPhone.
        SwapchainPolicy s_swapPolicy;
        // What the next CreateSwapchain is for (its log line), and how many
        // rebuilds at an unchanged size have been logged.
        const char* s_swapReason = nullptr;
        int s_sameSizeLogged = 0;
        // Bug-report screenshots waiting for the next frame drawn (CaptureFrame).
        std::mutex s_captureMutex;
        std::vector<std::promise<CapturedFrame>> s_captureRequests;
        // Test tools' region captures (CaptureRegion): the rectangle as
        // fractions of the picture.
        struct RegionRequest
        {
            std::promise<CapturedFrame> promise;
            float x0, y0, x1, y1;
        };
        std::vector<RegionRequest> s_regionRequests;
        // Window settings as applied (settings::Generation() tells when to look again).
        uint64_t s_settingsGeneration = ~0ull;
        // Settings > Display > Fullscreen (the player's choice, which decides
        // how the game starts) and the window's own state, which the system
        // can change for the session (video/fullscreen_policy.h).
        FullscreenPolicy s_fullscreen;
        // SteamOS Game Mode: gamescope gives the game a screen of the size
        // Steam chooses and resizes only fullscreen windows to it, so the
        // window is always fullscreen there (not saved: Desktop Mode keeps
        // its own preference in the same settings.toml).
        bool s_gameMode = false;

        bool DetectGameMode()
        {
            if (const char* v = std::getenv("NFSMW_GAME_MODE"))
                return v[0] == '1';
            const char* wayland = std::getenv("GAMESCOPE_WAYLAND_DISPLAY");
            const char* desktop = std::getenv("XDG_CURRENT_DESKTOP");
            return (wayland && *wayland) || (desktop && strcmp(desktop, "gamescope") == 0);
        }

        // The connected monitor's preferred (native) mode, from the kernel:
        // under gamescope, SDL only sees the size Steam gave the game.
        // (The largest preferred mode of the connected, enabled displays,
        // external ones first: a Steam Deck docked to a monitor has both.)
        std::pair<int, int> NativeMonitorMode()
        {
            std::pair<int, int> best{ 0, 0 };
#ifdef __linux__
            bool bestExternal = false;
            std::error_code ec;
            for (const auto& entry : std::filesystem::directory_iterator("/sys/class/drm", ec))
            {
                std::ifstream status(entry.path() / "status"), enabled(entry.path() / "enabled");
                std::string state, on;
                if (!(status >> state) || state != "connected" || !(enabled >> on) || on != "enabled")
                    continue;
                std::ifstream modes(entry.path() / "modes");
                std::string mode;
                int w = 0, h = 0;
                if (!(modes >> mode) || sscanf(mode.c_str(), "%dx%d", &w, &h) != 2)
                    continue;
                bool external = entry.path().filename().string().find("eDP") == std::string::npos;
                if ((external && !bestExternal) || (external == bestExternal && w * h > best.first * best.second))
                {
                    best = { w, h };
                    bestExternal = external;
                }
            }
#endif
            return best;
        }
        bool s_vsync = true;

        // vkDeviceWaitIdle needs every queue externally synchronised; with one
        // shared queue, wait on it under the queue mutex.
        void WaitIdle()
        {
            {
                std::lock_guard lock(s_queueMutex);
                vkQueueWaitIdle(s_queue);
            }
#ifdef __ANDROID__
            if (s_presentQueue)
            {
                std::lock_guard lock(s_presentQueueMutex);
                vkQueueWaitIdle(s_presentQueue);
            }
#endif
        }

        // The last Vulkan call that failed, for InitializeFailure (the message when the graphics can't start).
        std::string s_lastFailure;

        // NFSMW_VALIDATION=1 (Initialize): what Khronos' validation layer reports, in the log (the first 300, then every
        // 1000th, with the count so far).
        VKAPI_ATTR VkBool32 VKAPI_CALL ValidationMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT,
            const VkDebugUtilsMessengerCallbackDataEXT* data, void*)
        {
            static std::atomic<unsigned> count{ 0 };
            const unsigned c = ++count;
            if (c <= 300 || c % 1000 == 0)
                fprintf(stderr, "[vvl] #%u %s %s: %s\n", c, severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "error" : "warning",
                    data && data->pMessageIdName ? data->pMessageIdName : "-", data && data->pMessage ? data->pMessage : "");
            return VK_FALSE;
        }

        bool Check(VkResult r, const char* what)
        {
            if (r != VK_SUCCESS)
            {
                fprintf(stderr, "[video] %s failed: %d\n", what, int(r));
                if (!s_contextReady)  // (Initialize, on the main thread)
                    s_lastFailure = std::format("{} failed ({})", what, int(r));
            }
            return r == VK_SUCCESS;
        }

        const char* FormatName(VkFormat format)
        {
            switch (format)
            {
            case VK_FORMAT_R16G16B16A16_SFLOAT: return "R16G16B16A16_SFLOAT";
            case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return "A2B10G10R10_UNORM_PACK32";
            case VK_FORMAT_B8G8R8A8_UNORM: return "B8G8R8A8_UNORM";
            case VK_FORMAT_R8G8B8A8_UNORM: return "R8G8B8A8_UNORM";
            case VK_FORMAT_B8G8R8A8_SRGB: return "B8G8R8A8_SRGB";
            case VK_FORMAT_R8G8B8A8_SRGB: return "R8G8B8A8_SRGB";
            default: return "other";
            }
        }

        const char* ColorSpaceName(VkColorSpaceKHR colorSpace)
        {
            switch (colorSpace)
            {
            case VK_COLOR_SPACE_SRGB_NONLINEAR_KHR: return "sRGB";
            case VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT: return "extended linear sRGB";
            case VK_COLOR_SPACE_HDR10_ST2084_EXT: return "HDR10 ST2084";
            default: return "other";
            }
        }

        // HDR10's static metadata: Rec.2020 primaries, D65, the HDR Strength
        // peak, and the frame-average target the limiter holds to.
        // HDR Paper White as applied: Auto follows the system (hdr::PaperWhiteNits);
        // gamescope is the one that sets GAMESCOPE_WAYLAND_DISPLAY for its clients.
        float PaperWhiteSetting()
        {
            static const bool gamescope = std::getenv("GAMESCOPE_WAYLAND_DISPLAY") != nullptr;
            return hdr::PaperWhiteNits(settings::GetInt(settings::Id::HdrPaperWhite), kEdrOffered, gamescope);
        }

        VkHdrMetadataEXT Hdr10Metadata(float peakNits, float paperWhiteNits)
        {
            VkHdrMetadataEXT m{ VK_STRUCTURE_TYPE_HDR_METADATA_EXT };
            m.displayPrimaryRed = { 0.708f, 0.292f };
            m.displayPrimaryGreen = { 0.170f, 0.797f };
            m.displayPrimaryBlue = { 0.131f, 0.046f };
            m.whitePoint = { 0.3127f, 0.3290f };
            m.maxLuminance = peakNits;
            m.minLuminance = 0.005f;
            m.maxContentLightLevel = peakNits;
            m.maxFrameAverageLightLevel = paperWhiteNits;  // the frame-average limiter's level
            return m;
        }

        uint32_t FindMemoryType(uint32_t bits, VkMemoryPropertyFlags flags)
        {
            VkPhysicalDeviceMemoryProperties props;
            vkGetPhysicalDeviceMemoryProperties(s_physical, &props);
            for (uint32_t i = 0; i < props.memoryTypeCount; i++)
                if ((bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & flags) == flags)
                    return i;
            return UINT32_MAX;
        }

        // ---------------------------------------------------------------
        // Present timing. With VK_KHR_present_id and VK_KHR_present_wait a
        // thread waits for each present to reach the screen and timestamps
        // it. The times measure the display's refresh (RefreshFit), which the
        // guest vblank locks to (GuestVblank), and show a game frame kept on
        // screen for more refreshes than the game gave it vblanks (repeated).
        // The waits run beside presents to the same swapchain, as the
        // extension is used: the WSIs synchronise the two internally (Mesa's,
        // MoltenVK's), though the spec leaves that to the caller. The waiter
        // uses a swapchain (its waits, the driver's reports) only through
        // s_swapchainUse, and destroying one waits until no use is on it
        // (video/swapchain_use.h).
        bool s_presentTiming = false;
        PFN_vkWaitForPresentKHR s_waitForPresent = nullptr;
        uint64_t s_presentId = 0;  // main thread: the last present's
        struct PresentTiming
        {
            uint64_t id;
            uint64_t swapchain;  // its generation (s_swapchainUse)
            int64_t presented;  // vkQueuePresentKHR (ns, steady clock)
            int64_t vblank;     // a new game frame: the guest vblank it followed; 0: a redraw
            int64_t ready;      // ready to present (= presented, but for a frame held for its refresh: VblankLock::PresentAt)
            float between = 0;  // an in-between picture's fraction of the step (game/hfr.h; its vblank is 0)
            int64_t desired = 0;  // macOS: the time it was asked to be shown at (0: when ready)
            int64_t target = 0;   // off Apple's systems: the refresh a Smooth Motion picture is for (0: none)
            uint8_t made = 0;     // Android: 1 a made picture (video/frame_gen.h), 2 the game's picture after it
            int64_t steps = -1;   // a game picture: the world steps it shows (the game-time pace; -1: not known)
            int64_t paced = -1;   // ... how much later than its vblank's refresh the pace put it (ns; -1: off the pace)
        };
        // Never destroyed: the waiter is detached and blocks on them, and
        // glibc's pthread_cond_destroy waits for blocked waiters, so an exit
        // through main's return (no xex, a cancelled install) would hang.
        std::mutex& s_timingMutex = *new std::mutex;
        std::condition_variable& s_timingCv = *new std::condition_variable;
        std::deque<PresentTiming>& s_timings = *new std::deque<PresentTiming>;  // presented, not yet seen on screen
        // The swapchain the waiter may use (never destroyed either), and its
        // generation (main thread; 0: none).
        SwapchainUse<VkSwapchainKHR>& s_swapchainUse = *new SwapchainUse<VkSwapchainKHR>;
        uint64_t s_swapchainGeneration = 0;
        FILE* s_timingLog = nullptr;          // NFSMW_VBLANK_LOG=<file>: one CSV line per present
        // Display refreshes per 60 Hz guest vblank the fit should expect: the
        // display mode's rate over 60 where that is 2-4 (video/refresh_multiple.h),
        // else 1. Set by the main thread (UpdateRefreshMultiple), read by the
        // waiter, which owns the fit.
        std::atomic<int> s_refreshMultiple{ 1 };
        // The refresh-rate notice's grid check (video/refresh_notice.h): the
        // mode's rate when it is no whole multiple of 60 Hz (0: no check;
        // main thread sets it), and whether the waiter's grid fit takes the
        // present completions at it, since when (ns, steady clock; 0: not).
        std::atomic<double> s_gridHz{ 0.0 };
        // The window's display mode's rate, for HfrOffered off Apple's
        // systems (any thread; the main thread sets it: UpdateRefreshMultiple).
        std::atomic<double> s_hfrModeHz{ 0.0 };
        std::atomic<int64_t> s_gridFixedSince{ 0 };
        // The grid check's fit, for HFR (HfrGrid): valid, period, a refresh.
        std::atomic<bool> s_hfrGridValid{ false };
        std::atomic<int64_t> s_hfrGridPeriodNs{ 0 }, s_hfrGridNs{ 0 };
        // NFSMW_HFR_GRID_HZ=<hz>: a made-up grid at that rate (tests on any display).
        const double s_hfrGridForcedHz = [] { const char* v = std::getenv("NFSMW_HFR_GRID_HZ"); return v ? std::atof(v) : 0.0; }();

        // macOS: a new frame may be shown a set time after the guest vblank
        // that released it (VK_GOOGLE_display_timing's desiredPresentTime,
        // which MoltenVK hands to Metal's presentDrawable:atTime:): when and
        // where, and the watchdog, in video/present_schedule.h. A MacBook
        // Pro's ProMotion panel shows each present when it is ready (on a
        // 240 Hz timing grid, not every other 120 Hz refresh), so as presented
        // its frames came 8-29 ms apart while driving, with the GPU's work on
        // each; held to their vblanks' cadence they come 16.67 ms apart.
        // kShowAfterVblankNs: three of the panel's steps, past the 9-11 ms a
        // frame takes to be ready at the median (M1 Pro, the default
        // settings): 99.9% of frames 16.67 ms apart while driving, shown
        // 12-16 ms after their vblank at the median (10.7 when ready). A
        // frame not ready by then is shown when it is, as before.
        // NFSMW_PRESENT_AT=<ms> sets the time and shows frames at it on any
        // display; 0: always when ready.
        bool s_displayTiming = false;
        int64_t s_showAfterVblankNs = 0;
#if defined(__APPLE__) && !TARGET_OS_IOS
        constexpr int64_t kShowAfterVblankNs = 12'500'000;
        uint32_t s_displayTimingId = 0;  // main thread
        // The decision and the watchdog (main thread: Wanted; the waiter:
        // the driver's reports), and the frames shown at a time not reported
        // on yet: present id -> the time asked for (steady clock). The
        // mutex is never destroyed (the waiter may be in it at exit).
        std::mutex& s_scheduleMutex = *new std::mutex;
        PresentSchedule s_schedule;
        struct ScheduledPresent
        {
            uint32_t id = 0;
            int64_t desiredNs = 0;
            bool waited = false;
        };
        ScheduledPresent s_scheduled[64];
        uint32_t s_scheduledNext = 0;
        // HFR (game/hfr.h): both pictures of a step later than the set time
        // when the real ones aren't ready by it (video/hfr_schedule.h; under
        // s_scheduleMutex). Active while in-between pictures are presented
        // (until 1 s after the last one); the main thread's last asked-for time.
        HfrShowAdapt s_hfrAdapt;
        // NFSMW_HFR_SHOW_ADAPT=1 (DIAGNOSTIC): the adaptation on. Off: M2's
        // run dm2 showed it backfires (later times keep more pictures queued
        // than the swapchain has images: 80 pictures a second in a race that
        // held 120 without it).
        const bool s_hfrShowAdapt = [] { const char* v = std::getenv("NFSMW_HFR_SHOW_ADAPT"); return v && v[0] == '1'; }();
        std::atomic<int64_t> s_hfrActiveUntil{ 0 };
        int64_t s_hfrLastDesired = 0;
        constexpr int64_t kHfrMinGapNs = 4'000'000;  // between two pictures asked for (order kept, never at once)
        float s_displayHz = 0.0f;  // the display mode's, for the log (main thread)
        std::atomic<float> s_offeredHz{ 0.0f };  // the same, for HfrOffered (any thread)
#endif
        // NFSMW_VBLANK_LOG's <file>.actual.csv: the driver's own on-screen
        // time per present (Metal's presentedTime, mach_absolute_time ns, 0:
        // never shown; the first line gives the steady clock against it). The
        // present wait returns well before it there (Metal's scheduling, not
        // the panel).
        PFN_vkGetPastPresentationTimingGOOGLE s_pastTiming = nullptr;
        FILE* s_actualLog = nullptr;
#ifdef __ANDROID__
        // Android port: no VK_KHR_present_wait there, but the platform's
        // swapchain has VK_GOOGLE_display_timing: each present carries an id,
        // and the driver reports when each was shown (its present fence, on
        // CLOCK_MONOTONIC: the steady clock). The main thread reads the
        // reports after each present (the swapchain is externally
        // synchronized with presents) and hands them to OnScreen as the
        // present waiter would: the guest vblank locks to the display, and
        // Smooth Motion's pictures are timed (HfrOffered). NFSMW_PRESENT_TIMING=0: off.
        bool s_androidTiming = false;
        uint32_t s_androidTimingId = 0;
        PFN_vkGetRefreshCycleDurationGOOGLE s_refreshCycle = nullptr;
        // The display's current rate from the app (SDL's mode keeps the one
        // the surface was made at; our frame-rate request changes it later).
        double s_androidHz = 0.0;
        int64_t s_androidDeadlineNs = 0;       // the display's presentation deadline (the app's report; 0: not known)
        std::atomic<uint64_t> s_androidShifted{ 0 };  // refreshes real pictures' targets were moved on for it
        // NFSMW_PACING_LOG: on-screen gaps of the presents (in refreshes), a line every 10 s.
        struct Pacing
        {
            uint64_t gaps[6] = {}, pictureGaps[6] = {}, timed = 0, between = 0, fresh = 0;
            int64_t last = 0, first = 0, lastPicture = 0;
            uint64_t droppedAt = 0, betweenDroppedAt = 0;
        } s_pacing;
        // The [ritmo] line (ReadAndroidTimings, every 10 s): how long each present stayed on screen (its worst 1 % and
        // 0.1 %), the driver's present margin (the compositor's latch less the GPU's end: how much sooner the picture
        // was ready than needed) by kind, pictures shown after the time asked for, and the main thread's waits for a
        // frame slot and a swapchain image (a long wait there: the presenter behind the game).
        struct Ritmo
        {
            int64_t first = 0, last = 0;
            std::vector<float> shownMs;  // each present's time on screen
            std::vector<float> margin[4];  // ms by kind: 0 the game's own (no made one before), 1 made, 2 the game's after a made one, 3 a second made one
            uint64_t late[4] = {}, count[4] = {};
            double fenceMs = 0, acquireMs = 0, fenceMax = 0, acquireMax = 0;
            uint64_t frames = 0;
            uint64_t sooner = 0;  // NFSC_LATE_SOONER: game frames a vblank or more after the last shown a refresh sooner
            // The main thread's frame submit: waiting for the shared queue's lock, in vkQueueSubmit, in
            // vkQueuePresentKHR (sums and the longest, ms), and the presents made on the present queue.
            double qLockMs = 0, qLockMax = 0, qSubmitMs = 0, qSubmitMax = 0, qPresentMs = 0, qPresentMax = 0;
            uint64_t qOwn = 0;
            double qReleaseMs = 0, qReleaseMax = 0;  // the CPU's wait for the image's buffer (AcquireFence)
            uint64_t qReleases = 0;
            uint64_t qThreaded = 0;  // presents handed to the present thread (the main thread's "present": the hand-over)
        } s_ritmo;
        int64_t s_heldLastAt = 0;  // the last held game frame's present time (NFSC_LATE_SOONER)
#endif

        int64_t NowNs()
        {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        }

        // The game-time pace. Held at a multiple of 60 Hz (120 Hz, or a guest vblank of two refreshes at Frame Rate 30),
        // a game picture was shown on the refresh its guest vblank gave it, while the world in it had run the steps the
        // main loop gave its frame (game/whole_vblanks.h: whole vblanks from when the frame began, within kSlack of the
        // vblanks). When the game doesn't hold its rate the two fall apart: on the Galaxy S25 Ultra at 120 (its GPU
        // held at 222 MHz, the game ~47 a second) 45 of 54 pictures shown 33 ms after the last one brought one step of
        // the world, and 16 of 97 shown 16.7 ms after it brought two: the scene went at half and at double speed in
        // turns, around a car that stays put in the camera (TEMBLOR.md). So each game picture is shown as many steps
        // after the last one as the world moved between them (its world steps: gpu/imports_video.cpp 'GSTP'), never
        // sooner than its own vblank's refresh: one that comes later than its pace moves the pace on from it, and a pace
        // a refresh or more past every picture's own refresh for 2 s comes a refresh sooner (twice as long after each
        // try a late picture undid within 6 s, up to 32 s; a step back after a minute without one). Only pictures
        // move; the game's speed is its own. NFSC_GAME_PACE=0: as before; alt:<s>: on and off in turns (measuring).
        // Frame generation making pictures at 120 (a guest vblank of 2 refreshes of a 120 Hz display, the game's HUD
        // up): its pairs are placed by FrameGenDecide, a made picture on the first refresh the game's picture leaves and
        // the game's on the next, and nothing holds them longer: neither the game-time pace (PaceGamePicture) nor
        // AdaptHold (VblankLock::SetAdapt). With both, the owner's Galaxy (final15) showed the game held at 40 a second,
        // 80 shown, 49 ms from vblank to screen, the swapchain full. Off: NFSC_FG120_PLAIN=0 (measuring).
#if defined(__ANDROID__) && defined(SB_GAME_CARBON)
        bool FgAt120Plain()
        {
            static const bool on = [] { const char* v = std::getenv("NFSC_FG120_PLAIN"); return !(v && v[0] == '0'); }();
            // At 30 on a 60 Hz display (a made picture between each two of the game's) the pace and the hold stay: off
            // them there (733f70a) the Anbernic showed 1.69 made pictures for each of the game's, 32 ms from vblank to
            // screen, against 2.00 on the pace. NFSC_FG30_PLAIN=1|alt:<s> (measuring): off them, for the start or in turns.
            static double alt30 = 0.0;
            static const bool at30 = [] {
                const char* v = std::getenv("NFSC_FG30_PLAIN");
                if (v && std::strncmp(v, "alt:", 4) == 0)
                {
                    alt30 = std::max(2.0, std::atof(v + 4));
                    return true;
                }
                return v && v[0] == '1';
            }();
            if (NowNs() >= s_fgMakingUntil.load(std::memory_order_relaxed) || !FrameGenChosen())
                return false;
            if (GuestVblankDivider() == 2)
            {
                bool plain30 = at30;
                if (alt30 > 0.0)
                {
                    static const int64_t start = NowNs();
                    static int last = -1;
                    plain30 = int64_t(double(NowNs() - start) / (alt30 * 1e9)) % 2 == 0;
                    if (int(plain30) != last)
                        fprintf(stderr, "[framegen] at 30: %s (NFSC_FG30_PLAIN alt)\n", plain30 ? "plain" : "on the pace and the hold"), last = int(plain30);
                }
                return plain30 && GuestVblank().HoldMultiple() == 2;
            }
            return on && GuestVblankDivider() == 1 && GuestVblank().HoldMultiple() >= 2 && GuestVblank().RefreshNs() < 10'500'000.0;
        }
#endif
        bool GamePaceOn()
        {
            static double alt = 0.0;
            static const bool on = [] {
                const char* v = std::getenv("NFSC_GAME_PACE");
                if (v && std::strncmp(v, "alt:", 4) == 0)
                {
                    alt = std::max(2.0, std::atof(v + 4));
                    return true;
                }
                return !(v && v[0] == '0');
            }();
            if (alt <= 0.0)
                return on;
            static const int64_t start = NowNs();
            static int last = -1;
            const bool now = int64_t(double(NowNs() - start) / (alt * 1e9)) % 2 == 0;
            if (int(now) != last)
            {
                last = int(now);
                fprintf(stderr, "[pace] game pictures on the game's time: %s (NFSC_GAME_PACE alt)\n", now ? "on" : "off");
            }
            return now;
        }
        struct GamePace
        {
            bool valid = false;
            uint32_t steps = 0;   // the last paced picture's world steps...
            int64_t at = 0;       // ... and its present time
            int64_t spare = 0;    // the least a picture of this window was held past its own refresh (ns; -1: none yet)
            int64_t windowAt = 0; // the window's start (2 s, twice as long for each backoff)
            int64_t soonerAt = 0, lateAt = 0;  // the last time it came a refresh sooner, and a picture was late
            int backoff = 0;
            uint64_t pictures = 0, held = 0, late = 0, anew = 0, sooner = 0;
            double heldMs = 0;
            int64_t logAt = 0;
        };
        GamePace s_pace;  // main thread
        // A game picture of `steps` world steps due at `at` (its vblank's refresh, VblankLock::PresentAt): when to present it.
        int64_t PaceGamePicture(int64_t at, uint32_t steps)
        {
            GamePace& p = s_pace;
            const double stepNs = GuestVblank().PeriodNs(), refresh = GuestVblank().RefreshNs();
            const uint32_t d = steps - p.steps;
            const bool hadLast = p.valid && refresh > 0.0;
            const int64_t lastAt = p.at;
            p.pictures++;
            int64_t want = at;
            // (A picture's own refresh before the last one's pace time is no gap: the last one was held past it.)
            if (!p.valid || d == 0 || d > 8 || std::llabs(at - p.at) > 500'000'000 || !(stepNs > 0.0) || !(refresh > 0.0))
            {
                p.anew++;  // the first, a world that stood still or jumped, a gap: the pace starts here
                p.valid = true;
                p.spare = -1;
                p.windowAt = at;
            }
            else
            {
                const int64_t paced = p.at + int64_t(std::llround(double(d) * stepNs));
                // On `at`'s refresh grid (both are a little after a refresh).
                want = at + int64_t(std::llround(std::round(double(paced - at) / refresh) * refresh));
                if (want < at)
                {
                    // Late for its pace: the pace moves on from it (a refresh or more of delay from here), and a window
                    // of pictures with a refresh to spare starts again; late within 6 s of coming sooner, the next try
                    // waits twice as long (up to 32 s: a phone that keeps missing keeps the margin).
                    p.late++;
                    want = at;
                    if (p.soonerAt && at - p.soonerAt < 6'000'000'000)
                        p.backoff = std::min(p.backoff + 1, 4);
                    p.lateAt = at;
                    p.windowAt = at;
                    p.spare = -1;
                }
                else if (double(want - at) > stepNs * double(GuestVblankDivider()) + refresh / 2.0)
                {
                    // More than a guest vblank past its own refresh: after a hitch (a picture that came later than that
                    // moved the pace on) or with the world ahead of the pictures (a load's first frames). Shown on its
                    // own refresh and the pace starts there: one jerk, not a hitch's delay kept from then on (on the Moto
                    // g06 at 30 the pictures were held 84 ms on average).
                    p.anew++;
                    want = at;
                }
                else if (want > at)
                {
                    p.held++;
                    p.heldMs += double(want - at) / 1e6;
                }
                const int64_t spare = want - at;
                p.spare = p.spare < 0 ? spare : std::min(p.spare, spare);
                if (p.backoff > 0 && at - p.lateAt > 60'000'000'000)
                {
                    p.backoff--;  // a minute without a late picture
                    p.lateAt = at;
                }
                if (want - p.windowAt >= (int64_t(2'000'000'000) << p.backoff))
                {
                    if (double(p.spare) >= refresh - 100'000.0)
                    {
                        want -= int64_t(std::llround(refresh));
                        p.sooner++;
                        p.soonerAt = want;
                    }
                    p.windowAt = want;
                    p.spare = -1;
                }
            }
            // Never with or before the last game picture (the compositor would show only the newer of two due at one
            // latch: measured on the Moto g06 at 30, 41 game pictures never shown in 76 s against 1 off the pace, when a
            // picture's own refresh came before the held one's and it started the pace there).
            if (hadLast && want <= lastAt)
                want = lastAt + int64_t(std::llround(refresh));
            p.steps = steps;
            p.at = want;
            const int64_t now = NowNs();
            if (!p.logAt)
                p.logAt = now;
            else if (now - p.logAt >= 10'000'000'000)
            {
                fprintf(stderr, "[pace] %.0f s: %llu game pictures on the game's time: %llu held past their vblank's refresh (%.1f ms on "
                                "average), %llu late for it (the pace moved on), %llu started it anew, %llu a refresh sooner (the "
                                "next try after %d s of them all held)\n",
                    double(now - p.logAt) / 1e9, (unsigned long long)p.pictures, (unsigned long long)p.held,
                    p.held ? p.heldMs / double(p.held) : 0.0, (unsigned long long)p.late, (unsigned long long)p.anew,
                    (unsigned long long)p.sooner, 2 << p.backoff);
                p.pictures = p.held = p.late = p.anew = p.sooner = 0;
                p.heldMs = 0;
                p.logAt = now;
            }
            return want;
        }
#ifdef __ANDROID__
        // NFSC_LATE_SOONER=1 (or alt:<s>, on and off in turns): held at a multiple of 60 Hz (60 on a 120 Hz panel),
        // a game frame that comes a whole vblank or more after the last one shown (the game a vblank late: until
        // now held a whole vblank more, 33 ms at 60) goes a refresh sooner, where the display's deadline lets it:
        // 25 ms at 120 Hz. Its world is mostly a step after the last one's (game/whole_vblanks.h gives a late frame
        // one vblank while game time is within kSlack of the vblanks), so the sooner refresh is nearer its time.
        bool LateSooner()
        {
            static double alt = 0.0;
            static const bool on = [] {
                const char* v = std::getenv("NFSC_LATE_SOONER");
                if (v && std::strncmp(v, "alt:", 4) == 0)
                {
                    alt = std::max(2.0, std::atof(v + 4));
                    return true;
                }
                return v && v[0] == '1';
            }();
            if (alt <= 0.0)
                return on;
            static const int64_t start = NowNs();
            static int last = -1;
            const bool now = int64_t(double(NowNs() - start) / (alt * 1e9)) % 2 == 0;
            if (int(now) != last)
            {
                last = int(now);
                fprintf(stderr, "[ritmo] late game frames a refresh sooner: %s (NFSC_LATE_SOONER alt)\n", now ? "on" : "off");
            }
            return now;
        }

        // An acquire with a fence too, waited for on the CPU before the frame's submit takes the queue's lock:
        // NFSC_ACQUIRE_FENCE=0 off (the submit's semaphore wait alone, as before), alt:<s> in turns.
        bool AcquireFence()
        {
            static double alt = 0.0;
            static const bool on = [] {
                const char* v = std::getenv("NFSC_ACQUIRE_FENCE");
                if (v && std::strncmp(v, "alt:", 4) == 0)
                {
                    alt = std::max(2.0, std::atof(v + 4));
                    return true;
                }
                return v ? v[0] != '0' : s_presentQueue != VK_NULL_HANDLE;  // (by default with the present queue)
            }();
            if (alt <= 0.0)
                return on;
            static const int64_t start = NowNs();
            static int last = -1;
            const bool now = int64_t(double(NowNs() - start) / (alt * 1e9)) % 2 == 0;
            if (int(now) != last)
            {
                last = int(now);
                fprintf(stderr, "[ritmo] the image's buffer waited for before the queue's lock: %s (NFSC_ACQUIRE_FENCE alt)\n", now ? "on" : "off");
            }
            return now;
        }

        // The present on the present queue (s_presentQueue, outside the shared queue's lock), when there is one:
        // NFSC_PRESENT_QUEUE=0 never (not even made), alt:<s> in turns of that many seconds (measurements).
        bool PresentOnOwnQueue()
        {
            if (!s_presentQueue)
                return false;
            static double alt = 0.0;
            static const bool on = [] {
                const char* v = std::getenv("NFSC_PRESENT_QUEUE");
                if (v && std::strncmp(v, "alt:", 4) == 0)
                {
                    alt = std::max(2.0, std::atof(v + 4));
                    return true;
                }
                return !(v && v[0] == '0');
            }();
            if (alt <= 0.0)
                return on;
            static const int64_t start = NowNs();
            static int last = -1;
            const bool now = int64_t(double(NowNs() - start) / (alt * 1e9)) % 2 == 0;
            if (int(now) != last)
            {
                last = int(now);
                fprintf(stderr, "[ritmo] presents on %s (NFSC_PRESENT_QUEUE alt)\n", now ? "their own queue" : "the shared queue");
            }
            return now;
        }

        // The present on a thread of its own, on the present queue (NFSC_PRESENT_THREAD=0: on the main thread; alt:<s>
        // in turns). On the Adreno vkQueuePresentKHR waits on the CPU until the picture's GPU work is done: 13 ms a
        // present with the game's frame queued ahead of it (2026-11-27), so on the main thread it held back the next
        // picture and fewer were shown than the game made (63 a second against the game's 43 and their 43 made). The
        // thread waits for the picture's fence first and then presents, the swapchain's lock held only for that. Up to
        // NFSC_PRESENT_DEPTH (1-3, 2 by default) presents are handed over, in order: with one the main thread still
        // waited for each picture's GPU work (the composite queued behind the game's next frame), and showed no more.
        // A frame slot's fence isn't reset before the present thread is past its wait (presentSeq).
        struct PresentJob
        {
            uint64_t seq = 0;
            uint32_t imageIndex = 0;
            VkFence fence = VK_NULL_HANDLE;
            VkSemaphore wait = VK_NULL_HANDLE;
            VkSwapchainKHR swapchain = VK_NULL_HANDLE;
            bool timed = false;          // VK_GOOGLE_display_timing: its id and desired time
            uint32_t timingId = 0;
            uint64_t desired = 0;
            PresentTiming timing{};      // for s_timings, `presented` set at the present
        };
        std::mutex s_swapMutex;  // the swapchain: its acquire, presents and past timings (the main and present threads)
        std::mutex s_pjMutex;
        std::condition_variable s_pjCv;
        std::deque<PresentJob> s_pjJobs;             // handed over, not yet taken (under s_pjMutex)
        int s_pjInFlight = 0;                        // handed over and not done (under s_pjMutex)
        uint64_t s_pjSeq = 0, s_pjFenceSeq = 0;      // the last handed over; the last past its fence wait (under s_pjMutex)
        std::atomic<int> s_pjResult{ VK_SUCCESS };   // the latest present's result other than VK_SUCCESS (the main thread takes it)
        std::atomic<uint64_t> s_pjPresentNs{ 0 }, s_pjPresentMaxNs{ 0 }, s_pjFenceNs{ 0 }, s_pjCount{ 0 };

        bool PresentOnThread()
        {
            if (!s_presentQueue || s_presentTiming)
                return false;
            static double alt = 0.0;
            static const bool on = [] {
                const char* v = std::getenv("NFSC_PRESENT_THREAD");
                if (v && std::strncmp(v, "alt:", 4) == 0)
                {
                    alt = std::max(2.0, std::atof(v + 4));
                    return true;
                }
                return !(v && v[0] == '0');
            }();
            if (alt <= 0.0)
                return on;
            static const int64_t start = NowNs();
            static int last = -1;
            const bool now = int64_t(double(NowNs() - start) / (alt * 1e9)) % 2 == 0;
            if (int(now) != last)
            {
                last = int(now);
                fprintf(stderr, "[ritmo] presents on %s (NFSC_PRESENT_THREAD alt)\n", now ? "a thread of their own" : "the main thread");
            }
            return now;
        }

        void PresentThread()
        {
            for (;;)
            {
                PresentJob j;
                {
                    std::unique_lock lock(s_pjMutex);
                    s_pjCv.wait(lock, [] { return !s_pjJobs.empty(); });
                    j = s_pjJobs.front();
                    s_pjJobs.pop_front();
                }
                const int64_t t0 = NowNs();
                vkWaitForFences(s_device, 1, &j.fence, VK_TRUE, UINT64_MAX);
                {
                    std::lock_guard lock(s_pjMutex);
                    s_pjFenceSeq = j.seq;
                }
                s_pjCv.notify_all();
                VkPresentInfoKHR pi{ VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
                pi.waitSemaphoreCount = 1;
                pi.pWaitSemaphores = &j.wait;
                pi.swapchainCount = 1;
                pi.pSwapchains = &j.swapchain;
                pi.pImageIndices = &j.imageIndex;
                VkPresentTimeGOOGLE time{};
                VkPresentTimesInfoGOOGLE times{ VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE };
                if (j.timed)
                {
                    time.presentID = j.timingId;
                    time.desiredPresentTime = j.desired;
                    times.swapchainCount = 1;
                    times.pTimes = &time;
                    pi.pNext = &times;
                }
                VkResult r;
                int64_t presented, t1;
                {
                    std::lock_guard swap(s_swapMutex);
                    std::lock_guard queue(s_presentQueueMutex);
                    presented = t1 = NowNs();
                    r = vkQueuePresentKHR(s_presentQueue, &pi);
                }
                const int64_t t2 = NowNs();
                if (j.timed && (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR))
                {
                    std::lock_guard lock(s_timingMutex);
                    j.timing.presented = presented;
                    s_timings.push_back(j.timing);
                    while (s_timings.size() > 64)  // never reported (a dropped buffer): forgotten
                        s_timings.pop_front();
                }
                if (r != VK_SUCCESS)
                    s_pjResult.store(int(r), std::memory_order_relaxed);
                s_pjFenceNs.fetch_add(uint64_t(t1 - t0), std::memory_order_relaxed);
                s_pjPresentNs.fetch_add(uint64_t(t2 - t1), std::memory_order_relaxed);
                if (uint64_t(t2 - t1) > s_pjPresentMaxNs.load(std::memory_order_relaxed))
                    s_pjPresentMaxNs.store(uint64_t(t2 - t1), std::memory_order_relaxed);
                s_pjCount.fetch_add(1, std::memory_order_relaxed);
                {
                    std::lock_guard lock(s_pjMutex);
                    s_pjInFlight--;
                }
                s_pjCv.notify_all();
            }
        }

        // Until the present handed over is done (before the swapchain or the surface is made again; any thread).
        void DrainPresent()
        {
            std::unique_lock lock(s_pjMutex);
            s_pjCv.wait(lock, [] { return s_pjInFlight == 0; });
        }

        // Main thread, before a frame slot's fence is reset: until the present thread is past its wait on it.
        void PresentFenceFree(uint64_t seq)
        {
            if (!seq)
                return;
            std::unique_lock lock(s_pjMutex);
            s_pjCv.wait(lock, [seq] { return s_pjFenceSeq >= seq; });
        }

        // Main thread: `j` to the present thread (its seq set), once fewer than NFSC_PRESENT_DEPTH are in flight.
        void HandOverPresent(PresentJob& j)
        {
            static const int depth = [] { const char* v = std::getenv("NFSC_PRESENT_DEPTH"); return v ? std::clamp(std::atoi(v), 1, 3) : 2; }();
            static const bool started = [] {
                std::thread(PresentThread).detach();
                fprintf(stderr, "[video] presents on a thread of their own (NFSC_PRESENT_THREAD=0: on the main thread)\n");
                return true;
            }();
            (void)started;
            std::unique_lock lock(s_pjMutex);
            s_pjCv.wait(lock, [] { return s_pjInFlight < depth; });
            j.seq = ++s_pjSeq;
            s_pjJobs.push_back(j);
            s_pjInFlight++;
            lock.unlock();
            s_pjCv.notify_all();
        }
#endif

#if defined(__APPLE__) && !TARGET_OS_IOS
        // Metal's host time is mach_absolute_time's (CLOCK_UPTIME_RAW); the
        // steady clock goes on through sleep. Steady = host + this.
        int64_t HostToSteadyNs()
        {
            return NowNs() - int64_t(clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
        }

        // Waiter thread, after each present wait (`t` the present waited
        // for): the driver's reports on the presents shown since the last
        // call, to NFSMW_VBLANK_LOG's .actual.csv and, for frames shown at a
        // time, to the watchdog; and `t`, if shown at a time, counted as
        // presented (the driver reports it a present or so later). The
        // reports are read only while `t`'s swapchain is the current one,
        // and it isn't destroyed under the read: a swapchain destroyed since
        // the wait (a fullscreen toggle, a resize) has none left to read.
        void ReadDriverReports(const PresentTiming& t)
        {
            uint32_t count = 0;
            std::vector<VkPastPresentationTimingGOOGLE> past;
            s_swapchainUse.Use(t.swapchain, [&](VkSwapchainKHR swapchain) {
                if (s_pastTiming(s_device, swapchain, &count, nullptr) == VK_SUCCESS && count)
                {
                    past.resize(count);
                    if (s_pastTiming(s_device, swapchain, &count, past.data()) < VK_SUCCESS)
                        count = 0;
                    past.resize(count);
                }
            });
            const int64_t hostToSteady = HostToSteadyNs();
            bool tripped = false;
            {
                std::lock_guard lock(s_scheduleMutex);
                for (const VkPastPresentationTimingGOOGLE& e : past)
                {
                    if (s_actualLog)
                        fprintf(s_actualLog, "%u,%llu\n", e.presentID, (unsigned long long)e.actualPresentTime);
                    for (ScheduledPresent& p : s_scheduled)
                        if (p.id == e.presentID && p.desiredNs)
                        {
                            const bool shown = e.actualPresentTime != 0;
                            tripped |= s_schedule.Reported(shown, shown ? int64_t(e.actualPresentTime) + hostToSteady - p.desiredNs : 0);
                            if (const int64_t now = NowNs(); s_hfrShowAdapt && shown && now < s_hfrActiveUntil.load(std::memory_order_relaxed))
                                if (s_hfrAdapt.Report(int64_t(e.actualPresentTime) + hostToSteady - p.desiredNs, now))
                                    fprintf(stderr, "[hfr] pictures shown %.2f ms after their vblank's time (+%.2f: %s; next earlier after %.0f s "
                                                    "without a late one)\n", double(s_showAfterVblankNs + s_hfrAdapt.ExtraNs()) / 1e6,
                                        double(s_hfrAdapt.ExtraNs()) / 1e6, "the real pictures weren't ready by their time" ,
                                        double(s_hfrAdapt.HoldNs()) / 1e9);
                            p = {};
                            break;
                        }
                }
                for (ScheduledPresent& p : s_scheduled)
                    if (p.id == uint32_t(t.id) && p.desiredNs && !p.waited)
                    {
                        p.waited = true;
                        tripped |= s_schedule.Presented();
                        break;
                    }
            }
            if (tripped)
            {
                if (s_schedule.GetReason() == PresentSchedule::Reason::Unreported)
                    fprintf(stderr, "[vblank] new frames shown when ready from now on: %u frames shown at a time were presented and the "
                        "driver reported none of them (VK_GOOGLE_display_timing)\n", PresentSchedule::kUnreported);
                else
                    fprintf(stderr, "[vblank] new frames shown when ready from now on: the time asked for wasn't kept for %u of the last %u "
                        "frames shown at a time (the driver's reports, VK_GOOGLE_display_timing: %llu shown over %lld ms early, %llu never "
                        "shown)\n", s_schedule.BadInWindow(), s_schedule.ReportedInWindow(), (unsigned long long)s_schedule.Early(),
                        (long long)(PresentSchedule::kEarlyNs / 1'000'000), (unsigned long long)s_schedule.NotShown());
            }
        }
#endif

        // Waiter thread: a present was on screen at `onScreen`. `timed`: the
        // wait was under way when it happened (not caught up on afterwards).
        void OnScreen(const PresentTiming& t, int64_t onScreen, bool timed, int64_t spareNs = -1)
        {
            static RefreshFit& refresh = *new RefreshFit;  // never destroyed either (the waiter may be in it at exit)
            static int64_t lastOnScreen = 0, lastVblank = 0;
            VblankLock& vblank = GuestVblank();
            // A new multiple (another display, another mode) starts the fit
            // over: the lock free-runs until it is measured again.
            if (const int multiple = s_refreshMultiple.load(std::memory_order_relaxed); multiple != refresh.Multiple())
            {
                refresh.SetMultiple(multiple);
                vblank.SetDisplay(refresh.Estimate());
            }
#ifdef __ANDROID__
            // The mode's rate as the app reports it (SetDisplayRate): the fit is accepted half a second after a switch
            // of the panel's rate (port/port_fps.cpp), not 10 s (RefreshFit::SetKnownHz).
            refresh.SetKnownHz(s_hfrModeHz.load(std::memory_order_relaxed));
#endif
            if (timed)
            {
                refresh.Add(onScreen);
                vblank.SetDisplay(refresh.Estimate());
            }
            // The notice's grid check, beside the lock's fit (never for the lock).
            if (const double gridHz = s_gridHz.load(std::memory_order_relaxed); gridHz > 0)
            {
                static RefreshFit& grid = *new RefreshFit;  // never destroyed, as `refresh`
                static double checking = 0;
                if (gridHz != checking)
                {
                    checking = gridHz;
                    grid.SetGridHz(gridHz);
                    s_gridFixedSince.store(0, std::memory_order_relaxed);
#ifdef __ANDROID__
                    grid.SetKnownHz(gridHz);  // (the app's report, as the lock's fit)
#endif
                }
                if (timed)
                {
                    // The grid lost (2026-10-25: the Deck OLED left paused for minutes,
                    // its screen dimmed and its completions at 60 Hz; back at 90 the
                    // fit, its 20 s window still holding the old ones, gave in-between
                    // pictures their refreshes from a grid off the display's for a
                    // minute: the car ghosted badly): a gap of more than 3 s
                    // between completions (the screen off, the game stopped) or 4 of
                    // the last 32 more than 1.5 ms off the fitted grid start the fit
                    // over, and HFR draws for the grid again only once it has been
                    // measured anew (RefreshFit's 10 s).
                    static int64_t lastOn = 0;
                    static uint32_t misses = 0, seen = 0;  // bit history of the last 32
                    bool lost = lastOn && onScreen - lastOn > 3'000'000'000;  // not a load's hitch (up to 1.4 s)
                    lastOn = onScreen;
                    if (const RefreshEstimate& e = grid.Estimate(); e.valid && e.periodNs > 0)
                    {
                        double ph = std::fmod(double(onScreen - e.gridNs), e.periodNs);
                        if (ph < 0)
                            ph += e.periodNs;
                        const bool miss = std::min(ph, e.periodNs - ph) > 1'500'000.0;
                        misses = (misses << 1) | uint32_t(miss);
                        seen = std::min<uint32_t>(seen + 1, 32);
                        if (seen >= 32 && std::popcount(misses) >= 4)
                            lost = true;
                    }
                    if (lost && (grid.Estimate().valid || s_hfrGridValid.load(std::memory_order_relaxed)))
                    {
                        grid.SetGridHz(0);
                        grid.SetGridHz(gridHz);
                        fprintf(stderr, "[vblank] the %.2f Hz refresh grid lost (%s): measured again before pictures are drawn for it\n", gridHz,
                            std::popcount(misses) >= 4 ? "completions off it" : "a gap in completions");
                    }
                    if (lost)
                        misses = seen = 0;
                    grid.Add(onScreen);
                    const bool fixed = grid.Estimate().valid;
                    if (fixed)
                    {
                        s_hfrGridPeriodNs.store(int64_t(std::llround(grid.Estimate().periodNs)), std::memory_order_relaxed);
                        s_hfrGridNs.store(grid.Estimate().gridNs, std::memory_order_relaxed);
                    }
                    s_hfrGridValid.store(fixed, std::memory_order_relaxed);
                    const int64_t since = s_gridFixedSince.load(std::memory_order_relaxed);
                    if (fixed != (since != 0))
                        s_gridFixedSince.store(fixed ? onScreen : 0, std::memory_order_relaxed);
                }
            }
            const RefreshEstimate& display = refresh.Estimate();
            if (s_timingLog)
                fprintf(s_timingLog, "%llu,%lld,%lld,%lld,%d,%d,%.1f,%lld,%.0f,%lld,%d,%.3f,%lld,%d,%lld,%lld\n", (unsigned long long)t.id, (long long)t.vblank,
                    (long long)t.presented, (long long)onScreen, timed, display.valid, display.periodNs, (long long)display.gridNs,
                    display.rmsNs, (long long)t.ready, display.multiple, t.between, (long long)t.desired, int(t.made), (long long)t.steps, (long long)t.paced);
#if defined(__APPLE__) && !TARGET_OS_IOS
            if (s_pastTiming)
                ReadDriverReports(t);
#endif
            if (t.between != 0)
                s_betweenShown++;
#if !defined(__APPLE__)
            if (t.target && timed)
            {
                static int64_t offs[64];
                static uint32_t n = 0;
                // The vblank lock moving new frames to another refresh
                // (AdaptHold) puts the next ones a refresh off the last
                // ones on purpose: a cut (hfr::NoteHoldChange), and they are
                // judged afresh. On the Steam Machine at 120 Hz (v0.2.0
                // stage, rerun after it) 4 of 5 "ghosts" were these, the
                // hold going later when the in-between pictures came back
                // and earlier after 10 s at 60.
                static uint64_t holdChanges = GuestVblank().HoldChanges();
                if (const uint64_t hc = GuestVblank().HoldChanges(); hc != holdChanges)
                {
                    holdChanges = hc;
                    n = 0;
                    hfr::NoteHoldChange();
                }
                const int64_t off = onScreen - t.target;
                offs[n++ % 64] = off;
                if (n >= 16)
                {
                    int64_t sorted[64];
                    const uint32_t k = std::min<uint32_t>(n, 64);
                    std::copy(offs, offs + k, sorted);
                    std::nth_element(sorted, sorted + k / 2, sorted + k);
                    double refresh = 0;
                    int64_t g = 0;
                    if (!HfrGrid(refresh, g))
                        refresh = GuestVblank().RefreshNs();
                    if (refresh > 0 && std::llabs(off - sorted[k / 2]) > int64_t(0.5 * refresh))
                    {
                        s_offRefresh++;
                        hfr::NoteLatePicture();
                        n = 0;  // judged afresh when they come back (a new grid can sit at another distance)
                    }
                }
            }
#endif
            if (!t.vblank)
                return;
            s_shown++;
            // A frame from before the last resume spent the suspension on
            // screen: neither a repeat nor a latency to learn from.
            if (!timed || t.vblank < guesttime::LastResumeNs())
            {
                lastOnScreen = 0;
                return;
            }
            if (lastOnScreen)
            {
#ifdef _WIN32
                // The last frame's time on screen against the time its
                // vblanks gave it, in the panel's own refreshes (SDL's rate;
                // the fit's period without one): a 144 Hz panel shows a 60 fps
                // frame for 2 or 3 refreshes, 13.9 or 20.8 ms against 16.7,
                // and each 3 counts one (the judder: the work notes' 144HZ-NOTE.md);
                // 1/60 s rounded both to one period, so it counted none.
                // At 60 Hz this is the count it always was (video/repeats.h).
                double panelNs = s_panelPeriodNs.load(std::memory_order_relaxed);
                double refreshNs = panelNs > 0.0 ? panelNs : display.valid ? display.periodNs : 1e9 / 60.0;
                int64_t vblanks = std::max<int64_t>(1, std::llround(double(t.vblank - lastVblank) / vblank.PeriodNs()));
                s_repeated += uint64_t(ExtraRefreshes(double(onScreen - lastOnScreen), vblanks, vblank.PeriodNs(), refreshNs));
#else
                // The last frame's time on screen, against the vblanks the
                // game gave it (a gap of more than 0.5 s is a pause, not a repeat).
                // At a multiple of 60 Hz (refresh_fit.h) a vblank is that
                // many refreshes, counted in refreshes.
                double refreshNs = display.valid ? display.periodNs : 1e9 / 60.0;
                int64_t shownFor = std::llround(double(onScreen - lastOnScreen) / refreshNs);
                int64_t vblanks = std::max<int64_t>(1, std::llround(double(t.vblank - lastVblank) / vblank.PeriodNs()));
                const int64_t multiple = display.valid ? display.multiple : 1;
                if (shownFor > vblanks * multiple && shownFor <= 30 * multiple)
                    s_repeated += uint64_t(shownFor - vblanks * multiple);
#endif
            }
            lastOnScreen = onScreen;
            lastVblank = t.vblank;
            vblank.Observe(t.vblank, t.presented, onScreen, t.ready, spareNs);
        }

        void PresentWaiter()
        {
            SetHostThreadName("nfsmw-present");
#if defined(__APPLE__) && !TARGET_OS_IOS
            // As the threads that present (the main thread) and draw: it
            // takes MoltenVK's swapchain locks beside their presents.
            pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#endif
            while (true)
            {
                PresentTiming t;
                {
                    std::unique_lock lock(s_timingMutex);
                    s_timingCv.wait(lock, [] { return !s_timings.empty(); });
                    t = s_timings.front();
                }
                int64_t start = NowNs();
                VkResult r = VK_ERROR_OUT_OF_DATE_KHR;  // its swapchain is gone
                s_swapchainUse.Use(t.swapchain, [&](VkSwapchainKHR swapchain) {
                    r = s_waitForPresent(s_device, swapchain, t.id, 50'000'000);
                });
                int64_t now = NowNs();
                {
                    std::lock_guard lock(s_timingMutex);
                    // Not on screen yet: wait again. A hidden window may show
                    // nothing for a long time; past 8 waiting, drop the oldest.
                    if (r == VK_TIMEOUT && s_timings.size() <= 8)
                        continue;
                    if (!s_timings.empty() && s_timings.front().id == t.id)
                        s_timings.pop_front();
                }
                if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR)
                    OnScreen(t, now, now - start > 50'000);
            }
        }

#ifdef __ANDROID__
        // Main thread, right after a present: the driver's reports since the
        // last call (VK_GOOGLE_display_timing), each handed to OnScreen with
        // the present it is for (older presents without one are forgotten).
        void ReadAndroidTimings()
        {
            uint32_t count = 0;
            VkPastPresentationTimingGOOGLE past[16];
            {
                std::lock_guard swap(s_swapMutex);  // (the present thread's presents)
                if (s_pastTiming(s_device, s_swapchain, &count, nullptr) != VK_SUCCESS || !count)
                    return;
                count = std::min<uint32_t>(count, 16);
                if (s_pastTiming(s_device, s_swapchain, &count, past) < VK_SUCCESS)
                    return;
            }
            static const bool log = [] { const char* v = std::getenv("NFSMW_PACING_LOG"); return !(v && v[0] == '0'); }();
            for (uint32_t i = 0; i < count; i++)
            {
                const VkPastPresentationTimingGOOGLE& e = past[i];
                PresentTiming t{};
                bool found = false;
                {
                    std::lock_guard lock(s_timingMutex);
                    while (!s_timings.empty() && int32_t(uint32_t(s_timings.front().id) - e.presentID) < 0)
                        s_timings.pop_front();
                    if (!s_timings.empty() && uint32_t(s_timings.front().id) == e.presentID)
                    {
                        t = s_timings.front();
                        s_timings.pop_front();
                        found = true;
                    }
                }
                if (!found || !e.actualPresentTime || t.swapchain != s_swapchainGeneration)
                    continue;
                const int64_t onScreen = int64_t(e.actualPresentTime);
                // (The driver's present margin for AdaptHold: held at Frame Rate 30 (measured on the Mali phones);
                // NFSC_HOLD_MARGIN=1 at 120 Hz too (the Galaxy: to measure), 0 never, as before. 0 from a driver that
                // doesn't report it: unknown.)
                static const int marginMode = [] { const char* v = std::getenv("NFSC_HOLD_MARGIN"); return v ? std::atoi(v) : -1; }();
                const bool useMargin = marginMode == 1 || (marginMode < 0 && GuestVblankDivider() >= 2);
                // (Measured on the Moto g06: now and then 0x5555555555555555, a value never written: over 0.5 s is unknown.)
                const bool marginKnown = e.presentMargin && e.presentMargin < 500'000'000ull;
                OnScreen(t, onScreen, true, useMargin && marginKnown ? int64_t(e.presentMargin) : -1);
                {
                    Ritmo& r = s_ritmo;
                    const double rf = s_androidHz > 0 ? 1e9 / s_androidHz : 1e9 / 60.0;
                    if (r.last && onScreen - r.last < 500'000'000)
                        r.shownMs.push_back(float(double(onScreen - r.last) / 1e6));
                    if (!r.first)
                        r.first = onScreen;
                    r.last = onScreen;
                    if (t.vblank || t.made)
                    {
                        const int kind = t.made == 1 ? 1 : t.made == 2 ? 2 : t.made == 3 ? 3 : 0;
                        r.count[kind]++;
                        if (e.presentMargin < 500'000'000ull)
                            r.margin[kind].push_back(float(double(e.presentMargin) / 1e6));
                        if (e.desiredPresentTime && double(e.actualPresentTime) > double(e.desiredPresentTime) + rf)
                            r.late[kind]++;
                    }
                    if (onScreen - r.first >= 10'000'000'000)
                    {
                        auto pct = [](std::vector<float>& v, double q) {
                            if (v.empty())
                                return 0.0f;
                            const size_t k = std::min(v.size() - 1, size_t(double(v.size()) * q));
                            std::nth_element(v.begin(), v.begin() + k, v.end());
                            return v[k];
                        };
                        double mean = 0;
                        for (float x : r.shownMs)
                            mean += x;
                        mean = r.shownMs.empty() ? 0.0 : mean / double(r.shownMs.size());
                        const float p99 = pct(r.shownMs, 0.99), p999 = pct(r.shownMs, 0.999), p50 = pct(r.shownMs, 0.5);
                        std::string kinds;
                        static const char* names[4] = { "game's", "made", "game's after made", "second made" };
                        for (int k = 0; k < 4; k++)
                            if (r.count[k])
                                kinds += std::format("; {} {}: margin p10/50/90 {:.1f}/{:.1f}/{:.1f} ms, {} late", names[k], r.count[k],
                                    pct(r.margin[k], 0.1), pct(r.margin[k], 0.5), pct(r.margin[k], 0.9), r.late[k]);
                        const gpu::renderer::SubmitTimes cp = gpu::renderer::TakeSubmitTimes();
                        const double secs = std::max(1e-3, double(onScreen - r.first) / 1e9);
                        fprintf(stderr, "[ritmo] %.1f s: %zu presents on screen %.2f ms on average (median %.2f), worst 1%% %.2f ms, 0.1%% %.2f ms%s; "
                                        "main thread a frame: slot wait %.2f ms (max %.1f), image wait %.2f ms (max %.1f)%s; "
                                        "queue: main thread lock %.1f ms/s (max %.1f), submit %.1f ms/s (max %.1f), present %.1f ms/s (max %.1f), "
                                        "%llu presents on their own queue, %llu on their thread (its fence wait %.1f ms/s, present %.1f ms/s, max %.1f); "
                                        "buffer waited for before the lock %llu times, %.1f ms/s (max %.1f); "
                                        "command processor %llu submits, lock %.1f ms/s (max %.1f), submit %.1f ms/s (max %.1f), %llu waits for its picture's submit (%.1f ms/s, %llu timed out)\n",
                            double(onScreen - r.first) / 1e9, r.shownMs.size(), mean, p50, p99, p999, kinds.c_str(),
                            r.frames ? r.fenceMs / double(r.frames) : 0.0, r.fenceMax, r.frames ? r.acquireMs / double(r.frames) : 0.0, r.acquireMax,
                            r.sooner ? std::format("; {} late game frames a refresh sooner", r.sooner).c_str() : "",
                            r.qLockMs / secs, r.qLockMax, r.qSubmitMs / secs, r.qSubmitMax, r.qPresentMs / secs, r.qPresentMax,
                            (unsigned long long)r.qOwn, (unsigned long long)r.qThreaded, double(s_pjFenceNs.exchange(0)) / 1e6 / secs,
                            double(s_pjPresentNs.exchange(0)) / 1e6 / secs, double(s_pjPresentMaxNs.exchange(0)) / 1e6,
                            (unsigned long long)r.qReleases, r.qReleaseMs / secs, r.qReleaseMax,
                            (unsigned long long)cp.submits, cp.lockMs / secs, cp.lockMaxMs, cp.submitMs / secs,
                            cp.submitMaxMs, (unsigned long long)s_frontWaits.exchange(0), double(s_frontWaitNs.exchange(0)) / 1e6 / secs,
                            (unsigned long long)s_frontWaitTimeouts.exchange(0));
                        const int64_t keep = r.last;
                        r = {};
                        r.first = r.last = keep;
                    }
                }
                {
                    FrameGenWindow& fw = s_fgWin;
                    if (fw.lastOn)
                    {
                        const double rf = s_androidHz > 0 ? 1e9 / s_androidHz : 1e9 / 60.0;
                        fw.gaps[std::clamp<int64_t>(std::llround(double(onScreen - fw.lastOn) / rf), 0, 5)]++;
                    }
                    else
                        fw.firstOn = onScreen;
                    fw.lastOn = onScreen;
                    fw.shown++;
                    fw.made += t.made == 1 || t.made == 3;
                    fw.between += t.between != 0.0f;
                    fw.game += (t.vblank != 0 && t.made != 1) || t.made == 2;
                }
                // NFSC_SHOWN_LOG=1 (env.txt, measuring): the pictures shown in each second, as the driver reports them (the
                // FPS counter's view of it, a line a second).
                {
                    static const bool shownLog = [] { const char* v = std::getenv("NFSC_SHOWN_LOG"); return v && v[0] == '1'; }();
                    static int64_t secAt = 0;
                    static uint32_t secShown = 0, secMade = 0, secBetween = 0, secGame = 0;
                    static std::vector<float> secLat;  // vblank to screen (ms) of the pictures with a vblank
                    if (shownLog)
                    {
                        if (!secAt)
                            secAt = onScreen;
                        if (onScreen - secAt >= 1'000'000'000)
                        {
                            float lat = 0.0f;
                            if (!secLat.empty())
                            {
                                std::nth_element(secLat.begin(), secLat.begin() + secLat.size() / 2, secLat.end());
                                lat = secLat[secLat.size() / 2];
                            }
                            fprintf(stderr, "[shown] %u in the second (the game's %u, made %u, redrawn %u); vblank to screen %.1f ms\n", secShown, secGame,
                                secMade, secBetween, double(lat));
                            secAt += (onScreen - secAt) / 1'000'000'000 * 1'000'000'000;
                            secShown = secMade = secBetween = secGame = 0;
                            secLat.clear();
                        }
                        if (t.vblank && onScreen > t.vblank && onScreen - t.vblank < 500'000'000)
                            secLat.push_back(float(double(onScreen - t.vblank) / 1e6));
                        secShown++;
                        secMade += t.made == 1 || t.made == 3;
                        secBetween += t.between != 0.0f;
                        secGame += (t.vblank != 0 && t.made != 1) || t.made == 2;
                    }
                }
                if (!log)
                    continue;
                // The gaps between presents shown, in the display's refreshes.
                Pacing& p = s_pacing;
                const double refresh = s_androidHz > 0 ? 1e9 / s_androidHz : 1e9 / 60.0;
                if (p.last)
                {
                    const int64_t gap = std::llround(double(onScreen - p.last) / refresh);
                    p.gaps[std::clamp<int64_t>(gap, 0, 5)]++;
                }
                else
                    p.first = onScreen;
                p.last = onScreen;
                if (t.vblank || t.between != 0.0f || t.made)
                {
                    if (p.lastPicture)
                        p.pictureGaps[std::clamp<int64_t>(std::llround(double(onScreen - p.lastPicture) / refresh), 0, 5)]++;
                    p.lastPicture = onScreen;
                }
                p.timed++;
                p.between += t.between != 0.0f;
                p.fresh += t.vblank != 0 && t.made != 1;
                p.fresh += t.made == 2;
                s_fgPacingMade += t.made == 1 || t.made == 3;
                if (onScreen - p.first >= 10'000'000'000)
                {
                    const VblankLock::Status st = GuestVblank().GetStatus();
                    uint64_t refreshNs = 0;
                    if (s_refreshCycle)
                    {
                        VkRefreshCycleDurationGOOGLE rc{};
                        if (s_refreshCycle(s_device, s_swapchain, &rc) == VK_SUCCESS)
                            refreshNs = rc.refreshDuration;
                    }
                    fprintf(stderr, "[pacing] %llu presents shown in %.1f s (%llu new game frames, %llu in-between%s): gaps of 0/1/2/3/4/5+ refreshes "
                                    "%llu/%llu/%llu/%llu/%llu/%llu at %.2f Hz (driver: %.3f ms); fit %s %.4f ms rms %.3f ms x%d; guest vblank %s, "
                                    "%d refreshes a vblank held, latency %.2f ms, even/shorter/longer %llu/%llu/%llu; pictures' gaps %llu/%llu/%llu/%llu/%llu/%llu; "
                                    "replaced before shown: %llu real, %llu in-between; real targets moved on %llu refreshes for the deadline\n",
                        (unsigned long long)p.timed, double(onScreen - p.first) / 1e9, (unsigned long long)p.fresh, (unsigned long long)p.between,
                        s_fgPacingMade ? std::format(", {} made", s_fgPacingMade).c_str() : "", (unsigned long long)p.gaps[0], (unsigned long long)p.gaps[1], (unsigned long long)p.gaps[2], (unsigned long long)p.gaps[3],
                        (unsigned long long)p.gaps[4], (unsigned long long)p.gaps[5], s_androidHz > 0 ? s_androidHz : 60.0, double(refreshNs) / 1e6,
                        st.display.valid ? "valid" : "not yet", st.display.periodNs / 1e6, st.display.rmsNs / 1e6, st.display.multiple,
                        st.locked ? "locked" : "free-running", GuestVblank().HoldMultiple(), st.latencyNs / 1e6, (unsigned long long)st.even,
                        (unsigned long long)st.shorter, (unsigned long long)st.longer, (unsigned long long)p.pictureGaps[0],
                        (unsigned long long)p.pictureGaps[1], (unsigned long long)p.pictureGaps[2], (unsigned long long)p.pictureGaps[3],
                        (unsigned long long)p.pictureGaps[4], (unsigned long long)p.pictureGaps[5],
                        (unsigned long long)(s_dropped.load() - p.droppedAt), (unsigned long long)(s_betweenDropped.load() - p.betweenDroppedAt),
                        (unsigned long long)s_androidShifted.exchange(0));
                    p = {};
                    s_fgPacingMade = 0;
                    p.droppedAt = s_dropped.load();
                    p.betweenDroppedAt = s_betweenDropped.load();
                }
            }
        }
#endif

        // The surface's extent: Vulkan's current extent, else (Wayland: the
        // swapchain decides) the window's pixels.
        bool s_identityOnTurned = false;  // Android port: see CreateSwapchain
        bool s_surfaceLost = false;       // Android port: the window's surface is to be made again (RecreateSurface)

        Extent SurfaceExtent(const VkSurfaceCapabilitiesKHR& caps)
        {
            if (caps.currentExtent.width != UINT32_MAX)
                return { caps.currentExtent.width, caps.currentExtent.height };
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(s_window, &w, &h);
            return { uint32_t(std::max(w, 0)), uint32_t(std::max(h, 0)) };
        }

        Extent SurfaceExtent()
        {
            VkSurfaceCapabilitiesKHR caps{};
            if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(s_physical, s_surface, &caps) != VK_SUCCESS)
                return {};
            return SurfaceExtent(caps);
        }

        // The interface's orientation and whether the app is landscape-only
        // there: iOS's (an iPhone is), unknown and no elsewhere.
        Orientation InterfaceNow()
        {
#if defined(__APPLE__) && TARGET_OS_IOS
            return platform::ios::InterfaceOrientation(s_window);
#else
            return Orientation::Unknown;
#endif
        }

        bool LandscapeOnlyHere()
        {
#if defined(__APPLE__) && TARGET_OS_IOS
            return platform::ios::LandscapeOnly();
#else
            return false;
#endif
        }

        // iOS: the view, its window and the scene, for a log line ("" elsewhere).
        std::string GeometryNote()
        {
#if defined(__APPLE__) && TARGET_OS_IOS
            return ": " + platform::ios::DescribeGeometry(s_window);
#else
            return {};
#endif
        }

        void UpdateDisplayItem();

        double s_modeHz = 0.0;  // the window's display mode's rate (main thread; UpdateRefreshMultiple)
        std::chrono::steady_clock::time_point s_modeSince{};
        // Game frames for the refresh-rate notice: the first, and the first
        // after the last gap of RefreshNotice::kGapMs (a load). Main thread.
        std::chrono::steady_clock::time_point s_firstGameFrame{}, s_flowingSince{};

        // The refreshes per guest vblank the fit should expect on the
        // window's display (video/refresh_multiple.h), and a [vblank] line
        // when that or the mode's rate changes and there is something to say
        // (nothing at 60 Hz). Main thread: at start, each swapchain of a new
        // size, and SDL's display and mode changes.
        void UpdateRefreshMultiple(const SDL_DisplayMode* mode)
        {
            static const RefreshMultiple policy = RefreshMultiple::FromEnv(std::getenv("NFSMW_REFRESH_MULTIPLE"));
#if defined(__APPLE__)
            constexpr bool kApple = true;
#else
            constexpr bool kApple = false;
#endif
#ifdef _WIN32
            const double hz = TestDisplayHz() > 0.0f ? double(TestDisplayHz()) : mode ? double(mode->refresh_rate) : 0.0;
#else
            double hz = mode ? double(mode->refresh_rate) : 0.0;
#endif
#ifdef __ANDROID__
            if (s_androidHz > 0.0)
                hz = s_androidHz;  // the app's (SetDisplayRate): SDL's mode is the surface's first
#endif
            const int multiple = policy.For(hz, kApple);
            s_refreshMultiple.store(multiple, std::memory_order_relaxed);
            // The refresh-rate notice: the mode's rate and since when; the
            // grid check where the rate is no whole multiple of 60 (not on
            // Apple's systems: their present waits sit on no grid).
            if (hz != s_modeHz)
            {
                s_modeHz = hz;
                s_modeSince = std::chrono::steady_clock::now();
            }
            s_gridHz.store(!kApple && hz >= RefreshFit::kMinHz && RefreshFit::MultipleOf(hz) == 0 ? hz : 0.0, std::memory_order_relaxed);
            s_hfrModeHz.store(hz, std::memory_order_relaxed);
            static double loggedHz = -1.0;
            static int lines = 0;
            if (hz == loggedHz || lines >= 20)
                return;
            loggedHz = hz;
            lines++;
            if (const std::string line = policy.Describe(hz, multiple, kApple); !line.empty())
                fprintf(stderr, "[vblank] %s\n", line.c_str());
        }

        bool EnsureHdrTargets();
        void DestroyHdrTargets();
        bool EnsureHdrPipeline();
        bool EnsureHdrAverage();

        void DestroySwapchain()
        {
#ifdef __ANDROID__
            DrainPresent();
#endif
            {
                s_swapchainUse.Retire();  // the waiter is off it after this, and stays off
                std::lock_guard lock(s_timingMutex);
                std::erase_if(s_timings, [](const PresentTiming& t) { return t.swapchain == s_swapchainGeneration; });
                s_swapchainGeneration = 0;
            }
            for (VkSemaphore s : s_renderDone)
                vkDestroySemaphore(s_device, s, nullptr);
            s_renderDone.clear();
            for (VkImageView v : s_swapViews)
                rpfb::DestroyImageView(s_device, v, nullptr);
            s_swapViews.clear();
            if (s_swapchain)
                vkDestroySwapchainKHR(s_device, s_swapchain, nullptr);
            s_swapchain = VK_NULL_HANDLE;
            s_swapImages.clear();
            DestroyHdrTargets();
        }

#ifdef __ANDROID__
        // Android port: the app's window is destroyed in the background and a
        // new one comes back, so the Vulkan surface is made again from it
        // (VK_ERROR_SURFACE_LOST_KHR otherwise, every frame). False while
        // there is no window yet (still in the background).
        bool RecreateSurface()
        {
            DrainPresent();
            vkDeviceWaitIdle(s_device);
            if (s_surface)
                vkDestroySurfaceKHR(s_instance, s_surface, nullptr);
            s_surface = VK_NULL_HANDLE;
            if (!video::driver::CreateSurface(s_window, s_instance, &s_surface))  // (on the loader in use: gpu_driver.h)
            {
                s_surface = VK_NULL_HANDLE;
                return false;
            }
            VkBool32 supported = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(s_physical, s_queueFamily, s_surface, &supported);
            fprintf(stderr, "[video] the window's surface was made again (Android: back from the background)%s\n",
                supported ? "" : ", but the queue can't present to it");
            s_surfaceLost = false;
            return supported == VK_TRUE;
        }
#endif

        bool CreateSwapchain()
        {
#ifdef __ANDROID__
            DrainPresent();  // (the old swapchain, given to the new one, is the present thread's too)
#endif
#ifdef __ANDROID__
            if (!s_surface || s_surfaceLost)
            {
                if (!RecreateSurface())
                    return false;
            }
            else
            {
                VkSurfaceCapabilitiesKHR probe;
                if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(s_physical, s_surface, &probe) == VK_ERROR_SURFACE_LOST_KHR && !RecreateSurface())
                    return false;
            }
#endif
#if defined(__APPLE__) && TARGET_OS_IOS
            // The present scale: the view's bounds may have changed since its
            // scale was snapped, or the scale itself (before the surface's
            // extent is read).
            if ((s_presentScale < 1.0f || s_viewScaled) && platform::ios::SetDrawableScale(s_window, s_presentScale))
                s_viewScaled = true;
#endif
            VkSurfaceCapabilitiesKHR caps;
            vkGetPhysicalDeviceSurfaceCapabilitiesKHR(s_physical, s_surface, &caps);
            const VkExtent2D previous = s_swapExtent;
            // A landscape-only iPhone takes no portrait swapchain under a
            // landscape interface (swapchain_policy.h): the same size turned,
            // while the view is fitted back to its window.
            const Extent surface = SurfaceExtent(caps);
            const ExtentChoice choice = ChooseExtent(surface, InterfaceNow(), LandscapeOnlyHere());
            s_swapExtent = { choice.extent.width, choice.extent.height };
            if (s_swapExtent.width == 0 || s_swapExtent.height == 0)
                return false;  // minimised
            if (choice.refused)
                fprintf(stderr, "[video] the surface is %ux%u, portrait, under a landscape interface: the swapchain is %ux%u instead\n",
                    surface.width, surface.height, s_swapExtent.width, s_swapExtent.height);
            s_regionExtent.store(uint64_t(s_swapExtent.width) << 32 | s_swapExtent.height, std::memory_order_relaxed);
            // The UI lays out at and draws to the swapchain's size (the
            // drawables' with iOS's present scale), not the window's pixels.
            ui::SetFramebufferSize(s_swapExtent.width, s_swapExtent.height);

            uint32_t count = 0;
            vkGetPhysicalDeviceSurfaceFormatsKHR(s_physical, s_surface, &count, nullptr);
            std::vector<VkSurfaceFormatKHR> formats(count);
            vkGetPhysicalDeviceSurfaceFormatsKHR(s_physical, s_surface, &count, formats.data());
            // B8G8R8A8_UNORM in plain sRGB: the picture is sRGB-encoded.
            // MoltenVK lists each format in every color space it knows (asked
            // for VK_EXT_swapchain_colorspace or not), and the last
            // B8G8R8A8_UNORM entry is Display P3 *linear*: the layer showed
            // the picture's values as linear light, washed out and pale
            // (captures of the swapchain looked right: its values were).
            // HDR is either extended linear sRGB with a 16F swapchain (macOS
            // EDR) or HDR10/PQ with a 10-bit swapchain plus static metadata;
            // both are decoded/encoded in the presenter's composite pass,
            // never linear values in an 8-bit format.
            auto pick = [&](VkFormat format, VkColorSpaceKHR colorSpace) {
                return std::find_if(formats.begin(), formats.end(), [&](const VkSurfaceFormatKHR& f) {
                    return (format == VK_FORMAT_UNDEFINED || f.format == format) && f.colorSpace == colorSpace;
                });
            };
            // (EDR is macOS's alone: elsewhere extended linear sRGB is scRGB,
            // whose 1.0 is 80 nits and whose SDR white the system sets.)
            auto edr = kEdrOffered ? pick(VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT) : formats.end();
            auto pq = pick(VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT);
            if (pq == formats.end())
                pq = pick(VK_FORMAT_A2R10G10B10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT);
            if (pq == formats.end())
                pq = pick(VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_HDR10_ST2084_EXT);
            const bool hdrPossible = s_hdrSetting && kHdrOffered && s_swapchainColorspaceExt;
            float headroom = 1.0f, potential = 1.0f;
#if defined(__APPLE__) && !TARGET_OS_IOS
            if (hdrPossible)
            {
                headroom = platform::macos::DisplayHeadroom(s_window);
                potential = platform::macos::DisplayPotentialHeadroom(s_window);
            }
#endif
            bool wantEdr = false, wantPq = false;
            if (hdrPossible && !kEdrOffered)
                // HDR10 where the surface offers it: a system in HDR (or
                // gamescope with its HDR output on) lists the HDR10 formats;
                // otherwise standard range, as Auto does on a Mac without HDR.
                wantPq = pq != formats.end();
            else if (hdrPossible)
            {
                if (s_hdrFormat == 1)
                    wantEdr = true;
                else if (s_hdrFormat == 2)
                    wantPq = true;
                else
                    // Auto: EDR where the screen can show it at all (its
                    // potential headroom), even while the current headroom is
                    // still 1 until EDR content is up; standard range where it
                    // cannot. HDR10 stays an explicit choice.
                    wantEdr = potential > 1.01f;
            }
            const bool autoNoHdr = hdrPossible && (kEdrOffered ? s_hdrFormat == 0 && potential <= 1.01f : !wantPq);
            if (wantEdr && (edr == formats.end() || s_edrUnavailable))
            {
                if (!s_edrUnavailable)
                    fprintf(stderr, "[video] HDR: the surface offers no R16G16B16A16_SFLOAT in extended linear sRGB; trying HDR10\n");
                s_edrUnavailable = true;
                wantEdr = false;
                wantPq = true;
            }
            if (wantPq && (pq == formats.end() || !s_hdrMetadataExt || s_pqUnavailable))
            {
                if (!s_pqUnavailable)
                    fprintf(stderr, "[video] HDR10: %s; %s\n",
                        pq == formats.end() ? "the surface offers no PQ swapchain format" : "VK_EXT_hdr_metadata isn't available",
                        edr != formats.end() && !s_edrUnavailable ? "extended linear instead" : "standard range");
                s_pqUnavailable = true;
                wantPq = false;
            }
            if (!wantEdr && !wantPq && hdrPossible && !autoNoHdr)
                wantEdr = edr != formats.end() && !s_edrUnavailable;
            auto chosen = wantEdr ? edr : wantPq ? pq : formats.end();
            if (chosen == formats.end())
                chosen = pick(kSdrFormat, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
            if (chosen == formats.end())
                chosen = pick(VK_FORMAT_UNDEFINED, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
            if (chosen == formats.end())
                chosen = formats.begin();
            s_swapFormat = chosen->format;
            s_swapColorSpace = chosen->colorSpace;
            s_swapHdr = wantEdr || wantPq;
            s_swapPq = wantPq;
            s_hdrHeadroom = hdrPossible ? headroom : 1.0f;
            s_hdrPeakBase = s_swapPq ? float(s_hdrStrength) : std::min(hdr::PeakForHeadroom(headroom), float(s_hdrStrength));
            s_hdrPeak = s_hdrPeakBase;
            static int lastAuto = -2;
            const int autoChoice = wantEdr ? 0 : wantPq ? 1 : 2;
            if (hdrPossible && s_hdrFormat == 0 && autoChoice != lastAuto)
            {
                lastAuto = autoChoice;
                fprintf(stderr, "[video] HDR: Auto chose %s\n",
                    wantEdr ? std::format("Extended Linear (potential headroom {:.2f})", potential).c_str()
                    : wantPq ? (kEdrOffered ? "HDR10 (Extended Linear is unavailable)" : "HDR10")
                    : kEdrOffered ? "standard range (the display reports no HDR)"
                                  : "standard range (the surface offers no HDR10: is the system's HDR on?)");
            }
            if (s_swapHdr && (!EnsureHdrTargets() || !EnsureHdrPipeline()))
            {
                fprintf(stderr, "[video] HDR: its offscreen targets or composite pipeline couldn't be made; standard range\n");
                s_swapHdr = false;
                s_swapPq = false;
                s_hdrSetting = false;
                s_edrUnavailable = s_pqUnavailable = true;
                DestroyHdrTargets();
                auto sdr = pick(kSdrFormat, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
                if (sdr == formats.end())
                    sdr = pick(VK_FORMAT_UNDEFINED, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR);
                if (sdr == formats.end())
                    sdr = formats.begin();
                s_swapFormat = sdr->format;
                s_swapColorSpace = sdr->colorSpace;
                s_hdrHeadroom = 1.0f;
                s_hdrPeak = 1.0f;
            }
            s_hdrOutputActive.store(s_swapHdr, std::memory_order_relaxed);
            s_hdrStatus = s_swapPq ? std::format("HDR10 (PQ), up to {:.0f} nits", float(s_hdrStrength) * s_hdrPaperWhite)
                : s_swapHdr ? std::format("Extended Linear (EDR), up to {:.2f}x", s_hdrPeakBase) : "Standard range";
            static VkFormat loggedFormat = VK_FORMAT_UNDEFINED;
            static VkColorSpaceKHR loggedColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
            if (s_swapFormat != loggedFormat || s_swapColorSpace != loggedColorSpace)
            {
                loggedFormat = s_swapFormat;
                loggedColorSpace = s_swapColorSpace;
                fprintf(stderr, "[video] swapchain: %s (%s, %s%s)\n", s_swapPq ? "HDR10" : s_swapHdr ? "HDR" : "SDR",
                    FormatName(s_swapFormat), ColorSpaceName(s_swapColorSpace),
                    s_swapPq ? std::format(", up to {:.0f} nits", float(s_hdrStrength) * s_hdrPaperWhite).c_str()
                    : s_swapHdr ? std::format(", up to {:.2f}x", s_hdrPeakBase).c_str() : "");
            }

            VkSwapchainCreateInfoKHR info{ VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
            info.surface = s_surface;
#ifdef __APPLE__
            // MoltenVK takes the CAMetalLayer drawable inside vkQueuePresentKHR,
            // which holds the queue mutex: with 2 drawables (its minimum) that
            // waited for the display to free one, and the command processor
            // waited behind it (on an iPhone 86% of its time, "queue lock" in
            // NFSMW_LOG_LATENCY). Linux drivers ask for 3 themselves.
            info.minImageCount = std::max(caps.minImageCount, 3u);
#elif defined(__ANDROID__)
            // Android: pictures wait in the compositor for their desired
            // present times (two a step with Smooth Motion) beside the one on
            // screen; with 3 the acquire blocked the main thread a refresh.
            info.minImageCount = std::max(caps.minImageCount, s_androidTiming ? 4u : 2u);
#ifdef SB_GAME_CARBON
            // Made pictures (30 with frame generation; the hold of Frame Rate 30) put a picture a refresh
            // in the compositor's queue up to ~80 ms ahead: 6. Measured on the Anbernic at 30 with frame generation:
            // with 4 the main thread waited 11.4 ms a frame for an image and 97 % of the game's pictures found a newer
            // one already waiting; with 6, 0.4 ms and 1 %. (60 and no cap: 4, as before.)
            // (90/120: not measured on the Galaxy yet: NFSC_SWAP_IMAGES=6 there.)
            if (s_androidTiming)
                if (const int target = port::PeekTargetFps(); target == 30 || target < 0 || (target == 60 && port::FrameGen60Wanted()))
                    info.minImageCount = std::max(info.minImageCount, 6u);  // (60 with frame generation: the same, nfsc-fg60)
#endif
            // NFSC_SWAP_IMAGES=<n> (measurements): that many (the main thread's wait for one: the [ritmo] line).
            if (const char* v = std::getenv("NFSC_SWAP_IMAGES"); v && std::atoi(v) >= 2)
                info.minImageCount = std::max(caps.minImageCount, uint32_t(std::atoi(v)));
#else
            info.minImageCount = std::max(caps.minImageCount, 2u);
#endif
            if (caps.maxImageCount)
                info.minImageCount = std::min(info.minImageCount, caps.maxImageCount);
            info.imageFormat = s_swapFormat;
            info.imageColorSpace = s_swapColorSpace;
            info.imageExtent = s_swapExtent;
            info.imageArrayLayers = 1;
            info.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT);  // NFSMW_CHECK_PRESENT_SEC captures
            s_swapReadable = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
            info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
            info.preTransform = caps.currentTransform;
#ifdef __ANDROID__
            // Android port: the frames are drawn upright and the system turns
            // them (a phone's panel is portrait; the game is landscape): with
            // the surface's own transform the picture came out sideways. The
            // presents then report SUBOPTIMAL each frame, which is ignored
            // (s_identityOnTurned). Drawing pre-turned is for later (phase 2).
            s_identityOnTurned = caps.currentTransform != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR &&
                (caps.supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR);
            if (s_identityOnTurned)
                info.preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
#endif
            // Opaque where the surface offers it; else what it does offer (Android's surfaces: inherit only, the
            // window's own opacity, which is opaque).
            info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
            if (!(caps.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR))
                for (VkCompositeAlphaFlagBitsKHR a : { VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                         VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR })
                    if (caps.supportedCompositeAlpha & a)
                    {
                        info.compositeAlpha = a;
                        break;
                    }
            // V-Sync off: mailbox (no tearing, newest frame) where there is
            // one, else immediate.
            info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
            if (!s_vsync)
            {
                uint32_t modeCount = 0;
                vkGetPhysicalDeviceSurfacePresentModesKHR(s_physical, s_surface, &modeCount, nullptr);
                std::vector<VkPresentModeKHR> modes(modeCount);
                vkGetPhysicalDeviceSurfacePresentModesKHR(s_physical, s_surface, &modeCount, modes.data());
                for (VkPresentModeKHR wanted : { VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR })
                    if (std::find(modes.begin(), modes.end(), wanted) != modes.end())
                    {
                        info.presentMode = wanted;
                        break;
                    }
            }
            info.clipped = VK_TRUE;
#ifdef __ANDROID__
            if (VkResult r = vkCreateSwapchainKHR(s_device, &info, nullptr, &s_swapchain); r == VK_ERROR_SURFACE_LOST_KHR ||
                r == VK_ERROR_NATIVE_WINDOW_IN_USE_KHR)
            {
                s_swapchain = VK_NULL_HANDLE;
                s_surfaceLost = true;
                return false;  // (made again at the next try)
            }
            else if (!Check(r, "vkCreateSwapchainKHR"))
                return false;
#else
            if (!Check(vkCreateSwapchainKHR(s_device, &info, nullptr, &s_swapchain), "vkCreateSwapchainKHR"))
                return false;
#endif
            if (s_swapPq && s_setHdrMetadata)
            {
                const VkHdrMetadataEXT metadata = Hdr10Metadata(float(s_hdrStrength) * s_hdrPaperWhite, s_hdrPaperWhite);
                s_setHdrMetadata(s_device, 1, &s_swapchain, &metadata);
            }
#if defined(__APPLE__) && !TARGET_OS_IOS
            // HDR10's metadata outlives its swapchain on the layer (see
            // ClearEdrMetadata): any other swapchain drops it.
            if (!s_swapPq)
                platform::macos::ClearEdrMetadata(s_window);
#endif
            {
                // Once per change: the V-Sync setting's effect, in the log.
                static int logged = -1;
                if (logged != int(info.presentMode) * 2 + s_vsync)
                {
                    logged = int(info.presentMode) * 2 + s_vsync;
                    const char* mode = info.presentMode == VK_PRESENT_MODE_FIFO_KHR ? "FIFO"
                        : info.presentMode == VK_PRESENT_MODE_MAILBOX_KHR           ? "MAILBOX"
                                                                                    : "IMMEDIATE";
                    fprintf(stderr, "[video] present mode %s (V-Sync %s%s)\n", mode, s_vsync ? "on" : "off",
                        !s_vsync && info.presentMode == VK_PRESENT_MODE_FIFO_KHR ? "; the surface offers nothing else" : "");
                }
            }
            s_swapchainGeneration = s_swapchainUse.Publish(s_swapchain);
            if (s_uiReady)
                ui::SetFormat(TargetFormat());
            s_swapPolicy.Created({ s_swapExtent.width, s_swapExtent.height });
            static VkExtent2D logged{};
            const char* reason = std::exchange(s_swapReason, nullptr);
            if (logged.width != s_swapExtent.width || logged.height != s_swapExtent.height)
            {
                if (logged.width)  // the first one is logged with the device
                {
                    fprintf(stderr, "[video] swapchain %ux%u (was %ux%u%s%s)%s\n", s_swapExtent.width, s_swapExtent.height, logged.width,
                        logged.height, reason ? "; " : "", reason ? reason : "", GeometryNote().c_str());
                    UpdateDisplayItem();
                }
                logged = s_swapExtent;
            }
            else if (reason && previous.width && s_sameSizeLogged < 10)
            {
                s_sameSizeLogged++;
                fprintf(stderr, "[video] swapchain %ux%u again (%s)%s\n", s_swapExtent.width, s_swapExtent.height, reason,
                    s_sameSizeLogged == 10 ? "; no more same-size rebuilds logged" : "");
            }

            vkGetSwapchainImagesKHR(s_device, s_swapchain, &count, nullptr);
            s_swapImages.resize(count);
            vkGetSwapchainImagesKHR(s_device, s_swapchain, &count, s_swapImages.data());
#ifdef _WIN32
            {
                // The present mode with what else the surface offers, and
                // the images the driver made (once per change; the system
                // summary's "Present").
                uint32_t modeCount = 0;
                vkGetPhysicalDeviceSurfacePresentModesKHR(s_physical, s_surface, &modeCount, nullptr);
                std::vector<VkPresentModeKHR> modes(modeCount);
                vkGetPhysicalDeviceSurfacePresentModesKHR(s_physical, s_surface, &modeCount, modes.data());
                std::string offered;
                for (VkPresentModeKHR m : modes)
                    offered += std::format("{}{}", offered.empty() ? "" : ", ",
                        m == VK_PRESENT_MODE_IMMEDIATE_KHR ? "IMMEDIATE" : m == VK_PRESENT_MODE_MAILBOX_KHR ? "MAILBOX"
                        : m == VK_PRESENT_MODE_FIFO_KHR ? "FIFO" : m == VK_PRESENT_MODE_FIFO_RELAXED_KHR ? "FIFO_RELAXED"
                        : std::to_string(int(m)));
                std::string text = std::format("{} (V-Sync {}), {} images (the surface offers {}, and {} images)",
                    info.presentMode == VK_PRESENT_MODE_FIFO_KHR ? "FIFO" : info.presentMode == VK_PRESENT_MODE_MAILBOX_KHR ? "MAILBOX"
                        : "IMMEDIATE", s_vsync ? "on" : "off", count, offered,
                    caps.maxImageCount ? std::format("{} to {}", caps.minImageCount, caps.maxImageCount)
                                       : std::format("{} or more", caps.minImageCount));
                if (text != s_presentText)
                {
                    s_presentText = text;
                    fprintf(stderr, "[video] swapchain: %s\n", text.c_str());
                    if (s_contextReady)
                        report::SetSystemItem("Present", s_presentText + "; " + s_timingText);
                }
                static bool first = true;
                NoteDisplay(std::exchange(first, false) ? "seen at start" : "seen as the swapchain was rebuilt");
            }
#endif
            s_renderDone.resize(count);
            VkSemaphoreCreateInfo si{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
            for (auto& s : s_renderDone)
                vkCreateSemaphore(s_device, &si, nullptr, &s);
            s_swapViews.resize(count);
            for (uint32_t i = 0; i < count; i++)
            {
                VkImageViewCreateInfo vci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
                vci.image = s_swapImages[i];
                vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
                vci.format = s_swapFormat;
                vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
                rpfb::CreateImageView(s_device, &vci, nullptr, &s_swapViews[i]);
            }
            return true;
        }

        bool EnsureSource(uint32_t width, uint32_t height)
        {
            if (s_source && s_sourceWidth == width && s_sourceHeight == height)
                return true;
            WaitIdle();
            if (s_source)
            {
                rpfb::DestroyImage(s_device, s_source, nullptr);
                vkFreeMemory(s_device, s_sourceMemory, nullptr);
            }
            VkImageCreateInfo ii{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
            ii.imageType = VK_IMAGE_TYPE_2D;
            ii.format = VK_FORMAT_B8G8R8A8_UNORM;
            ii.extent = { width, height, 1 };
            ii.mipLevels = 1;
            ii.arrayLayers = 1;
            ii.samples = VK_SAMPLE_COUNT_1_BIT;
            ii.tiling = VK_IMAGE_TILING_OPTIMAL;
            ii.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            if (!Check(rpfb::CreateImage(s_device, &ii, nullptr, &s_source), "vkCreateImage"))
                return false;
            VkMemoryRequirements req;
            vkGetImageMemoryRequirements(s_device, s_source, &req);
            VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            ai.allocationSize = req.size;
            ai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            vkAllocateMemory(s_device, &ai, nullptr, &s_sourceMemory);
            vkBindImageMemory(s_device, s_source, s_sourceMemory, 0);
            s_sourceWidth = width;
            s_sourceHeight = height;
            return true;
        }

        bool EnsureStaging(Frame& f, VkDeviceSize size)
        {
            if (f.staging && f.stagingSize >= size)
                return true;
            if (f.staging)
            {
                vkDestroyBuffer(s_device, f.staging, nullptr);
                vkFreeMemory(s_device, f.stagingMemory, nullptr);
            }
            VkBufferCreateInfo bi{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
            bi.size = size;
            bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
            vkCreateBuffer(s_device, &bi, nullptr, &f.staging);
            VkMemoryRequirements req;
            vkGetBufferMemoryRequirements(s_device, f.staging, &req);
            VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            ai.allocationSize = req.size;
            ai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits,
                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            vkAllocateMemory(s_device, &ai, nullptr, &f.stagingMemory);
            vkBindBufferMemory(s_device, f.staging, f.stagingMemory, 0);
            vkMapMemory(s_device, f.stagingMemory, 0, size, 0, &f.stagingMapped);
            f.stagingSize = size;
            return true;
        }

        void Barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
            VkAccessFlags srcAccess, VkAccessFlags dstAccess, VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage)
        {
            VkImageMemoryBarrier b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
            b.oldLayout = from;
            b.newLayout = to;
            b.srcAccessMask = srcAccess;
            b.dstAccessMask = dstAccess;
            b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = image;
            b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
        }

        // A copy of part of a rendered image on its way to the host.

        // Records a copy of `rect` of `image` (in `layout`, last written at
        // `stage` with `access`) into a host-visible buffer, and puts the
        // image back in `layout` for the writes that follow.
        RegionCapture RecordRegionCapture(VkCommandBuffer cmd, VkImage image, VkFormat format, VkImageLayout layout,
            VkAccessFlags access, VkPipelineStageFlags stage, VkRect2D rect)
        {
            RegionCapture c;
            c.width = rect.extent.width;
            c.height = rect.extent.height;
            c.format = format;
            VkBufferCreateInfo bci{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
            bci.size = VkDeviceSize(c.width) * c.height * 4;
            bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
            if (bci.size == 0 || vkCreateBuffer(s_device, &bci, nullptr, &c.buffer) != VK_SUCCESS)
                return {};
            VkMemoryRequirements req;
            vkGetBufferMemoryRequirements(s_device, c.buffer, &req);
            VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            ai.allocationSize = req.size;
            // Cached host memory where there is (invalidated before the read): on phones the coherent kind is
            // uncached, and reading a capture out of it (NFSMW_FRAME_TAP's minimap, ten a second) kept a third of a
            // little core busy in FinishRegionCapture, a measuring tool's own load in the measurements.
            ai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
            if (ai.memoryTypeIndex == UINT32_MAX)
                ai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            if (vkAllocateMemory(s_device, &ai, nullptr, &c.memory) != VK_SUCCESS)
            {
                vkDestroyBuffer(s_device, c.buffer, nullptr);
                return {};
            }
            vkBindBufferMemory(s_device, c.buffer, c.memory, 0);
            Barrier(cmd, image, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, access, VK_ACCESS_TRANSFER_READ_BIT, stage,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkBufferImageCopy region{};
            region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            region.imageOffset = { rect.offset.x, rect.offset.y, 0 };
            region.imageExtent = { c.width, c.height, 1 };
            vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, c.buffer, 1, &region);
            VkBufferMemoryBarrier hostRead{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
            hostRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            hostRead.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            hostRead.srcQueueFamilyIndex = hostRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            hostRead.buffer = c.buffer;
            hostRead.size = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &hostRead, 0, nullptr);
            Barrier(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, layout, VK_ACCESS_TRANSFER_READ_BIT, access,
                VK_PIPELINE_STAGE_TRANSFER_BIT, stage);
            return c;
        }

        // After the frame's fence: the pixels as RGB, then the buffer freed.
        CapturedFrame FinishRegionCapture(RegionCapture& c)
        {
            CapturedFrame frame;
            const bool bgr = c.format == VK_FORMAT_B8G8R8A8_UNORM || c.format == VK_FORMAT_B8G8R8A8_SRGB;
            const bool rgb = c.format == VK_FORMAT_R8G8B8A8_UNORM || c.format == VK_FORMAT_R8G8B8A8_SRGB;
            void* mapped = nullptr;
            if ((bgr || rgb) && vkMapMemory(s_device, c.memory, 0, VK_WHOLE_SIZE, 0, &mapped) == VK_SUCCESS)
            {
                const VkMappedMemoryRange range{ VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, c.memory, 0, VK_WHOLE_SIZE };
                vkInvalidateMappedMemoryRanges(s_device, 1, &range);  // (cached, not coherent memory: see RecordRegionCapture)
                // One bulk copy out first: the memory is uncached on phones, where byte reads cost ~35 ms a capture.
                const std::vector<uint8_t> copy(static_cast<const uint8_t*>(mapped), static_cast<const uint8_t*>(mapped) + size_t(c.width) * c.height * 4);
                const uint8_t* px = copy.data();
                frame.width = c.width;
                frame.height = c.height;
                frame.rgb.resize(size_t(c.width) * c.height * 3);
                for (size_t i = 0, n = size_t(c.width) * c.height; i < n; i++)
                    for (int k = 0; k < 3; k++)
                        frame.rgb[i * 3 + k] = px[i * 4 + (bgr ? 2 - k : k)];
                vkUnmapMemory(s_device, c.memory);
            }
            vkDestroyBuffer(s_device, c.buffer, nullptr);
            vkFreeMemory(s_device, c.memory, nullptr);
            c = {};
            return frame;
        }

        // ---------------------------------------------------------------
        // Post-processing, when presenting: anti-aliasing at the game's
        // resolution (compute, into s_aa), then scaling into the letterboxed
        // part of the window (fragment). The 360 drew NFSMW with 2x MSAA; the
        // renderer draws single-sampled, so edges get an FXAA-style pass
        // (edge-directed, with a sub-pixel blend). Scaling is Catmull-Rom
        // bicubic with optional sharpening, clamped to the 2x2 source texels
        // around each sample so it can't ring.
        // NFSMW_AA=0 turns the anti-aliasing off; NFSMW_SCALING=linear (or
        // bicubic, the default); NFSMW_SHARPEN=<0..1> (default 0.3). If the
        // pipelines can't be built, frames are blitted as before.
        const char* kFullscreenVs = R"(#version 460
layout(location = 0) out vec2 uv;
void main()
{
    vec2 p = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    uv = p;
    gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
)";

        const char* kAaCs = R"(#version 460
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D src;
layout(set = 0, binding = 1, rgba8) uniform writeonly image2D dst;
// band: the 16:9 band's columns x..y and rows z..w (video::BandOf), used
// when bandOn is 1 (video/band_filter.h).
layout(push_constant) uniform P { ivec2 size; float subpixel; uint bandOn; ivec4 band; } p;

const float kEdgeMin = 0.0312;      // no AA on darker contrast than this
const float kEdgeRelative = 0.125;  // ... or than this fraction of the local maximum

// This pixel's span of the band's three along each axis, as uv: every fetch
// stays between its first and last texel centres (band_filter.h's Clamp).
vec2 spanLo = vec2(0.0), spanHi = vec2(1.0);

float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
vec3 at(vec2 uv)
{
    if (p.bandOn != 0u)
        uv = clamp(uv, spanLo, spanHi);
    return textureLod(src, uv, 0.0).rgb;
}

// band_filter.h's SpanOf: [0, lo), [lo, hi) or [hi, size) holding t.
vec2 spanOf(float t, int lo, int hi, int size)
{
    return t < float(lo) ? vec2(0.0, float(lo)) : t < float(hi) ? vec2(float(lo), float(hi)) : vec2(float(hi), float(size));
}

void main()
{
    ivec2 pix = ivec2(gl_GlobalInvocationID.xy);
    if (pix.x >= p.size.x || pix.y >= p.size.y)
        return;
    vec2 texel = 1.0 / vec2(p.size);
    vec2 uv = (vec2(pix) + 0.5) * texel;
    if (p.bandOn != 0u)
    {
        vec2 sx = spanOf(float(pix.x) + 0.5, p.band.x, p.band.y, p.size.x), sy = spanOf(float(pix.y) + 0.5, p.band.z, p.band.w, p.size.y);
        spanLo = (vec2(sx.x, sy.x) + 0.5) * texel;
        spanHi = (vec2(sx.y, sy.y) - 0.5) * texel;
    }
    vec3 center = at(uv);
    float lM = luma(center);
    float lN = luma(at(uv + vec2(0.0, -texel.y))), lS = luma(at(uv + vec2(0.0, texel.y)));
    float lW = luma(at(uv + vec2(-texel.x, 0.0))), lE = luma(at(uv + vec2(texel.x, 0.0)));
    float lMin = min(lM, min(min(lN, lS), min(lW, lE)));
    float lMax = max(lM, max(max(lN, lS), max(lW, lE)));
    float range = lMax - lMin;
    if (range < max(kEdgeMin, lMax * kEdgeRelative))
    {
        imageStore(dst, pix, vec4(center, 1.0));
        return;
    }
    float lNW = luma(at(uv - texel)), lSE = luma(at(uv + texel));
    float lNE = luma(at(uv + vec2(texel.x, -texel.y))), lSW = luma(at(uv + vec2(-texel.x, texel.y)));

    // The edge's orientation: where luma changes most (across rows for a
    // horizontal edge).
    float acrossRows = abs(lNW + lSW - 2.0 * lW) + 2.0 * abs(lN + lS - 2.0 * lM) + abs(lNE + lSE - 2.0 * lE);
    float acrossColumns = abs(lNW + lNE - 2.0 * lN) + 2.0 * abs(lW + lE - 2.0 * lM) + abs(lSW + lSE - 2.0 * lS);
    bool horizontal = acrossRows >= acrossColumns;

    // Which side of this pixel the edge is on: the steeper neighbour.
    float lBefore = horizontal ? lN : lW, lAfter = horizontal ? lS : lE;
    float gBefore = abs(lBefore - lM), gAfter = abs(lAfter - lM);
    bool before = gBefore >= gAfter;
    float threshold = 0.25 * max(gBefore, gAfter);
    float step = horizontal ? texel.y : texel.x;
    float edgeLuma = 0.5 * ((before ? lBefore : lAfter) + lM);
    if (before)
        step = -step;

    // Walk along the edge both ways until the luma leaves the edge's.
    vec2 onEdge = uv;
    if (horizontal) onEdge.y += 0.5 * step; else onEdge.x += 0.5 * step;
    vec2 along = horizontal ? vec2(texel.x, 0.0) : vec2(0.0, texel.y);
    vec2 uvA = onEdge - along, uvB = onEdge + along;
    float dA = luma(at(uvA)) - edgeLuma, dB = luma(at(uvB)) - edgeLuma;
    bool endA = abs(dA) >= threshold, endB = abs(dB) >= threshold;
    const float strides[10] = float[](1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0);
    for (int i = 0; i < 10 && !(endA && endB); i++)
    {
        if (!endA) { uvA -= along * strides[i]; dA = luma(at(uvA)) - edgeLuma; endA = abs(dA) >= threshold; }
        if (!endB) { uvB += along * strides[i]; dB = luma(at(uvB)) - edgeLuma; endB = abs(dB) >= threshold; }
    }
    float distA = horizontal ? uv.x - uvA.x : uv.y - uvA.y;
    float distB = horizontal ? uvB.x - uv.x : uvB.y - uv.y;
    bool nearerA = distA < distB;
    float offset = 0.5 - min(distA, distB) / (distA + distB);
    // Only blend from the end whose luma variation goes the way this
    // pixel's does (otherwise this pixel is on the edge's far side).
    if (((nearerA ? dA : dB) < 0.0) == (lM < edgeLuma))
        offset = 0.0;

    // Sub-pixel aliasing (thin lines, single-pixel features).
    float average = (2.0 * (lN + lS + lW + lE) + lNW + lNE + lSW + lSE) / 12.0;
    float sub = clamp(abs(average - lM) / range, 0.0, 1.0);
    sub = (3.0 - 2.0 * sub) * sub * sub;
    offset = max(offset, sub * sub * p.subpixel);

    vec2 sampleUv = uv;
    if (horizontal) sampleUv.y += offset * step; else sampleUv.x += offset * step;
    imageStore(dst, pix, vec4(at(sampleUv), 1.0));
}
)";

        const char* kScaleFs = R"(#version 460
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
layout(set = 0, binding = 0) uniform sampler2D src;
// band: the 16:9 band's columns x..y and rows z..w in texels (video::BandOf),
// used when bandOn is 1 (video/band_filter.h).
layout(push_constant) uniform P { vec2 size; float sharpen; uint bicubic; vec4 band; uint bandOn; } p;

// The span of the band's three along each axis that this pixel's centre
// falls in, as uv: every tap stays between its first and last texel centres
// (band_filter.h's Clamp), so a strip's pixel reads only the strip.
vec2 spanLo = vec2(0.0), spanHi = vec2(1.0);

vec3 at(vec2 t)
{
    if (p.bandOn != 0u)
        t = clamp(t, spanLo, spanHi);
    return textureLod(src, t, 0.0).rgb;
}

// band_filter.h's SpanOf: [0, lo), [lo, hi) or [hi, size) holding t.
vec2 spanOf(float t, float lo, float hi, float size)
{
    return t < lo ? vec2(0.0, lo) : t < hi ? vec2(lo, hi) : vec2(hi, size);
}

void setSpan()
{
    if (p.bandOn == 0u)
        return;
    vec2 pos = uv * p.size;
    vec2 sx = spanOf(pos.x, p.band.x, p.band.y, p.size.x), sy = spanOf(pos.y, p.band.z, p.band.w, p.size.y);
    spanLo = (vec2(sx.x, sy.x) + 0.5) / p.size;
    spanHi = (vec2(sx.y, sy.y) - 0.5) / p.size;
}

// The anti-aliasing pass (kAaCs) for the pixel at uv, from src itself: at 1:1 the scale pass draws it straight
// (bicubic 2, nfsc-gpu4) instead of the compute pass writing an image this pass then reads texel for texel.
float aaLuma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
vec3 aaAt(vec2 aaUv)
{
    const float kEdgeMin = 0.0312, kEdgeRelative = 0.125, kSubpixel = 0.5;
    vec2 texel = 1.0 / p.size;
    vec2 uv = (floor(aaUv * p.size) + 0.5) * texel;
    vec3 center = at(uv);
    float lM = aaLuma(center);
    float lN = aaLuma(at(uv + vec2(0.0, -texel.y))), lS = aaLuma(at(uv + vec2(0.0, texel.y)));
    float lW = aaLuma(at(uv + vec2(-texel.x, 0.0))), lE = aaLuma(at(uv + vec2(texel.x, 0.0)));
    float lMin = min(lM, min(min(lN, lS), min(lW, lE)));
    float lMax = max(lM, max(max(lN, lS), max(lW, lE)));
    float range = lMax - lMin;
    if (range < max(kEdgeMin, lMax * kEdgeRelative))
        return center;
    float lNW = aaLuma(at(uv - texel)), lSE = aaLuma(at(uv + texel));
    float lNE = aaLuma(at(uv + vec2(texel.x, -texel.y))), lSW = aaLuma(at(uv + vec2(-texel.x, texel.y)));
    float acrossRows = abs(lNW + lSW - 2.0 * lW) + 2.0 * abs(lN + lS - 2.0 * lM) + abs(lNE + lSE - 2.0 * lE);
    float acrossColumns = abs(lNW + lNE - 2.0 * lN) + 2.0 * abs(lW + lE - 2.0 * lM) + abs(lSW + lSE - 2.0 * lS);
    bool horizontal = acrossRows >= acrossColumns;
    float lBefore = horizontal ? lN : lW, lAfter = horizontal ? lS : lE;
    float gBefore = abs(lBefore - lM), gAfter = abs(lAfter - lM);
    bool before = gBefore >= gAfter;
    float threshold = 0.25 * max(gBefore, gAfter);
    float step = horizontal ? texel.y : texel.x;
    float edgeLuma = 0.5 * ((before ? lBefore : lAfter) + lM);
    if (before)
        step = -step;
    vec2 onEdge = uv;
    if (horizontal) onEdge.y += 0.5 * step; else onEdge.x += 0.5 * step;
    vec2 along = horizontal ? vec2(texel.x, 0.0) : vec2(0.0, texel.y);
    vec2 uvA = onEdge - along, uvB = onEdge + along;
    float dA = aaLuma(at(uvA)) - edgeLuma, dB = aaLuma(at(uvB)) - edgeLuma;
    bool endA = abs(dA) >= threshold, endB = abs(dB) >= threshold;
    const float strides[10] = float[](1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0);
    for (int i = 0; i < 10 && !(endA && endB); i++)
    {
        if (!endA) { uvA -= along * strides[i]; dA = aaLuma(at(uvA)) - edgeLuma; endA = abs(dA) >= threshold; }
        if (!endB) { uvB += along * strides[i]; dB = aaLuma(at(uvB)) - edgeLuma; endB = abs(dB) >= threshold; }
    }
    float distA = horizontal ? uv.x - uvA.x : uv.y - uvA.y;
    float distB = horizontal ? uvB.x - uv.x : uvB.y - uv.y;
    bool nearerA = distA < distB;
    float offset = 0.5 - min(distA, distB) / (distA + distB);
    if (((nearerA ? dA : dB) < 0.0) == (lM < edgeLuma))
        offset = 0.0;
    float average = (2.0 * (lN + lS + lW + lE) + lNW + lNE + lSW + lSE) / 12.0;
    float sub = clamp(abs(average - lM) / range, 0.0, 1.0);
    sub = (3.0 - 2.0 * sub) * sub * sub;
    offset = max(offset, sub * sub * kSubpixel);
    vec2 sampleUv = uv;
    if (horizontal) sampleUv.y += offset * step; else sampleUv.x += offset * step;
    return at(sampleUv);
}

// Catmull-Rom bicubic from 9 bilinear taps: the middle two weights of each
// axis are folded into one bilinear fetch.
vec3 catmullRom(vec2 t, vec2 texel)
{
    vec2 pos = t * p.size;
    vec2 c = floor(pos - 0.5) + 0.5;
    vec2 f = pos - c;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2;
    vec2 t0 = (c - 1.0) * texel, t12 = (c + w2 / w12) * texel, t3 = (c + 2.0) * texel;
    return at(vec2(t0.x, t0.y)) * w0.x * w0.y + at(vec2(t12.x, t0.y)) * w12.x * w0.y + at(vec2(t3.x, t0.y)) * w3.x * w0.y +
        at(vec2(t0.x, t12.y)) * w0.x * w12.y + at(vec2(t12.x, t12.y)) * w12.x * w12.y + at(vec2(t3.x, t12.y)) * w3.x * w12.y +
        at(vec2(t0.x, t3.y)) * w0.x * w3.y + at(vec2(t12.x, t3.y)) * w12.x * w3.y + at(vec2(t3.x, t3.y)) * w3.x * w3.y;
}

void main()
{
    setSpan();
    if (p.bicubic == 0u)
    {
        color = vec4(at(uv), 1.0);
        return;
    }
    if (p.bicubic == 2u)
    {
        color = vec4(aaAt(uv), 1.0);
        return;
    }
    vec2 texel = 1.0 / p.size;
    vec3 c = catmullRom(uv, texel);
    // Sharpen against the bilinear sample, then clamp to the 2x2 texels
    // around the sample: detail gets crisper without halos or ringing.
    vec2 corner = (floor(uv * p.size - 0.5) + 0.5) * texel;
    vec3 a = at(corner), b = at(corner + vec2(texel.x, 0.0)), d = at(corner + vec2(0.0, texel.y)), e = at(corner + texel);
    vec3 lo = min(min(a, b), min(d, e)), hi = max(max(a, b), max(d, e));
    c = clamp(c + p.sharpen * (c - at(uv)), lo, hi);
    color = vec4(c, 1.0);
}
)";

        // NFSMW_FAST_SCALE=1 (default on Apple, below; for phones, where this pass at
        // the screen's size is most of the post-processing): the same
        // scaling from 7 fetches a pixel instead of 14 (above). The 2x2
        // texels around the sample come from one gather per channel, and the
        // bilinear sample sharpened against and Catmull-Rom's middle tap are
        // blends of those 4; the 4 corner taps (at most 1.6% of the weight,
        // 1.5 texels away diagonally) are left out and the rest renormalised.
        // The clamp is the same. (A real frame: at most 3 levels apart.)
        const char* kScaleFastFs = R"(#version 460
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
layout(set = 0, binding = 0) uniform sampler2D src;
// band, bandOn: as kScaleFs's.
layout(push_constant) uniform P { vec2 size; float sharpen; uint bicubic; vec4 band; uint bandOn; } p;

vec2 spanLo = vec2(0.0), spanHi = vec2(1.0);  // as kScaleFs's

vec3 at(vec2 t)
{
    if (p.bandOn != 0u)
        t = clamp(t, spanLo, spanHi);
    return textureLod(src, t, 0.0).rgb;
}

vec2 spanOf(float t, float lo, float hi, float size)
{
    return t < lo ? vec2(0.0, lo) : t < hi ? vec2(lo, hi) : vec2(hi, size);
}

// The anti-aliasing pass (kAaCs) for the pixel at uv, from src itself: at 1:1 the scale pass draws it straight
// (bicubic 2, nfsc-gpu4) instead of the compute pass writing an image this pass then reads texel for texel.
float aaLuma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
vec3 aaAt(vec2 aaUv)
{
    const float kEdgeMin = 0.0312, kEdgeRelative = 0.125, kSubpixel = 0.5;
    vec2 texel = 1.0 / p.size;
    vec2 uv = (floor(aaUv * p.size) + 0.5) * texel;
    vec3 center = at(uv);
    float lM = aaLuma(center);
    float lN = aaLuma(at(uv + vec2(0.0, -texel.y))), lS = aaLuma(at(uv + vec2(0.0, texel.y)));
    float lW = aaLuma(at(uv + vec2(-texel.x, 0.0))), lE = aaLuma(at(uv + vec2(texel.x, 0.0)));
    float lMin = min(lM, min(min(lN, lS), min(lW, lE)));
    float lMax = max(lM, max(max(lN, lS), max(lW, lE)));
    float range = lMax - lMin;
    if (range < max(kEdgeMin, lMax * kEdgeRelative))
        return center;
    float lNW = aaLuma(at(uv - texel)), lSE = aaLuma(at(uv + texel));
    float lNE = aaLuma(at(uv + vec2(texel.x, -texel.y))), lSW = aaLuma(at(uv + vec2(-texel.x, texel.y)));
    float acrossRows = abs(lNW + lSW - 2.0 * lW) + 2.0 * abs(lN + lS - 2.0 * lM) + abs(lNE + lSE - 2.0 * lE);
    float acrossColumns = abs(lNW + lNE - 2.0 * lN) + 2.0 * abs(lW + lE - 2.0 * lM) + abs(lSW + lSE - 2.0 * lS);
    bool horizontal = acrossRows >= acrossColumns;
    float lBefore = horizontal ? lN : lW, lAfter = horizontal ? lS : lE;
    float gBefore = abs(lBefore - lM), gAfter = abs(lAfter - lM);
    bool before = gBefore >= gAfter;
    float threshold = 0.25 * max(gBefore, gAfter);
    float step = horizontal ? texel.y : texel.x;
    float edgeLuma = 0.5 * ((before ? lBefore : lAfter) + lM);
    if (before)
        step = -step;
    vec2 onEdge = uv;
    if (horizontal) onEdge.y += 0.5 * step; else onEdge.x += 0.5 * step;
    vec2 along = horizontal ? vec2(texel.x, 0.0) : vec2(0.0, texel.y);
    vec2 uvA = onEdge - along, uvB = onEdge + along;
    float dA = aaLuma(at(uvA)) - edgeLuma, dB = aaLuma(at(uvB)) - edgeLuma;
    bool endA = abs(dA) >= threshold, endB = abs(dB) >= threshold;
    const float strides[10] = float[](1.0, 1.0, 1.0, 1.5, 2.0, 2.0, 2.0, 2.0, 4.0, 8.0);
    for (int i = 0; i < 10 && !(endA && endB); i++)
    {
        if (!endA) { uvA -= along * strides[i]; dA = aaLuma(at(uvA)) - edgeLuma; endA = abs(dA) >= threshold; }
        if (!endB) { uvB += along * strides[i]; dB = aaLuma(at(uvB)) - edgeLuma; endB = abs(dB) >= threshold; }
    }
    float distA = horizontal ? uv.x - uvA.x : uv.y - uvA.y;
    float distB = horizontal ? uvB.x - uv.x : uvB.y - uv.y;
    bool nearerA = distA < distB;
    float offset = 0.5 - min(distA, distB) / (distA + distB);
    if (((nearerA ? dA : dB) < 0.0) == (lM < edgeLuma))
        offset = 0.0;
    float average = (2.0 * (lN + lS + lW + lE) + lNW + lNE + lSW + lSE) / 12.0;
    float sub = clamp(abs(average - lM) / range, 0.0, 1.0);
    sub = (3.0 - 2.0 * sub) * sub * sub;
    offset = max(offset, sub * sub * kSubpixel);
    vec2 sampleUv = uv;
    if (horizontal) sampleUv.y += offset * step; else sampleUv.x += offset * step;
    return at(sampleUv);
}


void main()
{
    vec2 sx = vec2(0.0), sy = vec2(0.0);
    if (p.bandOn != 0u)
    {
        vec2 pos = uv * p.size;
        sx = spanOf(pos.x, p.band.x, p.band.y, p.size.x);
        sy = spanOf(pos.y, p.band.z, p.band.w, p.size.y);
        spanLo = (vec2(sx.x, sy.x) + 0.5) / p.size;
        spanHi = (vec2(sx.y, sy.y) - 0.5) / p.size;
    }
    if (p.bicubic == 0u)
    {
        color = vec4(at(uv), 1.0);
        return;
    }
    if (p.bicubic == 2u)
    {
        color = vec4(aaAt(uv), 1.0);
        return;
    }
    vec2 texel = 1.0 / p.size;
    vec2 pos = uv * p.size;
    vec2 c = floor(pos - 0.5) + 0.5;
    vec2 f = pos - c;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    vec2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    vec2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    vec2 w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2;
    vec2 g = w2 / w12;
    vec2 t0 = (c - 1.0) * texel, t12 = (c + g) * texel, t3 = (c + 2.0) * texel;
    // Gathers return (x0,y1), (x1,y1), (x1,y0), (x0,y0).
    vec2 mid = (c + 0.5) * texel;
    vec4 r = textureGather(src, mid, 0), gr = textureGather(src, mid, 1), b = textureGather(src, mid, 2);
    vec3 a = vec3(r.w, gr.w, b.w), e = vec3(r.z, gr.z, b.z), d = vec3(r.x, gr.x, b.x), h = vec3(r.y, gr.y, b.y);
    if (p.bandOn != 0u)
    {
        // The gather's row or column past this pixel's span reads the
        // span's edge one instead (band_filter.h's ClampTexel): rows a e
        // (first) and d h, columns a d (first) and e h.
        vec2 first = c - 0.5;
        if (first.y < sy.x) { a = d; e = h; } else if (first.y + 1.0 >= sy.y) { d = a; h = e; }
        if (first.x < sx.x) { a = e; d = h; } else if (first.x + 1.0 >= sx.y) { e = a; h = d; }
    }
    vec3 middle = mix(mix(a, e, g.x), mix(d, h, g.x), g.y);
    vec3 bilinear = mix(mix(a, e, f.x), mix(d, h, f.x), f.y);
    float wN = w12.x * w0.y, wW = w0.x * w12.y, wM = w12.x * w12.y, wE = w3.x * w12.y, wS = w12.x * w3.y;
    vec3 cr = (at(vec2(t12.x, t0.y)) * wN + at(vec2(t0.x, t12.y)) * wW + middle * wM + at(vec2(t3.x, t12.y)) * wE +
        at(vec2(t12.x, t3.y)) * wS) / (wN + wW + wM + wE + wS);
    vec3 lo = min(min(a, e), min(d, h)), hi = max(max(a, e), max(d, h));
    color = vec4(clamp(cr + p.sharpen * (cr - bilinear), lo, hi), 1.0);
}
)";
        // NFSMW_FAST_SCALE: on by default on Apple (iPad: scale pass 1.26 ->
        // 1.07 ms, the same picture within 3 levels) and arm64 Linux (Steam
        // Frame: post-processing 0.47 -> 0.39 ms), off elsewhere until
        // measured there; =0/=1 overrides.
#if defined(__APPLE__) || (defined(__linux__) && defined(__aarch64__))
        constexpr bool kFastScaleByDefault = true;
#else
        constexpr bool kFastScaleByDefault = false;
#endif
        const bool s_fastScale = [] { const char* v = std::getenv("NFSMW_FAST_SCALE"); return v ? v[0] == '1' : kFastScaleByDefault; }();

        // Brightness, the 360's display gamma and Cooler Colors (video/display_tone.h): the
        // scale shader in use, its main renamed scaleMain, then this main,
        // which looks each channel of its result up in the tone table (256
        // entries for the values k/255, linear between them). The tables
        // are made on the CPU. With Brightness 0, the 360's gamma off and
        // Cooler Colors off the plain scale pipeline draws, so that picture (v0.1.3's) is the same,
        // bit for bit, as without this.
        const char* kToneGlsl = R"(
layout(set = 0, binding = 1) uniform sampler2D toneTable;

vec3 toneOf(vec3 c)
{
    vec3 t = clamp(c, 0.0, 1.0) * (255.0 / 256.0) + (0.5 / 256.0);
    return vec3(textureLod(toneTable, vec2(t.r, 0.5), 0.0).r, textureLod(toneTable, vec2(t.g, 0.5), 0.0).g,
        textureLod(toneTable, vec2(t.b, 0.5), 0.0).b);
}

void main()
{
    scaleMain();
    color = vec4(toneOf(color.rgb), color.a);
}
)";

        // HDR's last pass: the SDR scene (sRGB-encoded, 8-bit) expanded into
        // the display's headroom, then the SDR UI (premultiplied, sRGB) over
        // it. With a float picture (NFS: Carbon: the game's own frame before
        // its 8-bit copy clipped it) the highlights are its light above SDR
        // white instead of the expansion's guess. EDR outputs linear light for the extended-linear swapchain;
        // HDR10 outputs PQ code values for the 10-bit HDR10 swapchain.
        const char* kHdrCompositeFs = R"(#version 460
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
layout(set = 0, binding = 0) uniform sampler2D sceneTex;  // B8G8R8A8_UNORM, sRGB-encoded
layout(set = 0, binding = 1) uniform sampler2D uiTex;     // B8G8R8A8_UNORM, premultiplied, sRGB-encoded
layout(std430, set = 0, binding = 2) readonly buffer State { float smoothed; float average; float localV8[576]; } st;  // kHdrAverageCs, this frame
layout(set = 0, binding = 3) uniform sampler2D floatTex;  // the float picture (floatScene), sRGB-encoded beyond 1.0
// picture: the game's picture in the swapchain, as uv origin and uv-to-picture scale.
layout(push_constant) uniform P { float peak; float sdrWhiteNits; uint pq; uint floatScene; vec4 picture; float localBudget; } p;

// hdr::FramePeak: keep peak * average at SDR white, so a mostly white frame
// isn't a full-screen flash; darker frames keep the requested peak.
float framePeak(float base, float average)
{
    base = max(base, 1.0);
    average = clamp(average, 0.0, 1.0);
    return average > 0.0 ? clamp(min(base, 1.0 / average), 1.0, base) : base;
}

vec3 srgbToLinear(vec3 c)
{
    vec3 lo = c / 12.92;
    vec3 hi = pow((c + 0.055) / 1.055, vec3(2.4));
    return mix(hi, lo, lessThanEqual(c, vec3(0.04045)));
}

vec3 linearToSrgb(vec3 c)
{
    c = clamp(c, 0.0, 1.0);
    vec3 lo = c * 12.92;
    vec3 hi = 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055;
    return mix(hi, lo, lessThanEqual(c, vec3(0.0031308)));
}

// hdr::LocalScale: the share of the added light this pixel keeps, so that
// its neighbourhood (kHdrAverageCs's 3x3 cells' mean v^8, between cell
// centres) adds at most localBudget of SDR white; 0 turns it off.
float localScale(vec2 uv, float peak)
{
    if (p.localBudget <= 0.0)
        return 1.0;
    vec2 pos = clamp(uv * vec2(32.0, 18.0) - 0.5, vec2(0.0), vec2(31.0, 17.0));
    ivec2 c0 = ivec2(floor(pos));
    ivec2 c1 = min(c0 + 1, ivec2(31, 17));
    vec2 f = pos - vec2(c0);
    float v8 = mix(mix(st.localV8[c0.y * 32 + c0.x], st.localV8[c0.y * 32 + c1.x], f.x),
        mix(st.localV8[c1.y * 32 + c0.x], st.localV8[c1.y * 32 + c1.x], f.x), f.y);
    float added = (max(peak, 1.0) - 1.0) * max(v8, 0.0);
    return added <= p.localBudget ? 1.0 : p.localBudget / added;
}

vec3 expand(vec3 v, float peak, float scale)
{
    // Expand the light, not each channel: the ratio between channels (hue
    // and saturation) stays.
    const vec3 luma = vec3(0.2126, 0.7152, 0.0722);
    float l = dot(v, luma);
    float e = l + scale * (peak - 1.0) * pow(l, 8.0);
    return l > 0.0 ? v * (e / l) : v;
}

// hdr::FloatHighlight: the float picture's light above what the 8-bit one
// kept (its values above 1.0), rolled off into the headroom left above SDR
// white: never past the peak, the ratio between channels kept.
vec3 floatHighlight(vec3 f, float peak)
{
    const vec3 luma = vec3(0.2126, 0.7152, 0.0722);
    f = max(f, vec3(0.0));
    vec3 over = max(srgbToLinear(f) - srgbToLinear(min(f, vec3(1.0))), vec3(0.0));
    float l = dot(over, luma), room = max(peak - 1.0, 0.0);
    return l > 0.0 ? over * (room / (l + room)) : vec3(0.0);
}

vec3 rec709ToRec2020(vec3 c)
{
    return vec3(
        0.6274040 * c.r + 0.3292820 * c.g + 0.0433136 * c.b,
        0.0690970 * c.r + 0.9195400 * c.g + 0.0113612 * c.b,
        0.0163916 * c.r + 0.0880132 * c.g + 0.8955950 * c.b);
}

vec3 nitsToPq(vec3 nits)
{
    const float m1 = 2610.0 / 16384.0;
    const float m2 = 2523.0 / 4096.0 * 128.0;
    const float c1 = 3424.0 / 4096.0;
    const float c2 = 2413.0 / 128.0;
    const float c3 = 2392.0 / 128.0;
    vec3 y = pow(clamp(nits, 0.0, 10000.0) / 10000.0, vec3(m1));
    return pow((c1 + c2 * y) / (1.0 + c3 * y), vec3(m2));
}

void main()
{
    float peak = framePeak(p.peak, st.smoothed);
    // hdr::LocalScale holds back both kinds of added light: Carbon's float
    // highlights as well as the expansion.
    float local = localScale(uv, peak);
    vec3 scene = srgbToLinear(texture(sceneTex, uv).rgb);
    if (p.floatScene != 0u)
    {
        vec2 at = (uv - p.picture.xy) * p.picture.zw;
        if (all(greaterThanEqual(at, vec2(0.0))) && all(lessThanEqual(at, vec2(1.0))))
            scene += local * floatHighlight(textureLod(floatTex, at, 0.0).rgb, peak);
    }
    else
        scene = expand(scene, peak, local);
    vec4 ui = texture(uiTex, uv);
    // hdr::BlendUi: ImGui blends into a transparent target with SRC_ALPHA,
    // so the stored RGB is premultiplied, sRGB-encoded. It goes over the
    // scene as in SDR (where ImGui draws on the UNORM swapchain): blended in
    // sRGB-encoded values, not linear light, which let a dark translucent
    // panel show the game far brighter in HDR. The scene up to SDR white is
    // encoded, the UI blended over it, decoded; the light above SDR white is
    // removed where the UI covers the pixel (hdr::UiHighlightShare, gone
    // from coverage 1/16 = hdr::kUiSdrCoverage up, smoothstep below it for
    // anti-aliased fringes): the overlay stays at standard brightness, so
    // the scene under it is SDR, and the UI's own white stays SDR white.
    // With no UI (a = 0) the highlights keep their full strength.
    vec3 sdr = min(scene, vec3(1.0));
    vec3 uiOver = clamp(linearToSrgb(sdr) * (1.0 - ui.a) + ui.rgb, 0.0, 1.0);
    vec3 outLinear = srgbToLinear(uiOver) + (scene - sdr) * (1.0 - smoothstep(0.0, 0.0625, ui.a));
    if (p.pq != 0u)
        outLinear = nitsToPq(rec709ToRec2020(outLinear) * p.sdrWhiteNits);
    color = vec4(outLinear, 1.0);
}
)";

        // A coarse average of the SDR scene's linear-light luma, for the
        // frame-average limiter: one workgroup, a thread per 32x18 cell
        // sampling a 16x16 grid across it, the cells summed in shared memory,
        // then hdr::SmoothAverage into the state the composite reads next.
        // Each cell also keeps its mean luma^8 (the shape of the light Expand
        // adds) averaged over the 3x3 cells around it, for the local limit
        // (hdr::LocalScale): this frame's, not smoothed.
        const char* kHdrAverageCs = R"(#version 460
layout(local_size_x = 32, local_size_y = 18) in;
layout(set = 0, binding = 0) uniform sampler2D sceneTex;  // B8G8R8A8_UNORM, sRGB-encoded
layout(std430, set = 0, binding = 1) buffer State { float smoothed; float average; float localV8[576]; } st;

shared float cells[576];
shared float cellsV8[576];

vec3 srgbToLinear(vec3 c)
{
    vec3 lo = c / 12.92;
    vec3 hi = pow((c + 0.055) / 1.055, vec3(2.4));
    return mix(hi, lo, lessThanEqual(c, vec3(0.04045)));
}

void main()
{
    ivec2 size = textureSize(sceneTex, 0);
    ivec2 cell = ivec2(gl_LocalInvocationID.xy);
    vec2 grid = vec2(32.0, 18.0);
    float sum = 0.0, sumV8 = 0.0;
    for (int y = 0; y < 16; ++y)
        for (int x = 0; x < 16; ++x)
        {
            vec2 uv = (vec2(cell) + (vec2(x, y) + 0.5) / 16.0) / grid;
            ivec2 p = clamp(ivec2(uv * vec2(size)), ivec2(0), size - 1);
            vec3 linear = srgbToLinear(texelFetch(sceneTex, p, 0).rgb);
            float l = clamp(dot(linear, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
            sum += l;
            sumV8 += pow(l, 8.0);
        }
    cells[gl_LocalInvocationIndex] = sum / 256.0;
    cellsV8[gl_LocalInvocationIndex] = sumV8 / 256.0;
    barrier();
    float near = 0.0, count = 0.0;
    for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx)
        {
            ivec2 n = cell + ivec2(dx, dy);
            if (all(greaterThanEqual(n, ivec2(0))) && all(lessThan(n, ivec2(32, 18))))
            {
                near += cellsV8[n.y * 32 + n.x];
                count += 1.0;
            }
        }
    st.localV8[gl_LocalInvocationIndex] = near / count;
    if (gl_LocalInvocationIndex == 0u)
    {
        float total = 0.0;
        for (uint i = 0u; i < 576u; ++i)
            total += cells[i];
        float average = clamp(total / 576.0, 0.0, 1.0);
        // hdr::SmoothAverage: up at once, down by 0.15 of the gap a frame.
        float smoothed = st.smoothed;
        st.smoothed = average > smoothed ? average : smoothed + (average - smoothed) * 0.15;
        st.average = average;
    }
}
)";

        // The tone variant of a scale shader's source ("" if it hasn't
        // exactly one main to rename).
        std::string ToneVariant(const char* scaleGlsl)
        {
            std::string glsl = scaleGlsl;
            const std::string_view kMain = "void main()";
            size_t at = glsl.find(kMain);
            if (at == std::string::npos || glsl.find(kMain, at + 1) != std::string::npos)
                return {};
            glsl.replace(at, kMain.size(), "void scaleMain()");
            return glsl + kToneGlsl;
        }

        struct ToneState
        {
            bool tried = false, ready = false;
            VkDescriptorSetLayout set = VK_NULL_HANDLE;
            VkPipelineLayout layout = VK_NULL_HANDLE;
            VkShaderModule fs = VK_NULL_HANDLE;
            VkPipeline pipeline = VK_NULL_HANDLE;
            VkFormat format = VK_FORMAT_UNDEFINED;  // the swapchain format the pipeline was made for
            // The table: 256 x 1 RGBA16F, written from a host-visible buffer.
            VkImage image = VK_NULL_HANDLE;
            VkDeviceMemory memory = VK_NULL_HANDLE;
            VkImageView view = VK_NULL_HANDLE;
            VkBuffer staging = VK_NULL_HANDLE;
            VkDeviceMemory stagingMemory = VK_NULL_HANDLE;
            void* stagingMapped = nullptr;
            // What the table holds.
            bool filled = false;
            int32_t brightness = 0;
            bool ramp = false;
            bool coolerColors = false;
            uint64_t rampGeneration = 0;
        } s_tone;

        struct PostState
        {
            bool tried = false, ready = false;
            VkSampler sampler = VK_NULL_HANDLE;
            VkDescriptorSetLayout aaSet = VK_NULL_HANDLE, scaleSet = VK_NULL_HANDLE;
            VkPipelineLayout aaLayout = VK_NULL_HANDLE, scaleLayout = VK_NULL_HANDLE;
            VkPipeline aa = VK_NULL_HANDLE, scale = VK_NULL_HANDLE;
            VkFormat scaleFormat = VK_FORMAT_UNDEFINED;
            VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
            PFN_vkCmdPushDescriptorSetKHR pushDescriptorSet = nullptr;
            // The anti-aliased frame, at the game's resolution.
            VkImage aaImage = VK_NULL_HANDLE;
            VkDeviceMemory aaMemory = VK_NULL_HANDLE;
            VkImageView aaView = VK_NULL_HANDLE;
            uint32_t aaWidth = 0, aaHeight = 0;
        } s_post;
        // This picture's anti-aliasing runs in the scale pass (bicubic 2 there: see aaAt in kScaleFs).
        bool s_aaFusedNow = false;
        // NFSC_FRAMEGEN_AA_ONCE (nfsc-fps): the game's picture anti-aliased once, into this image, before the frame
        // generator takes it: its history and made pictures are then anti-aliased already and are drawn without it.
        struct AaOnceImage
        {
            VkImage image = VK_NULL_HANDLE;
            VkDeviceMemory memory = VK_NULL_HANDLE;
            VkImageView view = VK_NULL_HANDLE;
            uint32_t width = 0, height = 0;
        } s_aaOnce;
        bool s_fgHistoryAa = false;  // the frame generator's pictures are anti-aliased (drawn without it)

        // HDR Output's offscreen targets: the game's picture (SDR, 8-bit,
        // sRGB-encoded) and the UI over it, composited into the HDR
        // extended-linear swapchain (video/hdr_output.h).
        struct HdrTargets
        {
            VkImage scene = VK_NULL_HANDLE, ui = VK_NULL_HANDLE;
            VkDeviceMemory sceneMemory = VK_NULL_HANDLE, uiMemory = VK_NULL_HANDLE;
            VkImageView sceneView = VK_NULL_HANDLE, uiView = VK_NULL_HANDLE;
            uint32_t width = 0, height = 0;
        } s_hdrTargets;

        struct HdrComposite
        {
            VkSampler sampler = VK_NULL_HANDLE;
            VkSampler linear = VK_NULL_HANDLE;  // the float picture's (at the game's resolution)
            VkDescriptorSetLayout set = VK_NULL_HANDLE;
            VkPipelineLayout layout = VK_NULL_HANDLE;
            VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
            VkPipeline pipeline = VK_NULL_HANDLE;
            VkFormat format = VK_FORMAT_UNDEFINED;  // the swapchain format the pipeline was made for
            PFN_vkCmdPushDescriptorSetKHR push = nullptr;
            // The frame-average limiter's state, { smoothed, average, localV8[576] }: written
            // by kHdrAverageCs earlier in the same frame, read by the
            // composite, kept from frame to frame for the slow release.
            // Host-visible only for NFSMW_HDR_AVG_LOG.
            VkBuffer state = VK_NULL_HANDLE;
            VkDeviceMemory stateMemory = VK_NULL_HANDLE;
            const float* stateMapped = nullptr;
        } s_hdrComposite;

        constexpr size_t kHdrStateFloats = 2 + 32 * 18;

        struct HdrPush
        {
            float peak;         // before the limiter: EDR: headroom or HDR Strength; PQ: HDR Strength (200..400 nits / 100)
            float sdrWhiteNits; // EDR: 1.0; PQ: 100.0
            uint32_t pq;        // 0: linear EDR; 1: PQ encode
            uint32_t floatScene;  // 1: s_frameFloat's highlights instead of the expansion
            float picture[4];   // s_framePicture
            float localBudget;  // hdr::LocalScale's budget (kLocalBudget, NFSMW_HDR_LOCAL_BUDGET; 0: off)
        };
        static_assert(sizeof(HdrPush) == 36);


        // The scene's average SDR luma, measured on the GPU just before the
        // composite that uses it (the same frame: a one- or two-frame white
        // flash is dimmed itself, not the frames after it), so a full-white
        // frame lowers the peak rather than becoming a full-screen flash.
        struct HdrAverage
        {
            VkDescriptorSetLayout set = VK_NULL_HANDLE;
            VkPipelineLayout layout = VK_NULL_HANDLE;
            VkShaderModule module = VK_NULL_HANDLE;
            VkPipeline pipeline = VK_NULL_HANDLE;
            float smoothed = 0.0f;  // the host's latest look at the state (log and status only)
            bool ready = false;
        } s_hdrAverage;

        void DestroyHdrAverage()
        {
            if (s_hdrAverage.pipeline)
                vkDestroyPipeline(s_device, s_hdrAverage.pipeline, nullptr);
            if (s_hdrAverage.module)
                vkDestroyShaderModule(s_device, s_hdrAverage.module, nullptr);
            if (s_hdrAverage.layout)
                vkDestroyPipelineLayout(s_device, s_hdrAverage.layout, nullptr);
            if (s_hdrAverage.set)
                vkDestroyDescriptorSetLayout(s_device, s_hdrAverage.set, nullptr);
            s_hdrAverage = {};
        }

        void DestroyHdrTargets()
        {
            DestroyHdrAverage();
            if (s_hdrTargets.sceneView)
                rpfb::DestroyImageView(s_device, s_hdrTargets.sceneView, nullptr);
            if (s_hdrTargets.uiView)
                rpfb::DestroyImageView(s_device, s_hdrTargets.uiView, nullptr);
            if (s_hdrTargets.scene)
                rpfb::DestroyImage(s_device, s_hdrTargets.scene, nullptr);
            if (s_hdrTargets.ui)
                rpfb::DestroyImage(s_device, s_hdrTargets.ui, nullptr);
            if (s_hdrTargets.sceneMemory)
                vkFreeMemory(s_device, s_hdrTargets.sceneMemory, nullptr);
            if (s_hdrTargets.uiMemory)
                vkFreeMemory(s_device, s_hdrTargets.uiMemory, nullptr);
            s_hdrTargets = {};
        }
        // Read every frame: the settings menu changes them live.
        bool AaEnabled() { return settings::GetBool(settings::Id::AntiAliasing); }
        bool Bicubic() { return settings::GetInt(settings::Id::Scaling) == int32_t(settings::ScalingMode::Bicubic); }
        float Sharpen() { return std::clamp(settings::GetFloat(settings::Id::Sharpening), 0.0f, 1.0f); }

        VkShaderModule PostModule(const char* glsl, int stage)
        {
            std::string log;
            std::vector<uint32_t> spirv = gpu::renderer::CompileShader(glsl, stage, log);
            if (spirv.empty())
            {
                fprintf(stderr, "[video] post-processing shader failed to compile:\n%s\n", log.c_str());
                return VK_NULL_HANDLE;
            }
            VkShaderModuleCreateInfo smci{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
            smci.codeSize = spirv.size() * 4;
            smci.pCode = spirv.data();
            VkShaderModule module = VK_NULL_HANDLE;
            vkCreateShaderModule(s_device, &smci, nullptr, &module);
            return module;
        }

        // The offscreen scene and UI images, at the swapchain's size. Called
        // before vkCreateSwapchainKHR (the caller is idle).
        bool EnsureHdrTargets()
        {
            if (!s_swapHdr)
                return true;
            if (s_hdrTargets.scene && s_hdrTargets.width == s_swapExtent.width && s_hdrTargets.height == s_swapExtent.height)
                return true;
            DestroyHdrTargets();
            auto create = [&](VkImage& image, VkDeviceMemory& memory, VkImageView& view, VkImageUsageFlags usage) {
                VkImageCreateInfo ii{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
                ii.imageType = VK_IMAGE_TYPE_2D;
                ii.format = kSdrFormat;
                ii.extent = { s_swapExtent.width, s_swapExtent.height, 1 };
                ii.mipLevels = 1;
                ii.arrayLayers = 1;
                ii.samples = VK_SAMPLE_COUNT_1_BIT;
                ii.tiling = VK_IMAGE_TILING_OPTIMAL;
                ii.usage = usage;
                if (!Check(rpfb::CreateImage(s_device, &ii, nullptr, &image), "HDR target image"))
                    return false;
                VkMemoryRequirements req;
                vkGetImageMemoryRequirements(s_device, image, &req);
                VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
                ai.allocationSize = req.size;
                ai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
                if (ai.memoryTypeIndex == UINT32_MAX || !Check(vkAllocateMemory(s_device, &ai, nullptr, &memory), "HDR target memory"))
                    return false;
                vkBindImageMemory(s_device, image, memory, 0);
                VkImageViewCreateInfo vci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
                vci.image = image;
                vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
                vci.format = kSdrFormat;
                vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
                return Check(rpfb::CreateImageView(s_device, &vci, nullptr, &view), "HDR target view");
            };
            if (!create(s_hdrTargets.scene, s_hdrTargets.sceneMemory, s_hdrTargets.sceneView,
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                        VK_IMAGE_USAGE_TRANSFER_DST_BIT) ||
                !create(s_hdrTargets.ui, s_hdrTargets.uiMemory, s_hdrTargets.uiView,
                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT))
            {
                DestroyHdrTargets();
                return false;
            }
            s_hdrTargets.width = s_swapExtent.width;
            s_hdrTargets.height = s_swapExtent.height;
            return true;
        }

        void RecordHdrAverage(VkCommandBuffer cmd);

        // The SDR scene and UI decoded, expanded and composited into the HDR
        // extended-linear swapchain (kHdrCompositeFs). Leaves the swapchain
        // in COLOR_ATTACHMENT_OPTIMAL for the frame's capture/present steps.
        void RecordHdrComposite(VkCommandBuffer cmd, VkImage swapchainImage, VkImageView swapchainView)
        {
            Barrier(cmd, s_hdrTargets.scene, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            Barrier(cmd, s_hdrTargets.ui, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            Barrier(cmd, swapchainImage, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
            RecordHdrAverage(cmd);
            VkRenderingAttachmentInfoKHR color{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR };
            color.imageView = swapchainView;
            color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
            color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            color.clearValue.color = { { 0.0f, 0.0f, 0.0f, 1.0f } };
            VkRenderingInfoKHR ri{ VK_STRUCTURE_TYPE_RENDERING_INFO_KHR };
            ri.renderArea = { { 0, 0 }, s_swapExtent };
            ri.layerCount = 1;
            ri.colorAttachmentCount = 1;
            ri.pColorAttachments = &color;
            s_context.cmdBeginRendering(cmd, &ri);
            VkViewport viewport{ 0.0f, 0.0f, float(s_swapExtent.width), float(s_swapExtent.height), 0.0f, 1.0f };
            VkRect2D scissor{ { 0, 0 }, s_swapExtent };
            vkCmdSetViewport(cmd, 0, 1, &viewport);
            vkCmdSetScissor(cmd, 0, 1, &scissor);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_hdrComposite.pipeline);
            VkDescriptorImageInfo scene{ s_hdrComposite.sampler, s_hdrTargets.sceneView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
            VkDescriptorImageInfo ui{ s_hdrComposite.sampler, s_hdrTargets.uiView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
            VkDescriptorBufferInfo state{ s_hdrComposite.state, 0, VK_WHOLE_SIZE };
            const bool floatScene = s_frameFloat.view != VK_NULL_HANDLE;
            VkDescriptorImageInfo floatPicture = floatScene ? VkDescriptorImageInfo{ s_hdrComposite.linear, s_frameFloat.view, VK_IMAGE_LAYOUT_GENERAL }
                                                            : scene;  // (unread)
            VkWriteDescriptorSet writes[4] = {
                { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &scene, nullptr, nullptr },
                { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ui, nullptr, nullptr },
                { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 2, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &state, nullptr },
                { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 3, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &floatPicture, nullptr, nullptr },
            };
            s_hdrComposite.push(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, s_hdrComposite.layout, 0, 4, writes);
            static const float localBudget = [] {
                const char* v = std::getenv("NFSMW_HDR_LOCAL_BUDGET");
                return v ? std::max(0.0f, float(std::atof(v))) : hdr::kLocalBudget;
            }();
            const HdrPush pc{ s_hdrPeakBase, s_swapPq ? s_hdrPaperWhite : 1.0f, s_swapPq ? 1u : 0u, floatScene ? 1u : 0u,
                { s_framePicture[0], s_framePicture[1], s_framePicture[2], s_framePicture[3] }, localBudget };
            vkCmdPushConstants(cmd, s_hdrComposite.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
            vkCmdDraw(cmd, 3, 1, 0, 0);
            s_context.cmdEndRendering(cmd);
        }

        // The composite pipeline for the current HDR swapchain format.
        bool EnsureHdrPipeline()
        {
            if (!s_swapHdr)
                return true;
            if (s_hdrComposite.pipeline && s_hdrComposite.format == s_swapFormat)
                return EnsureHdrAverage();
            if (s_hdrComposite.pipeline)
            {
                vkDestroyPipeline(s_device, s_hdrComposite.pipeline, nullptr);
                s_hdrComposite.pipeline = VK_NULL_HANDLE;
            }
            if (!s_hdrComposite.push)
            {
                s_hdrComposite.push = pushfb::Push();
                if (!s_hdrComposite.push)
                    return false;
            }
            if (!s_hdrComposite.sampler)
            {
                VkSamplerCreateInfo sci{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
                sci.magFilter = sci.minFilter = VK_FILTER_NEAREST;
                sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
                if (!Check(vkCreateSampler(s_device, &sci, nullptr, &s_hdrComposite.sampler), "HDR sampler"))
                    return false;
                sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
                if (!Check(vkCreateSampler(s_device, &sci, nullptr, &s_hdrComposite.linear), "HDR float sampler"))
                    return false;
            }
            if (!s_hdrComposite.set)
            {
                VkDescriptorSetLayoutBinding bindings[4] = {
                    { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
                    { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
                    { 2, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
                    { 3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
                };
                VkDescriptorSetLayoutCreateInfo dslci{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
                dslci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
                dslci.bindingCount = 4;
                dslci.pBindings = bindings;
                if (!Check(pushfb::CreateDescriptorSetLayout(s_device, &dslci, nullptr, &s_hdrComposite.set), "HDR set layout"))
                    return false;
            }
            if (!s_hdrComposite.state)
            {
                // { smoothed, average, localV8[576] }, zero: no limiting until a frame is measured.
                VkBufferCreateInfo bci{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
                bci.size = kHdrStateFloats * sizeof(float);
                bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
                bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
                if (!Check(vkCreateBuffer(s_device, &bci, nullptr, &s_hdrComposite.state), "HDR state buffer"))
                    return false;
                VkMemoryRequirements req;
                vkGetBufferMemoryRequirements(s_device, s_hdrComposite.state, &req);
                VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
                ai.allocationSize = req.size;
                ai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                void* mapped = nullptr;
                if (ai.memoryTypeIndex == UINT32_MAX ||
                    !Check(vkAllocateMemory(s_device, &ai, nullptr, &s_hdrComposite.stateMemory), "HDR state memory") ||
                    !Check(vkBindBufferMemory(s_device, s_hdrComposite.state, s_hdrComposite.stateMemory, 0), "HDR state bind") ||
                    !Check(vkMapMemory(s_device, s_hdrComposite.stateMemory, 0, VK_WHOLE_SIZE, 0, &mapped), "HDR state map"))
                {
                    if (s_hdrComposite.stateMemory)
                        vkFreeMemory(s_device, s_hdrComposite.stateMemory, nullptr);
                    vkDestroyBuffer(s_device, s_hdrComposite.state, nullptr);
                    s_hdrComposite.state = VK_NULL_HANDLE;
                    s_hdrComposite.stateMemory = VK_NULL_HANDLE;
                    return false;
                }
                std::memset(mapped, 0, kHdrStateFloats * sizeof(float));
                s_hdrComposite.stateMapped = static_cast<const float*>(mapped);
            }
            if (!s_hdrComposite.layout)
            {
                VkPushConstantRange range{ VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(HdrPush) };
                VkPipelineLayoutCreateInfo plci{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
                plci.setLayoutCount = 1;
                plci.pSetLayouts = &s_hdrComposite.set;
                plci.pushConstantRangeCount = 1;
                plci.pPushConstantRanges = &range;
                if (!Check(pushfb::CreatePipelineLayout(s_device, &plci, nullptr, &s_hdrComposite.layout), "HDR pipeline layout"))
                    return false;
            }
            if (!s_hdrComposite.vs)
                s_hdrComposite.vs = PostModule(kFullscreenVs, 0);
            if (!s_hdrComposite.fs)
                s_hdrComposite.fs = PostModule(kHdrCompositeFs, 1);
            if (!s_hdrComposite.vs || !s_hdrComposite.fs)
            {
                fprintf(stderr, "[video] HDR: the composite shader/pipeline couldn't be made\n");
                return false;
            }
            VkPipelineShaderStageCreateInfo stages[2] = {
                { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, s_hdrComposite.vs, "main", nullptr },
                { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, s_hdrComposite.fs, "main", nullptr },
            };
            VkPipelineVertexInputStateCreateInfo vi{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
            VkPipelineInputAssemblyStateCreateInfo ia{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo vp{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
            vp.viewportCount = 1;
            vp.scissorCount = 1;
            VkPipelineRasterizationStateCreateInfo rs{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
            rs.polygonMode = VK_POLYGON_MODE_FILL;
            rs.cullMode = VK_CULL_MODE_NONE;
            rs.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo ms{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineColorBlendAttachmentState att{};
            att.colorWriteMask = 0xF;
            VkPipelineColorBlendStateCreateInfo cb{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
            cb.attachmentCount = 1;
            cb.pAttachments = &att;
            VkDynamicState dyn[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
            VkPipelineDynamicStateCreateInfo ds{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
            ds.dynamicStateCount = 2;
            ds.pDynamicStates = dyn;
            VkPipelineRenderingCreateInfoKHR rci{ VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR };
            rci.colorAttachmentCount = 1;
            rci.pColorAttachmentFormats = &s_swapFormat;
            VkGraphicsPipelineCreateInfo gpci{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
            gpci.pNext = &rci;
            gpci.stageCount = 2;
            gpci.pStages = stages;
            gpci.pVertexInputState = &vi;
            gpci.pInputAssemblyState = &ia;
            gpci.pViewportState = &vp;
            gpci.pRasterizationState = &rs;
            gpci.pMultisampleState = &ms;
            gpci.pColorBlendState = &cb;
            gpci.pDynamicState = &ds;
            gpci.layout = s_hdrComposite.layout;
            if (rpfb::CreateGraphicsPipelines(s_device, VK_NULL_HANDLE, 1, &gpci, nullptr, &s_hdrComposite.pipeline) != VK_SUCCESS)
            {
                s_hdrComposite.pipeline = VK_NULL_HANDLE;
                fprintf(stderr, "[video] HDR: the composite shader/pipeline couldn't be made\n");
                return false;
            }
            s_hdrComposite.format = s_swapFormat;
            if (!EnsureHdrAverage())
                fprintf(stderr, "[video] HDR: the frame-average limiter couldn't be made; highlights stay at HDR Strength\n");
            return true;
        }

        // The 32x18-cell average of the scene, into the composite's state
        // buffer. Failure only turns the frame-average limiter off.
        bool EnsureHdrAverage()
        {
            if (!s_swapHdr)
                return true;
            if (s_hdrAverage.ready)
                return true;
            if (!s_hdrComposite.push)
                return false;
            DestroyHdrAverage();
            if (!s_hdrComposite.state)
                return false;
            VkDescriptorSetLayoutBinding bindings[2] = {
                { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
                { 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            };
            VkDescriptorSetLayoutCreateInfo dslci{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
            dslci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
            dslci.bindingCount = 2;
            dslci.pBindings = bindings;
            if (!Check(pushfb::CreateDescriptorSetLayout(s_device, &dslci, nullptr, &s_hdrAverage.set), "HDR average set layout"))
            {
                DestroyHdrAverage();
                return false;
            }
            VkPipelineLayoutCreateInfo plci{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
            plci.setLayoutCount = 1;
            plci.pSetLayouts = &s_hdrAverage.set;
            if (!Check(pushfb::CreatePipelineLayout(s_device, &plci, nullptr, &s_hdrAverage.layout), "HDR average pipeline layout"))
            {
                DestroyHdrAverage();
                return false;
            }
            s_hdrAverage.module = PostModule(kHdrAverageCs, 2);
            if (!s_hdrAverage.module)
            {
                DestroyHdrAverage();
                return false;
            }
            VkComputePipelineCreateInfo cpci{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
            cpci.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT,
                s_hdrAverage.module, "main", nullptr };
            cpci.layout = s_hdrAverage.layout;
            if (!Check(vkCreateComputePipelines(s_device, VK_NULL_HANDLE, 1, &cpci, nullptr, &s_hdrAverage.pipeline),
                    "HDR average pipeline"))
            {
                DestroyHdrAverage();
                return false;
            }
            s_hdrAverage.ready = true;
            fprintf(stderr, "[video] HDR: frame-average limiter ready\n");
            return true;
        }

        // Inside the composite, once the scene is SHADER_READ_ONLY_OPTIMAL and
        // before it's drawn: the average lands in the state buffer the
        // composite reads in this same command buffer, so nothing waits for
        // the host and nothing lags a frame.
        void RecordHdrAverage(VkCommandBuffer cmd)
        {
            if (!s_swapHdr || !s_hdrAverage.ready)
                return;
            // The previous frame's composite read the state, and its average
            // wrote it (earlier in submission order).
            VkMemoryBarrier before{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
            before.srcAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            before.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &before, 0, nullptr, 0, nullptr);
            VkDescriptorImageInfo scene{ s_hdrComposite.sampler, s_hdrTargets.sceneView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
            VkDescriptorBufferInfo state{ s_hdrComposite.state, 0, VK_WHOLE_SIZE };
            VkWriteDescriptorSet writes[2] = {
                { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 0, 0, 1,
                    VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &scene, nullptr, nullptr },
                { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 1, 0, 1,
                    VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &state, nullptr },
            };
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s_hdrAverage.pipeline);
            s_hdrComposite.push(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s_hdrAverage.layout, 0, 2, writes);
            vkCmdDispatch(cmd, 1, 1, 1);
            VkMemoryBarrier after{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
            after.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
            after.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &after, 0, nullptr, 0, nullptr);
        }

        // The GPU keeps the limiter's state (kHdrAverageCs, hdr::SmoothAverage);
        // the host only looks at it, for the status line's peak and
        // NFSMW_HDR_AVG_LOG. The other frame in flight may be writing it: a
        // look, never an input.
        void ReadHdrAverage()
        {
            if (!s_swapHdr || !s_hdrAverage.ready || !s_hdrComposite.stateMapped)
                return;
            s_hdrAverage.smoothed = std::clamp(s_hdrComposite.stateMapped[0], 0.0f, 1.0f);
            static const bool logAverage = [] { const char* v = std::getenv("NFSMW_HDR_AVG_LOG"); return v && v[0] == '1'; }();
            static uint64_t logged = 0;
            if (logAverage && (logged++ % 30) == 0)
                fprintf(stderr, "[video] HDR average %.3f, peak %.2f of %.2f\n", s_hdrAverage.smoothed, s_hdrPeak,
                    s_hdrPeakBase);
        }

        // A scale pipeline (the plain one or the tone variant) for the
        // swapchain's format; VK_NULL_HANDLE if it can't be made.
        VkPipeline MakeScalePipeline(VkShaderModule fs, VkPipelineLayout layout)
        {
            VkPipelineShaderStageCreateInfo stages[2] = {
                { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, s_post.vs, "main", nullptr },
                { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fs, "main", nullptr },
            };
            VkPipelineVertexInputStateCreateInfo vi{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
            VkPipelineInputAssemblyStateCreateInfo ia{ VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo vp{ VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
            vp.viewportCount = 1;
            vp.scissorCount = 1;
            VkPipelineRasterizationStateCreateInfo rs{ VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
            rs.polygonMode = VK_POLYGON_MODE_FILL;
            rs.cullMode = VK_CULL_MODE_NONE;
            rs.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo ms{ VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineColorBlendAttachmentState att{};
            att.colorWriteMask = 0xF;
            VkPipelineColorBlendStateCreateInfo cb{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
            cb.attachmentCount = 1;
            cb.pAttachments = &att;
            VkDynamicState dyn[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
            VkPipelineDynamicStateCreateInfo ds{ VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
            ds.dynamicStateCount = 2;
            ds.pDynamicStates = dyn;
            VkPipelineRenderingCreateInfoKHR rci{ VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR };
            rci.colorAttachmentCount = 1;
            const VkFormat targetFormat = TargetFormat();
            rci.pColorAttachmentFormats = &targetFormat;
            VkGraphicsPipelineCreateInfo gpci{ VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
            gpci.pNext = &rci;
            gpci.stageCount = 2;
            gpci.pStages = stages;
            gpci.pVertexInputState = &vi;
            gpci.pInputAssemblyState = &ia;
            gpci.pViewportState = &vp;
            gpci.pRasterizationState = &rs;
            gpci.pMultisampleState = &ms;
            gpci.pColorBlendState = &cb;
            gpci.pDynamicState = &ds;
            gpci.layout = layout;
            VkPipeline pipeline = VK_NULL_HANDLE;
            if (rpfb::CreateGraphicsPipelines(s_device, VK_NULL_HANDLE, 1, &gpci, nullptr, &pipeline) != VK_SUCCESS)
                return VK_NULL_HANDLE;
            return pipeline;
        }

        // The scale pipeline for the picture's target format (made again if it changes).
        bool EnsureScalePipeline()
        {
            if (s_post.scale && s_post.scaleFormat == TargetFormat())
                return true;
            if (s_post.scale)
                vkDestroyPipeline(s_device, s_post.scale, nullptr);
            s_post.scale = MakeScalePipeline(s_post.fs, s_post.scaleLayout);
            if (!s_post.scale)
                return false;
            s_post.scaleFormat = TargetFormat();
            return true;
        }

        bool EnsurePostProcessing()
        {
            if (s_post.tried)
                return s_post.ready && EnsureScalePipeline();
            s_post.tried = true;
            s_post.pushDescriptorSet = pushfb::Push();
            if (!s_post.pushDescriptorSet || !s_context.cmdBeginRendering)
                return false;
            VkSamplerCreateInfo sci{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
            sci.magFilter = VK_FILTER_LINEAR;
            sci.minFilter = VK_FILTER_LINEAR;
            sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            vkCreateSampler(s_device, &sci, nullptr, &s_post.sampler);

            VkDescriptorSetLayoutBinding aaBindings[2] = {
                { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
                { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            };
            VkDescriptorSetLayoutBinding scaleBinding = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
            VkDescriptorSetLayoutCreateInfo dslci{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
            dslci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
            dslci.bindingCount = 2;
            dslci.pBindings = aaBindings;
            pushfb::CreateDescriptorSetLayout(s_device, &dslci, nullptr, &s_post.aaSet);
            dslci.bindingCount = 1;
            dslci.pBindings = &scaleBinding;
            pushfb::CreateDescriptorSetLayout(s_device, &dslci, nullptr, &s_post.scaleSet);
            VkPushConstantRange aaRange{ VK_SHADER_STAGE_COMPUTE_BIT, 0, 32 }, scaleRange{ VK_SHADER_STAGE_FRAGMENT_BIT, 0, 36 };
            VkPipelineLayoutCreateInfo plci{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
            plci.setLayoutCount = 1;
            plci.pSetLayouts = &s_post.aaSet;
            plci.pushConstantRangeCount = 1;
            plci.pPushConstantRanges = &aaRange;
            pushfb::CreatePipelineLayout(s_device, &plci, nullptr, &s_post.aaLayout);
            plci.pSetLayouts = &s_post.scaleSet;
            plci.pPushConstantRanges = &scaleRange;
            pushfb::CreatePipelineLayout(s_device, &plci, nullptr, &s_post.scaleLayout);

            VkShaderModule cs = PostModule(kAaCs, 2);
            s_post.vs = PostModule(kFullscreenVs, 0);
            s_post.fs = PostModule(s_fastScale ? kScaleFastFs : kScaleFs, 1);
            if (!cs || !s_post.vs || !s_post.fs)
                return false;
            VkComputePipelineCreateInfo cpci{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
            cpci.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, cs, "main", nullptr };
            cpci.layout = s_post.aaLayout;
            if (vkCreateComputePipelines(s_device, VK_NULL_HANDLE, 1, &cpci, nullptr, &s_post.aa) != VK_SUCCESS)
                return false;
            if (!EnsureScalePipeline())
                return false;
            s_post.ready = true;
            const int32_t mode = settings::GetInt(settings::Id::Scaling);
            fprintf(stderr, "[video] post-processing: %s, %s scaling%s%s\n", AaEnabled() ? "anti-aliasing" : "no anti-aliasing",
                mode == int32_t(settings::ScalingMode::Fsr1) ? "FSR 1 (enlarging; else bicubic)" : Bicubic() ? "bicubic" : "linear",
                mode != int32_t(settings::ScalingMode::Linear) ? std::format(", sharpen {:.2f}", Sharpen()).c_str() : "",
                s_fastScale ? " (NFSMW_FAST_SCALE: 7 fetches)" : "");
            return true;
        }

        void EnsureAaImage(uint32_t width, uint32_t height)
        {
            if (s_post.aaImage && s_post.aaWidth == width && s_post.aaHeight == height)
                return;
            WaitIdle();
            if (s_post.aaImage)
            {
                rpfb::DestroyImageView(s_device, s_post.aaView, nullptr);
                rpfb::DestroyImage(s_device, s_post.aaImage, nullptr);
                vkFreeMemory(s_device, s_post.aaMemory, nullptr);
            }
            VkImageCreateInfo ii{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
            ii.imageType = VK_IMAGE_TYPE_2D;
            ii.format = VK_FORMAT_R8G8B8A8_UNORM;
            ii.extent = { width, height, 1 };
            ii.mipLevels = 1;
            ii.arrayLayers = 1;
            ii.samples = VK_SAMPLE_COUNT_1_BIT;
            ii.tiling = VK_IMAGE_TILING_OPTIMAL;
            ii.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            rpfb::CreateImage(s_device, &ii, nullptr, &s_post.aaImage);
            VkMemoryRequirements req;
            vkGetImageMemoryRequirements(s_device, s_post.aaImage, &req);
            VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            ai.allocationSize = req.size;
            ai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            vkAllocateMemory(s_device, &ai, nullptr, &s_post.aaMemory);
            vkBindImageMemory(s_device, s_post.aaImage, s_post.aaMemory, 0);
            VkImageViewCreateInfo vci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
            vci.image = s_post.aaImage;
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vci.format = VK_FORMAT_R8G8B8A8_UNORM;
            vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            rpfb::CreateImageView(s_device, &vci, nullptr, &s_post.aaView);
            s_post.aaWidth = width;
            s_post.aaHeight = height;
        }

        bool EnsureAaOnceImage(uint32_t width, uint32_t height)
        {
            if (s_aaOnce.image && s_aaOnce.width == width && s_aaOnce.height == height)
                return true;
            WaitIdle();
            if (s_aaOnce.image)
            {
                rpfb::DestroyImageView(s_device, s_aaOnce.view, nullptr);
                rpfb::DestroyImage(s_device, s_aaOnce.image, nullptr);
                vkFreeMemory(s_device, s_aaOnce.memory, nullptr);
                s_aaOnce = {};
            }
            VkImageCreateInfo ii{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
            ii.imageType = VK_IMAGE_TYPE_2D;
            ii.format = VK_FORMAT_R8G8B8A8_UNORM;
            ii.extent = { width, height, 1 };
            ii.mipLevels = 1;
            ii.arrayLayers = 1;
            ii.samples = VK_SAMPLE_COUNT_1_BIT;
            ii.tiling = VK_IMAGE_TILING_OPTIMAL;
            ii.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            if (rpfb::CreateImage(s_device, &ii, nullptr, &s_aaOnce.image) != VK_SUCCESS)
                return s_aaOnce = {}, false;
            VkMemoryRequirements req;
            vkGetImageMemoryRequirements(s_device, s_aaOnce.image, &req);
            VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            ai.allocationSize = req.size;
            ai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            if (vkAllocateMemory(s_device, &ai, nullptr, &s_aaOnce.memory) != VK_SUCCESS)
            {
                rpfb::DestroyImage(s_device, s_aaOnce.image, nullptr);
                return s_aaOnce = {}, false;
            }
            vkBindImageMemory(s_device, s_aaOnce.image, s_aaOnce.memory, 0);
            VkImageViewCreateInfo vci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
            vci.image = s_aaOnce.image;
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vci.format = VK_FORMAT_R8G8B8A8_UNORM;
            vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            rpfb::CreateImageView(s_device, &vci, nullptr, &s_aaOnce.view);
            s_aaOnce.width = width;
            s_aaOnce.height = height;
            return true;
        }

        // The tone pipeline's pieces, made the first time Brightness or the
        // 360's display gamma is in use (the gamma is on by default, so
        // usually on the first frame).
        bool EnsureTone()
        {
            if (s_tone.tried)
            {
                if (!s_tone.ready)
                    return false;
            }
            else
            {
                s_tone.tried = true;
                std::string glsl = ToneVariant(s_fastScale ? kScaleFastFs : kScaleFs);
                if (glsl.empty())
                {
                    fprintf(stderr, "[video] tone: the scale shader has no single main to wrap; Brightness is off\n");
                    return false;
                }
                VkDescriptorSetLayoutBinding bindings[2] = {
                    { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
                    { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
                };
                VkDescriptorSetLayoutCreateInfo dslci{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
                dslci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
                dslci.bindingCount = 2;
                dslci.pBindings = bindings;
                VkPushConstantRange range{ VK_SHADER_STAGE_FRAGMENT_BIT, 0, 36 };  // the scale shaders' P
                VkPipelineLayoutCreateInfo plci{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
                plci.setLayoutCount = 1;
                plci.pSetLayouts = &s_tone.set;
                plci.pushConstantRangeCount = 1;
                plci.pPushConstantRanges = &range;
                if (!Check(pushfb::CreateDescriptorSetLayout(s_device, &dslci, nullptr, &s_tone.set), "tone set layout") ||
                    !Check(pushfb::CreatePipelineLayout(s_device, &plci, nullptr, &s_tone.layout), "tone pipeline layout"))
                    return false;
                s_tone.fs = PostModule(glsl.c_str(), 1);
                if (!s_tone.fs)
                    return false;

                VkImageCreateInfo ii{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
                ii.imageType = VK_IMAGE_TYPE_2D;
                ii.format = VK_FORMAT_R16G16B16A16_SFLOAT;  // sampled with linear filtering on every Vulkan device
                ii.extent = { 256, 1, 1 };
                ii.mipLevels = 1;
                ii.arrayLayers = 1;
                ii.samples = VK_SAMPLE_COUNT_1_BIT;
                ii.tiling = VK_IMAGE_TILING_OPTIMAL;
                ii.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
                if (!Check(rpfb::CreateImage(s_device, &ii, nullptr, &s_tone.image), "tone table image"))
                    return false;
                VkMemoryRequirements req;
                vkGetImageMemoryRequirements(s_device, s_tone.image, &req);
                VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
                ai.allocationSize = req.size;
                ai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
                if (ai.memoryTypeIndex == UINT32_MAX || !Check(vkAllocateMemory(s_device, &ai, nullptr, &s_tone.memory), "tone table memory"))
                    return false;
                vkBindImageMemory(s_device, s_tone.image, s_tone.memory, 0);
                VkImageViewCreateInfo vci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
                vci.image = s_tone.image;
                vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
                vci.format = VK_FORMAT_R16G16B16A16_SFLOAT;
                vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
                if (!Check(rpfb::CreateImageView(s_device, &vci, nullptr, &s_tone.view), "tone table view"))
                    return false;

                VkBufferCreateInfo bci{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
                bci.size = 256 * 4 * sizeof(uint16_t);
                bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
                if (!Check(vkCreateBuffer(s_device, &bci, nullptr, &s_tone.staging), "tone staging buffer"))
                    return false;
                vkGetBufferMemoryRequirements(s_device, s_tone.staging, &req);
                ai.allocationSize = req.size;
                ai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                if (ai.memoryTypeIndex == UINT32_MAX || !Check(vkAllocateMemory(s_device, &ai, nullptr, &s_tone.stagingMemory), "tone staging memory"))
                    return false;
                vkBindBufferMemory(s_device, s_tone.staging, s_tone.stagingMemory, 0);
                if (!Check(vkMapMemory(s_device, s_tone.stagingMemory, 0, VK_WHOLE_SIZE, 0, &s_tone.stagingMapped), "tone staging map"))
                    return false;
                s_tone.ready = true;
            }
            if (s_tone.pipeline && s_tone.format == TargetFormat())
                return true;
            if (s_tone.pipeline)
                vkDestroyPipeline(s_device, s_tone.pipeline, nullptr);
            auto start = std::chrono::steady_clock::now();
            s_tone.pipeline = MakeScalePipeline(s_tone.fs, s_tone.layout);
            if (!s_tone.pipeline)
            {
                fprintf(stderr, "[video] tone: the pipeline couldn't be made; Brightness is off\n");
                s_tone.ready = false;
                return false;
            }
            s_tone.format = TargetFormat();
            fprintf(stderr, "[video] tone: pipeline made in %.0f ms\n",
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
            return true;
        }

        // Before the scale pass: whether this frame's picture goes through
        // the tone table (Settings > Display > Brightness, Xbox 360 Display
        // Gamma, Cooler Colors), with the table brought up to date in `cmd`
        // when its inputs changed. At Brightness 0 with the gamma and Cooler
        // Colors off it does nothing and returns false.
        bool PrepareTone(VkCommandBuffer cmd)
        {
            const int32_t brightness = std::clamp(settings::GetInt(settings::Id::Brightness), tone::kBrightnessMin, tone::kBrightnessMax);
            const bool useRamp = settings::GetBool(settings::Id::DisplayGamma);
#ifdef SB_GAME_CARBON
            const bool coolerColors = false;  // not offered in Carbon (settings.cpp)
#else
            const bool coolerColors = settings::GetBool(settings::Id::CoolerColors);
#endif
            if (tone::Neutral(brightness, useRamp, coolerColors) || !EnsureTone())
                return false;
            const uint64_t rampGeneration = useRamp ? display_gamma::Generation() : 0;
            if (s_tone.filled && s_tone.brightness == brightness && s_tone.ramp == useRamp && s_tone.coolerColors == coolerColors && s_tone.rampGeneration == rampGeneration)
                return true;
            display_gamma::Table ramp;
            const bool haveRamp = useRamp && display_gamma::Latest(ramp) != 0;
            const tone::Lut lut = tone::BuildLut(brightness, haveRamp ? &ramp : nullptr, coolerColors);
            const auto texels = tone::ToHalfTexels(lut);
            // The frames in flight may be reading the table: rare (a setting
            // or the game's own ramp changed), so wait for them.
            WaitIdle();
            memcpy(s_tone.stagingMapped, texels.data(), sizeof(texels));
            Barrier(cmd, s_tone.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkBufferImageCopy copy{};
            copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            copy.imageExtent = { 256, 1, 1 };
            vkCmdCopyBufferToImage(cmd, s_tone.staging, s_tone.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
            Barrier(cmd, s_tone.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            fprintf(stderr, "[video] tone: brightness %+d, Xbox 360 display gamma %s, cooler colors %s; 64->%.1f 128->%.1f 192->%.1f "
                "(8-bit levels, red; blue %.1f %.1f %.1f)\n",
                brightness, !useRamp ? "off" : haveRamp ? std::format("on (the game's ramp #{})", rampGeneration).c_str() : "on (no ramp from the game yet)",
                coolerColors ? "on" : "off",
                lut.entry[64][0] * 255.0, lut.entry[128][0] * 255.0, lut.entry[192][0] * 255.0, lut.entry[64][2] * 255.0,
                lut.entry[128][2] * 255.0, lut.entry[192][2] * 255.0);
            s_tone.filled = true;
            s_tone.brightness = brightness;
            s_tone.ramp = useRamp;
            s_tone.coolerColors = coolerColors;
            s_tone.rampGeneration = rampGeneration;
            return true;
        }

#ifdef __ANDROID__
        // ---------------------------------------------------------------
        // The Android port's look (runtime/port/port_look.h): colour, sharp
        // pixels and the PS1 mode, in the pass that draws the picture. Its own
        // variants of the scale shader and of RCAS: main renamed scaleMain,
        // the `uv` input renamed (the look moves the sample), the push
        // constants grown by look0..look3 (at 48 / 64), the tone table always
        // bound (the picture itself while the tone is off). Off, nothing here
        // runs and the passes draw as before.
        struct LookState
        {
            bool tried = false, ready = false, rcasTried = false;
            VkDescriptorSetLayout set = VK_NULL_HANDLE;
            VkPipelineLayout scaleLayout = VK_NULL_HANDLE, rcasLayout = VK_NULL_HANDLE;
            VkShaderModule scaleFs = VK_NULL_HANDLE, rcasFs = VK_NULL_HANDLE;
            VkPipeline scale = VK_NULL_HANDLE, rcas = VK_NULL_HANDLE;
            VkFormat scaleFormat = VK_FORMAT_UNDEFINED, rcasFormat = VK_FORMAT_UNDEFINED;
            bool active = false;  // this frame's picture takes the look
            port::look::Params params;
            uint64_t frames = 0;
        } s_look;
        std::atomic<bool> s_clearPortPicture{ false };  // ClearPortPicture: the preview's picture goes

        std::string LookVariant(const char* glsl, bool scale)
        {
            std::string g = glsl;
            const std::string_view kMain = "void main()", kUv = "layout(location = 0) in vec2 uv;", kP = "uint bandOn; } p;";
            const size_t m = g.find(kMain);
            if (m == std::string::npos || g.find(kMain, m + 1) != std::string::npos || g.find(kUv) == std::string::npos ||
                g.find(kP) == std::string::npos || g.find('\n') == std::string::npos)
                return {};
            g.replace(m, kMain.size(), "void scaleMain()");
            g.replace(g.find(kP), kP.size(), "uint bandOn; vec4 look0; vec4 look1; vec4 look2; vec4 look3; } p;");
            g.replace(g.find(kUv), kUv.size(), "layout(location = 0) in vec2 uvIn;\nvec2 uv;");
            if (scale)
                g.insert(g.find('\n') + 1, "#define LOOK_SCALE 1\n");
            return g + port::look::Glsl();
        }

        bool EnsureLook()
        {
            if (!s_look.tried)
            {
                s_look.tried = true;
                const std::string glsl = LookVariant(s_fastScale ? kScaleFastFs : kScaleFs, true);
                VkDescriptorSetLayoutBinding bindings[2] = {
                    { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
                    { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
                };
                VkDescriptorSetLayoutCreateInfo dslci{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
                dslci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
                dslci.bindingCount = 2;
                dslci.pBindings = bindings;
                if (glsl.empty() || !Check(pushfb::CreateDescriptorSetLayout(s_device, &dslci, nullptr, &s_look.set), "look set layout"))
                {
                    fprintf(stderr, "[video] look: the scale shader can't take it; colour, sharp pixels and PS1 are off\n");
                    return false;
                }
                VkPushConstantRange scaleRange{ VK_SHADER_STAGE_FRAGMENT_BIT, 0, 112 }, rcasRange{ VK_SHADER_STAGE_FRAGMENT_BIT, 0, 128 };
                VkPipelineLayoutCreateInfo plci{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
                plci.setLayoutCount = 1;
                plci.pSetLayouts = &s_look.set;
                plci.pushConstantRangeCount = 1;
                plci.pPushConstantRanges = &scaleRange;
                if (!Check(pushfb::CreatePipelineLayout(s_device, &plci, nullptr, &s_look.scaleLayout), "look pipeline layout"))
                    return false;
                plci.pPushConstantRanges = &rcasRange;
                if (!Check(pushfb::CreatePipelineLayout(s_device, &plci, nullptr, &s_look.rcasLayout), "look RCAS pipeline layout"))
                    return false;
                s_look.scaleFs = PostModule(glsl.c_str(), 1);
                if (!s_look.scaleFs)
                    return false;
                s_look.ready = true;
                fprintf(stderr, "[video] look: its scale shader is ready (colour, sharp pixels, PS1)\n");
            }
            if (!s_look.ready)
                return false;
            if (s_look.scale && s_look.scaleFormat == TargetFormat())
                return true;
            if (s_look.scale)
                vkDestroyPipeline(s_device, s_look.scale, nullptr);
            s_look.scale = MakeScalePipeline(s_look.scaleFs, s_look.scaleLayout);
            s_look.scaleFormat = s_look.scale ? TargetFormat() : VK_FORMAT_UNDEFINED;
            return s_look.scale != VK_NULL_HANDLE;
        }

        // RCAS with the look (colour only), for FSR 1; VK_NULL_HANDLE: the frame takes bicubic.
        VkPipeline LookRcasPipeline()
        {
            if (!s_look.rcasTried)
            {
                s_look.rcasTried = true;
                const std::string glsl = LookVariant(fsr1::RcasGlsl().c_str(), false);
                s_look.rcasFs = glsl.empty() ? VK_NULL_HANDLE : PostModule(glsl.c_str(), 1);
                if (!s_look.rcasFs)
                    fprintf(stderr, "[video] look: RCAS can't take it; bicubic while the look is on\n");
            }
            if (!s_look.rcasFs)
                return VK_NULL_HANDLE;
            if (s_look.rcas && s_look.rcasFormat == TargetFormat())
                return s_look.rcas;
            if (s_look.rcas)
                vkDestroyPipeline(s_device, s_look.rcas, nullptr);
            s_look.rcas = MakeScalePipeline(s_look.rcasFs, s_look.rcasLayout);
            s_look.rcasFormat = s_look.rcas ? TargetFormat() : VK_FORMAT_UNDEFINED;
            return s_look.rcas;
        }

        // Before the pass is chosen: whether this frame's picture takes the look.
        void PrepareLook()
        {
            static bool lastActive = false;
            static port::look::Params last;
            s_look.params = port::look::Current();
            s_look.active = s_look.params.active && EnsureLook();
            const port::look::Params& l = s_look.params;
            if (s_look.active != lastActive || l.ps1 != last.ps1 || l.sharp != last.sharp || l.ps1Lines != last.ps1Lines || l.ps1Levels != last.ps1Levels)
                fprintf(stderr, "[video] look: %s (contrast %.2f, saturation %.2f, gamma %.2f, temperature %+.2f%s%s)\n", s_look.active ? "on" : "off",
                    l.contrast, l.saturation, l.gamma, l.temperature, l.sharp ? ", sharp pixels" : "",
                    l.ps1 ? std::format(", PS1 {:.0f} rows, {:.0f} levels, dither {:.2f}, scanlines {:.2f}", l.ps1Lines, l.ps1Levels + 1, l.ps1Dither, l.ps1Scan).c_str() : "");
            lastActive = s_look.active;
            last = l;
        }
#endif

        // ---------------------------------------------------------------
        // Settings > Graphics > Upscaling's FSR 1 (video/fsr1.h; when it is
        // used: video/upscale.h): EASU (compute) from the anti-aliased frame
        // into s_fsr.image, the picture's size on the screen, then RCAS
        // (fragment) where the bicubic pass draws, with the tone table and
        // then the UI after it as before. Made the first time a frame is
        // enlarged with it; if that fails, those frames take the bicubic
        // pass (logged once).
        struct FsrState
        {
            bool tried = false, ready = false, toneTried = false;
            VkDescriptorSetLayout easuSet = VK_NULL_HANDLE, rcasSet = VK_NULL_HANDLE;
            VkPipelineLayout easuLayout = VK_NULL_HANDLE, rcasLayout = VK_NULL_HANDLE;
            VkPipeline easu = VK_NULL_HANDLE;
            VkShaderModule rcasFs = VK_NULL_HANDLE, rcasToneFs = VK_NULL_HANDLE;
            VkPipeline rcas = VK_NULL_HANDLE, rcasTone = VK_NULL_HANDLE;
            VkFormat rcasFormat = VK_FORMAT_UNDEFINED, rcasToneFormat = VK_FORMAT_UNDEFINED;  // the swapchain's they were made for
            // EASU's picture, the size of the picture on the screen.
            VkImage image = VK_NULL_HANDLE;
            VkDeviceMemory memory = VK_NULL_HANDLE;
            VkImageView view = VK_NULL_HANDLE;
            uint32_t width = 0, height = 0;
        } s_fsr;

        // The shaders' push constants (their P in video/fsr1.cpp).
        struct EasuPush
        {
            uint32_t con[16];  // FsrEasuCon's con0..con3
            int32_t band[4];   // the 16:9 band's columns x0..x1 and rows y0..y1 (video::BandOf)
            int32_t outW, outH, srcW, srcH;
            uint32_t bandOn;
        };
        static_assert(sizeof(EasuPush) == 100);
        struct RcasPush
        {
            uint32_t con[4];  // FsrRcasCon's (con[0] 0: no sharpening)
            int32_t band[4];
            int32_t originX, originY, outW, outH, srcW, srcH;
            uint32_t bandOn;
        };
        static_assert(sizeof(RcasPush) == 60);

        bool EnsureFsr()
        {
            if (s_fsr.tried)
                return s_fsr.ready;
            s_fsr.tried = true;
            auto start = std::chrono::steady_clock::now();
            VkDescriptorSetLayoutBinding easuBindings[2] = {
                { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
                { 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr },
            };
            // RCAS: EASU's picture, and the tone table (its tone variant).
            VkDescriptorSetLayoutBinding rcasBindings[2] = {
                { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
                { 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr },
            };
            VkDescriptorSetLayoutCreateInfo dslci{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
            dslci.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
            dslci.bindingCount = 2;
            dslci.pBindings = easuBindings;
            VkDescriptorSetLayoutCreateInfo rcasDslci = dslci;
            rcasDslci.pBindings = rcasBindings;
            VkPushConstantRange easuRange{ VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(EasuPush) };
            VkPushConstantRange rcasRange{ VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(RcasPush) };
            VkPipelineLayoutCreateInfo plci{ VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
            plci.setLayoutCount = 1;
            plci.pSetLayouts = &s_fsr.easuSet;
            plci.pushConstantRangeCount = 1;
            plci.pPushConstantRanges = &easuRange;
            VkPipelineLayoutCreateInfo rcasPlci = plci;
            rcasPlci.pSetLayouts = &s_fsr.rcasSet;
            rcasPlci.pPushConstantRanges = &rcasRange;
            if (!Check(pushfb::CreateDescriptorSetLayout(s_device, &dslci, nullptr, &s_fsr.easuSet), "FSR 1 EASU set layout") ||
                !Check(pushfb::CreateDescriptorSetLayout(s_device, &rcasDslci, nullptr, &s_fsr.rcasSet), "FSR 1 RCAS set layout") ||
                !Check(pushfb::CreatePipelineLayout(s_device, &plci, nullptr, &s_fsr.easuLayout), "FSR 1 EASU pipeline layout") ||
                !Check(pushfb::CreatePipelineLayout(s_device, &rcasPlci, nullptr, &s_fsr.rcasLayout), "FSR 1 RCAS pipeline layout"))
            {
                fprintf(stderr, "[video] FSR 1 is off: its pipeline layouts couldn't be made; bicubic upscaling instead\n");
                return false;
            }
            VkShaderModule cs = PostModule(fsr1::EasuGlsl().c_str(), 2);
            s_fsr.rcasFs = PostModule(fsr1::RcasGlsl().c_str(), 1);
            if (!cs || !s_fsr.rcasFs)
            {
                fprintf(stderr, "[video] FSR 1 is off: its shaders didn't compile; bicubic upscaling instead\n");
                return false;
            }
            VkComputePipelineCreateInfo cpci{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
            cpci.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, cs, "main", nullptr };
            cpci.layout = s_fsr.easuLayout;
            const bool made = Check(vkCreateComputePipelines(s_device, VK_NULL_HANDLE, 1, &cpci, nullptr, &s_fsr.easu), "FSR 1 EASU pipeline");
            vkDestroyShaderModule(s_device, cs, nullptr);
            if (!made)
            {
                fprintf(stderr, "[video] FSR 1 is off: its EASU pipeline couldn't be made; bicubic upscaling instead\n");
                return false;
            }
            s_fsr.ready = true;
            fprintf(stderr, "[video] FSR 1: EASU and RCAS compiled in %.0f ms\n",
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
            return true;
        }

        // RCAS's pipeline for the swapchain's format, plain or with the tone
        // table (Brightness, the 360's display gamma); VK_NULL_HANDLE if it
        // can't be made (the frame then takes the bicubic pass).
        VkPipeline RcasPipeline(bool tone)
        {
            if (tone && !s_fsr.toneTried)
            {
                s_fsr.toneTried = true;
                const std::string glsl = ToneVariant(fsr1::RcasGlsl().c_str());
                s_fsr.rcasToneFs = glsl.empty() ? VK_NULL_HANDLE : PostModule(glsl.c_str(), 1);
                if (!s_fsr.rcasToneFs)
                    fprintf(stderr, "[video] FSR 1: the RCAS shader with Brightness couldn't be made; bicubic upscaling while the tone is in use\n");
            }
            VkShaderModule fs = tone ? s_fsr.rcasToneFs : s_fsr.rcasFs;
            VkPipeline& pipeline = tone ? s_fsr.rcasTone : s_fsr.rcas;
            VkFormat& format = tone ? s_fsr.rcasToneFormat : s_fsr.rcasFormat;
            if (!fs)
                return VK_NULL_HANDLE;
            if (pipeline && format == TargetFormat())
                return pipeline;
            if (pipeline)
                vkDestroyPipeline(s_device, pipeline, nullptr);
            pipeline = MakeScalePipeline(fs, s_fsr.rcasLayout);
            format = pipeline ? TargetFormat() : VK_FORMAT_UNDEFINED;
            return pipeline;
        }

        void EnsureFsrImage(uint32_t width, uint32_t height)
        {
            if (s_fsr.image && s_fsr.width == width && s_fsr.height == height)
                return;
            WaitIdle();
            if (s_fsr.image)
            {
                rpfb::DestroyImageView(s_device, s_fsr.view, nullptr);
                rpfb::DestroyImage(s_device, s_fsr.image, nullptr);
                vkFreeMemory(s_device, s_fsr.memory, nullptr);
            }
            VkImageCreateInfo ii{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
            ii.imageType = VK_IMAGE_TYPE_2D;
            ii.format = VK_FORMAT_R8G8B8A8_UNORM;
            ii.extent = { width, height, 1 };
            ii.mipLevels = 1;
            ii.arrayLayers = 1;
            ii.samples = VK_SAMPLE_COUNT_1_BIT;
            ii.tiling = VK_IMAGE_TILING_OPTIMAL;
            ii.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            rpfb::CreateImage(s_device, &ii, nullptr, &s_fsr.image);
            VkMemoryRequirements req;
            vkGetImageMemoryRequirements(s_device, s_fsr.image, &req);
            VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            ai.allocationSize = req.size;
            ai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            vkAllocateMemory(s_device, &ai, nullptr, &s_fsr.memory);
            vkBindImageMemory(s_device, s_fsr.image, s_fsr.memory, 0);
            VkImageViewCreateInfo vci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
            vci.image = s_fsr.image;
            vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            vci.format = VK_FORMAT_R8G8B8A8_UNORM;
            vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            rpfb::CreateImageView(s_device, &vci, nullptr, &s_fsr.view);
            s_fsr.width = width;
            s_fsr.height = height;
        }

        // EASU: the w x h frame (scaleInput) enlarged to dw x dh in
        // s_fsr.image, ready for RCAS's reads. Outside a rendering pass.
        void RecordEasu(VkCommandBuffer cmd, VkImageView scaleInput, uint32_t w, uint32_t h, int32_t dw, int32_t dh,
            const video::FrameBand& band, bool bandOn)
        {
            EnsureFsrImage(uint32_t(dw), uint32_t(dh));
            // After the last frame's RCAS read it.
            Barrier(cmd, s_fsr.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_READ_BIT,
                VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
            VkDescriptorImageInfo in{ s_post.sampler, scaleInput, VK_IMAGE_LAYOUT_GENERAL };
            VkDescriptorImageInfo out{ VK_NULL_HANDLE, s_fsr.view, VK_IMAGE_LAYOUT_GENERAL };
            VkWriteDescriptorSet writes[2] = {
                { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &in, nullptr, nullptr },
                { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &out, nullptr, nullptr },
            };
            EasuPush pc{};
            const std::array<uint32_t, 16> con = fsr1::EasuConstants(w, h, uint32_t(dw), uint32_t(dh));
            std::copy(con.begin(), con.end(), pc.con);
            pc.band[0] = band.x0;
            pc.band[1] = band.x1;
            pc.band[2] = band.y0;
            pc.band[3] = band.y1;
            pc.outW = dw;
            pc.outH = dh;
            pc.srcW = int32_t(w);
            pc.srcH = int32_t(h);
            pc.bandOn = bandOn ? 1u : 0u;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s_fsr.easu);
            s_post.pushDescriptorSet(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s_fsr.easuLayout, 0, 2, writes);
            vkCmdPushConstants(cmd, s_fsr.easuLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
            vkCmdDispatch(cmd, (uint32_t(dw) + 7) / 8, (uint32_t(dh) + 7) / 8, 1);
            Barrier(cmd, s_fsr.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        }

#ifdef __ANDROID__
        // DrawPicture with the port's look: its pipeline, the picture and the
        // tone table (or the picture again), the pass's constants then look0..look3.
        void DrawLookPicture(VkCommandBuffer cmd, bool fsr, bool bicubic, bool tone, VkImageView scaleInput, uint32_t w, uint32_t h,
            const video::FrameBand& band, bool bandOn, int32_t dx, int32_t dy, int32_t dw, int32_t dh, float sharpen)
        {
            const VkPipelineLayout layout = fsr ? s_look.rcasLayout : s_look.scaleLayout;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, fsr ? s_look.rcas : s_look.scale);
            VkDescriptorImageInfo in{ s_post.sampler, fsr ? s_fsr.view : scaleInput, VK_IMAGE_LAYOUT_GENERAL };
            VkDescriptorImageInfo table = tone ? VkDescriptorImageInfo{ s_post.sampler, s_tone.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL } : in;
            VkWriteDescriptorSet writes[2] = {
                { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &in, nullptr, nullptr },
                { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &table, nullptr, nullptr },
            };
            s_post.pushDescriptorSet(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 2, writes);
            uint8_t bytes[128] = {};
            float look[16];
            port::look::Pack(s_look.params, look, w, h, dw, dh, tone, s_look.frames++);
            uint32_t size = 0;
            if (fsr)
            {
                RcasPush pc{};
                const std::array<uint32_t, 4> con = fsr1::RcasConstants(upscale::RcasStops(sharpen));
                std::copy(con.begin(), con.end(), pc.con);
                pc.band[0] = band.x0;
                pc.band[1] = band.x1;
                pc.band[2] = band.y0;
                pc.band[3] = band.y1;
                pc.originX = dx;
                pc.originY = dy;
                pc.outW = dw;
                pc.outH = dh;
                pc.srcW = int32_t(w);
                pc.srcH = int32_t(h);
                pc.bandOn = bandOn ? 1u : 0u;
                memcpy(bytes, &pc, sizeof(pc));
                memcpy(bytes + 64, look, sizeof(look));
                size = 128;
            }
            else
            {
                struct
                {
                    float width, height, sharpen;
                    uint32_t bicubic;
                    float band[4];
                    uint32_t bandOn;
                } pc = { float(w), float(h), sharpen, bicubic ? 1u : 0u, { float(band.x0), float(band.x1), float(band.y0), float(band.y1) },
                    bandOn ? 1u : 0u };
                static_assert(sizeof(pc) == 36);
                memcpy(bytes, &pc, sizeof(pc));
                memcpy(bytes + 48, look, sizeof(look));
                size = 112;
            }
            vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, size, bytes);
            vkCmdDraw(cmd, 3, 1, 0, 0);
        }
#endif

        // Inside a rendering pass on the swapchain image (or a capture's
        // image of its format): the picture at dx, dy, dw x dh, by `pass`
        // (FSR 1: RCAS over RecordEasu's image, with `rcas` its pipeline),
        // through the tone table when `tone`.
        void DrawPicture(VkCommandBuffer cmd, upscale::Pass pass, VkPipeline rcas, bool tone, VkImageView scaleInput, uint32_t w,
            uint32_t h, const video::FrameBand& band, bool bandOn, int32_t dx, int32_t dy, int32_t dw, int32_t dh, float sharpen)
        {
            VkViewport viewport{ float(dx), float(dy), float(dw), float(dh), 0.0f, 1.0f };
            VkRect2D scissor{ { dx, dy }, { uint32_t(dw), uint32_t(dh) } };
            vkCmdSetViewport(cmd, 0, 1, &viewport);
            vkCmdSetScissor(cmd, 0, 1, &scissor);
            const bool fsr = pass == upscale::Pass::Fsr1;
#ifdef __ANDROID__
            if (s_look.active)
            {
                DrawLookPicture(cmd, fsr, pass == upscale::Pass::Bicubic, tone, scaleInput, w, h, band, bandOn, dx, dy, dw, dh, sharpen);
                return;
            }
#endif
            const VkPipelineLayout layout = fsr ? s_fsr.rcasLayout : tone ? s_tone.layout : s_post.scaleLayout;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, fsr ? rcas : tone ? s_tone.pipeline : s_post.scale);
            VkDescriptorImageInfo in{ s_post.sampler, fsr ? s_fsr.view : scaleInput, VK_IMAGE_LAYOUT_GENERAL };
            VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 0, 0, 1,
                VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &in, nullptr, nullptr };
            if (tone)
            {
                VkDescriptorImageInfo table{ s_post.sampler, s_tone.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
                VkWriteDescriptorSet writes[2] = { write, write };
                writes[1].dstBinding = 1;
                writes[1].pImageInfo = &table;
                s_post.pushDescriptorSet(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 2, writes);
            }
            else
                s_post.pushDescriptorSet(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &write);
            if (fsr)
            {
                RcasPush pc{};
                const std::array<uint32_t, 4> con = fsr1::RcasConstants(upscale::RcasStops(sharpen));
                std::copy(con.begin(), con.end(), pc.con);
                pc.band[0] = band.x0;
                pc.band[1] = band.x1;
                pc.band[2] = band.y0;
                pc.band[3] = band.y1;
                pc.originX = dx;
                pc.originY = dy;
                pc.outW = dw;
                pc.outH = dh;
                pc.srcW = int32_t(w);
                pc.srcH = int32_t(h);
                pc.bandOn = bandOn ? 1u : 0u;
                vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
            }
            else
            {
                // At 1:1 (the picture at the screen's size, at whole pixels: the Galaxy's 1560x720 at 100 %) every
                // pixel's centre is a texel's: Catmull-Rom's weights are 0, 1, 0, 0 and the sharpening is against
                // that same texel, so bicubic gives the texel itself. The plain path's one fetch at the centre gives
                // it too, instead of 14 (nfsc-gpu4). NFSMW_SCALE_ONE=0: bicubic anyway; =alt: odd 120-picture windows.
                static const int scaleOne = [] {
                    const char* v = std::getenv("NFSMW_SCALE_ONE");
#ifdef __ANDROID__
                    return !v ? 1 : std::strcmp(v, "alt") == 0 ? 2 : v[0] == '0' ? 0 : 1;
#else
                    return !v ? 0 : std::strcmp(v, "alt") == 0 ? 2 : v[0] == '1' ? 1 : 0;
#endif
                }();
                static uint64_t pictures = 0;
                const bool one = dw == int32_t(w) && dh == int32_t(h) && (scaleOne == 1 || (scaleOne == 2 && pictures / 120 % 2 == 1));
                pictures++;
                struct
                {
                    float width, height, sharpen;
                    uint32_t bicubic;
                    float band[4];
                    uint32_t bandOn;
                } pc = { float(w), float(h), sharpen, s_aaFusedNow ? 2u : pass == upscale::Pass::Bicubic && !one ? 1u : 0u,
                    { float(band.x0), float(band.x1), float(band.y0), float(band.y1) }, bandOn ? 1u : 0u };
                static_assert(sizeof(pc) == 36);
                vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
            }
            vkCmdDraw(cmd, 3, 1, 0, 0);
        }

        // The pass a frame takes (video/upscale.h), FSR 1 only where its
        // pipelines are ready (made here the first time); a line in the log
        // when the pass or the sizes change.
        upscale::Pass ChoosePass(bool tone, uint32_t w, uint32_t h, int32_t dw, int32_t dh, VkPipeline& rcas)
        {
            rcas = VK_NULL_HANDLE;
            upscale::Pass pass = upscale::Choose(settings::GetInt(settings::Id::Scaling), w, h, dw, dh);
            if (pass == upscale::Pass::Fsr1 && EnsureFsr())
                rcas = RcasPipeline(tone);
            if (pass == upscale::Pass::Fsr1 && !rcas)
                pass = upscale::Pass::Bicubic;
            static upscale::Pass lastPass = upscale::Pass::Linear;
            static uint32_t lastW = 0, lastH = 0;
            static int32_t lastDw = 0, lastDh = 0;
            static int lines = 0;
            if ((pass != lastPass || w != lastW || h != lastH || dw != lastDw || dh != lastDh) && lines < 32)
            {
                lines++;
                const bool fsrChosen = settings::GetInt(settings::Id::Scaling) == int32_t(settings::ScalingMode::Fsr1);
                fprintf(stderr, "[video] upscaling: %s, %ux%u -> %dx%d%s\n", upscale::PassName(pass), w, h, dw, dh,
                    pass == upscale::Pass::Fsr1 ? std::format(" (RCAS at {:.2f} of its strength)", upscale::RcasAmount(Sharpen())).c_str()
                    : !fsrChosen ? ""
                    : upscale::Enlarged(w, h, dw, dh) ? " (FSR 1 unavailable)" : " (FSR 1 only enlarges)");
            }
            lastPass = pass;
            lastW = w;
            lastH = h;
            lastDw = dw;
            lastDh = dh;
            return pass;
        }

        // NFSMW_UPSCALE_COMPARE=<passes> (a diagnostic): with each
        // NFSMW_CHECK_PRESENT_SEC capture, the same frame drawn again by each
        // listed pass into an image of its own (the swapchain's size and
        // format, without the UI), saved as
        // build/present_check_<k>_<name>.ppm: side-by-sides of one frame.
        // Passes: bicubic, linear, fsr1, each at Sharpening or with
        // :<sharpening> (fsr1:0 is EASU alone). fsr1 where the frame isn't
        // enlarged draws bicubic, as the setting does. "source": the frame
        // the passes start from (after the anti-aliasing), at its own size
        // (through the tone table when that is in use).
        struct CompareEntry
        {
            std::string name;
            int32_t mode;
            float sharpen;  // < 0: Sharpening's
            bool source = false;
        };
        const std::vector<CompareEntry>& CompareList()
        {
            static const std::vector<CompareEntry> list = [] {
                std::vector<CompareEntry> entries;
                const char* v = std::getenv("NFSMW_UPSCALE_COMPARE");
                std::string text = v ? v : "";
                for (size_t at = 0; at < text.size();)
                {
                    size_t end = text.find(',', at);
                    std::string item = text.substr(at, end == std::string::npos ? std::string::npos : end - at);
                    at = end == std::string::npos ? text.size() : end + 1;
                    std::string kind = item.substr(0, item.find(':'));
                    float sharpen = item.find(':') == std::string::npos ? -1.0f : std::strtof(item.c_str() + item.find(':') + 1, nullptr);
                    int32_t mode = kind == "fsr1" ? int32_t(upscale::Mode::Fsr1) : kind == "linear" || kind == "source" ? int32_t(upscale::Mode::Linear)
                        : kind == "bicubic" ? int32_t(upscale::Mode::Bicubic) : -1;
                    if (mode < 0)
                    {
                        fprintf(stderr, "[video] NFSMW_UPSCALE_COMPARE: \"%s\" isn't bicubic, linear, fsr1[:<sharpening>] or source\n", item.c_str());
                        continue;
                    }
                    std::string name = item;
                    std::replace(name.begin(), name.end(), ':', '-');
                    entries.push_back({ name, mode, sharpen, kind == "source" });
                }
                return entries;
            }();
            return list;
        }

        struct CompareShot
        {
            std::string name;
            VkImage image = VK_NULL_HANDLE;
            VkDeviceMemory memory = VK_NULL_HANDLE;
            VkImageView view = VK_NULL_HANDLE;
            VkBuffer buffer = VK_NULL_HANDLE;
            VkDeviceMemory bufferMemory = VK_NULL_HANDLE;
            uint32_t width = 0, height = 0;
        };

        // Records each listed pass's picture of this frame and its copy to
        // the host. Outside a rendering pass.
        std::vector<CompareShot> RecordCompare(VkCommandBuffer cmd, bool tone, VkImageView scaleInput, uint32_t w, uint32_t h,
            const video::FrameBand& band, bool bandOn, int32_t dx, int32_t dy, int32_t dw, int32_t dh)
        {
            std::vector<CompareShot> shots;
            for (const CompareEntry& entry : CompareList())
            {
                CompareShot shot;
                shot.name = entry.name;
                // The source: the frame image 1:1 (a bilinear fetch at each texel's centre).
                shot.width = entry.source ? w : s_swapExtent.width;
                shot.height = entry.source ? h : s_swapExtent.height;
                const int32_t x = entry.source ? 0 : dx, y = entry.source ? 0 : dy;
                const int32_t width = entry.source ? int32_t(w) : dw, height = entry.source ? int32_t(h) : dh;
                const VkFormat shotFormat = TargetFormat();
                VkImageCreateInfo ii{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
                ii.imageType = VK_IMAGE_TYPE_2D;
                ii.format = shotFormat;
                ii.extent = { shot.width, shot.height, 1 };
                ii.mipLevels = 1;
                ii.arrayLayers = 1;
                ii.samples = VK_SAMPLE_COUNT_1_BIT;
                ii.tiling = VK_IMAGE_TILING_OPTIMAL;
                ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
                if (rpfb::CreateImage(s_device, &ii, nullptr, &shot.image) != VK_SUCCESS)
                    break;
                VkMemoryRequirements req;
                vkGetImageMemoryRequirements(s_device, shot.image, &req);
                VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
                ai.allocationSize = req.size;
                ai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
                vkAllocateMemory(s_device, &ai, nullptr, &shot.memory);
                vkBindImageMemory(s_device, shot.image, shot.memory, 0);
                VkImageViewCreateInfo vci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
                vci.image = shot.image;
                vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
                vci.format = shotFormat;
                vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
                rpfb::CreateImageView(s_device, &vci, nullptr, &shot.view);
                VkBufferCreateInfo bci{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
                bci.size = VkDeviceSize(shot.width) * shot.height * 4;
                bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
                vkCreateBuffer(s_device, &bci, nullptr, &shot.buffer);
                vkGetBufferMemoryRequirements(s_device, shot.buffer, &req);
                ai.allocationSize = req.size;
                ai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                vkAllocateMemory(s_device, &ai, nullptr, &shot.bufferMemory);
                vkBindBufferMemory(s_device, shot.buffer, shot.bufferMemory, 0);

                VkPipeline rcas = VK_NULL_HANDLE;
                upscale::Pass pass = upscale::Choose(entry.mode, w, h, width, height);
                if (pass == upscale::Pass::Fsr1 && EnsureFsr())
                    rcas = RcasPipeline(tone);
                if (pass == upscale::Pass::Fsr1 && !rcas)
                    pass = upscale::Pass::Bicubic;
                if (pass == upscale::Pass::Fsr1)
                    RecordEasu(cmd, scaleInput, w, h, width, height, band, bandOn);
                Barrier(cmd, shot.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                VkRenderingAttachmentInfoKHR color{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR };
                color.imageView = shot.view;
                color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                VkRenderingInfoKHR ri{ VK_STRUCTURE_TYPE_RENDERING_INFO_KHR };
                ri.renderArea = { { 0, 0 }, { shot.width, shot.height } };
                ri.layerCount = 1;
                ri.colorAttachmentCount = 1;
                ri.pColorAttachments = &color;
                s_context.cmdBeginRendering(cmd, &ri);
                DrawPicture(cmd, pass, rcas, tone, scaleInput, w, h, band, bandOn, x, y, width, height,
                    entry.sharpen >= 0.0f ? std::min(entry.sharpen, 1.0f) : Sharpen());
                s_context.cmdEndRendering(cmd);
                Barrier(cmd, shot.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT);
                VkBufferImageCopy region{};
                region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
                region.imageExtent = { shot.width, shot.height, 1 };
                vkCmdCopyImageToBuffer(cmd, shot.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, shot.buffer, 1, &region);
                VkBufferMemoryBarrier hostRead{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
                hostRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                hostRead.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
                hostRead.srcQueueFamilyIndex = hostRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                hostRead.buffer = shot.buffer;
                hostRead.size = VK_WHOLE_SIZE;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &hostRead, 0, nullptr);
                fprintf(stderr, "[video] NFSMW_UPSCALE_COMPARE: %s drawn by %s\n", entry.name.c_str(), upscale::PassName(pass));
                shots.push_back(shot);
            }
            return shots;
        }

        // After the frame's fence: RecordCompare's pictures saved and freed.
        // NFSMW_LOG_COVERS=1 (gpu/covers.h): every presented picture, before
        // the UI, scaled to 1/8 by a linear blit and read back a frame later
        // (the slot's fence, waited for anyway), checked for a dark box with
        // all four edges inside it, or a dark layer across it short of its
        // top and bottom or its sides (FindInsetBox). Logged once per box (to 2%
        // of the picture) and kind of picture (an in-between one or not), with
        // the present's number and time; the lines are counted (PictureCoverHits).
        struct CoverCheck
        {
            VkImage image = VK_NULL_HANDLE;
            VkDeviceMemory imageMemory = VK_NULL_HANDLE;
            VkBuffer buffer = VK_NULL_HANDLE;
            VkDeviceMemory bufferMemory = VK_NULL_HANDLE;
            void* mapped = nullptr;
            uint32_t w = 0, h = 0;  // the scaled picture
            uint32_t srcW = 0, srcH = 0;
            VkFormat format = VK_FORMAT_UNDEFINED;
            bool pending = false;
            uint64_t present = 0;
            float between = 0.0f;
            double seconds = 0.0;
        };
        CoverCheck s_coverChecks[FRAMES_IN_FLIGHT];
        std::atomic<uint64_t> s_pictureCoverHits{ 0 };
        constexpr uint32_t kCoverCheckDiv = 8;

        void CoverCheckRecord(VkCommandBuffer cmd, VkImage dst, uint32_t slotIndex, float between)
        {
            static uint64_t presents = 0;
            static const auto launch = std::chrono::steady_clock::now();
            presents++;
            CoverCheck& c = s_coverChecks[slotIndex];
            if (!s_swapReadable)
                return;
            const uint32_t w = s_swapExtent.width / kCoverCheckDiv, h = s_swapExtent.height / kCoverCheckDiv;
            if (w < 16 || h < 16)
                return;
            if (c.w != w || c.h != h || c.format != TargetFormat())
            {
                vkDeviceWaitIdle(s_device);
                if (c.buffer)
                {
                    vkUnmapMemory(s_device, c.bufferMemory);
                    vkDestroyBuffer(s_device, c.buffer, nullptr);
                    vkFreeMemory(s_device, c.bufferMemory, nullptr);
                    rpfb::DestroyImage(s_device, c.image, nullptr);
                    vkFreeMemory(s_device, c.imageMemory, nullptr);
                }
                c = CoverCheck{};
                c.w = w;
                c.h = h;
                c.format = TargetFormat();
                VkImageCreateInfo ici{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
                ici.imageType = VK_IMAGE_TYPE_2D;
                ici.format = c.format;
                ici.extent = { w, h, 1 };
                ici.mipLevels = ici.arrayLayers = 1;
                ici.samples = VK_SAMPLE_COUNT_1_BIT;
                ici.tiling = VK_IMAGE_TILING_OPTIMAL;
                ici.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
                rpfb::CreateImage(s_device, &ici, nullptr, &c.image);
                VkMemoryRequirements req;
                vkGetImageMemoryRequirements(s_device, c.image, &req);
                VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
                ai.allocationSize = req.size;
                ai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
                vkAllocateMemory(s_device, &ai, nullptr, &c.imageMemory);
                vkBindImageMemory(s_device, c.image, c.imageMemory, 0);
                VkBufferCreateInfo bci{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
                bci.size = VkDeviceSize(w) * h * 4;
                bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
                vkCreateBuffer(s_device, &bci, nullptr, &c.buffer);
                vkGetBufferMemoryRequirements(s_device, c.buffer, &req);
                ai.allocationSize = req.size;
                ai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                vkAllocateMemory(s_device, &ai, nullptr, &c.bufferMemory);
                vkBindBufferMemory(s_device, c.buffer, c.bufferMemory, 0);
                vkMapMemory(s_device, c.bufferMemory, 0, VK_WHOLE_SIZE, 0, &c.mapped);
            }
            Barrier(cmd, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            Barrier(cmd, c.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkImageBlit blit{};
            blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            blit.srcOffsets[1] = { int32_t(s_swapExtent.width), int32_t(s_swapExtent.height), 1 };
            blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            blit.dstOffsets[1] = { int32_t(w), int32_t(h), 1 };
            vkCmdBlitImage(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, c.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
            Barrier(cmd, c.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkBufferImageCopy region{};
            region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            region.imageExtent = { w, h, 1 };
            vkCmdCopyImageToBuffer(cmd, c.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, c.buffer, 1, &region);
            VkBufferMemoryBarrier hostRead{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
            hostRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            hostRead.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            hostRead.srcQueueFamilyIndex = hostRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            hostRead.buffer = c.buffer;
            hostRead.size = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &hostRead, 0, nullptr);
            // Back to the pass's layout: the UI is drawn after it.
            Barrier(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_READ_BIT,
                VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
            c.pending = true;
            c.srcW = s_swapExtent.width;
            c.srcH = s_swapExtent.height;
            c.present = presents;
            c.between = between;
            c.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - launch).count();
        }

        // After the slot's fence.
        void CoverCheckHarvest(uint32_t slotIndex)
        {
            CoverCheck& c = s_coverChecks[slotIndex];
            if (!c.pending)
                return;
            c.pending = false;
            const bool bgr = c.format == VK_FORMAT_B8G8R8A8_UNORM || c.format == VK_FORMAT_B8G8R8A8_SRGB;
            static std::vector<uint8_t> luma;
            luma.resize(size_t(c.w) * c.h);
            const uint8_t* px = static_cast<const uint8_t*>(c.mapped);
            for (size_t i = 0; i < luma.size(); i++)
            {
                const uint32_t r = px[i * 4 + (bgr ? 2 : 0)], g = px[i * 4 + 1], b = px[i * 4 + (bgr ? 0 : 2)];
                luma[i] = uint8_t((2 * r + 5 * g + b) / 8);
            }
            const gpu::covers::Luma l{ luma.data(), int32_t(c.w), int32_t(c.h), int32_t(c.w) };
            const gpu::covers::Box box = gpu::covers::FindInsetBox(l);
            if (!box.found)
                return;
            // Once per box (2% of the picture) and kind of picture.
            const auto q = [](int32_t v, uint32_t size) { return uint64_t(std::lround(double(v) / double(size) * 50.0)); };
            const uint64_t key = (q(box.box.x0, c.w) << 24) | (q(box.box.y0, c.h) << 16) | (q(box.box.x1, c.w) << 8) | q(box.box.y1, c.h) |
                (uint64_t(c.between != 0.0f) << 32) | (uint64_t(c.srcW) << 33) | (uint64_t(c.srcH) << 48) | (uint64_t(box.kind) << 62);
            static std::unordered_set<uint64_t> logged;
            if (logged.size() >= 256 || !logged.insert(key).second)
                return;
            s_pictureCoverHits.fetch_add(1, std::memory_order_relaxed);
            const uint32_t d = kCoverCheckDiv;
            auto ring = [](float r) { return r < 0.0f ? std::string("its edge") : std::format("{:.0f}%", r * 100.0f); };
            fprintf(stderr,
                "[covers] picture: %s at present %llu (%.2f s%s): [%d,%d)x[%d,%d) of %ux%u px (%.0f%% of it; short by left %d top %d "
                "right %d bottom %d px), lit just outside it: left %s top %s right %s bottom %s\n",
                gpu::covers::BoxKindName(box.kind), (unsigned long long)c.present, c.seconds,
                c.between != 0.0f ? std::format(", an in-between picture at {:.3f}", c.between).c_str() : "", box.box.x0 * d, box.box.x1 * d,
                box.box.y0 * d, box.box.y1 * d, c.srcW, c.srcH, box.share * 100.0f, box.box.x0 * d, box.box.y0 * d,
                int32_t(c.srcW) - box.box.x1 * int32_t(d), int32_t(c.srcH) - box.box.y1 * int32_t(d), ring(box.ringLit[0]).c_str(),
                ring(box.ringLit[1]).c_str(), ring(box.ringLit[2]).c_str(), ring(box.ringLit[3]).c_str());
        }

        void SaveCompare(std::vector<CompareShot>& shots, int captureIndex)
        {
            const VkFormat format = TargetFormat();
            const bool bgr = format == VK_FORMAT_B8G8R8A8_UNORM || format == VK_FORMAT_B8G8R8A8_SRGB;
            for (CompareShot& shot : shots)
            {
                void* mapped = nullptr;
                const size_t pixels = size_t(shot.width) * shot.height;
                if (vkMapMemory(s_device, shot.bufferMemory, 0, VkDeviceSize(pixels) * 4, 0, &mapped) == VK_SUCCESS)
                {
                    std::string path = std::format("build/present_check_{}_{}.ppm", captureIndex, shot.name);
                    if (FILE* out = fopen(path.c_str(), "wb"))
                    {
                        fprintf(out, "P6\n%u %u\n255\n", shot.width, shot.height);
                        const uint8_t* px = static_cast<const uint8_t*>(mapped);
                        std::vector<uint8_t> rgb(pixels * 3);
                        for (size_t i = 0; i < pixels; i++)
                            for (int k = 0; k < 3; k++)
                                rgb[i * 3 + k] = px[i * 4 + (bgr ? 2 - k : k)];
                        fwrite(rgb.data(), 1, rgb.size(), out);
                        fclose(out);
                        fprintf(stderr, "[video] NFSMW_UPSCALE_COMPARE: saved %s\n", path.c_str());
                    }
                    vkUnmapMemory(s_device, shot.bufferMemory);
                }
                rpfb::DestroyImageView(s_device, shot.view, nullptr);
                rpfb::DestroyImage(s_device, shot.image, nullptr);
                vkFreeMemory(s_device, shot.memory, nullptr);
                vkDestroyBuffer(s_device, shot.buffer, nullptr);
                vkFreeMemory(s_device, shot.bufferMemory, nullptr);
            }
            shots.clear();
        }

        // Xenia's Tiled2D for 32x32-aligned pitches (texture_address.h).
        uint32_t Tiled2D(uint32_t x, uint32_t y, uint32_t pitchAligned, uint32_t bppLog2)
        {
            uint32_t outer = (((y >> 5) * (pitchAligned >> 5)) + (x >> 5)) << 6;
            uint32_t inner = (((y >> 1) & 7) << 3) | (x & 7);
            uint32_t oi = (outer | inner) << bppLog2;
            uint32_t bank = (y >> 4) & 1;
            uint32_t pipe = ((x >> 3) & 3) ^ (((y >> 3) & 1) << 1);
            return ((y & 1) << 4) | (pipe << 6) | (bank << 11) | (oi & 0xF) | (((oi >> 4) & 1) << 5) |
                (((oi >> 5) & 7) << 8) | ((oi >> 8) << 12);
        }
    }

    namespace
    {
        // Settings the window and swapchain follow live (main thread).
        void ApplySettings()
        {
            uint64_t generation = settings::Generation();
            if (generation == s_settingsGeneration)
                return;
            s_settingsGeneration = generation;
            // Only when the setting itself changes (the menu, Reset page; and
            // NFSMW_FULLSCREEN pins it): the window then follows it. A change
            // the system made since stays until then.
            if (std::optional<bool> fullscreen = s_fullscreen.SettingIs(settings::GetBool(settings::Id::Fullscreen)))
            {
                bool ok = SDL_SetWindowFullscreen(s_window, *fullscreen);
                fprintf(stderr, "[video] fullscreen %s (setting)%s%s\n", *fullscreen ? "on" : "off", ok ? "" : ": ",
                    ok ? "" : SDL_GetError());
            }
            bool rebuild = false;
            bool vsync = settings::GetBool(settings::Id::VSync);
            if (vsync != s_vsync)
            {
                s_vsync = vsync;
                rebuild = true;
            }
            const bool hdr = kHdrOffered && !(s_edrUnavailable && s_pqUnavailable) && settings::GetBool(settings::Id::Hdr);
            const int32_t hdrFormat = settings::GetInt(settings::Id::HdrFormat);
            if (hdr != s_hdrSetting || (hdr && hdrFormat != s_hdrFormat))
            {
                s_hdrSetting = hdr;
                s_hdrFormat = hdrFormat;
                rebuild = true;
            }
            const int32_t hdrStrength = std::clamp(settings::GetInt(settings::Id::HdrStrength), 2, 4);
            const float paperWhite = PaperWhiteSetting();
            if (hdrStrength != s_hdrStrength || paperWhite != s_hdrPaperWhite)
            {
                s_hdrStrength = hdrStrength;
                s_hdrPaperWhite = paperWhite;
                if (s_swapPq && s_setHdrMetadata && s_swapchain)
                {
                    const VkHdrMetadataEXT metadata = Hdr10Metadata(float(s_hdrStrength) * s_hdrPaperWhite, s_hdrPaperWhite);
                    s_setHdrMetadata(s_device, 1, &s_swapchain, &metadata);
                }
            }
#if defined(__APPLE__) && TARGET_OS_IOS
            // Screen Resolution: CreateSwapchain sets the view's scale first.
            if (float scale = WantedPresentScale(); scale != s_presentScale)
            {
                fprintf(stderr, "[video] present scale %.3f -> %.3f (Screen Resolution)\n", s_presentScale, scale);
                s_presentScale = scale;
                rebuild = true;
            }
#endif
            if (rebuild)
            {
                WaitIdle();
                DestroySwapchain();
                s_swapReason = "V-Sync, HDR or Screen Resolution";
                CreateSwapchain();
                s_swapReason = nullptr;
            }
        }

        // The window's size for the next launch: only a window the player
        // sized (not fullscreen, maximised, or filling the display, as under
        // gamescope).
        void RememberWindowSize()
        {
            // NFSMW_WINDOW sets this run's size; keep the player's.
            if (s_gameMode || settings::EnvOverride(settings::Id::WindowWidth) || settings::EnvOverride(settings::Id::WindowHeight))
                return;
            if (SDL_GetWindowFlags(s_window) & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED))
                return;
            int w = 0, h = 0;
            SDL_GetWindowSize(s_window, &w, &h);
            if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(s_window)))
                if (w >= mode->w && h >= mode->h)
                    return;
            if (w > 0 && h > 0)
            {
                settings::Set(settings::Id::WindowWidth, w);
                settings::Set(settings::Id::WindowHeight, h);
            }
        }

#ifdef _WIN32
        // Windows on an Intel integrated GPU starts with the defaults measured
        // on one: a ThinkPad T14 Gen 1's UHD 620 (Gen9.5, driver 101.2135) on
        // AC power, where after ~90 s of load the whole chip is held at 11.9 W
        // (the GPU gets ~6 W). A race at 1x in its 1280x720 window ran 20.4
        // fps, GPU-bound at 49 ms a frame (P4 tuning, 2026-10-07: 35
        // interleaved runs, base runs within 0.19 fps of each other). Race and
        // intro cinematic, frames a second:
        //   - fewer and lighter render passes (the renderer, as on Apple but
        //     for the pass barrier, which stays full: renderer.cpp,
        //     s_passBarrierLevel): with occlusion counting +1.8 / +1.5
        //     (alone: lighter +1.15 / +0.85, fewer +0.55 / +0.87; the
        //     barrier's share of lighter ~0.1 in the race). No artifact seen
        //     in the parked race's captures, by eye on zoomed crops: they
        //     fire at wall-clock times, so they aren't the same game frame and
        //     no pixel comparison was possible; the cinematic's weren't even
        //     the same shot.
        //   - Anti-Aliasing Off: +0.9 / +0.9 (its pass alone is 1.8 ms);
        //     edges stair-step.
        //   - Anisotropic Filtering 2x, not Auto's 4x: +0.3 / +0.4; the far
        //     road a little softer (Off: +0.55, plainly blurred).
        //   - Internal Resolution Auto at 1x (the renderer's budget, as on
        //     iOS): Auto would take 2x2, four times the scene's pixels, for
        //     a maximized window or a 1080p screen.
        //   - Frame Rate stays 60: no setting there holds 30, so a 30 cap
        //     gave the same frame rate.
        // All of it with the barrier at level 2 then (4b9b0c3) against
        // 7098f3f, each with the game's own defaults (3 runs against 4,
        // interleaved, drift-corrected): race 20.2 -> 22.8 fps (+2.6, +2.3
        // to +2.9; GPU -5.6 ms), cinematic 17.1 -> 19.4 (+2.3, +2.0 to +2.7;
        // the one run without other processes' CPU +2.5); maximized at
        // 1920x991 the race ran 8.7 fps (Auto's 2x2), then 22.2. No black
        // frame but the game's own cuts; sync validation through the
        // cinematic and the race found no hazard. Windows' Best performance
        // power mode (the player's setting) lets the same chip hold ~25 W
        // (the GPU 9-12 W, the thermal zone at 93-97 C): with these defaults
        // the race ran 25-29 fps there (1280x720 or maximized, 7 runs) and
        // the cinematic 23-24, and a 30 cap still gave the same rate
        // (maximized, 25.4 against 25.6 at 60).
        // Only Intel's: AMD's APUs (another driver, and several times this
        // GPU in a Radeon 680M-890M) and discrete GPUs are unmeasured on
        // Windows and keep the table's defaults and today's passes. Intel's
        // Xe and Arc integrated GPUs, faster than the UHD 620 but sharing
        // its driver's lineage, take them unmeasured: 1x Auto still renders
        // a quarter of 2x2's pixels. The settings are device defaults: a
        // value in settings.toml wins, as do the NFSMW_* variables (each pass
        // toggle has one). Occlusion counting is on for every GPU (see
        // Initialize).
        bool IntegratedGpuDefaults(const VkPhysicalDeviceProperties& props)
        {
            constexpr uint32_t kIntel = 0x8086;
            if (props.deviceType != VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU || props.vendorID != kIntel)
            {
                const char* kind = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? "a discrete GPU"
                    : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? "an integrated GPU, not Intel's"
                    : "not an integrated GPU";
                fprintf(stderr, "[video] %s is %s: the full-quality defaults (the integrated-GPU ones were measured on Intel's)\n",
                    props.deviceName, kind);
                return false;
            }
            fprintf(stderr, "[video] %s is an Intel integrated GPU: fewer and lighter render passes, Internal Resolution Auto at 1x, "
                "Anti-Aliasing Off and Anisotropic Filtering 2x by default (measured on a UHD 620, GPU-bound at ~20 fps in a race; "
                "settings.toml and NFSMW_* variables win)\n", props.deviceName);
            std::string why = std::format("an Intel integrated GPU on Windows, {}", props.deviceName);
            settings::SetDeviceDefault(settings::Id::AntiAliasing, 0, why);
            settings::SetDeviceDefault(settings::Id::Anisotropy, 2, why);
            return true;
        }

        // Windows: the display the window is on, logged when it changes (at
        // start, a swapchain rebuilt, another display, another mode). Its
        // refresh rate decides how the game's 60 fps shows: at 120 or 240 Hz
        // the guest vblank locks to every 2nd or 4th refresh (with present
        // timing: video/refresh_multiple.h), at 144 Hz each frame stays for 2
        // or 3 refreshes (the work notes' 144HZ-NOTE.md), and the repeat
        // count measures in its refreshes (OnScreen). It passes the rate on
        // for the refresh multiple (UpdateRefreshMultiple), so a rate changed
        // in Windows' settings while the game runs counts too. The one notice
        // a player sees about the rate is the refresh-rate notice
        // (MaybeRefreshNotice, video/refresh_notice.h: 90, 144 and 165 Hz,
        // not with variable refresh); the port's own refresh-rate toast
        // (MaybeHintRefresh, held in labelled builds) is gone with it.
        // NFSMW_TEST_DISPLAY_HZ=<hz> reports that rate instead (TestDisplayHz).
        void NoteDisplay(const char* why)
        {
            if (!s_window)
                return;
            SDL_DisplayID id = SDL_GetDisplayForWindow(s_window);
            const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(id);
            UpdateRefreshMultiple(mode);
            const float testHz = TestDisplayHz();
            float hz = testHz > 0.0f ? testHz : mode ? mode->refresh_rate : 0.0f;
            s_panelPeriodNs.store(hz > 0.0f ? 1e9 / hz : 0.0, std::memory_order_relaxed);
            int w = mode ? mode->w : 0, h = mode ? mode->h : 0;
            if (id == s_notedDisplay && w == s_notedW && h == s_notedH && hz == s_notedHz)
                return;
            s_notedDisplay = id;
            s_notedW = w;
            s_notedH = h;
            s_notedHz = hz;
            const char* name = SDL_GetDisplayName(id);
            const int multiple = RefreshFit::MultipleOf(hz);
            std::string cadence = hz <= 0.0f ? std::string("; its refresh rate is unknown")
                : multiple == 1 ? std::string()
                : multiple >= 2 ? std::format("; the game runs at 60 fps, {} of these refreshes a frame: even once the guest vblank "
                                              "locks to them (the [vblank] lines; it needs present timing)", multiple)
                : std::format("; the game runs at 60 fps, {:.2f} of these refreshes a frame: whole refreshes each, so they can "
                              "come unevenly unless G-SYNC/FreeSync is on ([perf] \"repeated\" counts the long ones)", hz / 60.0f);
            fprintf(stderr, "[video] display %s: %dx%d at %.2f Hz%s (%s)%s\n", name ? name : "?", w, h, hz,
                testHz > 0.0f ? " (NFSMW_TEST_DISPLAY_HZ)" : "", why, cadence.c_str());
        }
#endif

        // The device extensions the game can't start without: Initialize
        // enables them, and ChooseDevice puts a device with all of them first.
        constexpr const char* kNeededDeviceExtensions[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
        // Dynamic rendering and the extensions it needs: enabled where the
        // device has them. Where it hasn't (Vulkan 1.1 drivers: a Mali-G57
        // with an older driver, PowerVR's BXM), the game draws with classic
        // render passes instead (gpu/render_pass_fallback.h; up to 1.0.0 such
        // a device made no picture at all: vkCreateDevice failed).
        constexpr const char* kDynamicRenderingExtensions[] = { VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME,
            VK_KHR_DEPTH_STENCIL_RESOLVE_EXTENSION_NAME, VK_KHR_CREATE_RENDERPASS_2_EXTENSION_NAME,
            VK_KHR_MULTIVIEW_EXTENSION_NAME, VK_KHR_MAINTENANCE_2_EXTENSION_NAME };
        // (Android port: VK_KHR_push_descriptor is optional, gpu/push_fallback.h;
        // Initialize enables it where the device has it.)

        // The Vulkan device to draw with (s_physical, s_queueFamily; left
        // null when none can present to the window), and the log's one line
        // listing every device the loader found, the one used and why
        // (video/gpu_choice.h: a discrete GPU first, NFSMW_GPU=<index or part
        // of a name> to pick another). Up to v0.1.1 it was the loader's first
        // that could present, which on a laptop with two GPUs was usually the
        // integrated one; where only one device can present it still is that
        // one. A device's queue family is its first with graphics that can
        // present to the window, as before. On Windows the exe's
        // NvOptimusEnablement and AmdPowerXpressRequestHighPerformance ask the
        // same of the drivers (platform/startup.h).
        void ChooseDevice(const std::vector<VkPhysicalDevice>& devices)
        {
            std::vector<GpuCandidate> candidates;
            std::vector<uint32_t> families;
            for (size_t i = 0; i < devices.size(); i++)
            {
                VkPhysicalDevice d = devices[i];
                VkPhysicalDeviceProperties props;
                vkGetPhysicalDeviceProperties(d, &props);
                uint32_t qc = 0;
                vkGetPhysicalDeviceQueueFamilyProperties(d, &qc, nullptr);
                std::vector<VkQueueFamilyProperties> qs(qc);
                vkGetPhysicalDeviceQueueFamilyProperties(d, &qc, qs.data());
                uint32_t family = UINT32_MAX;
                for (uint32_t f = 0; f < qc && family == UINT32_MAX; f++)
                {
                    VkBool32 present = VK_FALSE;
                    vkGetPhysicalDeviceSurfaceSupportKHR(d, f, s_surface, &present);
                    if ((qs[f].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present)
                        family = f;
                }
                VkPhysicalDeviceMemoryProperties memory;
                vkGetPhysicalDeviceMemoryProperties(d, &memory);
                uint64_t local = 0;
                for (uint32_t h = 0; h < memory.memoryHeapCount; h++)
                    if (memory.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
                        local += memory.memoryHeaps[h].size;
                uint32_t extCount = 0;
                vkEnumerateDeviceExtensionProperties(d, nullptr, &extCount, nullptr);
                std::vector<VkExtensionProperties> exts(extCount);
                vkEnumerateDeviceExtensionProperties(d, nullptr, &extCount, exts.data());
                std::string lacks;
                for (const char* needed : kNeededDeviceExtensions)
                    if (std::none_of(exts.begin(), exts.end(),
                            [needed](const VkExtensionProperties& e) { return strcmp(e.extensionName, needed) == 0; }))
                        lacks += (lacks.empty() ? "" : " and ") + std::string(needed);  // (all of them, for the log)
                [[maybe_unused]] const bool dynamicRendering = std::any_of(exts.begin(), exts.end(),
                    [](const VkExtensionProperties& e) { return strcmp(e.extensionName, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME) == 0; });
#ifdef __ANDROID__
                {
                    VkPhysicalDeviceFeatures f;
                    vkGetPhysicalDeviceFeatures(d, &f);
                    fprintf(stderr, "[video] device %zu %s: Vulkan %u.%u.%u, driver %08X; BC %s, ETC2 %s, ASTC %s; %u extensions%s%s%s\n", i,
                        props.deviceName, VK_API_VERSION_MAJOR(props.apiVersion), VK_API_VERSION_MINOR(props.apiVersion),
                        VK_API_VERSION_PATCH(props.apiVersion), props.driverVersion, f.textureCompressionBC ? "yes" : "no",
                        f.textureCompressionETC2 ? "yes" : "no", f.textureCompressionASTC_LDR ? "yes" : "no", extCount,
                        dynamicRendering ? "" : "; no VK_KHR_dynamic_rendering (render passes instead)",
                        lacks.empty() ? "" : "; lacks ", lacks.c_str());
                }
#endif
                // Mesa's Dozen (Vulkan on Direct3D 12: Windows, WSL) lists GPUs
                // a native driver may list too.
                bool dozen = false;
                if (UsableApi(props.apiVersion) >= VK_API_VERSION_1_2)
                {
                    VkPhysicalDeviceDriverProperties driver{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
                    VkPhysicalDeviceProperties2 props2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
                    props2.pNext = &driver;
                    vkGetPhysicalDeviceProperties2(d, &props2);
                    dozen = driver.driverID == VK_DRIVER_ID_MESA_DOZEN;
                }
                candidates.push_back({ i, int(props.deviceType), dozen, props.deviceName, local, family != UINT32_MAX, lacks });
                families.push_back(family);
            }
            GpuChoice choice = ChooseGpu(candidates, std::getenv("NFSMW_GPU"));
            fprintf(stderr, "[video] %s\n", GpuLogLine(candidates, choice).c_str());
            if (choice.pick == kNoGpu)
                return;
            s_physical = devices[choice.pick];
            s_queueFamily = families[choice.pick];
        }
    }

    const std::string& InitializeFailure() { return s_lastFailure; }

    bool Initialize()
    {
        if (const char* h = std::getenv("NFSMW_HEADLESS"); h && h[0] == '1')
            return false;
#if defined(__APPLE__) && TARGET_OS_IOS
        // MoltenVK encodes Metal at vkQueueSubmit on the submitting thread,
        // the command processor: ~2 ms a frame on an iPad Pro M2 (127 ms/s
        // in the scripted race), more in heavy scenes, and an iPhone has
        // two performance cores for the CP and the game. Asynchronous
        // submits encode on MoltenVK's own queue instead (1 ms/s left on the
        // CP; the same frames, screenshots alike). Read when MoltenVK first
        // loads its configuration, so before any Vulkan call;
        // MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS=1 turns it back.
        setenv("MVK_CONFIG_SYNCHRONOUS_QUEUE_SUBMITS", "0", 0);
#endif
#ifdef __APPLE__
        // SpeedBreaker.app (scripts/macos/make_app.py) carries MoltenVK and
        // its manifest: the Vulkan loader uses only that driver, not one a
        // Homebrew install also has (two MoltenVKs, the system's chosen).
        // VK_DRIVER_FILES or VK_ICD_FILENAMES set by hand still win.
        if (!std::getenv("VK_DRIVER_FILES") && !std::getenv("VK_ICD_FILENAMES"))
            if (const char* base = SDL_GetBasePath())
            {
                std::string manifest = std::string(base) + "vulkan/icd.d/MoltenVK_icd.json";
                std::error_code ec;
                if (std::filesystem::exists(manifest, ec))
                    setenv("VK_DRIVER_FILES", manifest.c_str(), 1);
            }
#endif
        if (!SDL_Init(SDL_INIT_VIDEO))
        {
            fprintf(stderr, "[video] SDL_Init: %s\n", SDL_GetError());
            return false;
        }
        SDL_AddEventWatch(OnAppEvent, nullptr);
        hid::Initialize();
        // The size it had last time (NFSMW_WINDOW=<width>x<height> overrides).
        int windowW = settings::GetInt(settings::Id::WindowWidth), windowH = settings::GetInt(settings::Id::WindowHeight);
        s_gameMode = DetectGameMode();
        const bool startFullscreen = s_fullscreen.Launch(settings::GetBool(settings::Id::Fullscreen), FullscreenLocked());
        s_vsync = settings::GetBool(settings::Id::VSync);
        s_hdrSetting = kHdrOffered && settings::GetBool(settings::Id::Hdr);
        s_hdrFormat = settings::GetInt(settings::Id::HdrFormat);
        s_hdrStrength = std::clamp(settings::GetInt(settings::Id::HdrStrength), 2, 4);
        s_hdrPaperWhite = PaperWhiteSetting();
#if defined(__APPLE__) && TARGET_OS_IOS
        // Always fullscreen there (FullscreenLocked), which hides the status
        // bar over the picture. SDL then also defers every screen edge's
        // system gestures, so going home would take two swipes: "0" keeps
        // the one swipe the windowed app had. ("2" defers them, if touch
        // players leave the game by accident.)
        SDL_SetHint(SDL_HINT_IOS_HIDE_HOME_INDICATOR, "0");
        // On iPhone, landscape only to SDL too: else it turns its view
        // portrait when a keyboard shows or hides (ios_ui.h).
        platform::ios::PrepareOrientation();
#endif
        s_window = SDL_CreateWindow(SB_APP_NAME, windowW, windowH,
            SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | (startFullscreen ? SDL_WINDOW_FULLSCREEN : 0));
        if (!s_window)
        {
            fprintf(stderr, "[video] SDL_CreateWindow: %s\n", SDL_GetError());
            return false;
        }
#if defined(__APPLE__) && !TARGET_OS_IOS
        // The title bar over the picture (platform/macos_window.h); a window
        // made fullscreen gets it when it leaves fullscreen.
        platform::macos::ConfigureWindow(s_window, !startFullscreen);
#endif
#if defined(__APPLE__) && TARGET_OS_IOS
        platform::ios::WatchKeyboards(s_window);
#endif

#ifdef __ANDROID__
        // Before the first Vulkan call: the system's driver, or the player's own (video/gpu_driver.h).
        video::driver::Open();
#endif
        Uint32 extCount = 0;
        const char* const* sdlExts = SDL_Vulkan_GetInstanceExtensions(&extCount);
        std::vector<const char*> exts(sdlExts, sdlExts + extCount);
        exts.push_back(VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
        // Portability enumeration is the Vulkan loader's (it lists MoltenVK
        // on macOS only when asked). iOS links MoltenVK itself, without a
        // loader, and MoltenVK doesn't offer it: ask only when it's there.
        uint32_t available = 0;
        vkEnumerateInstanceExtensionProperties(nullptr, &available, nullptr);
        std::vector<VkExtensionProperties> instanceExts(available);
        vkEnumerateInstanceExtensionProperties(nullptr, &available, instanceExts.data());
        bool portability = false;
        for (const VkExtensionProperties& e : instanceExts)
            portability |= strcmp(e.extensionName, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0;
        if (portability)
            exts.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);
        if (kHdrOffered)
            for (const VkExtensionProperties& e : instanceExts)
                if (strcmp(e.extensionName, VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME) == 0)
                {
                    if (std::find(exts.begin(), exts.end(), VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME) == exts.end())
                        exts.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
                    s_swapchainColorspaceExt = true;
                }

        // NFSMW_VALIDATION=1 (testing, env.txt): Khronos' validation layer, where the app carries it (only a test
        // build has libVkLayer_khronos_validation.so among its libraries): its errors and warnings in the log, [vvl].
        const char* const validationLayer = "VK_LAYER_KHRONOS_validation";
        bool validation = false;
        if (const char* v = std::getenv("NFSMW_VALIDATION"); v && v[0] == '1')
        {
            uint32_t layerCount = 0;
            vkEnumerateInstanceLayerProperties(&layerCount, nullptr);
            std::vector<VkLayerProperties> layerList(layerCount);
            vkEnumerateInstanceLayerProperties(&layerCount, layerList.data());
            validation = std::any_of(layerList.begin(), layerList.end(),
                [&](const VkLayerProperties& l) { return strcmp(l.layerName, validationLayer) == 0; });
            if (validation)
                exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
            fprintf(stderr, "[video] validation (NFSMW_VALIDATION): %s\n", validation ? "on" : "the layer isn't there: off");
        }

        VkApplicationInfo app{ VK_STRUCTURE_TYPE_APPLICATION_INFO };
        app.pApplicationName = SB_APP_NAME;
        app.apiVersion = s_appApi;
        if (s_vulkan11Test)
            fprintf(stderr, "[video] NFSMW_VULKAN_1_1=1: Vulkan 1.1 asked for (a test: the device used as a 1.1 driver is)\n");
        VkInstanceCreateInfo ici{ VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
        ici.flags = portability ? VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR : 0;
        ici.pApplicationInfo = &app;
        ici.enabledExtensionCount = uint32_t(exts.size());
        ici.ppEnabledExtensionNames = exts.data();
        ici.enabledLayerCount = validation ? 1 : 0;
        ici.ppEnabledLayerNames = validation ? &validationLayer : nullptr;
        if (!Check(vkCreateInstance(&ici, nullptr, &s_instance), "vkCreateInstance"))
        {
#ifdef __ANDROID__
            video::driver::Failed("vkCreateInstance");  // (the player's: the app starts again on the system's)
#endif
            return false;
        }
        if (validation)
        {
            auto create = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(s_instance, "vkCreateDebugUtilsMessengerEXT");
            VkDebugUtilsMessengerCreateInfoEXT mci{ VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT };
            mci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            mci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
            mci.pfnUserCallback = ValidationMessage;
            VkDebugUtilsMessengerEXT messenger = VK_NULL_HANDLE;  // (kept for the session)
            if (!create || create(s_instance, &mci, nullptr, &messenger) != VK_SUCCESS)
                fprintf(stderr, "[video] validation: no messenger (its messages go to the system log)\n");
        }
#ifdef __ANDROID__
        if (!video::driver::CreateSurface(s_window, s_instance, &s_surface))
#else
        if (!SDL_Vulkan_CreateSurface(s_window, s_instance, nullptr, &s_surface))
#endif
        {
            fprintf(stderr, "[video] SDL_Vulkan_CreateSurface: %s\n", SDL_GetError());
            return false;
        }
#if defined(__APPLE__) && TARGET_OS_IOS
        // Before the first swapchain: MoltenVK's surface extent follows the
        // layer's contentsScale.
        s_presentScale = WantedPresentScale();
        if (s_presentScale < 1.0f)
        {
            if (platform::ios::SetDrawableScale(s_window, s_presentScale))
                s_viewScaled = true;
            else
                fprintf(stderr, "[video] present scale: no Metal view to scale; full size\n");
        }
#endif

        uint32_t count = 0;
        vkEnumeratePhysicalDevices(s_instance, &count, nullptr);
        std::vector<VkPhysicalDevice> devices(count);
        vkEnumeratePhysicalDevices(s_instance, &count, devices.data());
        devices.resize(count);
        ChooseDevice(devices);
        if (!s_physical)
        {
#ifdef __ANDROID__
            video::driver::Failed("finding a device that can present to the window");
#endif
            fprintf(stderr, "[video] no Vulkan device can present to the window\n");
            s_lastFailure = "no Vulkan device can show pictures in the window";
            return false;
        }
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(s_physical, &props);
#ifdef _WIN32
        const bool integratedGpuDefaults = IntegratedGpuDefaults(props);  // before anything reads those settings
#endif
#ifdef __ANDROID__
        // The port's low-end mode (Auto: a Mali GPU; measured on a Mali-G57 MC2): anti-aliasing off and 2x
        // anisotropic filtering by default (settings.toml wins); Internal Resolution Auto at 1x (renderer).
        port::NoteGpu(props.deviceName);
        if (port::LowEndActive())
        {
            const std::string why = std::format("the low-end mode, {}", props.deviceName);
            settings::SetDeviceDefault(settings::Id::AntiAliasing, 0, why);
            settings::SetDeviceDefault(settings::Id::Anisotropy, 2, why);
            // Bilinear scaling to the screen: bicubic's taps over a 1640x720 screen were ~9 ms of a Mali-G52's frame
            // (NFSMW_GPU_TIMING's post-processing time, racing).
            settings::SetDeviceDefault(settings::Id::Scaling, double(int(settings::ScalingMode::Linear)), why);
            // Once, also where settings.toml already holds the filter (an install from before): the player can
            // choose bicubic again.
            if (port::LowEndChosen() && !port::P().lowEndLinearApplied)
            {
                settings::Set(settings::Id::Scaling, double(int(settings::ScalingMode::Linear)));
                port::P().lowEndLinearApplied = true;
                port::SavePrefs();
                fprintf(stderr, "[port] low-end mode: bilinear scaling to the screen (once)\n");
            }
        }
#endif

        // The renderer draws with dynamic rendering (or, where the device
        // lacks it, render passes: gpu/render_pass_fallback.h), and imports
        // guest memory as a buffer where the device can (host-memory import;
        // Turnip, the Steam Frame's driver, can't: the renderer's GPU copy
        // instead).
        std::string renderPassesWhy;
        const bool renderPasses = rpfb::Wanted(s_physical, &renderPassesWhy);
        if (renderPasses)
            fprintf(stderr, "[video] render passes in place of dynamic rendering: %s\n", renderPassesWhy.c_str());
        std::vector<const char*> devExts(std::begin(kNeededDeviceExtensions), std::end(kNeededDeviceExtensions));
        if (!renderPasses)
            devExts.insert(devExts.end(), std::begin(kDynamicRenderingExtensions), std::end(kDynamicRenderingExtensions));
        const bool pushExt = pushfb::WantExtension(s_physical);
        if (pushExt)
            devExts.push_back(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME);
        uint32_t extAvail = 0;
        vkEnumerateDeviceExtensionProperties(s_physical, nullptr, &extAvail, nullptr);
        std::vector<VkExtensionProperties> avail(extAvail);
        vkEnumerateDeviceExtensionProperties(s_physical, nullptr, &extAvail, avail.data());
        bool presentId = false, presentWait = false, hostImport = false, shadingRate = false, displayTiming = false;
        bool pciBusInfo = false;  // (a property query only: not enabled)
        bool hdrMetadata = false;
        for (auto& e : avail)
        {
            pciBusInfo |= strcmp(e.extensionName, VK_EXT_PCI_BUS_INFO_EXTENSION_NAME) == 0;
            displayTiming |= strcmp(e.extensionName, VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME) == 0;
            if (strcmp(e.extensionName, "VK_KHR_portability_subset") == 0)
                devExts.push_back("VK_KHR_portability_subset");
            hostImport |= strcmp(e.extensionName, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME) == 0;
            shadingRate |= strcmp(e.extensionName, VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME) == 0;
            presentId |= strcmp(e.extensionName, VK_KHR_PRESENT_ID_EXTENSION_NAME) == 0;
            presentWait |= strcmp(e.extensionName, VK_KHR_PRESENT_WAIT_EXTENSION_NAME) == 0;
            hdrMetadata |= kHdrOffered && strcmp(e.extensionName, VK_EXT_HDR_METADATA_EXTENSION_NAME) == 0;
        }
        s_hdrMetadataExt = hdrMetadata;
        if (hdrMetadata)
            devExts.push_back(VK_EXT_HDR_METADATA_EXTENSION_NAME);
        // An image's list of view formats (VkImageFormatListCreateInfo, the renderer's mutable-format images): core in
        // Vulkan 1.2; before, only with VK_KHR_image_format_list enabled, and left out of the image where the device
        // hasn't it (a hint only).
        bool imageFormatList = UsableApi(props.apiVersion) >= VK_API_VERSION_1_2;
        if (!imageFormatList)
            for (auto& e : avail)
                if (strcmp(e.extensionName, VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME) == 0)
                {
                    imageFormatList = true;
                    devExts.push_back(VK_KHR_IMAGE_FORMAT_LIST_EXTENSION_NAME);
                    break;
                }
#ifdef __ANDROID__
        // nfsc-gpu6: the Qualcomm extensions the device lists (once, for the log); NFSMW_TILE_PROPS=1 enables
        // VK_QCOM_tile_properties (a query only) for the renderer's tile sizes.
        bool tileProps = false;
        {
            std::string qcom;
            for (auto& e : avail)
                if (strstr(e.extensionName, "QCOM") || strstr(e.extensionName, "qcom"))
                    qcom += std::string(qcom.empty() ? "" : " ") + e.extensionName;
            if (!qcom.empty())
                fprintf(stderr, "[video] Qualcomm extensions: %s\n", qcom.c_str());
            const char* v = std::getenv("NFSMW_TILE_PROPS");
            tileProps = v && v[0] == '1' && qcom.find(VK_QCOM_TILE_PROPERTIES_EXTENSION_NAME) != std::string::npos && !renderPasses;
            if (tileProps)
                devExts.push_back(VK_QCOM_TILE_PROPERTIES_EXTENSION_NAME);
        }
        VkPhysicalDeviceTilePropertiesFeaturesQCOM tilePropsFeatures{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TILE_PROPERTIES_FEATURES_QCOM };
        tilePropsFeatures.tileProperties = VK_TRUE;
#endif
        // NFSMW_PIPE_STATS=1 (measurement): the driver's statistics of each game pipeline (instructions, registers)
        // in the log, where the device has VK_KHR_pipeline_executable_properties (gpu/renderer.cpp).
        VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pipeStats{
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR };
        if (const char* v = std::getenv("NFSMW_PIPE_STATS"); v && v[0] == '1')
        {
            bool has = false;
            for (auto& e : avail)
                has |= strcmp(e.extensionName, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME) == 0;
            if (has)
            {
                VkPhysicalDeviceFeatures2 features2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
                features2.pNext = &pipeStats;
                vkGetPhysicalDeviceFeatures2(s_physical, &features2);
                pipeStats.pNext = nullptr;
            }
            if (pipeStats.pipelineExecutableInfo)
                devExts.push_back(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
            fprintf(stderr, "[video] pipeline statistics (NFSMW_PIPE_STATS): %s\n",
                pipeStats.pipelineExecutableInfo ? "on" : has ? "the device has the extension without the feature" : "the device hasn't the extension");
        }
        // Present timing (the guest vblank lock), where the device has it.
        // NFSMW_PRESENT_TIMING=0 leaves it off, should a driver object to the
        // waits beside presents: no lock, and no repeat counts.
        const char* timing = std::getenv("NFSMW_PRESENT_TIMING");
        const bool timingOff = timing && timing[0] == '0';
        VkPhysicalDevicePresentIdFeaturesKHR presentIdFeatures{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR };
        VkPhysicalDevicePresentWaitFeaturesKHR presentWaitFeatures{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR };
        if (presentId && presentWait && !timingOff)
        {
            presentIdFeatures.pNext = &presentWaitFeatures;
            VkPhysicalDeviceFeatures2 features2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
            features2.pNext = &presentIdFeatures;
            vkGetPhysicalDeviceFeatures2(s_physical, &features2);
            s_presentTiming = presentIdFeatures.presentId && presentWaitFeatures.presentWait;
        }
        if (hostImport)
            devExts.push_back(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
        // NFSMW_SHADING_RATE=<w>x<h>: an experiment (presenter.h).
        uint32_t rateW = 0, rateH = 0;
        VkPhysicalDeviceFragmentShadingRateFeaturesKHR rateFeatures{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_FEATURES_KHR };
        if (const char* v = std::getenv("NFSMW_SHADING_RATE"); v && shadingRate && sscanf(v, "%ux%u", &rateW, &rateH) == 2)
        {
            VkPhysicalDeviceFeatures2 features2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
            features2.pNext = &rateFeatures;
            vkGetPhysicalDeviceFeatures2(s_physical, &features2);
            if (rateFeatures.pipelineFragmentShadingRate)
            {
                rateFeatures = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FRAGMENT_SHADING_RATE_FEATURES_KHR };
                rateFeatures.pipelineFragmentShadingRate = VK_TRUE;
                devExts.push_back(VK_KHR_FRAGMENT_SHADING_RATE_EXTENSION_NAME);
                fprintf(stderr, "[video] shading rate %ux%u for the game's draws (NFSMW_SHADING_RATE, an experiment)\n", rateW, rateH);
            }
            else
                rateW = rateH = 0;
        }
        else
            rateW = rateH = 0;
        if (s_presentTiming)
        {
            devExts.push_back(VK_KHR_PRESENT_ID_EXTENSION_NAME);
            devExts.push_back(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
        }
#if defined(__APPLE__) && !TARGET_OS_IOS
        {
            // Frames shown at a time need the watchdog, which needs the
            // present waiter (VK_KHR_present_wait).
            const char* v = std::getenv("NFSMW_PRESENT_AT");
            const double ms = v ? std::atof(v) : double(kShowAfterVblankNs) / 1e6;
            s_showAfterVblankNs = int64_t(std::clamp(ms, 0.0, 100.0) * 1e6);
            s_schedule = PresentSchedule(!v ? PresentSchedule::Mode::Auto : s_showAfterVblankNs > 0 ? PresentSchedule::Mode::On
                                                                                                   : PresentSchedule::Mode::Off);
            // Auto, on a display that isn't a 120 Hz one at launch (a 60 Hz
            // monitor, the macOS 15 VM): the extension isn't even enabled, so
            // the session's device and presents are v0.1.3's (it isn't asked
            // for again should the window move to a 120 Hz display later).
            const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(s_window));
            PresentSchedule launch;
            launch.SetDisplayHz(mode ? mode->refresh_rate : 0.0f);
            const bool mayShowAtTime = s_schedule.GetMode() == PresentSchedule::Mode::On ||
                (s_schedule.GetMode() == PresentSchedule::Mode::Auto && launch.FastDisplay());
            s_displayTiming = displayTiming && s_presentTiming && (mayShowAtTime || std::getenv("NFSMW_VBLANK_LOG"));
        }
#endif
        if (s_displayTiming)
            devExts.push_back(VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME);
#ifdef __ANDROID__
        s_androidTiming = !s_presentTiming && displayTiming && !timingOff;
        if (s_androidTiming)
            devExts.push_back(VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME);
#endif

        const float priorities[2] = { 1.0f, 1.0f };
        VkDeviceQueueCreateInfo qci{ VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
        qci.queueFamilyIndex = s_queueFamily;
        qci.queueCount = 1;
        qci.pQueuePriorities = priorities;
#ifdef __ANDROID__
        {
            uint32_t familyCount = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(s_physical, &familyCount, nullptr);
            std::vector<VkQueueFamilyProperties> families(familyCount);
            vkGetPhysicalDeviceQueueFamilyProperties(s_physical, &familyCount, families.data());
            // By default with Qualcomm's own driver only (the Adreno's: measured on the Galaxy S25 Ultra, 2026-11-27);
            // on a Mali the game's frames were the same and the pictures on screen a little less even. NFSC_PRESENT_QUEUE
            // set (1, 0 or alt:<s>) decides anywhere.
            bool qcom = false;
            {
                VkPhysicalDeviceProperties base{};
                vkGetPhysicalDeviceProperties(s_physical, &base);
                if (UsableApi(base.apiVersion) >= VK_API_VERSION_1_2)
                {
                    VkPhysicalDeviceDriverProperties driver{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
                    VkPhysicalDeviceProperties2 props2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
                    props2.pNext = &driver;
                    vkGetPhysicalDeviceProperties2(s_physical, &props2);
                    qcom = driver.driverID == VK_DRIVER_ID_QUALCOMM_PROPRIETARY;
                }
            }
            const char* v = std::getenv("NFSC_PRESENT_QUEUE");
            // Off by default again (the owner, 2026-11-27, after playing it: the game waiting for its picture's submit
            // took the command processor from ~11 to ~19.5 ms a frame with generated pictures); NFSC_PRESENT_QUEUE=1 for it.
            (void)qcom;
            const bool wanted = v ? v[0] != '0' : false;
            if (s_queueFamily < familyCount && families[s_queueFamily].queueCount >= 2 && wanted)
                qci.queueCount = 2;
            fprintf(stderr, "[video] queue family %u: %u queues; presents on %s\n", s_queueFamily,
                s_queueFamily < familyCount ? families[s_queueFamily].queueCount : 0,
                qci.queueCount == 2 ? "a queue of their own, from a thread of their own (the game waits for its picture's submit)"
                                    : "the shared queue");
        }
#endif
        VkPhysicalDeviceFeatures supported;
        vkGetPhysicalDeviceFeatures(s_physical, &supported);
        VkPhysicalDeviceFeatures features{};
        features.vertexPipelineStoresAndAtomics = supported.vertexPipelineStoresAndAtomics;
        features.fragmentStoresAndAtomics = supported.fragmentStoresAndAtomics;
        features.independentBlend = supported.independentBlend;
        features.dualSrcBlend = supported.dualSrcBlend;
        features.depthClamp = supported.depthClamp;
        features.samplerAnisotropy = supported.samplerAnisotropy;
        features.textureCompressionBC = supported.textureCompressionBC;
        features.shaderInt16 = supported.shaderInt16;
        // NFSMW_ROBUST=1 (Android: Settings > System > Diagnostics): reads past a buffer give 0 and writes there are
        // dropped (a GPU that hangs on a stray index into guest memory: Adreno), at some cost.
        if (const char* v = std::getenv("NFSMW_ROBUST"); v && v[0] == '1')
        {
            features.robustBufferAccess = supported.robustBufferAccess;
            fprintf(stderr, "[video] robust buffer access %s (NFSMW_ROBUST)\n", supported.robustBufferAccess ? "on" : "not supported");
        }
        VkPhysicalDeviceDynamicRenderingFeaturesKHR dynamicRendering{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES_KHR };
        dynamicRendering.dynamicRendering = VK_TRUE;
        if (s_presentTiming)
            dynamicRendering.pNext = &presentIdFeatures;  // and presentWaitFeatures
        // (With render passes the extension isn't enabled: its features aren't asked for either.)
        void* const firstFeatures = renderPasses ? dynamicRendering.pNext : &dynamicRendering;
        // NFSMW_OCCLUSION (=1 on, anything else off): count the game's
        // occlusion queries on the GPU (presenter.h), which the sun's glare
        // fades by. On by default on Apple, Linux and Windows, for every GPU
        // there. Checked on MoltenVK (an M4 Max), RADV (the Steam Machine),
        // Turnip (the Steam Frame) and Intel's Windows driver (a UHD 620: the
        // sun's counts as the Mac's in the same view, the glare drawn; +0.2
        // fps in 3 of 3 runs, GPU-bound), the cost within noise everywhere;
        // NVIDIA's drivers and AMD's on Windows are on unchecked: precise
        // occlusion queries are core Vulkan, and without them the glare never
        // shows. Needs precise occlusion queries (counting, not boolean);
        // host query reset (core 1.2) is optional. Off, the device is created
        // exactly as without it.
#if defined(__APPLE__) || defined(__linux__) || defined(_WIN32)
        constexpr bool kOcclusionByDefault = true;
#else
        constexpr bool kOcclusionByDefault = false;
#endif
        static const bool occlusion = [] { const char* v = std::getenv("NFSMW_OCCLUSION"); return v ? strcmp(v, "1") == 0 : kOcclusionByDefault; }();
        bool occlusionCounting = false;
        VkPhysicalDeviceHostQueryResetFeatures hostQueryReset{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_HOST_QUERY_RESET_FEATURES };
        if (occlusion)
        {
            occlusionCounting = supported.occlusionQueryPrecise;
            if (occlusionCounting && UsableApi(props.apiVersion) >= VK_API_VERSION_1_2)
            {
                VkPhysicalDeviceFeatures2 features2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
                features2.pNext = &hostQueryReset;
                vkGetPhysicalDeviceFeatures2(s_physical, &features2);
            }
            hostQueryReset.pNext = nullptr;
            hostQueryReset.hostQueryReset = occlusionCounting && hostQueryReset.hostQueryReset;
            features.occlusionQueryPrecise = occlusionCounting ? VK_TRUE : VK_FALSE;
            if (occlusionCounting)
                fprintf(stderr, "[video] occlusion queries counted on the GPU (NFSMW_OCCLUSION=0 turns it off; host query reset: %s)\n",
                    hostQueryReset.hostQueryReset ? "yes" : "no, reset in command buffers");
            else
                fprintf(stderr, "[video] NFSMW_OCCLUSION=1, but this device has no precise occlusion queries: not counted (zero samples, as without it)\n");
        }

        VkDeviceCreateInfo dci{ VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
        dci.pNext = firstFeatures;
        if (rateW)
        {
            rateFeatures.pNext = firstFeatures;
            dci.pNext = &rateFeatures;
        }
        if (hostQueryReset.hostQueryReset)
        {
            hostQueryReset.pNext = const_cast<void*>(dci.pNext);
            dci.pNext = &hostQueryReset;
        }
        if (pipeStats.pipelineExecutableInfo)
        {
            pipeStats.pNext = const_cast<void*>(dci.pNext);
            dci.pNext = &pipeStats;
        }
#ifdef __ANDROID__
        if (tileProps)
        {
            tilePropsFeatures.pNext = const_cast<void*>(dci.pNext);
            dci.pNext = &tilePropsFeatures;
        }
#endif
        dci.pEnabledFeatures = &features;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        dci.enabledExtensionCount = uint32_t(devExts.size());
        dci.ppEnabledExtensionNames = devExts.data();
        // NFSMW_TEST_DEVICE_FAIL=1 (testing, env.txt): vkCreateDevice taken as failed with -7 (an extension missing),
        // without calling it: the message a player then sees (main.cpp).
        const char* failTest = std::getenv("NFSMW_TEST_DEVICE_FAIL");
        if (!Check(failTest && failTest[0] == '1' ? VK_ERROR_EXTENSION_NOT_PRESENT : vkCreateDevice(s_physical, &dci, nullptr, &s_device),
                "vkCreateDevice"))
        {
#ifdef __ANDROID__
            video::driver::Failed("vkCreateDevice");
#endif
            return false;
        }
#ifdef __ANDROID__
        video::driver::DeviceMade(s_physical, UsableApi(props.apiVersion));  // (the driver in use, in the log)
#endif
        vkGetDeviceQueue(s_device, s_queueFamily, 0, &s_queue);
#ifdef __ANDROID__
        if (qci.queueCount == 2)
            vkGetDeviceQueue(s_device, s_queueFamily, 1, &s_presentQueue);
#endif
        pushfb::SetDevice(s_device, pushExt);
        rpfb::SetDevice(s_device, renderPasses);
        gpu::renderer::SetShaderTarget(UsableApi(props.apiVersion));
        if (s_hdrMetadataExt)
            s_setHdrMetadata = reinterpret_cast<PFN_vkSetHdrMetadataEXT>(vkGetDeviceProcAddr(s_device, "vkSetHdrMetadataEXT"));
        if (!s_setHdrMetadata)
            s_hdrMetadataExt = false;
        if (s_presentTiming)
            s_waitForPresent = (PFN_vkWaitForPresentKHR)vkGetDeviceProcAddr(s_device, "vkWaitForPresentKHR");
        s_presentTiming = s_waitForPresent != nullptr;
#if defined(__APPLE__) && !TARGET_OS_IOS
        // No frame is shown at a time without the driver's reports and the
        // present waiter that reads them (the watchdog).
        if (s_displayTiming && s_presentTiming)
            s_pastTiming = (PFN_vkGetPastPresentationTimingGOOGLE)vkGetDeviceProcAddr(s_device, "vkGetPastPresentationTimingGOOGLE");
        if (!s_pastTiming)
            s_displayTiming = false;
#endif
#ifdef __ANDROID__
        if (s_androidTiming)
        {
            s_pastTiming = (PFN_vkGetPastPresentationTimingGOOGLE)vkGetDeviceProcAddr(s_device, "vkGetPastPresentationTimingGOOGLE");
            s_refreshCycle = (PFN_vkGetRefreshCycleDurationGOOGLE)vkGetDeviceProcAddr(s_device, "vkGetRefreshCycleDurationGOOGLE");
            s_androidTiming = s_pastTiming != nullptr;
            fprintf(stderr, "[vblank] %s\n", s_androidTiming ? "presents are timed (VK_GOOGLE_display_timing, Android: the driver's reports)"
                                                            : "VK_GOOGLE_display_timing listed but not usable");
        }
        else if (!s_presentTiming)
            fprintf(stderr, "[vblank] no VK_GOOGLE_display_timing on this device%s\n", timingOff ? " (NFSMW_PRESENT_TIMING=0)" : "");
#endif
#ifdef __ANDROID__
        if (s_presentTiming || s_androidTiming)  // (Android: the driver's reports, ReadAndroidTimings)
#else
        if (s_presentTiming)
#endif
        {
            if (const char* path = std::getenv("NFSMW_VBLANK_LOG"))
                if ((s_timingLog = fopen(path, "w")))
                {
                    fprintf(s_timingLog, "id,vblank,presented,on_screen,timed,fit_valid,period_ns,grid_ns,rms_ns,ready,multiple,between,desired,made,steps,paced\n");
#if defined(__APPLE__) && !TARGET_OS_IOS
                    if (s_pastTiming && (s_actualLog = fopen((std::string(path) + ".actual.csv").c_str(), "w")))
                        fprintf(s_actualLog, "# steady_ns %lld uptime_raw_ns %llu\nid,actual_ns\n", (long long)NowNs(),
                            (unsigned long long)clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
#endif
                }
            std::thread(PresentWaiter).detach();
        }
#if defined(__APPLE__) && !TARGET_OS_IOS
        if (s_displayTiming && s_showAfterVblankNs > 0 && s_schedule.GetMode() != PresentSchedule::Mode::Off)
            fprintf(stderr, "[vblank] new frames shown %.2f ms after their vblank %s (VK_GOOGLE_display_timing, watched; "
                "NFSMW_PRESENT_AT=0: never)\n", double(s_showAfterVblankNs) / 1e6, s_schedule.GetMode() == PresentSchedule::Mode::On
                    ? "on any display (NFSMW_PRESENT_AT)" : "on a 120 Hz display the vblank isn't locked to");
        else if (s_schedule.GetMode() == PresentSchedule::Mode::Auto)
            fprintf(stderr, "[vblank] new frames shown when ready: not a 120 Hz display at launch, or no VK_GOOGLE_display_timing (not used)\n");
#endif
#ifdef __ANDROID__
        if (!s_androidTiming)  // (else said above: the driver's reports time them)
#endif
        fprintf(stderr, "[vblank] %s\n", s_presentTiming ? "presents are timed (VK_KHR_present_wait)"
            : timingOff ? "presents aren't timed (NFSMW_PRESENT_TIMING=0): the guest vblank can't lock to the display"
            : "no present timing (VK_KHR_present_wait) on this device: the guest vblank can't lock to the display");
#ifdef _WIN32
        // Which of the two the device has (NVIDIA's Windows driver is
        // expected to have both, Intel's 101.2135 has neither).
        s_timingText = std::format("VK_KHR_present_id {}, VK_KHR_present_wait {}{}", presentId ? "yes" : "no",
            presentWait ? "yes" : "no", s_presentTiming ? ": presents timed" : timingOff ? ": not used (NFSMW_PRESENT_TIMING=0)"
                : presentId && presentWait ? ": listed, but not usable" : ": presents not timed");
        fprintf(stderr, "[vblank] %s on %s\n", s_timingText.c_str(), props.deviceName);
#endif

        VkCommandPoolCreateInfo pci{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pci.queueFamilyIndex = s_queueFamily;
        vkCreateCommandPool(s_device, &pci, nullptr, &s_commandPool);
        for (Frame& f : s_frames)
        {
            VkCommandBufferAllocateInfo cai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
            cai.commandPool = s_commandPool;
            cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            cai.commandBufferCount = 1;
            vkAllocateCommandBuffers(s_device, &cai, &f.cmd);
            VkSemaphoreCreateInfo si{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
            vkCreateSemaphore(s_device, &si, nullptr, &f.imageAvailable);
            VkFenceCreateInfo fi{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
            fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            vkCreateFence(s_device, &fi, nullptr, &f.inFlight);
#ifdef __ANDROID__
            VkFenceCreateInfo ai{ VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
            vkCreateFence(s_device, &ai, nullptr, &f.acquired);
#endif
        }
        if (const char* v = std::getenv("NFSMW_GPU_TIMING"); v && v[0] == '1')
        {
            uint32_t familyCount = 0;
            vkGetPhysicalDeviceQueueFamilyProperties(s_physical, &familyCount, nullptr);
            std::vector<VkQueueFamilyProperties> families(familyCount);
            vkGetPhysicalDeviceQueueFamilyProperties(s_physical, &familyCount, families.data());
            VkQueryPoolCreateInfo qpci{ VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO };
            qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
            qpci.queryCount = FRAMES_IN_FLIGHT * 3;
            if (families[s_queueFamily].timestampValidBits == 0 ||
                vkCreateQueryPool(s_device, &qpci, nullptr, &s_timestamps) != VK_SUCCESS)
                s_timestamps = VK_NULL_HANDLE;
            s_timestampPeriod = props.limits.timestampPeriod;
        }
        CreateSwapchain();
        s_context = { s_instance, s_physical, s_device, s_queueFamily, s_queue, &s_queueMutex,
            hostImport ? (PFN_vkGetMemoryHostPointerPropertiesEXT)vkGetDeviceProcAddr(s_device, "vkGetMemoryHostPointerPropertiesEXT") : nullptr,
            renderPasses ? rpfb::CmdBeginRendering : (PFN_vkCmdBeginRenderingKHR)vkGetDeviceProcAddr(s_device, "vkCmdBeginRenderingKHR"),
            renderPasses ? rpfb::CmdEndRendering : (PFN_vkCmdEndRenderingKHR)vkGetDeviceProcAddr(s_device, "vkCmdEndRenderingKHR"), rateW, rateH,
            occlusionCounting,
            hostQueryReset.hostQueryReset ? (PFN_vkResetQueryPool)vkGetDeviceProcAddr(s_device, "vkResetQueryPool") : nullptr };
        s_context.apiVersion = UsableApi(props.apiVersion);
        s_context.imageFormatList = imageFormatList;
#ifdef _WIN32
        s_context.integratedGpuDefaults = integratedGpuDefaults;
#endif
#ifdef __ANDROID__
        if (tileProps)
            s_context.tileProperties = (PFN_vkGetDynamicRenderingTilePropertiesQCOM)vkGetDeviceProcAddr(s_device, "vkGetDynamicRenderingTilePropertiesQCOM");
#endif
        s_contextReady = true;
        s_settingsGeneration = settings::Generation();
        fprintf(stderr, "[video] %s, swapchain %ux%u%s\n", props.deviceName, s_swapExtent.width, s_swapExtent.height, GeometryNote().c_str());
#if defined(__APPLE__) && TARGET_OS_IOS
        if (s_presentScale < 1.0f)
        {
            int pw = 0, ph = 0;
            SDL_GetWindowSizeInPixels(s_window, &pw, &ph);
            fprintf(stderr, "[video] present scale %.3f (%s): drawables %ux%u for a %dx%d screen\n", s_presentScale,
                s_envPresentScale > 0.0f ? "NFSMW_PRESENT_SCALE" : "Screen Resolution", s_swapExtent.width, s_swapExtent.height, pw, ph);
        }
#endif
        {
            // What the game was given, against the monitor (Game Mode: the
            // screen is the size Steam's per-game Game Resolution sets).
            const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(s_window));
            auto [nativeW, nativeH] = NativeMonitorMode();
            fprintf(stderr, "[video] screen %dx%d%s, monitor %dx%d, %s\n", mode ? mode->w : 0, mode ? mode->h : 0,
                s_fullscreen.Window() ? " (fullscreen)" : "", nativeW, nativeH, s_gameMode ? "Game Mode (gamescope)" : "desktop");
            // For the logs' system summary and bug reports (report/system_info.cpp).
            {
                const char* type = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? "discrete"
                    : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? "integrated"
                    : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU ? "virtual"
                    : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? "software" : "other";
                std::string driver = std::format("driver version {:08X}", props.driverVersion);
                if (UsableApi(props.apiVersion) >= VK_API_VERSION_1_2)
                {
                    VkPhysicalDeviceDriverProperties driverProps{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
                    VkPhysicalDeviceProperties2 props2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
                    props2.pNext = &driverProps;
                    vkGetPhysicalDeviceProperties2(s_physical, &props2);
                    driver = std::format("{} {}", driverProps.driverName, driverProps.driverInfo);
                }
                // Issue #40: a discrete GPU's PCIe link (Linux: sysfs), which
                // bounds it when guest memory is in system memory (gpu/pcie_link.h).
                std::string link;
#if defined(__linux__) && !defined(__ANDROID__)
                if (pciBusInfo && props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU && props.apiVersion >= VK_API_VERSION_1_1)
                {
                    VkPhysicalDevicePCIBusInfoPropertiesEXT pci{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PCI_BUS_INFO_PROPERTIES_EXT };
                    VkPhysicalDeviceProperties2 props2{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 };
                    props2.pNext = &pci;
                    vkGetPhysicalDeviceProperties2(s_physical, &props2);
                    link = gpu::pcie::Describe(gpu::pcie::Read(gpu::pcie::SysfsDir(pci.pciDomain, pci.pciBus, pci.pciDevice, pci.pciFunction)));
                    if (!link.empty())
                        fprintf(stderr, "[video] PCIe link: %s\n", link.c_str());
                }
#else
                (void)pciBusInfo;
#endif
                uint32_t loader = VK_API_VERSION_1_0;
                vkEnumerateInstanceVersion(&loader);
                report::SetSystemItem("GPU", std::format("{} ({}, {:04x}:{:04x}), {}, Vulkan {}.{}.{} (loader {}.{}.{}){}",
                    props.deviceName, type, props.vendorID, props.deviceID, driver, VK_API_VERSION_MAJOR(props.apiVersion),
                    VK_API_VERSION_MINOR(props.apiVersion), VK_API_VERSION_PATCH(props.apiVersion), VK_API_VERSION_MAJOR(loader),
                    VK_API_VERSION_MINOR(loader), VK_API_VERSION_PATCH(loader), link.empty() ? std::string() : ", " + link));
                UpdateDisplayItem();
#ifdef _WIN32
                report::SetSystemItem("Present", s_presentText + "; " + s_timingText);
#endif
            }
            if (s_gameMode && mode && nativeW > 0 && int64_t(mode->w) * mode->h < int64_t(nativeW) * nativeH)
                s_resolutionHint = std::format("Steam gives this game {}x{} of your {}x{} display. For full sharpness, set this game's "
                    "Properties > General > Game Resolution to Native in Steam.", mode->w, mode->h, nativeW, nativeH);
        }
        s_uiReady = ui::Initialize(s_window, { s_instance, s_physical, s_device, s_queueFamily, s_queue, &s_queueMutex,
            UsableApi(props.apiVersion), TargetFormat() });
        if (!s_resolutionHint.empty())
        {
            fprintf(stderr, "[video] %s\n", s_resolutionHint.c_str());
            ui::Toast(s_resolutionHint, 15.0);
        }
        return true;
    }

    namespace
    {
        // The bug report's "Display" line: at start, and again with each
        // swapchain of a new size (it said what the window was at launch).
        void UpdateDisplayItem()
        {
            const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(s_window));
#if defined(__APPLE__) && !TARGET_OS_IOS
            s_displayHz = mode ? mode->refresh_rate : 0.0f;
            s_offeredHz.store(s_displayHz, std::memory_order_relaxed);
            {
                std::lock_guard lock(s_scheduleMutex);
                s_schedule.SetDisplayHz(s_displayHz);
            }
#endif
            UpdateRefreshMultiple(mode);
            static const std::pair<int, int> native = NativeMonitorMode();
            const auto [nativeW, nativeH] = native;
            int windowW = 0, windowH = 0;
            SDL_GetWindowSizeInPixels(s_window, &windowW, &windowH);
            const char* name = SDL_GetDisplayName(SDL_GetDisplayForWindow(s_window));
            report::SetSystemItem("Display", std::format("{} {}x{} at {:.2f} Hz{}; window {}x{} pixels{}, "
                "swapchain {}x{}, V-Sync {}; SDL video driver {}; {}", name ? name : "?", mode ? mode->w : 0, mode ? mode->h : 0,
                mode ? mode->refresh_rate : 0.0f, nativeW > 0 ? std::format(", monitor {}x{}", nativeW, nativeH) : std::string(),
                windowW, windowH, s_fullscreen.Window() ? " (fullscreen)" : "",
                s_swapExtent.width, s_swapExtent.height, s_vsync ? "on" : "off", SDL_GetCurrentVideoDriver(),
                s_gameMode ? "Game Mode (gamescope)" : "desktop"));
        }
    }

    void ReleaseFrontImage(VkImage image)
    {
        std::lock_guard use(s_frontUseMutex);
        std::lock_guard lock(s_pendingMutex);
        if (s_pendingImage == image)
        {
            s_pendingImage = VK_NULL_HANDLE;
            s_pendingNew = !s_pending.empty();
        }
        for (FloatFrame* f : { &s_pendingFloat, &s_betweenFloat, &s_lastFloat, &s_frameFloat })
            if (f->image == image)
                *f = {};
        if (s_betweenImage == image)
        {
            s_betweenImage = VK_NULL_HANDLE;
            s_betweenNew = false;
        }
        if (s_lastImage == image)
        {
            s_lastImage = VK_NULL_HANDLE;
            s_lastWidth = s_lastHeight = 0;
        }
    }

#ifdef __ANDROID__
    // port_look.h: the preview's test picture, as a front buffer would be.
    void SubmitPortPicture(std::vector<uint32_t> bgra, uint32_t width, uint32_t height)
    {
        if (!s_window || bgra.size() < size_t(width) * height)
            return;
        std::lock_guard lock(s_pendingMutex);
        s_pendingSeq = ++s_submitSeq;
        s_pending = std::move(bgra);
        s_pendingWidth = width;
        s_pendingHeight = height;
        s_pendingAspectW = s_pendingAspectH = 0;
        s_pendingNew = true;
        s_pendingVblank = s_guestVblank.load(std::memory_order_relaxed);
    }

    void ClearPortPicture() { s_clearPortPicture = true; }
#endif

    void SubmitFrontBuffer(const uint32_t fetch[6], uint32_t width, uint32_t height)
    {
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            fprintf(stderr, "[video] first front buffer: %ux%u, fetch %08X %08X %08X %08X %08X %08X, window %s\n",
                width, height, fetch[0], fetch[1], fetch[2], fetch[3], fetch[4], fetch[5], s_window ? "yes" : "no");
        }
        if (!s_window)
            return;
        bool tiled = (fetch[0] >> 31) & 1;
        uint32_t pitch = ((fetch[0] >> 22) & 0x1FF) << 5;  // texels, 32-aligned
        uint32_t format = fetch[1] & 0x3F;
        uint32_t endian = (fetch[1] >> 6) & 3;
        uint32_t swizzle = (fetch[3] >> 1) & 0xFFF;
        uint32_t base = fetch[1] & 0xFFFFF000;  // physical
        if (pitch == 0)
            pitch = (width + 31) & ~31u;

        const uint8_t* src = static_cast<const uint8_t*>(g_memory.Translate(vmem::Physical().Base() | (base & 0x1FFFFFFF)));
        std::vector<uint32_t> pixels(size_t(width) * height);
        for (uint32_t y = 0; y < height; y++)
        {
            for (uint32_t x = 0; x < width; x++)
            {
                uint32_t offset = tiled ? Tiled2D(x, y, pitch, 2) : (y * pitch + x) * 4;
                uint32_t raw;
                memcpy(&raw, src + offset, 4);
                // The GPU reads the little-endian word, applies the fetch
                // constant's endian swap, and x/y/z/w are then the low-to-high
                // components; the fetch swizzle picks R, G and B from them.
                uint32_t v = raw;
                switch (endian)
                {
                case 1: v = ((v << 8) & 0xFF00FF00u) | ((v >> 8) & 0x00FF00FFu); break;
                case 2: v = ByteSwap(v); break;
                case 3: v = (v >> 16) | (v << 16); break;
                default: break;
                }
                uint32_t comp[6];
                if (format == 54 || format == 7)  // 2_10_10_10 (optionally AS_16_16_16_16)
                {
                    comp[0] = ((v >> 0) & 0x3FF) >> 2;
                    comp[1] = ((v >> 10) & 0x3FF) >> 2;
                    comp[2] = ((v >> 20) & 0x3FF) >> 2;
                    comp[3] = (v >> 30) * 85;
                }
                else  // k_8_8_8_8
                {
                    for (int c = 0; c < 4; c++)
                        comp[c] = (v >> (8 * c)) & 0xFF;
                }
                comp[4] = 0;
                comp[5] = 255;
                auto pick = [&](uint32_t sel) { return comp[std::min(sel & 7, 5u)]; };
                uint32_t bgra = 0xFF000000u | (pick(swizzle) << 16) | (pick(swizzle >> 3) << 8) | pick(swizzle >> 6);
                pixels[size_t(y) * width + x] = bgra;
            }
        }
        // NFSMW_DUMP_FRAMES=<dir>: save every 60th front buffer as a PPM.
        static const char* dumpDir = std::getenv("NFSMW_DUMP_FRAMES");
        static uint32_t frameNumber = 0;
        if (dumpDir && (frameNumber++ % 60) == 0)
        {
            char path[512];
            snprintf(path, sizeof(path), "%s/frame_%05u.ppm", dumpDir, frameNumber - 1);
            if (FILE* f = fopen(path, "wb"))
            {
                fprintf(f, "P6\n%u %u\n255\n", width, height);
                for (uint32_t p : pixels)
                {
                    uint8_t rgb[3] = { uint8_t(p >> 16), uint8_t(p >> 8), uint8_t(p) };
                    fwrite(rgb, 1, 3, f);
                }
                fclose(f);
            }
        }

        std::lock_guard lock(s_pendingMutex);
        if (s_pendingNew)
            s_dropped++;
        s_pendingSeq = ++s_submitSeq;
        s_pending = std::move(pixels);
        s_pendingWidth = width;
        s_pendingHeight = height;
        s_pendingAspectW = s_pendingAspectH = 0;
        s_pendingNew = true;
        s_pendingVblank = s_guestVblank.load(std::memory_order_relaxed);
    }

    namespace
    {
        // NFSMW_WINDOW_AT=<s>:<w>x<h>,...: resize the window at those seconds
        // (NFSMW_UI_KEYS's clock), to test what follows the window's size,
        // such as the Auto internal resolution, without a person. A step of
        // <s>:full or <s>:windowed toggles fullscreen there instead (on
        // macOS a fullscreen Space, as the green button makes), as the system
        // would: the Fullscreen setting stays as it is.
        void ScriptedWindowSizes()
        {
            struct Step { double at; int w, h; };  // w -1: fullscreen, -2: windowed
            static std::vector<Step> steps = [] {
                std::vector<Step> out;
                const char* v = std::getenv("NFSMW_WINDOW_AT");
                for (const char* p = v; p && *p;)
                {
                    Step step{};
                    char word[16] = {};
                    if (sscanf(p, "%lf:%dx%d", &step.at, &step.w, &step.h) == 3 && step.w > 0 && step.h > 0)
                        out.push_back(step);
                    else if (sscanf(p, "%lf:%15[a-z]", &step.at, word) == 2 && (!strcmp(word, "full") || !strcmp(word, "windowed")))
                    {
                        step.w = word[0] == 'f' ? -1 : -2;
                        out.push_back(step);
                    }
                    p = strchr(p, ',');
                    p = p ? p + 1 : nullptr;
                }
                return out;
            }();
            static const auto start = std::chrono::steady_clock::now();
            static size_t next = 0;
            if (next >= steps.size() ||
                std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() < steps[next].at)
                return;
            const Step& step = steps[next++];
            if (step.w < 0)
            {
                fprintf(stderr, "[video] NFSMW_WINDOW_AT: %s\n", step.w == -1 ? "fullscreen" : "windowed");
                SDL_SetWindowFullscreen(s_window, step.w == -1);
                return;
            }
            fprintf(stderr, "[video] NFSMW_WINDOW_AT: window %dx%d\n", step.w, step.h);
            SDL_SetWindowSize(s_window, step.w, step.h);
        }
    }

    namespace
    {
        // SDL calls this as the app event happens (on iOS, on the main
        // thread inside SDL_PollEvent, in UIKit's scene callbacks): the GPU
        // must be idle before the callback returns, not at the next frame.
        // From "will resign active" (Control Center, a call, the app
        // switcher) to "did become active", not just while in the background:
        // the game stops as soon as it isn't the app in front. UIKit reports
        // each transition twice, so every case here is idempotent.
        bool SDLCALL OnAppEvent(void*, SDL_Event* e)
        {
            switch (e->type)
            {
            case SDL_EVENT_WILL_ENTER_BACKGROUND:
                SuspendGame();
                break;
            case SDL_EVENT_DID_ENTER_BACKGROUND:
                // Suspended already, unless "will resign active" never came:
                // Metal must be idle in the background either way.
                SuspendGame();
                [[fallthrough]];
            case SDL_EVENT_TERMINATING:
                // The system may end a background app without another word.
                if (settings::Dirty())
                    settings::Save();
                report::FlushLog();
                break;
            case SDL_EVENT_DID_ENTER_FOREGROUND:
                ResumeGame();
                break;
            default:
                // SDL_EVENT_WILL_ENTER_FOREGROUND among them: the app is
                // still inactive then.
                break;
            }
            return true;
        }

        // NFSMW_TEST_SUSPEND's app events, waiting for the main thread.
        std::mutex s_testEventsMutex;
        std::vector<uint32_t> s_testEvents;
        std::atomic<bool> s_testEventsWaiting{ false };  // so a frame without any takes no lock

        const char* AppEventName(uint32_t type)
        {
            switch (type)
            {
            case SDL_EVENT_WILL_ENTER_BACKGROUND:
                return "SDL_EVENT_WILL_ENTER_BACKGROUND";
            case SDL_EVENT_DID_ENTER_BACKGROUND:
                return "SDL_EVENT_DID_ENTER_BACKGROUND";
            case SDL_EVENT_WILL_ENTER_FOREGROUND:
                return "SDL_EVENT_WILL_ENTER_FOREGROUND";
            case SDL_EVENT_DID_ENTER_FOREGROUND:
                return "SDL_EVENT_DID_ENTER_FOREGROUND";
            case SDL_EVENT_TERMINATING:
                return "SDL_EVENT_TERMINATING";
            default:
                return "an unknown event";
            }
        }

        // First thing in a frame: the same handler, thread and place in the
        // frame as on iOS (inside SDL_PollEvent, before any of the frame's
        // work), and twice, as UIKit delivers them.
        void DeliverTestAppEvents()
        {
            if (!s_testEventsWaiting.exchange(false, std::memory_order_acquire))
                return;
            std::vector<uint32_t> events;
            {
                std::lock_guard lock(s_testEventsMutex);
                events.swap(s_testEvents);
            }
            static int delivered = 0;
            for (uint32_t type : events)
                for (int k = 0; k < 2; k++)
                {
                    fprintf(stderr, "[test] NFSMW_TEST_SUSPEND: deliver %s (#%d)\n", AppEventName(type), ++delivered);
                    SDL_Event e{};
                    e.type = type;
                    OnAppEvent(nullptr, &e);
                }
        }

        // What the game's clocks and counters stood at, for the [suspend]
        // lines. Only the thread that suspends and resumes the game uses
        // them (see SuspendGame).
        struct SuspendMarks
        {
            double session = 0;  // the log's clock (s)
            int64_t host = 0;    // steady clock (ns)
            int64_t guest = 0, timebase = 0, system = 0;
            uint64_t vblanks = 0, audioFrames = 0, timerFirings = 0;
        };
        SuspendMarks s_suspendedAt, s_resumedAt;
        bool s_auditPending = false;
        uint64_t s_auditEpoch = 0;  // the suspension before the resume the audit follows

        SuspendMarks TakeMarks()
        {
            SuspendMarks m;
            m.session = report::SessionSeconds();
            m.host = guesttime::RawNs();
            m.guest = guesttime::NowNs();
            m.timebase = guesttime::Timebase();
            m.system = guesttime::SystemTime100ns();
            m.vblanks = GuestVblanks();
            m.audioFrames = apu::RenderedFrames();
            m.timerFirings = dispatcher::TimerFirings();
            return m;
        }

        // Guest seconds since the session began: the log's clock less the
        // time spent suspended (guest = host - offset, or frozen).
        double GuestSessionSeconds(const SuspendMarks& m)
        {
            return m.session - double(m.host - m.guest) / 1e9;
        }
    }

    void WaitForeground(std::unique_lock<std::mutex>& queueLock)
    {
        s_foreground.wait(queueLock, [] { return !s_background.load(std::memory_order_relaxed); });
    }

    // NFSMW_TEST_SUSPEND_GPU_ONLY=1: hold only the GPU, as before the game's
    // clocks could stop (7303475): scripts/test_suspend.sh's red baseline, in
    // which the movie runs ahead after each resume.
    static bool SuspendGpuOnly()
    {
        static const bool only = [] {
            const char* v = std::getenv("NFSMW_TEST_SUSPEND_GPU_ONLY");
            return v && v[0] == '1';
        }();
        return only;
    }

    void SuspendGame()
    {
        if (s_window)
            s_swapPolicy.Suspended();
        // 1. Every guest clock stops at one instant. The game's threads, its
        // timers, the vblank and the audio cadence then park on their own:
        // nothing here waits for them.
        bool changed = !SuspendGpuOnly() && guesttime::Suspend();
        if (changed)
        {
            s_suspendedAt = TakeMarks();
            // 2. The output plays silence and keeps what is queued for the
            // resume. Now, not after the drain: nothing renders from here, so
            // a device still playing through it would empty the queue.
            apu::SuspendOutput();
        }
        // 3. Then no GPU work may start (Metal refuses it from an inactive
        // app). What was submitted finishes, its completions running their
        // guest callbacks at the frozen time.
        {
            std::lock_guard lock(s_queueMutex);
            if (!s_background.load(std::memory_order_relaxed) && s_queue)
            {
                s_background.store(true, std::memory_order_release);
                vkQueueWaitIdle(s_queue);
                if (SuspendGpuOnly())
                {
                    s_visible.store(false, std::memory_order_relaxed);  // as 7303475 did: the watchdog pauses
                    fprintf(stderr, "[suspend] GPU only: held at vblank %llu\n", (unsigned long long)GuestVblanks());
                }
            }
        }
        if (!changed)
            return;
        fprintf(stderr, "[suspend] suspended: the game's clocks stop at guest %.3f s (vblank %llu, audio frame %llu)\n",
            GuestSessionSeconds(s_suspendedAt), (unsigned long long)s_suspendedAt.vblanks,
            (unsigned long long)s_suspendedAt.audioFrames);
    }

    void ResumeGame()
    {
        // 1. GPU work may start: a submit parked in WaitForeground goes out,
        // still at the frozen time.
        bool held;
        {
            std::lock_guard lock(s_queueMutex);
            held = s_background.exchange(false, std::memory_order_acq_rel);
        }
        if (s_window)
            s_swapPolicy.Resumed();  // the swapchain is checked against the surface for a while
        if (held)
        {
            s_foreground.notify_all();
            if (SuspendGpuOnly())
            {
                s_visible.store(true, std::memory_order_relaxed);
                fprintf(stderr, "[suspend] GPU only: released at vblank %llu\n", (unsigned long long)GuestVblanks());
            }
        }
        // 2. Then guest time moves on. What the counters did meanwhile is
        // read before, so nothing that runs once time moves counts.
        uint64_t vblanks = GuestVblanks(), audioFrames = apu::RenderedFrames(), firings = dispatcher::TimerFirings();
        if (SuspendGpuOnly() || !guesttime::Resume())
            return;
        s_resumedAt = TakeMarks();
        // 3. The output plays again, what was queued at the freeze first.
        apu::ResumeOutput();
        const SuspendMarks& a = s_suspendedAt;
        const SuspendMarks& b = s_resumedAt;
        fprintf(stderr, "[suspend] resumed after %.3f s: guest time %+.6f s, mftb %+lld ticks, system time %+.6f s; "
            "meanwhile %llu vblanks, %llu audio frames, %llu timer firings\n",
            double(b.host - a.host) / 1e9, double(b.guest - a.guest) / 1e9, (long long)(b.timebase - a.timebase),
            double(b.system - a.system) / 1e7, (unsigned long long)(vblanks - a.vblanks),
            (unsigned long long)(audioFrames - a.audioFrames), (unsigned long long)(firings - a.timerFirings));
        s_auditPending = true;
        s_auditEpoch = guesttime::Epoch();
    }

    void SuspendAudit()
    {
        if (!s_auditPending || guesttime::RawNs() - s_resumedAt.host < 2'000'000'000)
            return;
        s_auditPending = false;
        // Suspended again since: the numbers would span that suspension too.
        if (guesttime::Epoch() != s_auditEpoch)
            return;
        SuspendMarks now = TakeMarks();
        const SuspendMarks& r = s_resumedAt;
        double host = double(now.host - r.host) / 1e9, guestNs = double(now.guest - r.guest);
        // A guest vblank fires every GuestVblankDivider() display periods.
        double vblankNs = GuestVblank().PeriodNs() * GuestVblankDivider();
        fprintf(stderr, "[suspend] %.1f s after resuming: guest %.3f s, mftb %.3f s (host %.3f s), %llu vblanks (%.1f expected), "
            "%llu audio frames (%.1f expected), audio queued %.1f ms\n",
            host, guestNs / 1e9, double(now.timebase - r.timebase) / double(guesttime::kTimebaseHz), host,
            (unsigned long long)(now.vblanks - r.vblanks), guestNs / vblankNs, (unsigned long long)(now.audioFrames - r.audioFrames),
            guestNs / apu::kFrameNs, apu::QueuedMs());
    }

    void TestAppEvent(uint32_t type)
    {
        std::lock_guard lock(s_testEventsMutex);
        s_testEvents.push_back(type);
        s_testEventsWaiting.store(true, std::memory_order_release);
    }

    namespace
    {
        // Builds the swapchain again when the policy says so
        // (swapchain_policy.h), or (iOS) fits SDL's view back to its window.
        // Once a frame, before the acquire. Main thread.
        void CheckSwapchain()
        {
            SurfaceState state;
            state.active = !s_background.load(std::memory_order_acquire);
            state.swapchain = s_swapchain ? Extent{ s_swapExtent.width, s_swapExtent.height } : Extent{};
            if (s_swapPolicy.WantsSurface())  // active or not: the policy holds off while inactive
            {
                state.surfaceRead = true;
                state.surface = SurfaceExtent();
                state.interface = InterfaceNow();
                state.landscapeOnly = LandscapeOnlyHere();
#if defined(__APPLE__) && TARGET_OS_IOS
                state.viewFitsWindow = platform::ios::ViewFitsWindow(s_window);
                // Turning the phone over (landscape left and right) changes
                // no size, so nothing else would say so.
                static const char* lastScene = nullptr;
                if (const char* scene = platform::ios::SceneOrientationName(s_window); scene != lastScene)
                {
                    if (lastScene)
                        fprintf(stderr, "[video] the interface turned: %s -> %s (swapchain %ux%u, surface %ux%u)\n", lastScene, scene,
                            s_swapExtent.width, s_swapExtent.height, state.surface.width, state.surface.height);
                    lastScene = scene;
                }
#endif
            }
            const SwapDecision d = s_swapPolicy.Decide(state);
            if (d.settled)
                fprintf(stderr, "[video] %u frames after the resume: swapchain %ux%u, surface %ux%u%s\n", s_swapPolicy.Rules().settleFrames,
                    s_swapExtent.width, s_swapExtent.height, state.surface.width, state.surface.height, GeometryNote().c_str());
            if (d.action == SwapAction::RepairView)
            {
                fprintf(stderr, "[video] size check: %s (surface %ux%u, swapchain %ux%u, interface %s)\n", d.reason, state.surface.width,
                    state.surface.height, state.swapchain.width, state.swapchain.height, OrientationName(state.interface));
#if defined(__APPLE__) && TARGET_OS_IOS
                platform::ios::FitViewToWindow(s_window);  // SDL's resize events follow; the next frames look again
#endif
            }
            else if (d.action == SwapAction::Recreate)
            {
                WaitIdle();
                DestroySwapchain();
                s_swapReason = d.reason;
                CreateSwapchain();  // at ChooseExtent of the surface then (d.extent, unless it moved since)
                s_swapReason = nullptr;
            }
        }
    }

    namespace
    {
        // Linux: a monitor or TV is connected (and on), not only a built-in
        // panel (eDP): the Deck docked, a Steam Machine. Elsewhere false.
        bool ExternalScreen()
        {
#ifdef __linux__
            std::error_code ec;
            for (const auto& entry : std::filesystem::directory_iterator("/sys/class/drm", ec))
            {
                const std::string name = entry.path().filename().string();
                if (name.find('-') == std::string::npos || name.find("eDP") != std::string::npos || name.find("Writeback") != std::string::npos)
                    continue;
                std::ifstream status(entry.path() / "status"), enabled(entry.path() / "enabled");
                std::string state, on;
                if ((status >> state) && state == "connected" && (enabled >> on) && on == "enabled")
                    return true;
            }
#endif
            return false;
        }

        // The one-time refresh-rate notice (video/refresh_notice.h), judged
        // twice a second; a line for each rate once it is shown or won't be,
        // and for the first few reasons it waits. Main thread.
        void MaybeRefreshNotice()
        {
            using Notice = RefreshNotice;
            static const int forced = [] {
                const char* v = std::getenv("NFSMW_REFRESH_NOTICE");
                return v && (v[0] == '0' || v[0] == '1') ? v[0] - '0' : -1;
            }();
            static auto lastCheck = std::chrono::steady_clock::time_point{};
            const auto now = std::chrono::steady_clock::now();
            if (now - lastCheck < std::chrono::milliseconds(500) || !s_window)
                return;
            lastCheck = now;
            const int key = Notice::Key(s_modeHz);
            static int decided = -1, waitedFor = -1, waitLines = 0;  // the rate decided (shown or never), the rate waited on
            static const char* lastWait = nullptr;
            if (key == decided)
                return;
            Notice::Inputs in;
            in.modeHz = s_modeHz;
            in.modeStableSec = std::chrono::duration<double>(now - s_modeSince).count();
#if (defined(__APPLE__) && TARGET_OS_IOS) || (defined(__linux__) && defined(__aarch64__))
            in.platform = Notice::Platform::Excluded;
#elif defined(__APPLE__)
            in.platform = Notice::Platform::Mac;
#else
            in.platform = s_gameMode ? Notice::Platform::GameMode : Notice::Platform::Desktop;
#endif
            const Notice::Decision early = Notice::Decide(in);  // NotApplicable, without the costlier inputs
            if (early.verdict == Notice::Verdict::NotApplicable)
                return;
            static double macMin = 0, macMax = 0;
#if defined(__APPLE__) && !TARGET_OS_IOS
            in.macFixed = platform::macos::DisplayRefreshFixed(s_window, &macMin, &macMax);
#endif
            // NFSMW_REFRESH_NOTICE_SCREEN=builtin|external: which screen Game
            // Mode's words are for, whatever is connected (tests: a Steam
            // Machine has only a TV).
            static const char* screen = std::getenv("NFSMW_REFRESH_NOTICE_SCREEN");
            if (in.platform == Notice::Platform::GameMode)
                in.externalScreen = screen && !strcmp(screen, "builtin") ? false : screen && !strcmp(screen, "external") ? true : ExternalScreen();
            const int64_t gridSince = s_gridFixedSince.load(std::memory_order_relaxed);
            in.gridFixed = gridSince != 0;
            in.gridStableSec = gridSince ? double(NowNs() - gridSince) / 1e9 : 0.0;
#ifdef _WIN32
            // Without present timing (Intel's 101.2135 driver has none) there
            // is no grid check, so a fixed refresh can't be told from
            // variable refresh: no notice. With NFSMW_TEST_DISPLAY_HZ the grid
            // is taken as fixed at that rate (the panel tested on a laptop
            // whose driver has none).
            if (!s_presentTiming)
            {
                if (TestDisplayHz() > 0.0f)
                {
                    in.gridFixed = true;
                    in.gridStableSec = in.modeStableSec;
                }
                else
                {
                    decided = key;
                    fprintf(stderr, "[video] refresh notice for %d Hz: not shown: no present timing on this device (VK_KHR_present_wait), "
                        "so a fixed refresh rate can't be told from variable refresh\n", key);
                    return;
                }
            }
#endif
            in.shownBefore = settings::RefreshNoticeShown(key);
            {
                double period = 0;
                int64_t grid = 0;
                in.hfrHandles = hfr::Enabled() && HfrGrid(period, grid);
            }
            in.forced = forced;
            const bool frames = s_firstGameFrame != std::chrono::steady_clock::time_point{};
            in.sessionSec = frames ? std::chrono::duration<double>(now - s_firstGameFrame).count() : 0.0;
            in.flowingSec = frames && now - s_lastGameFrame <= std::chrono::duration<double, std::milli>(Notice::kGapMs)
                ? std::chrono::duration<double>(now - s_flowingSince).count() : 0.0;
            if (const int64_t movie = game::LastMovieFrameNs())
                in.movieQuietSec = double(NowNs() - movie) / 1e9;
            in.idleSec = hid::SecondsSinceInput();
            in.uiBusy = ui::HasModal() || ui::SettingsOpen();
            const Notice::Decision d = Notice::Decide(in);
            const char* where = in.platform == Notice::Platform::GameMode ? (in.externalScreen ? "Game Mode, a monitor or TV" : "Game Mode, the built-in screen")
                : in.platform == Notice::Platform::Mac ? "macOS" : "a desktop";
            switch (d.verdict)
            {
            case Notice::Verdict::NotApplicable:
                return;
            case Notice::Verdict::Never:
                decided = key;
                if (in.platform == Notice::Platform::Mac)
                    fprintf(stderr, "[video] refresh notice for %d Hz: not shown: %s (the screen: %.1f-%.1f Hz)\n", key, d.reason, macMin, macMax);
                else
                    fprintf(stderr, "[video] refresh notice for %d Hz: not shown: %s\n", key, d.reason);
                return;
            case Notice::Verdict::Wait:
                if (waitedFor != key)
                {
                    waitedFor = key;
                    waitLines = 0;
                    lastWait = nullptr;
                }
                if (d.reason != lastWait && waitLines < 4)
                {
                    waitLines++;
                    lastWait = d.reason;
                    fprintf(stderr, "[video] refresh notice for %d Hz (%s): not yet: %s (%.0f s in)\n", key, where, d.reason, in.sessionSec);
                }
                return;
            case Notice::Verdict::Show:
                break;
            }
            const bool shown = ui::ShowNotice(Notice::kTitle, Notice::Text(in), [key](const char*) {
                if (settings::RecordRefreshNotice(key))
                    fprintf(stderr, "[video] refresh notice for %d Hz: recorded in settings.toml (not shown again for it)\n", key);
            });
            if (!shown)
                return;
            decided = key;
            fprintf(stderr, "[video] refresh notice for %d Hz: shown (%s; %.0f s in, the controls idle %.1f s, %s)\n", key, where,
                in.sessionSec, in.idleSec, in.platform == Notice::Platform::Mac ? "macOS says the screen's refresh is fixed"
                    : std::format("frames on a fixed {:.2f} Hz grid for {:.0f} s", s_modeHz, in.gridStableSec).c_str());
        }
    }

#if defined(__ANDROID__) && defined(SB_GAME_CARBON)
    namespace
    {
        // Frame generation (video/frame_gen.h), for a game picture just taken (RunFrame): keep it in the history
        // (`keep`), and make the picture between the last one and it (`make`, `t` of the way, its HUD boxes). Not
        // while Smooth Motion's own pictures are chosen, a menu of ours is open, or the game's HUD is not up (its
        // menus, its movies, the pause, the title): the history starts over then.
        // Frame generation at 30: the game's pictures a second while pictures are made, each 2 s; under 28 for three
        // such in a row (the GPU can't do both: a weak phone) none are made for 20 s, then again (40, 80, up to 320 s
        // after each pause that didn't last a minute). NFSC_FRAMEGEN30_PAUSE=0: never paused (measurements).
        struct FrameGen30Watch
        {
            int64_t since = 0, pausedUntil = 0, resumedAt = 0;
            int pictures = 0, low = 0, backoff = 0;
        } s_fg30;

        // Frame generation at 60 (port::FrameGen60Wanted: Target FPS 60 or Auto, the game at 60 a vblank of one refresh
        // on a 60 Hz display, the lock on its grid): the game runs as it would and, while pictures are made (the HUD
        // up), each of its pictures is shown two refreshes past its earliest one (33 ms more delay, always the same),
        // never with or before the last picture shown; where the game's next picture comes two refreshes or more after
        // the last one's (the game between 30 and 60 would leave the last picture on screen twice there) one picture is
        // made between the two and shown on the refresh before the game's: at most one made picture between two of the
        // game's, never in place of one (FrameGenDecide).
        bool FrameGen60Now()
        {
            if (GuestVblankDivider() != 1 || GuestVblank().HoldMultiple() != 1 || !GuestVblank().Locked())
                return false;
            const double refresh = GuestVblank().RefreshNs();
            return refresh > 15'000'000.0 && refresh < 18'500'000.0 && port::FrameGen60Wanted();
        }

        // The GPU's room at 60 (nfsc-fg60): on the Anbernic, GPU-bound at 45 a second, a made picture took 6 ms of its
        // Mali-G57 and with them the game fell from 45 to 37 a second (43 shown instead of 45: a loss). So pictures are
        // made only while the GPU has room: its busy share over each 2 s (the renderer's submissions, with the presenter's
        // work between them) under 80 % to start, up to 90 % while making them; over that while making them, none for 10 s
        // (20, 40, 80 s if it trips again within a minute). NFSC_FRAMEGEN60_ROOM=0: no such check (measurements).
        struct FgRoom
        {
            int64_t at = 0, until = 0, lastTrip = 0;
            uint64_t busy = 0;
            double frac = 1.0;
            int backoff = 0, state = -1;
            bool measured = false;
        } s_fg60Room;

        // At 120 (nfsc-fg120): the same busy share, and the game's own rate watched. On the Galaxy with the owner's Game
        // Booster profile the made pictures cost the game's pictures even with the GPU 80 % busy at half the 3D
        // resolution (60 -> 53 a second): with them the GPU settled at 222 MHz and the CPU's caps fell (1555/1689 ->
        // 1152/1401 MHz, the command processor 7.7 -> 10.5 ms a frame). So, by 2 s windows of the game's pictures:
        //  - off: the game's rate without them (its last windows: the base);
        //  - a try: when the busy share with them (twice the made picture's GPU time a game picture) would stay under
        //    90 %, or the game holds its full rate (60 a second at 120 Hz) under 90 % busy (the clock may rise for them);
        //  - on: stopped as soon as the game runs under its base (by 1.5 a second or 3 %), or under 90 % of its rate with
        //    the GPU over 90 % in the first half second; every 45 s a probe of 2 s without them: if the game runs faster
        //    then, they stop.
        // Each stop pauses them 10 s, doubled for each try in a row that failed (up to 320 s), back to 10 s after 30 s of
        // made pictures that held. NFSC_FRAMEGEN120_ROOM=0: no such check; =alt:<s>: with and without it in turns.
        struct Fg120Room
        {
            int64_t at = 0, until = 0, since = 0, nextProbe = 0, baseAt = 0;
            uint64_t busy = 0;
            int pictures = 0, mode = 0, backoff = 0, fails = 0;  // mode 0 off, 1 making, 2 a probe without them
            double frac = 1.0, rate = 0.0, base = 0.0, madeRate = 0.0;
            bool measured = false;
        } s_fg120Room;

        // A rate the player chose (not Steady frame rate's even half, nor NFSC_FRAMEGEN_BRAKE=1): made pictures for as
        // many of the game's as fit (video/between_share.h), a half second at a time, never at the cost of the game's own,
        // and no pause of seconds with none (the owner, 2026-11-28: on his Galaxy at 120, the GPU held at 222 MHz by the
        // phone, FgGpuRoom stopped them for 10 s at a time and only the game's own were shown). What fits: the GPU's
        // busy share without the made pictures against 90 %, a made picture's GPU time each (the last ones'), for the
        // pictures that can have one (at 60, those the game leaves a refresh before). NFSC_FRAMEGEN_BRAKE=1 (env.txt, an
        // A/B switch): FgGpuRoom at 60 and 120 and the pause at 30 as before.
        struct FgShare
        {
            int64_t at = 0;
            uint64_t busy = 0;
            uint32_t pictures = 0, made = 0, chances = 0;
            video::BetweenShare share;
        } s_fgShare[3];
        enum { kFgShare60 = 0, kFgShare120 = 1, kFgShare30 = 2 };
        int s_fgShareKind = -1;  // FrameGenDecide: the share this picture's made one counts in (-1 none)
        const char* const kFgShareNames[3] = { "60", "120", "30" };

        // Frame generation is a fixed double (the owner, 2026-11-29: "que dupliquen los fps simplemente, que es lo normal y
        // natural en el frame gen"; the share above made the pictures shown swing between 60 and 120 on his Galaxy): one made
        // picture for each of the game's at 30 and at 120, and at 60 one in each refresh the game leaves, always; what making
        // them costs the game is frame generation's own cost. For measuring only (env.txt): NFSC_FRAMEGEN_SHARE=1 the share
        // that fits (FgShare), NFSC_FRAMEGEN_BRAKE=1 the GPU's room (FgGpuRoom) and the pause at 30 (FrameGen30Count).
        bool FgShareOn()
        {
            static const bool on = [] {
                const char* v = std::getenv("NFSC_FRAMEGEN_SHARE");
                const bool share = v && v[0] == '1';
                if (share)
                    fprintf(stderr, "[framegen] NFSC_FRAMEGEN_SHARE=1: made pictures for the share that fits (measuring)\n");
                return share;
            }();
            return on;
        }
        bool FgBrake()
        {
            static const bool on = [] {
                const char* v = std::getenv("NFSC_FRAMEGEN_BRAKE");
                const bool brake = v && v[0] == '1';
                if (brake)
                    fprintf(stderr, "[framegen] NFSC_FRAMEGEN_BRAKE=1: made pictures only with room on the GPU, paused for seconds (measuring)\n");
                return brake;
            }();
            return on;
        }

        // A game picture where a made one can go (`chance`: at 60, one the game left a refresh before): the share's
        // window, measured and updated every BetweenShare::kWindowNs.
        void FgShareCount(int kind, bool chance)
        {
            using Share = video::BetweenShare;
            FgShare& s = s_fgShare[kind];
            const int64_t now = NowNs();
            if (!s.at || now - s.at > 3 * Share::kWindowNs)
            {
                s.at = now, s.busy = gpu::renderer::GpuBusyUs(), s.pictures = s.made = s.chances = 0;  // (a start, or back after a while)
                return;
            }
            s.pictures++;
            s.chances += chance ? 1 : 0;
            if (now - s.at < Share::kWindowNs)
                return;
            const uint64_t b = gpu::renderer::GpuBusyUs();
            const double dt = double(now - s.at);
            const double busy = double(b - s.busy) * 1000.0 / dt;
            const double ms = framegen::RecentGpuMs() > 0.0 ? framegen::RecentGpuMs() : kind == kFgShare60 ? 6.0 : 2.5;
            const double made = double(s.made) * 1e9 / dt, chances = double(s.chances) * 1e9 / dt;
            const double own = std::max(0.0, busy - made * ms / 1000.0);  // the GPU's busy share without them
            const double hold = GuestVblank().RefreshNs() * double(std::max(1, GuestVblank().HoldMultiple()));
            Share::Window win;
            win.rate = double(s.pictures) * 1e9 / dt;
            win.full = hold > 0.0 ? 1e9 / hold : 60.0;
            win.drawn = s.pictures ? double(std::min(s.made, s.pictures)) / double(s.pictures) : 0.0;
            win.fit = chances > 0.0 ? std::clamp((0.90 - own) * 1000.0 / ms / chances, 0.0, 1.0) : 1.0;
            if (s.share.Update(now, win))
            {
                static int lines = 0;
                if (lines++ < 200)
                    fprintf(stderr, "[framegen] at %s: made pictures for fewer of the game's: the game at %.1f a second with them for %.0f %% "
                                    "(its own rate %.1f; the GPU %.0f %% busy): at most %.0f %% for now, more again after %.0f s at its rate\n",
                        kFgShareNames[kind], win.rate, win.drawn * 100.0, s.share.FellOwn(), busy * 100.0, s.share.Cap() * 100.0,
                        s.share.HoldSeconds());
            }
            s.at = now, s.busy = b, s.pictures = s.made = s.chances = 0;
        }

        bool FgRoomChecked(bool at120)
        {
            if (!at120)
            {
                static const bool check = [] { const char* v = std::getenv("NFSC_FRAMEGEN60_ROOM"); return !(v && v[0] == '0'); }();
                return check;
            }
            static double alt = 0.0;
            static const bool check = [] {
                const char* v = std::getenv("NFSC_FRAMEGEN120_ROOM");
                if (v && std::strncmp(v, "alt:", 4) == 0)
                    alt = std::max(2.0, std::atof(v + 4));
                return !(v && v[0] == '0');
            }();
            if (alt <= 0.0)
                return check;
            static const int64_t start = NowNs();
            static int last = -1;
            const int now = int64_t(double(NowNs() - start) / (alt * 1e9)) % 2 == 0 ? 1 : 0;
            if (now != last)
                fprintf(stderr, "[framegen] at 120: the GPU's room %s (NFSC_FRAMEGEN120_ROOM alt)\n", now ? "checked" : "not checked"), last = now;
            return now != 0;
        }

        bool FgGpuRoom(bool at120);

        bool Fg120GpuRoom()
        {
            Fg120Room& r = s_fg120Room;
            const int64_t now = NowNs();
            r.pictures++;
            auto restart = [&](int64_t t) { r.at = t, r.busy = gpu::renderer::GpuBusyUs(), r.pictures = 0; };
            auto say = [&](const char* what) {
                static int lines = 0;
                if (lines++ < 400)
                    fprintf(stderr, "[framegen] at 120: %s (the GPU %.0f %% busy, the game at %.1f a second; without them %.1f)\n", what,
                        r.frac * 100.0, r.rate, r.base);
            };
            auto stop = [&](const char* why) {
                r.fails = r.since && now - r.since >= 30'000'000'000 ? 0 : r.fails + 1;
                r.backoff = std::min(std::max(r.fails - 1, 0), 5);
                r.until = now + (int64_t(10'000'000'000) << r.backoff);
                r.mode = 0, r.since = 0;
                restart(now);
                static int lines = 0;
                if (lines++ < 400)
                    fprintf(stderr, "[framegen] at 120: made pictures stopped, %s (the GPU %.0f %% busy, the game at %.1f a second, %.1f without "
                                    "them): none for %d s\n", why, r.frac * 100.0, r.rate, r.base, 10 << r.backoff);
            };
            if (!r.at || now - r.at > 10'000'000'000)
            {
                // (a start, or back after a while: the HUD was down, a menu, a load)
                restart(now);
                r.measured = false, r.mode = 0, r.since = 0;
                return false;
            }
            const double hold = GuestVblank().RefreshNs() * double(std::max(1, GuestVblank().HoldMultiple()));
            const double fullRate = hold > 0.0 ? 1e9 / hold : 60.0;
            const double margin = std::max(1.5, 0.03 * r.base);
            if (now - r.at >= 2'000'000'000)
            {
                const uint64_t b = gpu::renderer::GpuBusyUs();
                r.frac = double(b - r.busy) * 1000.0 / double(now - r.at);
                r.rate = double(r.pictures) * 1e9 / double(now - r.at);
                r.measured = true;
                restart(now);
                if (r.mode == 0)
                {
                    r.base = r.baseAt && now - r.baseAt < 6'000'000'000 ? 0.5 * (r.base + r.rate) : r.rate;
                    r.baseAt = now;
                }
                else if (r.mode == 2)
                {
                    // The probe: the game's rate without them now, against with them just before.
                    r.base = r.rate, r.baseAt = now;
                    if (r.rate > r.madeRate + std::max(1.5, 0.03 * r.rate))
                        stop("the game faster without them (a probe)");
                    else
                    {
                        r.mode = 1, r.nextProbe = now + 45'000'000'000;
                        say("made pictures again after a probe");
                    }
                    return r.mode == 1;
                }
                else
                {
                    r.madeRate = r.rate;
                    const bool full = r.rate >= 0.97 * fullRate;
                    if (r.baseAt && now - r.baseAt < 90'000'000'000 && r.rate < r.base - margin)
                        stop("the game under its rate without them");
                    else if (r.frac > 0.90 && !full)
                        stop("the GPU full");
                    else if (now >= r.nextProbe)
                    {
                        r.mode = 2;
                        say("a probe without made pictures for 2 s");
                        return false;
                    }
                }
            }
            else if (r.mode == 1 && r.since && now - r.since < 2'600'000'000 && now - r.at >= 500'000'000)
            {
                // The first 2 s of a try checked every half second: one that takes the game well under its rate stops at
                // once (on the Galaxy at 222 MHz a try at 98 % busy took the game from 60 to 32-46 a second for 2 s).
                const double frac = double(gpu::renderer::GpuBusyUs() - r.busy) * 1000.0 / double(now - r.at);
                const double rateNow = double(r.pictures) * 1e9 / double(now - r.at);
                if (rateNow < std::min(0.90 * fullRate, r.base - margin) && (frac > 0.90 || rateNow < 0.85 * r.base))
                {
                    r.frac = frac, r.rate = rateNow;
                    stop("the game under its rate in the first half second");
                }
            }
            if (r.mode == 0 && r.measured && now >= r.until && now - r.at < 100'000'000)
            {
                // (a try starts on a window's start: its first window has made pictures only)
                const double ms = framegen::RecentGpuMs() > 0.0 ? 2.0 * framegen::RecentGpuMs() : 4.0;
                const double expected = r.frac + std::min(r.rate, fullRate) * ms / 1000.0;
                const bool full = r.rate >= 0.97 * fullRate;
                if (expected < 0.90 || (full && r.frac <= 0.90))
                {
                    r.mode = 1, r.since = now, r.nextProbe = now + 45'000'000'000;
                    restart(now);
                    say("a try with made pictures");
                }
            }
            return r.mode == 1;
        }

        bool FgGpuRoom(bool at120)
        {
            if (!FgRoomChecked(at120))
                return true;
            if (at120)
                return Fg120GpuRoom();
            FgRoom& r = s_fg60Room;
            const int64_t now = NowNs();
            const bool making = s_fg60MadeNs && now - s_fg60MadeNs < 2'000'000'000;
            if (!r.at || now - r.at > 10'000'000'000)
            {
                r.at = now, r.busy = gpu::renderer::GpuBusyUs(), r.measured = false;  // (a start, or back after a while)
                return false;
            }
            if (now - r.at >= 2'000'000'000)
            {
                const uint64_t b = gpu::renderer::GpuBusyUs();
                r.frac = double(b - r.busy) * 1000.0 / double(now - r.at);
                r.at = now, r.busy = b, r.measured = true;
                if (making && r.frac > 0.90 && now >= r.until)
                {
                    r.backoff = r.lastTrip && now - r.lastTrip < 60'000'000'000 ? std::min(r.backoff + 1, 3) : 0;
                    r.until = now + (int64_t(10'000'000'000) << r.backoff);
                    r.lastTrip = now;
                    fprintf(stderr, "[framegen] at 60: the GPU %.0f %% busy with made pictures: none for %d s\n", r.frac * 100.0,
                        10 << r.backoff);
                }
            }
            const bool room = r.measured && now >= r.until && (r.frac < 0.80 || (making && r.frac <= 0.90));
            if (int(room) != r.state)
            {
                static int lines = 0;
                if (lines++ < 40)
                    fprintf(stderr, "[framegen] at 60: %s (the GPU %.0f %% busy)\n", room ? "room for made pictures" : "no room for made pictures",
                        r.frac * 100.0);
                r.state = int(room);
            }
            return room;
        }

        // NFSC_FRAMEGEN120=0|1|alt:<s> (env.txt, measurements only): generated in-between pictures at 120 or none (the
        // game's pictures only, Smooth Motion's kept off as while they are made), for this start or in turns (on first).
        bool FrameGen120Allowed()
        {
            static double alt = 0.0;
            static const int env = [] {
                const char* v = std::getenv("NFSC_FRAMEGEN120");
                if (!v)
                    return 1;
                if (std::strncmp(v, "alt:", 4) == 0)
                {
                    alt = std::max(2.0, std::atof(v + 4));
                    return 1;
                }
                return v[0] == '0' ? 0 : 1;
            }();
            if (alt <= 0.0)
                return env == 1;
            static const int64_t start = NowNs();
            static int last = -1;
            const int now = int64_t(double(NowNs() - start) / (alt * 1e9)) % 2 == 0 ? 1 : 0;
            if (now != last)
                fprintf(stderr, "[framegen] at 120: generation %s (NFSC_FRAMEGEN120 alt)\n", now ? "on" : "off"), last = now;
            return now == 1;
        }

        int FrameGenFill()
        {
            if (FrameGen60Now())
                return 0;  // (at 60: one made picture at most between two of the game's)
            if (GuestVblankDivider() == 2 && GuestVblank().HoldMultiple() == 4)
                return 2;  // (steady at 120: the game at 30, three made pictures a pair)
            // At 120 with generated pictures (a guest vblank every 2nd refresh) the refreshes a late game picture leaves
            // get made pictures too, up to 2 a pair, by default (nfsc-fps, FPS.md: Galaxy on its battery profile, racing,
            // 84 -> 109 shown a second and the worst 1 % on screen 41.6 -> 25 ms, the game 43 -> 31 a second). Not at 30
            // on a 60 Hz panel (frame generation at 30: its own pairs). NFSC_FRAMEGEN_FILL=0|1|2|alt:<s>[:n] decides.
            // Off by default again (the owner, 2026-11-27, after playing it: with up to 2 more made pictures a pair the
            // game fell to ~32 a second and 7 shown pictures in 10 were made: objects broke up far more than before).
            constexpr int kFillAt120 = 0;
            static int most = -1;  // (-1: not chosen by env.txt)
            static double alt = 0.0;
            static const bool parsed = [] {
                const char* v = std::getenv("NFSC_FRAMEGEN_FILL");
                if (!v)
                    return true;
                if (std::strncmp(v, "alt:", 4) == 0)
                {
                    double sec = 0;
                    int n = 1;
                    sscanf(v + 4, "%lf:%d", &sec, &n);
                    alt = std::max(2.0, sec);
                    most = std::clamp(n, 1, 2);
                }
                else
                    most = std::clamp(std::atoi(v), 0, 2);
                if (most)
                    fprintf(stderr, "[ritmo] frame generation fill: up to %d more made pictures a pair%s\n", most,
                        alt > 0 ? std::format(", in turns of {:.0f} s with none", alt).c_str() : "");
                return true;
            }();
            (void)parsed;
            if (most < 0)
                return GuestVblankDivider() == 1 ? kFillAt120 : 0;
            if (alt <= 0.0)
                return most;
            static const int64_t start = NowNs();
            static int last = -1;
            const int now = int64_t(double(NowNs() - start) / (alt * 1e9)) % 2 == 0 ? most : 0;
            if (now != last)
            {
                last = now;
                fprintf(stderr, "[ritmo] frame generation fill: %d (NFSC_FRAMEGEN_FILL alt)\n", now);
            }
            return now;
        }

        // NFSC_FRAMEGEN_AA_ONCE=0|1|alt (nfsc-fps): the anti-aliasing once on the game's picture, before the frame
        // generator (its history and made pictures are then anti-aliased and drawn without it), instead of on every
        // picture shown; alt: 20 s turns, said in the log.
        // Off by default again (the owner, 2026-11-27): the made pictures get the presenter's AA as in the 1.0.0 of the
        // morning, which softens their edges.
        constexpr int kAaOnceDefault = 0;
        bool FrameGenAaOnce()
        {
            static const int mode = [] {
                const char* v = std::getenv("NFSC_FRAMEGEN_AA_ONCE");
                return !v ? kAaOnceDefault : std::strcmp(v, "alt") == 0 ? 2 : v[0] == '1' ? 1 : 0;
            }();
            if (mode != 2)
                return mode == 1;
            static const int64_t start = NowNs();
            static int last = -1;
            const int on = int((NowNs() - start) / 20'000'000'000LL % 2);
            if (on != last)
                fprintf(stderr, "[framegen] anti-aliasing once on the game's picture: %s (NFSC_FRAMEGEN_AA_ONCE alt)\n", on ? "on" : "off"), last = on;
            return on != 0;
        }

        void FrameGen30Count(bool making)
        {
            static const bool never = [] { const char* v = std::getenv("NFSC_FRAMEGEN30_PAUSE"); return v && v[0] == '0'; }();
            FrameGen30Watch& w = s_fg30;
            const int64_t now = NowNs();
            if (!making || GuestVblankDivider() != 2)
            {
                w.since = 0, w.pictures = 0, w.low = 0;
                return;
            }
            if (!w.since)
                w.since = now;
            w.pictures++;
            if (now - w.since < 2'000'000'000)
                return;
            const double rate = double(w.pictures) * 1e9 / double(now - w.since);
            w.since = now, w.pictures = 0;
            // Steady frame rate at 120 (a guest vblank of 4 refreshes: the game at 30, three made pictures a pair) pauses
            // only when the game falls well under its 30: on the Galaxy's battery profile (GPU 222 MHz) the game runs at
            // 26-28 with the made pictures and 107-113 are shown a second, where the pause showed 30 for 20-80 s (FPS.md).
            const double floor = GuestVblank().HoldMultiple() == 4 ? 22.0 : 28.0;
            w.low = rate < floor ? w.low + 1 : 0;
            if (w.low < 3 || never || !FgBrake())  // (a fixed double: no pause, only with NFSC_FRAMEGEN_BRAKE=1)
                return;
            w.low = 0;
            if (w.resumedAt && now - w.resumedAt < 60'000'000'000)
                w.backoff = std::min(w.backoff + 1, 4);
            else
                w.backoff = 0;
            const int64_t pause = int64_t(20'000'000'000) << w.backoff;
            w.pausedUntil = now + pause;
            w.resumedAt = w.pausedUntil;
            framegen::Restart();
            fprintf(stderr, "[framegen] at 30: the game at %.1f a second with made pictures (under %.0f for 6 s): none made for %lld s\n", rate,
                floor, (long long)(pause / 1'000'000'000));
        }

        // The panel's rate (port/port_fps.cpp PanelTick): in-between pictures would be shown at 90/120 now, whatever the
        // panel runs at. Generated ones (chosen, or redrawn ones chosen before Smooth Motion runs): the game's HUD up and
        // none of our menus open, as FrameGenDecide makes them. Redrawn ones (Smooth Motion): every step, our menus aside.
        // Each game picture that says so keeps it for 1 s (the panel back at 60 a second after the last).
        std::atomic<int64_t> s_panelDueUntil{ 0 };
        void NotePanelWant(bool hdr)
        {
            if (port::PeekTargetFps() <= 60 || ui::SettingsOpen() || ui::CapturingInput())
                return;
            bool due = true;
            if (port::FrameGenWanted() || !hfr::Enabled())
            {
                game::hud::ClipRect boxes[12];
                uint64_t age = 0;
                const int n = game::hud::DrawnBoxes(boxes, 12, &age);
                due = n > 0 && age <= 150 && !hdr && FrameGen120Allowed();
            }
            if (due)
                s_panelDueUntil.store(NowNs() + 1'000'000'000, std::memory_order_relaxed);
        }

        void FrameGenDecide(uint32_t w, uint32_t h, bool hdr, int64_t vblank, float shift, bool& keep, bool& make, float& t,
            framegen::Hud& hud)
        {
            s_fgCounts.pictures++;
            game::hud::ClipRect boxes[12];
            uint64_t age = 0;
            const int n = FrameGenChosen() ? game::hud::DrawnBoxes(boxes, 12, &age) : 0;
            const char* why = nullptr;
            if (!FrameGenChosen())
                why = "", s_fgCounts.chosen++;
            else if (ui::SettingsOpen() || ui::CapturingInput())
                why = "a menu of ours is open", s_fgCounts.settings++;
            else if (n == 0 || age > 150)
                why = "the game's HUD isn't up (a menu, a movie, the pause)", s_fgCounts.menu++;
            else if (hdr)
                why = "HDR pictures", s_fgCounts.format++;
            static int state = -1, lines = 0;  // the last change logged (0 off, 1 on)
            FrameGen30Count(!why);
            if (why)
            {
                framegen::Restart();
                s_fgLastHud.count = 0;
                s_fg60Hold = false;
                if (state != 0 && *why && lines < 40)
                    fprintf(stderr, "[framegen] not making pictures: %s\n", why), lines++;
                state = *why ? 0 : state;
                return;
            }
            if (state != 1 && lines < 40)
                fprintf(stderr, "[framegen] making pictures (%d HUD parts up)\n", n), lines++;
            state = 1;
            s_fgShareKind = -1;
            s_fgMakingUntil.store(NowNs() + 500'000'000, std::memory_order_relaxed);
            keep = true;
            // The HUD's boxes in the picture's pixels, a few pixels wider all round, with the last picture's (the HUD
            // moves little; a part that was there is kept unwarped too).
            framegen::Hud now;
            const float pad = 6.0f * float(h) / 720.0f;
            for (int i = 0; i < n && now.count < 12; i++)
            {
                float* b = now.box[now.count];
                b[0] = (boxes[i].x0 + 1.0f) * 0.5f * float(w) - pad;
                b[2] = (boxes[i].x1 + 1.0f) * 0.5f * float(w) + pad;
                b[1] = (1.0f - boxes[i].y1) * 0.5f * float(h) - pad;
                b[3] = (1.0f - boxes[i].y0) * 0.5f * float(h) + pad;
                if (b[2] > b[0] && b[3] > b[1])
                    now.count++;
            }
            hud = now;
            for (int i = 0; i < s_fgLastHud.count && hud.count < 12; i++)
            {
                bool same = false;
                for (int k = 0; k < now.count && !same; k++)
                    same = std::fabs(now.box[k][0] - s_fgLastHud.box[i][0]) < 1.0f && std::fabs(now.box[k][1] - s_fgLastHud.box[i][1]) < 1.0f &&
                        std::fabs(now.box[k][2] - s_fgLastHud.box[i][2]) < 1.0f && std::fabs(now.box[k][3] - s_fgLastHud.box[i][3]) < 1.0f;
                if (!same)
                    std::copy(s_fgLastHud.box[i], s_fgLastHud.box[i] + 4, hud.box[hud.count++]);
            }
            s_fgLastHud = now;
            static int boxLines = 0;
            if (boxLines < 6 && s_fgCounts.pictures % 600 == 1)
            {
                boxLines++;
                std::string text;
                for (int i = 0; i < hud.count; i++)
                    text += std::format(" [{:.0f} {:.0f} {:.0f} {:.0f}]", hud.box[i][0], hud.box[i][1], hud.box[i][2], hud.box[i][3]);
                fprintf(stderr, "[framegen] HUD boxes (pixels of %ux%u, kept unwarped):%s\n", w, h, text.c_str());
            }
            // At 60 (FrameGen60Now): the lock holds no picture for a refresh, so each is placed here, as a present time
            // just after the refresh before its own (as VblankLock::PresentAt's). The game's: two refreshes past its
            // earliest (the display's deadline after now), the same delay always while pictures are made (the HUD up; the
            // first one after they start, its earliest), never with or before the last picture shown. So a refresh the
            // game leaves (its picture two refreshes or more after the last one's) is always there before its own, for a
            // made one: its earliest refresh with its GPU work done (the last ones' measured time) no later than that
            // one, else the last picture stays there (as without). A late game picture comes just after its vblank, a
            // refresh's deadline before the refresh it leaves: with one refresh of delay the made one never got there
            // (the Galaxy, 2026-11-29: all of them not ready in time); with two, all of them did. Until 2026-11-29 the
            // delay came only after a refresh the game left (that one never got a made picture) and went a second after
            // the last made picture: on the owner's Galaxy (60 + generation, the GPU held at 222-342 MHz by the phone's
            // battery profile, the game at 44-56 a second) 1-4 made pictures a second for the 7-10 refreshes it left,
            // each still a 33 ms picture; now 59-60 shown a second, vblank to screen 49 ms (32 before, 16 without).
            const int multiple = GuestVblank().HoldMultiple();
            const bool at60 = multiple == 1 && FrameGen60Now();
            const double refresh = GuestVblank().RefreshNs();
            const int64_t deadline = s_androidDeadlineNs > 0 ? s_androidDeadlineNs : int64_t(refresh) + 1'000'000;
            int64_t ready = NowNs() + 1'000'000;
            const int64_t r60 = int64_t(std::llround(refresh)), back60 = r60 - VblankLock::kHoldAfterRefreshNs;
            s_fg60Planned = false;
            if (!at60)
                s_fg60Hold = false;
            else
            {
                // NFSC_FG60_HOLD=1 (measuring): one refresh of delay.
                static const int holdRefreshes = [] {
                    const char* v = std::getenv("NFSC_FG60_HOLD");
                    const int n = v ? std::clamp(std::atoi(v), 1, 2) : 2;
                    if (v)
                        fprintf(stderr, "[framegen] at 60: the game's pictures held %d refreshes past their earliest (NFSC_FG60_HOLD)\n", n);
                    return n;
                }();
                const int64_t real = GuestVblank().RefreshAtOrAfter(ready + deadline + 1'000'000);
                const int64_t earliest60 = real > 0 ? real - back60 : 0;
                const int64_t held = earliest60 > 0 && s_fg60Hold ? earliest60 + int64_t(holdRefreshes) * r60 : earliest60;
                s_fg60RealAt = held > 0 ? std::max(held, s_fgRealAt ? s_fgRealAt + r60 : 0) : 0;
                const int64_t gr60 = s_fg60RealAt > 0 && s_fgRealAt ? std::llround(double(s_fg60RealAt - s_fgRealAt) / refresh) : 0;
                const bool hole = gr60 >= 2;
                // With no room on the GPU or none in the share (only with NFSC_FRAMEGEN_BRAKE=1 or NFSC_FRAMEGEN_SHARE=1:
                // measuring): nothing kept and no delay, presented as without it (when ready: FIFO), its place kept as
                // the last game picture's (for the next one's).
                const bool share = FgShareOn();
                if (share)
                    FgShareCount(kFgShare60, hole), s_fgShareKind = kFgShare60;
                const bool room = share ? s_fgShare[kFgShare60].share.Share() > 0.0 : !FgBrake() || FgGpuRoom(false);
                if (!room)
                {
                    keep = false;
                    framegen::Restart();
                    s_fgCounts.noRoom++;
                    s_fg60Hold = false;
                    s_fgRealAt = s_fg60RealAt;
                    s_fg60RealAt = 0;
                    return;
                }
                s_fg60Hold = true;
                if (!hole)
                {
                    s_fgCounts.inTime++;  // (kept: shown at its place, the refresh after the last one's)
                    return;
                }
            }
            // At 120 (generated in-between pictures, a guest vblank of 2 or more refreshes of a 120 Hz display): a made
            // picture for each of the game's, always (Smooth Motion's stay off: FrameGenMaking). Measuring only:
            // NFSC_FRAMEGEN_BRAKE=1, only while the GPU has room (FgGpuRoom); NFSC_FRAMEGEN_SHARE=1, for the share of the
            // game's that fits (one left out keeps the game's picture in the history when the next one gets a made
            // picture, else nothing kept and no GPU work).
            auto shareTake = [&](int kind) {
                FgShareCount(kind, true);
                s_fgShareKind = kind;
                video::BetweenShare& sh = s_fgShare[kind].share;
                if (sh.Take())
                    return true;
                s_fgCounts.shareOut++;
                if (!sh.NextTakes())
                {
                    keep = false;
                    framegen::Restart();
                }
                return false;
            };
            if (!at60 && multiple >= 2 && refresh < 10'500'000.0)
            {
                const bool allowed = FrameGen120Allowed();
                if (allowed && FgShareOn())
                {
                    if (!shareTake(kFgShare120))
                        return;
                }
                else if (!allowed || (FgBrake() && !FgGpuRoom(true)))
                {
                    keep = false;
                    framegen::Restart();
                    (allowed ? s_fgCounts.noRoom120 : s_fgCounts.off120)++;
                    return;
                }
            }
            // At 30 (the game at 30 on a 60 Hz display, a made picture between each two of its own) the same share
            // (else FrameGen30Count's pauses).
            else if (!at60 && multiple == 2 && GuestVblankDivider() == 2 && FgShareOn() && !shareTake(kFgShare30))
                return;
            if (!framegen::Paired(w, h))
            {
                s_fgCounts.warm++;
                return;
            }
            // Its place between the last game picture shown and its own (a refresh after the made one): from the
            // made picture's present time, VblankLock::PresentAt moved for the display's deadline as RunFrame does.
            int64_t at = at60 ? 0 : GuestVblank().PresentAt(vblank, shift);
            if (at60)
            {
                // The made one on the refresh before the game's (the one it leaves), when its GPU work can be done for it.
                ready += int64_t(std::min(8.0, 1.5 * framegen::RecentGpuMs()) * 1e6);
                const int64_t made = GuestVblank().RefreshAtOrAfter(ready + deadline + 1'000'000);
                const int64_t madeEarliest = made > 0 ? made - back60 : 0;
                at = s_fg60RealAt > 0 ? s_fg60RealAt - r60 : 0;
                if (madeEarliest <= 0 || at <= 0 || madeEarliest > at + r60 / 2)
                {
                    s_fgCounts.late60++;  // (the game's picture at its place, the last one on screen a refresh more)
                    return;
                }
                if (FgShareOn() && !s_fgShare[kFgShare60].share.Take())
                {
                    s_fgCounts.shareOut++;  // (kept: the game's picture presented as when none is needed)
                    return;
                }
            }
            if ((multiple < 2 && !at60) || at <= 0 || !s_fgRealAt)
            {
                s_fgCounts.gap++;
                return;
            }
            // On the game-time pace (GamePaceOn, PaceGamePicture) RunFrame puts the made picture on the pace, never with
            // or before the last game picture, and the game's own a refresh after it: when the pace held the last game
            // picture a refresh past its own (the game at 60 on the owner's Galaxy at 120, for seconds at a time), this
            // picture's own refresh is no later than that one, and every made picture was left out here as too far
            // apart (60 shown, then 120 when the pace came a refresh sooner). Its place is the refresh after the last
            // game picture then, as RunFrame will put it.
            static const bool afterLast = [] { const char* v = std::getenv("NFSC_FG_AFTERLAST"); return !(v && v[0] == '0'); }();  // (=0: measuring)
            if (afterLast && !at60 && multiple >= 2 && at < s_fgRealAt + int64_t(std::llround(refresh)) - int64_t(refresh / 2.0))
                at = s_fgRealAt + int64_t(std::llround(refresh));
            int64_t target = at - VblankLock::kHoldAfterRefreshNs + int64_t(std::llround(refresh));
            for (int k = 0; k < 4 && !at60 && target - ready < deadline + 1'000'000; k++)  // (at 60: checked above)
            {
                at += int64_t(std::llround(refresh));
                target += int64_t(std::llround(refresh));
            }
            const double gap = double(at - s_fgRealAt);
            if (gap < 0.5 * refresh || gap > 8.5 * refresh)
            {
                s_fgCounts.gap++;  // (the last game picture long ago: a load, a pause; or not before this one)
                return;
            }
            const double g = std::round(gap / refresh);
            if (at60 && g > 2.0)
            {
                s_fgCounts.gap++;  // (at 60: the game under 20 a second there; too much motion for one picture between)
                return;
            }
            t = float(g / (g + 1.0));
            make = true;
            s_fg60Planned = at60;
            if (s_fgShareKind >= 0)
                s_fgShare[s_fgShareKind].made++;
            // Fill: the refreshes between the last game picture's and this made picture's (g - 1 of them) get made
            // pictures too, the latest ones first, each where the display's deadline still lets it be shown.
            s_fgMore = 0;
            s_fgPlannedAt = at;
            if (const int fill = FrameGenFill(); fill > 0 && g >= 2.0)
            {
                const int e = std::min(fill, int(g) - 1);
                s_fgCounts.moreAsked += uint64_t(e);
                int ok = 0;
                for (int k = 1; k <= e; k++)
                {
                    const int64_t moreTarget = target - int64_t(std::llround(double(k) * refresh));
                    if (moreTarget - ready < deadline + 1'000'000)
                        break;
                    ok = k;
                }
                s_fgCounts.moreDeadline += uint64_t(e - ok);
                for (int j = 0; j < ok; j++)  // in their order on screen: the earliest first
                    s_fgMoreT[j] = float((g - double(ok) + double(j)) / (g + 1.0));
                s_fgMore = ok;
            }
        }

        // A line every 10 s while pictures are made or chosen (main thread, after a present).
        void FrameGenLog()
        {
            const int64_t now = NowNs();
            {
                // A window line when generated pictures are chosen or not (NFSC_FRAMEGEN_ALT's turns) and every 10 s:
                // pictures shown a second, as the driver reports them, by kind; gaps between them in refreshes.
                FrameGenWindow& fw = s_fgWin;
                const int chosen = FrameGenChosen() ? 1 : 0;
                if (!fw.since)
                    fw.since = now, fw.chosen = chosen;
                if (chosen != fw.chosen || now - fw.since >= 10'000'000'000)
                {
                    const double sec = fw.lastOn > fw.firstOn ? double(fw.lastOn - fw.firstOn) / 1e9 : 0.0;
                    // (A 120 Hz display only; at 60 too while NFSC_FRAMEGEN60 says, for its A/B.)
                    static const bool at60Env = std::getenv("NFSC_FRAMEGEN60") != nullptr;
                    if (sec > 1.0 && fw.shown > 1 && (fw.chosen || s_androidHz > 100.0 || at60Env))
                        fprintf(stderr, "[framegen] window %s, %.1f s: %.1f pictures shown a second (the game's %.1f, made %.1f, redrawn in-between "
                                        "%.1f); gaps of 0/1/2/3/4/5+ refreshes %llu/%llu/%llu/%llu/%llu/%llu\n",
                            fw.chosen ? "generated" : "redrawn", sec, double(fw.shown - 1) / sec, double(fw.game) / sec, double(fw.made) / sec,
                            double(fw.between) / sec, (unsigned long long)fw.gaps[0], (unsigned long long)fw.gaps[1], (unsigned long long)fw.gaps[2],
                            (unsigned long long)fw.gaps[3], (unsigned long long)fw.gaps[4], (unsigned long long)fw.gaps[5]);
                    fw = {};
                    fw.since = now;
                    fw.chosen = chosen;
                }
            }
            if (!s_fgLogAt)
                s_fgLogAt = now;
            if (now - s_fgLogAt < 10'000'000'000)
                return;
            const double sec = double(now - s_fgLogAt) / 1e9;
            s_fgLogAt = now;
            const framegen::Stats st = framegen::TakeStats();
            FrameGenCounts& c = s_fgCounts;
            if (c.pictures && (c.made || FrameGenChosen()))
                fprintf(stderr, "[framegen] last %.0f s: %llu pictures made between %llu of the game's (%.1f a second; made %.1f a second, %llu "
                                "game pictures after them, %llu with a newer one already waiting), t %.2f on average; not made: %llu warming up, "
                                "%llu the HUD not up, %llu a menu of ours, %llu not chosen or not 120 Hz, %llu too far apart, %llu HDR, %llu in time, "
                                "%llu not ready for the refresh left and %llu no room on the GPU (at 60); GPU "
                                "%.2f ms a made picture (max %.2f, %u measured), its passes: luma levels %.2f, field %.2f, picture %.2f%s\n",
                    sec, (unsigned long long)c.made, (unsigned long long)c.pictures, double(c.pictures) / sec, double(c.made) / sec,
                    (unsigned long long)c.followed, (unsigned long long)c.replaced, c.made ? c.tSum / double(c.made) : 0.0,
                    (unsigned long long)c.warm, (unsigned long long)c.menu, (unsigned long long)c.settings, (unsigned long long)c.chosen,
                    (unsigned long long)c.gap, (unsigned long long)c.format, (unsigned long long)c.inTime, (unsigned long long)c.late60,
                    (unsigned long long)c.noRoom, st.gpuN ? st.gpuMs / st.gpuN : 0.0,
                    st.gpuMaxMs, st.gpuN, st.gpuN ? st.levelsMs / st.gpuN : 0.0, st.gpuN ? st.fieldMs / st.gpuN : 0.0,
                    st.gpuN ? st.composeMs / st.gpuN : 0.0,
                    (c.moreAsked ? std::format("; fill: {} more made pictures ({} asked for, {} left out for the deadline), GPU {:.2f} ms each "
                                               "({} measured)", c.more, c.moreAsked, c.moreDeadline, st.moreN ? st.moreMs / st.moreN : 0.0, st.moreN)
                                 : std::string())
                        .append(c.noRoom120 || c.off120 ? std::format("; at 120: {} with no room on the GPU, {} in turns without (NFSC_FRAMEGEN120)",
                                                              c.noRoom120, c.off120)
                                                        : std::string())
                        .append(c.shareOut ? std::format("; {} left out to keep the game's own rate (the share that fits)", c.shareOut)
                                           : std::string())
                        .c_str());
            c = {};
            for (int k = 0; k < 3; k++)
            {
                uint64_t windows = 0, falls = 0;
                double average = 0.0;
                video::BetweenShare& sh = s_fgShare[k].share;
                sh.TakeStats(windows, average, falls);
                if (windows)
                    fprintf(stderr, "[framegen] at %s, last %.0f s: made pictures for %.0f %% of the game's that could have one, on average (now "
                                    "%.0f %%: room on the GPU for %.0f %%, the cap %.0f %%), %llu falls for the game's rate\n",
                        kFgShareNames[k], sec, average * 100.0, sh.Share() * 100.0, sh.Fit() * 100.0, sh.Cap() * 100.0,
                        (unsigned long long)falls);
            }
        }
    }
#endif

    bool RunFrame()
    {
        DeliverTestAppEvents();
        ui::Tick();
        platform::thermal::Poll();  // about once a second
        memstatus::Poll();          // iOS: the memory footprint, once a minute
#if defined(__APPLE__) && TARGET_OS_IOS
        platform::ios::PollBattery();  // every 5 seconds
#endif
        ScriptedWindowSizes();
        // SIGTERM, SIGINT, SIGHUP (platform/quit_signals.h): the window's
        // way out, from the game, the installer or the startup error page.
        if (quitsignals::Requested())
            return false;
        SDL_Event e;
        while (SDL_PollEvent(&e))
        {
            ui::ProcessEvent(e);
            hid::HandleEvent(e);
            if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
                return false;
            if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED || e.type == SDL_EVENT_WINDOW_RESIZED ||
                e.type == SDL_EVENT_WINDOW_METAL_VIEW_RESIZED || e.type == SDL_EVENT_DISPLAY_ORIENTATION)
            {
                // Only a reason to look: CheckSwapchain compares the surface
                // with the swapchain, once the app is active (a size seen
                // while it isn't may be iOS's snapshot of it, or SDL's guess).
                s_swapPolicy.SizeChanged();
#if defined(__APPLE__) && TARGET_OS_IOS
                if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED)
                    fprintf(stderr, "[video] window pixels %dx%d%s%s\n", e.window.data1, e.window.data2,
                        s_background.load(std::memory_order_acquire) ? " (app inactive: checked after the resume)" : "", GeometryNote().c_str());
#elif defined(__ANDROID__)
                // (A bug report: the surface the phone gave the game, as it changes: a split screen, a fold, a rotation.)
                if (e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED)
                    fprintf(stderr, "[video] window pixels %dx%d%s\n", e.window.data1, e.window.data2,
                        s_background.load(std::memory_order_acquire) ? " (app inactive)" : "");
#endif
            }
#ifdef __ANDROID__
            // Events a bug report needs and nothing else logs (rare: no frame pays for them).
            if (e.type == SDL_EVENT_LOW_MEMORY)
            {
                long long availableKb = -1;
                if (FILE* f = fopen("/proc/meminfo", "r"))
                {
                    char line[128];
                    while (fgets(line, sizeof(line), f))
                        if (sscanf(line, "MemAvailable: %lld kB", &availableKb) == 1)
                            break;
                    fclose(f);
                }
                fprintf(stderr, "[memory] Android says memory is low (%lld MB available)\n", availableKb / 1024);
            }
            else if (e.type == SDL_EVENT_AUDIO_DEVICE_ADDED || e.type == SDL_EVENT_AUDIO_DEVICE_REMOVED)
                fprintf(stderr, "[audio] %s device %s (id %u)\n", e.adevice.recording ? "a recording" : "an output",
                    e.type == SDL_EVENT_AUDIO_DEVICE_ADDED ? "added" : "removed", unsigned(e.adevice.which));
#endif
            if (e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED || e.type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED)
                UpdateRefreshMultiple(SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(s_window)));
            if (e.type == SDL_EVENT_WINDOW_RESIZED)
                RememberWindowSize();
            else if (e.type == SDL_EVENT_WINDOW_FOCUS_GAINED || e.type == SDL_EVENT_WINDOW_FOCUS_LOST)
                s_focused.store(e.type == SDL_EVENT_WINDOW_FOCUS_GAINED, std::memory_order_relaxed);
            else if (e.type == SDL_EVENT_WINDOW_MINIMIZED || e.type == SDL_EVENT_WINDOW_HIDDEN || e.type == SDL_EVENT_WINDOW_OCCLUDED)
                s_visible.store(false, std::memory_order_relaxed);
            else if (e.type == SDL_EVENT_WINDOW_RESTORED || e.type == SDL_EVENT_WINDOW_SHOWN || e.type == SDL_EVENT_WINDOW_EXPOSED ||
                e.type == SDL_EVENT_WINDOW_MAXIMIZED)
                s_visible.store(true, std::memory_order_relaxed);
#ifdef _WIN32
            else if (e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED || e.type == SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED ||
                e.type == SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED)
            {
                // Another display, or its refresh rate changed in Windows'
                // settings: logged, and the refresh multiple (NoteDisplay).
                NoteDisplay(e.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED ? "the window moved to another display" : "a display's mode changed");
            }
#endif
            else if (e.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN || e.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN)
            {
                // The window's state only. A change the game didn't ask for
                // (the green button or Window > Enter Full Screen on a Mac, a
                // window manager's key, a macOS fullscreen Space that didn't
                // open at launch) lasts this session: the Fullscreen setting,
                // the player's choice, still decides the next launch.
                const bool on = e.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN;
                if (s_fullscreen.WindowIs(on) == FullscreenPolicy::Change::System)
                    fprintf(stderr, "[video] fullscreen %s by the system (the window's fullscreen button or menu, or the window "
                        "manager), for this session; the Fullscreen setting (%s) is unchanged and decides the next launch\n",
                        on ? "on" : "off", settings::GetBool(settings::Id::Fullscreen) ? "On" : "Off");
#if defined(__APPLE__) && !TARGET_OS_IOS
                // SDL took the title bar off the picture for the fullscreen
                // Space: back on here, in the event loop, after SDL's own
                // callbacks (platform/macos_window.h says why not sooner).
                int windowW = 0, windowH = 0;
                if (!on && platform::macos::RestoreAfterFullscreen(s_window) && SDL_GetWindowSize(s_window, &windowW, &windowH))
                    fprintf(stderr, "[video] the title bar over the picture again (window %dx%d)\n", windowW, windowH);
#endif
            }
        }
        // Without the queue lock: the command processor's submits take it,
        // and the main thread would hold it nearly all the suspension.
        if (s_background.load(std::memory_order_acquire))
        {
            // A rumble the game asked for can last seconds: it stops with
            // the game (here, not inside UIKit's callback).
            if (!s_inputSuspended)
            {
                hid::Suspend();
                s_inputSuspended = true;
            }
            SDL_Delay(16);
            return true;
        }
        if (s_inputSuspended)
        {
            hid::Resume();  // the game's last rumble again
            s_inputSuspended = false;
        }
        CheckSwapchain();
        SuspendAudit();
        hid::SetBlocked(ui::CapturingInput());
        hid::Update();
        ApplySettings();
        MaybeRefreshNotice();
        if (!s_swapchain && !CreateSwapchain())
        {
            SDL_Delay(16);
            return true;
        }
        // Held until the frame that uses the renderer's image is submitted
        // (ReleaseFrontImage waits for it before that image is destroyed).
        std::unique_lock frontLock(s_frontUseMutex);
        std::vector<uint32_t> pixels;
        uint32_t w = 0, h = 0, aspectW = 0, aspectH = 0;
        VkImage gpuImage = VK_NULL_HANDLE;
        FloatFrame floatFrame;
        int64_t frameVblank = 0;
        float frameBetween = 0.0f;  // an in-between picture: its fraction of the step
        float frameShift = 0.0f;    // a real picture shown that much of a vblank early (a step's own picture drawn between)
        int64_t frameTarget = 0;    // when to show it (HFR on a grid that isn't a multiple of 60 Hz; 0: the usual way)
        int64_t frameDesired = 0;   // macOS: when it is to be shown (0: when ready)
        int frameMade = 0;  // Android, frame generation: 1 a made picture (the game's picture follows), 2 the game's after it,
                            // 3 a fill picture (the pair's own made picture follows)
        int64_t frameFixedAt = 0;  // Android, frame generation: a queued made picture's present time
        bool frameHasSteps = false;  // a game picture whose world steps are known (the game-time pace)...
        uint32_t frameSteps = 0;     // ... and they (the world steps run since launch when it was rendered)
        VkImage fgQueuedKept = VK_NULL_HANDLE;  // ... and for the pair's own, the game's picture to follow it
        uint64_t tookSeq = 0;  // a game picture taken from the renderer now (its s_pendingSeq): NFSC_FRONT_WAIT's
        {
            std::lock_guard lock(s_pendingMutex);
#if defined(__APPLE__)
            const bool realFirst = false;  // the Mac shows each at its time (desiredPresentTime): in-between first, as M2/M3
#else
            const bool realFirst = s_pendingNew && s_pendingSeq < s_betweenSeq;
#endif
#if defined(__ANDROID__) && defined(SB_GAME_CARBON)
            if (s_fgQueued > 0)
            {
                // Frame generation, fill: the next made picture of the pair, at its refresh.
                const QueuedMade q = s_fgQueue[0];
                for (int i = 1; i < s_fgQueued; i++)
                    s_fgQueue[i - 1] = s_fgQueue[i];
                s_fgQueue[--s_fgQueued] = {};
                gpuImage = q.image;
                w = q.width;
                h = q.height;
                aspectW = q.aspectW;
                aspectH = q.aspectH;
                frameVblank = q.vblank;
                frameShift = q.shift;
                frameTarget = q.target;
                frameMade = q.made;
                frameFixedAt = q.at;
                fgQueuedKept = q.kept;
                s_frameComponents = 0;  // (ours: RGBA8 as it is)
            }
            else
#endif
#ifdef __ANDROID__
            if (s_follow.image)
            {
                // Frame generation: the game's picture a refresh after its made one, before any newer.
                gpuImage = s_follow.image;
                w = s_follow.width;
                h = s_follow.height;
                aspectW = s_follow.aspectW;
                aspectH = s_follow.aspectH;
                frameVblank = s_follow.vblank;
                frameShift = s_follow.shift;
                frameTarget = s_follow.target;
                frameMade = 2;
                s_frameComponents = 0;  // (the history's copy: RGBA8 as it is)
                s_follow = {};
            }
            else
#endif
            if (s_betweenNew && !realFirst)
            {
                gpuImage = s_betweenImage;
                s_betweenImage = VK_NULL_HANDLE;
                s_frameComponents = s_betweenComponents;
                floatFrame = s_betweenFloat;
                s_betweenFloat = {};
                w = s_betweenWidth;
                h = s_betweenHeight;
                aspectW = s_betweenAspectW;
                aspectH = s_betweenAspectH;
                s_betweenNew = false;
                frameVblank = s_betweenVblank;
                frameBetween = s_betweenT;
                frameTarget = s_betweenTarget;
            }
            else if (s_pendingNew)
            {
                pixels.swap(s_pending);
                gpuImage = s_pendingImage;
                s_pendingImage = VK_NULL_HANDLE;
                s_frameComponents = s_pendingComponents;
                floatFrame = s_pendingFloat;
                s_pendingFloat = {};
                w = s_pendingWidth;
                h = s_pendingHeight;
                aspectW = s_pendingAspectW;
                aspectH = s_pendingAspectH;
                s_pendingNew = false;
                frameVblank = s_pendingVblank;
                frameShift = s_pendingShift;
                frameTarget = s_pendingTarget;
                frameHasSteps = s_pendingHasSteps;
                frameSteps = s_pendingSteps;
                s_pendingHasSteps = false;
                tookSeq = s_pendingSeq;
            }
        }
        const bool upload = !pixels.empty();
        s_lastFreshImage = gpuImage != VK_NULL_HANDLE;  // this frame is new (not a redraw)
        if (!upload && !s_lastFreshImage)
            frameVblank = 0;
        if (upload || gpuImage)
        {
            s_lastImage = gpuImage;  // null: the CPU path's frame stays in s_source
            s_lastComponents = s_frameComponents;
            s_lastFloat = floatFrame;
            s_lastWidth = w;
            s_lastHeight = h;
            s_lastAspectW = aspectW;
            s_lastAspectH = aspectH;
            {
                const auto now = std::chrono::steady_clock::now();
                if (s_firstGameFrame == std::chrono::steady_clock::time_point{})
                    s_firstGameFrame = s_flowingSince = now;
                else if (now - s_lastGameFrame > std::chrono::duration<double, std::milli>(RefreshNotice::kGapMs))
                    s_flowingSince = now;
                // A new scene (the game's pictures back after more than 1.5 s without a resume of ours or of the app:
                // a load, a new race): the hold may try an earlier refresh again once (VblankLock::NewScene).
                static int64_t lastGameNs = 0;
                const int64_t gameNs = NowNs();
                if (lastGameNs && gameNs - lastGameNs > 1'500'000'000 && guesttime::LastResumeNs() < lastGameNs)
                    GuestVblank().NewScene();
                lastGameNs = gameNs;
                s_lastGameFrame = now;
            }
            ui::NoteGameFrame();
        }
        else
        {
            if (!ui::WantsFrames())
            {
                frontLock.unlock();
                SDL_Delay(2);
                return true;
            }
            // The game has stopped presenting (loading, or not started yet):
            // keep the UI moving at about 60 Hz over the last frame. While
            // the game presents, the UI rides its frames; a redraw between
            // them would only delay the next one behind the vblank.
            // Android (Mali): 100 ms. A race on a slow phone has 40-60 ms frames: at 50 ms nearly every frame
            // got a redraw too, the whole picture and the touch controls again (~3.5 ms of a Mali-G52 each)
            // right when the GPU was the bottleneck. NFSMW_REDRAW_AFTER_MS overrides.
            static const auto redrawAfter = std::chrono::milliseconds([] {
                const char* v = std::getenv("NFSMW_REDRAW_AFTER_MS");
#ifdef __ANDROID__
                return v ? std::atoi(v) : 100;
#else
                return v ? std::atoi(v) : 50;
#endif
            }());
            auto now = std::chrono::steady_clock::now();
            if (now - s_lastGameFrame < redrawAfter || now - s_lastPresent < std::chrono::milliseconds(15))
            {
                frontLock.unlock();
                SDL_Delay(1);
                return true;
            }
#ifdef __ANDROID__
            if (s_clearPortPicture.exchange(false))
            {
                s_lastImage = VK_NULL_HANDLE;  // the port's preview picture taken away
                s_lastWidth = s_lastHeight = 0;
            }
#endif
            gpuImage = s_lastImage;
            s_frameComponents = s_lastComponents;
            floatFrame = s_lastFloat;
            w = s_lastWidth;
            h = s_lastHeight;
            aspectW = s_lastAspectW;
            aspectH = s_lastAspectH;
            if (!gpuImage && !(s_source && s_sourceWidth == w && s_sourceHeight == h))
                w = h = 0;
        }
        const bool haveSource = w && h;
#if defined(__ANDROID__) && defined(SB_GAME_CARBON)
        // Frame generation (video/frame_gen.h): this game picture into the history, and with the last one there the
        // picture between them, presented now; the game's own then follows a refresh later (put back as pending).
        bool fgKeep = false, fgMake = false;
        float fgT = 0.5f;
        framegen::Hud fgHud;
        if (gpuImage && !upload && frameMade == 0 && frameBetween == 0.0f && frameVblank)
        {
            NotePanelWant(floatFrame.image != VK_NULL_HANDLE);
            FrameGenDecide(w, h, floatFrame.image != VK_NULL_HANDLE, frameVblank, frameShift, fgKeep, fgMake, fgT, fgHud);
        }
#endif
        s_frameFloat = haveSource && gpuImage ? floatFrame : FloatFrame{};
        const bool uiFrame = s_uiReady && ui::BeginFrame();
        // Screenshots asked for (CaptureFrame): this frame's game image,
        // taken before the UI is drawn over it. Without one, none.
        std::vector<std::promise<CapturedFrame>> captures;
        {
            std::lock_guard lock(s_captureMutex);
            captures.swap(s_captureRequests);
        }
        if (!captures.empty() && !(haveSource && (s_swapReadable || s_swapHdr)))
        {
            for (auto& promise : captures)
                promise.set_value({});
            captures.clear();
        }
        std::vector<RegionRequest> regions;
        {
            std::lock_guard lock(s_captureMutex);
            regions.swap(s_regionRequests);
        }
        if (!regions.empty() && !(haveSource && s_swapReadable))
        {
            for (auto& r : regions)
                r.promise.set_value({});
            regions.clear();
        }
        RegionCapture gameCapture;
        std::vector<RegionCapture> regionCaptures;

        Frame& f = s_frames[s_frameIndex];
#ifdef __ANDROID__
        const int64_t fenceFrom = NowNs();
#endif
        vkWaitForFences(s_device, 1, &f.inFlight, VK_TRUE, UINT64_MAX);
#ifdef __ANDROID__
        const int64_t fenceTo = NowNs();
#endif
#ifdef __ANDROID__
        framegen::SlotDone(s_frameIndex);
#endif
        for (auto& [capture, promise] : f.pendingRegions)
            promise.set_value(FinishRegionCapture(capture));
        f.pendingRegions.clear();
        ReadHdrAverage();
        if (s_swapHdr)
        {
            // The current headroom follows the brightness slider and rises
            // once EDR content is up; the composite's push constant takes it
            // every frame, after the frame-average limiter.
            if (s_swapPq)
            {
                s_hdrPeakBase = float(s_hdrStrength);
                s_hdrStatus = std::format("HDR10 (PQ), up to {:.0f} nits", float(s_hdrStrength) * s_hdrPaperWhite);
            }
            else
            {
#if defined(__APPLE__) && !TARGET_OS_IOS
                s_hdrHeadroom = platform::macos::DisplayHeadroom(s_window);
#endif
                // Logged when it moves by 0.1 or more (the brightness slider,
                // EDR ramping up, another display), so a bug report says what
                // headroom the picture actually had: macOS gives less of it
                // the brighter the screen is set.
                static float loggedHeadroom = 0.0f;
                if (std::fabs(s_hdrHeadroom - loggedHeadroom) >= 0.1f)
                {
                    fprintf(stderr, "[video] EDR headroom %.2f (peak %.2fx of HDR Strength %dx)\n", s_hdrHeadroom,
                        std::min(hdr::PeakForHeadroom(s_hdrHeadroom), float(s_hdrStrength)), s_hdrStrength);
                    loggedHeadroom = s_hdrHeadroom;
                }
                s_hdrPeakBase = std::min(hdr::PeakForHeadroom(s_hdrHeadroom), float(s_hdrStrength));
                s_hdrStatus = std::format("Extended Linear (EDR), up to {:.2f}x (headroom {:.2f})", s_hdrPeakBase, s_hdrHeadroom);
            }
            s_hdrPeak = hdr::FramePeak(s_hdrPeakBase, s_hdrAverage.smoothed);
        }
        if (game::covers::Enabled())
            CoverCheckHarvest(s_frameIndex);
        if (f.timed)
        {
            uint64_t ts[3];
            if (vkGetQueryPoolResults(s_device, s_timestamps, s_frameIndex * 3, 3, sizeof(ts), ts, sizeof(uint64_t),
                    VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && ts[2] >= ts[1] && ts[1] >= ts[0])
            {
                s_postFrames++;
                s_postAaNs += uint64_t(double(ts[1] - ts[0]) * s_timestampPeriod);
                s_postNs += uint64_t(double(ts[2] - ts[0]) * s_timestampPeriod);
                if (s_upscaleAb)
                {
                    const int k = int(f.pass);
                    s_abFrames[k]++;
                    s_abNs[k] += uint64_t(double(ts[2] - ts[0]) * s_timestampPeriod);
                    s_abAaNs[k] += uint64_t(double(ts[1] - ts[0]) * s_timestampPeriod);
                    if ((s_abFrames[0] + s_abFrames[1] + s_abFrames[2]) % 600 == 0)
                    {
                        std::string text;
                        for (upscale::Pass pass : { upscale::Pass::Bicubic, upscale::Pass::Fsr1, upscale::Pass::Linear })
                        {
                            const int i = int(pass);
                            if (s_abFrames[i])
                                text += std::format(" | {}: {:.3f} ms (AA {:.3f} ms) over {} frames", upscale::PassName(pass),
                                    double(s_abNs[i]) / 1e6 / double(s_abFrames[i]), double(s_abAaNs[i]) / 1e6 / double(s_abFrames[i]), s_abFrames[i]);
                            s_abFrames[i] = s_abNs[i] = s_abAaNs[i] = 0;
                        }
                        fprintf(stderr, "[upscale-ab] post-processing GPU per frame%s\n", text.c_str());
                    }
                }
            }
            f.timed = false;
        }
        if (f.sourceView)
        {
            rpfb::DestroyImageView(s_device, f.sourceView, nullptr);  // the last use of this frame slot has finished
            f.sourceView = VK_NULL_HANDLE;
        }
        if (f.aaOnceView)
        {
            rpfb::DestroyImageView(s_device, f.aaOnceView, nullptr);
            f.aaOnceView = VK_NULL_HANDLE;
        }
        uint32_t imageIndex;
#ifdef __ANDROID__
        if (f.acquiredPending)  // (a frame that returned between its acquire and its submit)
        {
            vkWaitForFences(s_device, 1, &f.acquired, VK_TRUE, UINT64_MAX);
            vkResetFences(s_device, 1, &f.acquired);
            f.acquiredPending = false;
        }
        const bool acquireFence = AcquireFence();
        VkResult acquire;
        for (;;)
        {
            // With presents handed to the present thread the acquire can't hold the swapchain's lock while it waits for
            // a buffer only their present frees (the display froze so, 2026-11-27): 2 ms at a time, the lock let go
            // between (VK_TIMEOUT leaves the semaphore and the fence alone).
            bool waiting;
            {
                std::lock_guard lock(s_pjMutex);
                waiting = s_pjInFlight > 0;
            }
            {
                std::lock_guard swap(s_swapMutex);  // (the present thread's presents)
                acquire = vkAcquireNextImageKHR(s_device, s_swapchain, waiting ? 2'000'000 : UINT64_MAX, f.imageAvailable,
                    acquireFence ? f.acquired : VK_NULL_HANDLE, &imageIndex);
            }
            if (acquire != VK_TIMEOUT && acquire != VK_NOT_READY)
                break;
            std::unique_lock lock(s_pjMutex);
            s_pjCv.wait_for(lock, std::chrono::milliseconds(2));
        }
        f.acquiredPending = acquireFence && (acquire == VK_SUCCESS || acquire == VK_SUBOPTIMAL_KHR);
#else
        VkResult acquire = vkAcquireNextImageKHR(s_device, s_swapchain, UINT64_MAX, f.imageAvailable, VK_NULL_HANDLE, &imageIndex);
#endif
#ifdef __ANDROID__
        {
            const double fenceMs = double(fenceTo - fenceFrom) / 1e6, acquireMs = double(NowNs() - fenceTo) / 1e6;
            Ritmo& r = s_ritmo;
            r.frames++;
            r.fenceMs += fenceMs;
            r.fenceMax = std::max(r.fenceMax, fenceMs);
            r.acquireMs += acquireMs;  // (with the work between the two: a few tenths of a millisecond)
            r.acquireMax = std::max(r.acquireMax, acquireMs);
        }
#endif
#ifdef __ANDROID__
        // The window's surface goes with the app to the background: rebuilt
        // like an out-of-date swapchain (CreateSwapchain makes the surface again).
        if (acquire == VK_ERROR_SURFACE_LOST_KHR)
        {
            s_surfaceLost = true;
            acquire = VK_ERROR_OUT_OF_DATE_KHR;
        }
#endif
        // Either is for the next frame's CheckSwapchain, which runs before
        // its acquire (one decision a frame: the policy counts in frames).
        if (acquire == VK_SUBOPTIMAL_KHR && !s_identityOnTurned)
            s_swapPolicy.Reported(SurfaceResult::Suboptimal);  // this frame is drawn and presented anyway
        if (acquire == VK_ERROR_OUT_OF_DATE_KHR)
        {
            s_swapPolicy.Reported(SurfaceResult::OutOfDate);
            // Screenshots wait for the next frame drawn.
            std::lock_guard lock(s_captureMutex);
            for (auto& promise : captures)
                s_captureRequests.push_back(std::move(promise));
            return true;
        }
#ifdef __ANDROID__
        PresentFenceFree(f.presentSeq);
        f.presentSeq = 0;
#endif
        vkResetFences(s_device, 1, &f.inFlight);

        if (upload)
        {
            EnsureSource(w, h);
            EnsureStaging(f, VkDeviceSize(w) * h * 4);
            memcpy(f.stagingMapped, pixels.data(), size_t(w) * h * 4);
        }

        VkCommandBuffer cmd = f.cmd;
        vkResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        pushfb::BeginCommandBuffer(cmd, &bi);

#if defined(__ANDROID__) && defined(SB_GAME_CARBON)
        VkImage fgKept = fgQueuedKept;  // the game's picture as kept, to follow the made one
        QueuedMade fgNext[3];  // fill: what this frame's present queues (the rest of the pair's made pictures)
        int fgNextCount = 0;
        if (fgKeep)
        {
            if (framegen::SizeChanges(w, h))
                for (uint32_t i = 0; i < FRAMES_IN_FLIGHT; i++)  // (the old images' last uses; this slot's fence is reset)
                    if (i != s_frameIndex)
                        vkWaitForFences(s_device, 1, &s_frames[i].inFlight, VK_TRUE, UINT64_MAX);
            // NFSC_FRAMEGEN_AA_ONCE: the game's picture anti-aliased once (the presenter's AA pass, kAaCs, at 1:1) into
            // s_aaOnce, and the frame generator takes that one: its pictures are drawn without the AA.
            VkImage fgReal = gpuImage;
            uint32_t fgComponents = s_frameComponents;
            const bool aaOnce = FrameGenAaOnce() && AaEnabled() && !port::look::Current().active && EnsurePostProcessing() &&
                EnsureAaOnceImage(w, h);
            if (aaOnce != s_fgHistoryAa)
            {
                framegen::Restart();  // (the history's pictures were made the other way)
                s_fgHistoryAa = aaOnce;
            }
            if (aaOnce)
            {
                VkImageViewCreateInfo vci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
                vci.image = gpuImage;
                vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
                vci.format = VK_FORMAT_R8G8B8A8_UNORM;
                vci.components.a = VK_COMPONENT_SWIZZLE_ONE;
                VkImageViewUsageCreateInfo viewUsage{ VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO };
                if (s_frameComponents)
                {
                    vci.components = { VkComponentSwizzle(s_frameComponents & 0xFF), VkComponentSwizzle((s_frameComponents >> 8) & 0xFF),
                        VkComponentSwizzle((s_frameComponents >> 16) & 0xFF), VkComponentSwizzle((s_frameComponents >> 24) & 0xFF) };
                    viewUsage.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
                    vci.pNext = &viewUsage;
                }
                vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
                rpfb::CreateImageView(s_device, &vci, nullptr, &f.aaOnceView);
                VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
                mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
                mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
                Barrier(cmd, s_aaOnce.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_SHADER_WRITE_BIT,
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
                // The band as the post-processing keeps it (the last picture's view scales: the same between pictures).
                const char* bf = std::getenv("NFSMW_BAND_FILTER");
                const video::FrameBand band = video::BandOf(w, h, s_lastScaleX, s_lastScaleY);
                const bool bandOn = !(bf && bf[0] == '0') && (band.x0 > 0 || band.x1 < int32_t(w) || band.y0 > 0 || band.y1 < int32_t(h));
                VkDescriptorImageInfo in{ s_post.sampler, f.aaOnceView, VK_IMAGE_LAYOUT_GENERAL };
                VkDescriptorImageInfo outImg{ VK_NULL_HANDLE, s_aaOnce.view, VK_IMAGE_LAYOUT_GENERAL };
                VkWriteDescriptorSet writes[2] = {
                    { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &in, nullptr, nullptr },
                    { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &outImg, nullptr, nullptr },
                };
                struct
                {
                    int32_t width, height;
                    float subpixel;
                    uint32_t bandOn;
                    int32_t band[4];
                } pc = { int32_t(w), int32_t(h), 0.5f, bandOn ? 1u : 0u, { band.x0, band.x1, band.y0, band.y1 } };
                static_assert(sizeof(pc) == 32);
                vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s_post.aa);
                s_post.pushDescriptorSet(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s_post.aaLayout, 0, 2, writes);
                vkCmdPushConstants(cmd, s_post.aaLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
                vkCmdDispatch(cmd, (w + 7) / 8, (h + 7) / 8, 1);
                Barrier(cmd, s_aaOnce.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
                fgReal = s_aaOnce.image;
                fgComponents = 0;
            }
            const framegen::Gpu g{ s_device, s_physical, s_queueFamily, FindMemoryType, pushfb::Push() };
            framegen::Out out;
            if (!framegen::Record(g, cmd, s_frameIndex, fgReal, w, h, fgMake, fgT, fgHud, out, fgComponents, s_fgMoreT,
                    fgMake ? s_fgMore : 0))
                framegen::Restart();
            else if (!out.made && out.kept && aaOnce)
            {
                // No picture made before it (at 60: none needed; at 120: too far apart): the game's picture from the
                // history too, anti-aliased already, drawn without the AA (nfsc-fg60: else it paid for the AA twice).
                gpuImage = out.kept;
                s_frameComponents = 0;
            }
            else if (out.made && out.kept)
            {
                s_frameComponents = s_lastComponents = 0;  // (ours: RGBA8 as it is)
                s_fgCounts.made++;
                s_fgMadeNs = NowNs();
                s_fgCounts.tSum += fgT;
                if (out.moreCount > 0)
                {
                    // Fill: the first of them now, the rest and the pair's own made picture queued, a refresh apart.
                    const double refresh = GuestVblank().RefreshNs();
                    const int n = out.moreCount;
                    s_fgCounts.more += uint64_t(n);
                    gpuImage = out.more[0];
                    frameMade = 3;
                    frameFixedAt = s_fgPlannedAt - int64_t(std::llround(double(n) * refresh));
                    for (int j = 1; j <= n; j++)
                    {
                        QueuedMade& q = fgNext[fgNextCount++];
                        q = { j < n ? out.more[j] : out.made, j < n ? VK_NULL_HANDLE : out.kept, uint8_t(j < n ? 3 : 1),
                            s_fgPlannedAt - int64_t(std::llround(double(n - j) * refresh)), w, h, aspectW, aspectH, frameVblank, frameTarget,
                            frameShift };
                    }
                }
                else
                {
                    gpuImage = out.made;
                    fgKept = out.kept;
                    frameMade = 1;
                    // At 60: on the refresh FrameGenDecide found (the game's picture a refresh after it).
                    s_fg60Pair = s_fg60Planned;
                    if (s_fg60Planned)
                    {
                        frameFixedAt = s_fgPlannedAt;
                        s_fg60MadeNs = NowNs();
                    }
                }
                s_lastImage = gpuImage;
            }
        }
#endif

        VkImage source = gpuImage;
        VkImageLayout sourceLayout = VK_IMAGE_LAYOUT_GENERAL;
        if (gpuImage)
        {
            // Written by the renderer's earlier submission: a memory barrier
            // orders this read after it (and its next write after this read).
            VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
            mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
            mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        }
        else if (haveSource)
        {
            // The CPU path's frame, uploaded now or (a redraw) still there
            // from an earlier frame; it is left in TRANSFER_SRC between frames.
            source = s_source;
            sourceLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            if (upload)
            {
                // After the other frame in flight's reads (blit, AA, scaling).
                Barrier(cmd, s_source, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                    VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT);
                VkBufferImageCopy copy{};
                copy.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
                copy.imageExtent = { w, h, 1 };
                vkCmdCopyBufferToImage(cmd, f.staging, s_source, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
                Barrier(cmd, s_source, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            }
        }

        VkImage dst = s_swapHdr ? s_hdrTargets.scene : s_swapImages[imageIndex];
        VkImageView dstView = s_swapHdr ? s_hdrTargets.sceneView : s_swapViews[imageIndex];
        VkBuffer captureBuffer = VK_NULL_HANDLE;
        VkDeviceMemory captureMemory = VK_NULL_HANDLE;
        VkDeviceSize captureSize = 0;
        int captureIndex = -1;
        std::vector<CompareShot> compareShots;  // NFSMW_UPSCALE_COMPARE
        // Letterbox to the source aspect ratio; or, on a screen of another
        // shape with Aspect Ratio on Auto, fill it (video/picture_fit): the
        // game draws that frame with its view widened (a wider screen, Hor+)
        // or made taller (a narrower one, Vert+) by the same factor
        // (game/ultrawide). (The frame's shape, not the image's: at a
        // non-uniform internal resolution such as 3x2 they differ.)
        float frameW = float(aspectW ? aspectW : w), frameH = float(aspectH ? aspectH : h);
        int32_t dw = int32_t(frameW), dh = int32_t(frameH);
        float frameScaleX = 1.0f, frameScaleY = 1.0f;  // the view scales this frame is shown for
        if (haveSource)
        {
            // A new frame decides (and tells the game for the next ones); a
            // redraw keeps the shape its frame was rendered with. Only with
            // the hooks in the recompiled code (a stale ppc/ lacks them, or
            // the Vert+ ones).
            PictureFit fit;
            if (upload || s_lastFreshImage)
            {
                const bool fillMode = settings::GetInt(settings::Id::AspectRatio) == int32_t(settings::AspectMode::Auto);
                fit = FitPicture(s_swapExtent.width, s_swapExtent.height, frameW, frameH, fillMode && game::HooksActive(),
                    fillMode && game::TallHooksActive());
                game::SetAspectScale(fit.scaleX, fit.scaleY);
                s_lastScaleX = fit.scaleX;
                s_lastScaleY = fit.scaleY;
            }
            else
                fit = PlacePicture(s_swapExtent.width, s_swapExtent.height, frameW, frameH, s_lastScaleX, s_lastScaleY);
            dw = fit.width;
            dh = fit.height;
            frameScaleX = fit.scaleX;
            frameScaleY = fit.scaleY;
        }
        // Under Hor+ and Vert+ the post-processing keeps to each side of the
        // 16:9 band's edge (video/band_filter.h): the frame's band and the
        // strips past it are filtered as if each were the whole image.
        // NFSMW_BAND_FILTER=0 filters across it as before (an A/B switch).
        static const bool s_bandFilter = [] {
            const char* v = std::getenv("NFSMW_BAND_FILTER");
            const bool on = !(v && v[0] == '0');
            if (!on)
                fprintf(stderr, "[video] NFSMW_BAND_FILTER=0: anti-aliasing and scaling read across the 16:9 band's edge\n");
            return on;
        }();
        const video::FrameBand band = video::BandOf(w, h, frameScaleX, frameScaleY);
        const bool bandOn = s_bandFilter && (band.x0 > 0 || band.x1 < int32_t(w) || band.y0 > 0 || band.y1 < int32_t(h));
        int32_t dx = (int32_t(s_swapExtent.width) - dw) / 2, dy = (int32_t(s_swapExtent.height) - dh) / 2;
        // The picture without its letterbox bars, for a screenshot.
        VkRect2D pictureRect{};
        {
            int32_t x0 = std::max(dx, 0), y0 = std::max(dy, 0);
            int32_t x1 = std::min(dx + dw, int32_t(s_swapExtent.width)), y1 = std::min(dy + dh, int32_t(s_swapExtent.height));
            if (x1 > x0 && y1 > y0)
                pictureRect = { { x0, y0 }, { uint32_t(x1 - x0), uint32_t(y1 - y0) } };
        }
        // (The HDR composite's float picture: the whole of it at dx, dy, dw x dh.)
        if (dw > 0 && dh > 0)
        {
            s_framePicture[0] = float(dx) / float(s_swapExtent.width);
            s_framePicture[1] = float(dy) / float(s_swapExtent.height);
            s_framePicture[2] = float(s_swapExtent.width) / float(dw);
            s_framePicture[3] = float(s_swapExtent.height) / float(dh);
        }
        // The region captures asked for (CaptureRegion), recorded where the
        // screenshot is: after the game's picture, before the UI.
        auto recordRegions = [&](VkCommandBuffer cmd, VkImage image, VkImageLayout layout, VkAccessFlags access,
                                 VkPipelineStageFlags stage) {
            for (const auto& r : regions)
            {
                auto at = [](float v, int32_t origin, uint32_t extent) {
                    return origin + int32_t(std::clamp(v, 0.0f, 1.0f) * float(extent) + 0.5f);
                };
                int32_t x0 = at(r.x0, pictureRect.offset.x, pictureRect.extent.width);
                int32_t x1 = at(r.x1, pictureRect.offset.x, pictureRect.extent.width);
                int32_t y0 = at(r.y0, pictureRect.offset.y, pictureRect.extent.height);
                int32_t y1 = at(r.y1, pictureRect.offset.y, pictureRect.extent.height);
                regionCaptures.push_back(x1 > x0 && y1 > y0
                    ? RecordRegionCapture(cmd, image, TargetFormat(), layout, access, stage, { { x0, y0 }, { uint32_t(x1 - x0), uint32_t(y1 - y0) } })
                    : RegionCapture{});
            }
        };
        VkPipelineStageFlags waitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        const bool post = haveSource && EnsurePostProcessing();
        if (post || !haveSource)
        {
            // Draw into the swapchain image: the scaled game frame (if any),
            // then the UI over it.
            waitStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            VkImageView scaleInput = VK_NULL_HANDLE;
            if (post)
            {
                if (!gpuImage)
                    Barrier(cmd, s_source, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                        VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
                else
                {
                    VkMemoryBarrier mb{ VK_STRUCTURE_TYPE_MEMORY_BARRIER };
                    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
                    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                        0, 1, &mb, 0, nullptr, 0, nullptr);
                }
                VkImageViewCreateInfo vci{ VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
                vci.image = source;
                vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
                vci.format = gpuImage ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_B8G8R8A8_UNORM;  // the renderer's front image / s_source
                // (Opaque: the renderer's front image may hold the game's alpha, straight from its resolve.)
                if (gpuImage)
                    vci.components.a = VK_COMPONENT_SWIZZLE_ONE;
                // A renderer image of guest words (gpu/renderer.cpp's FrontHost, R32_UINT made mutable): their
                // bytes as RGBA8, the word swap and the front buffer's swizzle as the view's components.
                VkImageViewUsageCreateInfo viewUsage{ VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO };
                if (gpuImage && s_frameComponents)
                {
                    vci.components = { VkComponentSwizzle(s_frameComponents & 0xFF), VkComponentSwizzle((s_frameComponents >> 8) & 0xFF),
                        VkComponentSwizzle((s_frameComponents >> 16) & 0xFF), VkComponentSwizzle((s_frameComponents >> 24) & 0xFF) };
                    viewUsage.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
                    vci.pNext = &viewUsage;
                }
                vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
                rpfb::CreateImageView(s_device, &vci, nullptr, &f.sourceView);
                scaleInput = f.sourceView;
                if (s_timestamps)
                {
                    // From when the work before it is done (the renderer's frame).
                    vkCmdResetQueryPool(cmd, s_timestamps, s_frameIndex * 3, 3);
                    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s_timestamps, s_frameIndex * 3);
                    f.timed = true;
                }

                // At 1:1 the anti-aliasing runs in the scale pass itself (aaAt, nfsc-gpu4): no compute pass and no
                // image between them (the same arithmetic on the same texels; the scale pass's plain fetch at 1:1
                // read that image texel for texel). Not with the port's look (its own taps). NFSMW_AA_FUSED=0: as
                // before; =alt: odd 120-picture windows.
                static const int aaFusedMode = [] {
                    const char* v = std::getenv("NFSMW_AA_FUSED");
#ifdef __ANDROID__
                    return !v ? 1 : std::strcmp(v, "alt") == 0 ? 2 : v[0] == '0' ? 0 : 1;
#else
                    return !v ? 0 : std::strcmp(v, "alt") == 0 ? 2 : v[0] == '1' ? 1 : 0;
#endif
                }();
                static uint64_t aaPictures = 0;
                // (A frame generator's picture made from anti-aliased ones, NFSC_FRAMEGEN_AA_ONCE: none again.)
#if defined(__ANDROID__) && defined(SB_GAME_CARBON)
                const bool aaDone = s_fgHistoryAa && framegen::Owns(source);
#else
                const bool aaDone = false;
#endif
                s_aaFusedNow = AaEnabled() && !aaDone && dw == int32_t(w) && dh == int32_t(h) &&
                    (aaFusedMode == 1 || (aaFusedMode == 2 && aaPictures / 120 % 2 == 1))
#ifdef __ANDROID__
                    && !port::look::Current().active
#endif
                    ;
                aaPictures++;
                if (AaEnabled() && !aaDone && !s_aaFusedNow)
                {
                    EnsureAaImage(w, h);
                    Barrier(cmd, s_post.aaImage, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_READ_BIT,
                        VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
                    VkDescriptorImageInfo in{ s_post.sampler, f.sourceView, VK_IMAGE_LAYOUT_GENERAL };
                    VkDescriptorImageInfo out{ VK_NULL_HANDLE, s_post.aaView, VK_IMAGE_LAYOUT_GENERAL };
                    VkWriteDescriptorSet writes[2] = {
                        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &in, nullptr, nullptr },
                        { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, VK_NULL_HANDLE, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &out, nullptr, nullptr },
                    };
                    struct
                    {
                        int32_t width, height;
                        float subpixel;
                        uint32_t bandOn;
                        int32_t band[4];
                    } pc = { int32_t(w), int32_t(h), 0.5f, bandOn ? 1u : 0u, { band.x0, band.x1, band.y0, band.y1 } };
                    static_assert(sizeof(pc) == 32);
                    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s_post.aa);
                    s_post.pushDescriptorSet(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s_post.aaLayout, 0, 2, writes);
                    vkCmdPushConstants(cmd, s_post.aaLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
                    vkCmdDispatch(cmd, (w + 7) / 8, (h + 7) / 8, 1);
                    Barrier(cmd, s_post.aaImage, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
                        VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
                    scaleInput = s_post.aaView;
                }
                if (f.timed)
                    vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s_timestamps, s_frameIndex * 3 + 1);
            }

            // Brightness, the 360's display gamma and Cooler Colors: false at
            // Brightness 0 with the gamma and Cooler Colors off, and then the
            // scale pass below is exactly as before.
            const bool tone = scaleInput && PrepareTone(cmd) && s_devTone.load(std::memory_order_relaxed) != 0;
            // The pass that draws the picture (video/upscale.h): FSR 1's
            // EASU first, outside the swapchain image's pass.
            VkPipeline rcas = VK_NULL_HANDLE;
            upscale::Pass pass = scaleInput ? ChoosePass(tone, w, h, dw, dh, rcas) : upscale::Pass::Bicubic;
#ifdef __ANDROID__
            // The port's look: sharp pixels and PS1 pick their own taps
            // (bilinear, at the place they choose); FSR 1 needs the look's
            // RCAS, or the frame takes bicubic.
            s_look.active = false;
            if (scaleInput)
                PrepareLook();
            if (s_look.active && (s_look.params.ps1 || s_look.params.sharp))
                pass = upscale::Pass::Linear;
            else if (s_look.active && pass == upscale::Pass::Fsr1 && !LookRcasPipeline())
                pass = upscale::Pass::Bicubic;
#endif
            static uint64_t abCount = 0;
            if (s_upscaleAb && pass == upscale::Pass::Fsr1 && (abCount++ & 1))
                pass = upscale::Pass::Bicubic;
            f.pass = pass;
            if (scaleInput && pass == upscale::Pass::Fsr1)
                RecordEasu(cmd, scaleInput, w, h, dw, dh, band, bandOn);
            Barrier(cmd, dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0,
                VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
            VkRenderingAttachmentInfoKHR color{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR };
            color.imageView = dstView;
            color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;  // black bars
            color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            if (!haveSource)  // the installer, before the game: a dark backdrop
                color.clearValue.color = { { 0.02f, 0.025f, 0.035f, 1.0f } };
            VkRenderingInfoKHR ri{ VK_STRUCTURE_TYPE_RENDERING_INFO_KHR };
            ri.renderArea = { { 0, 0 }, s_swapExtent };
            ri.layerCount = 1;
            ri.colorAttachmentCount = 1;
            ri.pColorAttachments = &color;
            s_context.cmdBeginRendering(cmd, &ri);
            bool scenePassOpen = true;
            if (scaleInput)
            {
                DrawPicture(cmd, pass, rcas, tone, scaleInput, w, h, band, bandOn, dx, dy, dw, dh, Sharpen());
                if ((!captures.empty() || !regions.empty()) && pictureRect.extent.width)
                {
                    // The game's picture alone: pause the pass, copy it out,
                    // and (SDR) carry on with the UI over it. HDR composites
                    // the UI in its own pass below.
                    s_context.cmdEndRendering(cmd);
                    scenePassOpen = false;
                    if (!captures.empty())
                        gameCapture = RecordRegionCapture(cmd, dst, TargetFormat(), VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                            VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
                            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, pictureRect);
                    recordRegions(cmd, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT,
                        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                    if (!s_swapHdr)
                    {
                        VkRenderingAttachmentInfoKHR resume = color;
                        resume.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                        VkRenderingInfoKHR again = ri;
                        again.pColorAttachments = &resume;
                        s_context.cmdBeginRendering(cmd, &again);
                        scenePassOpen = true;
                    }
                }
            }
            // NFSMW_LOG_COVERS=1: the picture as drawn, before the UI (the
            // settings menu is a dark box of its own), checked for a dark box
            // inside it (CoverCheckRecord, read back a frame later).
            if (game::covers::Enabled() && haveSource)
            {
                if (s_swapHdr)
                {
                    if (scenePassOpen)
                        s_context.cmdEndRendering(cmd);
                    scenePassOpen = false;
                }
                else
                    s_context.cmdEndRendering(cmd);
                CoverCheckRecord(cmd, dst, s_frameIndex, 0.0f);
                if (!s_swapHdr)
                {
                    VkRenderingAttachmentInfoKHR resume = color;
                    resume.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                    VkRenderingInfoKHR again = ri;
                    again.pColorAttachments = &resume;
                    s_context.cmdBeginRendering(cmd, &again);
                    scenePassOpen = true;
                }
            }
            if (s_swapHdr)
            {
                if (scenePassOpen)
                    s_context.cmdEndRendering(cmd);
                Barrier(cmd, s_hdrTargets.ui, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0,
                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                VkRenderingAttachmentInfoKHR uiColor{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR };
                uiColor.imageView = s_hdrTargets.uiView;
                uiColor.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                uiColor.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                uiColor.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                uiColor.clearValue.color = { { 0.0f, 0.0f, 0.0f, 0.0f } };
                VkRenderingInfoKHR uiRi{ VK_STRUCTURE_TYPE_RENDERING_INFO_KHR };
                uiRi.renderArea = { { 0, 0 }, s_swapExtent };
                uiRi.layerCount = 1;
                uiRi.colorAttachmentCount = 1;
                uiRi.pColorAttachments = &uiColor;
                s_context.cmdBeginRendering(cmd, &uiRi);
                if (uiFrame)
                    ui::Draw(cmd);
                s_context.cmdEndRendering(cmd);
                RecordHdrComposite(cmd, s_swapImages[imageIndex], s_swapViews[imageIndex]);
                dst = s_swapImages[imageIndex];
            }
            else
            {
                if (uiFrame && s_devUi.load(std::memory_order_relaxed) != 0)
                    ui::Draw(cmd);
                s_context.cmdEndRendering(cmd);
            }
            if (f.timed)
                vkCmdWriteTimestamp(cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, s_timestamps, s_frameIndex * 3 + 2);
            // NFSMW_CHECK_PRESENT_SEC=<s>: from s seconds after the first
            // frame, save 3 presented frames 30 apart as
            // build/present_check_<k>.ppm (what the window shows, after
            // post-processing and the UI). A list (2,6.5,30) saves one frame
            // at each time instead.
            static const std::vector<double> checkTimes = [] {
                std::vector<double> times;
                if (const char* v = std::getenv("NFSMW_CHECK_PRESENT_SEC"))
                    for (const char* p = v; *p;)
                    {
                        times.push_back(std::atof(p));
                        p = strchr(p, ',');
                        if (!p)
                            break;
                        p++;
                    }
                return times;
            }();
            static const auto launch = std::chrono::steady_clock::now();
            static int presents = 0, taken = 0, shots = 0;
            presents++;
            double sinceLaunch = std::chrono::duration<double>(std::chrono::steady_clock::now() - launch).count();
            // NFSMW_CHECK_PRESENT_KIND=between|real (DIAGNOSTIC, Smooth Motion):
            // only an in-between picture, or only a game frame's own.
            static const int checkKind = [] {
                const char* v = std::getenv("NFSMW_CHECK_PRESENT_KIND");
                return !v ? 0 : std::strcmp(v, "between") == 0 ? 1 : std::strcmp(v, "real") == 0 ? 2 : 0;
            }();
            const bool kindOk = checkKind == 0 || (checkKind == 1 ? frameBetween != 0.0f : frameBetween == 0.0f && s_lastFreshImage);
            bool check = kindOk && (checkTimes.size() == 1 ? taken < 3 && presents % 30 == 0 && sinceLaunch >= checkTimes[0]
                                                           : size_t(taken) < checkTimes.size() && sinceLaunch >= checkTimes[taken]);
            // NFSMW_UI_KEYS "Shot": this frame, named apart from the timed ones
            // (taken even when it can't be saved: the keys after it wait for it).
            bool shot = !check && ui::TakeShot();
            if (shot && !s_swapReadable)
                fprintf(stderr, "[video] NFSMW_UI_KEYS Shot: this swapchain can't be read back\n");
            if (check && !s_swapReadable)
            {
                fprintf(stderr, "[video] NFSMW_CHECK_PRESENT_SEC: this swapchain can't be read back\n");
                taken = int(std::max<size_t>(checkTimes.size(), 3));  // once
            }
            if ((check || shot) && s_swapReadable)
            {
                const uint32_t bytesPerPixel = s_swapFormat == VK_FORMAT_R16G16B16A16_SFLOAT ? 8 : 4;
                captureSize = VkDeviceSize(s_swapExtent.width) * s_swapExtent.height * bytesPerPixel;
                VkBufferCreateInfo bci{ VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
                bci.size = captureSize;
                bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
                vkCreateBuffer(s_device, &bci, nullptr, &captureBuffer);
                VkMemoryRequirements req;
                vkGetBufferMemoryRequirements(s_device, captureBuffer, &req);
                VkMemoryAllocateInfo ai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
                ai.allocationSize = req.size;
                ai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
                vkAllocateMemory(s_device, &ai, nullptr, &captureMemory);
                vkBindBufferMemory(s_device, captureBuffer, captureMemory, 0);
                Barrier(cmd, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
                VkBufferImageCopy region{};
                region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
                region.imageExtent = { s_swapExtent.width, s_swapExtent.height, 1 };
                vkCmdCopyImageToBuffer(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, captureBuffer, 1, &region);
                VkBufferMemoryBarrier hostRead{ VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
                hostRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                hostRead.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
                hostRead.srcQueueFamilyIndex = hostRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                hostRead.buffer = captureBuffer;
                hostRead.size = VK_WHOLE_SIZE;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &hostRead, 0, nullptr);
                Barrier(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                    VK_ACCESS_TRANSFER_READ_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
                captureIndex = shot ? -2 - shots++ : taken++;
            }
            else
                Barrier(cmd, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
            if (captureIndex >= 0 && scaleInput)
                compareShots = RecordCompare(cmd, tone, scaleInput, w, h, band, bandOn, dx, dy, dw, dh);
            if (post && !gpuImage)
                Barrier(cmd, s_source, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_ACCESS_SHADER_READ_BIT,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        }
        else
        {
            // No post-processing pipeline: a linear blit, then the UI in a pass
            // of its own. (The transition waits at the acquire's wait stage.)
            Barrier(cmd, dst, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkClearColorValue black{};
            VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            vkCmdClearColorImage(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &range);
            Barrier(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);  // the blit after the clear
            VkImageBlit blit{};
            blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            blit.srcOffsets[1] = { int32_t(w), int32_t(h), 1 };
            blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
            blit.dstOffsets[0] = { dx, dy, 0 };
            blit.dstOffsets[1] = { dx + dw, dy + dh, 1 };
            vkCmdBlitImage(cmd, source, sourceLayout, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                1, &blit, VK_FILTER_LINEAR);
            if (!captures.empty() && pictureRect.extent.width)
                gameCapture = RecordRegionCapture(cmd, dst, TargetFormat(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT, pictureRect);
            if (!regions.empty() && pictureRect.extent.width)
                recordRegions(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_PIPELINE_STAGE_TRANSFER_BIT);
            if (s_swapHdr)
            {
                waitStage |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                Barrier(cmd, s_hdrTargets.scene, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                    VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                Barrier(cmd, s_hdrTargets.ui, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, 0,
                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                VkRenderingAttachmentInfoKHR uiColor{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR };
                uiColor.imageView = s_hdrTargets.uiView;
                uiColor.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                uiColor.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
                uiColor.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                uiColor.clearValue.color = { { 0.0f, 0.0f, 0.0f, 0.0f } };
                VkRenderingInfoKHR ri{ VK_STRUCTURE_TYPE_RENDERING_INFO_KHR };
                ri.renderArea = { { 0, 0 }, s_swapExtent };
                ri.layerCount = 1;
                ri.colorAttachmentCount = 1;
                ri.pColorAttachments = &uiColor;
                s_context.cmdBeginRendering(cmd, &ri);
                if (uiFrame)
                    ui::Draw(cmd);
                s_context.cmdEndRendering(cmd);
                RecordHdrComposite(cmd, s_swapImages[imageIndex], s_swapViews[imageIndex]);
                dst = s_swapImages[imageIndex];
                Barrier(cmd, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
            }
            else if (uiFrame)
            {
                waitStage |= VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
                Barrier(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                    VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                    VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
                VkRenderingAttachmentInfoKHR color{ VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO_KHR };
                color.imageView = dstView;
                color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
                color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                VkRenderingInfoKHR ri{ VK_STRUCTURE_TYPE_RENDERING_INFO_KHR };
                ri.renderArea = { { 0, 0 }, s_swapExtent };
                ri.layerCount = 1;
                ri.colorAttachmentCount = 1;
                ri.pColorAttachments = &color;
                s_context.cmdBeginRendering(cmd, &ri);
                ui::Draw(cmd);
                s_context.cmdEndRendering(cmd);
                Barrier(cmd, dst, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                    VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
            }
            else
                Barrier(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR,
                    VK_ACCESS_TRANSFER_WRITE_BIT, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        }
        vkEndCommandBuffer(cmd);

        VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &f.imageAvailable;
        si.pWaitDstStageMask = &waitStage;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &s_renderDone[imageIndex];
        gpu::renderer::WaitFrontSubmitted();  // (Mali: the renderer's frame submitted from its own thread first)
#ifdef __ANDROID__
        // The image's buffer free before the queue's lock is taken (AcquireFence): the submit's wait on it is then
        // already met, so a driver that waits on the CPU for the compositor's release fence inside vkQueueSubmit
        // doesn't do it holding the lock the command processor's submits need.
        if (f.acquiredPending)
        {
            const int64_t from = NowNs();
            vkWaitForFences(s_device, 1, &f.acquired, VK_TRUE, UINT64_MAX);
            vkResetFences(s_device, 1, &f.acquired);
            f.acquiredPending = false;
            const double ms = double(NowNs() - from) / 1e6;
            s_ritmo.qReleaseMs += ms;
            s_ritmo.qReleaseMax = std::max(s_ritmo.qReleaseMax, ms);
            s_ritmo.qReleases++;
        }
#endif
        const int64_t qLockFrom = NowNs();
        std::unique_lock queueLock(s_queueMutex);
        const int64_t qLockTo = NowNs();
        vkQueueSubmit(s_queue, 1, &si, f.inFlight);
#ifdef __ANDROID__
        if (tookSeq)
        {
            {
                std::lock_guard lock(s_frontWaitMutex);
                s_frontSubmittedSeq = tookSeq;
            }
            s_frontWaitCv.notify_all();
        }
#endif
        bool ownQueue = false;  // presented on the present queue, the shared one's lock let go after the submit
#ifdef __ANDROID__
        {
            const double lockMs = double(qLockTo - qLockFrom) / 1e6, submitMs = double(NowNs() - qLockTo) / 1e6;
            Ritmo& r = s_ritmo;
            r.qLockMs += lockMs;
            r.qLockMax = std::max(r.qLockMax, lockMs);
            r.qSubmitMs += submitMs;
            r.qSubmitMax = std::max(r.qSubmitMax, submitMs);
            ownQueue = PresentOnOwnQueue();
            if (ownQueue)
                queueLock.unlock();
        }
#else
        (void)qLockFrom;
        (void)qLockTo;
#endif
        frontLock.unlock();

        VkPresentInfoKHR pi{ VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &s_renderDone[imageIndex];
        pi.swapchainCount = 1;
        pi.pSwapchains = &s_swapchain;
        pi.pImageIndices = &imageIndex;
        VkPresentIdKHR presentId{ VK_STRUCTURE_TYPE_PRESENT_ID_KHR };
        uint64_t id = 0;
        if (s_presentTiming)
        {
            id = ++s_presentId;
            presentId.swapchainCount = 1;
            presentId.pPresentIds = &id;
            pi.pNext = &presentId;
        }
#ifdef __ANDROID__
        // Android: every present carries an id for the driver's report (ReadAndroidTimings).
        VkPresentTimeGOOGLE androidTime{};
        VkPresentTimesInfoGOOGLE androidTimes{ VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE };
        if (s_androidTiming)
        {
            id = ++s_androidTimingId;
            androidTime.presentID = uint32_t(id);
            androidTimes.swapchainCount = 1;
            androidTimes.pTimes = &androidTime;
            androidTimes.pNext = pi.pNext;
            pi.pNext = &androidTimes;
        }
#endif
#if defined(__APPLE__) && !TARGET_OS_IOS
        VkPresentTimeGOOGLE presentTime{};
        VkPresentTimesInfoGOOGLE presentTimes{ VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE };
        if (s_displayTiming)
        {
            presentTime.presentID = s_presentTiming ? uint32_t(id) : ++s_displayTimingId;
            // A new frame, at its vblank's time where present_schedule.h
            // says so. A redraw (menus over a paused game): when ready.
            if (frameVblank && s_showAfterVblankNs > 0)
            {
                const bool locked = GuestVblank().Locked();
                bool wanted, tripped;
                {
                    std::lock_guard lock(s_scheduleMutex);
                    wanted = s_schedule.Wanted(locked);
                    tripped = s_schedule.Tripped();
                    if (frameTarget)
                    {
                        // HFR on a grid (HfrGrid; on a Mac only made up, NFSMW_HFR_GRID_HZ): its refresh.
                        frameDesired = frameTarget;
                        s_scheduled[s_scheduledNext++ % std::size(s_scheduled)] = { presentTime.presentID, frameTarget, false };
                        presentTime.desiredPresentTime = uint64_t(std::max<int64_t>(frameTarget - HostToSteadyNs(), 0));
                    }
                    else if (wanted)
                    {
                        // An in-between picture: its fraction of the vblank after its own.
                        int64_t desired = frameVblank + s_showAfterVblankNs +
                            int64_t(std::llround(double(frameBetween != 0.0f ? frameBetween : frameShift) * GuestVblank().PeriodNs()));
                        // HFR: later while real pictures miss their time, and
                        // never before (or with) the picture asked for last.
                        const int64_t nowNs = NowNs();
                        if (frameBetween != 0.0f)
                            s_hfrActiveUntil.store(nowNs + 1'000'000'000, std::memory_order_relaxed);
                        if (nowNs < s_hfrActiveUntil.load(std::memory_order_relaxed))
                        {
                            desired = std::max(desired + s_hfrAdapt.ExtraNs(), s_hfrLastDesired + kHfrMinGapNs);
                            s_hfrLastDesired = desired;
                        }
                        frameDesired = desired;
                        s_scheduled[s_scheduledNext++ % std::size(s_scheduled)] = { presentTime.presentID, desired, false };
                        presentTime.desiredPresentTime = uint64_t(std::max<int64_t>(desired - HostToSteadyNs(), 0));
                    }
                }
                // A line when it changes (the first few).
                static int last = -1, lines = 0;
                if (int(wanted) != last && lines < 8)
                {
                    lines++;
                    fprintf(stderr, "[vblank] new frames shown %s\n", wanted ? "at their vblank's time"
                        : tripped ? "when ready (the watchdog)"
                        : locked ? "when ready: the vblank is locked to the display"
                        : std::format("when ready: a {:.2f} Hz display", s_displayHz).c_str());
                }
                last = int(wanted);
            }
            // Only a frame shown at a time carries the driver's present
            // times (and, for NFSMW_VBLANK_LOG, every present): the rest are
            // presented exactly as in v0.1.3.
            if (presentTime.desiredPresentTime || s_actualLog)
            {
                presentTimes.swapchainCount = 1;
                presentTimes.pTimes = &presentTime;
                presentTimes.pNext = pi.pNext;
                pi.pNext = &presentTimes;
            }
        }
#endif
        const int64_t ready = NowNs();
        int64_t presented = ready;
        // On a display at a multiple of 60 Hz, a new frame waits for the
        // refresh before its own, so FIFO doesn't show it early (VblankLock::
        // PresentAt; 0 everywhere else). Its GPU work is submitted; the queue
        // is free meanwhile.
        // (No hold of more than 100 ms: three vblanks are the most it gives.)
        int64_t at = frameVblank ? GuestVblank().PresentAt(frameVblank, frameBetween != 0.0f ? frameBetween : frameShift) : 0;
        // The game-time pace (GamePaceOn): a game picture, or the made one in its place, as many steps after the last
        // one as the world moved. `pacedShift`: how much later than its vblank's refresh (the lock judges it by that).
        int64_t pacedShift = 0;
#if defined(__ANDROID__) && defined(SB_GAME_CARBON)
        const bool fgPlain = FgAt120Plain();
        {
            static int lastPlain = -1;
            if (int(fgPlain) != lastPlain)
            {
                lastPlain = int(fgPlain);
                static int lines = 0;
                if (lines++ < 20)
                    fprintf(stderr, "[framegen] at 120: %s\n", fgPlain ? "pairs placed as made, no pace and no adaptive hold" : "the pace and the hold as usual");
            }
        }
        // Frame generation at 30 on a 60 Hz display: the hold at least a refresh past the one right after the vblank's
        // (VblankLock::SetFloor), where its pairs fit (made on the refresh, the game's on the next), from the start and
        // after each return from our screens or change of rate, instead of growing to it over 15-30 s of judder.
        // NFSC_FG30_FLOOR=0 (measuring): as before. NFSC_FG30_PACE=0|alt:<s> (measuring): its pairs off the game-time pace.
        bool fg30Off = false;
        {
            static const bool floorOn = [] { const char* v = std::getenv("NFSC_FG30_FLOOR"); return !(v && v[0] == '0'); }();
            static double paceAlt = 0.0;
            static const bool paceOn = [] {
                const char* v = std::getenv("NFSC_FG30_PACE");
                if (v && std::strncmp(v, "alt:", 4) == 0)
                {
                    paceAlt = std::max(2.0, std::atof(v + 4));
                    return true;
                }
                return !(v && v[0] == '0');
            }();
            const bool fg30 = FrameGenChosen() && GuestVblankDivider() == 2 && GuestVblank().HoldMultiple() == 2;
            static int lastFloor = -1;
            // (Three refreshes past the one right after the vblank's: 65.5 ms from vblank to screen, where the pairs fit on
            // the Anbernic and the Moto, heavy stretches of a race included (final17 grew to it: 59.9 a second, deviation
            // 0.7). Two, 48.9 ms, missed in each heavy stretch: 2-7 s of 32-46 a second, QA of final18.)
            const int floor = fg30 && floorOn ? 3 : 0;
            if (floor != lastFloor)
            {
                lastFloor = floor;
                GuestVblank().SetFloor(floor);
                static int lines = 0;
                if (lines++ < 20)
                    fprintf(stderr, "[framegen] at 30: the hold %s\n", floor ? "fixed three refreshes past the one right after the vblank's (65.5 ms at 60 Hz)" : "from the refresh right after the vblank's");
            }
            bool pace30 = paceOn;
            if (paceAlt > 0.0)
            {
                static const int64_t start = NowNs();
                static int last = -1;
                pace30 = int64_t(double(NowNs() - start) / (paceAlt * 1e9)) % 2 == 1;
                if (int(pace30) != last)
                    fprintf(stderr, "[framegen] at 30: pairs %s (NFSC_FG30_PACE alt)\n", pace30 ? "on the game-time pace" : "off the game-time pace"), last = int(pace30);
            }
            fg30Off = fg30 && !pace30 && frameMade != 0;
            // The hold stays where the pairs fit, with frame generation at 120 (FgAt120Plain) and at 30 (its floor): moved
            // later after a few misses, the made pictures at 30 no longer fit and 30 a second were shown for seconds
            // (the Anbernic, a race at 30 with frame generation).
            static int lastAdapt = -1;
            const bool adapt = !(fgPlain || floor > 0);
            if (int(adapt) != lastAdapt)
            {
                lastAdapt = int(adapt);
                GuestVblank().SetAdapt(adapt);
            }
        }
#else
        const bool fgPlain = false, fg30Off = false;
#endif
        const bool paced = at > 0 && frameHasSteps && frameBetween == 0.0f && frameShift == 0.0f && (frameMade == 0 || frameMade == 1) &&
            GuestVblank().HoldMultiple() >= 2 && GamePaceOn() && !fgPlain && !fg30Off;
        if (paced)
        {
            const int64_t when = PaceGamePicture(at, frameSteps);
            pacedShift = when - at;
            at = when;
        }
        else if (at > 0 && frameBetween == 0.0f && frameMade == 0)
            s_pace.valid = false;  // (a game picture off the pace: the next starts it anew)
#ifdef __ANDROID__
        // NFSC_LATE_SOONER (LateSooner): a held game frame a whole vblank or more after the last one shown, a refresh
        // sooner (the display's deadline below can still move it back).
        const bool heldGame = at > 0 && frameBetween == 0.0f && frameMade == 0 && GuestVblank().HoldMultiple() >= 2;
        if (heldGame && s_heldLastAt && LateSooner())
        {
            const int multiple = GuestVblank().HoldMultiple();
            const double refresh = GuestVblank().RefreshNs();
            const int64_t gap = std::llround(double(at - s_heldLastAt) / refresh);
            if (gap >= 2 * multiple && gap <= 4 * multiple)
            {
                at -= int64_t(std::llround(refresh));
                s_ritmo.sooner++;
            }
        }
#endif
#ifdef __ANDROID__
        // Android: a real picture's target no sooner than the compositor can
        // show it (presented now, plus the display's presentation deadline
        // and a millisecond): else it and the step's in-between picture were
        // both due at one latch, and the compositor dropped the real one
        // (measured: only in-between pictures shown, 60 a second). Moved a
        // refresh at a time; the in-between picture follows it (s_lastRealAt)
        // and the lock's AdaptHold settles where none is needed.
        static const bool androidDesired = [] { const char* v = std::getenv("NFSMW_ANDROID_DESIRED"); return !(v && v[0] == '0'); }();
        if (s_androidTiming && androidDesired && at > 0 && frameBetween == 0.0f && frameMade != 2 && !frameFixedAt && GuestVblank().HoldMultiple() >= 2)
        {
            const double refresh = GuestVblank().RefreshNs();
            const int64_t deadline = s_androidDeadlineNs > 0 ? s_androidDeadlineNs : int64_t(refresh) + 1'000'000;
            int64_t target = at - VblankLock::kHoldAfterRefreshNs + int64_t(std::llround(refresh));
            for (int k = 0; k < 4 && target - ready < deadline + 1'000'000; k++)
            {
                at += int64_t(std::llround(refresh));
                target += int64_t(std::llround(refresh));
                s_androidShifted++;
            }
        }
        if (heldGame)
            s_heldLastAt = at;
#endif
        if (paced)
            s_pace.at = at;  // (moved on for the display's deadline: the next picture's pace from where this one goes)
#ifdef __ANDROID__
        // Frame generation at 60 (a 60 Hz display, where the lock gives no present time): the game's picture and a made
        // one where FrameGenDecide placed them, and the game's after a made one a refresh after it (below).
        const bool fg60 = frameMade == 0 ? s_fg60RealAt > 0 : (frameMade == 1 || frameMade == 2) && s_fg60Pair;
        if (frameMade == 0 && s_fg60RealAt > 0 && frameBetween == 0.0f && frameVblank)
            at = s_fg60RealAt;
        s_fg60RealAt = 0;
        // Fill pictures and a pair's own made picture after them: the times their pair was given (FrameGenDecide).
        if (frameFixedAt && (at > 0 || fg60))
            at = frameFixedAt;
        // Frame generation: the made picture where the game's would have been (above), the game's own a refresh
        // after it (frame_gen.h: one refresh more of input delay).
        if (frameMade && ((at > 0 && GuestVblank().HoldMultiple() >= 2) || fg60))
        {
            if (frameMade == 2 && s_fgMadeAt)
                at = s_fgMadeAt + int64_t(std::llround(GuestVblank().RefreshNs()));
            if (frameMade == 1)
                s_fgMadeAt = at;
        }
        if (frameVblank && at > 0 && frameMade != 1 && frameMade != 3 && frameBetween == 0.0f)
            s_fgRealAt = at;  // (the last game picture's, for the next made picture's place between)
#endif
        // HFR on a grid that isn't a multiple of 60 Hz: just after the refresh
        // before the picture's own, so FIFO shows it on that one (a Mac shows
        // it at its time instead: desiredPresentTime above).
        if (frameTarget && !frameDesired)
        {
            double period = 0;
            int64_t grid = 0;
            if (HfrGrid(period, grid))
                at = frameTarget - int64_t(std::llround(period)) + VblankLock::kHoldAfterRefreshNs;
        }
#if !defined(__APPLE__)
        // Locked at a multiple (no grid target): an in-between picture its
        // fraction of the vblank's refreshes after the last real picture's
        // refresh (s_lastRealAt's note).
        else if (frameVblank && at)
        {
            if (frameBetween == 0.0f)
                s_lastRealAt = at;
            else if (const int multiple = GuestVblank().HoldMultiple(); multiple >= 2 && s_lastRealAt)
            {
                const double refresh = GuestVblank().RefreshNs();
                const int64_t after = s_lastRealAt + int64_t(std::llround(std::round(double(frameBetween) * multiple) * refresh));
                // Within two vblanks of what the lock says (handed over in the vblank of
                // its step's real picture, it says one vblank later); else the last
                // real picture was long ago (a load, a pause): the lock's.
                if (std::llabs(after - at) < int64_t(2.0 * GuestVblank().PeriodNs()))
                    at = after;
            }
        }
#endif
        int64_t frameRefresh = 0;  // off Apple's systems: the refresh a Smooth Motion picture is for
#if !defined(__APPLE__)
        // A picture of Smooth Motion's (an in-between one, or a game frame
        // while they are drawn) ready only once its refresh has begun is
        // counted here (s_lateReady); one shown on another refresh than the
        // others (OnScreen, s_offRefresh) is what puts the game at an even 60
        // (hfr::NoteLatePicture; 2026-10-25: the Deck OLED ghosted with every
        // other picture late, its frames 17-25 ms, under the load check's 19 ms test).
        {
            static int64_t lastBetween = 0, smoothSince = 0;
            if (frameBetween != 0.0f)
            {
                if (!lastBetween || ready - lastBetween >= 100'000'000)
                    smoothSince = ready;  // they start (again): the grid's schedule settles first
                lastBetween = ready;
            }
            const bool smooth = frameBetween != 0.0f || (lastBetween && ready - lastBetween < 100'000'000);
            // The first 300 ms of them aren't judged: the first pictures after
            // a start take the schedule from the vblank (hfr.cpp StepFractions)
            // and one could land behind its refresh with nothing shown wrong.
            if (smooth && at && hfr::Enabled() && ready - smoothSince >= 300'000'000)
            {
                double refresh = 0;
                int64_t g = 0;
                if (!HfrGrid(refresh, g))
                    refresh = GuestVblank().RefreshNs();
                if (refresh > 0)
                {
                    // The refresh it is for: the one after its hold time (VblankLock::kHoldAfterRefreshNs past the one before).
                    frameRefresh = at - VblankLock::kHoldAfterRefreshNs + int64_t(std::llround(refresh));
                    // Ready no sooner than the start of its refresh: it can't be shown on it.
                    // Counted only: on a 90 Hz grid the pictures can all be a refresh
                    // behind their schedule, evenly (no ghost, a refresh more delay);
                    // what shows wrong is a picture on another refresh than the others
                    // (OnScreen, s_offRefresh), which puts the game at 60.
                    if (ready >= frameRefresh)
                        s_lateReady++;
                }
            }
        }
#endif
#ifdef __ANDROID__
        // Android: the compositor latches a buffer a fixed time before the
        // refresh it shows it on (the display's presentation deadline: 9.3 ms
        // on the S25 Ultra at 120 Hz, more than a refresh), so a frame held
        // on the CPU until just after the refresh before its target (as on
        // Linux, where the latch is within the refresh) always showed a
        // refresh late; the lock then moved every target later, up to two
        // vblanks, and the holds starved the presents (measured 2026-11-23:
        // 30 pictures a second with two a step). So a held frame is presented
        // at once with its target as its desired present time
        // (VK_GOOGLE_display_timing): the compositor shows it on that refresh,
        // never before, and the main thread doesn't wait.
        // NFSMW_ANDROID_DESIRED=0: held on the CPU as elsewhere.
        static const bool desiredTimes = [] { const char* v = std::getenv("NFSMW_ANDROID_DESIRED"); return !(v && v[0] == '0'); }();
        if (s_androidTiming && desiredTimes && at > 0)
        {
            double refresh = 0;
            int64_t g = 0;
            if (!HfrGrid(refresh, g))
                refresh = GuestVblank().RefreshNs();
            const int64_t target = at - VblankLock::kHoldAfterRefreshNs + int64_t(std::llround(refresh));
            androidTime.desiredPresentTime = uint64_t(std::max<int64_t>(target - int64_t(std::llround(refresh / 2)), 0));
            at = 0;
        }
#endif
        if (at > ready && at - ready < 100'000'000)
        {
            if (!ownQueue)
                queueLock.unlock();
#ifdef _WIN32
            platform::SleepUntil(at);  // a high-resolution timer: a 1 ms sleep_until wakes ~1.3 ms late here
#else
            std::this_thread::sleep_until(std::chrono::steady_clock::time_point(std::chrono::nanoseconds(at)));
#endif
            if (!ownQueue)
                queueLock.lock();
            presented = NowNs();
        }
#ifdef __ANDROID__
        const int64_t qPresentFrom = NowNs();
        VkResult present;
        const bool threaded = ownQueue && PresentOnThread();
        if (threaded)
        {
            PresentJob j;
            j.imageIndex = imageIndex;
            j.fence = f.inFlight;
            j.wait = s_renderDone[imageIndex];
            j.swapchain = s_swapchain;
            if (s_androidTiming)
            {
                j.timed = true;
                j.timingId = androidTime.presentID;
                j.desired = androidTime.desiredPresentTime;
                j.timing = { id, s_swapchainGeneration, 0, frameBetween != 0.0f || frameMade == 2 || frameMade == 3 ? 0 : frameVblank + pacedShift, ready,
                    frameBetween, frameDesired, frameRefresh, uint8_t(frameMade) };
                j.timing.steps = frameHasSteps ? int64_t(frameSteps) : -1;
                j.timing.paced = paced ? pacedShift : -1;
            }
            HandOverPresent(j);
            f.presentSeq = j.seq;
            present = VkResult(s_pjResult.exchange(VK_SUCCESS, std::memory_order_relaxed));  // (an earlier present's)
        }
        else if (DrainPresent(); ownQueue)  // (one handed over before an alt turn goes first)
        {
            std::lock_guard swap(s_swapMutex);
            std::lock_guard lock(s_presentQueueMutex);
            present = vkQueuePresentKHR(s_presentQueue, &pi);
        }
        else
        {
            std::lock_guard swap(s_swapMutex);
            present = vkQueuePresentKHR(s_queue, &pi);
        }
        {
            const double presentMs = double(NowNs() - qPresentFrom) / 1e6;
            Ritmo& r = s_ritmo;
            r.qPresentMs += presentMs;
            r.qPresentMax = std::max(r.qPresentMax, presentMs);
            r.qOwn += ownQueue;
            r.qThreaded += threaded;
            s_ownQueueNow.store(threaded, std::memory_order_relaxed);
        }
#else
        VkResult present = vkQueuePresentKHR(s_queue, &pi);
#endif
#ifdef __ANDROID__
        if (present == VK_ERROR_SURFACE_LOST_KHR)
        {
            s_surfaceLost = true;
            present = VK_ERROR_OUT_OF_DATE_KHR;
        }
#endif
        if (!ownQueue)
            queueLock.unlock();
        if (s_presentTiming && (present == VK_SUCCESS || present == VK_SUBOPTIMAL_KHR))
        {
            std::lock_guard lock(s_timingMutex);
            s_timings.push_back({ id, s_swapchainGeneration, presented, frameBetween != 0.0f ? 0 : frameVblank + pacedShift, ready, frameBetween, frameDesired,
                frameRefresh });
            s_timingCv.notify_one();
        }
#ifdef __ANDROID__
        if (s_androidTiming && threaded)
            ReadAndroidTimings();
        else if (s_androidTiming && (present == VK_SUCCESS || present == VK_SUBOPTIMAL_KHR))
        {
            {
                std::lock_guard lock(s_timingMutex);
                s_timings.push_back({ id, s_swapchainGeneration, presented, frameBetween != 0.0f || frameMade == 2 || frameMade == 3 ? 0 : frameVblank + pacedShift,
                    ready, frameBetween, frameDesired, frameRefresh, uint8_t(frameMade) });
                s_timings.back().steps = frameHasSteps ? int64_t(frameSteps) : -1;
                s_timings.back().paced = paced ? pacedShift : -1;
                while (s_timings.size() > 64)  // never reported (a dropped buffer): forgotten
                    s_timings.pop_front();
            }
            ReadAndroidTimings();
        }
#ifdef SB_GAME_CARBON
        if (frameMade == 1 && fgKept)
        {
            std::lock_guard lock(s_pendingMutex);
            s_follow = { fgKept, w, h, aspectW, aspectH, frameVblank, frameTarget, frameShift };
            s_fgCounts.replaced += s_pendingNew;  // (a newer game picture already waits: it follows this one)
        }
        if (fgNextCount)
        {
            std::lock_guard lock(s_pendingMutex);
            for (int i = 0; i < fgNextCount && s_fgQueued < 3; i++)
                s_fgQueue[s_fgQueued++] = fgNext[i];
        }
        s_fgCounts.followed += frameMade == 2;
        FrameGenLog();
#endif
#endif
        s_lastPresent = std::chrono::steady_clock::now();
        if (frameBetween != 0.0f)
        {
            // A line every 20 s of in-between pictures at 60 a second.
            if (++s_betweenPresented % 1200 == 0)
                fprintf(stderr, "[hfr] presenter: %llu in-between pictures presented, %llu seen on screen, %llu replaced before they were "
                                "shown; %llu pictures ready too late for their refresh, %llu shown on another refresh than the others\n",
                    (unsigned long long)s_betweenPresented.load(), (unsigned long long)s_betweenShown.load(),
                    (unsigned long long)s_betweenDropped.load(), (unsigned long long)s_lateReady.load(), (unsigned long long)s_offRefresh.load());
        }
        if (!captures.empty())
        {
            CapturedFrame frame;
            if (gameCapture.buffer)
            {
                vkWaitForFences(s_device, 1, &f.inFlight, VK_TRUE, UINT64_MAX);
                frame = FinishRegionCapture(gameCapture);
            }
            for (auto& promise : captures)
                promise.set_value(frame);
        }
        if (!regions.empty())
        {
            for (size_t i = 0; i < regions.size(); i++)
            {
                if (i < regionCaptures.size() && regionCaptures[i].buffer)
                    f.pendingRegions.emplace_back(regionCaptures[i], std::move(regions[i].promise));
                else
                    regions[i].promise.set_value(CapturedFrame{});
            }
        }
        if (captureBuffer)
        {
            vkWaitForFences(s_device, 1, &f.inFlight, VK_TRUE, UINT64_MAX);
            void* mapped = nullptr;
            vkMapMemory(s_device, captureMemory, 0, captureSize, 0, &mapped);
            std::string path = captureIndex >= 0 ? std::format("build/present_check_{}.ppm", captureIndex)
                                                 : std::format("build/ui_shot_{}.ppm", -2 - captureIndex);
            if (FILE* out = fopen(path.c_str(), "wb"))
            {
                fprintf(out, "P6\n%u %u\n255\n", s_swapExtent.width, s_swapExtent.height);
                std::vector<uint8_t> rgb(size_t(s_swapExtent.width) * s_swapExtent.height * 3);
                auto sdr = [](float linear) {
                    return uint8_t(std::lround(hdr::LinearToSrgb(std::clamp(linear, 0.0f, 1.0f)) * 255.0f));
                };
                auto pqToSdr = [&](float r, float g, float b) {
                    r = hdr::PqToNits(r) / s_hdrPaperWhite;
                    g = hdr::PqToNits(g) / s_hdrPaperWhite;
                    b = hdr::PqToNits(b) / s_hdrPaperWhite;
                    hdr::Rec2020ToRec709(r, g, b);
                    return std::array<uint8_t, 3>{ sdr(r), sdr(g), sdr(b) };
                };
                if (s_swapFormat == VK_FORMAT_A2B10G10R10_UNORM_PACK32 || s_swapFormat == VK_FORMAT_A2R10G10B10_UNORM_PACK32)
                {
                    const uint32_t* px = static_cast<const uint32_t*>(mapped);
                    const bool bgr = s_swapFormat == VK_FORMAT_A2R10G10B10_UNORM_PACK32;  // red in the high bits
                    // NFSMW_CHECK_PRESENT_HDR=1 (DIAGNOSTIC): also the frame
                    // above SDR white, as present_check_<k>.pfm: linear
                    // Rec.709 in multiples of paper white, bottom row first.
                    static const bool hdrDump = [] { const char* v = std::getenv("NFSMW_CHECK_PRESENT_HDR"); return v && v[0] == '1'; }();
                    std::vector<float> linear(hdrDump ? rgb.size() : 0);
                    for (size_t i = 0; i < rgb.size() / 3; i++)
                    {
                        const uint32_t v = px[i];
                        const float lo = float(v & 0x3FF) / 1023.0f, hi = float((v >> 20) & 0x3FF) / 1023.0f;
                        const float pr = bgr ? hi : lo, pg = float((v >> 10) & 0x3FF) / 1023.0f, pb = bgr ? lo : hi;
                        const auto c = pqToSdr(pr, pg, pb);
                        rgb[i * 3 + 0] = c[0];
                        rgb[i * 3 + 1] = c[1];
                        rgb[i * 3 + 2] = c[2];
                        if (hdrDump)
                        {
                            float r = hdr::PqToNits(pr) / s_hdrPaperWhite, g = hdr::PqToNits(pg) / s_hdrPaperWhite,
                                  b = hdr::PqToNits(pb) / s_hdrPaperWhite;
                            hdr::Rec2020ToRec709(r, g, b);
                            const size_t x = i % s_swapExtent.width, y = s_swapExtent.height - 1 - i / s_swapExtent.width;
                            float* o = &linear[(y * s_swapExtent.width + x) * 3];
                            o[0] = r;
                            o[1] = g;
                            o[2] = b;
                        }
                    }
                    if (hdrDump)
                        if (FILE* pfm = fopen((path.substr(0, path.size() - 4) + ".pfm").c_str(), "wb"))
                        {
                            fprintf(pfm, "PF\n%u %u\n-1.0\n", s_swapExtent.width, s_swapExtent.height);
                            fwrite(linear.data(), sizeof(float), linear.size(), pfm);
                            fclose(pfm);
                        }
                }
                else if (s_swapFormat == VK_FORMAT_R16G16B16A16_SFLOAT)
                {
                    const uint16_t* px = static_cast<const uint16_t*>(mapped);
                    if (s_swapPq)
                        for (size_t i = 0; i < rgb.size() / 3; i++)
                        {
                            const auto c = pqToSdr(tone::FromHalf(px[i * 4 + 0]), tone::FromHalf(px[i * 4 + 1]),
                                tone::FromHalf(px[i * 4 + 2]));
                            rgb[i * 3 + 0] = c[0];
                            rgb[i * 3 + 1] = c[1];
                            rgb[i * 3 + 2] = c[2];
                        }
                    else
                        for (size_t i = 0; i < rgb.size() / 3; i++)
                            for (int k = 0; k < 3; k++)
                                rgb[i * 3 + k] = sdr(tone::FromHalf(px[i * 4 + k]));
                }
                else
                {
                    const uint8_t* px = static_cast<const uint8_t*>(mapped);
                    const bool bgr = s_swapFormat == VK_FORMAT_B8G8R8A8_UNORM || s_swapFormat == VK_FORMAT_B8G8R8A8_SRGB;
                    for (size_t i = 0; i < rgb.size() / 3; i++)
                        for (int k = 0; k < 3; k++)
                            rgb[i * 3 + k] = px[i * 4 + (bgr ? 2 - k : k)];
                }
                fwrite(rgb.data(), 1, rgb.size(), out);
                fclose(out);
                fprintf(stderr, "[video] presented frame saved to %s%s\n", path.c_str(),
                    frameBetween != 0.0f ? std::format(" (an in-between picture at {:.3f})", frameBetween).c_str()
                                         : std::format(" (a game frame{})", frameShift != 0.0f ? std::format(", shift {:.3f}", frameShift) : std::string()).c_str());
                gpu::renderer::LogOcclusionCounts(path.c_str());  // NFSMW_OCCLUSION=1: the counts behind it
            }
            else
                fprintf(stderr, "[video] can't save a presented frame to %s: %s\n", path.c_str(), strerror(errno));
            vkUnmapMemory(s_device, captureMemory);
            vkDestroyBuffer(s_device, captureBuffer, nullptr);
            vkFreeMemory(s_device, captureMemory, nullptr);
        }
        if (!compareShots.empty())
        {
            vkWaitForFences(s_device, 1, &f.inFlight, VK_TRUE, UINT64_MAX);
            SaveCompare(compareShots, captureIndex);
        }
        // The next frame's CheckSwapchain builds again (before its acquire).
        if (present == VK_ERROR_OUT_OF_DATE_KHR || (present == VK_SUBOPTIMAL_KHR && !s_identityOnTurned))
            s_swapPolicy.Reported(present == VK_ERROR_OUT_OF_DATE_KHR ? SurfaceResult::OutOfDate : SurfaceResult::Suboptimal);
        s_frameIndex = (s_frameIndex + 1) % FRAMES_IN_FLIGHT;
        return true;
    }

    void NoteSwapGameSteps(bool have, uint32_t steps)
    {
        s_swapSteps.store(have ? (uint64_t(1) << 32) | steps : 0, std::memory_order_release);
    }

    void SubmitFrontImage(VkImage image, uint32_t width, uint32_t height, uint32_t aspectWidth, uint32_t aspectHeight, float between,
        float shift, int64_t target, VkImage hdrImage, VkImageView hdrView, uint32_t components)
    {
        const FloatFrame floatFrame{ hdrImage, hdrView };
        if (between != 0.0f)
        {
            std::lock_guard lock(s_pendingMutex);
            if (s_betweenNew)
                s_betweenDropped++;
            s_betweenSeq = ++s_submitSeq;
            s_betweenImage = image;
            s_betweenComponents = components;
            s_betweenFloat = floatFrame;
            s_betweenWidth = width;
            s_betweenHeight = height;
            s_betweenAspectW = aspectWidth;
            s_betweenAspectH = aspectHeight;
            s_betweenVblank = s_guestVblank.load(std::memory_order_relaxed);
            s_betweenT = between;
            s_betweenTarget = target;
            s_betweenNew = true;
            return;
        }
        if (!s_window)
            return;
        uint64_t mySeq;  // (NFSC_FRONT_WAIT)
        {
        std::lock_guard lock(s_pendingMutex);
        if (s_pendingNew)
            s_dropped++;
        s_pendingSeq = mySeq = ++s_submitSeq;
        s_pending.clear();
        s_pendingImage = image;
        s_pendingComponents = components;
        s_pendingFloat = floatFrame;
        s_pendingWidth = width;
        s_pendingHeight = height;
        s_pendingAspectW = aspectWidth;
        s_pendingAspectH = aspectHeight;
        s_pendingNew = true;
        s_pendingVblank = s_guestVblank.load(std::memory_order_relaxed);
        s_pendingShift = shift;
        s_pendingTarget = target;
        const uint64_t steps = s_swapSteps.exchange(0, std::memory_order_acq_rel);
        s_pendingHasSteps = (steps >> 32) & 1;
        s_pendingSteps = uint32_t(steps);
        }
        (void)mySeq;
#ifdef __ANDROID__
        if (FrontWaitOn() && !s_background.load(std::memory_order_relaxed))
        {
            const auto t0 = std::chrono::steady_clock::now();
            std::unique_lock lock(s_frontWaitMutex);
            // NFSC_FRONT_WAIT_MS: the longest wait (16.7 by default, a vblank; 1-50).
            static const auto most = std::chrono::microseconds([] {
                const char* v = std::getenv("NFSC_FRONT_WAIT_MS");
                return v ? int64_t(std::clamp(std::atof(v), 1.0, 50.0) * 1000.0) : int64_t(16'667);
            }());
            const bool met = s_frontWaitCv.wait_for(lock, most, [mySeq] { return s_frontSubmittedSeq >= mySeq; });
            s_frontWaitNs.fetch_add(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count()),
                std::memory_order_relaxed);
            s_frontWaits.fetch_add(1, std::memory_order_relaxed);
            if (!met)
                s_frontWaitTimeouts.fetch_add(1, std::memory_order_relaxed);
        }
#endif
    }

    void WaitGpuIdle()
    {
        if (s_device)
            WaitIdle();
    }

    PresentStats GetPresentStats()
    {
        return { s_dropped.load(std::memory_order_relaxed), s_repeated.load(std::memory_order_relaxed), s_shown.load(std::memory_order_relaxed) };
    }

    bool PostProcessingReady()
    {
        return s_post.tried && s_post.ready;
    }

    bool HdrOutputActive()
    {
        return s_hdrOutputActive.load(std::memory_order_relaxed);
    }

    const char* HdrStatus()
    {
        return s_hdrStatus.c_str();
    }

    VblankLock& GuestVblank()
    {
        // Today's free-running period, 16667 us, when the display can't be
        // measured. NFSMW_VBLANK_HZ=<30..240> fixes the rate instead (no
        // lock); NFSMW_VBLANK_LOCK=0 keeps the free-running one.
        static VblankLock lock = [] {
            const char* hz = std::getenv("NFSMW_VBLANK_HZ");
            double rate = hz ? std::atof(hz) : 0.0;
            const char* on = std::getenv("NFSMW_VBLANK_LOCK");
            bool fixed = rate >= 30.0 && rate <= 240.0;
            if (fixed)
                fprintf(stderr, "[vblank] fixed at %.4f Hz (NFSMW_VBLANK_HZ)\n", rate);
            else if (on && on[0] == '0')
                fprintf(stderr, "[vblank] lock off (NFSMW_VBLANK_LOCK=0): free-running every 16.667 ms\n");
            return VblankLock(fixed ? int64_t(std::llround(1e9 / rate)) : 16'667'000, !fixed && !(on && on[0] == '0'));
        }();
        // At a multiple of 60 Hz: NFSMW_PRESENT_HOLD=0 presents new frames
        // when ready (the lock alone, for comparison).
        static const bool holdChecked = [] {
            if (const char* hold = std::getenv("NFSMW_PRESENT_HOLD"); hold && hold[0] == '0')
            {
                lock.SetHold(false);
                fprintf(stderr, "[vblank] new frames presented when ready at a multiple of 60 Hz too (NFSMW_PRESENT_HOLD=0)\n");
            }
            return true;
        }();
        (void)holdChecked;
        return lock;
    }

    void NoteGuestVblank(int64_t t)
    {
        s_guestVblank.store(t, std::memory_order_relaxed);
        s_guestVblanks.fetch_add(1, std::memory_order_release);
    }

    namespace
    {
        // GuestVblanks() when the swap callback last noted a late frame (~0: none), and the short vblanks fired.
        std::atomic<uint64_t> s_lateSwapAt{ ~uint64_t(0) };
        std::atomic<uint64_t> s_shortVblanks{ 0 };
    }

    bool VblankShiftOn()
    {
        static const int mode = [] {
            // (Measured on the Moto g06 at Frame Rate 30, NFSC_VBLANK_SHIFT=alt, two races: frames of 58-80 ms 301 -> 49,
            // 0.5 more frames a second, seconds under 28 42 of 156 -> 31 of 151, game time 1.00 in both.)
            const char* v = std::getenv("NFSC_VBLANK_SHIFT");
#ifdef __ANDROID__
            int m = 1;
#else
            int m = 0;
#endif
            if (v)
                m = std::strcmp(v, "alt") == 0 ? 2 : v[0] == '1' ? 1 : 0;
            fprintf(stderr, "[vblank] Frame Rate 30, a frame late for its guest vblank: %s\n",
                m == 1 ? "out at the next refresh (NFSC_VBLANK_SHIFT=1)" : m == 2 ? "at the next refresh in odd 120-frame windows (NFSC_VBLANK_SHIFT=alt)"
                                                  : "out at the next guest vblank");
            return m;
        }();
        return mode == 1 || (mode == 2 && gpu::renderer::FrameCount() / 120 % 2 == 1);
    }

    void NoteLateSwap()
    {
        s_lateSwapAt.store(s_guestVblanks.load(std::memory_order_acquire), std::memory_order_release);
    }

    bool TakeLateSwap()
    {
        const uint64_t at = s_lateSwapAt.load(std::memory_order_acquire);
        if (at != s_guestVblanks.load(std::memory_order_acquire))
            return false;
        s_lateSwapAt.store(~uint64_t(0), std::memory_order_relaxed);
        return true;
    }

    void NoteShortGuestVblank()
    {
        s_shortVblanks.fetch_add(1, std::memory_order_release);
    }

    uint64_t ShortGuestVblanks()
    {
        return s_shortVblanks.load(std::memory_order_acquire);
    }

    bool HfrGrid(double& periodNs, int64_t& gridNs)
    {
        if (GuestVblankDivider() != 1)
            return false;
        if (s_hfrGridForcedHz > 0)
        {
            periodNs = 1e9 / s_hfrGridForcedHz;
            gridNs = 0;
            return true;
        }
#if !defined(__APPLE__)
        if (!HfrOffered())
            return false;  // a grid Smooth Motion isn't offered on (144, 165 Hz): the game at 60
#endif
        if (!s_hfrGridValid.load(std::memory_order_relaxed) || s_gridHz.load(std::memory_order_relaxed) <= 0)
            return false;
        periodNs = double(s_hfrGridPeriodNs.load(std::memory_order_relaxed));
        gridNs = s_hfrGridNs.load(std::memory_order_relaxed);
        return periodNs > 0;
    }

    bool HfrOffered()
    {
#if defined(__APPLE__) && !TARGET_OS_IOS
        // A 120 Hz screen (present_schedule.h's FastDisplay: ProMotion, or a
        // 120 Hz monitor): a Mac draws in-between pictures nowhere else yet
        // (HfrPicturesPerStep; no refresh grid on a Mac: a 144 Hz monitor
        // shows the game at 60).
        const float hz = s_offeredHz.load(std::memory_order_relaxed);
        return s_displayTiming && hz >= PresentSchedule::kMinFastHz && hz <= PresentSchedule::kMaxFastHz;
#elif defined(__linux__) && !defined(__ANDROID__)
        // SteamOS and Linux: a mode the presenter shows in-between pictures
        // on evenly (refresh_multiple.h's SmoothMotionRate: 120 Hz, the guest
        // vblank locked to every 2nd refresh, HfrPicturesPerStep; 90 Hz, the
        // refresh grid, HfrGrid), with the present
        // waits that measure both (VK_KHR_present_wait). Both are measured
        // before a picture is drawn for them: with variable refresh (no lock,
        // no grid) Smooth Motion shows none and the game runs at 60.
        // Not on a Steam Deck (LCD "Jupiter", OLED "Galileo"; DMI product
        // name, vendor Valve): measured on the OLED at 90 Hz (2026-10-25) its
        // command processor took 17-23 ms a frame in busy scenes, lite in-between
        // pictures were needed most of the time, and late pictures ghosted; the
        // operator chose a steady 60 there (v020/smooth-steamos/INDEX.txt says how
        // to try it again, e.g. on a later Deck). NFSMW_HFR_DECK=1 offers it anyway.
        static const bool deck = [] {
            auto read = [](const char* path) {
                std::string v;
                if (FILE* f = fopen(path, "r"))
                {
                    char buf[64] = {};
                    if (fgets(buf, sizeof buf, f))
                        v = buf;
                    fclose(f);
                }
                while (!v.empty() && (v.back() == '\n' || v.back() == ' '))
                    v.pop_back();
                return v;
            };
            const std::string vendor = read("/sys/class/dmi/id/sys_vendor"), product = read("/sys/class/dmi/id/product_name");
            const bool isDeck = vendor == "Valve" && (product == "Jupiter" || product == "Galileo");
            const char* v = std::getenv("NFSMW_HFR_DECK");
            if (isDeck)
                fprintf(stderr, "[hfr] a Steam Deck (%s): Smooth Motion %s\n", product.c_str(),
                    v && v[0] == '1' ? "offered anyway (NFSMW_HFR_DECK=1)" : "not offered (a steady 60; NFSMW_HFR_DECK=1 offers it)");
            return isDeck && !(v && v[0] == '1');
        }();
        if (deck)
            return false;
        return s_presentTiming && RefreshMultiple::SmoothMotionRate(s_hfrModeHz.load(std::memory_order_relaxed),
                                                                    s_refreshMultiple.load(std::memory_order_relaxed));
#elif defined(__ANDROID__)
        // Android port: a 120 Hz mode (the guest vblank locked to every 2nd
        // refresh) or 90 Hz (its refresh grid), timed by the driver's reports
        // (VK_GOOGLE_display_timing), as SteamOS's rule (refresh_multiple.h).
        return s_androidTiming && RefreshMultiple::SmoothMotionRate(s_hfrModeHz.load(std::memory_order_relaxed),
                                                                     s_refreshMultiple.load(std::memory_order_relaxed));
#else
        return false;
#endif
    }

    bool FrameGen30Paused()
    {
#if defined(__ANDROID__) && defined(SB_GAME_CARBON)
        return NowNs() < s_fg30.pausedUntil;
#else
        return false;
#endif
    }

    bool FrameGenChosen()
    {
#if defined(__ANDROID__) && defined(SB_GAME_CARBON)
        if (s_hfrGridForcedHz > 0 || !s_androidTiming)
            return false;
        // At 30 (port::FrameGen30Wanted): the game at 30 on a 60 Hz display, a guest vblank two refreshes held for its
        // refresh (VblankLock::SetDivider): a made picture on the first, the game's on the second (60 shown). Paused
        // a while when the game can't hold its 30 with it (FrameGen30Paused).
        // Steady frame rate at 120 (port::SteadyWanted with generated pictures): the game at an even 30 (Frame Rate
        // Auto), a guest vblank four refreshes: three made pictures (FrameGenFill) and the game's.
        if (GuestVblankDivider() == 2)
        {
            if (FrameGen30Paused())
                return false;
            if (GuestVblank().HoldMultiple() == 2)
                return port::FrameGen30Wanted();
            double period = 0;
            int64_t grid = 0;
            return GuestVblank().HoldMultiple() == 4 && port::SteadyWanted() && port::FrameGenWanted() && HfrOffered() && !HfrGrid(period, grid);
        }
        // Generated in-between pictures chosen (port::FrameGenWanted) and shown where Smooth Motion's would be at
        // 120 Hz: the guest vblank locked to every 2nd refresh, presents timed by the driver (not a 90 Hz grid).
        // Redrawn ones chosen at 90/120 while Smooth Motion isn't running (it starts with the game: hfr::Init sizes
        // D3D's command buffers then, so 90/120 chosen in a run started at 60 had none and stayed at 60 until the
        // next start; the owner, 2026-11-27): generated ones until then.
        if (GuestVblankDivider() != 1)
            return false;
        // At 60 (port::FrameGen60Wanted) on a 60 Hz display: a picture made only where the game's next one comes a
        // refresh late, one at most between two (FrameGenDecide, FrameGen60Now).
        if (GuestVblank().HoldMultiple() == 1 && FrameGen60Now())
            return true;
        if (!port::FrameGenWanted())
        {
            if (hfr::Enabled() || port::PeekTargetFps() <= 60)
                return false;
            static bool said = false;
            if (!said)
            {
                said = true;
                fprintf(stderr, "[framegen] redrawn in-between pictures chosen, but Smooth Motion starts with the game: generated ones "
                                "until the next start\n");
            }
        }
        double period = 0;
        int64_t grid = 0;
        return GuestVblank().HoldMultiple() == 2 && HfrOffered() && !HfrGrid(period, grid);
#else
        return false;
#endif
    }

    bool FrameGenMaking()
    {
#if defined(__ANDROID__) && defined(SB_GAME_CARBON)
        return NowNs() < s_fgMakingUntil.load(std::memory_order_relaxed) && FrameGenChosen();
#else
        return false;
#endif
    }

    bool BetweenPicturesDue()
    {
#if defined(__ANDROID__) && defined(SB_GAME_CARBON)
        return NowNs() < s_panelDueUntil.load(std::memory_order_relaxed);
#else
        return true;
#endif
    }

    int HfrPicturesPerStep()
    {
        if (GuestVblankDivider() != 1 || s_hfrGridForcedHz > 0)
            return 1;  // Frame Rate 30; a made-up grid (HfrGrid)
        if (const int multiple = GuestVblank().HoldMultiple(); multiple >= 2)
        {
#if !defined(__APPLE__)
            if (!HfrOffered())
                return 1;  // 180 or 240 Hz: Smooth Motion isn't offered there (refresh_multiple.h SmoothMotionRate)
#endif
            return std::min(multiple, 4);
        }
#if defined(__APPLE__) && !TARGET_OS_IOS
        if (s_displayTiming && s_showAfterVblankNs > 0)
        {
            const bool locked = GuestVblank().Locked();
            std::lock_guard lock(s_scheduleMutex);
            if (s_schedule.FastDisplay() && s_schedule.Wanted(locked))
                return 2;
        }
#endif
        return 1;
    }

    uint64_t GuestVblanks()
    {
        return s_guestVblanks.load(std::memory_order_acquire);
    }

    float PresentScaleOverride()
    {
#if defined(__APPLE__) && TARGET_OS_IOS
        return s_envPresentScale;
#else
        return 0.0f;
#endif
    }

    int GuestVblankDivider()
    {
        return FrameRate() == 30 ? 2 : 1;  // the setting's, or Auto's (video/frame_rate.h)
    }

    bool HoldAtDivider()
    {
        // (Measured on the Moto g06, Frame Rate 30 on its 60 Hz panel: presented when ready, a frame a refresh late
        // came with the next a refresh early, 1 and 3 refreshes for ~110 of 300 frames each 10 s.)
        static const double alt = [] {
            const char* v = std::getenv("NFSC_HOLD_DIVIDER");
            return v && std::strncmp(v, "alt:", 4) == 0 ? std::max(2.0, std::atof(v + 4)) : 0.0;
        }();
        static const bool on = [] {
            const char* v = std::getenv("NFSC_HOLD_DIVIDER");
#ifdef __ANDROID__
            return !(v && v[0] == '0');
#else
            return v && v[0] == '1';
#endif
        }();
        if (alt <= 0.0)
            return on;
        static const int64_t start = NowNs();
        static int last = -1;
        const bool now = int64_t(double(NowNs() - start) / (alt * 1e9)) % 2 == 0;
        if (int(now) != last)
        {
            last = int(now);
            fprintf(stderr, "[ritmo] frames of a guest vblank of 2 or more refreshes held for their refresh: %s (NFSC_HOLD_DIVIDER alt)\n",
                now ? "on" : "off");
        }
        return now;
    }

    int64_t LastGuestVblank()
    {
        return s_guestVblank.load(std::memory_order_relaxed);
    }

    void SetPresentDev(int tone, int ui)
    {
        if (tone != -2)
            s_devTone.store(tone, std::memory_order_relaxed);
        if (ui != -2)
            s_devUi.store(ui, std::memory_order_relaxed);
        fprintf(stderr, "[video] dev: tone %d, UI %d\n", s_devTone.load(), s_devUi.load());
    }

    PostTiming GetPostTiming()
    {
        return { s_postFrames.load(), s_postAaNs.load(), s_postNs.load() };
    }

    const VulkanContext* GetVulkan()
    {
        return s_contextReady ? &s_context : nullptr;
    }

    bool WindowFullscreen()
    {
        return s_fullscreen.Window();
    }

    bool FullscreenWindowDiffers()
    {
        return s_fullscreen.WindowDiffers();
    }

    bool FullscreenLocked()
    {
#if defined(__APPLE__) && TARGET_OS_IOS
        // An iOS app has the whole screen: windowed, it only showed the
        // status bar over the picture.
        return true;
#else
        return s_gameMode;
#endif
    }

    bool GameMode()
    {
        return s_gameMode;
    }

    void FrameRegion(uint32_t& width, uint32_t& height)
    {
        width = height = 0;
        uint64_t extent = s_regionExtent.load(std::memory_order_relaxed);
        uint32_t ew = uint32_t(extent >> 32), eh = uint32_t(extent);
        if (!s_window || ew == 0 || eh == 0)
            return;
        // As the presenter fits a new frame, without asking for the hooks:
        // the internal resolution doesn't change when they first run.
        const bool fillMode = settings::GetInt(settings::Id::AspectRatio) == int32_t(settings::AspectMode::Auto);
        const PictureFit fit = FitPicture(ew, eh, 1280.0f, 720.0f, fillMode, fillMode);
        width = uint32_t(fit.width);
        height = uint32_t(fit.height);
    }

    bool WindowFocused()
    {
        return s_focused.load(std::memory_order_relaxed);
    }

    bool WindowVisible()
    {
        return s_visible.load(std::memory_order_relaxed);
    }

    std::future<CapturedFrame> CaptureRegion(float x0, float y0, float x1, float y1)
    {
        std::promise<CapturedFrame> promise;
        std::future<CapturedFrame> future = promise.get_future();
        if (!s_window)
        {
            promise.set_value({});
            return future;
        }
        std::lock_guard lock(s_captureMutex);
        s_regionRequests.push_back({ std::move(promise), x0, y0, x1, y1 });
        return future;
    }

    std::future<CapturedFrame> CaptureFrame()
    {
        std::promise<CapturedFrame> promise;
        std::future<CapturedFrame> future = promise.get_future();
        if (!s_window)
        {
            promise.set_value({});
            return future;
        }
        std::lock_guard lock(s_captureMutex);
        s_captureRequests.push_back(std::move(promise));
        return future;
    }

    void Shutdown()
    {
        if (s_device)
            WaitIdle();
        if (s_uiReady)
        {
            ui::Shutdown();
            s_uiReady = false;
        }
        hid::Shutdown();  // a rumble under way would otherwise carry on
        s_swapchainUse.Retire();  // the present waiter is off the swapchain, and stays off
        // Then the title bar's styling lets go of the window (Retire first:
        // nothing presents to it while it is taken apart), then SDL frees it.
#if defined(__APPLE__) && !TARGET_OS_IOS
        platform::macos::ForgetWindow(s_window);
#endif
        if (s_window)
            SDL_DestroyWindow(s_window);
        // No SDL_Quit: the process exits next, and the game's audio thread
        // may still be feeding its stream (SDL_Quit freed it under it).
    }
}

namespace video
{
    uint64_t PictureCoverHits()
    {
        return s_pictureCoverHits.load(std::memory_order_relaxed);
    }
}

#ifdef __ANDROID__
namespace video
{
    void SetDisplayRate(double hz, int64_t deadlineNs)
    {
        if (!(hz > 0.0) || (std::fabs(hz - s_androidHz) < 0.01 && deadlineNs == s_androidDeadlineNs))
            return;
        s_androidHz = hz;
        s_androidDeadlineNs = deadlineNs;
        static int lines = 0;  // (the panel switches between 60 and 120 Hz for what is shown, port/port_fps.cpp: capped)
        if (lines++ < 60)
            fprintf(stderr, "[vblank] the display runs at %.2f Hz now, presentation deadline %.2f ms (the app's report)\n", hz, double(deadlineNs) / 1e6);
        if (s_window)
            UpdateRefreshMultiple(SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(s_window)));
    }

    // NFSMW_PACING_TEST=<n> (DIAGNOSTIC, Android port): without the game, a
    // guest vblank of its own (locked to the display as the game's is) and,
    // after each, a step's pictures handed over as the renderer hands them:
    // n-1 in-between pictures (0: as many as HfrPicturesPerStep says) and the
    // real one, two small images of their own. The presenter times and holds
    // them exactly as the game's, and [pacing] says how they reached the screen.
    void StartPacingTest(int pictures)
    {
        if (!s_device || !s_window)
            return;
        VkImage images[2] = {};
        VkCommandPool pool = VK_NULL_HANDLE;
        VkCommandPoolCreateInfo pci{ VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
        pci.queueFamilyIndex = s_queueFamily;
        if (vkCreateCommandPool(s_device, &pci, nullptr, &pool) != VK_SUCCESS)
            return;
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkCommandBufferAllocateInfo ai{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
        ai.commandPool = pool;
        ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        vkAllocateCommandBuffers(s_device, &ai, &cmd);
        VkCommandBufferBeginInfo bi{ VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cmd, &bi);
        for (int i = 0; i < 2; i++)
        {
            VkImageCreateInfo ici{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
            ici.imageType = VK_IMAGE_TYPE_2D;
            ici.format = VK_FORMAT_R8G8B8A8_UNORM;
            ici.extent = { 64, 36, 1 };
            ici.mipLevels = 1;
            ici.arrayLayers = 1;
            ici.samples = VK_SAMPLE_COUNT_1_BIT;
            ici.tiling = VK_IMAGE_TILING_OPTIMAL;
            ici.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            rpfb::CreateImage(s_device, &ici, nullptr, &images[i]);
            VkMemoryRequirements req;
            vkGetImageMemoryRequirements(s_device, images[i], &req);
            VkMemoryAllocateInfo mai{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
            mai.allocationSize = req.size;
            mai.memoryTypeIndex = FindMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            VkDeviceMemory mem = VK_NULL_HANDLE;
            vkAllocateMemory(s_device, &mai, nullptr, &mem);
            vkBindImageMemory(s_device, images[i], mem, 0);
            VkImageMemoryBarrier b{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
            b.srcAccessMask = 0;
            b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = images[i];
            b.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
            // The real picture dark blue, the in-between one dark red.
            const VkClearColorValue color{ { i ? 0.35f : 0.02f, 0.02f, i ? 0.04f : 0.30f, 1.0f } };
            vkCmdClearColorImage(cmd, images[i], VK_IMAGE_LAYOUT_GENERAL, &color, 1, &b.subresourceRange);
            b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_TRANSFER_READ_BIT;
            b.oldLayout = b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        }
        vkEndCommandBuffer(cmd);
        {
            std::lock_guard lock(s_queueMutex);
            VkSubmitInfo si{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
            si.commandBufferCount = 1;
            si.pCommandBuffers = &cmd;
            vkQueueSubmit(s_queue, 1, &si, VK_NULL_HANDLE);
            vkQueueWaitIdle(s_queue);
        }
        vkDestroyCommandPool(s_device, pool, nullptr);
        fprintf(stderr, "[pacing] test (NFSMW_PACING_TEST=%d): a guest vblank of its own, %s pictures a step\n", pictures,
            pictures > 0 ? std::to_string(pictures).c_str() : "HfrPicturesPerStep's");
        const VkImage real = images[0], between = images[1];
        std::thread([real, between, pictures] {
            SetHostThreadName("nfsc-pacing");
            VblankLock& clock = GuestVblank();
            int64_t next = NowNs();
            uint64_t steps = 0;
            int lastK = -1;
            while (true)
            {
                next = clock.Next(next);
                std::this_thread::sleep_until(std::chrono::steady_clock::time_point(std::chrono::nanoseconds(next)));
                NoteGuestVblank(NowNs());
                // The game's frame: its steps and its pictures' work (3 ms each here).
                const int k = std::clamp(pictures > 0 ? pictures : HfrPicturesPerStep(), 1, 4);
                if (k != lastK)
                {
                    fprintf(stderr, "[pacing] test: %d picture%s a step from step %llu\n", k, k == 1 ? "" : "s", (unsigned long long)steps);
                    lastK = k;
                }
                // As the game: the vblank releases the last step's real picture
                // (its swap waited for it), then the frame draws this step's
                // in-between pictures (their swaps immediate), 3 ms each here.
                if (steps)
                    SubmitFrontImage(real, 64, 36);
                for (int i = 1; i < k; i++)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(3));
                    SubmitFrontImage(between, 64, 36, 0, 0, float(i) / float(k));
                }
                steps++;
            }
        }).detach();
    }
}
#endif
