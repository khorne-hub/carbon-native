// SPDX-License-Identifier: GPL-3.0-or-later
// Android port: VK_KHR_push_descriptor for devices without it (Mali's
// drivers, several Vulkan 1.1 phones). The renderer and the presenter push
// every descriptor set they use; where the extension is missing, the set
// layouts made for pushing are made as ordinary ones instead, and each push is
// an ordinary set allocated from a pool that belongs to the command buffer it
// is recorded into, written and bound. A command buffer's pools are reset
// when it is begun again (its previous submission has finished by then: both
// callers wait for its fence before they reset it).
//
// With the extension present nothing changes: the wrappers call Vulkan
// directly and CmdPush is the driver's vkCmdPushDescriptorSetKHR.
// NFSMW_PUSH_FALLBACK=1 uses the fallback even where the extension exists
// (to check it on a device that has it).
#pragma once

#include <vulkan/vulkan.h>

namespace pushfb
{
    // The device's extension list says whether VK_KHR_push_descriptor is
    // there (and NFSMW_PUSH_FALLBACK whether to use it): true when it is to be
    // enabled at vkCreateDevice.
    bool WantExtension(VkPhysicalDevice physical);

    // After vkCreateDevice (`enabled`: whether the extension was enabled).
    void SetDevice(VkDevice device, bool enabled);

    // True when pushes are emulated with ordinary sets.
    bool Emulated();

    // vkCmdPushDescriptorSetKHR, or the fallback; never null once SetDevice ran.
    PFN_vkCmdPushDescriptorSetKHR Push();

    // Drop-in replacements for the Vulkan calls (same arguments): a set layout
    // asking for VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR is
    // made without it when emulating, and remembered; a pipeline layout notes
    // which of its sets are such layouts.
    VkResult CreateDescriptorSetLayout(VkDevice device, const VkDescriptorSetLayoutCreateInfo* info,
        const VkAllocationCallbacks* allocator, VkDescriptorSetLayout* layout);
    VkResult CreatePipelineLayout(VkDevice device, const VkPipelineLayoutCreateInfo* info,
        const VkAllocationCallbacks* allocator, VkPipelineLayout* layout);
    VkResult BeginCommandBuffer(VkCommandBuffer cmd, const VkCommandBufferBeginInfo* info);
    // The same for a command buffer that goes in the same submission as one begun with BeginCommandBuffer (the
    // renderer's uploads put ahead of a submission): its sets are reset, but it doesn't count as a submission for
    // the cache's reuse (13 BeginCommandBuffer calls).
    VkResult BeginCommandBufferExtra(VkCommandBuffer cmd, const VkCommandBufferBeginInfo* info);

    // Counters for the log: sets allocated, pools made.
    void Stats(unsigned long long& sets, unsigned& pools);

    // The renderer's per-draw texture sets (combined image samplers): with the
    // fallback, each distinct set (layout, bindings, views, samplers, layouts)
    // is allocated and written once, from pools of its own, and bound again
    // after that; without it, a push. Every image view a pushed set may hold
    // goes through ForgetImageView before it is destroyed (its sets leave the
    // cache and are reused once no command buffer recorded before can still
    // run: 13 BeginCommandBuffer calls later, the renderer having 12 slots).
    // NFSMW_SET_CACHE=0: plain pushes.
    void PushCached(VkCommandBuffer cmd, VkPipelineBindPoint bindPoint, VkPipelineLayout layout, uint32_t set,
        uint32_t writeCount, const VkWriteDescriptorSet* writes);
    void ForgetImageView(VkImageView view);
    // NFSMW_SET_CACHE=alt (measurement): the renderer turns the cache on in odd 120-frame windows.
    bool CacheAlternates();
    void SetCacheWindow(bool on);
    // Counters for the log: hits, misses (sets written), sets held.
    void CacheStats(unsigned long long& hits, unsigned long long& misses, unsigned& held);
}
