#include "VulkanDevice.h"
#include "VulkanCommandList.h"
#include "VulkanBuffer.h"
#include "VulkanTexture.h"
#include "VulkanSampler.h"
#include "VulkanPipeline.h"
#include "VulkanRayTracingPipeline.h"
#include "VulkanRenderPass.h"
#include "VulkanFramebuffer.h"
#include "VulkanDescriptorSet.h"
#include "VulkanAccelerationStructure.h"
#include "RHI/SubmissionSerialAllocator.h"
#include "RHI/FrameResourceWriteTracker.h"
#include "Logging/LogMacros.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <cstring>

namespace NorvesLib::RHI::Vulkan
{

    using namespace NorvesLib::Core::Container;

    static_assert(sizeof(DrawIndirectCommand) == sizeof(VkDrawIndirectCommand));
    static_assert(sizeof(DispatchIndirectCommand) == sizeof(VkDispatchIndirectCommand));

    namespace
    {
        vk::BuildAccelerationStructureFlagsKHR GetAccelerationStructureBuildFlags(
            const AccelerationStructureDesc& desc)
        {
            vk::BuildAccelerationStructureFlagsKHR flags =
                desc.preferFastBuild
                    ? vk::BuildAccelerationStructureFlagBitsKHR::ePreferFastBuild
                    : vk::BuildAccelerationStructureFlagBitsKHR::ePreferFastTrace;
            if (desc.allowUpdate)
            {
                flags |= vk::BuildAccelerationStructureFlagBitsKHR::eAllowUpdate;
            }
            if (desc.allowCompaction)
            {
                flags |= vk::BuildAccelerationStructureFlagBitsKHR::eAllowCompaction;
            }
            return flags;
        }

        void AddAccelerationStructureBuildBarrier(vk::CommandBuffer commandBuffer)
        {
            vk::MemoryBarrier barrier{};
            barrier.srcAccessMask = vk::AccessFlagBits::eAccelerationStructureReadKHR |
                                    vk::AccessFlagBits::eAccelerationStructureWriteKHR;
            barrier.dstAccessMask = vk::AccessFlagBits::eAccelerationStructureReadKHR |
                                    vk::AccessFlagBits::eAccelerationStructureWriteKHR;
            commandBuffer.pipelineBarrier(
                vk::PipelineStageFlagBits::eAllCommands,
                vk::PipelineStageFlagBits::eAccelerationStructureBuildKHR,
                {},
                1,
                &barrier,
                0,
                nullptr,
                0,
                nullptr);
        }

        void AddAccelerationStructureWriteBarrier(vk::CommandBuffer commandBuffer)
        {
            vk::MemoryBarrier barrier{};
            barrier.srcAccessMask = vk::AccessFlagBits::eAccelerationStructureWriteKHR;
            barrier.dstAccessMask = vk::AccessFlagBits::eAccelerationStructureReadKHR |
                                    vk::AccessFlagBits::eAccelerationStructureWriteKHR;
            commandBuffer.pipelineBarrier(
                vk::PipelineStageFlagBits::eAccelerationStructureBuildKHR,
                vk::PipelineStageFlagBits::eAllCommands,
                {},
                1,
                &barrier,
                0,
                nullptr,
                0,
                nullptr);
        }

        vk::ImageAspectFlags GetBarrierAspectMask(const VulkanTexture& texture)
        {
            if ((texture.GetUsage() & ResourceUsage::DepthStencil) != ResourceUsage::None)
            {
                vk::ImageAspectFlags aspectMask = vk::ImageAspectFlagBits::eDepth;
                if (texture.GetFormat() == Format::D24_UNORM_S8_UINT)
                {
                    aspectMask |= vk::ImageAspectFlagBits::eStencil;
                }
                return aspectMask;
            }

            return vk::ImageAspectFlagBits::eColor;
        }

        vk::ImageLayout ToVkImageLayout(TextureLayout layout)
        {
            switch (layout)
            {
            case TextureLayout::General:
                return vk::ImageLayout::eGeneral;
            case TextureLayout::ColorAttachment:
                return vk::ImageLayout::eColorAttachmentOptimal;
            case TextureLayout::DepthStencilAttachment:
                return vk::ImageLayout::eDepthStencilAttachmentOptimal;
            case TextureLayout::DepthStencilReadOnly:
                return vk::ImageLayout::eDepthStencilReadOnlyOptimal;
            case TextureLayout::ShaderReadOnly:
                return vk::ImageLayout::eShaderReadOnlyOptimal;
            case TextureLayout::TransferSource:
                return vk::ImageLayout::eTransferSrcOptimal;
            case TextureLayout::TransferDest:
                return vk::ImageLayout::eTransferDstOptimal;
            case TextureLayout::Present:
                return vk::ImageLayout::ePresentSrcKHR;
            default:
                return vk::ImageLayout::eUndefined;
            }
        }

        TextureLayout FromVkImageLayout(vk::ImageLayout layout)
        {
            switch (layout)
            {
            case vk::ImageLayout::eGeneral:
                return TextureLayout::General;
            case vk::ImageLayout::eColorAttachmentOptimal:
                return TextureLayout::ColorAttachment;
            case vk::ImageLayout::eDepthStencilAttachmentOptimal:
                return TextureLayout::DepthStencilAttachment;
            case vk::ImageLayout::eDepthStencilReadOnlyOptimal:
                return TextureLayout::DepthStencilReadOnly;
            case vk::ImageLayout::eShaderReadOnlyOptimal:
                return TextureLayout::ShaderReadOnly;
            case vk::ImageLayout::eTransferSrcOptimal:
                return TextureLayout::TransferSource;
            case vk::ImageLayout::eTransferDstOptimal:
                return TextureLayout::TransferDest;
            case vk::ImageLayout::ePresentSrcKHR:
                return TextureLayout::Present;
            default:
                return TextureLayout::Undefined;
            }
        }
    } // namespace

    //===========================================================================================
    // ResourceBarrierTrackerの実装
    //===========================================================================================

    vk::AccessFlags ResourceBarrierTracker::ResourceStateToAccessFlags(ResourceState state) const
    {
        switch (state)
        {
        case ResourceState::Common:
            return {};
        case ResourceState::VertexBuffer:
            return vk::AccessFlagBits::eVertexAttributeRead;
        case ResourceState::IndexBuffer:
            return vk::AccessFlagBits::eIndexRead;
        case ResourceState::ConstantBuffer:
            return vk::AccessFlagBits::eUniformRead;
        case ResourceState::RenderTarget:
            return vk::AccessFlagBits::eColorAttachmentWrite | vk::AccessFlagBits::eColorAttachmentRead;
        case ResourceState::DepthWrite:
            return vk::AccessFlagBits::eDepthStencilAttachmentWrite | vk::AccessFlagBits::eDepthStencilAttachmentRead;
        case ResourceState::DepthRead:
            return vk::AccessFlagBits::eDepthStencilAttachmentRead;
        case ResourceState::ShaderResource:
            return vk::AccessFlagBits::eShaderRead;
        case ResourceState::UnorderedAccess:
            return vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite;
        case ResourceState::RayTracingStorage:
            return vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite;
        case ResourceState::PixelShaderWrite:
            return vk::AccessFlagBits::eShaderRead | vk::AccessFlagBits::eShaderWrite;
        case ResourceState::IndirectArgument:
            return vk::AccessFlagBits::eIndirectCommandRead;
        case ResourceState::CopySource:
            return vk::AccessFlagBits::eTransferRead;
        case ResourceState::CopyDest:
            return vk::AccessFlagBits::eTransferWrite;
        case ResourceState::HostRead:
            return vk::AccessFlagBits::eHostRead;
        case ResourceState::GenericRead:
            // バッファの読み取り全般（頂点・インデックス・定数・storage・間接引数・コピー元）
            return vk::AccessFlagBits::eVertexAttributeRead | vk::AccessFlagBits::eIndexRead |
                   vk::AccessFlagBits::eUniformRead | vk::AccessFlagBits::eShaderRead |
                   vk::AccessFlagBits::eIndirectCommandRead | vk::AccessFlagBits::eTransferRead;
        case ResourceState::Present:
            return {};
        default:
            return {};
        }
    }

    vk::PipelineStageFlags ResourceBarrierTracker::ResourceStateToPipelineStageFlags(
        ResourceState state,
        bool bRayTracingPipelineEnabled) const
    {
        switch (state)
        {
        case ResourceState::Common:
            return vk::PipelineStageFlagBits::eTopOfPipe;
        case ResourceState::VertexBuffer:
        case ResourceState::IndexBuffer:
            return vk::PipelineStageFlagBits::eVertexInput;
        case ResourceState::ConstantBuffer:
            return vk::PipelineStageFlagBits::eVertexShader | vk::PipelineStageFlagBits::eFragmentShader;
        case ResourceState::RenderTarget:
            return vk::PipelineStageFlagBits::eColorAttachmentOutput;
        case ResourceState::DepthWrite:
        case ResourceState::DepthRead:
            return vk::PipelineStageFlagBits::eEarlyFragmentTests | vk::PipelineStageFlagBits::eLateFragmentTests;
        case ResourceState::ShaderResource:
        {
            vk::PipelineStageFlags stageFlags =
                vk::PipelineStageFlagBits::eFragmentShader |
                vk::PipelineStageFlagBits::eComputeShader;
            if (bRayTracingPipelineEnabled)
            {
                stageFlags |= vk::PipelineStageFlagBits::eRayTracingShaderKHR;
            }
            return stageFlags;
        }
        case ResourceState::UnorderedAccess:
            return vk::PipelineStageFlagBits::eComputeShader;
        case ResourceState::PixelShaderWrite:
            return vk::PipelineStageFlagBits::eFragmentShader;
        case ResourceState::RayTracingStorage:
            return bRayTracingPipelineEnabled
                       ? vk::PipelineStageFlagBits::eRayTracingShaderKHR
                       : vk::PipelineStageFlagBits::eAllCommands;
        case ResourceState::IndirectArgument:
            return vk::PipelineStageFlagBits::eDrawIndirect;
        case ResourceState::CopySource:
        case ResourceState::CopyDest:
            return vk::PipelineStageFlagBits::eTransfer;
        case ResourceState::HostRead:
            return vk::PipelineStageFlagBits::eHost;
        case ResourceState::GenericRead:
        {
            vk::PipelineStageFlags stageFlags =
                vk::PipelineStageFlagBits::eDrawIndirect | vk::PipelineStageFlagBits::eVertexInput |
                vk::PipelineStageFlagBits::eVertexShader | vk::PipelineStageFlagBits::eFragmentShader |
                vk::PipelineStageFlagBits::eComputeShader | vk::PipelineStageFlagBits::eTransfer;
            if (bRayTracingPipelineEnabled)
            {
                stageFlags |= vk::PipelineStageFlagBits::eRayTracingShaderKHR |
                              vk::PipelineStageFlagBits::eAccelerationStructureBuildKHR;
            }
            return stageFlags;
        }
        case ResourceState::Present:
            return vk::PipelineStageFlagBits::eBottomOfPipe;
        default:
            return vk::PipelineStageFlagBits::eTopOfPipe;
        }
    }

    vk::ImageLayout ResourceBarrierTracker::ResourceStateToImageLayout(ResourceState state) const
    {
        switch (state)
        {
        case ResourceState::Common:
            return vk::ImageLayout::eGeneral;
        case ResourceState::RenderTarget:
            return vk::ImageLayout::eColorAttachmentOptimal;
        case ResourceState::DepthWrite:
            return vk::ImageLayout::eDepthStencilAttachmentOptimal;
        case ResourceState::DepthRead:
            return vk::ImageLayout::eDepthStencilReadOnlyOptimal;
        case ResourceState::ShaderResource:
            return vk::ImageLayout::eShaderReadOnlyOptimal;
        case ResourceState::UnorderedAccess:
        case ResourceState::RayTracingStorage:
            return vk::ImageLayout::eGeneral;
        case ResourceState::CopySource:
            return vk::ImageLayout::eTransferSrcOptimal;
        case ResourceState::CopyDest:
            return vk::ImageLayout::eTransferDstOptimal;
        case ResourceState::Present:
            return vk::ImageLayout::ePresentSrcKHR;
        default:
            return vk::ImageLayout::eUndefined;
        }
    }

    //===========================================================================================
    // PipelineStateCacheの実装
    //===========================================================================================

    bool PipelineStateCache::GraphicsPipelineCacheKey::operator==(const GraphicsPipelineCacheKey &other) const
    {
        return renderPass == other.renderPass &&
               topology == other.topology &&
               cullMode == other.cullMode &&
               frontFace == other.frontFace &&
               polygonMode == other.polygonMode &&
               bDepthTestEnable == other.bDepthTestEnable &&
               bDepthWriteEnable == other.bDepthWriteEnable &&
               depthCompareOp == other.depthCompareOp &&
               bBlendEnable == other.bBlendEnable;
    }

    std::size_t PipelineStateCache::GraphicsPipelineCacheKeyHash::operator()(const GraphicsPipelineCacheKey &key) const
    {
        std::size_t h = 0;
        h ^= std::hash<VkRenderPass>()(static_cast<VkRenderPass>(key.renderPass)) << 1;
        h ^= std::hash<int>()(static_cast<int>(key.topology)) << 2;
        h ^= std::hash<VkCullModeFlags>()(static_cast<VkCullModeFlags>(key.cullMode)) << 3;
        h ^= std::hash<bool>()(key.bDepthTestEnable) << 4;
        h ^= std::hash<bool>()(key.bBlendEnable) << 5;
        return h;
    }

    bool PipelineStateCache::ComputePipelineCacheKey::operator==(const ComputePipelineCacheKey &other) const
    {
        return computeShader == other.computeShader;
    }

    std::size_t PipelineStateCache::ComputePipelineCacheKeyHash::operator()(const ComputePipelineCacheKey &key) const
    {
        return std::hash<VkShaderModule>()(static_cast<VkShaderModule>(key.computeShader));
    }

    //===========================================================================================
    // VulkanCommandListの実装
    //===========================================================================================

    VulkanCommandList::VulkanCommandList(TSharedPtr<VulkanDevice> device)
        : m_device(device)
    {
        // コマンドプールはリストごとに専用で持つ。描画スレッドが記録しているプールへ、
        // 別のスレッドが確保・解放・記録で触れないようにするため。
        m_commandPool = m_device->CreateExclusiveCommandPool();

        // フレームごとのコマンドバッファを割り当て
        vk::CommandBufferAllocateInfo allocInfo;
        allocInfo.commandPool = m_commandPool;
        allocInfo.level = vk::CommandBufferLevel::ePrimary;
        allocInfo.commandBufferCount = MAX_COMMAND_BUFFERS;

        auto result = m_device->GetVkDevice().allocateCommandBuffers(allocInfo);
        if (result.result != vk::Result::eSuccess)
        {
            m_device->GetVkDevice().destroyCommandPool(m_commandPool);
            throw std::runtime_error("コマンドバッファの割り当てに失敗しました");
        }

        m_commandBuffers.reserve(MAX_COMMAND_BUFFERS);
        for (uint32_t i = 0; i < MAX_COMMAND_BUFFERS; ++i)
        {
            m_commandBuffers.push_back(result.value[i]);
        }
        m_commandBuffer = m_commandBuffers[0];

        // フェンスの作成
        vk::FenceCreateInfo fenceInfo;
        fenceInfo.flags = vk::FenceCreateFlagBits::eSignaled;

        auto fenceResult = m_device->GetVkDevice().createFence(fenceInfo);
        if (fenceResult.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("フェンスの作成に失敗しました");
        }
        m_fence = fenceResult.value;

        // ディスクリプタプールの作成
        CreateDescriptorPool();

        const VkDevice vkDevice = static_cast<VkDevice>(m_device->GetVkDevice());
        m_pfnBeginDebugUtilsLabel = reinterpret_cast<PFN_vkCmdBeginDebugUtilsLabelEXT>(
            vkGetDeviceProcAddr(vkDevice, "vkCmdBeginDebugUtilsLabelEXT"));
        m_pfnEndDebugUtilsLabel = reinterpret_cast<PFN_vkCmdEndDebugUtilsLabelEXT>(
            vkGetDeviceProcAddr(vkDevice, "vkCmdEndDebugUtilsLabelEXT"));

#if NORVES_ENABLE_STATS
        CreateTimestampQueryPool();
#endif
    }

