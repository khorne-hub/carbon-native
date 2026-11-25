// SPDX-License-Identifier: GPL-3.0-or-later
// Android port: the push-descriptor fallback (push_fallback.h).
#include "push_fallback.h"

#include <algorithm>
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

    namespace
    {
        // PushCached's sets. Key: the set layout, then per write its binding, view, sampler and image layout.
        struct CachedSet
        {
            std::vector<uint64_t> key;
            VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
            VkDescriptorSet set = VK_NULL_HANDLE;
        };
        struct Zombie
        {
            VkDescriptorSetLayout setLayout;
            VkDescriptorSet set;
            uint64_t begins;  // s_begins when it left the cache
        };
        const bool s_cacheOn = [] { const char* v = std::getenv("NFSMW_SET_CACHE"); return !(v && v[0] == '0'); }();
        const bool s_cacheAlt = [] { const char* v = std::getenv("NFSMW_SET_CACHE"); return v && std::strcmp(v, "alt") == 0; }();
        std::atomic<bool> s_cacheWindow{ true };
        std::unordered_map<uint64_t, CachedSet> s_cache;                      // by the key's hash
        std::unordered_map<VkImageView, std::vector<uint64_t>> s_cacheByView;  // view -> hashes of sets holding it
        std::vector<Zombie> s_zombies;
        std::vector<VkDescriptorPool> s_cachePools;
        uint64_t s_begins = 0;
        unsigned long long s_cacheHits = 0, s_cacheMisses = 0;
        constexpr size_t kCacheMax = 12288;  // sets held; past it the cache starts over (all its sets to zombies)

        uint64_t HashKey(const std::vector<uint64_t>& key)
        {
            uint64_t h = 0xcbf29ce484222325ull;
            for (uint64_t w : key)
            {
                h ^= w;
                h *= 0x100000001b3ull;
                h ^= h >> 29;
            }
            return h;
        }

        VkDescriptorPool NewCachePool()
        {
            static const VkDescriptorPoolSize sizes[] = { { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 8192 } };
            VkDescriptorPoolCreateInfo dpci{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
            dpci.maxSets = 2048;
            dpci.poolSizeCount = 1;
            dpci.pPoolSizes = sizes;
            VkDescriptorPool pool = VK_NULL_HANDLE;
            if (vkCreateDescriptorPool(s_device, &dpci, nullptr, &pool) != VK_SUCCESS)
                return VK_NULL_HANDLE;
            s_cachePools.push_back(pool);
            if (s_cachePools.size() % 4 == 0)
                fprintf(stderr, "[renderer] set cache: %zu descriptor pools\n", s_cachePools.size());
            return pool;
        }

        // A set of `setLayout` for the cache: a zombie no command buffer can still use, or a new one.
        VkDescriptorSet CacheSet(VkDescriptorSetLayout setLayout)
        {
            for (size_t i = 0; i < s_zombies.size(); i++)
                if (s_zombies[i].setLayout == setLayout && s_begins >= s_zombies[i].begins + 13)
                {
                    VkDescriptorSet set = s_zombies[i].set;
                    s_zombies[i] = s_zombies.back();
                    s_zombies.pop_back();
                    return set;
                }
            for (int attempt = 0; attempt < 2; attempt++)
            {
                if (s_cachePools.empty() || attempt == 1)
                    if (!NewCachePool())
                        return VK_NULL_HANDLE;
                VkDescriptorSetAllocateInfo dsai{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
                dsai.descriptorPool = s_cachePools.back();
                dsai.descriptorSetCount = 1;
                dsai.pSetLayouts = &setLayout;
                VkDescriptorSet set = VK_NULL_HANDLE;
                if (vkAllocateDescriptorSets(s_device, &dsai, &set) == VK_SUCCESS)
                    return set;
            }
            return VK_NULL_HANDLE;
        }

        void Bury(const CachedSet& c)
        {
            s_zombies.push_back({ c.setLayout, c.set, s_begins });
        }
    }

    void PushCached(VkCommandBuffer cmd, VkPipelineBindPoint bindPoint, VkPipelineLayout layout, uint32_t set,
        uint32_t writeCount, const VkWriteDescriptorSet* writes)
    {
        if (!s_emulated || !s_cacheOn || !s_cacheWindow.load(std::memory_order_relaxed))
        {
            Push()(cmd, bindPoint, layout, set, writeCount, writes);
            return;
        }
        VkDescriptorSet ds = VK_NULL_HANDLE;
        {
            std::lock_guard lock(s_mutex);
            static VkPipelineLayout lastLayout = VK_NULL_HANDLE;
            static uint32_t lastSet = ~0u;
            static VkDescriptorSetLayout lastSetLayout = VK_NULL_HANDLE;
            if (layout != lastLayout || set != lastSet)
            {
                auto it = s_pipelineLayouts.find(layout);
                if (it == s_pipelineLayouts.end() || set >= it->second.sets.size() || !it->second.sets[set])
                    lastSetLayout = VK_NULL_HANDLE;
                else
                    lastSetLayout = it->second.sets[set];
                lastLayout = layout;
                lastSet = set;
            }
            const VkDescriptorSetLayout setLayout = lastSetLayout;
            bool cacheable = setLayout != VK_NULL_HANDLE;
            thread_local std::vector<uint64_t> key;
            key.clear();
            key.push_back(uint64_t(reinterpret_cast<uintptr_t>(setLayout)));
            for (uint32_t i = 0; cacheable && i < writeCount; i++)
            {
                const VkWriteDescriptorSet& w = writes[i];
                if (w.descriptorType != VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || w.descriptorCount != 1 || !w.pImageInfo ||
                    w.dstArrayElement != 0)
                {
                    cacheable = false;
                    break;
                }
                key.push_back(uint64_t(w.dstBinding) << 32 | uint32_t(w.pImageInfo->imageLayout));
                key.push_back(uint64_t(reinterpret_cast<uintptr_t>(w.pImageInfo->imageView)));
                key.push_back(uint64_t(reinterpret_cast<uintptr_t>(w.pImageInfo->sampler)));
            }
            if (cacheable)
            {
                const uint64_t h = HashKey(key);
                auto it = s_cache.find(h);
                if (it != s_cache.end() && it->second.key == key)
                {
                    ds = it->second.set;
                    s_cacheHits++;
                }
                else if (it == s_cache.end())
                {
                    if (s_cache.size() >= kCacheMax)
                    {
                        for (auto& [hash, c] : s_cache)
                            Bury(c);
                        s_cache.clear();
                        s_cacheByView.clear();
                        fprintf(stderr, "[renderer] set cache: full (%zu sets), started over\n", kCacheMax);
                    }
                    ds = CacheSet(setLayout);
                    if (ds)
                    {
                        thread_local std::vector<VkWriteDescriptorSet> copy;
                        copy.assign(writes, writes + writeCount);
                        for (VkWriteDescriptorSet& w : copy)
                            w.dstSet = ds;
                        vkUpdateDescriptorSets(s_device, writeCount, copy.data(), 0, nullptr);
                        CachedSet& c = s_cache[h];
                        c.key = key;
                        c.setLayout = setLayout;
                        c.set = ds;
                        for (uint32_t i = 0; i < writeCount; i++)
                        {
                            std::vector<uint64_t>& v = s_cacheByView[writes[i].pImageInfo->imageView];
                            if (std::find(v.begin(), v.end(), h) == v.end())
                                v.push_back(h);
                        }
                        s_cacheMisses++;
                    }
                }
                // (else a hash collision with another set: pushed as before)
            }
        }
        if (ds)
            vkCmdBindDescriptorSets(cmd, bindPoint, layout, set, 1, &ds, 0, nullptr);
        else
            EmulatedPush(cmd, bindPoint, layout, set, writeCount, writes);
    }

    void ForgetImageView(VkImageView view)
    {
        if (!s_emulated || !s_cacheOn || view == VK_NULL_HANDLE)
            return;
        std::lock_guard lock(s_mutex);
        auto v = s_cacheByView.find(view);
        if (v == s_cacheByView.end())
            return;
        for (uint64_t h : v->second)
        {
            auto it = s_cache.find(h);
            if (it == s_cache.end())
                continue;
            Bury(it->second);
            s_cache.erase(it);
        }
        s_cacheByView.erase(v);
    }

    bool CacheAlternates() { return s_cacheAlt; }
    void SetCacheWindow(bool on) { s_cacheWindow.store(on, std::memory_order_relaxed); }

    void CacheStats(unsigned long long& hits, unsigned long long& misses, unsigned& held)
    {
        std::lock_guard lock(s_mutex);
        hits = s_cacheHits;
        misses = s_cacheMisses;
        held = unsigned(s_cache.size());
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

    VkResult BeginCommandBufferExtra(VkCommandBuffer cmd, const VkCommandBufferBeginInfo* info)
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

    VkResult BeginCommandBuffer(VkCommandBuffer cmd, const VkCommandBufferBeginInfo* info)
    {
        if (s_emulated)
        {
            std::lock_guard lock(s_mutex);
            s_begins++;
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
