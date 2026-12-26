#include "VulkanDescriptorSet.h"
#include "VulkanDevice.h"
#include "VulkanBuffer.h"
#include "VulkanTexture.h"
#include "VulkanSampler.h"
#include "VulkanAccelerationStructure.h"
#include "Logging/LogMacros.h"
#include <algorithm>
#include <chrono>
#include <stdexcept>

namespace NorvesLib::RHI::Vulkan
{

    namespace
    {
        uint64_t MakeDescriptorSlotKey(uint32_t binding, uint32_t arrayElement = 0)
        {
            return (static_cast<uint64_t>(binding) << 32u) | arrayElement;
        }

        /** @brief 記述子の型をフレームごとの pool が数える型へ写す（数えない型は Count） */
        FrameDescriptorPoolType ToFrameDescriptorPoolType(DescriptorType type)
        {
            switch (type)
            {
            case DescriptorType::UniformBuffer:
                return FrameDescriptorPoolType::UniformBuffer;
            case DescriptorType::SampledImage:
                return FrameDescriptorPoolType::SampledImage;
            case DescriptorType::Sampler:
                return FrameDescriptorPoolType::Sampler;
            case DescriptorType::StorageBuffer:
                return FrameDescriptorPoolType::StorageBuffer;
            case DescriptorType::StorageImage:
                return FrameDescriptorPoolType::StorageImage;
            case DescriptorType::CombinedImageSampler:
                return FrameDescriptorPoolType::CombinedImageSampler;
            case DescriptorType::AccelerationStructure:
                return FrameDescriptorPoolType::AccelerationStructure;
            default:
                return FrameDescriptorPoolType::Count;
            }
        }

        vk::DescriptorType ToVkDescriptorType(FrameDescriptorPoolType type)
        {
            switch (type)
            {
            case FrameDescriptorPoolType::UniformBuffer:
                return vk::DescriptorType::eUniformBuffer;
            case FrameDescriptorPoolType::SampledImage:
                return vk::DescriptorType::eSampledImage;
            case FrameDescriptorPoolType::Sampler:
                return vk::DescriptorType::eSampler;
            case FrameDescriptorPoolType::StorageBuffer:
                return vk::DescriptorType::eStorageBuffer;
            case FrameDescriptorPoolType::StorageImage:
                return vk::DescriptorType::eStorageImage;
            case FrameDescriptorPoolType::CombinedImageSampler:
                return vk::DescriptorType::eCombinedImageSampler;
            case FrameDescriptorPoolType::AccelerationStructure:
            default:
                return vk::DescriptorType::eAccelerationStructureKHR;
            }
        }

        uint32_t GetCapacityCount(const FrameDescriptorPoolCapacity &capacity, FrameDescriptorPoolType type)
        {
            switch (type)
            {
            case FrameDescriptorPoolType::UniformBuffer:
                return capacity.UniformBuffers;
            case FrameDescriptorPoolType::SampledImage:
                return capacity.SampledImages;
            case FrameDescriptorPoolType::Sampler:
                return capacity.Samplers;
            case FrameDescriptorPoolType::StorageBuffer:
                return capacity.StorageBuffers;
            case FrameDescriptorPoolType::StorageImage:
                return capacity.StorageImages;
            case FrameDescriptorPoolType::CombinedImageSampler:
                return capacity.CombinedImageSamplers;
            case FrameDescriptorPoolType::AccelerationStructure:
                return capacity.AccelerationStructures;
            default:
                return 0u;
            }
        }

#if NORVES_BUILD_DEVELOPMENT
        uint64_t ReadDescriptorTimerNanoseconds()
        {
            return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                             std::chrono::steady_clock::now().time_since_epoch())
                                             .count());
        }