    vk::PipelineStageFlags VulkanCommandList::ResolvePipelineStageFlags(
        ResourceState state) const
    {
        const bool bRayTracingPipelineEnabled =
            m_device != nullptr &&
            m_device->GetCapabilities().RayTracing.bRayTracingPipeline;
        return m_barrierTracker.ResourceStateToPipelineStageFlags(
            state, bRayTracingPipelineEnabled);
    }

    VulkanCommandList::~VulkanCommandList()
    {
        m_device->WaitIdle();

#if NORVES_ENABLE_STATS
        DestroyTimestampQueryPool();
#endif

        DestroyDescriptorPool();

        if (m_fence)
        {
            m_device->GetVkDevice().destroyFence(m_fence);
        }

        if (m_commandBuffers.size() > 0)
        {
            m_device->GetVkDevice().freeCommandBuffers(
                m_commandPool,
                static_cast<uint32_t>(m_commandBuffers.size()),
                m_commandBuffers.data());
        }
        m_device->GetVkDevice().destroyCommandPool(m_commandPool);
    }

    void VulkanCommandList::Begin()
    {
        ThrowIfCurrentFrameSlotPending();

        // フェンスを待機
        const vk::Result waitResult = m_device->GetVkDevice().waitForFences(
            1, &m_fence, vk::True, UINT64_MAX);
        if (waitResult != vk::Result::eSuccess)
        {
            m_device->ThrowIfFatalResult(waitResult, "コマンドフェンスの待機に失敗しました");
            throw std::runtime_error("コマンドフェンスの待機に失敗しました");
        }

#if NORVES_ENABLE_STATS
        NotifyGPUTimestampFrameSlotCompleted(
            m_currentFrameIndex,
            m_DirectFrameSlotSubmissionSerials[m_currentFrameIndex]);
        ResolveGPUTimestampResultsForSlot(m_currentFrameIndex);
#endif

        // フェンスは提出の直前にリセットする（記録だけして中止・未提出で終えても、次の Begin の待機が止まらない）
        Reset();

        vk::CommandBufferBeginInfo beginInfo;
        beginInfo.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit;

        auto result = m_commandBuffer.begin(beginInfo);
        if (result != vk::Result::eSuccess)
        {
            throw std::runtime_error("コマンドバッファの開始に失敗しました");
        }

        m_bIsRecording = true;
        m_SubmissionState = CommandListSubmissionState::Recording;
#if NORVES_ENABLE_STATS
        PrepareGPUTimestampSlotForRecording();
#endif
    }

    void VulkanCommandList::BeginRecording()
    {
        // 現在のフレームのコマンドバッファを使用（SetFrameIndexで設定済み）
        // 束で提出した slot は、完了の通知が届くまで記録し直さない
        ThrowIfCurrentFrameSlotPending();
#if NORVES_ENABLE_STATS
        ResolveGPUTimestampResultsForSlot(m_currentFrameIndex);
#endif

        Reset();

        vk::CommandBufferBeginInfo beginInfo;
        beginInfo.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit;

        auto result = m_commandBuffer.begin(beginInfo);
        if (result != vk::Result::eSuccess)
        {
            throw std::runtime_error("コマンドバッファの開始に失敗しました");
        }

        m_bIsRecording = true;
        m_SubmissionState = CommandListSubmissionState::Recording;
#if NORVES_ENABLE_STATS
        PrepareGPUTimestampSlotForRecording();
#endif
    }

    void VulkanCommandList::SetFrameIndex(uint32_t frameIndex)
    {
        m_currentFrameIndex = frameIndex % MAX_COMMAND_BUFFERS;
        m_commandBuffer = m_commandBuffers[m_currentFrameIndex];
    }

    void VulkanCommandList::End()
    {
        if (!m_bIsRecording)
        {
            return;
        }

        if (m_bInRenderPass)
        {
            EndRenderPass();
        }

#if NORVES_ENABLE_STATS
        if (m_LegacyGPUTimestampScope.IsValid())
        {
            EndGPUTimestamp();
        }
#endif

        auto result = m_commandBuffer.end();
        if (result != vk::Result::eSuccess)
        {
            throw std::runtime_error("コマンドバッファの終了に失敗しました");
        }

        m_bIsRecording = false;
        m_SubmissionState = CommandListSubmissionState::Recorded;
    }

    bool VulkanCommandList::SupportsGPUTimestamps() const
    {
#if NORVES_ENABLE_STATS
        return m_bTimestampSupported;
#else
        return false;
#endif
    }

    uint32_t VulkanCommandList::GetMaximumGPUTimestampScopesPerFrame() const
    {
        return SupportsGPUTimestamps() ? MaximumGPUTimestampScopesPerFrame : 0u;
    }

    void VulkanCommandList::BeginGPUTimestampFrame(uint64_t frameNumber)
    {
#if NORVES_ENABLE_STATS
        if (!m_bTimestampSupported || !m_bIsRecording || m_bTimestampFrameActive)
        {
            ++m_InvalidGPUTimestampOperationCount;
            return;
        }

        Detail::GPUTimestampFrameBatch& batch = m_TimestampFrameBatches[m_currentFrameIndex];
        if (!Detail::TryBeginGPUTimestampFrame(batch, frameNumber, batch.bQueriesReset))
        {
            ++m_InvalidGPUTimestampOperationCount;
            return;
        }
        m_bTimestampFrameActive = true;
#else
        (void)frameNumber;
#endif
    }

    GPUTimestampScopeHandle VulkanCommandList::BeginGPUTimestampScope(const char* scopeName)
    {
#if NORVES_ENABLE_STATS
        GPUTimestampScopeHandle handle;
        if (!m_bTimestampSupported || !m_bIsRecording || !m_bTimestampFrameActive)
        {
            ++m_InvalidGPUTimestampOperationCount;
            return handle;
        }

        Detail::GPUTimestampFrameBatch& batch = m_TimestampFrameBatches[m_currentFrameIndex];
        const auto status = Detail::TryBeginGPUTimestampScope(batch, m_currentFrameIndex, scopeName, handle);
        if (status == Detail::GPUTimestampScopeBeginStatus::DroppedAtLimit)
        {
            return {};
        }
        if (status == Detail::GPUTimestampScopeBeginStatus::Invalid)
        {
            ++m_InvalidGPUTimestampOperationCount;
            return {};
        }

        m_commandBuffer.writeTimestamp(
            vk::PipelineStageFlagBits::eTopOfPipe,
            m_timestampQueryPool,
            GetTimestampQueryBaseIndex(handle.FrameSlotIndex, handle.ScopeIndex));
        return handle;
#else
        (void)scopeName;
        return {};
#endif
    }

    void VulkanCommandList::EndGPUTimestampScope(GPUTimestampScopeHandle handle)
    {
#if NORVES_ENABLE_STATS
        if (!m_bTimestampSupported || !m_bIsRecording || !m_bTimestampFrameActive ||
            handle.FrameSlotIndex != m_currentFrameIndex)
        {
            ++m_InvalidGPUTimestampOperationCount;
            return;
        }

        Detail::GPUTimestampFrameBatch& batch = m_TimestampFrameBatches[m_currentFrameIndex];
        if (!Detail::TryEndGPUTimestampScope(batch, handle))
        {
            ++m_InvalidGPUTimestampOperationCount;
            return;
        }

        m_commandBuffer.writeTimestamp(
            vk::PipelineStageFlagBits::eBottomOfPipe,
            m_timestampQueryPool,
            GetTimestampQueryBaseIndex(handle.FrameSlotIndex, handle.ScopeIndex) + 1u);
#else
        (void)handle;
#endif
    }

    void VulkanCommandList::EndGPUTimestampFrame()
    {
#if NORVES_ENABLE_STATS
        if (!m_bTimestampSupported || !m_bTimestampFrameActive)
        {
            ++m_InvalidGPUTimestampOperationCount;
            return;
        }
        if (!Detail::TryEndGPUTimestampFrame(m_TimestampFrameBatches[m_currentFrameIndex]))
        {
            ++m_InvalidGPUTimestampOperationCount;
            return;
        }
        m_bTimestampFrameActive = false;
        m_bLegacyPrivateTimestampFrame = false;
#endif
    }

    void VulkanCommandList::CommitGPUTimestampSubmission(uint32_t frameSlotIndex,
                                                         uint64_t submissionSerial)
    {
        if (submissionSerial != 0u)
        {
            CommitPendingAccelerationStructureBuilds(frameSlotIndex);
        }

#if NORVES_ENABLE_STATS
        if (frameSlotIndex >= MAX_COMMAND_BUFFERS)
        {
            ++m_InvalidGPUTimestampOperationCount;
            return;
        }

        Detail::GPUTimestampFrameBatch& batch = m_TimestampFrameBatches[frameSlotIndex];
        if (batch.State == Detail::GPUTimestampFrameState::Empty)
        {
            return;
        }
        if (!Detail::TryCommitGPUTimestampSubmission(batch, submissionSerial))
        {
            ++m_InvalidGPUTimestampOperationCount;
            AbortGPUTimestampFrame(frameSlotIndex);
        }
#else
        (void)frameSlotIndex;
        (void)submissionSerial;
#endif
    }

    void VulkanCommandList::AbortGPUTimestampFrame(uint32_t frameSlotIndex) noexcept
    {
#if NORVES_ENABLE_STATS
        if (frameSlotIndex >= MAX_COMMAND_BUFFERS)
        {
            ++m_InvalidGPUTimestampOperationCount;
            return;
        }
        Detail::AbortGPUTimestampFrameBatch(m_TimestampFrameBatches[frameSlotIndex]);
        if (frameSlotIndex == m_currentFrameIndex)
        {
            m_bTimestampFrameActive = false;
            m_bLegacyPrivateTimestampFrame = false;
            m_LegacyGPUTimestampScope = {};
        }
#else
        (void)frameSlotIndex;
#endif
    }

    void VulkanCommandList::NotifyGPUTimestampFrameSlotCompleted(
        uint32_t frameSlotIndex,
        uint64_t completedSubmissionSerial)
    {
#if NORVES_ENABLE_STATS
        if (frameSlotIndex >= MAX_COMMAND_BUFFERS)
        {
            ++m_InvalidGPUTimestampOperationCount;
            return;
        }
        (void)Detail::TryNotifyGPUTimestampFrameCompleted(
            m_TimestampFrameBatches[frameSlotIndex],
            completedSubmissionSerial);
        // 完了した slot はその場で読み出す（束の全リストの結果が、同じフレームの頭で揃う）。
        // まだ読めない分は次の通知か、その slot の記録の開始で読み直す
        ResolveGPUTimestampResultsForSlot(frameSlotIndex);
#else
        (void)frameSlotIndex;
        (void)completedSubmissionSerial;
#endif
    }

    void VulkanCommandList::ConsumeCompletedGPUTimestampResults(
        VariableArray<GPUTimestampResult>& outResults)
    {
#if NORVES_ENABLE_STATS
        outResults = m_CompletedGPUTimestampResults;
        m_CompletedGPUTimestampResults.clear();
        // 捨てた区間の数は返さずに消す。件数が必要な場合は 2 引数の版を使う。
        m_CompletedGPUTimestampDroppedScopeCounts.clear();
#else
        outResults.clear();
#endif
    }

    void VulkanCommandList::BeginGPUTimestamp(const char* markerName)
    {
#if NORVES_ENABLE_STATS
        if (!m_bTimestampSupported || !m_bIsRecording || m_LegacyGPUTimestampScope.IsValid())
        {
            return;
        }
        if (!m_bTimestampFrameActive)
        {
            BeginGPUTimestampFrame(0u);
            m_bLegacyPrivateTimestampFrame = m_bTimestampFrameActive;
        }
        m_LegacyGPUTimestampScope = BeginGPUTimestampScope(
            markerName ? markerName : "FrameGPU");
        if (m_LegacyGPUTimestampScope.IsValid())
        {
            m_TimestampFrameBatches[m_currentFrameIndex]
                .Scopes[m_LegacyGPUTimestampScope.ScopeIndex]
                .bLegacy = true;
        }
#else
        (void)markerName;
#endif
    }

    void VulkanCommandList::EndGPUTimestamp()
    {
#if NORVES_ENABLE_STATS
        if (!m_bTimestampSupported || !m_LegacyGPUTimestampScope.IsValid())
        {
            return;
        }
        const bool bFinalizePrivateFrame = m_bLegacyPrivateTimestampFrame;
        EndGPUTimestampScope(m_LegacyGPUTimestampScope);
        m_LegacyGPUTimestampScope = {};
        if (bFinalizePrivateFrame)
        {
            EndGPUTimestampFrame();
        }
#endif
    }

    float VulkanCommandList::GetLastGPUTimestampDurationMs() const
    {
#if NORVES_ENABLE_STATS
        return m_lastGPUTimestampDurationMs;
#else
        return 0.0f;
#endif
    }

    void VulkanCommandList::BeginDebugMarker(const char* name)
    {
        if (!m_bIsRecording ||
            name == nullptr ||
            name[0] == '\0' ||
            m_pfnBeginDebugUtilsLabel == nullptr)
        {
            return;
        }

        VkDebugUtilsLabelEXT labelInfo = {};
        labelInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT;
        labelInfo.pLabelName = name;
        labelInfo.color[0] = 0.25f;
        labelInfo.color[1] = 0.65f;
        labelInfo.color[2] = 1.0f;
        labelInfo.color[3] = 1.0f;

        m_pfnBeginDebugUtilsLabel(static_cast<VkCommandBuffer>(m_commandBuffer), &labelInfo);
    }

    void VulkanCommandList::EndDebugMarker()
    {
        if (!m_bIsRecording ||
            m_pfnEndDebugUtilsLabel == nullptr)
        {
            return;
        }

        m_pfnEndDebugUtilsLabel(static_cast<VkCommandBuffer>(m_commandBuffer));
    }

