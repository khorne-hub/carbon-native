// SPDX-License-Identifier: GPL-3.0-or-later
// Android port: the push-descriptor fallback (push_fallback.h).
#include "push_fallback.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace pushfb
{
    namespace
    {
        VkDevice s_device = VK_NULL_HANDLE;
        bool s_emulated = false;
        PFN_vkCmdPushDescriptorSetKHR s_native = nullptr;

        std::mutex s_mutex;
        std::unordered_set<VkDescriptorSetLayout> s_pushLayouts;  // made for pushing, made ordinary
        struct LayoutSets
        {
            std::vector<VkDescriptorSetLayout> sets;  // VK_NULL_HANDLE: not a push one
        };
        std::unordered_map<VkPipelineLayout, LayoutSets> s_pipelineLayouts;
        struct CmdPools
        {
            std::vector<VkDescriptorPool> used;  // the last one is the current
        };
        std::unordered_map<VkCommandBuffer, CmdPools> s_cmdPools;
        std::vector<VkDescriptorPool> s_free;
        std::atomic<unsigned long long> s_sets{ 0 };
        unsigned s_poolCount = 0;

        // Every descriptor type the renderer and presenter push, generously:
        // a pool holds a few hundred draws' sets; another is made when full.
        VkDescriptorPool NewPool()
        {
            static const VkDescriptorPoolSize sizes[] = {
                { VK_DESCRIPTOR_TYPE_SAMPLER, 1024 },
                { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4096 },
                { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 4096 },
                { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1024 },
                { VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER, 256 },
                { VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER, 256 },
                { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 2048 },
                { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 4096 },
            };
            VkDescriptorPoolCreateInfo dpci{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
            dpci.maxSets = 1024;
            dpci.poolSizeCount = uint32_t(sizeof(sizes) / sizeof(sizes[0]));
            dpci.pPoolSizes = sizes;
            VkDescriptorPool pool = VK_NULL_HANDLE;
            if (vkCreateDescriptorPool(s_device, &dpci, nullptr, &pool) != VK_SUCCESS)
            {
                fprintf(stderr, "[renderer] push fallback: vkCreateDescriptorPool failed\n");
                return VK_NULL_HANDLE;
            }
            if (++s_poolCount % 16 == 0)
                fprintf(stderr, "[renderer] push fallback: %u descriptor pools\n", s_poolCount);
            return pool;
        }

        VkDescriptorPool TakePool()
        {
            if (!s_free.empty())
            {
                VkDescriptorPool pool = s_free.back();
                s_free.pop_back();
                return pool;
            }
            return NewPool();
        }

        void VKAPI_CALL EmulatedPush(VkCommandBuffer cmd, VkPipelineBindPoint bindPoint, VkPipelineLayout layout, uint32_t set,
            uint32_t writeCount, const VkWriteDescriptorSet* writes)
        {
            thread_local std::vector<VkWriteDescriptorSet> copy;
            VkDescriptorSet ds = VK_NULL_HANDLE;
            {
                std::lock_guard lock(s_mutex);
                auto it = s_pipelineLayouts.find(layout);
                if (it == s_pipelineLayouts.end() || set >= it->second.sets.size() || !it->second.sets[set])
                {
                    static bool said = false;
                    if (!said)
                        fprintf(stderr, "[renderer] push fallback: a push to set %u of a layout it doesn't know: skipped\n", set);
                    said = true;
                    return;
                }
                VkDescriptorSetLayout setLayout = it->second.sets[set];
                CmdPools& pools = s_cmdPools[cmd];
                for (int attempt = 0; attempt < 2 && !ds; attempt++)
                {
                    if (pools.used.empty() || attempt == 1)
                    {
                        VkDescriptorPool pool = TakePool();
                        if (!pool)
                            return;
                        pools.used.push_back(pool);
                    }
                    VkDescriptorSetAllocateInfo dsai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
                    dsai.descriptorPool = pools.used.back();
                    dsai.descriptorSetCount = 1;
                    dsai.pSetLayouts = &setLayout;
                    if (vkAllocateDescriptorSets(s_device, &dsai, &ds) != VK_SUCCESS)
                        ds = VK_NULL_HANDLE;  // full (out of pool memory, fragmented): a new pool
                }
            }
            if (!ds)
                return;
            s_sets.fetch_add(1, std::memory_order_relaxed);
            copy.assign(writes, writes + writeCount);
            for (VkWriteDescriptorSet& w : copy)
                w.dstSet = ds;
            vkUpdateDescriptorSets(s_device, writeCount, copy.data(), 0, nullptr);
            vkCmdBindDescriptorSets(cmd, bindPoint, layout, set, 1, &ds, 0, nullptr);
        }
    }

    bool WantExtension(VkPhysicalDevice physical)
    {
        uint32_t count = 0;
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
        std::vector<VkExtensionProperties> exts(count);
        vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, exts.data());
        bool has = false;
        for (const VkExtensionProperties& e : exts)
            has |= strcmp(e.extensionName, VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME) == 0;
        const char* v = std::getenv("NFSMW_PUSH_FALLBACK");
        const bool force = v && v[0] == '1';
        if (!has || force)
            fprintf(stderr, "[video] %s: push descriptors emulated with ordinary descriptor sets\n",
                has ? "NFSMW_PUSH_FALLBACK=1" : "no VK_KHR_push_descriptor");
        return has && !force;
    }

    void SetDevice(VkDevice device, bool enabled)
    {
        s_device = device;
        s_native = enabled ? reinterpret_cast<PFN_vkCmdPushDescriptorSetKHR>(vkGetDeviceProcAddr(device, "vkCmdPushDescriptorSetKHR"))
                           : nullptr;
        s_emulated = s_native == nullptr;
    }

    bool Emulated() { return s_emulated; }

    PFN_vkCmdPushDescriptorSetKHR Push() { return s_emulated ? &EmulatedPush : s_native; }

    VkResult CreateDescriptorSetLayout(VkDevice device, const VkDescriptorSetLayoutCreateInfo* info,
        const VkAllocationCallbacks* allocator, VkDescriptorSetLayout* layout)
    {
        if (!s_emulated || !(info->flags & VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR))
            return vkCreateDescriptorSetLayout(device, info, allocator, layout);
        VkDescriptorSetLayoutCreateInfo plain = *info;
        plain.flags &= ~VkDescriptorSetLayoutCreateFlags(VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR);
        VkResult r = vkCreateDescriptorSetLayout(device, &plain, allocator, layout);
        if (r == VK_SUCCESS)
        {
            std::lock_guard lock(s_mutex);
            s_pushLayouts.insert(*layout);
        }
        return r;
    }

    VkResult CreatePipelineLayout(VkDevice device, const VkPipelineLayoutCreateInfo* info,
        const VkAllocationCallbacks* allocator, VkPipelineLayout* layout)
    {
        VkResult r = vkCreatePipelineLayout(device, info, allocator, layout);
        if (r == VK_SUCCESS && s_emulated)
        {
            std::lock_guard lock(s_mutex);
            LayoutSets sets;
            bool any = false;
            for (uint32_t i = 0; i < info->setLayoutCount; i++)
            {
                const bool push = s_pushLayouts.count(info->pSetLayouts[i]) != 0;
                sets.sets.push_back(push ? info->pSetLayouts[i] : VK_NULL_HANDLE);
                any |= push;
            }
            if (any)
                s_pipelineLayouts[*layout] = std::move(sets);
        }
        return r;
    }

    VkResult BeginCommandBuffer(VkCommandBuffer cmd, const VkCommandBufferBeginInfo* info)
    {
        if (s_emulated)
        {
            std::lock_guard lock(s_mutex);
            auto it = s_cmdPools.find(cmd);
            if (it != s_cmdPools.end())
            {
                for (VkDescriptorPool pool : it->second.used)
                {
                    vkResetDescriptorPool(s_device, pool, 0);
                    s_free.push_back(pool);
                }
                it->second.used.clear();
            }
        }
        return vkBeginCommandBuffer(cmd, info);
    }

    void Stats(unsigned long long& sets, unsigned& pools)
    {
        sets = s_sets.load(std::memory_order_relaxed);
        std::lock_guard lock(s_mutex);
        pools = s_poolCount;
    }
}
