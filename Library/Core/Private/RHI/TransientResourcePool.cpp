#include "RHI/TransientResourcePool.h"
#include "Logging/LogMacros.h"
#include <utility>

namespace NorvesLib::RHI
{
    namespace
    {
        RenderTargetKey MakeRenderTargetKey(const TextureDesc& desc)
        {
            RenderTargetKey key;
            key.Width = desc.Width;
            key.Height = desc.Height;
            key.Depth = desc.Depth;
            key.MipLevels = desc.MipLevels;
            key.ArraySize = desc.ArraySize;
            key.Dimension = desc.Dimension;
            key.IsCubemap = desc.IsCubemap;
            key.Format = desc.TextureFormat;
            key.Usage = desc.Usage;
            return key;
        }
    } // namespace

    TransientResourcePool::~TransientResourcePool()
    {
        Shutdown();
    }

    bool TransientResourcePool::Initialize(IGPUResourceAllocator* allocator, uint32_t framesInFlight, uint32_t slotCount)
    {
        if (m_bInitialized)
        {
            return true;
        }

        if (!allocator)
        {
            return false;
        }

        m_Allocator = allocator;
        const uint32_t inFlight = framesInFlight > 0 ? framesInFlight : 1;
        m_FramesInFlight = slotCount > inFlight ? slotCount : inFlight;
        m_bSlotBySerial = m_FramesInFlight != inFlight;
        m_CurrentFrameSlot = 0;
        m_CurrentSerial = 0;
        m_bInitialized = true;
        return true;
    }

    void TransientResourcePool::Shutdown()
    {
        if (!m_bInitialized)
        {
            return;
        }

        ReleaseAll();
        m_Allocator = nullptr;
        m_bInitialized = false;
    }

    void TransientResourcePool::BeginFrame(uint64_t frameIndex)
    {
        ++m_CurrentSerial;
        // スロットが飛行中の数より多いときは回数で回す（前に同じスロットを使ったフレームは、飛行中の数より前なので完了している）
        m_CurrentFrameSlot = m_bSlotBySerial
            ? static_cast<uint32_t>(m_CurrentSerial % m_FramesInFlight)
            : static_cast<uint32_t>(frameIndex % m_FramesInFlight);
    }

    void TransientResourcePool::EndFrame()
    {
        // 使った描画先は鍵ごとの並びの先頭へ、借りた順のまま戻す。次に同じスロットを使うフレームが同じ順に借りれば、
        // 同じ役目に同じ texture が返る（後ろへ足すと、借りなかった物が前へ回り、役目と texture の組が周回ごとにずれる。
        // ずれると鍵に texture を含む framebuffer を持ち続けられず、毎フレーム作り直すことになる）。
        Core::Container::Map<RenderTargetKey, size_t> insertPositions;
        for (auto& resource : m_UsedRenderTargets)
        {
            resource.LastUsedFrameSlot = m_CurrentFrameSlot;
            resource.LastUsedSerial = m_CurrentSerial;
            auto& resources = m_RTPool[resource.TextureKey];
            size_t& insertPosition = insertPositions[resource.TextureKey];
            resources.insert(resources.begin() + static_cast<ptrdiff_t>(insertPosition), std::move(resource));
            ++insertPosition;
        }

        for (auto& resource : m_UsedBuffers)
        {
            resource.LastUsedFrameSlot = m_CurrentFrameSlot;
            resource.LastUsedSerial = m_CurrentSerial;
            m_BufferPool[resource.BufferKeyValue].push_back(std::move(resource));
        }

        m_UsedRenderTargets.clear();
        m_UsedBuffers.clear();
    }

    ITexture* TransientResourcePool::AcquireTexture(const TextureDesc& desc)
    {
        const auto* allocation = AcquireTextureAllocation(desc);
        return allocation ? allocation->Texture : nullptr;
    }

    TexturePtr TransientResourcePool::AcquireTextureShared(const TextureDesc& desc)
    {
        const auto* allocation = AcquireTextureAllocation(desc);
        if (!allocation)
        {
            return nullptr;
        }
        return allocation->Owner ? allocation->Owner : TexturePtr(allocation->Texture, [](ITexture*) {});
    }