    void VulkanCommandList::Submit(bool bWaitForCompletion)
    {
        // 中止したリスト（コマンドバッファを初期状態へ戻した）と、束で提出して完了待ちのリストは提出しない
        if (m_SubmissionState == CommandListSubmissionState::Aborted ||
            m_SubmissionState == CommandListSubmissionState::Pending)
        {
            throw std::runtime_error("中止したか完了待ちのコマンドリストを提出しようとしました");
        }

        vk::SubmitInfo submitInfo;
        submitInfo.commandBufferCount = 1;
        submitInfo.pCommandBuffers = &m_commandBuffer;

        // 出してある sparse の結び付けの完了を待ってから実行する（結んだタイルを読む描画より前に結び付けを終える）。
        // タイムラインの最新の値を待つので、送信に失敗しても戻す必要はない。
        // 描画の完了を通知する値の割り当てと提出は、結び付けの提出と同じミューテックスの下で行う
        // （タイルを外す結び付けが、この描画の完了を待てるようにする。失敗したときは窓口の破棄で値が戻る）。
        VulkanDevice::GraphicsSubmitScope submitScope(*m_device);
        vk::Semaphore sparseBindWait;
        uint64_t sparseBindWaitValue = 0;
        const vk::PipelineStageFlags sparseBindWaitStage = vk::PipelineStageFlagBits::eAllCommands;
        vk::Semaphore renderSignal;
        uint64_t renderSignalValue = 0;
        vk::TimelineSemaphoreSubmitInfo sparseBindTimelineInfo{};
        const bool bSparseBindWait = submitScope.GetSparseBindWait(sparseBindWait, sparseBindWaitValue);
        const bool bRenderSignal = submitScope.AcquireRenderSignal(renderSignal, renderSignalValue);
        if (bSparseBindWait)
        {
            sparseBindTimelineInfo.waitSemaphoreValueCount = 1;
            sparseBindTimelineInfo.pWaitSemaphoreValues = &sparseBindWaitValue;
            submitInfo.waitSemaphoreCount = 1;
            submitInfo.pWaitSemaphores = &sparseBindWait;
            submitInfo.pWaitDstStageMask = &sparseBindWaitStage;
        }
        if (bRenderSignal)
        {
            sparseBindTimelineInfo.signalSemaphoreValueCount = 1;
            sparseBindTimelineInfo.pSignalSemaphoreValues = &renderSignalValue;
            submitInfo.signalSemaphoreCount = 1;
            submitInfo.pSignalSemaphores = &renderSignal;
        }
        if (bSparseBindWait || bRenderSignal)
        {
            submitInfo.pNext = &sparseBindTimelineInfo;
        }

        vk::Queue queue = m_device->GetGraphicsQueue();
#if NORVES_ENABLE_STATS
        uint64_t submittedSerial = 0u;
        vk::Result resetResult = vk::Result::eSuccess;
        vk::Result submitResult = vk::Result::eSuccess;
        const Detail::GPUTimestampSubmissionSequenceStatus submissionStatus =
            Detail::ExecuteGPUTimestampSubmissionSequence(
                this,
                m_currentFrameIndex,
                true,
                [&](uint64_t& outSerial)
                {
                    return RHI::Detail::TryAllocateSubmissionSerial(
                        m_DirectNextSubmissionSerial,
                        outSerial);
                },
                [&]()
                {
                    resetResult = m_device->GetVkDevice().resetFences(1, &m_fence);
                    return resetResult == vk::Result::eSuccess;
                },
                [&]()
                {
                    submitResult = queue.submit(1, &submitInfo, m_fence);
                    const bool bSubmitted = submitResult == vk::Result::eSuccess;
                    if (bSubmitted)
                    {
                        submitScope.Commit();
                    }
                    return bSubmitted;
                },
                submittedSerial);
        if (submissionStatus == Detail::GPUTimestampSubmissionSequenceStatus::SerialAllocationFailed)
        {
            throw std::runtime_error("コマンド送信serialが枯渇しました");
        }
        if (submissionStatus == Detail::GPUTimestampSubmissionSequenceStatus::FenceResetFailed)
        {
            m_device->ThrowIfFatalResult(resetResult, "コマンドフェンスのリセットに失敗しました");
            throw std::runtime_error("コマンドフェンスのリセットに失敗しました");
        }
        if (submissionStatus != Detail::GPUTimestampSubmissionSequenceStatus::Success)
        {
            m_device->ThrowIfFatalResult(submitResult, "コマンドの送信に失敗しました");
            throw std::runtime_error("コマンドの送信に失敗しました");
        }

        m_DirectNextSubmissionSerial = submittedSerial;
        m_DirectFrameSlotSubmissionSerials[m_currentFrameIndex] = submittedSerial;
#else
        const vk::Result resetResult = m_device->GetVkDevice().resetFences(1, &m_fence);
        if (resetResult != vk::Result::eSuccess)
        {
            m_device->ThrowIfFatalResult(resetResult, "コマンドフェンスのリセットに失敗しました");
            throw std::runtime_error("コマンドフェンスのリセットに失敗しました");
        }
        const vk::Result result = queue.submit(1, &submitInfo, m_fence);
        if (result != vk::Result::eSuccess)
        {
            m_device->ThrowIfFatalResult(result, "コマンドの送信に失敗しました");
            throw std::runtime_error("コマンドの送信に失敗しました");
        }
        submitScope.Commit();
#endif

        CommitPendingAccelerationStructureBuilds(m_currentFrameIndex);
        // 直接の提出は自分のフェンスで再利用を守る（次の Begin が待つ）ので、束の完了待ちには入れない
        m_SubmissionState = CommandListSubmissionState::Idle;

        if (bWaitForCompletion)
        {
            const vk::Result waitResult = m_device->GetVkDevice().waitForFences(
                1, &m_fence, vk::True, UINT64_MAX);
            if (waitResult != vk::Result::eSuccess)
            {
                m_device->ThrowIfFatalResult(waitResult, "コマンド送信完了の待機に失敗しました");
                throw std::runtime_error("コマンド送信完了の待機に失敗しました");
            }
#if NORVES_ENABLE_STATS
            NotifyGPUTimestampFrameSlotCompleted(m_currentFrameIndex, submittedSerial);
#endif
        }

#if NORVES_BUILD_DEVELOPMENT
        if (m_device->ConsumeForcedDeviceLost(ForcedDeviceLostPoint::Submit))
        {
            m_device->ThrowForcedDeviceLost("コマンドの送信に失敗しました（注入）");
        }
#endif
    }

    void VulkanCommandList::ThrowIfCurrentFrameSlotPending() const
    {
        if (m_FrameSlotPendingSubmissionSerials[m_currentFrameIndex] != 0u)
        {
            throw std::runtime_error("束で提出した slot のコマンドバッファを、完了の通知の前に記録し直そうとしました");
        }
    }

    void VulkanCommandList::AbortSubmission() noexcept
    {
        if (m_SubmissionState != CommandListSubmissionState::Recording &&
            m_SubmissionState != CommandListSubmissionState::Recorded)
        {
            return;
        }

        AbortGPUTimestampFrame(m_currentFrameIndex);
        // 記録中・記録済みのコマンドバッファは提出していないので、ここで初期状態へ戻せる。
        // 中身を捨てるので、次の記録の開始（Reset を通る）まで提出を拒む。
        (void)m_commandBuffer.reset({});
        m_frameResourceLeases[m_currentFrameIndex].pendingAccelerationStructureBuilds.clear();
        m_bIsRecording = false;
        m_bInRenderPass = false;
        m_SubmissionState = CommandListSubmissionState::Aborted;
    }

    void VulkanCommandList::NotifySubmissionCompleted(uint64_t completedSubmissionSerial)
    {
        if (completedSubmissionSerial == 0u)
        {
            return;
        }
        for (uint64_t& pendingSerial : m_FrameSlotPendingSubmissionSerials)
        {
            if (pendingSerial != 0u && pendingSerial <= completedSubmissionSerial)
            {
                pendingSerial = 0u;
            }
        }
        if (m_SubmissionState == CommandListSubmissionState::Pending &&
            m_LastSubmissionSerial <= completedSubmissionSerial)
        {
            m_SubmissionState = CommandListSubmissionState::Idle;
        }
    }

    void VulkanCommandList::MarkBatchSubmitted(uint64_t submissionSerial)
    {
        m_FrameSlotPendingSubmissionSerials[m_currentFrameIndex] = submissionSerial;
        m_LastSubmissionSerial = submissionSerial;
        m_SubmissionState = CommandListSubmissionState::Pending;
    }

    bool VulkanCommandList::CollectSubmissionBatch(const CommandListPtr *commandLists,
                                                   uint32_t commandListCount,
                                                   VariableArray<VulkanCommandList *> &outCommandLists,
                                                   VariableArray<vk::CommandBuffer> &outCommandBuffers)
    {
        outCommandLists.clear();
        outCommandBuffers.clear();
        if (commandLists == nullptr || commandListCount == 0u)
        {
            return false;
        }

        outCommandLists.reserve(commandListCount);
        outCommandBuffers.reserve(commandListCount);
        for (uint32_t index = 0; index < commandListCount; ++index)
        {
            auto *vulkanCommandList = dynamic_cast<VulkanCommandList *>(commandLists[index].get());
            if (vulkanCommandList == nullptr ||
                vulkanCommandList->m_SubmissionState != CommandListSubmissionState::Recorded)
            {
                return false;
            }
            for (const VulkanCommandList *collected : outCommandLists)
            {
                if (collected == vulkanCommandList)
                {
                    return false;
                }
            }
            outCommandLists.push_back(vulkanCommandList);
            outCommandBuffers.push_back(vulkanCommandList->m_commandBuffer);
        }
        return true;
    }

    void VulkanCommandList::AbortSubmissionBatch(const CommandListPtr *commandLists,
                                                 uint32_t commandListCount) noexcept
    {
        if (commandLists == nullptr)
        {
            return;
        }
        for (uint32_t index = 0; index < commandListCount; ++index)
        {
            if (commandLists[index])
            {
                commandLists[index]->AbortSubmission();
            }
        }
    }

    uint64_t VulkanCommandList::SubmitBatchAndWait(const CommandListPtr *commandLists, uint32_t commandListCount)
    {
        VariableArray<VulkanCommandList *> batchLists;
        VariableArray<vk::CommandBuffer> batchBuffers;
        if (!CollectSubmissionBatch(commandLists, commandListCount, batchLists, batchBuffers))
        {
            AbortSubmissionBatch(commandLists, commandListCount);
            return 0u;
        }

        // 窓口のフェンスで前の提出（直接の提出を含む）の完了を待ってから使う
        const vk::Result previousWaitResult = m_device->GetVkDevice().waitForFences(1, &m_fence, vk::True, UINT64_MAX);
        if (previousWaitResult != vk::Result::eSuccess)
        {
            AbortSubmissionBatch(commandLists, commandListCount);
            m_device->ThrowIfFatalResult(previousWaitResult, "束の提出の前の待機に失敗しました");
            return 0u;
        }

        vk::SubmitInfo submitInfo;
        submitInfo.commandBufferCount = static_cast<uint32_t>(batchBuffers.size());
        submitInfo.pCommandBuffers = batchBuffers.data();

        // 直接の提出（Submit）と同じく、出してある sparse の結び付けの完了を待ち、描画の完了を結び付けの側へ通知する
        VulkanDevice::GraphicsSubmitScope submitScope(*m_device);
        vk::Semaphore sparseBindWait;
        uint64_t sparseBindWaitValue = 0;
        const vk::PipelineStageFlags sparseBindWaitStage = vk::PipelineStageFlagBits::eAllCommands;
        vk::Semaphore renderSignal;
        uint64_t renderSignalValue = 0;
        vk::TimelineSemaphoreSubmitInfo timelineInfo{};
        const bool bSparseBindWait = submitScope.GetSparseBindWait(sparseBindWait, sparseBindWaitValue);
        const bool bRenderSignal = submitScope.AcquireRenderSignal(renderSignal, renderSignalValue);
        if (bSparseBindWait)
        {
            timelineInfo.waitSemaphoreValueCount = 1;
            timelineInfo.pWaitSemaphoreValues = &sparseBindWaitValue;
            submitInfo.waitSemaphoreCount = 1;
            submitInfo.pWaitSemaphores = &sparseBindWait;
            submitInfo.pWaitDstStageMask = &sparseBindWaitStage;
        }
        if (bRenderSignal)
        {
            timelineInfo.signalSemaphoreValueCount = 1;
            timelineInfo.pSignalSemaphoreValues = &renderSignalValue;
            submitInfo.signalSemaphoreCount = 1;
            submitInfo.pSignalSemaphores = &renderSignal;
        }
        if (bSparseBindWait || bRenderSignal)
        {
            submitInfo.pNext = &timelineInfo;
        }

        vk::Queue queue = m_device->GetGraphicsQueue();
        uint64_t submittedSerial = 0u;
        vk::Result resetResult = vk::Result::eSuccess;
        vk::Result submitResult = vk::Result::eSuccess;
        const Detail::GPUTimestampSubmissionSequenceStatus submissionStatus =
            Detail::ExecuteCommandListBatchSubmissionSequence(
                batchLists,
                true,
                [&](uint64_t& outSerial)
                {
                    return RHI::Detail::TryAllocateSubmissionSerial(
                        m_BatchNextSubmissionSerial,
                        outSerial);
                },
                [&]()
                {
                    resetResult = m_device->GetVkDevice().resetFences(1, &m_fence);
                    return resetResult == vk::Result::eSuccess;
                },
                [&]()
                {
                    submitResult = queue.submit(1, &submitInfo, m_fence);
                    const bool bSubmitted = submitResult == vk::Result::eSuccess;
                    if (bSubmitted)
                    {
                        submitScope.Commit();
                    }
                    return bSubmitted;
                },
                submittedSerial);
        if (submissionStatus != Detail::GPUTimestampSubmissionSequenceStatus::Success)
        {
            m_device->ThrowIfFatalResult(resetResult, "束の提出の前のフェンスのリセットに失敗しました");
            m_device->ThrowIfFatalResult(submitResult, "束の提出に失敗しました");
            return 0u;
        }
        m_BatchNextSubmissionSerial = submittedSerial;

        const vk::Result waitResult = m_device->GetVkDevice().waitForFences(1, &m_fence, vk::True, UINT64_MAX);
        if (waitResult != vk::Result::eSuccess)
        {
            m_device->ThrowIfFatalResult(waitResult, "束の提出の完了の待機に失敗しました");
            throw std::runtime_error("束の提出の完了の待機に失敗しました");
        }
        for (VulkanCommandList *list : batchLists)
        {
            list->NotifySubmissionCompleted(submittedSerial);
#if NORVES_ENABLE_STATS
            // 直接の提出（Submit(true)）と同じく、待った束の GPU の時間も完了として読み出す
            list->NotifyGPUTimestampFrameSlotCompleted(list->m_currentFrameIndex, submittedSerial);
#endif
        }

#if NORVES_BUILD_DEVELOPMENT
        if (m_device->ConsumeForcedDeviceLost(ForcedDeviceLostPoint::Submit))
        {
            m_device->ThrowForcedDeviceLost("束の提出に失敗しました（注入）");
        }
#endif
        return submittedSerial;
    }

    void VulkanCommandList::BeginRenderPass(RenderPassPtr renderPass, FramebufferPtr framebuffer)
    {
        auto vkRenderPass = DynamicPointerCast<VulkanRenderPass>(renderPass);
        auto vkFramebuffer = DynamicPointerCast<VulkanFramebuffer>(framebuffer);

        if (!vkRenderPass || !vkFramebuffer)
        {
            throw std::runtime_error("無効なレンダーパスまたはフレームバッファです");
        }

        VariableArray<vk::ClearValue> clearValues;
        const auto &desc = vkRenderPass->GetDesc();

        for (const auto &attachment : desc.colorAttachments)
        {
            VkClearValue clearValue = {};
            if (IsUnsignedIntegerFormat(attachment.format))
            {
                // 整数形式の添付は uint32 の共用体の側で消す（float32 で渡すと値が壊れる）。
                for (uint32_t component = 0; component < 4; ++component)
                {
                    clearValue.color.uint32[component] = attachment.clearColorUint[component];
                }
                clearValues.push_back(*reinterpret_cast<vk::ClearValue *>(&clearValue));
                continue;
            }
            clearValue.color.float32[0] = attachment.clearColor[0];
            clearValue.color.float32[1] = attachment.clearColor[1];
            clearValue.color.float32[2] = attachment.clearColor[2];
            clearValue.color.float32[3] = attachment.clearColor[3];
            clearValues.push_back(*reinterpret_cast<vk::ClearValue *>(&clearValue));
        }

        if (desc.hasDepthStencil)
        {
            VkClearValue clearValue = {};
            clearValue.depthStencil.depth = desc.depthStencilAttachment.clearDepth;
            clearValue.depthStencil.stencil = desc.depthStencilAttachment.clearStencil;
            clearValues.push_back(*reinterpret_cast<vk::ClearValue *>(&clearValue));
        }

        vk::RenderPassBeginInfo renderPassInfo;
        renderPassInfo.renderPass = vkRenderPass->GetVkRenderPass();
        renderPassInfo.framebuffer = vkFramebuffer->GetVkFramebuffer();
        renderPassInfo.renderArea.offset = vk::Offset2D{0, 0};
        renderPassInfo.renderArea.extent = vk::Extent2D{
            vkFramebuffer->GetWidth(),
            vkFramebuffer->GetHeight()};
        renderPassInfo.clearValueCount = static_cast<uint32_t>(clearValues.size());
        renderPassInfo.pClearValues = clearValues.data();

        // レンダーパス終了時のレイアウト追跡用に参照を保持
        m_activeRenderPass = vkRenderPass;
        m_activeFramebuffer = vkFramebuffer;

        m_commandBuffer.beginRenderPass(renderPassInfo, vk::SubpassContents::eInline);
        m_bInRenderPass = true;
    }

    void VulkanCommandList::EndRenderPass()
    {
        if (m_bInRenderPass)
        {
            m_commandBuffer.endRenderPass();
            m_bInRenderPass = false;

            // レンダーパスのfinalLayout情報に基づいてテクスチャの追跡レイアウトを更新
            UpdateAttachmentLayoutsAfterRenderPass();
        }
    }

