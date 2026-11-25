// SPDX-License-Identifier: GPL-3.0-or-later
// Android port: the renderer's Vulkan commands recorded off the command
// processor's thread (renderer.cpp, NFSMW_DEFER_CMD).
//
// On a Mali-G52 phone the driver's share of the command processor was a
// quarter of its time (simpleperf: vkCmd*, the push-descriptor fallback's
// vkAllocateDescriptorSets/vkUpdateDescriptorSets, vkQueueSubmit), on one of
// the two big cores the game's own threads need. Here each vkCmd* call on the
// renderer's command buffer is kept as a closure in a stream (its arguments,
// arrays included, copied into the stream's arena), and a recorder thread
// replays the stream into the real command buffer and submits it. Calls on
// any other command buffer go straight to Vulkan.
//
// renderer.cpp includes this after Vulkan and maps the vkCmd* names it uses
// to these wrappers with macros, so its call sites stay as they were.
#pragma once

#include <vulkan/vulkan.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>
#include <vector>

namespace gpu::dcr
{
    // Called by Add every 64 commands, and by Publish (the renderer wakes its recorder: commands are replayed
    // while the rest of the submission is still being recorded).
    inline void (*g_notify)() = nullptr;

    class Stream
    {
    public:
        // The recording side (one thread) appends; the replaying side (another) reads what was published.
        void Reset()
        {
            m_block = 0;
            m_used = 0;
            m_count = 0;
            m_published.store(0, std::memory_order_relaxed);
            m_big.clear();
        }

        void* Alloc(size_t n)
        {
            n = (n + 15) & ~size_t(15);
            if (n > kBlock)
            {
                m_big.emplace_back(new uint8_t[n]);  // (as the blocks: the pointer stays valid)
                return m_big.back().get();
            }
            if (m_blocks.empty() || m_used + n > kBlock)
            {
                if (!m_blocks.empty())
                    m_block++;
                if (m_block >= m_blocks.size())
                {
                    // (Pointers handed out stay valid when the vector grows: they point into the blocks.)
                    m_blocks.emplace_back(new uint8_t[kBlock]);
                }
                m_used = 0;
            }
            void* p = m_blocks[m_block].get() + m_used;
            m_used += n;
            return p;
        }

        template <typename T>
        const T* Copy(const T* src, size_t count)
        {
            if (!src || count == 0)
                return nullptr;
            T* d = static_cast<T*>(Alloc(sizeof(T) * count));
            std::memcpy(static_cast<void*>(d), src, sizeof(T) * count);
            return d;
        }

        template <typename F>
        void Add(const F& f)
        {
            static_assert(std::is_trivially_copyable_v<F> && std::is_trivially_destructible_v<F>);
            void* p = Alloc(sizeof(F));
            new (p) F(f);
            const size_t chunk = m_count / kChunkOps;
            if (!m_chunks[chunk])
                m_chunks[chunk].reset(new Op[kChunkOps]);
            m_chunks[chunk][m_count % kChunkOps] = { [](VkCommandBuffer cb, const void* arg) { (*static_cast<const F*>(arg))(cb); }, p };
            m_count++;
            if ((m_count & 63) == 0)
                Publish();
        }

        // Everything added so far, for the replaying side.
        void Publish()
        {
            m_published.store(m_count, std::memory_order_release);
            if (g_notify)
                g_notify();
        }

        size_t Published() const { return m_published.load(std::memory_order_acquire); }

        // Commands [from, to) (to <= Published()).
        void Replay(VkCommandBuffer cb, size_t from, size_t to) const
        {
            for (size_t i = from; i < to; i++)
            {
                const Op& op = m_chunks[i / kChunkOps][i % kChunkOps];
                op.run(cb, op.arg);
            }
        }

