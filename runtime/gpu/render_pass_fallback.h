// SPDX-License-Identifier: GPL-3.0-or-later
// Android port: classic render passes for devices without VK_KHR_dynamic_rendering (Vulkan 1.1 drivers: a Mali-G57
// with an older driver, PowerVR's BXM). The renderer, the presenter and the UI record dynamic rendering: where the
// extension is missing, the context's cmdBeginRendering/cmdEndRendering are CmdBeginRendering/CmdEndRendering below,
// which begin and end a VkRenderPass + VkFramebuffer made from the VkRenderingInfo (the same attachments, load and
// store ops, clear values, layouts and render area; one subpass; no layout transitions and no dependencies of its
// own: the barriers recorded around the pass are the only synchronisation, as with dynamic rendering), and every
// graphics pipeline gets a compatible render pass in place of its VkPipelineRenderingCreateInfo.
//
// Render passes are kept by their attachments' formats, sample counts, load/store ops and layouts (a few dozen kinds);
// framebuffers by their image views and size, each destroyed when one of its views is (DestroyImageView). A view's
// format and size come from CreateImage/CreateImageView, which every image and view of the renderer, the presenter
// and frame generation goes through; a view made elsewhere (the swapchain's images have no CreateImage) is as large
// as the render area.
//
// Colour slots past the last one in use (no view when begun, no format in a pipeline) are left out of the subpass, so
// no VK_ATTACHMENT_UNUSED colour reference reaches the driver unless a slot in between is empty (1.0.0.2: PowerVR's
// BXM-8-256 driver crashed making the game's first pipeline, 1 colour attachment and 3 unused slots); a pipeline's
// colour blend state is cut to match. The first pipelines, and each that makes a new render pass, are logged before
// and after the driver makes them.
//
// With the extension present nothing changes: the wrappers call Vulkan directly. NFSMW_RENDER_PASSES=1 (env.txt)
// uses render passes even where the extension exists (to check them on a device that has it); =0 never (the device
// then needs the extension, as before 1.0.0.1). NFSMW_VULKAN_1_1=1 (testing): the instance asks for Vulkan 1.1 and
// render passes are used, so a newer device runs as a Vulkan 1.1 driver would be used (SPIR-V 1.3, no 1.2 features,
// only the extensions enabled): with the validation layer, what such a driver gets is checked.
#pragma once

#include <vulkan/vulkan.h>

#include <string>

namespace rpfb
{
    // Before vkCreateDevice: true when the game draws with render passes on this device (no VK_KHR_dynamic_rendering,
    // or NFSMW_RENDER_PASSES=1); `why` says why, for the log.
    bool Wanted(VkPhysicalDevice physical, std::string* why = nullptr);

    // After vkCreateDevice (`on`: what Wanted said).
    void SetDevice(VkDevice device, bool on);

    // True when render passes stand in for dynamic rendering.
    bool On();

    // The context's cmdBeginRendering / cmdEndRendering when On (same signatures as vkCmdBeginRenderingKHR and
    // vkCmdEndRenderingKHR). Any thread.
    void VKAPI_CALL CmdBeginRendering(VkCommandBuffer cmd, const VkRenderingInfoKHR* info);
    void VKAPI_CALL CmdEndRendering(VkCommandBuffer cmd);

    // Drop-in replacements for the Vulkan calls (same arguments). With On: a VkPipelineRenderingCreateInfoKHR in a
    // graphics pipeline's pNext chain is taken out and the pipeline made for a compatible render pass; an image's size
    // and samples and a view's format and size are noted; a view's framebuffers are destroyed with it.
    VkResult CreateGraphicsPipelines(VkDevice device, VkPipelineCache cache, uint32_t count, const VkGraphicsPipelineCreateInfo* infos,
        const VkAllocationCallbacks* allocator, VkPipeline* pipelines);
    VkResult CreateImage(VkDevice device, const VkImageCreateInfo* info, const VkAllocationCallbacks* allocator, VkImage* image);
    void DestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks* allocator);
    VkResult CreateImageView(VkDevice device, const VkImageViewCreateInfo* info, const VkAllocationCallbacks* allocator, VkImageView* view);
    void DestroyImageView(VkDevice device, VkImageView view, const VkAllocationCallbacks* allocator);

    // A render pass compatible with pipelines drawn into `colorCount` colour attachments of these formats (and a
    // depth/stencil one: VK_FORMAT_UNDEFINED for none), single-sampled; for Dear ImGui's pipeline. Kept for the
    // device's life. VK_NULL_HANDLE when not On.
    VkRenderPass CompatiblePass(uint32_t colorCount, const VkFormat* colorFormats, VkFormat depthFormat);
}