    void VulkanCommandList::UpdateAttachmentLayoutsAfterRenderPass()
    {
        if (!m_activeRenderPass || !m_activeFramebuffer)
        {
            return;
        }

        const auto &rpDesc = m_activeRenderPass->GetDesc();

        // カラーアタッチメントのレイアウトを更新
        uint32_t colorCount = m_activeFramebuffer->GetColorAttachmentCount();
        for (uint32_t i = 0; i < rpDesc.colorAttachments.size() && i < colorCount; ++i)
        {
            auto colorTarget = m_activeFramebuffer->GetColorAttachment(i);
            if (colorTarget)
            {
                auto vkTexture = DynamicPointerCast<VulkanTexture>(colorTarget);
                if (vkTexture)
                {
                    vk::ImageLayout finalLayout = m_barrierTracker.ResourceStateToImageLayout(
                        rpDesc.colorAttachments[i].finalState);
                    WriteSharedTextureLayout(*vkTexture, finalLayout);
                }
            }
        }

        // デプスアタッチメントのレイアウトを更新
        if (rpDesc.hasDepthStencil && m_activeFramebuffer->HasDepthStencilAttachment())
        {
            auto depthTarget = m_activeFramebuffer->GetDepthStencilAttachment();
            if (depthTarget)
            {
                auto vkTexture = DynamicPointerCast<VulkanTexture>(depthTarget);
                if (vkTexture)
                {
                    vk::ImageLayout finalLayout = m_barrierTracker.ResourceStateToImageLayout(
                        rpDesc.depthStencilAttachment.finalState);
                    WriteSharedTextureLayout(*vkTexture, finalLayout);
                }
            }
        }

        m_activeRenderPass.reset();
        m_activeFramebuffer.reset();
    }

    void VulkanCommandList::SetViewport(const Viewport &viewport)
    {
        vk::Viewport vkViewport;
        vkViewport.x = viewport.x;
        vkViewport.y = viewport.y;
        vkViewport.width = viewport.width;
        vkViewport.height = viewport.height;
        vkViewport.minDepth = viewport.minDepth;
        vkViewport.maxDepth = viewport.maxDepth;

        m_commandBuffer.setViewport(0, 1, &vkViewport);
    }

    void VulkanCommandList::SetScissor(const ScissorRect &scissor)
    {
        vk::Rect2D vkScissor;
        vkScissor.offset = vk::Offset2D{scissor.left, scissor.top};
        vkScissor.extent = vk::Extent2D{
            static_cast<uint32_t>(scissor.right - scissor.left),
            static_cast<uint32_t>(scissor.bottom - scissor.top)};

        m_commandBuffer.setScissor(0, 1, &vkScissor);
    }

    void VulkanCommandList::SetPipeline(PipelinePtr pipeline)
    {
        auto vkPipeline = DynamicPointerCast<VulkanPipeline>(pipeline);
        if (!vkPipeline)
        {
            throw std::runtime_error("無効なパイプラインです");
        }

        vk::PipelineBindPoint bindPoint = vk::PipelineBindPoint::eGraphics;
        if (vkPipeline->IsCompute())
        {
            bindPoint = vk::PipelineBindPoint::eCompute;
        }
        else if (vkPipeline->IsRayTracing())
        {
            bindPoint = vk::PipelineBindPoint::eRayTracingKHR;
        }

        m_commandBuffer.bindPipeline(bindPoint, vkPipeline->GetVkPipeline());
        m_currentPipeline = pipeline;
    }

    void VulkanCommandList::SetVertexBuffer(BufferPtr buffer, uint64_t offset, uint32_t slot)
    {
        auto vkBuffer = DynamicPointerCast<VulkanBuffer>(buffer);
        if (!vkBuffer)
        {
            throw std::runtime_error("無効なバッファです");
        }

        if (slot >= m_currentVertexBuffers.size())
        {
            m_currentVertexBuffers.resize(slot + 1);
            m_currentVertexBufferOffsets.resize(slot + 1);
        }

        m_currentVertexBuffers[slot] = buffer;
        m_currentVertexBufferOffsets[slot] = offset;
        vkBuffer->NoteFrameResourceReference(offset, ~0ull);

        vk::Buffer vkBuf = vkBuffer->GetVkBuffer();
        m_commandBuffer.bindVertexBuffers(slot, 1, &vkBuf, &offset);
    }

    void VulkanCommandList::SetIndexBuffer(BufferPtr buffer, uint64_t offset, IndexType type)
    {
        auto vkBuffer = DynamicPointerCast<VulkanBuffer>(buffer);
        if (!vkBuffer)
        {
            throw std::runtime_error("無効なバッファです");
        }

        m_currentIndexBuffer = buffer;
        m_currentIndexBufferOffset = offset;
        vkBuffer->NoteFrameResourceReference(offset, ~0ull);

        const vk::IndexType vkIndexType = type == IndexType::Uint16 ? vk::IndexType::eUint16 : vk::IndexType::eUint32;
        m_commandBuffer.bindIndexBuffer(vkBuffer->GetVkBuffer(), offset, vkIndexType);
    }

    void VulkanCommandList::SetConstantBuffer(BufferPtr buffer, uint32_t slot, ShaderStage stage)
    {
        ShaderBindingKey key{0, slot, stage};
        BindingResourceInfo info;
        info.type = BindingResourceInfo::Type::Buffer;
        info.resource = StaticPointerCast<void>(buffer);
        info.offset = 0;
        info.range = VK_WHOLE_SIZE;
        m_bindingResources[key] = info;
    }

    void VulkanCommandList::SetTexture(TexturePtr texture, uint32_t slot, ShaderStage stage)
    {
        ShaderBindingKey key{0, slot, stage};
        BindingResourceInfo info;
        info.type = BindingResourceInfo::Type::Texture;
        info.resource = StaticPointerCast<void>(texture);
        m_bindingResources[key] = info;
    }

    void VulkanCommandList::SetSampler(SamplerPtr sampler, uint32_t slot, ShaderStage stage)
    {
        ShaderBindingKey key{0, slot, stage};
        BindingResourceInfo info;
        info.type = BindingResourceInfo::Type::Sampler;
        info.resource = StaticPointerCast<void>(sampler);
        m_bindingResources[key] = info;
    }

    void VulkanCommandList::SetDescriptorSet(DescriptorSetPtr descriptorSet, uint32_t slot)
    {
        auto vkDescSet = DynamicPointerCast<VulkanDescriptorSet>(descriptorSet);
        if (!vkDescSet)
        {
            throw std::runtime_error("無効なディスクリプタセットです");
        }
        if (vkDescSet->IsExpired())
        {
            // フレームごとの pool が回収した後のセットは、ハンドルが別のフレームのセットに使い回されている
            static Thread::Atomic<uint64_t> s_expiredBindRejectCount{0};
            const uint64_t rejectCount = s_expiredBindRejectCount.FetchAdd(1) + 1;
            if (rejectCount <= 8 || (rejectCount & (rejectCount - 1)) == 0)
            {
                NORVES_LOG_ERROR("FrameResource",
                                 "FRAME_RESOURCE_DESCRIPTOR_EXPIRED op=bind slot=%u rejects=%llu",
                                 slot,
                                 static_cast<unsigned long long>(rejectCount));
            }
            return;
        }

        auto vkPipeline = DynamicPointerCast<VulkanPipeline>(m_currentPipeline);
        if (!vkPipeline)
        {
            throw std::runtime_error("パイプラインが設定されていません");
        }

        vk::PipelineBindPoint bindPoint = vk::PipelineBindPoint::eGraphics;
        if (vkPipeline->IsCompute())
        {
            bindPoint = vk::PipelineBindPoint::eCompute;
        }
        else if (vkPipeline->IsRayTracing())
        {
            bindPoint = vk::PipelineBindPoint::eRayTracingKHR;
        }

        vkDescSet->NoteFrameResourceBound();
        vk::DescriptorSet descSet = vkDescSet->GetVkDescriptorSet();
        m_commandBuffer.bindDescriptorSets(
            bindPoint,
            vkPipeline->GetVkPipelineLayout(),
            slot,
            1,
            &descSet,
            0,
            nullptr);
    }

    void VulkanCommandList::DrawIndexed(uint32_t indexCount, uint32_t startIndexLocation, int32_t baseVertexLocation)
    {
        m_commandBuffer.drawIndexed(indexCount, 1, startIndexLocation, baseVertexLocation, 0);
    }

    void VulkanCommandList::Draw(uint32_t vertexCount, uint32_t startVertexLocation)
    {
        m_commandBuffer.draw(vertexCount, 1, startVertexLocation, 0);
    }

    void VulkanCommandList::DrawIndexedInstanced(uint32_t indexCount, uint32_t instanceCount,
                                                 uint32_t startIndexLocation, int32_t baseVertexLocation, uint32_t startInstanceLocation)
    {
        m_commandBuffer.drawIndexed(indexCount, instanceCount, startIndexLocation, baseVertexLocation, startInstanceLocation);
    }

    void VulkanCommandList::DrawInstanced(uint32_t vertexCount, uint32_t instanceCount,
                                          uint32_t startVertexLocation, uint32_t startInstanceLocation)
    {
        m_commandBuffer.draw(vertexCount, instanceCount, startVertexLocation, startInstanceLocation);
    }

    void VulkanCommandList::DrawIndexedIndirect(BufferPtr indirectBuffer, uint64_t offset,
                                                uint32_t drawCount, uint32_t stride)
    {
        auto vkBuffer = DynamicPointerCast<VulkanBuffer>(indirectBuffer);
        if (!vkBuffer)
        {
            throw std::runtime_error("DrawIndexedIndirect: 無効な間接バッファです");
        }

        const auto& capabilities = m_device->GetCapabilities();
        if (drawCount > capabilities.MaxDrawIndirectCount)
        {
            throw std::runtime_error("DrawIndexedIndirect: drawCount が装置の maxDrawIndirectCount を超えています");
        }
        if (drawCount > 1u && !capabilities.bMultiDrawIndirect)
        {
            throw std::runtime_error("DrawIndexedIndirect: drawCount が 1 より大きいのに multiDrawIndirect が有効ではありません");
        }

        vkBuffer->NoteFrameResourceReference(offset, ~0ull);
        m_commandBuffer.drawIndexedIndirect(vkBuffer->GetVkBuffer(), offset, drawCount, stride);
    }

    void VulkanCommandList::DrawIndexedIndirectCount(BufferPtr indirectBuffer, uint64_t indirectOffset,
                                                     BufferPtr countBuffer, uint64_t countOffset,
                                                     uint32_t maxDrawCount, uint32_t stride)
    {
        auto vkIndirect = DynamicPointerCast<VulkanBuffer>(indirectBuffer);
        if (!vkIndirect)
        {
            throw std::runtime_error("DrawIndexedIndirectCount: 無効な間接バッファです");
        }
        auto vkCount = DynamicPointerCast<VulkanBuffer>(countBuffer);
        if (!vkCount)
        {
            throw std::runtime_error("DrawIndexedIndirectCount: 無効なカウントバッファです");
        }

        vkIndirect->NoteFrameResourceReference(indirectOffset, ~0ull);
        vkCount->NoteFrameResourceReference(countOffset, sizeof(uint32_t));
        m_commandBuffer.drawIndexedIndirectCount(
            vkIndirect->GetVkBuffer(), indirectOffset,
            vkCount->GetVkBuffer(), countOffset,
            maxDrawCount, stride);
    }

    void VulkanCommandList::FillBuffer(BufferPtr buffer, uint64_t offset, uint64_t size, uint32_t value)
    {
        auto vkBuffer = DynamicPointerCast<VulkanBuffer>(buffer);
        if (!vkBuffer)
        {
            throw std::runtime_error("FillBuffer: 無効なバッファです");
        }

        vkBuffer->NoteFrameResourceReference(offset, size);
        m_commandBuffer.fillBuffer(vkBuffer->GetVkBuffer(), offset, size, value);
    }

    void VulkanCommandList::Dispatch(uint32_t threadGroupCountX, uint32_t threadGroupCountY, uint32_t threadGroupCountZ)
    {
        m_commandBuffer.dispatch(threadGroupCountX, threadGroupCountY, threadGroupCountZ);
    }

    bool VulkanCommandList::DrawIndirect(BufferPtr indirectBuffer, uint64_t offset,
                                         uint32_t drawCount, uint32_t stride)
    {
        auto vkBuffer = DynamicPointerCast<VulkanBuffer>(indirectBuffer);
        if (!vkBuffer || (vkBuffer->GetUsage() & ResourceUsage::IndirectBuffer) != ResourceUsage::IndirectBuffer ||
            (offset % 4u) != 0u || drawCount > m_device->GetCapabilities().MaxDrawIndirectCount ||
            (drawCount > 1u && (!m_device->GetCapabilities().bMultiDrawIndirect ||
                                (stride % 4u) != 0u || stride < sizeof(DrawIndirectCommand))))
        {
            return false;
        }

        uint64_t referencedSize = 0;
        if (drawCount > 0u)
        {
            const uint64_t bufferSize = vkBuffer->GetSize();
            if (offset > bufferSize || bufferSize - offset < sizeof(DrawIndirectCommand))
            {
                return false;
            }
            const uint64_t lastCommandOffset = static_cast<uint64_t>(drawCount - 1u) * stride;
            if (lastCommandOffset > bufferSize - offset - sizeof(DrawIndirectCommand))
            {
                return false;
            }
            referencedSize = lastCommandOffset + sizeof(DrawIndirectCommand);
        }

        // 0 件では引数を読まないので、空の範囲を監視へ登録しない。
        if (referencedSize > 0u)
        {
            vkBuffer->NoteFrameResourceReference(offset, referencedSize);
        }
        m_commandBuffer.drawIndirect(vkBuffer->GetVkBuffer(), offset, drawCount, stride);
        return true;
    }

    bool VulkanCommandList::DrawIndirectCount(BufferPtr indirectBuffer, uint64_t indirectOffset,
                                              BufferPtr countBuffer, uint64_t countOffset,
                                              uint32_t maxDrawCount, uint32_t stride)
    {
        auto vkIndirect = DynamicPointerCast<VulkanBuffer>(indirectBuffer);
        auto vkCount = DynamicPointerCast<VulkanBuffer>(countBuffer);
        if (!m_device->GetCapabilities().bDrawIndirectCount || !vkIndirect || !vkCount ||
            (vkIndirect->GetUsage() & ResourceUsage::IndirectBuffer) != ResourceUsage::IndirectBuffer ||
            (vkCount->GetUsage() & ResourceUsage::IndirectBuffer) != ResourceUsage::IndirectBuffer ||
            (indirectOffset % 4u) != 0u || (countOffset % 4u) != 0u ||
            (stride % 4u) != 0u || stride < sizeof(DrawIndirectCommand) ||
            countOffset > vkCount->GetSize() || vkCount->GetSize() - countOffset < sizeof(uint32_t))
        {
            return false;
        }

        uint64_t referencedSize = 0;
        if (maxDrawCount > 0u)
        {
            const uint64_t bufferSize = vkIndirect->GetSize();
            if (indirectOffset > bufferSize || bufferSize - indirectOffset < sizeof(DrawIndirectCommand))
            {
                return false;
            }
            const uint64_t lastCommandOffset = static_cast<uint64_t>(maxDrawCount - 1u) * stride;
            if (lastCommandOffset > bufferSize - indirectOffset - sizeof(DrawIndirectCommand))
            {
                return false;
            }
            referencedSize = lastCommandOffset + sizeof(DrawIndirectCommand);
        }

        // 0 件では引数を読まないが、件数バッファの参照は記録する。
        if (referencedSize > 0u)
        {
            vkIndirect->NoteFrameResourceReference(indirectOffset, referencedSize);
        }
        vkCount->NoteFrameResourceReference(countOffset, sizeof(uint32_t));
        m_commandBuffer.drawIndirectCount(vkIndirect->GetVkBuffer(), indirectOffset,
                                          vkCount->GetVkBuffer(), countOffset, maxDrawCount, stride);
        return true;
    }

    bool VulkanCommandList::DispatchIndirect(BufferPtr indirectBuffer, uint64_t offset)
    {
        // VkDispatchIndirectCommand（uint32_t x 3）の大きさ。offset は 4 の倍数で、引数がバッファに収まること。
        // バッファは IndirectBuffer の用途で作られていること（VUID-vkCmdDispatchIndirect-buffer-02709）
        constexpr uint64_t DispatchIndirectCommandBytes = sizeof(DispatchIndirectCommand);
        auto vkBuffer = DynamicPointerCast<VulkanBuffer>(indirectBuffer);
        if (!vkBuffer || (vkBuffer->GetUsage() & ResourceUsage::IndirectBuffer) != ResourceUsage::IndirectBuffer ||
            (offset % 4u) != 0u || offset > vkBuffer->GetSize() ||
            vkBuffer->GetSize() - offset < DispatchIndirectCommandBytes)
        {
            return false;
        }

        vkBuffer->NoteFrameResourceReference(offset, DispatchIndirectCommandBytes);
        m_commandBuffer.dispatchIndirect(vkBuffer->GetVkBuffer(), offset);
        return true;
    }

