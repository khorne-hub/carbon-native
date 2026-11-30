// SPDX-License-Identifier: GPL-3.0-or-later
// Android port: classic render passes where VK_KHR_dynamic_rendering is missing (render_pass_fallback.h).
#include "render_pass_fallback.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace rpfb
{
    namespace
    {
        constexpr uint32_t kMaxColors = 8;
        constexpr uint32_t kMaxAttachments = 2 * kMaxColors + 1;  // colours, their resolves, depth/stencil

        VkDevice s_device = VK_NULL_HANDLE;
        bool s_on = false;

        // A cache key: words, compared and hashed whole.
        template <typename T, uint32_t N>
        struct Key
        {
            uint32_t n = 0;
            T w[N];
            void Push(T v) { w[n++] = v; }
            bool operator==(const Key& o) const { return n == o.n && std::memcmp(w, o.w, n * sizeof(T)) == 0; }
        };
        template <typename K>
        struct KeyHash
        {
            size_t operator()(const K& k) const
            {
                uint64_t h = 1469598103934665603ull;
                for (uint32_t i = 0; i < k.n; i++)
                {
                    h ^= uint64_t(k.w[i]);
                    h *= 1099511628211ull;
                }
                return size_t(h ^ (h >> 29));
            }
        };
        // A render pass: per attachment its format, samples, ops and layout, and the subpass's references.
        using PassKey = Key<uint32_t, 8 + kMaxAttachments * 8>;
        // A framebuffer: its views slot by slot (VK_NULL_HANDLE where a colour slot has none), its size and layers.
        using FbKey = Key<uint64_t, 4 + kMaxAttachments>;

        struct ImageInfo
        {
            VkExtent3D extent;
            VkSampleCountFlagBits samples;
        };
        struct ViewInfo
        {
            VkFormat format;
            VkSampleCountFlagBits samples;
            VkExtent2D extent;  // 0x0: not known (an image not made through CreateImage)
        };

        std::mutex s_mutex;
        std::unordered_map<VkImage, ImageInfo> s_images;
        std::unordered_map<VkImageView, ViewInfo> s_views;
        std::unordered_map<PassKey, VkRenderPass, KeyHash<PassKey>> s_passes;
        std::unordered_map<FbKey, VkFramebuffer, KeyHash<FbKey>> s_framebuffers;
        std::unordered_map<VkImageView, std::vector<FbKey>> s_viewFramebuffers;  // the framebuffers holding each view
        unsigned s_passCount = 0, s_fbCount = 0, s_fbLive = 0;
        std::atomic<unsigned long long> s_begun{ 0 };
        std::atomic<unsigned> s_pipelineCount{ 0 };
        bool s_loggedUnknownView = false, s_loggedResolveMode = false, s_loggedDepthResolve = false, s_loggedViewMask = false,
             s_loggedTwoViews = false, s_loggedFailure = false, s_loggedGap = false, s_loggedPipelineFailure = false;

        // NFSMW_VULKAN_1_1=1 (testing, env.txt): the device is taken as a Vulkan 1.1 one (presenter.cpp), so render passes.
        bool Vulkan11Test()
        {
            static const bool on = [] { const char* v = std::getenv("NFSMW_VULKAN_1_1"); return v && v[0] == '1'; }();
            return on;
        }

        // s_mutex held: a colour slot with no attachment between used ones (VK_ATTACHMENT_UNUSED stays there), once.
        void NoteGap(const char* where)
        {
            if (s_loggedGap)
                return;
            s_loggedGap = true;
            fprintf(stderr, "[video] render passes: %s with an empty colour slot between used ones (left unused there)\n", where);
        }

        bool PowerOfTwoOrZero(unsigned v) { return (v & (v - 1)) == 0; }

        // (VK_ATTACHMENT_LOAD_OP_NONE / STORE_OP_NONE need an extension with render passes: the same contents kept.)
        VkAttachmentLoadOp LoadOp(VkAttachmentLoadOp op)
        {
            return op == VK_ATTACHMENT_LOAD_OP_CLEAR || op == VK_ATTACHMENT_LOAD_OP_DONT_CARE ? op : VK_ATTACHMENT_LOAD_OP_LOAD;
        }
        VkAttachmentStoreOp StoreOp(VkAttachmentStoreOp op)
        {
            return op == VK_ATTACHMENT_STORE_OP_DONT_CARE ? op : VK_ATTACHMENT_STORE_OP_STORE;
        }

        // s_mutex held. VK_FORMAT_UNDEFINED: a view this file never saw made (logged once).
        ViewInfo FindView(VkImageView view)
        {
            auto it = s_views.find(view);
            if (it != s_views.end())
                return it->second;
            if (!s_loggedUnknownView)
            {
                s_loggedUnknownView = true;
                fprintf(stderr, "[video] render passes: an attachment's view wasn't made through rpfb::CreateImageView: its format isn't known\n");
            }
            return { VK_FORMAT_UNDEFINED, VK_SAMPLE_COUNT_1_BIT, { 0, 0 } };
        }

        // s_mutex held: the render pass of `key`, made from these when new.
        VkRenderPass Pass(const PassKey& key, uint32_t attachmentCount, const VkAttachmentDescription* attachments, const VkSubpassDescription& subpass)
        {
            auto it = s_passes.find(key);
            if (it != s_passes.end())
                return it->second;
            VkRenderPassCreateInfo rpci{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
            rpci.attachmentCount = attachmentCount;
            rpci.pAttachments = attachments;
            rpci.subpassCount = 1;
            rpci.pSubpasses = &subpass;
            // No dependencies: the implicit external ones do nothing (no layout changes); the barriers recorded around
            // the pass synchronise it, as they do a dynamic rendering instance.
            VkRenderPass pass = VK_NULL_HANDLE;
            const VkResult r = vkCreateRenderPass(s_device, &rpci, nullptr, &pass);
            if (r != VK_SUCCESS)
            {
                if (!s_loggedFailure)
                {
                    s_loggedFailure = true;
                    fprintf(stderr, "[video] render passes: vkCreateRenderPass failed (%d)\n", int(r));
                }
                return VK_NULL_HANDLE;
            }
            s_passes.emplace(key, pass);
            if (PowerOfTwoOrZero(++s_passCount) || s_passCount % 64 == 0)
                fprintf(stderr, "[video] render passes: %u kinds made\n", s_passCount);
            return pass;
        }

        // s_mutex held: the framebuffer of `key` (views in key order, VK_NULL_HANDLE ones skipped), made when new.
        VkFramebuffer Framebuffer(const FbKey& key, VkRenderPass pass, uint32_t viewCount, const VkImageView* views, uint32_t width,
            uint32_t height, uint32_t layers)
        {
            auto it = s_framebuffers.find(key);
            if (it != s_framebuffers.end())
                return it->second;
            VkFramebufferCreateInfo fci{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
            fci.renderPass = pass;
            fci.attachmentCount = viewCount;
            fci.pAttachments = views;
            fci.width = width;
            fci.height = height;
            fci.layers = layers;
            VkFramebuffer fb = VK_NULL_HANDLE;
            const VkResult r = vkCreateFramebuffer(s_device, &fci, nullptr, &fb);
            if (r != VK_SUCCESS)
            {
                if (!s_loggedFailure)
                {
                    s_loggedFailure = true;
                    fprintf(stderr, "[video] render passes: vkCreateFramebuffer %ux%u failed (%d)\n", width, height, int(r));
                }
                return VK_NULL_HANDLE;
            }
            s_framebuffers.emplace(key, fb);
            for (uint32_t i = 0; i < viewCount; i++)
            {
                std::vector<FbKey>& list = s_viewFramebuffers[views[i]];
                if (std::find(list.begin(), list.end(), key) == list.end())
                    list.push_back(key);
            }
            s_fbLive++;
            if (PowerOfTwoOrZero(++s_fbCount) || s_fbCount % 256 == 0)
                fprintf(stderr, "[video] render passes: %u framebuffers made, %u kept\n", s_fbCount, s_fbLive);
            return fb;
        }

        // s_mutex held: a render pass for pipelines drawn into these attachments (ops and layouts don't matter to
        // compatibility; the single subpass's resolves don't either). Colour slots without a format after the last
        // one with a format are left out of the subpass (`usedColors`: how many it has), as CmdBeginRendering leaves
        // out slots without a view after the last one with a view: the two stay compatible, and no
        // VK_ATTACHMENT_UNUSED colour reference reaches the driver where it can be avoided. (PowerVR's BXM-8-256 driver,
        // Vulkan 1.1.170, crashed in vkCreateGraphicsPipelines on the game's first pipeline: 1 colour + 3 unused slots
        // and a depth attachment; the address it read looked like the heap's header just before a 32-byte block, as
        // reading the attachments' array at the unused slot's index, -1, would.)
        VkRenderPass PipelinePass(uint32_t colorCount, const VkFormat* colorFormats, VkFormat depthFormat, VkSampleCountFlagBits samples,
            uint32_t* usedColors = nullptr)
        {
            colorCount = std::min(colorCount, kMaxColors);
            while (colorCount && (!colorFormats || colorFormats[colorCount - 1] == VK_FORMAT_UNDEFINED))
                colorCount--;
            if (usedColors)
                *usedColors = colorCount;
            for (uint32_t i = 0; i < colorCount; i++)
                if (colorFormats[i] == VK_FORMAT_UNDEFINED)
                    NoteGap("a pipeline");
            VkAttachmentDescription att[kMaxAttachments];
            VkAttachmentReference colorRefs[kMaxColors];
            VkAttachmentReference depthRef{};
            uint32_t n = 0;
            PassKey key;
            key.Push(0x50495045u);  // pipeline pass ('PIPE')
            key.Push(colorCount);
            key.Push(uint32_t(samples));
            auto describe = [&](VkFormat format, VkImageLayout layout) {
                VkAttachmentDescription& d = att[n];
                d = {};
                d.format = format;
                d.samples = samples;
                d.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                d.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                d.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                d.stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
                d.initialLayout = d.finalLayout = layout;
                return n++;
            };
            for (uint32_t i = 0; i < colorCount; i++)
            {
                const VkFormat f = colorFormats ? colorFormats[i] : VK_FORMAT_UNDEFINED;
                key.Push(uint32_t(f));
                colorRefs[i] = f == VK_FORMAT_UNDEFINED ? VkAttachmentReference{ VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_UNDEFINED }
                                                        : VkAttachmentReference{ describe(f, VK_IMAGE_LAYOUT_GENERAL), VK_IMAGE_LAYOUT_GENERAL };
            }
            key.Push(uint32_t(depthFormat));
            if (depthFormat != VK_FORMAT_UNDEFINED)
                depthRef = { describe(depthFormat, VK_IMAGE_LAYOUT_GENERAL), VK_IMAGE_LAYOUT_GENERAL };
            VkSubpassDescription sp{};
            sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            sp.colorAttachmentCount = colorCount;
            sp.pColorAttachments = colorCount ? colorRefs : nullptr;
            sp.pDepthStencilAttachment = depthFormat != VK_FORMAT_UNDEFINED ? &depthRef : nullptr;
            return Pass(key, n, att, sp);
        }

        // s_mutex held: every framebuffer holding `view` destroyed (its last use has finished: the view's has).
        void DropFramebuffers(VkImageView view)
        {
            auto it = s_viewFramebuffers.find(view);
            if (it == s_viewFramebuffers.end())
                return;
            const std::vector<FbKey> keys = std::move(it->second);
            s_viewFramebuffers.erase(it);
            for (const FbKey& key : keys)
            {
                auto fb = s_framebuffers.find(key);
                if (fb == s_framebuffers.end())
                    continue;
                vkDestroyFramebuffer(s_device, fb->second, nullptr);
                s_framebuffers.erase(fb);
                s_fbLive--;
                // The key's other views no longer list it (the words after the header are views, then the size).
                for (uint32_t i = 1; i + 3 < key.n; i++)
                {
                    VkImageView other = VkImageView(key.w[i]);
                    if (other == VK_NULL_HANDLE || other == view)
                        continue;
                    auto o = s_viewFramebuffers.find(other);
                    if (o == s_viewFramebuffers.end())
                        continue;
                    std::erase(o->second, key);
                    if (o->second.empty())
                        s_viewFramebuffers.erase(o);
                }
            }
        }
    }

    bool Wanted(VkPhysicalDevice physical, std::string* why)
    {
        uint32_t count = 0;
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
        std::vector<VkExtensionProperties> exts(count);
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, exts.data());
        const bool has = std::any_of(exts.begin(), exts.end(),
            [](const VkExtensionProperties& e) { return std::strcmp(e.extensionName, VK_KHR_DYNAMIC_RENDERING_EXTENSION_NAME) == 0; });
        const char* v = std::getenv("NFSMW_RENDER_PASSES");
        const bool forced = (v && v[0] == '1') || Vulkan11Test(), never = v && v[0] == '0';
        const bool on = never ? false : forced || !has;
        if (why)
            *why = !has ? (never ? "the device lacks VK_KHR_dynamic_rendering (NFSMW_RENDER_PASSES=0: not replaced)"
                                 : "the device lacks VK_KHR_dynamic_rendering")
                 : Vulkan11Test() ? "NFSMW_VULKAN_1_1=1 (the device taken as a Vulkan 1.1 one), on a device with VK_KHR_dynamic_rendering"
                 : forced ? "NFSMW_RENDER_PASSES=1, on a device with VK_KHR_dynamic_rendering" : "";
        return on;
    }

    void SetDevice(VkDevice device, bool on)
    {
        std::lock_guard lock(s_mutex);
        s_device = device;
        s_on = on;
    }

    bool On() { return s_on; }

    void VKAPI_CALL CmdBeginRendering(VkCommandBuffer cmd, const VkRenderingInfoKHR* ri)
    {
        const bool resuming = (ri->flags & VK_RENDERING_RESUMING_BIT_KHR) != 0;
        const bool suspending = (ri->flags & VK_RENDERING_SUSPENDING_BIT_KHR) != 0;
        // (Slots without a view after the last one with a view are left out, as PipelinePass leaves out the ones without
        // a format.)
        uint32_t colorCount = std::min(ri->colorAttachmentCount, kMaxColors);
        while (colorCount && ri->pColorAttachments[colorCount - 1].imageView == VK_NULL_HANDLE)
            colorCount--;
        VkAttachmentDescription att[kMaxAttachments];
        VkImageView views[kMaxAttachments];
        VkClearValue clears[kMaxAttachments];
        VkAttachmentReference colorRefs[kMaxColors], resolveRefs[kMaxColors], depthRef{};
        uint32_t n = 0;
        bool anyResolve = false, depth = false;
        PassKey pk;
        FbKey fk;
        pk.Push(colorCount);
        fk.Push(colorCount);
        // The framebuffer: as large as all its views (each view's size where known, else the render area's far corner,
        // which a dynamic rendering instance must lie within).
        const uint32_t cornerW = uint32_t(std::max(0, ri->renderArea.offset.x)) + ri->renderArea.extent.width;
        const uint32_t cornerH = uint32_t(std::max(0, ri->renderArea.offset.y)) + ri->renderArea.extent.height;
        uint32_t fbW = UINT32_MAX, fbH = UINT32_MAX;
        VkRenderPass pass = VK_NULL_HANDLE;
        VkFramebuffer fb = VK_NULL_HANDLE;
        {
            std::lock_guard lock(s_mutex);
            auto add = [&](VkImageView view, const ViewInfo& vi, VkAttachmentLoadOp load, VkAttachmentStoreOp store, VkAttachmentLoadOp sload,
                           VkAttachmentStoreOp sstore, VkImageLayout layout, const VkClearValue& clear) {
                VkAttachmentDescription& d = att[n];
                d = {};
                d.format = vi.format;
                d.samples = vi.samples;
                d.loadOp = load;
                d.storeOp = store;
                d.stencilLoadOp = sload;
                d.stencilStoreOp = sstore;
                d.initialLayout = d.finalLayout = layout;  // (no transition: the pass leaves the image as it found it)
                views[n] = view;
                clears[n] = clear;
                fbW = std::min(fbW, vi.extent.width ? vi.extent.width : cornerW);
                fbH = std::min(fbH, vi.extent.height ? vi.extent.height : cornerH);
                pk.Push(uint32_t(vi.format));
                pk.Push(uint32_t(vi.samples) | uint32_t(load) << 8 | uint32_t(store) << 12 | uint32_t(sload) << 16 | uint32_t(sstore) << 20);
                pk.Push(uint32_t(layout));
                return n++;
            };
            for (uint32_t i = 0; i < colorCount; i++)
            {
                const VkRenderingAttachmentInfoKHR& a = ri->pColorAttachments[i];
                fk.Push(uint64_t(a.imageView));
                if (a.imageView == VK_NULL_HANDLE)
                {
                    NoteGap("a pass");
                    colorRefs[i] = { VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_UNDEFINED };
                    pk.Push(~0u);
                    continue;
                }
                const VkAttachmentLoadOp load = resuming ? VK_ATTACHMENT_LOAD_OP_LOAD : LoadOp(a.loadOp);
                const VkAttachmentStoreOp store = suspending ? VK_ATTACHMENT_STORE_OP_STORE : StoreOp(a.storeOp);
                colorRefs[i] = { add(a.imageView, FindView(a.imageView), load, store, VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                     VK_ATTACHMENT_STORE_OP_DONT_CARE, a.imageLayout, a.clearValue),
                    a.imageLayout };
            }
            // Resolves (a render pass's single subpass resolves by averaging, as VK_RESOLVE_MODE_AVERAGE_BIT does).
            for (uint32_t i = 0; i < colorCount; i++)
            {
                const VkRenderingAttachmentInfoKHR& a = ri->pColorAttachments[i];
                const bool resolve = a.imageView && a.resolveMode != VK_RESOLVE_MODE_NONE && a.resolveImageView;
                fk.Push(resolve ? uint64_t(a.resolveImageView) : 0);
                if (!resolve)
                {
                    resolveRefs[i] = { VK_ATTACHMENT_UNUSED, VK_IMAGE_LAYOUT_UNDEFINED };
                    pk.Push(~0u);
                    continue;
                }
                if (a.resolveMode != VK_RESOLVE_MODE_AVERAGE_BIT && !s_loggedResolveMode)
                {
                    s_loggedResolveMode = true;
                    fprintf(stderr, "[video] render passes: a resolve mode %u other than average (resolved by averaging)\n", uint32_t(a.resolveMode));
                }
                anyResolve = true;
                resolveRefs[i] = { add(a.resolveImageView, FindView(a.resolveImageView), VK_ATTACHMENT_LOAD_OP_DONT_CARE,
                                       VK_ATTACHMENT_STORE_OP_STORE, VK_ATTACHMENT_LOAD_OP_DONT_CARE, VK_ATTACHMENT_STORE_OP_DONT_CARE,
                                       a.resolveImageLayout, VkClearValue{}),
                    a.resolveImageLayout };
            }
            // Depth and stencil: one attachment; an aspect without its own attachment info is kept as it was.
            const VkRenderingAttachmentInfoKHR* da = ri->pDepthAttachment && ri->pDepthAttachment->imageView ? ri->pDepthAttachment : nullptr;
            const VkRenderingAttachmentInfoKHR* sa = ri->pStencilAttachment && ri->pStencilAttachment->imageView ? ri->pStencilAttachment : nullptr;
            fk.Push(da ? uint64_t(da->imageView) : sa ? uint64_t(sa->imageView) : 0);
            if (da || sa)
            {
                if (da && sa && da->imageView != sa->imageView && !s_loggedTwoViews)
                {
                    s_loggedTwoViews = true;
                    fprintf(stderr, "[video] render passes: depth and stencil in two views (the depth one used)\n");
                }
                if (((da && da->resolveMode != VK_RESOLVE_MODE_NONE) || (sa && sa->resolveMode != VK_RESOLVE_MODE_NONE)) && !s_loggedDepthResolve)
                {
                    s_loggedDepthResolve = true;
                    fprintf(stderr, "[video] render passes: a depth/stencil resolve (not done: it needs VK_KHR_depth_stencil_resolve)\n");
                }
                const VkImageView view = da ? da->imageView : sa->imageView;
                VkClearValue clear{};
                clear.depthStencil = { da ? da->clearValue.depthStencil.depth : 0.0f, sa ? sa->clearValue.depthStencil.stencil : 0u };
                const VkImageLayout layout = da ? da->imageLayout : sa->imageLayout;
                depthRef = { add(view, FindView(view),
                                 da ? (resuming ? VK_ATTACHMENT_LOAD_OP_LOAD : LoadOp(da->loadOp)) : VK_ATTACHMENT_LOAD_OP_LOAD,
                                 da ? (suspending ? VK_ATTACHMENT_STORE_OP_STORE : StoreOp(da->storeOp)) : VK_ATTACHMENT_STORE_OP_STORE,
                                 sa ? (resuming ? VK_ATTACHMENT_LOAD_OP_LOAD : LoadOp(sa->loadOp)) : VK_ATTACHMENT_LOAD_OP_LOAD,
                                 sa ? (suspending ? VK_ATTACHMENT_STORE_OP_STORE : StoreOp(sa->storeOp)) : VK_ATTACHMENT_STORE_OP_STORE,
                                 layout, clear),
                    layout };
                depth = true;
            }
            else
                pk.Push(~0u);
            if (ri->viewMask && !s_loggedViewMask)
            {
                s_loggedViewMask = true;
                fprintf(stderr, "[video] render passes: a view mask (multiview) isn't supported: drawn to the first view\n");
            }
            if (n == 0)
            {
                fbW = cornerW;
                fbH = cornerH;
            }
            fbW = std::max(fbW, 1u);
            fbH = std::max(fbH, 1u);
            const uint32_t layers = std::max(ri->layerCount, 1u);
            fk.Push(fbW);
            fk.Push(fbH);
            fk.Push(layers);

            VkSubpassDescription sp{};
            sp.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
            sp.colorAttachmentCount = colorCount;
            sp.pColorAttachments = colorCount ? colorRefs : nullptr;
            sp.pResolveAttachments = anyResolve ? resolveRefs : nullptr;
            sp.pDepthStencilAttachment = depth ? &depthRef : nullptr;
            pass = Pass(pk, n, att, sp);
            if (pass)
            {
                // (Only the views go in the framebuffer: its key holds the slots, null ones too.)
                fb = Framebuffer(fk, pass, n, views, fbW, fbH, layers);
            }
        }
        if (!pass || !fb)
            return;
        VkRenderPassBeginInfo bi{ VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
        bi.renderPass = pass;
        bi.framebuffer = fb;
        bi.renderArea = ri->renderArea;
        bi.clearValueCount = n;
        bi.pClearValues = clears;
        vkCmdBeginRenderPass(cmd, &bi,
            (ri->flags & VK_RENDERING_CONTENTS_SECONDARY_COMMAND_BUFFERS_BIT_KHR) ? VK_SUBPASS_CONTENTS_SECONDARY_COMMAND_BUFFERS
                                                                                  : VK_SUBPASS_CONTENTS_INLINE);
        if (s_begun.fetch_add(1, std::memory_order_relaxed) == 0)
            fprintf(stderr, "[video] render passes: the first one begun (%ux%u, %u attachments)\n", fbW, fbH, n);
    }

    void VKAPI_CALL CmdEndRendering(VkCommandBuffer cmd)
    {
        vkCmdEndRenderPass(cmd);
    }

    VkResult CreateGraphicsPipelines(VkDevice device, VkPipelineCache cache, uint32_t count, const VkGraphicsPipelineCreateInfo* infos,
        const VkAllocationCallbacks* allocator, VkPipeline* pipelines)
    {
        if (!s_on)
            return vkCreateGraphicsPipelines(device, cache, count, infos, allocator, pipelines);
        std::vector<VkGraphicsPipelineCreateInfo> copies(infos, infos + count);
        // Colour blend states cut to the subpass's colour attachments (its attachmentCount must equal theirs).
        std::vector<VkPipelineColorBlendStateCreateInfo> blends(count);
        // The rendering info taken out of each chain while the pipelines are made (the caller's structs, put back after;
        // every chain of ours has it first, so this only happens for another caller's).
        struct Unlinked
        {
            VkBaseOutStructure* prev;
            VkBaseOutStructure* node;
        };
        std::vector<Unlinked> unlinked;
        // The first pipelines, and each one that made a new render pass, in the log step by step: should a driver
        // crash in vkCreateGraphicsPipelines, its last line says which.
        std::string detail;
        bool logged = false;
        unsigned number = 0;
        for (uint32_t k = 0; k < count; k++)
        {
            VkGraphicsPipelineCreateInfo& c = copies[k];
            number = s_pipelineCount.fetch_add(1, std::memory_order_relaxed) + 1;
            if (c.renderPass != VK_NULL_HANDLE)
                continue;
            VkBaseOutStructure* prev = nullptr;
            VkBaseOutStructure* p = reinterpret_cast<VkBaseOutStructure*>(const_cast<void*>(c.pNext));
            while (p && p->sType != VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO_KHR)
            {
                prev = p;
                p = p->pNext;
            }
            const auto* rci = reinterpret_cast<const VkPipelineRenderingCreateInfoKHR*>(p);
            if (p)
            {
                if (prev)
                {
                    prev->pNext = p->pNext;
                    unlinked.push_back({ prev, p });
                }
                else
                    c.pNext = p->pNext;
            }
            const VkSampleCountFlagBits samples = c.pMultisampleState ? c.pMultisampleState->rasterizationSamples : VK_SAMPLE_COUNT_1_BIT;
            const VkFormat depthFormat = !rci ? VK_FORMAT_UNDEFINED
                : rci->depthAttachmentFormat != VK_FORMAT_UNDEFINED ? rci->depthAttachmentFormat : rci->stencilAttachmentFormat;
            uint32_t used = 0;
            bool newPass = false;
            {
                std::lock_guard lock(s_mutex);
                const unsigned before = s_passCount;
                c.renderPass = PipelinePass(rci ? rci->colorAttachmentCount : 0, rci ? rci->pColorAttachmentFormats : nullptr, depthFormat,
                    samples, &used);
                newPass = s_passCount != before;
            }
            c.subpass = 0;
            const uint32_t blendCount = c.pColorBlendState ? c.pColorBlendState->attachmentCount : 0;
            if (c.pColorBlendState && blendCount != used)
            {
                blends[k] = *c.pColorBlendState;
                blends[k].attachmentCount = std::min(blendCount, used);
                if (!blends[k].attachmentCount)
                    blends[k].pAttachments = nullptr;
                c.pColorBlendState = &blends[k];
            }
            if (number <= 4 || newPass)
            {
                std::string formats;
                for (uint32_t i = 0; rci && i < rci->colorAttachmentCount; i++)
                    formats += std::to_string(rci->pColorAttachmentFormats ? int(rci->pColorAttachmentFormats[i]) : 0) +
                        (i + 1 < rci->colorAttachmentCount ? " " : "");
                detail += std::format("{}pipeline {}: colour formats [{}] -> {} attachments, depth {}, {} samples, blend states {} -> {}, "
                                      "render pass {}{}",
                    detail.empty() ? "" : "; ", number, formats, used, int(depthFormat), int(samples), blendCount,
                    c.pColorBlendState ? c.pColorBlendState->attachmentCount : 0, newPass ? "new" : "kept",
                    c.renderPass ? "" : " (none: vkCreateRenderPass failed)");
                logged = true;
            }
        }
        if (logged)
            fprintf(stderr, "[video] render passes: %s; the driver makes it now\n", detail.c_str());
        const VkResult r = vkCreateGraphicsPipelines(device, cache, count, copies.data(), allocator, pipelines);
        for (const Unlinked& u : unlinked)
            u.prev->pNext = u.node;
        if (logged)
            fprintf(stderr, "[video] render passes: pipeline %u made (%d)\n", number, int(r));
        else if (r != VK_SUCCESS)
        {
            std::lock_guard lock(s_mutex);
            if (!s_loggedPipelineFailure)
            {
                s_loggedPipelineFailure = true;
                fprintf(stderr, "[video] render passes: pipeline %u: vkCreateGraphicsPipelines failed (%d)\n", number, int(r));
            }
        }
        return r;
    }

    VkResult CreateImage(VkDevice device, const VkImageCreateInfo* info, const VkAllocationCallbacks* allocator, VkImage* image)
    {
        const VkResult r = vkCreateImage(device, info, allocator, image);
        if (s_on && r == VK_SUCCESS)
        {
            std::lock_guard lock(s_mutex);
            s_images[*image] = { info->extent, info->samples };
        }
        return r;
    }

    void DestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks* allocator)
    {
        if (s_on && image != VK_NULL_HANDLE)
        {
            std::lock_guard lock(s_mutex);
            s_images.erase(image);
        }
        vkDestroyImage(device, image, allocator);
    }

    VkResult CreateImageView(VkDevice device, const VkImageViewCreateInfo* info, const VkAllocationCallbacks* allocator, VkImageView* view)
    {
        const VkResult r = vkCreateImageView(device, info, allocator, view);
        if (s_on && r == VK_SUCCESS)
        {
            std::lock_guard lock(s_mutex);
            ViewInfo vi{ info->format, VK_SAMPLE_COUNT_1_BIT, { 0, 0 } };
            if (auto it = s_images.find(info->image); it != s_images.end())
            {
                const uint32_t mip = info->subresourceRange.baseMipLevel;
                vi.samples = it->second.samples;
                vi.extent = { std::max(it->second.extent.width >> mip, 1u), std::max(it->second.extent.height >> mip, 1u) };
            }
            s_views[*view] = vi;
        }
        return r;
    }

    void DestroyImageView(VkDevice device, VkImageView view, const VkAllocationCallbacks* allocator)
    {
        if (s_on && view != VK_NULL_HANDLE)
        {
            std::lock_guard lock(s_mutex);
            DropFramebuffers(view);
            s_views.erase(view);
        }
        vkDestroyImageView(device, view, allocator);
    }

    VkRenderPass CompatiblePass(uint32_t colorCount, const VkFormat* colorFormats, VkFormat depthFormat)
    {
        if (!s_on)
            return VK_NULL_HANDLE;
        std::lock_guard lock(s_mutex);
        return PipelinePass(colorCount, colorFormats, depthFormat, VK_SAMPLE_COUNT_1_BIT);
    }
}