    const TextureAllocation* TransientResourcePool::AcquireTextureAllocation(const TextureDesc& desc)
    {
        if (!m_bInitialized || !m_Allocator)
        {
            return nullptr;
        }

        RenderTargetKey key = MakeRenderTargetKey(desc);

        auto it = m_RTPool.find(key);
        if (it != m_RTPool.end())
        {
            auto& resources = it->second;
            for (auto resourceIt = resources.begin(); resourceIt != resources.end(); ++resourceIt)
            {
                if (resourceIt->LastUsedFrameSlot == m_CurrentFrameSlot &&
                    resourceIt->LastUsedSerial < m_CurrentSerial &&
                    resourceIt->Texture.IsValid())
                {
                    m_UsedRenderTargets.push_back(std::move(*resourceIt));
                    resources.erase(resourceIt);
                    return &m_UsedRenderTargets.back().Texture;
                }
            }
        }

        TextureAllocation allocation = m_Allocator->AllocateTexture(desc, AllocationType::Transient);
        if (!allocation.IsValid())
        {
            return nullptr;
        }

        if (allocation.Size == 0)
        {
            allocation.Size = EstimateTextureSize(desc);
        }

        PooledResource<ITexture> resource;
        resource.Resource = allocation.Texture;
        resource.TextureKey = key;
        resource.Size = allocation.Size;
        resource.Texture = std::move(allocation);
        m_UsedRenderTargets.push_back(std::move(resource));
        return &m_UsedRenderTargets.back().Texture;
    }

    ITexture* TransientResourcePool::AcquireRenderTarget(uint32_t width, uint32_t height, Format format, const char* debugName)
    {
        TextureDesc desc = TextureDesc::RenderTarget(width, height, format, debugName);
        return AcquireTexture(desc);
    }

    ITexture* TransientResourcePool::AcquireDepthStencil(uint32_t width, uint32_t height, Format format, const char* debugName)
    {
        TextureDesc desc = TextureDesc::DepthStencil(width, height, format, debugName);
        return AcquireTexture(desc);
    }

    IBuffer* TransientResourcePool::AcquireBuffer(uint64_t size, ResourceUsage usage, const char* debugName)
    {
        const auto* allocation = AcquireBufferAllocation(size, usage, debugName);
        return allocation ? allocation->Buffer : nullptr;
    }

    BufferPtr TransientResourcePool::AcquireBufferShared(uint64_t size, ResourceUsage usage, const char* debugName)
    {
        const auto* allocation = AcquireBufferAllocation(size, usage, debugName);
        if (!allocation)
        {
            return nullptr;
        }
        return allocation->Owner ? allocation->Owner : BufferPtr(allocation->Buffer, [](IBuffer*) {});
    }

    const BufferAllocation* TransientResourcePool::AcquireBufferAllocation(uint64_t size, ResourceUsage usage, const char* debugName)
    {
        if (!m_bInitialized || !m_Allocator)
        {
            return nullptr;
        }

        BufferKey key;
        key.Size = size;
        key.Usage = usage;
        key.CPUAccessible = false;

        auto it = m_BufferPool.find(key);
        if (it != m_BufferPool.end())
        {
            auto& resources = it->second;
            for (auto resourceIt = resources.begin(); resourceIt != resources.end(); ++resourceIt)
            {
                if (resourceIt->LastUsedFrameSlot == m_CurrentFrameSlot &&
                    resourceIt->LastUsedSerial < m_CurrentSerial &&
                    resourceIt->Buffer.IsValid())
                {
                    m_UsedBuffers.push_back(std::move(*resourceIt));
                    resources.erase(resourceIt);
                    return &m_UsedBuffers.back().Buffer;
                }
            }
        }

        BufferDesc desc(size, usage, false, debugName);
        BufferAllocation allocation = m_Allocator->AllocateBuffer(desc, AllocationType::Transient);
        if (!allocation.IsValid())
        {
            return nullptr;
        }

        if (allocation.Size == 0)
        {
            allocation.Size = size;
        }

        PooledResource<IBuffer> resource;
        resource.Resource = allocation.Buffer;
        resource.BufferKeyValue = key;
        resource.Size = static_cast<size_t>(allocation.Size);
        resource.Buffer = std::move(allocation);
        m_UsedBuffers.push_back(std::move(resource));
        return &m_UsedBuffers.back().Buffer;
    }