#endif

        // 同じ誤りが毎フレーム続くとログが埋まるので、最初の 8 回と、その後は 2 の冪の回だけ出す
        bool ShouldLogRepeated(uint64_t count)
        {
            return count <= 8 || (count & (count - 1)) == 0;
        }

        vk::ImageLayout ResolveDescriptorImageLayout(
            vk::DescriptorType descriptorType,
            vk::ImageLayout trackedLayout)
        {
            switch (descriptorType)
            {
            case vk::DescriptorType::eStorageImage:
                return vk::ImageLayout::eGeneral;
            case vk::DescriptorType::eSampledImage:
            case vk::DescriptorType::eCombinedImageSampler:
                return trackedLayout == vk::ImageLayout::eGeneral
                           ? vk::ImageLayout::eGeneral
                           : vk::ImageLayout::eShaderReadOnlyOptimal;
            case vk::DescriptorType::eSampler:
                return vk::ImageLayout::eUndefined;
            default:
                return trackedLayout;
            }
        }
    } // namespace

    //===========================================================================================
    // VulkanDescriptorSetLayoutの実装
    //===========================================================================================

    VulkanDescriptorSetLayout::VulkanDescriptorSetLayout(
        TSharedPtr<VulkanDevice> device,
        const VariableArray<DescriptorBindingDesc> &bindings,
        const VariableArray<uint32_t> &updateAfterBindBindings)
        : m_device(device), m_bindings(bindings), m_updateAfterBindBindings(updateAfterBindBindings)
    {
        m_vkBindings.reserve(bindings.size());

        for (const auto &binding : bindings)
        {
            vk::DescriptorSetLayoutBinding layoutBinding;
            layoutBinding.binding = binding.binding;
            layoutBinding.descriptorType = ToVkDescriptorType(binding.type);
            layoutBinding.descriptorCount = binding.count;
            layoutBinding.stageFlags = ToVkShaderStageFlags(binding.stages);
            layoutBinding.pImmutableSamplers = nullptr;

            m_vkBindings.push_back(layoutBinding);
        }

        vk::DescriptorSetLayoutCreateInfo layoutInfo;
        layoutInfo.bindingCount = static_cast<uint32_t>(m_vkBindings.size());
        layoutInfo.pBindings = m_vkBindings.data();

        VariableArray<vk::DescriptorBindingFlags> bindingFlags;
        vk::DescriptorSetLayoutBindingFlagsCreateInfo bindingFlagsInfo;
        if (IsUpdateAfterBind())
        {
            for (const auto &vkBinding : m_vkBindings)
            {
                if (vkBinding.descriptorType == vk::DescriptorType::eUniformBufferDynamic ||
                    vkBinding.descriptorType == vk::DescriptorType::eStorageBufferDynamic)
                {
                    throw std::runtime_error("update-after-bind のレイアウトに動的バッファを含めることはできません");
                }
            }

            bindingFlags.resize(m_vkBindings.size());
            for (uint32_t binding : m_updateAfterBindBindings)
            {
                const auto bindingIt = std::find_if(m_vkBindings.begin(), m_vkBindings.end(),
                                                    [binding](const vk::DescriptorSetLayoutBinding &vkBinding)
                                                    {
                                                        return vkBinding.binding == binding;
                                                    });
                if (bindingIt == m_vkBindings.end() ||
                    bindingIt->descriptorType != vk::DescriptorType::eCombinedImageSampler)
                {
                    throw std::runtime_error("update-after-bind にはレイアウト内の CombinedImageSampler の binding を指定してください");
                }

                const auto bindingIndex = static_cast<size_t>(bindingIt - m_vkBindings.begin());
                bindingFlags[bindingIndex] = vk::DescriptorBindingFlagBits::eUpdateAfterBind |
                                             vk::DescriptorBindingFlagBits::ePartiallyBound;
            }
            bindingFlagsInfo.bindingCount = layoutInfo.bindingCount;
            bindingFlagsInfo.pBindingFlags = bindingFlags.data();
            layoutInfo.pNext = &bindingFlagsInfo;
            layoutInfo.flags = vk::DescriptorSetLayoutCreateFlagBits::eUpdateAfterBindPool;
        }

        auto result = m_device->GetVkDevice().createDescriptorSetLayout(layoutInfo);
        if (result.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("ディスクリプタセットレイアウトの作成に失敗しました");
        }
        m_layout = result.value;
    }

    bool VulkanDescriptorSetLayout::IsUpdateAfterBindBinding(uint32_t binding) const
    {
        return std::find(m_updateAfterBindBindings.begin(), m_updateAfterBindBindings.end(), binding) !=
               m_updateAfterBindBindings.end();
    }

    VulkanDescriptorSetLayout::~VulkanDescriptorSetLayout()
    {
        if (m_layout)
        {
            // 前の提出が使っているかもしれないので、提出の完了まで破棄を遅らせる
            m_device->DeferDestroy(m_layout);
            m_layout = nullptr;
        }
    }

    void VulkanDescriptorSetLayout::ReleaseHandle()
    {
        if (m_layout)
        {
            m_device->DeferDestroy(m_layout);
            m_layout = nullptr;
        }
    }

    //===========================================================================================
    // VulkanSharedDescriptorSetLayoutの実装
    //===========================================================================================

    VulkanSharedDescriptorSetLayout::VulkanSharedDescriptorSetLayout(
        const DescriptorSetDesc &desc,
        TSharedPtr<VulkanDescriptorSetLayout> layout,
        VariableArray<uint32_t> signature)
        : m_desc(desc), m_layout(layout), m_signature(signature)
    {
        for (const DescriptorBindingDesc &binding : m_layout->GetBindings())
        {
            const FrameDescriptorPoolType type = ToFrameDescriptorPoolType(binding.type);
            if (type != FrameDescriptorPoolType::Count)
            {
                m_requiredCounts[static_cast<uint32_t>(type)] += binding.count;
            }
        }
    }

    vk::DescriptorType VulkanDescriptorSetLayout::ToVkDescriptorType(DescriptorType type) const
    {
        switch (type)
        {
        case DescriptorType::UniformBuffer:
            return vk::DescriptorType::eUniformBuffer;
        case DescriptorType::SampledImage:
            return vk::DescriptorType::eSampledImage;
        case DescriptorType::Sampler:
            return vk::DescriptorType::eSampler;
        case DescriptorType::StorageBuffer:
            return vk::DescriptorType::eStorageBuffer;
        case DescriptorType::StorageImage:
            return vk::DescriptorType::eStorageImage;
        case DescriptorType::UniformTexelBuffer:
            return vk::DescriptorType::eUniformTexelBuffer;
        case DescriptorType::StorageTexelBuffer:
            return vk::DescriptorType::eStorageTexelBuffer;
        case DescriptorType::CombinedImageSampler:
            return vk::DescriptorType::eCombinedImageSampler;
        case DescriptorType::AccelerationStructure:
            return vk::DescriptorType::eAccelerationStructureKHR;
        default:
            throw std::runtime_error("未サポートのディスクリプタタイプです");
        }
    }

    vk::ShaderStageFlags VulkanDescriptorSetLayout::ToVkShaderStageFlags(ShaderStage stage) const
    {
        vk::ShaderStageFlags flags{};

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

        if ((stage & ShaderStage::RayGen) != ShaderStage::None)
        {
            flags |= vk::ShaderStageFlagBits::eRaygenKHR;
        }

        if ((stage & ShaderStage::Miss) != ShaderStage::None)
        {
            flags |= vk::ShaderStageFlagBits::eMissKHR;
        }

        if ((stage & ShaderStage::ClosestHit) != ShaderStage::None)
        {
            flags |= vk::ShaderStageFlagBits::eClosestHitKHR;
        }

        if ((stage & ShaderStage::AnyHit) != ShaderStage::None)
        {
            flags |= vk::ShaderStageFlagBits::eAnyHitKHR;
        }

        if ((stage & ShaderStage::Intersection) != ShaderStage::None)
        {
            flags |= vk::ShaderStageFlagBits::eIntersectionKHR;
        }

        if ((stage & ShaderStage::Callable) != ShaderStage::None)
        {
            flags |= vk::ShaderStageFlagBits::eCallableKHR;
        }

        return flags;
    }

    //===========================================================================================
    // VulkanDescriptorPoolの実装
    //===========================================================================================

    VulkanDescriptorPool::VulkanDescriptorPool(TSharedPtr<VulkanDevice> device, uint32_t maxSets)
        : m_device(device)
    {
        CreatePool(maxSets, nullptr, false);
    }

    VulkanDescriptorPool::VulkanDescriptorPool(
        TSharedPtr<VulkanDevice> device,
        uint32_t maxSets,
        const VariableArray<DescriptorBindingDesc> &bindings,
        bool bUpdateAfterBind)
        : m_device(device)
    {
        CreatePool(maxSets, &bindings, bUpdateAfterBind);
    }

    void VulkanDescriptorPool::CreatePool(
        uint32_t maxSets,
        const VariableArray<DescriptorBindingDesc> *bindings,
        bool bUpdateAfterBind)
    {
        Core::Container::FixedArray<vk::DescriptorPoolSize, 7> poolSizes = {{{vk::DescriptorType::eUniformBuffer, maxSets * 4},
                                                                             {vk::DescriptorType::eSampledImage, maxSets * 8},
                                                                             {vk::DescriptorType::eSampler, maxSets * 4},
                                                                             {vk::DescriptorType::eStorageBuffer, maxSets * 2},
                                                                             {vk::DescriptorType::eStorageImage, maxSets * 2},
                                                                             {vk::DescriptorType::eCombinedImageSampler, maxSets * 4},
                                                                             {vk::DescriptorType::eAccelerationStructureKHR, maxSets * 2}}};

        bool bHasArrayBinding = false;
        if (bindings != nullptr)
        {
            for (const DescriptorBindingDesc &binding : *bindings)
            {
                bHasArrayBinding = bHasArrayBinding || binding.count > 1u;
            }
        }

        if (bHasArrayBinding)
        {
            // 配列を含むlayoutだけ、型ごとの要素数合計がmaxSets分に収まるよう既定容量から広げる。
            // 配列を含まないlayoutは従来の既定容量のままにする。
            for (vk::DescriptorPoolSize &poolSize : poolSizes)
            {
                uint64_t required = 0u;
                for (const DescriptorBindingDesc &binding : *bindings)
                {
                    vk::DescriptorType bindingType;
                    switch (binding.type)
                    {
                    case DescriptorType::UniformBuffer: bindingType = vk::DescriptorType::eUniformBuffer; break;
                    case DescriptorType::SampledImage: bindingType = vk::DescriptorType::eSampledImage; break;
                    case DescriptorType::Sampler: bindingType = vk::DescriptorType::eSampler; break;
                    case DescriptorType::StorageBuffer: bindingType = vk::DescriptorType::eStorageBuffer; break;
                    case DescriptorType::StorageImage: bindingType = vk::DescriptorType::eStorageImage; break;
                    case DescriptorType::CombinedImageSampler: bindingType = vk::DescriptorType::eCombinedImageSampler; break;
                    case DescriptorType::AccelerationStructure: bindingType = vk::DescriptorType::eAccelerationStructureKHR; break;
                    default: continue;
                    }
                    if (bindingType == poolSize.type)
                    {
                        required += static_cast<uint64_t>(binding.count) * maxSets;
                    }
                }
                if (required > poolSize.descriptorCount && required <= UINT32_MAX)
                {
                    poolSize.descriptorCount = static_cast<uint32_t>(required);
                }
            }
        }

        vk::DescriptorPoolCreateInfo poolInfo;
        poolInfo.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
        if (!m_device->GetCapabilities().RayTracing.bAccelerationStructure)
        {
            --poolInfo.poolSizeCount;
        }
        poolInfo.pPoolSizes = poolSizes.data();
        poolInfo.maxSets = maxSets;
        poolInfo.flags = vk::DescriptorPoolCreateFlagBits::eFreeDescriptorSet;
        if (bUpdateAfterBind)
        {
            poolInfo.flags |= vk::DescriptorPoolCreateFlagBits::eUpdateAfterBind;
        }

        auto result = m_device->GetVkDevice().createDescriptorPool(poolInfo);
        if (result.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("ディスクリプタプールの作成に失敗しました");
        }
        m_pool = result.value;
    }

    VulkanDescriptorPool::~VulkanDescriptorPool()
    {
        if (m_pool)
        {
            // 前の提出が使っているかもしれないので、提出の完了まで破棄を遅らせる
            // （このプールから確保した記述子セットもプールと一緒に解放される）
            m_device->DeferDestroy(m_pool);
            m_pool = nullptr;
        }
    }

    void VulkanDescriptorPool::Reset()
    {
        if (m_pool)
        {
            m_device->GetVkDevice().resetDescriptorPool(m_pool, {});
        }
    }

    //===========================================================================================
    // VulkanDescriptorSetの実装
    //===========================================================================================

    VulkanDescriptorSet::VulkanDescriptorSet(
        TSharedPtr<VulkanDevice> device,
        const DescriptorSetDesc &desc,
        TSharedPtr<VulkanDescriptorSetLayout> layout,
        TSharedPtr<VulkanDescriptorPool> pool)
        : m_device(device), m_desc(desc), m_layout(layout), m_pool(pool)
    {
        vk::DescriptorSetAllocateInfo allocInfo;
        allocInfo.descriptorPool = pool->GetVkDescriptorPool();
        allocInfo.descriptorSetCount = 1;

        vk::DescriptorSetLayout layoutHandle = layout->GetVkDescriptorSetLayout();
        allocInfo.pSetLayouts = &layoutHandle;

        auto result = device->GetVkDevice().allocateDescriptorSets(allocInfo);
        if (result.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("ディスクリプタセットの割り当てに失敗しました");
        }
        m_descriptorSet = result.value[0];

        CreatePipelineLayout();
#if NORVES_FRAME_RESOURCE_WRITE_TRACKING
        // FrameUseRing の Use など、飛行中のスロットで引く仕組みが作るセットは「守られている」
        RegisterFrameResourceTracking(IsFrameResourceProtectedCreation(), 1);
#endif
    }

    VulkanDescriptorSet::VulkanDescriptorSet(
        TSharedPtr<VulkanDevice> device,
        TSharedPtr<VulkanDescriptorSetLayout> layout,
        vk::DescriptorSet descriptorSet,
        TSharedPtr<VulkanFrameDescriptorPoolState> borrowState,
        uint64_t borrowEpoch)
        : m_device(device),
          m_layout(layout),
          m_borrowState(borrowState),
          m_borrowEpoch(borrowEpoch),
          m_descriptorSet(descriptorSet)
    {
        // 借りたセットはパイプラインレイアウトを持たない（束縛はパイプラインのレイアウトで行う）
#if NORVES_FRAME_RESOURCE_WRITE_TRACKING
        // フレームの持ち主から借りたセットは「守られている」（世代は pool の世代）
        RegisterFrameResourceTracking(true, borrowEpoch);
#endif
    }