    bool VulkanCommandList::BuildAccelerationStructure(const AccelerationStructureBuildDesc& desc)
    {
        // 記述の種類で TLAS と BLAS の記録へ振り分ける
        if (desc.type == AccelerationStructureType::BottomLevel)
        {
            return RecordBottomLevelAccelerationStructureBuild(desc, AccelerationStructureBuildMode::Build);
        }
        return RecordTopLevelAccelerationStructureBuild(desc, AccelerationStructureBuildMode::Build);
    }

    bool VulkanCommandList::UpdateAccelerationStructure(const AccelerationStructureBuildDesc& desc)
    {
        if (desc.type == AccelerationStructureType::BottomLevel)
        {
            return RecordBottomLevelAccelerationStructureBuild(desc, AccelerationStructureBuildMode::Update);
        }
        return RecordTopLevelAccelerationStructureBuild(desc, AccelerationStructureBuildMode::Update);
    }

    bool VulkanCommandList::TraceRays(uint32_t width, uint32_t height, uint32_t depth)
    {
        if (!m_bIsRecording || m_bInRenderPass || width == 0 || height == 0 || depth == 0)
        {
            return false;
        }

        auto rayTracingPipeline = DynamicPointerCast<VulkanRayTracingPipeline>(m_currentPipeline);
        if (!rayTracingPipeline)
        {
            return false;
        }

        const uint64_t maxInvocationCount = rayTracingPipeline->GetMaxRayDispatchInvocationCount();
        if (maxInvocationCount == 0 || width > rayTracingPipeline->GetMaxRayDispatchDimension(0) ||
            height > rayTracingPipeline->GetMaxRayDispatchDimension(1) ||
            depth > rayTracingPipeline->GetMaxRayDispatchDimension(2) || width > maxInvocationCount ||
            height > maxInvocationCount || depth > maxInvocationCount)
        {
            return false;
        }

        const uint64_t widthHeight = static_cast<uint64_t>(width) * height;
        if (widthHeight > maxInvocationCount || depth > maxInvocationCount / widthHeight)
        {
            return false;
        }

        const vk::StridedDeviceAddressRegionKHR& rayGenerationRegion =
            rayTracingPipeline->GetRayGenerationRegion();
        if (rayGenerationRegion.deviceAddress == 0 || rayGenerationRegion.size == 0 ||
            rayGenerationRegion.stride == 0)
        {
            return false;
        }

        m_commandBuffer.traceRaysKHR(
            rayGenerationRegion,
            rayTracingPipeline->GetMissRegion(),
            rayTracingPipeline->GetHitRegion(),
            rayTracingPipeline->GetCallableRegion(),
            width,
            height,
            depth);
        return true;
    }

    bool VulkanCommandList::RecordTopLevelAccelerationStructureBuild(
        const AccelerationStructureBuildDesc& desc,
        AccelerationStructureBuildMode mode)
    {
        if (desc.type != AccelerationStructureType::TopLevel || desc.mode != mode ||
            !IsValidAccelerationStructureBuildDesc(desc, mode))
        {
            return false;
        }

        auto destination = DynamicPointerCast<VulkanAccelerationStructure>(desc.destination);
        if (!m_device || !destination || destination->m_device.get() != m_device.get() ||
            destination->GetDesc().type != AccelerationStructureType::TopLevel)
        {
            return false;
        }

        TSharedPtr<VulkanAccelerationStructure> source;
        bool rebuildDestination = mode == AccelerationStructureBuildMode::Build;
        if (mode == AccelerationStructureBuildMode::Update)
        {
            source = DynamicPointerCast<VulkanAccelerationStructure>(desc.source);
            if (!source || source->m_device.get() != m_device.get() ||
                source->GetDesc().type != AccelerationStructureType::TopLevel ||
                GetAccelerationStructureBuildFlags(source->GetDesc()) !=
                    GetAccelerationStructureBuildFlags(destination->GetDesc()))
            {
                return false;
            }

            const uint32_t sourceInstanceCount = GetLatestBuiltInstanceCount(*source);
            if (sourceInstanceCount == 0)
            {
                // Build履歴がないsourceはUpdate条件を確認できないため、フルBuildで置き換える
                rebuildDestination = true;
                source.reset();
            }
            else if (desc.instances.size() != sourceInstanceCount)
            {
                return false;
            }
        }

        if (!m_bIsRecording || m_bInRenderPass)
        {
            return false;
        }

        try
        {
            VariableArray<vk::AccelerationStructureInstanceKHR> instances;
            for (const AccelerationStructureInstanceDesc& instanceDesc : desc.instances)
            {
                auto bottomLevel = DynamicPointerCast<VulkanAccelerationStructure>(instanceDesc.bottomLevel);
                if (!bottomLevel || bottomLevel->m_device.get() != m_device.get() ||
                    bottomLevel->GetDesc().type != AccelerationStructureType::BottomLevel)
                {
                    return false;
                }

                vk::AccelerationStructureInstanceKHR instance{};
                for (uint32_t row = 0; row < 3; ++row)
                {
                    for (uint32_t column = 0; column < 4; ++column)
                    {
                        instance.transform.matrix[row][column] = instanceDesc.transform[row * 4u + column];
                    }
                }
                instance.instanceCustomIndex = instanceDesc.customIndex;
                instance.mask = instanceDesc.mask;
                instance.instanceShaderBindingTableRecordOffset = instanceDesc.shaderBindingTableRecordOffset;
                if (instanceDesc.disableTriangleFacingCull)
                {
                    instance.flags = static_cast<VkGeometryInstanceFlagsKHR>(
                        vk::GeometryInstanceFlagBitsKHR::eTriangleFacingCullDisable);
                }
                instance.accelerationStructureReference = bottomLevel->GetDeviceAddress();
                instances.push_back(instance);
            }

            // インスタンスの表は枠の輪から切り出す（記録のたびにバッファを作らない）
            const uint64_t instanceBytes =
                static_cast<uint64_t>(instances.size()) * sizeof(vk::AccelerationStructureInstanceKHR);
            AccelerationStructureBufferSlice instanceSlice;
            if (!AllocateAccelerationStructureInstances(instances.data(), instanceBytes, instanceSlice))
            {
                return false;
            }

            vk::AccelerationStructureGeometryInstancesDataKHR instanceData{};
            instanceData.arrayOfPointers = VK_FALSE;
            instanceData.data.deviceAddress = instanceSlice.deviceAddress;
            vk::AccelerationStructureGeometryKHR geometry{};
            geometry.geometryType = vk::GeometryTypeKHR::eInstances;
            geometry.geometry.instances = instanceData;

            vk::AccelerationStructureBuildGeometryInfoKHR sizeInfo{};
            sizeInfo.type = vk::AccelerationStructureTypeKHR::eTopLevel;
            sizeInfo.flags = GetAccelerationStructureBuildFlags(destination->GetDesc());
            sizeInfo.mode = vk::BuildAccelerationStructureModeKHR::eBuild;
            sizeInfo.geometryCount = 1;
            sizeInfo.pGeometries = &geometry;
            const uint32_t instanceCount = static_cast<uint32_t>(instances.size());
            vk::AccelerationStructureBuildSizesInfoKHR buildSizes{};
            m_device->GetVkDevice().getAccelerationStructureBuildSizesKHR(
                vk::AccelerationStructureBuildTypeKHR::eDevice,
                &sizeInfo,
                &instanceCount,
                &buildSizes);

            const uint64_t requiredScratchSize = rebuildDestination
                ? buildSizes.buildScratchSize
                : buildSizes.updateScratchSize;
            if (requiredScratchSize == 0)
            {
                return false;
            }

            // 一時作業領域も枠の輪から整列して切り出す
            AccelerationStructureBufferSlice scratchSlice;
            if (!AllocateAccelerationStructureScratch(requiredScratchSize, scratchSlice))
            {
                return false;
            }

            vk::AccelerationStructureBuildGeometryInfoKHR buildInfo = sizeInfo;
            buildInfo.mode = rebuildDestination
                ? vk::BuildAccelerationStructureModeKHR::eBuild
                : vk::BuildAccelerationStructureModeKHR::eUpdate;
            buildInfo.srcAccelerationStructure = !rebuildDestination && source
                ? source->GetVkAccelerationStructure()
                : vk::AccelerationStructureKHR{};
            buildInfo.dstAccelerationStructure = destination->GetVkAccelerationStructure();
            buildInfo.scratchData.deviceAddress = scratchSlice.deviceAddress;
            vk::AccelerationStructureBuildRangeInfoKHR buildRange{};
            buildRange.primitiveCount = instanceCount;
            const vk::AccelerationStructureBuildRangeInfoKHR* buildRangeInfo = &buildRange;

            AddAccelerationStructureBuildBarrier(m_commandBuffer);
            vk::BufferMemoryBarrier instanceInputBarrier{};
            instanceInputBarrier.srcAccessMask = vk::AccessFlagBits::eHostWrite;
            instanceInputBarrier.dstAccessMask = vk::AccessFlagBits::eAccelerationStructureReadKHR;
            instanceInputBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            instanceInputBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            instanceInputBarrier.buffer = instanceSlice.buffer->GetVkBuffer();
            instanceInputBarrier.offset = instanceSlice.offset;
            instanceInputBarrier.size = instanceSlice.size;
            m_commandBuffer.pipelineBarrier(
                vk::PipelineStageFlagBits::eHost,
                vk::PipelineStageFlagBits::eAccelerationStructureBuildKHR,
                {},
                0,
                nullptr,
                1,
                &instanceInputBarrier,
                0,
                nullptr);

            AddTemporaryResource(destination);
            if (source)
            {
                AddTemporaryResource(source);
            }
            for (const AccelerationStructureInstanceDesc& instanceDesc : desc.instances)
            {
                AddTemporaryResource(instanceDesc.bottomLevel);
            }
            // インスタンスの表と一時作業領域は枠の輪にあり、枠の Reset まで残る
            m_frameResourceLeases[m_currentFrameIndex].pendingAccelerationStructureBuilds.push_back(
                {destination, instanceCount});

            m_commandBuffer.buildAccelerationStructuresKHR(1, &buildInfo, &buildRangeInfo);
            AddAccelerationStructureWriteBarrier(m_commandBuffer);
            return true;
        }
        catch (const std::exception& error)
        {
            NORVES_LOG_ERROR("VulkanCommandList", "TLASのBuild/Update記録に失敗しました: %s", error.what());
            return false;
        }
    }

    bool VulkanCommandList::RecordBottomLevelAccelerationStructureBuild(
        const AccelerationStructureBuildDesc& desc,
        AccelerationStructureBuildMode mode)
    {
        if (desc.type != AccelerationStructureType::BottomLevel || desc.mode != mode ||
            !IsValidAccelerationStructureBuildDesc(desc, mode))
        {
            return false;
        }

        auto destination = DynamicPointerCast<VulkanAccelerationStructure>(desc.destination);
        if (!m_device || !destination || destination->m_device.get() != m_device.get() ||
            destination->GetDesc().type != AccelerationStructureType::BottomLevel)
        {
            return false;
        }

        TSharedPtr<VulkanAccelerationStructure> source;
        bool rebuildDestination = mode == AccelerationStructureBuildMode::Build;
        if (mode == AccelerationStructureBuildMode::Update)
        {
            source = DynamicPointerCast<VulkanAccelerationStructure>(desc.source);
            if (!source || source->m_device.get() != m_device.get() ||
                source->GetDesc().type != AccelerationStructureType::BottomLevel ||
                GetAccelerationStructureBuildFlags(source->GetDesc()) !=
                    GetAccelerationStructureBuildFlags(destination->GetDesc()))
            {
                return false;
            }

            if (GetLatestBuiltGeometryShapes(*source).empty())
            {
                // 構築の履歴が無い source は Update の条件を確かめられないので、destination の Build に置き換える
                rebuildDestination = true;
                source.reset();
            }
        }

        if (!m_bIsRecording || m_bInRenderPass)
        {
            return false;
        }

        try
        {
            VariableArray<vk::AccelerationStructureGeometryKHR> geometries;
            VariableArray<vk::AccelerationStructureBuildRangeInfoKHR> buildRanges;
            VariableArray<VulkanAccelerationStructure::BuiltGeometryShape> geometryShapes;
            VariableArray<TSharedPtr<VulkanBuffer>> inputBuffers;
            if (!destination->MakeBottomLevelGeometries(desc, geometries, buildRanges, geometryShapes, &inputBuffers))
            {
                return false;
            }

            // Vulkan の Update は、source を最後に構築したときと幾何の形
            // （種類・頂点の形式・インデックスの型・最大頂点・三角形の数）が同じときだけ使う。
            // 形が違えば destination の Build に置き換える。
            if (source && GetLatestBuiltGeometryShapes(*source) != geometryShapes)
            {
                rebuildDestination = true;
                source.reset();
            }

            VariableArray<uint32_t> primitiveCounts;
            primitiveCounts.reserve(buildRanges.size());
            for (const vk::AccelerationStructureBuildRangeInfoKHR& buildRange : buildRanges)
            {
                primitiveCounts.push_back(buildRange.primitiveCount);
            }

            vk::AccelerationStructureBuildGeometryInfoKHR sizeInfo{};
            sizeInfo.type = vk::AccelerationStructureTypeKHR::eBottomLevel;
            sizeInfo.flags = GetAccelerationStructureBuildFlags(destination->GetDesc());
            sizeInfo.mode = vk::BuildAccelerationStructureModeKHR::eBuild;
            sizeInfo.geometryCount = static_cast<uint32_t>(geometries.size());
            sizeInfo.pGeometries = geometries.data();
            vk::AccelerationStructureBuildSizesInfoKHR buildSizes{};
            m_device->GetVkDevice().getAccelerationStructureBuildSizesKHR(
                vk::AccelerationStructureBuildTypeKHR::eDevice,
                &sizeInfo,
                primitiveCounts.data(),
                &buildSizes);
            // 作ったときの容量に収まらない幾何は記録しない
            if (buildSizes.accelerationStructureSize == 0 ||
                buildSizes.accelerationStructureSize > destination->GetSize())
            {
                return false;
            }

            const uint64_t requiredScratchSize = rebuildDestination
                ? buildSizes.buildScratchSize
                : buildSizes.updateScratchSize;
            if (requiredScratchSize == 0)
            {
                return false;
            }

            // 一時作業領域は枠の輪から整列して切り出す
            AccelerationStructureBufferSlice scratchSlice;
            if (!AllocateAccelerationStructureScratch(requiredScratchSize, scratchSlice))
            {
                return false;
            }

            vk::AccelerationStructureBuildGeometryInfoKHR buildInfo = sizeInfo;
            buildInfo.mode = rebuildDestination
                ? vk::BuildAccelerationStructureModeKHR::eBuild
                : vk::BuildAccelerationStructureModeKHR::eUpdate;
            buildInfo.srcAccelerationStructure = !rebuildDestination && source
                ? source->GetVkAccelerationStructure()
                : vk::AccelerationStructureKHR{};
            buildInfo.dstAccelerationStructure = destination->GetVkAccelerationStructure();
            buildInfo.scratchData.deviceAddress = scratchSlice.deviceAddress;
            const vk::AccelerationStructureBuildRangeInfoKHR* buildRangeInfo = buildRanges.data();

            AddAccelerationStructureBuildBarrier(m_commandBuffer);
            // 構築は入力の頂点・インデックスを SHADER_READ で読む。転送・計算・ホストの書き込みの後に読ませる
            vk::MemoryBarrier inputBarrier{};
            inputBarrier.srcAccessMask = vk::AccessFlagBits::eTransferWrite | vk::AccessFlagBits::eShaderWrite |
                                         vk::AccessFlagBits::eHostWrite;
            inputBarrier.dstAccessMask = vk::AccessFlagBits::eShaderRead |
                                         vk::AccessFlagBits::eAccelerationStructureReadKHR;
            m_commandBuffer.pipelineBarrier(
                vk::PipelineStageFlagBits::eAllCommands | vk::PipelineStageFlagBits::eHost,
                vk::PipelineStageFlagBits::eAccelerationStructureBuildKHR,
                {},
                1,
                &inputBarrier,
                0,
                nullptr,
                0,
                nullptr);

            // 構築の先・元と入力のバッファは枠の完了まで保つ。一時作業領域は枠の輪にあり、枠の Reset まで残る
            AddTemporaryResource(destination);
            if (source)
            {
                AddTemporaryResource(source);
            }
            for (const TSharedPtr<VulkanBuffer>& inputBuffer : inputBuffers)
            {
                AddTemporaryResource(inputBuffer);
            }
            PendingAccelerationStructureBuild pending;
            pending.destination = destination;
            pending.geometryShapes = std::move(geometryShapes);
            m_frameResourceLeases[m_currentFrameIndex].pendingAccelerationStructureBuilds.push_back(std::move(pending));

            m_commandBuffer.buildAccelerationStructuresKHR(1, &buildInfo, &buildRangeInfo);
            AddAccelerationStructureWriteBarrier(m_commandBuffer);
            return true;
        }
        catch (const std::exception& error)
        {
            NORVES_LOG_ERROR("VulkanCommandList", "BLASのBuild/Update記録に失敗しました: %s", error.what());
            return false;
        }
    }