    private:
        static constexpr size_t kBlock = 256 * 1024;
        static constexpr size_t kChunkOps = 1024, kChunks = 1024;  // (a submission has ~2-20 thousand)
        struct Op
        {
            void (*run)(VkCommandBuffer, const void*);
            const void* arg;
        };
        // Arena blocks and op chunks never move once made: the replaying side reads them while more are added.
        std::vector<std::unique_ptr<uint8_t[]>> m_blocks;
        std::vector<std::unique_ptr<uint8_t[]>> m_big;
        size_t m_block = 0, m_used = 0;
        std::unique_ptr<Op[]> m_chunks[kChunks];
        size_t m_count = 0;
        std::atomic<size_t> m_published{ 0 };
    };

    // Where the renderer's command buffer's commands go now (null: to Vulkan).
    inline Stream* g_stream = nullptr;
    inline VkCommandBuffer g_cb = VK_NULL_HANDLE;
    inline PFN_vkCmdPushDescriptorSetKHR g_push = nullptr;  // the real push (the extension or pushfb's fallback)
    inline bool Deferring(VkCommandBuffer cb) { return g_stream && cb == g_cb; }

#define DCR_DIRECT(call) \
    if (!Deferring(cb))  \
    {                    \
        call;            \
        return;          \
    }