#if NORVES_FRAME_RESOURCE_WRITE_TRACKING
    void VulkanDescriptorSet::RegisterFrameResourceTracking(bool bProtected, uint64_t generation)
    {
        if (FrameResourceWriteTracker *tracker = m_device ? m_device->GetFrameResourceWriteTracker() : nullptr)
        {
            tracker->Register(m_writeTrack, FrameResourceTrackKind::DescriptorSet, nullptr, 0, generation, bProtected);
        }
    }
#endif

    void VulkanDescriptorSet::NoteFrameResourceBound()
    {
#if NORVES_FRAME_RESOURCE_WRITE_TRACKING
        if (!m_writeTrack.Tracker)
        {
            return;
        }
        m_writeTrack.Tracker->OnDescriptorBound(m_writeTrack);
        for (const TrackedBufferReference &reference : m_trackedBufferReferences)
        {
            reference.Buffer->NoteFrameResourceReference(reference.Offset, reference.Range);
        }
#endif
    }

    VulkanDescriptorSet::~VulkanDescriptorSet()
    {
        if (m_pipelineLayout)
        {
            // 前の提出が使っているかもしれないので、提出の完了まで破棄を遅らせる。
            // 記述子セットそのものは専用のプール（m_pool）と一緒に、プールの破棄の時に解放される
            m_device->DeferDestroy(m_pipelineLayout);
            m_pipelineLayout = nullptr;
        }
    }

    void VulkanDescriptorSet::BindingInfo::AssignInputs(const BindingInfo& info)
    {
        type = info.type;
        buffer = info.buffer;
        texture = info.texture;
        sampler = info.sampler;
        accelerationStructure = info.accelerationStructure;
        offset = info.offset;
        range = info.range;
        mipLevel = info.mipLevel;
    }

    void VulkanDescriptorSet::AssignBindingInputs(BindingInfo& binding, const BindingInfo& info, uint64_t slotKey)
    {
        if (m_layout->IsUpdateAfterBind())
        {
            m_descriptorSlots[slotKey].bPendingWrite = true;
        }
        binding.AssignInputs(info);
        m_bNeedsUpdate = true;
    }

    void VulkanDescriptorSet::BindConstantBuffer(uint32_t binding, BufferPtr buffer, uint32_t offset, uint32_t size)
    {
        BindingInfo info;
        info.type = BindingInfo::ResourceType::Buffer;
        info.buffer = buffer;
        info.offset = offset;
        info.range = size;

        AssignBindingInputs(m_bindings[binding], info, MakeDescriptorSlotKey(binding));
    }

    void VulkanDescriptorSet::BindStorageBuffer(uint32_t binding, BufferPtr buffer, uint32_t offset, uint32_t size)
    {
        BindingInfo info;
        info.type = BindingInfo::ResourceType::Buffer;
        info.buffer = buffer;
        info.offset = offset;
        info.range = size;

        AssignBindingInputs(m_bindings[binding], info, MakeDescriptorSlotKey(binding));
    }

    bool VulkanDescriptorSet::BindAccelerationStructure(
        uint32_t binding,
        AccelerationStructurePtr accelerationStructure)
    {
        // 借りたセットは作成情報を持たないので、レイアウトの束縛で型を確かめる
        bool expectsAccelerationStructure = false;
        for (const DescriptorBindingDesc& bindingDesc : m_layout->GetBindings())
        {
            if (bindingDesc.binding == binding)
            {
                expectsAccelerationStructure = bindingDesc.type == DescriptorType::AccelerationStructure;
                break;
            }
        }

        auto vkAccelerationStructure = DynamicPointerCast<VulkanAccelerationStructure>(accelerationStructure);
        if (!expectsAccelerationStructure || !m_device || !vkAccelerationStructure ||
            vkAccelerationStructure->m_device.get() != m_device.get() ||
            vkAccelerationStructure->GetDesc().type != AccelerationStructureType::TopLevel ||
            !vkAccelerationStructure->GetVkAccelerationStructure())
        {
            return false;
        }

        BindingInfo info;
        info.type = BindingInfo::ResourceType::AccelerationStructure;
        info.accelerationStructure = accelerationStructure;

        AssignBindingInputs(m_bindings[binding], info, MakeDescriptorSlotKey(binding));
        return true;
    }

    void VulkanDescriptorSet::BindTexture(uint32_t binding, TexturePtr texture)
    {
        // CombinedImageSamplerの場合、既存のサンプラーを保持してマージする
        BindingInfo &current = m_bindings[binding];
        BindingInfo info = current.sampler ? current : BindingInfo{};
        info.type = BindingInfo::ResourceType::Texture;
        info.texture = texture;
        AssignBindingInputs(current, info, MakeDescriptorSlotKey(binding));
    }

    bool VulkanDescriptorSet::BindTextureArrayElement(uint32_t binding,
                                                      uint32_t arrayElement,
                                                      TexturePtr texture,
                                                      SamplerPtr sampler)
    {
        const uint32_t count = GetDescriptorCount(binding);
        if (count < 2u || arrayElement >= count ||
            GetVkDescriptorType(binding) != vk::DescriptorType::eCombinedImageSampler ||
            !DynamicPointerCast<VulkanTexture>(texture) ||
            !DynamicPointerCast<VulkanSampler>(sampler))
        {
            return false;
        }

        BindingInfo info;
        info.type = BindingInfo::ResourceType::Texture;
        info.texture = texture;
        info.sampler = sampler;
        const uint64_t key = MakeDescriptorSlotKey(binding, arrayElement);
        AssignBindingInputs(m_arrayElementBindings[key], info, key);
        return true;
    }

    void VulkanDescriptorSet::BindStorageTexture(uint32_t binding, TexturePtr texture)
    {
        BindingInfo info;
        info.type = BindingInfo::ResourceType::Texture;
        info.texture = texture;

        AssignBindingInputs(m_bindings[binding], info, MakeDescriptorSlotKey(binding));
    }

    void VulkanDescriptorSet::BindStorageTexture(uint32_t binding, TexturePtr texture, uint32_t mipLevel)
    {
        BindingInfo info;
        info.type = BindingInfo::ResourceType::Texture;
        info.texture = texture;
        info.mipLevel = static_cast<int32_t>(mipLevel);

        AssignBindingInputs(m_bindings[binding], info, MakeDescriptorSlotKey(binding));
    }

    void VulkanDescriptorSet::BindSampler(uint32_t binding, SamplerPtr sampler)
    {
        // CombinedImageSamplerの場合、既存のテクスチャを保持してマージする
        BindingInfo &current = m_bindings[binding];
        BindingInfo info;
        info.type = BindingInfo::ResourceType::Sampler;
        if (current.texture)
        {
            info = current;
        }
        info.sampler = sampler;
        AssignBindingInputs(current, info, MakeDescriptorSlotKey(binding));
    }

    void VulkanDescriptorSet::Update()
    {
        if (!m_bNeedsUpdate)
        {
            return;
        }

        const auto writeAndTrack = [this]()
        {
#if NORVES_FRAME_RESOURCE_WRITE_TRACKING
            const bool bUpdateAfterBind = m_layout->IsUpdateAfterBind();
            if (m_writeTrack.Tracker && !bUpdateAfterBind)
            {
                m_writeTrack.Tracker->OnDescriptorWrite(m_writeTrack);
            }
#endif
            const WriteResult result = WriteBindings();
#if NORVES_FRAME_RESOURCE_WRITE_TRACKING
            if (m_writeTrack.Tracker && bUpdateAfterBind && result.Count > 0)
            {
                m_writeTrack.Tracker->OnDescriptorWrite(m_writeTrack, result.bUpdateAfterBindOnly);
            }
#endif
            return result.Count;
        };

        if (!m_borrowState)
        {
            (void)writeAndTrack();
            m_bNeedsUpdate = false;
            return;
        }

        // 借りたセット: pool の回収・確保と同じ排他の下で、回収されていなければ書き込む
#if NORVES_BUILD_DEVELOPMENT
        const uint64_t startNanoseconds = ReadDescriptorTimerNanoseconds();
#endif
        Thread::ScopedLock lock(m_borrowState->Mutex);
        if (m_borrowState->Epoch.Load() != m_borrowEpoch)
        {
            static Thread::Atomic<uint64_t> s_expiredWriteRejectCount{0};
            ++m_borrowState->Stats.ExpiredRejects;
            const uint64_t rejectCount = s_expiredWriteRejectCount.FetchAdd(1) + 1;
            if (ShouldLogRepeated(rejectCount))
            {
                NORVES_LOG_ERROR("FrameResource",
                                 "FRAME_RESOURCE_DESCRIPTOR_EXPIRED op=update borrowed_epoch=%llu current_epoch=%llu rejects=%llu",
                                 static_cast<unsigned long long>(m_borrowEpoch),
                                 static_cast<unsigned long long>(m_borrowState->Epoch.Load()),
                                 static_cast<unsigned long long>(rejectCount));
            }
            return;
        }
        const uint32_t writeCount = writeAndTrack();
        m_bNeedsUpdate = false;
        m_borrowState->Stats.Writes += writeCount;
#if NORVES_BUILD_DEVELOPMENT
        m_borrowState->Stats.WriteNanoseconds += ReadDescriptorTimerNanoseconds() - startNanoseconds;
#endif
    }

    bool VulkanDescriptorSet::IsExpired() const
    {
        return m_borrowState && m_borrowState->Epoch.Load() != m_borrowEpoch;
    }

    VulkanDescriptorSet::WriteResult VulkanDescriptorSet::WriteBindings()
    {
        VariableArray<vk::WriteDescriptorSet> descriptorWrites;
        VariableArray<vk::DescriptorBufferInfo> bufferInfos;
        VariableArray<vk::DescriptorImageInfo> imageInfos;
        VariableArray<vk::WriteDescriptorSetAccelerationStructureKHR> accelerationStructureInfos;
        VariableArray<vk::AccelerationStructureKHR> accelerationStructureHandles;
        struct WrittenSlot
        {
            DescriptorSlot* slot;
            const BindingInfo* input;
        };
        VariableArray<WrittenSlot> writtenSlots;

        // 記述子の書き込みに渡す要素のアドレスが変わらないよう、追加前に容量を確保する。
        bufferInfos.reserve(m_bindings.size());
        imageInfos.reserve(m_bindings.size() + m_arrayElementBindings.size());
        accelerationStructureInfos.reserve(m_bindings.size());
        accelerationStructureHandles.reserve(m_bindings.size());

        const bool bCompareWritten = m_layout->IsUpdateAfterBind();
        const auto requireBuffer = [](const BindingInfo& info)
        {
            auto vkBuffer = DynamicPointerCast<VulkanBuffer>(info.buffer);
            if (!vkBuffer)
            {
                throw std::runtime_error("無効なバッファです");
            }
            return vkBuffer;
        };
#if NORVES_FRAME_RESOURCE_WRITE_TRACKING
        m_trackedBufferReferences.clear();
        const auto trackBuffer = [&](VulkanBuffer* buffer, const BindingInfo& info)
        {
            m_trackedBufferReferences.push_back(TrackedBufferReference{
                buffer, info.offset, info.range == 0 || info.range == VK_WHOLE_SIZE ? ~0ull : info.range});
        };
        if (bCompareWritten)
        {
            // 書き込み候補かどうかにかかわらず、すべてのバッファ束縛を参照一覧に含める。
            for (const auto& entry : m_bindings)
            {
                const BindingInfo& info = entry.second;
                if (info.type == BindingInfo::ResourceType::Buffer)
                {
                    trackBuffer(requireBuffer(info).get(), info);
                }
            }
        }
#endif

        const auto appendWrite = [&](uint64_t key, const BindingInfo& info, bool bArrayElement, DescriptorSlot* slot)
        {
            TSharedPtr<VulkanBuffer> vkBuffer;
            TSharedPtr<VulkanTexture> vkTexture;
            TSharedPtr<VulkanSampler> vkSampler;
            if (bArrayElement)
            {
                vkTexture = DynamicPointerCast<VulkanTexture>(info.texture);
                vkSampler = DynamicPointerCast<VulkanSampler>(info.sampler);
                if (!vkTexture || !vkSampler)
                {
                    throw std::runtime_error("無効な配列テクスチャ要素です");
                }
            }
            else if (info.type == BindingInfo::ResourceType::Buffer)
            {
                vkBuffer = requireBuffer(info);
#if NORVES_FRAME_RESOURCE_WRITE_TRACKING
                if (!bCompareWritten)
                {
                    trackBuffer(vkBuffer.get(), info);
                }
#endif
            }

            const WrittenDescriptor* written = nullptr;
            if (slot && slot->written.bWritten && slot->written.type == info.type)
            {
                written = &slot->written;
            }

            vk::WriteDescriptorSet writeDesc{};
            writeDesc.dstSet = m_descriptorSet;
            writeDesc.dstBinding = static_cast<uint32_t>(key >> 32u);
            writeDesc.dstArrayElement = static_cast<uint32_t>(key);
            writeDesc.descriptorCount = 1;
            writeDesc.descriptorType = GetVkDescriptorType(writeDesc.dstBinding);

            if (vkBuffer)
            {
                vk::DescriptorBufferInfo bufferInfo;
                bufferInfo.buffer = vkBuffer->GetVkBuffer();
                bufferInfo.offset = info.offset;
                bufferInfo.range = info.range == 0 ? VK_WHOLE_SIZE : info.range;
                if (written && written->bufferInfo == bufferInfo)
                {
                    return;
                }

                bufferInfos.push_back(bufferInfo);
                writeDesc.pBufferInfo = &bufferInfos.back();
            }
            else if (info.type == BindingInfo::ResourceType::Texture)
            {
                if (!bArrayElement)
                {
                    vkTexture = DynamicPointerCast<VulkanTexture>(info.texture);
                    if (!vkTexture)
                    {
                        throw std::runtime_error("無効なテクスチャです");
                    }

                    // CombinedImageSampler では同じ束縛に設定されたサンプラーを使う。
                    vkSampler = DynamicPointerCast<VulkanSampler>(info.sampler);
                }

                vk::DescriptorImageInfo imageInfo;
                imageInfo.imageLayout = ResolveDescriptorImageLayout(
                    writeDesc.descriptorType,
                    vkTexture->GetVkImageLayout());
                imageInfo.imageView = !bArrayElement && info.mipLevel >= 0
                                          ? vkTexture->GetMipImageView(static_cast<uint32_t>(info.mipLevel))
                                          : vkTexture->GetVkImageView();
                imageInfo.sampler = vkSampler ? vkSampler->GetVkSampler() : vk::Sampler{};
                if (written && written->imageInfo == imageInfo)
                {
                    return;
                }

                imageInfos.push_back(imageInfo);
                writeDesc.pImageInfo = &imageInfos.back();
            }
            else if (info.type == BindingInfo::ResourceType::Sampler)
            {
                vkSampler = DynamicPointerCast<VulkanSampler>(info.sampler);
                if (!vkSampler)
                {
                    throw std::runtime_error("無効なサンプラーです");
                }

                vk::DescriptorImageInfo imageInfo;
                imageInfo.imageLayout = vk::ImageLayout::eUndefined;
                imageInfo.imageView = nullptr;
                imageInfo.sampler = vkSampler->GetVkSampler();
                if (written && written->imageInfo == imageInfo)
                {
                    return;
                }

                imageInfos.push_back(imageInfo);
                writeDesc.pImageInfo = &imageInfos.back();
            }
            else if (info.type == BindingInfo::ResourceType::AccelerationStructure)
            {
                auto vkAccelerationStructure =
                    DynamicPointerCast<VulkanAccelerationStructure>(info.accelerationStructure);
                if (!vkAccelerationStructure || !vkAccelerationStructure->GetVkAccelerationStructure())
                {
                    throw std::runtime_error("無効な加速構造です");
                }

                const auto handle = vkAccelerationStructure->GetVkAccelerationStructure();
                if (written && written->accelerationStructureHandle == handle)
                {
                    return;
                }

                accelerationStructureHandles.push_back(handle);
                vk::WriteDescriptorSetAccelerationStructureKHR accelerationStructureInfo{};
                accelerationStructureInfo.accelerationStructureCount = 1;
                accelerationStructureInfo.pAccelerationStructures = &accelerationStructureHandles.back();
                accelerationStructureInfos.push_back(accelerationStructureInfo);
                writeDesc.pNext = &accelerationStructureInfos.back();
            }

            descriptorWrites.push_back(writeDesc);
            if (slot)
            {
                writtenSlots.push_back(WrittenSlot{slot, &info});
            }
        };

        if (bCompareWritten)
        {
            for (auto& [key, slot] : m_descriptorSlots)
            {
                if (!slot.bPendingWrite)
                {
                    continue;
                }

                // 単独の束縛と配列要素 0 が重なる場合は、配列側の入力を採る。
                const auto arrayInput = m_arrayElementBindings.find(key);
                if (arrayInput != m_arrayElementBindings.end())
                {
                    appendWrite(key, arrayInput->second, true, &slot);
                }
                else
                {
                    const uint32_t binding = static_cast<uint32_t>(key >> 32u);
                    appendWrite(key, m_bindings.at(binding), false, &slot);
                }
            }
        }
        else
        {
            for (const auto& [binding, info] : m_bindings)
            {
                appendWrite(MakeDescriptorSlotKey(binding), info, false, nullptr);
            }
            for (const auto& [key, info] : m_arrayElementBindings)
            {
                appendWrite(key, info, true, nullptr);
            }
        }

        WriteResult result;
        result.Count = static_cast<uint32_t>(descriptorWrites.size());
        if (!descriptorWrites.empty())
        {
            m_device->GetVkDevice().updateDescriptorSets(
                result.Count,
                descriptorWrites.data(),
                0,
                nullptr);
        }

#if NORVES_FRAME_RESOURCE_WRITE_TRACKING
        result.bUpdateAfterBindOnly = bCompareWritten && result.Count > 0;
#endif
        // 準備中に例外が出た場合は保存値と設定の印が残り、次の Update で再び比較できる。
        for (size_t index = 0; index < writtenSlots.size(); ++index)
        {
            const auto& [slot, input] = writtenSlots[index];
            const vk::WriteDescriptorSet& writeDesc = descriptorWrites[index];
#if NORVES_FRAME_RESOURCE_WRITE_TRACKING
            if (result.bUpdateAfterBindOnly && !m_layout->IsUpdateAfterBindBinding(writeDesc.dstBinding))
            {
                result.bUpdateAfterBindOnly = false;
            }
#endif
            const auto* accelerationInfo =
                static_cast<const vk::WriteDescriptorSetAccelerationStructureKHR*>(writeDesc.pNext);
            slot->written = WrittenDescriptor{
                .bWritten = true,
                .type = input->type,
                .bufferInfo = writeDesc.pBufferInfo ? *writeDesc.pBufferInfo : vk::DescriptorBufferInfo{},
                .imageInfo = writeDesc.pImageInfo ? *writeDesc.pImageInfo : vk::DescriptorImageInfo{},
                .accelerationStructureHandle = accelerationInfo
                                                   ? *accelerationInfo->pAccelerationStructures
                                                   : vk::AccelerationStructureKHR{},
                .buffer = input->buffer,
                .texture = input->texture,
                .sampler = input->sampler,
                .accelerationStructure = input->accelerationStructure};
        }
        for (auto& entry : m_descriptorSlots)
        {
            entry.second.bPendingWrite = false;
        }

        return result;
    }

    vk::DescriptorSetLayout VulkanDescriptorSet::GetVkDescriptorSetLayout() const
    {
        return m_layout->GetVkDescriptorSetLayout();
    }

    vk::PipelineLayout VulkanDescriptorSet::GetVkPipelineLayout() const
    {
        return m_pipelineLayout;
    }

    void VulkanDescriptorSet::CreatePipelineLayout()
    {
        vk::PipelineLayoutCreateInfo pipelineLayoutInfo;

        vk::DescriptorSetLayout layout = m_layout->GetVkDescriptorSetLayout();
        pipelineLayoutInfo.setLayoutCount = 1;
        pipelineLayoutInfo.pSetLayouts = &layout;
        pipelineLayoutInfo.pushConstantRangeCount = 0;
        pipelineLayoutInfo.pPushConstantRanges = nullptr;

        auto result = m_device->GetVkDevice().createPipelineLayout(pipelineLayoutInfo);
        if (result.result != vk::Result::eSuccess)
        {
            throw std::runtime_error("パイプラインレイアウトの作成に失敗しました");
        }
        m_pipelineLayout = result.value;
    }

    vk::DescriptorType VulkanDescriptorSet::GetVkDescriptorType(uint32_t binding) const
    {
        for (const auto &bindingDesc : m_layout->GetBindings())
        {
            if (bindingDesc.binding == binding)
            {
                return m_layout->ToVkDescriptorType(bindingDesc.type);
            }
        }

        throw std::runtime_error("指定されたバインディングに対するディスクリプタタイプが見つかりません");
    }

    uint32_t VulkanDescriptorSet::GetDescriptorCount(uint32_t binding) const
    {
        for (const auto &bindingDesc : m_layout->GetBindings())
        {
            if (bindingDesc.binding == binding)
            {
                return bindingDesc.count;
            }
        }
        return 0u;
    }

    //===========================================================================================
    // VulkanFrameDescriptorAllocatorの実装
    //===========================================================================================

    VulkanFrameDescriptorAllocator::VulkanFrameDescriptorAllocator(
        TSharedPtr<VulkanDevice> device,
        const FrameDescriptorPoolCapacity &capacity)
        : m_device(device), m_capacity(capacity), m_state(MakeShared<VulkanFrameDescriptorPoolState>())
    {
        m_capacity.MaxSets = std::max(m_capacity.MaxSets, 1u);
    }

    VulkanFrameDescriptorAllocator::~VulkanFrameDescriptorAllocator()
    {
        Release();
    }

    bool VulkanFrameDescriptorAllocator::Fits(const PoolEntry &pool, const VulkanSharedDescriptorSetLayout &layout)
    {
        if (pool.RemainingSets == 0)
        {
            return false;
        }
        for (uint32_t typeIndex = 0; typeIndex < FrameDescriptorPoolTypeCount; ++typeIndex)
        {
            if (layout.GetRequiredCount(static_cast<FrameDescriptorPoolType>(typeIndex)) > pool.Remaining[typeIndex])
            {
                return false;
            }
        }
        return true;
    }

    bool VulkanFrameDescriptorAllocator::AddPoolLocked(
        const VulkanSharedDescriptorSetLayout &layout, PoolList &poolList, bool bUpdateAfterBind)
    {
        const bool bAccelerationStructure = m_device->GetCapabilities().RayTracing.bAccelerationStructure;
        PoolEntry entry;
        entry.MaxSets = m_capacity.MaxSets;
        entry.RemainingSets = entry.MaxSets;

        VariableArray<vk::DescriptorPoolSize> poolSizes;
        poolSizes.reserve(FrameDescriptorPoolTypeCount);
        for (uint32_t typeIndex = 0; typeIndex < FrameDescriptorPoolTypeCount; ++typeIndex)
        {
            const FrameDescriptorPoolType type = static_cast<FrameDescriptorPoolType>(typeIndex);
            // 容量を超える型を持つレイアウトは、そのレイアウトが入る大きさの pool にする
            const uint32_t count = std::max(GetCapacityCount(m_capacity, type), layout.GetRequiredCount(type));
            if (count == 0 || (type == FrameDescriptorPoolType::AccelerationStructure && !bAccelerationStructure))
            {
                continue;
            }
            entry.Capacity[typeIndex] = count;
            entry.Remaining[typeIndex] = count;
            vk::DescriptorPoolSize poolSize;
            poolSize.type = ToVkDescriptorType(type);
            poolSize.descriptorCount = count;
            poolSizes.push_back(poolSize);
        }
        if (poolSizes.empty())
        {
            return false;
        }

        vk::DescriptorPoolCreateInfo poolInfo;
        poolInfo.maxSets = entry.MaxSets;
        poolInfo.poolSizeCount = static_cast<uint32_t>(poolSizes.size());
        poolInfo.pPoolSizes = poolSizes.data();
        // セットを 1 つずつ解放しない（回収で pool ごと戻す）ので eFreeDescriptorSet は付けない
        if (bUpdateAfterBind)
        {
            poolInfo.flags = vk::DescriptorPoolCreateFlagBits::eUpdateAfterBind;
        }
        auto result = m_device->GetVkDevice().createDescriptorPool(poolInfo);
        if (result.result != vk::Result::eSuccess)
        {
            NORVES_LOG_ERROR("FrameResource",
                             "FRAME_RESOURCE_DESCRIPTOR_POOL_FAILED result=%d max_sets=%u",
                             static_cast<int32_t>(result.result),
                             entry.MaxSets);
            return false;
        }
        entry.Pool = result.value;
        poolList.Pools.push_back(entry);
        ++m_totalPoolsAdded;
        ++m_state->Stats.PoolsAdded;
        return true;
    }

    DescriptorSetPtr VulkanFrameDescriptorAllocator::Allocate(const DescriptorSetLayoutPtr &layout)
    {
#if NORVES_BUILD_DEVELOPMENT
        const uint64_t startNanoseconds = ReadDescriptorTimerNanoseconds();
#endif
        auto sharedLayout = DynamicPointerCast<VulkanSharedDescriptorSetLayout>(layout);
        Thread::ScopedLock lock(m_state->Mutex);
        if (!m_device || !sharedLayout || !sharedLayout->GetLayout() ||
            !sharedLayout->GetLayout()->GetVkDescriptorSetLayout())
        {
            ++m_state->Stats.Failures;
            NORVES_LOG_ERROR("FrameResource", "FRAME_RESOURCE_DESCRIPTOR_INVALID_LAYOUT");
            return nullptr;
        }

        const bool bUpdateAfterBind = sharedLayout->IsUpdateAfterBind();
        PoolList &poolList = bUpdateAfterBind ? m_updateAfterBindPools : m_regularPools;
        auto &pools = poolList.Pools;
        size_t &currentPool = poolList.CurrentPool;

        // 今の pool から前へ進み、入る pool を探す。どれにも入らなければ pool を足す
        while (currentPool < pools.size() && !Fits(pools[currentPool], *sharedLayout))
        {
            ++currentPool;
        }
        if (currentPool >= pools.size())
        {
            if (!AddPoolLocked(*sharedLayout, poolList, bUpdateAfterBind))
            {
                ++m_state->Stats.Failures;
                return nullptr;
            }
            currentPool = pools.size() - 1;
            if (!Fits(pools[currentPool], *sharedLayout))
            {
                // デバイスに無い型（加速構造など）を求めるレイアウトは、足した pool にも入らない
                ++m_state->Stats.Failures;
                NORVES_LOG_ERROR("FrameResource", "FRAME_RESOURCE_DESCRIPTOR_UNSUPPORTED_LAYOUT");
                return nullptr;
            }
        }

        PoolEntry &pool = pools[currentPool];
        vk::DescriptorSetLayout layoutHandle = sharedLayout->GetLayout()->GetVkDescriptorSetLayout();
        vk::DescriptorSetAllocateInfo allocInfo;
        allocInfo.descriptorPool = pool.Pool;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &layoutHandle;
        vk::DescriptorSet descriptorSet;
        const vk::Result result = m_device->GetVkDevice().allocateDescriptorSets(&allocInfo, &descriptorSet);
        if (result != vk::Result::eSuccess)
        {
            // 残りは数えているので本来は起きない。この pool は使い切ったとして次へ進む
            pool.RemainingSets = 0;
            ++m_state->Stats.Failures;
            NORVES_LOG_ERROR("FrameResource",
                             "FRAME_RESOURCE_DESCRIPTOR_ALLOCATE_FAILED result=%d pool=%llu",
                             static_cast<int32_t>(result),
                             static_cast<unsigned long long>(currentPool));
            return nullptr;
        }
        --pool.RemainingSets;
        for (uint32_t typeIndex = 0; typeIndex < FrameDescriptorPoolTypeCount; ++typeIndex)
        {
            pool.Remaining[typeIndex] -= sharedLayout->GetRequiredCount(static_cast<FrameDescriptorPoolType>(typeIndex));
        }

        auto descriptorSetObject = MakeShared<VulkanDescriptorSet>(
            m_device, sharedLayout->GetLayout(), descriptorSet, m_state, m_state->Epoch.Load());
        ++m_state->Stats.Allocations;
#if NORVES_BUILD_DEVELOPMENT
        m_state->Stats.AllocateNanoseconds += ReadDescriptorTimerNanoseconds() - startNanoseconds;
#endif
        return StaticPointerCast<IDescriptorSet>(descriptorSetObject);
    }

    void VulkanFrameDescriptorAllocator::Reset()
    {
        Thread::ScopedLock lock(m_state->Mutex);
        // 前に借りたセットを使えなくしてから、pool をまとめて戻す
        m_state->Epoch.FetchAdd(1);
        PoolList *poolLists[] = {&m_regularPools, &m_updateAfterBindPools};
        for (PoolList *poolList : poolLists)
        {
            for (PoolEntry &pool : poolList->Pools)
            {
                m_device->GetVkDevice().resetDescriptorPool(pool.Pool, {});
                pool.RemainingSets = pool.MaxSets;
                for (uint32_t typeIndex = 0; typeIndex < FrameDescriptorPoolTypeCount; ++typeIndex)
                {
                    pool.Remaining[typeIndex] = pool.Capacity[typeIndex];
                }
            }
            poolList->CurrentPool = 0;
        }
        m_state->Stats = {};
    }

    void VulkanFrameDescriptorAllocator::ReleasePoolsLocked()
    {
        m_state->Epoch.FetchAdd(1);
        PoolList *poolLists[] = {&m_regularPools, &m_updateAfterBindPools};
        for (PoolList *poolList : poolLists)
        {
            for (const PoolEntry &pool : poolList->Pools)
            {
                // 前の提出が使っているかもしれないので、提出の完了まで破棄を遅らせる（確保したセットも一緒に戻る）
                m_device->DeferDestroy(pool.Pool);
            }
            poolList->Pools.clear();
            poolList->CurrentPool = 0;
        }
        m_state->Stats = {};
    }

    void VulkanFrameDescriptorAllocator::Release()
    {
        if (!m_device || !m_state)
        {
            return;
        }
        Thread::ScopedLock lock(m_state->Mutex);
        ReleasePoolsLocked();
    }

    FrameDescriptorStats VulkanFrameDescriptorAllocator::GetFrameStats() const
    {
        Thread::ScopedLock lock(m_state->Mutex);
        return m_state->Stats;
    }

    uint32_t VulkanFrameDescriptorAllocator::GetPoolCount() const
    {
        Thread::ScopedLock lock(m_state->Mutex);
        return static_cast<uint32_t>(m_regularPools.Pools.size() + m_updateAfterBindPools.Pools.size());
    }

    uint64_t VulkanFrameDescriptorAllocator::GetTotalPoolsAdded() const
    {
        Thread::ScopedLock lock(m_state->Mutex);
        return m_totalPoolsAdded;
    }

} // namespace NorvesLib::RHI::Vulkan