    uint32_t VulkanCommandList::GetLatestBuiltInstanceCount(
        const VulkanAccelerationStructure& resource) const
    {
        const FrameResourceLease& lease = m_frameResourceLeases[m_currentFrameIndex];
        for (size_t index = lease.pendingAccelerationStructureBuilds.size(); index > 0; --index)
        {
            const PendingAccelerationStructureBuild& pending =
                lease.pendingAccelerationStructureBuilds[index - 1u];
            if (pending.destination.get() == &resource)
            {
                return pending.instanceCount;
            }
        }
        return resource.m_lastBuiltInstanceCount;
    }

    const VariableArray<VulkanAccelerationStructure::BuiltGeometryShape>& VulkanCommandList::GetLatestBuiltGeometryShapes(
        const VulkanAccelerationStructure& resource) const
    {
        // 今の枠の未確定の記録を新しい順に見て、無ければ資源の確定した形を返す（TLAS のインスタンスの数と同じ探し方）
        const FrameResourceLease& lease = m_frameResourceLeases[m_currentFrameIndex];
        for (size_t index = lease.pendingAccelerationStructureBuilds.size(); index > 0; --index)
        {
            const PendingAccelerationStructureBuild& pending =
                lease.pendingAccelerationStructureBuilds[index - 1u];
            if (pending.destination.get() == &resource)
            {
                return pending.geometryShapes;
            }
        }
        return resource.m_lastBuiltGeometryShapes;
    }

    void VulkanCommandList::CommitPendingAccelerationStructureBuilds(uint32_t frameSlotIndex)
    {
        if (frameSlotIndex >= MAX_COMMAND_BUFFERS)
        {
            return;
        }

        FrameResourceLease& lease = m_frameResourceLeases[frameSlotIndex];
        for (const PendingAccelerationStructureBuild& pending : lease.pendingAccelerationStructureBuilds)
        {
            if (!pending.destination)
            {
                continue;
            }
            // 枠の完了で、記録した構築の結果を資源の確定値にする（BLAS は幾何の形、TLAS はインスタンスの数）
            if (pending.destination->GetDesc().type == AccelerationStructureType::BottomLevel)
            {
                pending.destination->m_lastBuiltGeometryShapes = pending.geometryShapes;
            }
            else
            {
                pending.destination->m_lastBuiltInstanceCount = pending.instanceCount;
            }
        }
        lease.pendingAccelerationStructureBuilds.clear();
    }

    uint64_t VulkanCommandList::GetAccelerationStructureScratchAlignment()
    {
        if (m_accelerationStructureScratchAlignment == 0 && m_device)
        {
            vk::PhysicalDeviceAccelerationStructurePropertiesKHR accelerationStructureProperties{};
            vk::PhysicalDeviceProperties2 physicalDeviceProperties{};
            physicalDeviceProperties.pNext = &accelerationStructureProperties;
            m_device->GetVkPhysicalDevice().getProperties2(&physicalDeviceProperties);
            m_accelerationStructureScratchAlignment = std::max<uint64_t>(
                accelerationStructureProperties.minAccelerationStructureScratchOffsetAlignment,
                1u);
        }
        return m_accelerationStructureScratchAlignment == 0 ? 1u : m_accelerationStructureScratchAlignment;
    }

    bool VulkanCommandList::AllocateAccelerationStructureScratch(uint64_t size,
                                                                 AccelerationStructureBufferSlice& outSlice)
    {
        // 一時作業領域は GPU だけが読み書きする。最小 1 MiB から倍々に育てる
        constexpr uint64_t MinimumScratchCapacity = 1ull << 20;
        return AllocateFromAccelerationStructureRing(
            m_frameResourceLeases[m_currentFrameIndex].accelerationStructureScratchRing,
            size,
            GetAccelerationStructureScratchAlignment(),
            MinimumScratchCapacity,
            false,
            "VulkanCommandList.AccelerationStructure.ScratchRing",
            outSlice);
    }

    bool VulkanCommandList::AllocateAccelerationStructureInstances(const void* data,
                                                                   uint64_t size,
                                                                   AccelerationStructureBufferSlice& outSlice)
    {
        // インスタンスの表は CPU から書き、構築が読む。Vulkan はインスタンスの配列のアドレスに 16 バイト整列を求める
        constexpr uint64_t InstanceArrayAlignment = 16u;
        constexpr uint64_t MinimumInstanceCapacity = 64ull << 10;
        if (!data)
        {
            return false;
        }
        if (!AllocateFromAccelerationStructureRing(
                m_frameResourceLeases[m_currentFrameIndex].accelerationStructureInstanceRing,
                size,
                InstanceArrayAlignment,
                MinimumInstanceCapacity,
                true,
                "VulkanCommandList.AccelerationStructure.InstanceRing",
                outSlice))
        {
            return false;
        }
        outSlice.buffer->Update(data, size, outSlice.offset);
        return true;
    }

    bool VulkanCommandList::AllocateFromAccelerationStructureRing(AccelerationStructureBufferRing& ring,
                                                                  uint64_t size,
                                                                  uint64_t alignment,
                                                                  uint64_t minimumCapacity,
                                                                  bool bCPUAccessible,
                                                                  const char* debugName,
                                                                  AccelerationStructureBufferSlice& outSlice)
    {
        constexpr uint64_t MaxValue = std::numeric_limits<uint64_t>::max();
        outSlice = AccelerationStructureBufferSlice{};
        if (!m_device || size == 0 || alignment == 0 || size > MaxValue - (alignment - 1u))
        {
            return false;
        }

        // 「バッファの先頭のアドレス + offset」が alignment の倍数になる最小の offset（used 以上）を求める。
        // 収まらなければ false（あふれも収まらない扱い）
        auto findAlignedOffset = [alignment, size](const VulkanBuffer& buffer, uint64_t used, uint64_t& outOffset)
        {
            const uint64_t baseAddress = buffer.GetDeviceAddress();
            const uint64_t capacity = buffer.GetSize();
            if (baseAddress == 0 || used > capacity || baseAddress > MaxValue - used)
            {
                return false;
            }
            const uint64_t address = baseAddress + used;
            const uint64_t remainder = address % alignment;
            const uint64_t padding = remainder == 0 ? 0 : alignment - remainder;
            if (padding > capacity - used || size > capacity - used - padding)
            {
                return false;
            }
            outOffset = used + padding;
            return true;
        };

        uint64_t offset = 0;
        if (!ring.buffer || !findAlignedOffset(*ring.buffer, ring.usedBytes, offset))
        {
            // 足りないので倍の容量で作り直す。古いバッファは今の枠の記録が使っているかもしれないので、枠の完了まで保つ
            const uint64_t currentCapacity = ring.buffer ? ring.buffer->GetSize() : 0u;
            uint64_t capacity = std::max<uint64_t>(minimumCapacity, size + (alignment - 1u));
            if (currentCapacity <= MaxValue / 2u)
            {
                capacity = std::max<uint64_t>(capacity, currentCapacity * 2u);
            }

            BufferDesc ringDesc;
            ringDesc.Size = capacity;
            ringDesc.Usage = ResourceUsage::StorageBuffer | ResourceUsage::BufferDeviceAddress;
            ringDesc.CPUAccessible = bCPUAccessible;
            ringDesc.DebugName = debugName;
            TSharedPtr<VulkanBuffer> newBuffer;
            {
                // 飛行中の枠ごとに引く輪の資源なので、守られた資源として見張りに登録する
                RHI::FrameResourceProtectedCreationScope protectedCreation;
                newBuffer = bCPUAccessible
                    ? MakeShared<VulkanBuffer>(
                          m_device,
                          ringDesc,
                          vk::BufferUsageFlagBits::eAccelerationStructureBuildInputReadOnlyKHR)
                    : MakeShared<VulkanBuffer>(m_device, ringDesc);
            }
            if (!newBuffer || !findAlignedOffset(*newBuffer, 0u, offset))
            {
                return false;
            }
            if (ring.buffer)
            {
                AddTemporaryResource(ring.buffer);
            }
            ring.buffer = std::move(newBuffer);
            ring.usedBytes = 0;
        }

        ring.usedBytes = offset + size;
        outSlice.buffer = ring.buffer.get();
        outSlice.offset = offset;
        outSlice.size = size;
        outSlice.deviceAddress = ring.buffer->GetDeviceAddress() + offset;
        return true;
    }

    void VulkanCommandList::RecycleAccelerationStructureRing(AccelerationStructureBufferRing& ring)
    {
        // Reset はその枠の GPU の完了の後に呼ばれるので、先頭から使い直してよい。
        // 240 回続けて使わなかった輪（RT を切った・大きな構築が終わった後）はバッファを手放す
        constexpr uint32_t IdleResetsBeforeRelease = 240u;
        if (ring.usedBytes == 0)
        {
            ++ring.idleResets;
        }
        else
        {
            ring.idleResets = 0;
        }
        if (ring.idleResets >= IdleResetsBeforeRelease)
        {
            ring.buffer.reset();
            ring.idleResets = 0;
        }
        ring.usedBytes = 0;
    }

    void VulkanCommandList::CopyBuffer(BufferPtr src, BufferPtr dst, uint64_t size,
                                       uint64_t srcOffset, uint64_t dstOffset)
    {
        auto vkSrc = DynamicPointerCast<VulkanBuffer>(src);
        auto vkDst = DynamicPointerCast<VulkanBuffer>(dst);

        if (!vkSrc || !vkDst)
        {
            throw std::runtime_error("無効なバッファです");
        }

        uint64_t copySize = size == 0 ? vkSrc->GetSize() : size;

        vk::BufferCopy region;
        region.srcOffset = srcOffset;
        region.dstOffset = dstOffset;
        region.size = copySize;

        vkSrc->NoteFrameResourceReference(srcOffset, copySize);
        vkDst->NoteFrameResourceReference(dstOffset, copySize);
        m_commandBuffer.copyBuffer(vkSrc->GetVkBuffer(), vkDst->GetVkBuffer(), 1, &region);
    }

    void VulkanCommandList::CopyBufferToTexture(BufferPtr src, TexturePtr dst,
                                                uint32_t width, uint32_t height, uint64_t bufferOffset,
                                                uint32_t mipLevel, uint32_t arrayIndex)
    {
        auto vkSrc = DynamicPointerCast<VulkanBuffer>(src);
        auto vkDst = DynamicPointerCast<VulkanTexture>(dst);

        if (!vkSrc || !vkDst)
        {
            throw std::runtime_error("無効なバッファまたはテクスチャです");
        }
        vkSrc->NoteFrameResourceReference(bufferOffset, ~0ull);

        vk::BufferImageCopy region;
        region.bufferOffset = bufferOffset;
        region.bufferRowLength = 0;
        region.bufferImageHeight = 0;
        region.imageSubresource.aspectMask = vk::ImageAspectFlagBits::eColor;
        region.imageSubresource.mipLevel = mipLevel;
        region.imageSubresource.baseArrayLayer = arrayIndex;
        region.imageSubresource.layerCount = 1;
        region.imageOffset = vk::Offset3D{0, 0, 0};
        region.imageExtent = vk::Extent3D{width, height, 1};

        m_commandBuffer.copyBufferToImage(
            vkSrc->GetVkBuffer(),
            vkDst->GetVkImage(),
            vk::ImageLayout::eTransferDstOptimal,
            1,
            &region);
    }

    void VulkanCommandList::CopyTextureToBuffer(TexturePtr src, BufferPtr dst,
                                                uint32_t width, uint32_t height, uint64_t bufferOffset,
                                                uint32_t mipLevel, uint32_t arrayIndex)
    {
        auto vkSrc = DynamicPointerCast<VulkanTexture>(src);
        auto vkDst = DynamicPointerCast<VulkanBuffer>(dst);

        if (!vkSrc || !vkDst)
        {
            throw std::runtime_error("無効なテクスチャまたはバッファです");
        }

        vk::BufferImageCopy region;
        region.bufferOffset = bufferOffset;
        region.bufferRowLength = 0;
        region.bufferImageHeight = 0;
        region.imageSubresource.aspectMask = vk::ImageAspectFlagBits::eColor;
        region.imageSubresource.mipLevel = mipLevel;
        region.imageSubresource.baseArrayLayer = arrayIndex;
        region.imageSubresource.layerCount = 1;
        region.imageOffset = vk::Offset3D{0, 0, 0};
        region.imageExtent = vk::Extent3D{width, height, 1};

        m_commandBuffer.copyImageToBuffer(
            vkSrc->GetVkImage(),
            vk::ImageLayout::eTransferSrcOptimal,
            vkDst->GetVkBuffer(),
            1,
            &region);
    }

    namespace
    {
        // 矩形コピーの領域を Vulkan の記述へ変換する。バッファ側は行を詰めて並べる。
        vk::BufferImageCopy MakeBufferImageCopyRegion(const TextureRegionCopy& region)
        {
            vk::BufferImageCopy copy;
            copy.bufferOffset = region.BufferOffset;
            copy.bufferRowLength = 0;
            copy.bufferImageHeight = 0;
            copy.imageSubresource.aspectMask = vk::ImageAspectFlagBits::eColor;
            copy.imageSubresource.mipLevel = region.MipLevel;
            copy.imageSubresource.baseArrayLayer = region.ArrayIndex;
            copy.imageSubresource.layerCount = 1;
            copy.imageOffset = vk::Offset3D{static_cast<int32_t>(region.OffsetX), static_cast<int32_t>(region.OffsetY), 0};
            copy.imageExtent = vk::Extent3D{region.Width, region.Height, 1};
            return copy;
        }
    } // namespace

    bool VulkanCommandList::CopyBufferToTextureRegion(BufferPtr src, TexturePtr dst, const TextureRegionCopy& region)
    {
        auto vkSrc = DynamicPointerCast<VulkanBuffer>(src);
        auto vkDst = DynamicPointerCast<VulkanTexture>(dst);
        if (!vkSrc || !vkDst || region.Width == 0 || region.Height == 0)
        {
            return false;
        }

        const vk::BufferImageCopy copy = MakeBufferImageCopyRegion(region);
        vkSrc->NoteFrameResourceReference(copy.bufferOffset, ~0ull);
        m_commandBuffer.copyBufferToImage(
            vkSrc->GetVkBuffer(),
            vkDst->GetVkImage(),
            vk::ImageLayout::eTransferDstOptimal,
            1,
            &copy);
        return true;
    }

    bool VulkanCommandList::CopyTextureRegionToBuffer(TexturePtr src, BufferPtr dst, const TextureRegionCopy& region)
    {
        auto vkSrc = DynamicPointerCast<VulkanTexture>(src);
        auto vkDst = DynamicPointerCast<VulkanBuffer>(dst);
        if (!vkSrc || !vkDst || region.Width == 0 || region.Height == 0)
        {
            return false;
        }

        const vk::BufferImageCopy copy = MakeBufferImageCopyRegion(region);
        m_commandBuffer.copyImageToBuffer(
            vkSrc->GetVkImage(),
            vk::ImageLayout::eTransferSrcOptimal,
            vkDst->GetVkBuffer(),
            1,
            &copy);
        return true;
    }

