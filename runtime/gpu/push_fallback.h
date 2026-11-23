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

    // Counters for the log: sets allocated, pools made.
    void Stats(unsigned long long& sets, unsigned& pools);
}