    inline void CmdBindPipeline(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipeline p)
    {
        DCR_DIRECT(vkCmdBindPipeline(cb, bp, p));
        g_stream->Add([=](VkCommandBuffer c) { vkCmdBindPipeline(c, bp, p); });
    }
    inline void CmdSetViewport(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkViewport* v)
    {
        DCR_DIRECT(vkCmdSetViewport(cb, first, n, v));
        const VkViewport* d = g_stream->Copy(v, n);
        g_stream->Add([=](VkCommandBuffer c) { vkCmdSetViewport(c, first, n, d); });
    }
    inline void CmdSetScissor(VkCommandBuffer cb, uint32_t first, uint32_t n, const VkRect2D* r)
    {
        DCR_DIRECT(vkCmdSetScissor(cb, first, n, r));
        const VkRect2D* d = g_stream->Copy(r, n);
        g_stream->Add([=](VkCommandBuffer c) { vkCmdSetScissor(c, first, n, d); });
    }
    inline void CmdPushConstants(VkCommandBuffer cb, VkPipelineLayout layout, VkShaderStageFlags stages, uint32_t offset,
        uint32_t size, const void* values)
    {
        DCR_DIRECT(vkCmdPushConstants(cb, layout, stages, offset, size, values));
        const uint8_t* d = g_stream->Copy(static_cast<const uint8_t*>(values), size);
        g_stream->Add([=](VkCommandBuffer c) { vkCmdPushConstants(c, layout, stages, offset, size, d); });
    }
    inline void CmdSetStencilCompareMask(VkCommandBuffer cb, VkStencilFaceFlags f, uint32_t v)
    {
        DCR_DIRECT(vkCmdSetStencilCompareMask(cb, f, v));
        g_stream->Add([=](VkCommandBuffer c) { vkCmdSetStencilCompareMask(c, f, v); });
    }
    inline void CmdSetStencilWriteMask(VkCommandBuffer cb, VkStencilFaceFlags f, uint32_t v)
    {
        DCR_DIRECT(vkCmdSetStencilWriteMask(cb, f, v));
        g_stream->Add([=](VkCommandBuffer c) { vkCmdSetStencilWriteMask(c, f, v); });
    }
    inline void CmdSetStencilReference(VkCommandBuffer cb, VkStencilFaceFlags f, uint32_t v)
    {
        DCR_DIRECT(vkCmdSetStencilReference(cb, f, v));
        g_stream->Add([=](VkCommandBuffer c) { vkCmdSetStencilReference(c, f, v); });
    }
    inline void CmdSetBlendConstants(VkCommandBuffer cb, const float v[4])
    {
        DCR_DIRECT(vkCmdSetBlendConstants(cb, v));
        const std::array<float, 4> d{ v[0], v[1], v[2], v[3] };
        g_stream->Add([=](VkCommandBuffer c) { vkCmdSetBlendConstants(c, d.data()); });
    }
    inline void CmdSetDepthBias(VkCommandBuffer cb, float a, float b, float s)
    {
        DCR_DIRECT(vkCmdSetDepthBias(cb, a, b, s));
        g_stream->Add([=](VkCommandBuffer c) { vkCmdSetDepthBias(c, a, b, s); });
    }
    inline void CmdBindDescriptorSets(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout layout, uint32_t first,
        uint32_t count, const VkDescriptorSet* sets, uint32_t dynCount, const uint32_t* dyn)
    {
        DCR_DIRECT(vkCmdBindDescriptorSets(cb, bp, layout, first, count, sets, dynCount, dyn));
        const VkDescriptorSet* s = g_stream->Copy(sets, count);
        const uint32_t* o = g_stream->Copy(dyn, dynCount);
        g_stream->Add([=](VkCommandBuffer c) { vkCmdBindDescriptorSets(c, bp, layout, first, count, s, dynCount, o); });
    }
    inline void CmdBindIndexBuffer(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkIndexType t)
    {
        DCR_DIRECT(vkCmdBindIndexBuffer(cb, b, off, t));
        g_stream->Add([=](VkCommandBuffer c) { vkCmdBindIndexBuffer(c, b, off, t); });
    }
    inline void CmdDraw(VkCommandBuffer cb, uint32_t n, uint32_t inst, uint32_t first, uint32_t firstInst)
    {
        DCR_DIRECT(vkCmdDraw(cb, n, inst, first, firstInst));
        g_stream->Add([=](VkCommandBuffer c) { vkCmdDraw(c, n, inst, first, firstInst); });
    }
    inline void CmdDrawIndexed(VkCommandBuffer cb, uint32_t n, uint32_t inst, uint32_t first, int32_t off, uint32_t firstInst)
    {
        DCR_DIRECT(vkCmdDrawIndexed(cb, n, inst, first, off, firstInst));
        g_stream->Add([=](VkCommandBuffer c) { vkCmdDrawIndexed(c, n, inst, first, off, firstInst); });
    }
    inline void CmdDispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z)
    {
        DCR_DIRECT(vkCmdDispatch(cb, x, y, z));
        g_stream->Add([=](VkCommandBuffer c) { vkCmdDispatch(c, x, y, z); });
    }
    inline void CmdPipelineBarrier(VkCommandBuffer cb, VkPipelineStageFlags src, VkPipelineStageFlags dst, VkDependencyFlags dep,
        uint32_t mc, const VkMemoryBarrier* mb, uint32_t bc, const VkBufferMemoryBarrier* bb, uint32_t ic, const VkImageMemoryBarrier* ib)
    {
        DCR_DIRECT(vkCmdPipelineBarrier(cb, src, dst, dep, mc, mb, bc, bb, ic, ib));
        const VkMemoryBarrier* m = g_stream->Copy(mb, mc);
        const VkBufferMemoryBarrier* b = g_stream->Copy(bb, bc);
        const VkImageMemoryBarrier* i = g_stream->Copy(ib, ic);
        g_stream->Add([=](VkCommandBuffer c) { vkCmdPipelineBarrier(c, src, dst, dep, mc, m, bc, b, ic, i); });
    }
    inline void CmdCopyBufferToImage(VkCommandBuffer cb, VkBuffer src, VkImage dst, VkImageLayout layout, uint32_t n,
        const VkBufferImageCopy* r)
    {
        DCR_DIRECT(vkCmdCopyBufferToImage(cb, src, dst, layout, n, r));
        const VkBufferImageCopy* d = g_stream->Copy(r, n);
        g_stream->Add([=](VkCommandBuffer c) { vkCmdCopyBufferToImage(c, src, dst, layout, n, d); });
    }
    inline void CmdCopyImageToBuffer(VkCommandBuffer cb, VkImage src, VkImageLayout layout, VkBuffer dst, uint32_t n,
        const VkBufferImageCopy* r)
    {
        DCR_DIRECT(vkCmdCopyImageToBuffer(cb, src, layout, dst, n, r));
        const VkBufferImageCopy* d = g_stream->Copy(r, n);
        g_stream->Add([=](VkCommandBuffer c) { vkCmdCopyImageToBuffer(c, src, layout, dst, n, d); });
    }
    inline void CmdCopyImage(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl, uint32_t n,
        const VkImageCopy* r)
    {
        DCR_DIRECT(vkCmdCopyImage(cb, src, sl, dst, dl, n, r));
        const VkImageCopy* d = g_stream->Copy(r, n);
        g_stream->Add([=](VkCommandBuffer c) { vkCmdCopyImage(c, src, sl, dst, dl, n, d); });
    }
    inline void CmdCopyBuffer(VkCommandBuffer cb, VkBuffer src, VkBuffer dst, uint32_t n, const VkBufferCopy* r)
    {
        DCR_DIRECT(vkCmdCopyBuffer(cb, src, dst, n, r));
        const VkBufferCopy* d = g_stream->Copy(r, n);
        g_stream->Add([=](VkCommandBuffer c) { vkCmdCopyBuffer(c, src, dst, n, d); });
    }
    inline void CmdBlitImage(VkCommandBuffer cb, VkImage src, VkImageLayout sl, VkImage dst, VkImageLayout dl, uint32_t n,
        const VkImageBlit* r, VkFilter f)
    {
        DCR_DIRECT(vkCmdBlitImage(cb, src, sl, dst, dl, n, r, f));
        const VkImageBlit* d = g_stream->Copy(r, n);
        g_stream->Add([=](VkCommandBuffer c) { vkCmdBlitImage(c, src, sl, dst, dl, n, d, f); });
    }
    inline void CmdClearColorImage(VkCommandBuffer cb, VkImage img, VkImageLayout l, const VkClearColorValue* v, uint32_t n,
        const VkImageSubresourceRange* r)
    {
        DCR_DIRECT(vkCmdClearColorImage(cb, img, l, v, n, r));
        const VkClearColorValue* cv = g_stream->Copy(v, 1);
        const VkImageSubresourceRange* d = g_stream->Copy(r, n);
        g_stream->Add([=](VkCommandBuffer c) { vkCmdClearColorImage(c, img, l, cv, n, d); });
    }
    inline void CmdClearDepthStencilImage(VkCommandBuffer cb, VkImage img, VkImageLayout l, const VkClearDepthStencilValue* v,
        uint32_t n, const VkImageSubresourceRange* r)
    {
        DCR_DIRECT(vkCmdClearDepthStencilImage(cb, img, l, v, n, r));
        const VkClearDepthStencilValue* cv = g_stream->Copy(v, 1);
        const VkImageSubresourceRange* d = g_stream->Copy(r, n);
        g_stream->Add([=](VkCommandBuffer c) { vkCmdClearDepthStencilImage(c, img, l, cv, n, d); });
    }
    inline void CmdClearAttachments(VkCommandBuffer cb, uint32_t na, const VkClearAttachment* a, uint32_t nr, const VkClearRect* r)
    {
        DCR_DIRECT(vkCmdClearAttachments(cb, na, a, nr, r));
        const VkClearAttachment* da = g_stream->Copy(a, na);
        const VkClearRect* dr = g_stream->Copy(r, nr);
        g_stream->Add([=](VkCommandBuffer c) { vkCmdClearAttachments(c, na, da, nr, dr); });
    }
    inline void CmdUpdateBuffer(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkDeviceSize size, const void* data)
    {
        DCR_DIRECT(vkCmdUpdateBuffer(cb, b, off, size, data));
        const uint8_t* d = g_stream->Copy(static_cast<const uint8_t*>(data), size_t(size));
        g_stream->Add([=](VkCommandBuffer c) { vkCmdUpdateBuffer(c, b, off, size, d); });
    }
    inline void CmdFillBuffer(VkCommandBuffer cb, VkBuffer b, VkDeviceSize off, VkDeviceSize size, uint32_t v)
    {
        DCR_DIRECT(vkCmdFillBuffer(cb, b, off, size, v));
        g_stream->Add([=](VkCommandBuffer c) { vkCmdFillBuffer(c, b, off, size, v); });
    }
    inline void CmdResetQueryPool(VkCommandBuffer cb, VkQueryPool p, uint32_t first, uint32_t n)
    {
        DCR_DIRECT(vkCmdResetQueryPool(cb, p, first, n));
        g_stream->Add([=](VkCommandBuffer c) { vkCmdResetQueryPool(c, p, first, n); });
    }
    inline void CmdWriteTimestamp(VkCommandBuffer cb, VkPipelineStageFlagBits s, VkQueryPool p, uint32_t q)
    {
        DCR_DIRECT(vkCmdWriteTimestamp(cb, s, p, q));
        g_stream->Add([=](VkCommandBuffer c) { vkCmdWriteTimestamp(c, s, p, q); });
    }
    inline void CmdBeginQuery(VkCommandBuffer cb, VkQueryPool p, uint32_t q, VkQueryControlFlags f)
    {
        DCR_DIRECT(vkCmdBeginQuery(cb, p, q, f));
        g_stream->Add([=](VkCommandBuffer c) { vkCmdBeginQuery(c, p, q, f); });
    }
    inline void CmdEndQuery(VkCommandBuffer cb, VkQueryPool p, uint32_t q)
    {
        DCR_DIRECT(vkCmdEndQuery(cb, p, q));
        g_stream->Add([=](VkCommandBuffer c) { vkCmdEndQuery(c, p, q); });
    }
    inline void CmdSetEvent(VkCommandBuffer cb, VkEvent e, VkPipelineStageFlags s)
    {
        DCR_DIRECT(vkCmdSetEvent(cb, e, s));
        g_stream->Add([=](VkCommandBuffer c) { vkCmdSetEvent(c, e, s); });
    }

    // Dynamic rendering through the context's function pointers (KHR or core).
    inline void BeginRendering(PFN_vkCmdBeginRenderingKHR fn, VkCommandBuffer cb, const VkRenderingInfoKHR* info)
    {
        DCR_DIRECT(fn(cb, info));
        VkRenderingInfoKHR* ri = const_cast<VkRenderingInfoKHR*>(g_stream->Copy(info, 1));
        ri->pNext = nullptr;  // (the renderer chains nothing)
        ri->pColorAttachments = g_stream->Copy(info->pColorAttachments, info->colorAttachmentCount);
        ri->pDepthAttachment = g_stream->Copy(info->pDepthAttachment, info->pDepthAttachment ? 1 : 0);
        ri->pStencilAttachment = g_stream->Copy(info->pStencilAttachment, info->pStencilAttachment ? 1 : 0);
        const VkRenderingInfoKHR* d = ri;
        g_stream->Add([=](VkCommandBuffer c) { fn(c, d); });
    }
    inline void EndRendering(PFN_vkCmdEndRenderingKHR fn, VkCommandBuffer cb)
    {
        DCR_DIRECT(fn(cb));
        g_stream->Add([=](VkCommandBuffer c) { fn(c); });
    }

    // Descriptor writes with their info arrays (images, buffers, texel views).
    inline const VkWriteDescriptorSet* CopyWrites(uint32_t n, const VkWriteDescriptorSet* w)
    {
        VkWriteDescriptorSet* d = const_cast<VkWriteDescriptorSet*>(g_stream->Copy(w, n));
        for (uint32_t i = 0; i < n; i++)
        {
            d[i].pNext = nullptr;
            d[i].pImageInfo = g_stream->Copy(w[i].pImageInfo, w[i].pImageInfo ? w[i].descriptorCount : 0);
            d[i].pBufferInfo = g_stream->Copy(w[i].pBufferInfo, w[i].pBufferInfo ? w[i].descriptorCount : 0);
            d[i].pTexelBufferView = g_stream->Copy(w[i].pTexelBufferView, w[i].pTexelBufferView ? w[i].descriptorCount : 0);
        }
        return d;
    }
    // The renderer's s_pushDescriptorSet (same signature as vkCmdPushDescriptorSetKHR).
    inline void VKAPI_CALL PushDescriptorSet(VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout layout, uint32_t set,
        uint32_t n, const VkWriteDescriptorSet* w)
    {
        DCR_DIRECT(g_push(cb, bp, layout, set, n, w));
        const VkWriteDescriptorSet* d = CopyWrites(n, w);
        const PFN_vkCmdPushDescriptorSetKHR push = g_push;
        g_stream->Add([=](VkCommandBuffer c) { push(c, bp, layout, set, n, d); });
    }
    // pushfb::PushCached (the draws' textures), passed in to keep this header free of push_fallback.h.
    using PushCachedFn = void (*)(VkCommandBuffer, VkPipelineBindPoint, VkPipelineLayout, uint32_t, uint32_t, const VkWriteDescriptorSet*);
    inline void PushCached(PushCachedFn fn, VkCommandBuffer cb, VkPipelineBindPoint bp, VkPipelineLayout layout, uint32_t set,
        uint32_t n, const VkWriteDescriptorSet* w)
    {
        DCR_DIRECT(fn(cb, bp, layout, set, n, w));
        const VkWriteDescriptorSet* d = CopyWrites(n, w);
        g_stream->Add([=](VkCommandBuffer c) { fn(c, bp, layout, set, n, d); });
    }