    void TransientResourcePool::Trim()
    {
        if (!m_Allocator)
        {
            return;
        }

        size_t memoryUsage = GetPoolMemoryUsage();
        if (memoryUsage <= m_MaxPoolMemory)
        {
            return;
        }

        for (auto& [key, resources] : m_RTPool)
        {
            for (auto it = resources.begin(); it != resources.end() && memoryUsage > m_MaxPoolMemory;)
            {
                if (it->LastUsedFrameSlot == m_CurrentFrameSlot &&
                    it->LastUsedSerial < m_CurrentSerial)
                {
                    memoryUsage -= it->Size;
                    m_Allocator->FreeTexture(it->Texture);
                    it = resources.erase(it);
                    continue;
                }
                ++it;
            }
        }

        for (auto& [key, resources] : m_BufferPool)
        {
            for (auto it = resources.begin(); it != resources.end() && memoryUsage > m_MaxPoolMemory;)
            {
                if (it->LastUsedFrameSlot == m_CurrentFrameSlot &&
                    it->LastUsedSerial < m_CurrentSerial)
                {
                    memoryUsage -= it->Size;
                    m_Allocator->FreeBuffer(it->Buffer);
                    it = resources.erase(it);
                    continue;
                }
                ++it;
            }
        }
    }

    size_t TransientResourcePool::TrimUnused(uint64_t unusedFrameCount)
    {
        if (!m_Allocator)
        {
            return 0;
        }

        if (unusedFrameCount <= m_FramesInFlight)
        {
            unusedFrameCount = static_cast<uint64_t>(m_FramesInFlight) + 1;
        }

        size_t released = 0;
        const auto trimPool = [this, unusedFrameCount, &released](auto& pool, auto freeResource)
        {
            for (auto it = pool.begin(); it != pool.end();)
            {
                auto& resources = it->second;
                for (auto resource = resources.begin(); resource != resources.end();)
                {
                    if (m_CurrentSerial - resource->LastUsedSerial >= unusedFrameCount)
                    {
                        freeResource(*resource);
                        resource = resources.erase(resource);
                        ++released;
                    }
                    else
                    {
                        ++resource;
                    }
                }

                if (resources.empty())
                {
                    it = pool.erase(it);
                }
                else
                {
                    ++it;
                }
            }
        };

        trimPool(m_RTPool, [this](auto& resource) { m_Allocator->FreeTexture(resource.Texture); });
        trimPool(m_BufferPool, [this](auto& resource) { m_Allocator->FreeBuffer(resource.Buffer); });
        return released;
    }

    void TransientResourcePool::ReleaseAll()
    {
        if (m_Allocator)
        {
            for (auto& [key, resources] : m_RTPool)
            {
                for (auto& resource : resources)
                {
                    m_Allocator->FreeTexture(resource.Texture);
                }
            }

            for (auto& [key, resources] : m_BufferPool)
            {
                for (auto& resource : resources)
                {
                    m_Allocator->FreeBuffer(resource.Buffer);
                }
            }

            for (auto& resource : m_UsedRenderTargets)
            {
                m_Allocator->FreeTexture(resource.Texture);
            }

            for (auto& resource : m_UsedBuffers)
            {
                m_Allocator->FreeBuffer(resource.Buffer);
            }
        }

        m_RTPool.clear();
        m_BufferPool.clear();
        m_UsedRenderTargets.clear();
        m_UsedBuffers.clear();
    }

    size_t TransientResourcePool::GetPooledRenderTargetCount() const
    {
        size_t count = 0;
        for (const auto &[key, resources] : m_RTPool)
        {
            count += resources.size();
        }
        return count;
    }

    size_t TransientResourcePool::GetPooledBufferCount() const
    {
        size_t count = 0;
        for (const auto &[size, resources] : m_BufferPool)
        {
            count += resources.size();
        }
        return count;
    }

    size_t TransientResourcePool::GetPoolMemoryUsage() const
    {
        size_t total = 0;
        for (const auto &[key, resources] : m_RTPool)
        {
            for (const auto &res : resources)
            {
                total += res.Size;
            }
        }
        for (const auto &[size, resources] : m_BufferPool)
        {
            for (const auto &res : resources)
            {
                total += res.Size;
            }
        }
        return total;
    }

} // namespace NorvesLib::RHI