    void VulkanCommandList::CopyTexture(TexturePtr src, TexturePtr dst,
                                        uint32_t width, uint32_t height,
                                        uint32_t srcMipLevel, uint32_t srcArrayIndex,
                                        uint32_t dstMipLevel, uint32_t dstArrayIndex)
    {
        auto vkSrc = DynamicPointerCast<VulkanTexture>(src);
        auto vkDst = DynamicPointerCast<VulkanTexture>(dst);

        if (!vkSrc || !vkDst)
        {
            throw std::runtime_error("無効なテクスチャです");
        }

        vk::ImageCopy region;
        region.srcSubresource.aspectMask = vk::ImageAspectFlagBits::eColor;
        region.srcSubresource.mipLevel = srcMipLevel;
        region.srcSubresource.baseArrayLayer = srcArrayIndex;
        region.srcSubresource.layerCount = 1;
        region.srcOffset = vk::Offset3D{0, 0, 0};
        region.dstSubresource.aspectMask = vk::ImageAspectFlagBits::eColor;
        region.dstSubresource.mipLevel = dstMipLevel;
        region.dstSubresource.baseArrayLayer = dstArrayIndex;
        region.dstSubresource.layerCount = 1;
        region.dstOffset = vk::Offset3D{0, 0, 0};
        region.extent = vk::Extent3D{width, height, 1};

        m_commandBuffer.copyImage(
            vkSrc->GetVkImage(),
            vk::ImageLayout::eTransferSrcOptimal,
            vkDst->GetVkImage(),
            vk::ImageLayout::eTransferDstOptimal,
            1,
            &region);
    }

    void VulkanCommandList::GenerateMipmaps(TexturePtr texture)
    {
        auto vkTexture = DynamicPointerCast<VulkanTexture>(texture);
        if (!vkTexture)
        {
            throw std::runtime_error("無効なテクスチャです");
        }

        uint32_t mipLevels = texture->GetMipLevels();
        if (mipLevels <= 1)
        {
            return;
        }

        vk::Format vkFormat = m_device->ToVkFormat(texture->GetFormat());
        vk::FormatProperties formatProperties = m_device->GetVkPhysicalDevice().getFormatProperties(vkFormat);
        if ((formatProperties.optimalTilingFeatures & vk::FormatFeatureFlagBits::eSampledImageFilterLinear) !=
            vk::FormatFeatureFlagBits::eSampledImageFilterLinear)
        {
            throw std::runtime_error("このテクスチャフォーマットは線形ブリットによるミップ生成をサポートしていません");
        }

        uint32_t layerCount = texture->GetArraySize() * (texture->IsCubemap() ? 6u : 1u);
        int32_t mipWidth = static_cast<int32_t>(texture->GetWidth());
        int32_t mipHeight = static_cast<int32_t>(texture->GetHeight());

        vk::Image image = vkTexture->GetVkImage();

        for (uint32_t mipLevel = 1; mipLevel < mipLevels; ++mipLevel)
        {
            vk::ImageMemoryBarrier dstBarrier;
            dstBarrier.srcAccessMask = {};
            dstBarrier.dstAccessMask = vk::AccessFlagBits::eTransferWrite;
            dstBarrier.oldLayout = vk::ImageLayout::eUndefined;
            dstBarrier.newLayout = vk::ImageLayout::eTransferDstOptimal;
            dstBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            dstBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            dstBarrier.image = image;
            dstBarrier.subresourceRange.aspectMask = vk::ImageAspectFlagBits::eColor;
            dstBarrier.subresourceRange.baseMipLevel = mipLevel;
            dstBarrier.subresourceRange.levelCount = 1;
            dstBarrier.subresourceRange.baseArrayLayer = 0;
            dstBarrier.subresourceRange.layerCount = layerCount;

            m_commandBuffer.pipelineBarrier(
                vk::PipelineStageFlagBits::eTopOfPipe,
                vk::PipelineStageFlagBits::eTransfer,
                {},
                0, nullptr,
                0, nullptr,
                1, &dstBarrier);

            vk::ImageMemoryBarrier srcBarrier;
            srcBarrier.srcAccessMask = vk::AccessFlagBits::eMemoryRead;
            srcBarrier.dstAccessMask = vk::AccessFlagBits::eTransferRead;
            srcBarrier.oldLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
            srcBarrier.newLayout = vk::ImageLayout::eTransferSrcOptimal;
            srcBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            srcBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            srcBarrier.image = image;
            srcBarrier.subresourceRange.aspectMask = vk::ImageAspectFlagBits::eColor;
            srcBarrier.subresourceRange.baseMipLevel = mipLevel - 1;
            srcBarrier.subresourceRange.levelCount = 1;
            srcBarrier.subresourceRange.baseArrayLayer = 0;
            srcBarrier.subresourceRange.layerCount = layerCount;

            m_commandBuffer.pipelineBarrier(
                vk::PipelineStageFlagBits::eAllCommands,
                vk::PipelineStageFlagBits::eTransfer,
                {},
                0, nullptr,
                0, nullptr,
                1, &srcBarrier);

            int32_t nextMipWidth = std::max(1, mipWidth / 2);
            int32_t nextMipHeight = std::max(1, mipHeight / 2);

            vk::ImageBlit blit;
            blit.srcOffsets[0] = vk::Offset3D{0, 0, 0};
            blit.srcOffsets[1] = vk::Offset3D{mipWidth, mipHeight, 1};
            blit.srcSubresource.aspectMask = vk::ImageAspectFlagBits::eColor;
            blit.srcSubresource.mipLevel = mipLevel - 1;
            blit.srcSubresource.baseArrayLayer = 0;
            blit.srcSubresource.layerCount = layerCount;
            blit.dstOffsets[0] = vk::Offset3D{0, 0, 0};
            blit.dstOffsets[1] = vk::Offset3D{nextMipWidth, nextMipHeight, 1};
            blit.dstSubresource.aspectMask = vk::ImageAspectFlagBits::eColor;
            blit.dstSubresource.mipLevel = mipLevel;
            blit.dstSubresource.baseArrayLayer = 0;
            blit.dstSubresource.layerCount = layerCount;

            m_commandBuffer.blitImage(
                image, vk::ImageLayout::eTransferSrcOptimal,
                image, vk::ImageLayout::eTransferDstOptimal,
                1, &blit,
                vk::Filter::eLinear);

            vk::ImageMemoryBarrier restoreSrcBarrier;
            restoreSrcBarrier.srcAccessMask = vk::AccessFlagBits::eTransferRead;
            restoreSrcBarrier.dstAccessMask = vk::AccessFlagBits::eShaderRead;
            restoreSrcBarrier.oldLayout = vk::ImageLayout::eTransferSrcOptimal;
            restoreSrcBarrier.newLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
            restoreSrcBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            restoreSrcBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            restoreSrcBarrier.image = image;
            restoreSrcBarrier.subresourceRange.aspectMask = vk::ImageAspectFlagBits::eColor;
            restoreSrcBarrier.subresourceRange.baseMipLevel = mipLevel - 1;
            restoreSrcBarrier.subresourceRange.levelCount = 1;
            restoreSrcBarrier.subresourceRange.baseArrayLayer = 0;
            restoreSrcBarrier.subresourceRange.layerCount = layerCount;

            vk::ImageMemoryBarrier promoteDstBarrier;
            promoteDstBarrier.srcAccessMask = vk::AccessFlagBits::eTransferWrite;
            promoteDstBarrier.dstAccessMask = vk::AccessFlagBits::eShaderRead;
            promoteDstBarrier.oldLayout = vk::ImageLayout::eTransferDstOptimal;
            promoteDstBarrier.newLayout = vk::ImageLayout::eShaderReadOnlyOptimal;
            promoteDstBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            promoteDstBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            promoteDstBarrier.image = image;
            promoteDstBarrier.subresourceRange.aspectMask = vk::ImageAspectFlagBits::eColor;
            promoteDstBarrier.subresourceRange.baseMipLevel = mipLevel;
            promoteDstBarrier.subresourceRange.levelCount = 1;
            promoteDstBarrier.subresourceRange.baseArrayLayer = 0;
            promoteDstBarrier.subresourceRange.layerCount = layerCount;

            std::array<vk::ImageMemoryBarrier, 2> restoreBarriers = {restoreSrcBarrier, promoteDstBarrier};

            m_commandBuffer.pipelineBarrier(
                vk::PipelineStageFlagBits::eTransfer,
                vk::PipelineStageFlagBits::eFragmentShader,
                {},
                0, nullptr,
                0, nullptr,
                static_cast<uint32_t>(restoreBarriers.size()), restoreBarriers.data());

            mipWidth = nextMipWidth;
            mipHeight = nextMipHeight;
        }

        WriteSharedTextureLayout(*vkTexture, vk::ImageLayout::eShaderReadOnlyOptimal);
    }

    void VulkanCommandList::BufferBarrier(BufferPtr buffer, ResourceState beforeState, ResourceState afterState,
                                          uint64_t offset, uint64_t size)
    {
        auto vkBuffer = DynamicPointerCast<VulkanBuffer>(buffer);
        if (!vkBuffer)
        {
            throw std::runtime_error("無効なバッファです");
        }

        vk::BufferMemoryBarrier barrier;
        barrier.srcAccessMask = m_barrierTracker.ResourceStateToAccessFlags(beforeState);
        barrier.dstAccessMask = m_barrierTracker.ResourceStateToAccessFlags(afterState);
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.buffer = vkBuffer->GetVkBuffer();
        barrier.offset = offset;
        barrier.size = size == 0 ? VK_WHOLE_SIZE : size;

        m_commandBuffer.pipelineBarrier(
            ResolvePipelineStageFlags(beforeState),
            ResolvePipelineStageFlags(afterState),
            {},
            0, nullptr,
            1, &barrier,
            0, nullptr);
    }

    void VulkanCommandList::GlobalMemoryBarrier()
    {
        if (m_bInRenderPass)
        {
            throw std::runtime_error("全体のメモリバリアは render pass の外で張ってください");
        }

        // 第 1 の範囲は提出の順で前にある全コマンド（前の提出を含む）。layout は変えないので画像のバリアは要らない
        vk::MemoryBarrier barrier;
        barrier.srcAccessMask = vk::AccessFlagBits::eMemoryWrite;
        barrier.dstAccessMask = vk::AccessFlagBits::eMemoryRead | vk::AccessFlagBits::eMemoryWrite;

        m_commandBuffer.pipelineBarrier(
            vk::PipelineStageFlagBits::eAllCommands,
            vk::PipelineStageFlagBits::eAllCommands,
            {},
            1, &barrier,
            0, nullptr,
            0, nullptr);
    }

    void VulkanCommandList::TextureBarrier(TexturePtr texture, ResourceState beforeState, ResourceState afterState,
                                           uint32_t mipLevel, uint32_t arrayIndex, uint32_t mipCount, uint32_t arrayCount)
    {
        auto vkTexture = DynamicPointerCast<VulkanTexture>(texture);
        if (!vkTexture)
        {
            throw std::runtime_error("無効なテクスチャです");
        }

        vk::ImageMemoryBarrier barrier;
        barrier.srcAccessMask = m_barrierTracker.ResourceStateToAccessFlags(beforeState);
        barrier.dstAccessMask = m_barrierTracker.ResourceStateToAccessFlags(afterState);
        barrier.oldLayout = m_barrierTracker.ResourceStateToImageLayout(beforeState);
        barrier.newLayout = m_barrierTracker.ResourceStateToImageLayout(afterState);

        const uint32_t totalMipLevels = vkTexture->GetMipLevels();
        const uint32_t totalArrayLayers =
            vkTexture->GetArraySize() * (vkTexture->IsCubemap() ? 6u : 1u);
        const uint32_t resolvedMipCount =
            mipCount == 0 && mipLevel <= totalMipLevels
                ? totalMipLevels - mipLevel
                : mipCount;
        const uint32_t resolvedArrayCount =
            arrayCount == 0 && arrayIndex <= totalArrayLayers
                ? totalArrayLayers - arrayIndex
                : arrayCount;
        const bool bCoversWholeTexture =
            mipLevel == 0u &&
            arrayIndex == 0u &&
            resolvedMipCount == totalMipLevels &&
            resolvedArrayCount == totalArrayLayers;
        const bool bPreserveGeneralLayout =
            !bCoversWholeTexture &&
            (beforeState == ResourceState::UnorderedAccess ||
             beforeState == ResourceState::RayTracingStorage) &&
            afterState == ResourceState::ShaderResource &&
            (vkTexture->GetUsage() & ResourceUsage::UnorderedAccess) != ResourceUsage::None &&
            vkTexture->GetVkImageLayout() == vk::ImageLayout::eGeneral;
        if (bPreserveGeneralLayout)
        {
            barrier.oldLayout = vk::ImageLayout::eGeneral;
            barrier.newLayout = vk::ImageLayout::eGeneral;
        }

        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = vkTexture->GetVkImage();
        barrier.subresourceRange.aspectMask = GetBarrierAspectMask(*vkTexture);
        barrier.subresourceRange.baseMipLevel = mipLevel;
        barrier.subresourceRange.levelCount = mipCount == 0 ? VK_REMAINING_MIP_LEVELS : mipCount;
        barrier.subresourceRange.baseArrayLayer = arrayIndex;
        barrier.subresourceRange.layerCount = arrayCount == 0 ? VK_REMAINING_ARRAY_LAYERS : arrayCount;

        const vk::PipelineStageFlags sourceStage = ResolvePipelineStageFlags(beforeState);
        const vk::PipelineStageFlags destinationStage = ResolvePipelineStageFlags(afterState);

        m_commandBuffer.pipelineBarrier(
            sourceStage,
            destinationStage,
            {},
            0, nullptr,
            0, nullptr,
            1, &barrier);

        if (bCoversWholeTexture)
        {
            WriteSharedTextureLayout(*vkTexture, barrier.newLayout);
        }
    }

    void VulkanCommandList::TextureBarrierExplicit(TexturePtr texture, const ExplicitTextureBarrierDesc &desc)
    {
        auto vkTexture = DynamicPointerCast<VulkanTexture>(texture);
        if (!vkTexture)
        {
            throw std::runtime_error("無効なテクスチャです");
        }

        // 共有の layout は読まない。old/new は記録の前の計画が決めたものをそのまま使う。
        vk::ImageMemoryBarrier barrier;
        barrier.srcAccessMask = m_barrierTracker.ResourceStateToAccessFlags(desc.BeforeState);
        barrier.dstAccessMask = m_barrierTracker.ResourceStateToAccessFlags(desc.AfterState);
        barrier.oldLayout = ToVkImageLayout(desc.OldLayout);
        barrier.newLayout = ToVkImageLayout(desc.NewLayout);
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = vkTexture->GetVkImage();
        barrier.subresourceRange.aspectMask = GetBarrierAspectMask(*vkTexture);
        barrier.subresourceRange.baseMipLevel = desc.MipLevel;
        barrier.subresourceRange.levelCount = desc.MipCount == 0 ? VK_REMAINING_MIP_LEVELS : desc.MipCount;
        barrier.subresourceRange.baseArrayLayer = desc.ArrayIndex;
        barrier.subresourceRange.layerCount = desc.ArrayCount == 0 ? VK_REMAINING_ARRAY_LAYERS : desc.ArrayCount;

        m_commandBuffer.pipelineBarrier(
            ResolvePipelineStageFlags(desc.BeforeState),
            ResolvePipelineStageFlags(desc.AfterState),
            {},
            0, nullptr,
            0, nullptr,
            1, &barrier);
    }

    TextureLayout VulkanCommandList::GetTextureLayout(const ITexture *texture) const
    {
        const auto *vkTexture = dynamic_cast<const VulkanTexture *>(texture);
        return vkTexture ? FromVkImageLayout(vkTexture->GetVkImageLayout()) : TextureLayout::Undefined;
    }

    void VulkanCommandList::CommitTextureLayout(ITexture *texture, TextureLayout layout)
    {
        // 書き戻しは記録の後に直列で行う。共有の layout の更新を止めている間でも書く。
        auto *vkTexture = dynamic_cast<VulkanTexture *>(texture);
        if (vkTexture)
        {
            vkTexture->SetVkImageLayout(ToVkImageLayout(layout));
        }
    }