#undef DCR_DIRECT
}

// The renderer's vkCmd* calls through the wrappers (renderer.cpp includes this last).
#define vkCmdBindPipeline ::gpu::dcr::CmdBindPipeline
#define vkCmdSetViewport ::gpu::dcr::CmdSetViewport
#define vkCmdSetScissor ::gpu::dcr::CmdSetScissor
#define vkCmdPushConstants ::gpu::dcr::CmdPushConstants
#define vkCmdSetStencilCompareMask ::gpu::dcr::CmdSetStencilCompareMask
#define vkCmdSetStencilWriteMask ::gpu::dcr::CmdSetStencilWriteMask
#define vkCmdSetStencilReference ::gpu::dcr::CmdSetStencilReference
#define vkCmdSetBlendConstants ::gpu::dcr::CmdSetBlendConstants
#define vkCmdSetDepthBias ::gpu::dcr::CmdSetDepthBias
#define vkCmdBindDescriptorSets ::gpu::dcr::CmdBindDescriptorSets
#define vkCmdBindIndexBuffer ::gpu::dcr::CmdBindIndexBuffer
#define vkCmdDraw ::gpu::dcr::CmdDraw
#define vkCmdDrawIndexed ::gpu::dcr::CmdDrawIndexed
#define vkCmdDispatch ::gpu::dcr::CmdDispatch
#define vkCmdPipelineBarrier ::gpu::dcr::CmdPipelineBarrier
#define vkCmdCopyBufferToImage ::gpu::dcr::CmdCopyBufferToImage
#define vkCmdCopyImageToBuffer ::gpu::dcr::CmdCopyImageToBuffer
#define vkCmdCopyImage ::gpu::dcr::CmdCopyImage
#define vkCmdCopyBuffer ::gpu::dcr::CmdCopyBuffer
#define vkCmdBlitImage ::gpu::dcr::CmdBlitImage
#define vkCmdClearColorImage ::gpu::dcr::CmdClearColorImage
#define vkCmdClearDepthStencilImage ::gpu::dcr::CmdClearDepthStencilImage
#define vkCmdClearAttachments ::gpu::dcr::CmdClearAttachments
#define vkCmdUpdateBuffer ::gpu::dcr::CmdUpdateBuffer
#define vkCmdFillBuffer ::gpu::dcr::CmdFillBuffer
#define vkCmdResetQueryPool ::gpu::dcr::CmdResetQueryPool
#define vkCmdWriteTimestamp ::gpu::dcr::CmdWriteTimestamp
#define vkCmdBeginQuery ::gpu::dcr::CmdBeginQuery
#define vkCmdEndQuery ::gpu::dcr::CmdEndQuery
#define vkCmdSetEvent ::gpu::dcr::CmdSetEvent