    void VulkanCommandList::SetSharedTextureLayoutWrites(bool bEnabled)
    {
        m_bSharedTextureLayoutWrites = bEnabled;
    }

    void VulkanCommandList::WriteSharedTextureLayout(VulkanTexture &texture, vk::ImageLayout layout) const
    {
        if (m_bSharedTextureLayoutWrites)
        {
            texture.SetVkImageLayout(layout);
        }
    }

    void VulkanCommandList::OptimizedBufferBarrier(VulkanBuffer *buffer, ResourceState newState, uint64_t offset, uint64_t size)
    {
        // 簡略化された実装
        vk::BufferMemoryBarrier barrier;
        barrier.srcAccessMask = vk::AccessFlagBits::eMemoryWrite;
        barrier.dstAccessMask = m_barrierTracker.ResourceStateToAccessFlags(newState);
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.buffer = buffer->GetVkBuffer();
        barrier.offset = offset;
        barrier.size = size == 0 ? VK_WHOLE_SIZE : size;

        m_commandBuffer.pipelineBarrier(
            vk::PipelineStageFlagBits::eAllCommands,
            ResolvePipelineStageFlags(newState),
            {},
            0, nullptr,
            1, &barrier,
            0, nullptr);
    }

    void VulkanCommandList::OptimizedTextureBarrier(VulkanTexture *texture, ResourceState newState, const vk::ImageSubresourceRange &subresourceRange)
    {
        vk::ImageMemoryBarrier barrier;
        barrier.srcAccessMask = vk::AccessFlagBits::eMemoryWrite;
        barrier.dstAccessMask = m_barrierTracker.ResourceStateToAccessFlags(newState);
        barrier.oldLayout = texture->GetVkImageLayout();
        barrier.newLayout = m_barrierTracker.ResourceStateToImageLayout(newState);
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.image = texture->GetVkImage();
        barrier.subresourceRange = subresourceRange;

        m_commandBuffer.pipelineBarrier(
            vk::PipelineStageFlagBits::eAllCommands,
            ResolvePipelineStageFlags(newState),
            {},
            0, nullptr,
            0, nullptr,
            1, &barrier);

        WriteSharedTextureLayout(*texture, barrier.newLayout);
    }

    vk::Pipeline VulkanCommandList::GetOrCreateGraphicsPipeline(const PipelineStateCache::GraphicsPipelineCacheKey &key)
    {
        auto it = m_pipelineStateCache.graphicsPipelines.find(key);
        if (it != m_pipelineStateCache.graphicsPipelines.end())
        {
            return it->second;
        }

        // パイプラインキャッシュにない場合は作成が必要
        // 現時点では未実装
        return nullptr;
    }

    vk::Pipeline VulkanCommandList::GetOrCreateComputePipeline(const PipelineStateCache::ComputePipelineCacheKey &key)
    {
        auto it = m_pipelineStateCache.computePipelines.find(key);
        if (it != m_pipelineStateCache.computePipelines.end())
        {
            return it->second;
        }

        // パイプラインキャッシュにない場合は作成が必要
        // 現時点では未実装
        return nullptr;
    }

    void VulkanCommandList::SavePipelineCache(const NorvesLib::Core::Container::String & /*filePath*/)
    {
        // 実装予定
    }

    void VulkanCommandList::LoadPipelineCache(const NorvesLib::Core::Container::String & /*filePath*/)
    {
        // 実装予定
    }

    void VulkanCommandList::ResetResourceBarriers()
    {
        m_barrierTracker.bufferStates.clear();
        m_barrierTracker.imageStates.clear();
    }

#if NORVES_ENABLE_STATS
    void VulkanCommandList::CreateTimestampQueryPool()
    {
        auto queueFamilies = m_device->GetVkPhysicalDevice().getQueueFamilyProperties();
        const uint32_t graphicsQueueFamilyIndex = m_device->GetGraphicsQueueFamilyIndex();
        if (graphicsQueueFamilyIndex >= queueFamilies.size())
        {
            return;
        }

        auto deviceProperties = m_device->GetVkPhysicalDevice().getProperties();
        m_timestampPeriodNs = deviceProperties.limits.timestampPeriod;
        m_TimestampValidBits = queueFamilies[graphicsQueueFamilyIndex].timestampValidBits;
        m_bTimestampSupported =
            m_TimestampValidBits > 0u &&
            m_TimestampValidBits <= 64u &&
            m_timestampPeriodNs > 0.0f &&
            std::isfinite(m_timestampPeriodNs);

        if (!m_bTimestampSupported)
        {
            return;
        }

        vk::QueryPoolCreateInfo queryPoolInfo;
        queryPoolInfo.queryType = vk::QueryType::eTimestamp;
        queryPoolInfo.queryCount =
            MAX_COMMAND_BUFFERS * MaximumGPUTimestampScopesPerFrame * 2u;

        auto result = m_device->GetVkDevice().createQueryPool(queryPoolInfo);
        if (result.result != vk::Result::eSuccess)
        {
            m_bTimestampSupported = false;
            return;
        }

        m_timestampQueryPool = result.value;
    }

    void VulkanCommandList::DestroyTimestampQueryPool()
    {
        if (m_timestampQueryPool)
        {
            m_device->GetVkDevice().destroyQueryPool(m_timestampQueryPool);
            m_timestampQueryPool = nullptr;
        }

        m_bTimestampSupported = false;
        m_bTimestampFrameActive = false;
        m_bLegacyPrivateTimestampFrame = false;
        m_LegacyGPUTimestampScope = {};
        m_CompletedGPUTimestampResults.clear();
        m_CompletedGPUTimestampDroppedScopeCounts.clear();
        for (Detail::GPUTimestampFrameBatch& batch : m_TimestampFrameBatches)
        {
            Detail::ClearGPUTimestampFrameBatch(batch);
        }
    }

    void VulkanCommandList::ResolveGPUTimestampResultsForSlot(uint32_t frameSlotIndex)
    {
        if (!m_bTimestampSupported || frameSlotIndex >= MAX_COMMAND_BUFFERS)
        {
            return;
        }

        Detail::GPUTimestampFrameBatch& batch = m_TimestampFrameBatches[frameSlotIndex];
        if (batch.State != Detail::GPUTimestampFrameState::Completed)
        {
            return;
        }

        if (batch.ScopeCount == 0u)
        {
            Detail::ClearGPUTimestampFrameBatch(batch);
            return;
        }

        struct TimestampQueryReadback
        {
            uint64_t Value = 0u;
            uint64_t Availability = 0u;
        };
        FixedArray<TimestampQueryReadback, MaximumGPUTimestampScopesPerFrame * 2u> timestamps = {};
        const uint32_t queryCount = batch.ScopeCount * 2u;
        const vk::Result result = m_device->GetVkDevice().getQueryPoolResults(
            m_timestampQueryPool,
            GetTimestampQueryBaseIndex(frameSlotIndex),
            queryCount,
            sizeof(TimestampQueryReadback) * queryCount,
            timestamps.data(),
            sizeof(TimestampQueryReadback),
            vk::QueryResultFlagBits::e64 | vk::QueryResultFlagBits::eWithAvailability);

        bool bAllQueriesAvailable = result == vk::Result::eSuccess;
        if (bAllQueriesAvailable)
        {
            for (uint32_t queryIndex = 0u; queryIndex < queryCount; ++queryIndex)
            {
                if (timestamps[queryIndex].Availability == 0u)
                {
                    bAllQueriesAvailable = false;
                    break;
                }
            }
        }

        if (Detail::ShouldCarryGPUTimestampBatch(result, bAllQueriesAvailable))
        {
            return;
        }

        if (result != vk::Result::eSuccess)
        {
            ++m_GPUTimestampResolveErrorCount;
            NORVES_LOG_WARNING("Vulkan", "GPU timestamp query resolve failed (%d)", static_cast<int>(result));
        }

        for (uint32_t scopeIndex = 0u; scopeIndex < batch.ScopeCount; ++scopeIndex)
        {
            const Detail::GPUTimestampScopeRecord& scope = batch.Scopes[scopeIndex];
            const TimestampQueryReadback& begin = timestamps[scopeIndex * 2u];
            const TimestampQueryReadback& end = timestamps[scopeIndex * 2u + 1u];
            GPUTimestampResult completed;
            completed.FrameNumber = batch.FrameNumber;
            completed.ScopeName = scope.Name;

            const bool bAvailable = result == vk::Result::eSuccess &&
                                    begin.Availability != 0u &&
                                    end.Availability != 0u;
            if (scope.bClosed && bAvailable)
            {
                const uint64_t ticks = Detail::CalculateGPUTimestampTicks(
                    begin.Value,
                    end.Value,
                    m_TimestampValidBits);
                const double durationMs =
                    static_cast<double>(ticks) * static_cast<double>(m_timestampPeriodNs) /
                    1000000.0;
                completed.DurationMs = static_cast<float>(durationMs);
                completed.bValid = std::isfinite(durationMs) &&
                                   std::isfinite(completed.DurationMs);
                // リストをまたいで区間を合わせるため、開始と終了の時刻も渡す（同じキューの時刻は同じ基準）
                const uint64_t mask = m_TimestampValidBits >= 64u
                                          ? UINT64_MAX
                                          : ((uint64_t{1} << m_TimestampValidBits) - 1u);
                completed.BeginTimestamp = begin.Value & mask;
                completed.EndTimestamp = end.Value & mask;
                completed.TimestampPeriodNs = m_timestampPeriodNs;
                completed.TimestampValidBits = m_TimestampValidBits;
            }
            if (scope.bLegacy && completed.bValid)
            {
                m_lastGPUTimestampDurationMs = completed.DurationMs;
            }
            m_CompletedGPUTimestampResults.push_back(completed);
        }
        if (batch.DroppedScopeCount > 0u)
        {
            m_CompletedGPUTimestampDroppedScopeCounts.push_back({batch.FrameNumber, batch.DroppedScopeCount});
        }

        Detail::ClearGPUTimestampFrameBatch(batch);
    }

    void VulkanCommandList::PrepareGPUTimestampSlotForRecording()
    {
        if (!m_bTimestampSupported)
        {
            return;
        }
        Detail::GPUTimestampFrameBatch& batch = m_TimestampFrameBatches[m_currentFrameIndex];
        if (batch.State != Detail::GPUTimestampFrameState::Empty)
        {
            return;
        }
        m_commandBuffer.resetQueryPool(
            m_timestampQueryPool,
            GetTimestampQueryBaseIndex(m_currentFrameIndex),
            MaximumGPUTimestampScopesPerFrame * 2u);
        batch.bQueriesReset = true;
    }

    uint32_t VulkanCommandList::GetTimestampQueryBaseIndex(uint32_t frameSlotIndex,
                                                           uint32_t scopeIndex) const
    {
        return frameSlotIndex * MaximumGPUTimestampScopesPerFrame * 2u +
               scopeIndex * 2u;
    }

    void VulkanCommandList::ConsumeCompletedGPUTimestampResults(
        VariableArray<GPUTimestampResult>& outResults,
        VariableArray<GPUTimestampDroppedScopeCount>& outDroppedScopeCounts)
    {
        outResults.clear();
        outResults.swap(m_CompletedGPUTimestampResults);
        outDroppedScopeCounts.clear();
        outDroppedScopeCounts.swap(m_CompletedGPUTimestampDroppedScopeCounts);
    }
#else
    void VulkanCommandList::ConsumeCompletedGPUTimestampResults(
        VariableArray<GPUTimestampResult>& outResults,
        VariableArray<GPUTimestampDroppedScopeCount>& outDroppedScopeCounts)
    {
        outResults.clear();
        outDroppedScopeCounts.clear();
    }
#endif

    void VulkanCommandList::Reset()
    {
        m_currentPipeline = nullptr;
        m_currentVertexBuffers.clear();
        m_currentVertexBufferOffsets.clear();
        m_currentIndexBuffer = nullptr;
        m_currentIndexBufferOffset = 0;
        FrameResourceLease& frameResourceLease = m_frameResourceLeases[m_currentFrameIndex];
        frameResourceLease.pendingAccelerationStructureBuilds.clear();
        frameResourceLease.temporaryResources.clear();
        RecycleAccelerationStructureRing(frameResourceLease.accelerationStructureScratchRing);
        RecycleAccelerationStructureRing(frameResourceLease.accelerationStructureInstanceRing);
        m_bindingResources.clear();
        m_descriptorSetCache.clear();
        m_activeRenderPass.reset();
        m_activeFramebuffer.reset();

        m_commandBuffer.reset({});
    }

    void VulkanCommandList::CreateDescriptorPool()
    {
        FixedArray<vk::DescriptorPoolSize, 5> poolSizes = {{{vk::DescriptorType::eUniformBuffer, MAX_DESCRIPTORS_PER_TYPE},
                                                            {vk::DescriptorType::eSampledImage, MAX_DESCRIPTORS_PER_TYPE},
                                                            {vk::DescriptorType::eSampler, MAX_DESCRIPTORS_PER_TYPE},
                                                            {vk::DescriptorType::eStorageBuffer, MAX_DESCRIPTORS_PER_TYPE},
                                                            {vk::DescriptorType::eStorageImage, MAX_DESCRIPTORS_PER_TYPE}}};

        vk::DescriptorPoolCreateInfo poolInfo;
        poolInfo.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
        poolInfo.pPoolSizes = poolSizes.data();
        poolInfo.maxSets = MAX_DESCRIPTOR_SETS;
        poolInfo.flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet;

        auto result = m_device->GetVkDevice().createDescriptorPool(poolInfo);
        if (result.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("ディスクリプタプールの作成に失敗しました");
        }
        m_descriptorPools.push_back(result.value);
    }

    void VulkanCommandList::DestroyDescriptorPool()
    {
        for (auto &pool : m_descriptorPools)
        {
            m_device->GetVkDevice().destroyDescriptorPool(pool);
        }
        m_descriptorPools.clear();
    }

    bool VulkanCommandList::UpdateDescriptorSet(uint32_t /*setIndex*/)
    {
        // 実装予定
        return true;
    }

    vk::DescriptorSet VulkanCommandList::GetOrCreateDescriptorSet(uint32_t /*setIndex*/, vk::DescriptorSetLayout /*layout*/)
    {
        // 実装予定
        return nullptr;
    }

    void VulkanCommandList::BindDescriptorSets()
    {
        // 実装予定
    }

    vk::PipelineStageFlags VulkanCommandList::ToVkPipelineStage(ShaderStage stage) const
    {
        switch (stage)
        {
        case ShaderStage::Vertex:
            return vk::PipelineStageFlagBits::eVertexShader;
        case ShaderStage::Pixel:
            return vk::PipelineStageFlagBits::eFragmentShader;
        case ShaderStage::Compute:
            return vk::PipelineStageFlagBits::eComputeShader;
        case ShaderStage::Geometry:
            return vk::PipelineStageFlagBits::eGeometryShader;
        case ShaderStage::Hull:
            return vk::PipelineStageFlagBits::eTessellationControlShader;
        case ShaderStage::Domain:
            return vk::PipelineStageFlagBits::eTessellationEvaluationShader;
        default:
            return vk::PipelineStageFlagBits::eAllGraphics;
        }
    }

    vk::ShaderStageFlags VulkanCommandList::ToVkShaderStageFlags(ShaderStage stage) const
    {
        vk::ShaderStageFlags flags;

        if ((stage & ShaderStage::Vertex) != ShaderStage::None)
        {
            flags |= vk::ShaderStageFlagBits::eVertex;
        }
        if ((stage & ShaderStage::Pixel) != ShaderStage::None)
        {
            flags |= vk::ShaderStageFlagBits::eFragment;
        }
        if ((stage & ShaderStage::Compute) != ShaderStage::None)
        {
            flags |= vk::ShaderStageFlagBits::eCompute;
        }
        if ((stage & ShaderStage::Geometry) != ShaderStage::None)
        {
            flags |= vk::ShaderStageFlagBits::eGeometry;
        }
        if ((stage & ShaderStage::Hull) != ShaderStage::None)
        {
            flags |= vk::ShaderStageFlagBits::eTessellationControl;
        }
        if ((stage & ShaderStage::Domain) != ShaderStage::None)
        {
            flags |= vk::ShaderStageFlagBits::eTessellationEvaluation;
        }

        return flags;
    }

} // namespace NorvesLib::RHI::Vulkan
