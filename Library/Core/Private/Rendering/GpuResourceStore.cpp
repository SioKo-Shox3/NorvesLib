#include "Rendering/GpuResourceStore.h"

#include "Rendering/GpuRetireQueue.h"

#include "RHI/FormatInfo.h"
#include "RHI/IBuffer.h"
#include "RHI/ICommandList.h"
#include "RHI/IDevice.h"
#include "RHI/IGPUResourceAllocator.h"
#include "RHI/IShader.h"
#include "RHI/ISampler.h"
#include "RHI/ITexture.h"
#include "RHI/RHIErrors.h"
#include "Logging/LogMacros.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <exception>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    RHI::Format ToRHITextureFormat(TextureCreateInfo::Format format)
    {
        switch (format)
        {
        case TextureCreateInfo::Format::RGBA8_UNORM:
            return RHI::Format::R8G8B8A8_UNORM;
        case TextureCreateInfo::Format::RGBA8_SRGB:
            return RHI::Format::R8G8B8A8_SRGB;
        case TextureCreateInfo::Format::RGBA16_FLOAT:
            return RHI::Format::R16G16B16A16_FLOAT;
        case TextureCreateInfo::Format::RGBA32_FLOAT:
            return RHI::Format::R32G32B32A32_FLOAT;
        case TextureCreateInfo::Format::R8_UNORM:
            return RHI::Format::R8_UNORM;
        case TextureCreateInfo::Format::RG8_UNORM:
            return RHI::Format::R8G8_UNORM;
        case TextureCreateInfo::Format::D24_S8:
            return RHI::Format::D24_UNORM_S8_UINT;
        case TextureCreateInfo::Format::D32_FLOAT:
            return RHI::Format::D32_FLOAT;
        case TextureCreateInfo::Format::R16_UNORM:
            return RHI::Format::R16_UNORM;
        case TextureCreateInfo::Format::BC1_UNORM:
            return RHI::Format::BC1_UNORM;
        case TextureCreateInfo::Format::BC1_SRGB:
            return RHI::Format::BC1_SRGB;
        case TextureCreateInfo::Format::BC4_UNORM:
            return RHI::Format::BC4_UNORM;
        case TextureCreateInfo::Format::BC5_UNORM:
            return RHI::Format::BC5_UNORM;
        case TextureCreateInfo::Format::BC7_UNORM:
            return RHI::Format::BC7_UNORM;
        case TextureCreateInfo::Format::BC7_SRGB:
            return RHI::Format::BC7_SRGB;
        case TextureCreateInfo::Format::R16G16_UNORM:
            return RHI::Format::R16G16_UNORM;
        case TextureCreateInfo::Format::R10G10B10A2_UNORM:
            return RHI::Format::R10G10B10A2_UNORM;
        case TextureCreateInfo::Format::R11G11B10_FLOAT:
            return RHI::Format::R11G11B10_FLOAT;
        case TextureCreateInfo::Format::BC3_UNORM:
            return RHI::Format::BC3_UNORM;
        case TextureCreateInfo::Format::BC3_SRGB:
            return RHI::Format::BC3_SRGB;
        case TextureCreateInfo::Format::BC6H_UFLOAT:
            return RHI::Format::BC6H_UFLOAT;
        default:
            assert(false && "未対応のテクスチャ形式です");
            return RHI::Format::R8G8B8A8_UNORM;
        }
    }

    namespace
    {
        using StoreClock = std::chrono::steady_clock;

        StoreClock::time_point StoreNow()
        {
            return StoreClock::now();
        }

        double StoreElapsedMs(StoreClock::time_point startTime)
        {
            return std::chrono::duration<double, std::milli>(StoreClock::now() - startTime).count();
        }

        RHI::ResourceUsage ToRHIResourceUsage(BufferCreateInfo::Usage usageType)
        {
            switch (usageType)
            {
            case BufferCreateInfo::Usage::Vertex:
                return RHI::ResourceUsage::VertexBuffer;
            case BufferCreateInfo::Usage::Index:
                return RHI::ResourceUsage::IndexBuffer;
            case BufferCreateInfo::Usage::Constant:
                return RHI::ResourceUsage::ConstantBuffer;
            case BufferCreateInfo::Usage::Structured:
                return RHI::ResourceUsage::ShaderRead;
            case BufferCreateInfo::Usage::Storage:
                return RHI::ResourceUsage::ShaderRead | RHI::ResourceUsage::ShaderWrite;
            default:
                return RHI::ResourceUsage::VertexBuffer;
            }
        }

        // RHI テクスチャの実際の形式・ミップ数・配列数から確保量を数える。
        // sparse のテクスチャは作成時に何も結ばないので 0（結んだ量は GetStats が実行時に読む）。
        size_t EstimateRHITextureBytes(const RHI::ITexture &texture)
        {
            if (texture.IsSparse())
            {
                return 0;
            }

            RHI::TextureDesc desc;
            desc.Width = texture.GetWidth();
            desc.Height = texture.GetHeight();
            desc.Depth = texture.GetDepth();
            desc.MipLevels = texture.GetMipLevels();
            desc.ArraySize = texture.GetArraySize();
            desc.TextureFormat = texture.GetFormat();
            return RHI::EstimateTextureSize(desc);
        }

        // 初期データが全ミップを詰めた塊として渡されるか（BC は実行時にミップを作れないので常にそう）
        bool HasPackedMipChain(const TextureCreateInfo &createInfo)
        {
            return createInfo.bInitialDataHasAllMips ||
                   RHI::IsBlockCompressedFormat(ToRHITextureFormat(createInfo.PixelFormat));
        }

        bool NeedsMipGeneration(const TextureCreateInfo &createInfo, uint32_t mipLevels)
        {
            return mipLevels > 1 && !HasPackedMipChain(createInfo) && !createInfo.bSparse;
        }

        // ミップ0から順に詰めた初期データを、ミップごとのコピー領域でテクスチャへ上げる。
        // 1ミップの大きさは形式のブロック単位（端は切り上げ）で数え、各ミップは詰めたまま続く。
        bool UploadPackedMipChain(RHI::ITexture &texture,
                                  const TextureCreateInfo &createInfo,
                                  const void *data,
                                  size_t dataSize)
        {
            if (createInfo.ArraySize != 1 || createInfo.Depth != 1)
            {
                NORVES_LOG_ERROR("RenderResources",
                                 "全ミップの初期データは配列・3Dテクスチャに未対応です: texture=%s",
                                 createInfo.DebugName.c_str());
                return false;
            }

            const RHI::FormatBlockInfo block = RHI::GetFormatBlockInfo(texture.GetFormat());
            const uint32_t mipLevels = texture.GetMipLevels();

            // 足りないデータを途中まで上げないよう、先に必要量を数える
            size_t required = 0;
            uint32_t width = texture.GetWidth();
            uint32_t height = texture.GetHeight();
            for (uint32_t mip = 0; mip < mipLevels; ++mip)
            {
                const size_t blocksX = (static_cast<size_t>(width) + block.BlockWidth - 1) / block.BlockWidth;
                const size_t blocksY = (static_cast<size_t>(height) + block.BlockHeight - 1) / block.BlockHeight;
                required += blocksX * blocksY * block.BlockBytes;
                width = std::max(1u, width / 2);
                height = std::max(1u, height / 2);
            }
            if (dataSize < required)
            {
                NORVES_LOG_ERROR("RenderResources",
                                 "全ミップの初期データが足りません: texture=%s 必要=%zu 渡された量=%zu",
                                 createInfo.DebugName.c_str(), required, dataSize);
                return false;
            }

            const uint8_t *cursor = static_cast<const uint8_t *>(data);
            width = texture.GetWidth();
            height = texture.GetHeight();
            try
            {
                for (uint32_t mip = 0; mip < mipLevels; ++mip)
                {
                    const uint32_t blocksX = (width + block.BlockWidth - 1) / block.BlockWidth;
                    const uint32_t blocksY = (height + block.BlockHeight - 1) / block.BlockHeight;
                    const uint32_t rowPitch = blocksX * block.BlockBytes;
                    const uint32_t slicePitch = rowPitch * blocksY;
                    texture.Update(cursor, rowPitch, slicePitch, mip, 0);
                    cursor += slicePitch;
                    width = std::max(1u, width / 2);
                    height = std::max(1u, height / 2);
                }
            }
            catch (const RHI::DeviceLostError &)
            {
                throw;
            }
            catch (const std::exception &exception)
            {
                NORVES_LOG_ERROR("RenderResources",
                                 "ミップごとのアップロードに失敗しました: texture=%s %s",
                                 createInfo.DebugName.c_str(), exception.what());
                return false;
            }
            return true;
        }

        uint32_t GetTextureBytesPerPixel(TextureCreateInfo::Format format)
        {
            return static_cast<uint32_t>(RHI::GetFormatBytesPerPixel(ToRHITextureFormat(format)));
        }
    }

    GpuResourceStore::GpuResourceStore(Container::TSharedPtr<RHI::IDevice> device,
                                       Thread::Atomic<uint64_t> &nextHandleId)
        : m_Device(std::move(device)),
          m_NextHandleId(nextHandleId)
    {
    }

    GpuResourceStore::~GpuResourceStore() = default;

    BufferHandle GpuResourceStore::CreateBuffer(const BufferCreateInfo &createInfo)
    {
        if (!m_Device)
        {
            return BufferHandle::Invalid();
        }

        RHI::BufferDesc desc(
            static_cast<uint64_t>(createInfo.Size),
            ToRHIResourceUsage(createInfo.UsageType),
            createInfo.bHostVisible,
            createInfo.DebugName.c_str());

        auto buffer = m_Device->CreateBuffer(desc);
        if (!buffer)
        {
            return BufferHandle::Invalid();
        }

        auto handle = AllocateHandle<BufferHandle>();

        BufferResourceData data;
        data.RHIBuffer = buffer;
        data.Size = createInfo.Size;
        data.Usage = createInfo.UsageType;
        data.RefCount = 1;
        data.DebugName = createInfo.DebugName;

        Thread::ScopedLock lock(m_Mutex);
        m_Buffers[handle.Id] = std::move(data);

        return handle;
    }

    BufferHandle GpuResourceStore::CreateBuffer(const BufferCreateInfo &createInfo,
                                                const void *data,
                                                size_t dataSize)
    {
        auto handle = CreateBuffer(createInfo);
        if (handle.IsValid() && data && dataSize > 0)
        {
            UpdateBuffer(handle, data, dataSize);
        }
        return handle;
    }

    bool GpuResourceStore::UpdateBuffer(BufferHandle handle,
                                        const void *data,
                                        size_t dataSize,
                                        size_t offset)
    {
        (void)offset;

        if (!handle.IsValid() || !data)
        {
            return false;
        }

        Thread::ScopedLock lock(m_Mutex);
        auto it = m_Buffers.find(handle.Id);
        if (it == m_Buffers.end() || !it->second.RHIBuffer)
        {
            return false;
        }

        it->second.RHIBuffer->Update(data, dataSize);
        return true;
    }

    void GpuResourceStore::ReleaseBuffer(BufferHandle handle)
    {
        if (!handle.IsValid())
        {
            return;
        }

        // 外した RHI バッファは、GPU が使い終わるまでキューが保持する（ストアのロックの外で渡す）。
        RHI::BufferPtr released;
        {
            Thread::ScopedLock lock(m_Mutex);
            auto it = m_Buffers.find(handle.Id);
            if (it == m_Buffers.end())
            {
                return;
            }
            released = std::move(it->second.RHIBuffer);
            m_Buffers.erase(it);
        }

        if (m_pRetireQueue)
        {
            m_pRetireQueue->Retire(std::move(released));
        }
    }

    void GpuResourceStore::SetRetireQueue(GpuRetireQueue *retireQueue)
    {
        m_pRetireQueue = retireQueue;
    }

    TextureHandle GpuResourceStore::CreateTexture(const TextureCreateInfo &createInfo)
    {
        if (!m_Device)
        {
            return TextureHandle::Invalid();
        }

        uint32_t mipLevels = std::max(1u, createInfo.MipLevels);

        RHI::TextureDesc desc;
        desc.Width = createInfo.Width;
        desc.Height = createInfo.Height;
        desc.Depth = createInfo.Depth;
        desc.ArraySize = createInfo.ArraySize;
        desc.TextureFormat = ToRHITextureFormat(createInfo.PixelFormat);

        if (NeedsMipGeneration(createInfo, mipLevels) &&
            !m_Device->IsFormatSupported(desc.TextureFormat, RHI::FormatUsage::LinearMipGeneration))
        {
            NORVES_LOG_WARNING("RenderResources",
                               "線形ブリットによるミップ生成に非対応のため1段で作成します: texture=%s format=%d mipLevels=%u",
                               createInfo.DebugName.c_str(), static_cast<int>(desc.TextureFormat), mipLevels);
            mipLevels = 1;
        }
        desc.MipLevels = mipLevels;

        if (createInfo.bSparse)
        {
            // 対応しない GPU・用途では作らない（全常駐で作る逃げ道は呼び出し側が選ぶ）
            const RHI::SparseCapabilities &sparse = m_Device->GetCapabilities().Sparse;
            const RHI::SparseFormatProperties *sparseFormat = sparse.FindFormat(desc.TextureFormat);
            if (!sparse.bSparseBinding || !sparse.bResidencyImage2D)
            {
                NORVES_LOG_ERROR("RenderResources",
                                 "sparseテクスチャを作れません: デバイスが sparse に対応していません texture=%s",
                                 createInfo.DebugName.c_str());
                return TextureHandle::Invalid();
            }
            if (sparseFormat == nullptr || !sparseFormat->bSupported || !sparseFormat->bStandardBlockShape)
            {
                NORVES_LOG_ERROR("RenderResources",
                                 "sparseテクスチャを作れません: この形式は標準ブロック形状の sparse に対応していません texture=%s",
                                 createInfo.DebugName.c_str());
                return TextureHandle::Invalid();
            }
            if (createInfo.bRenderTarget || createInfo.bDepthStencil || createInfo.ArraySize != 1 ||
                createInfo.Type != TextureType::Texture2D)
            {
                NORVES_LOG_ERROR("RenderResources",
                                 "sparseテクスチャは配列1枚の2Dの色テクスチャだけ作れます: texture=%s",
                                 createInfo.DebugName.c_str());
                return TextureHandle::Invalid();
            }
            desc.bSparse = true;
        }

        // BC に対応しないデバイスでは作らない（CPU で展開する逃げ道は作らない）
        if (RHI::IsBlockCompressedFormat(desc.TextureFormat))
        {
            if (!m_Device->GetCapabilities().bTextureCompressionBC)
            {
                NORVES_LOG_ERROR("RenderResources",
                                 "BCテクスチャを作れません: デバイスが textureCompressionBC に対応していません texture=%s",
                                 createInfo.DebugName.c_str());
                return TextureHandle::Invalid();
            }
            if (createInfo.bRenderTarget || createInfo.bDepthStencil)
            {
                NORVES_LOG_ERROR("RenderResources",
                                 "BCテクスチャはレンダーターゲット・深度にできません: texture=%s",
                                 createInfo.DebugName.c_str());
                return TextureHandle::Invalid();
            }
        }

        desc.Usage = RHI::ResourceUsage::ShaderRead | RHI::ResourceUsage::TransferDst;
        // ミップ生成（ブリット）で元のミップを読むときだけ転送元が要る。全ミップを渡すテクスチャは生成しない。
        // sparse は全ミップをタイル単位の書き込みで作るので、ミップ生成もしない。
        if (NeedsMipGeneration(createInfo, mipLevels))
        {
            desc.Usage = desc.Usage | RHI::ResourceUsage::TransferSrc;
        }
        desc.DebugName = createInfo.DebugName.c_str();

        if (createInfo.bRenderTarget)
        {
            desc.Usage = desc.Usage | RHI::ResourceUsage::RenderTarget;
        }
        if (createInfo.bDepthStencil)
        {
            desc.Usage = desc.Usage | RHI::ResourceUsage::DepthStencil;
        }

        auto rhiTexture = m_Device->CreateTexture(desc);
        if (!rhiTexture)
        {
            NORVES_LOG_ERROR("RenderResources", "Failed to create texture");
            return TextureHandle::Invalid();
        }

        auto handle = AllocateHandle<TextureHandle>();

        TextureResourceData data;
        data.RHITexture = rhiTexture;
        data.Width = createInfo.Width;
        data.Height = createInfo.Height;
        data.Format = createInfo.PixelFormat;
        data.Bytes = EstimateRHITextureBytes(*data.RHITexture);
        data.RefCount = 1;
        data.DebugName = createInfo.DebugName;

        Thread::ScopedLock lock(m_Mutex);
        m_Textures[handle.Id] = std::move(data);

        return handle;
    }

    TextureHandle GpuResourceStore::CreateTexture(const TextureCreateInfo &createInfo,
                                                  const void *data,
                                                  size_t dataSize)
    {
        // sparse は Update で中身を作れない。初期データは渡せない。
        if (createInfo.bSparse && data && dataSize > 0)
        {
            NORVES_LOG_ERROR("RenderResources",
                             "sparseテクスチャに初期データは渡せません（タイル単位で書き込みます）: texture=%s",
                             createInfo.DebugName.c_str());
            return TextureHandle::Invalid();
        }

        auto handle = CreateTexture(createInfo);
        if (handle.IsValid() && data && dataSize > 0)
        {
            const TextureUploadResult result = UploadTextureData(handle, createInfo, data, dataSize);
            // 全ミップを渡すテクスチャは、上げきれていない中身を描かせない
            if (HasPackedMipChain(createInfo) && !result.bUploadSucceeded)
            {
                ReleaseTexture(handle);
                return TextureHandle::Invalid();
            }
        }
        return handle;
    }

    GpuResourceStore::TextureUploadResult GpuResourceStore::UploadTextureData(
        TextureHandle handle,
        const TextureCreateInfo &createInfo,
        const void *data,
        size_t dataSize)
    {
        TextureUploadResult result;
        if (!handle.IsValid() || !data || dataSize == 0)
        {
            return result;
        }

        Thread::ScopedLock lock(m_Mutex);
        auto it = m_Textures.find(handle.Id);
        if (it == m_Textures.end() || !it->second.RHITexture)
        {
            return result;
        }

        result.bTextureFound = true;

        if (HasPackedMipChain(createInfo))
        {
            auto uploadStartTime = StoreNow();
            result.bUploadAttempted = true;
            result.bUploadSucceeded = UploadPackedMipChain(*it->second.RHITexture, createInfo, data, dataSize);
            result.UploadMs = StoreElapsedMs(uploadStartTime);
            return result;
        }

        uint32_t bytesPerPixel = GetTextureBytesPerPixel(createInfo.PixelFormat);
        uint32_t rowPitch = createInfo.Width * bytesPerPixel;
        uint32_t slicePitch = rowPitch * createInfo.Height;

        auto uploadStartTime = StoreNow();
        it->second.RHITexture->Update(data, rowPitch, slicePitch);
        result.UploadMs = StoreElapsedMs(uploadStartTime);
        result.bUploadAttempted = true;
        result.bUploadSucceeded = true;

        if (NeedsMipGeneration(createInfo, it->second.RHITexture->GetMipLevels()))
        {
            auto mipgenStartTime = StoreNow();
            if (m_Device &&
                !m_Device->IsFormatSupported(it->second.RHITexture->GetFormat(), RHI::FormatUsage::LinearMipGeneration))
            {
                result.bMipgenSuccess = false;
                NORVES_LOG_ERROR("RenderResources",
                                 "線形ブリットによるミップ生成に対応していません: texture=%s format=%d",
                                 createInfo.DebugName.c_str(), static_cast<int>(it->second.RHITexture->GetFormat()));
            }
            else
            {
                auto commandList = m_Device ? m_Device->CreateCommandList() : nullptr;
                if (!commandList)
                {
                    result.bMipgenSuccess = false;
                    NORVES_LOG_ERROR("RenderResources", "ミップ生成用のコマンドリストを作成できませんでした");
                }
                else
                {
                    commandList->Begin();
                    commandList->GenerateMipmaps(it->second.RHITexture);
                    commandList->End();
                    commandList->Submit(true);
                }
            }
            result.MipgenMs = StoreElapsedMs(mipgenStartTime);
        }

        return result;
    }

    TextureHandle GpuResourceStore::RegisterUploadedTexture(
        Container::TSharedPtr<RHI::ITexture> rhiTexture,
        const TextureCreateInfo &createInfo)
    {
        if (!rhiTexture)
        {
            return TextureHandle::Invalid();
        }

        auto handle = AllocateHandle<TextureHandle>();

        TextureResourceData data;
        data.RHITexture = std::move(rhiTexture);
        data.Width = createInfo.Width;
        data.Height = createInfo.Height;
        data.Format = createInfo.PixelFormat;
        data.Bytes = EstimateRHITextureBytes(*data.RHITexture);
        data.RefCount = 1;
        data.DebugName = createInfo.DebugName;

        Thread::ScopedLock lock(m_Mutex);
        m_Textures[handle.Id] = std::move(data);
        return handle;
    }

    TextureHandle GpuResourceStore::RegisterExternalTexture(
        Container::TSharedPtr<RHI::ITexture> rhiTexture,
        const Container::String &debugName)
    {
        if (!rhiTexture)
        {
            return TextureHandle::Invalid();
        }

        auto handle = AllocateHandle<TextureHandle>();

        TextureResourceData data;
        data.RHITexture = std::move(rhiTexture);
        data.Width = 0;
        data.Height = 0;
        data.Format = TextureCreateInfo::Format::RGBA8_UNORM;
        data.RefCount = 1;
        data.DebugName = debugName;

        Thread::ScopedLock lock(m_Mutex);
        m_Textures[handle.Id] = std::move(data);

        NORVES_LOG_DEBUG("RenderResources", "External texture registered: %s (handle=%llu)",
                         debugName.c_str(), handle.Id);

        return handle;
    }

    void GpuResourceStore::ReleaseTexture(TextureHandle handle)
    {
        if (!handle.IsValid())
        {
            return;
        }

        // 外した RHI テクスチャは、GPU が使い終わるまでキューが保持する（ストアのロックの外で渡す）。
        RHI::TexturePtr released;
        {
            Thread::ScopedLock lock(m_Mutex);
            auto it = m_Textures.find(handle.Id);
            if (it == m_Textures.end())
            {
                return;
            }
            released = std::move(it->second.RHITexture);
            m_Textures.erase(it);
        }

        if (m_pRetireQueue)
        {
            m_pRetireQueue->Retire(std::move(released));
        }
    }

    SamplerHandle GpuResourceStore::GetDefaultSampler()
    {
        Thread::ScopedLock lock(m_Mutex);
        if (m_DefaultSampler.IsValid())
        {
            return m_DefaultSampler;
        }

        if (!m_Device)
        {
            return SamplerHandle::Invalid();
        }

        RHI::SamplerDesc desc;
        desc.filterMin = RHI::FilterMode::Anisotropic;
        desc.filterMag = RHI::FilterMode::Anisotropic;
        desc.filterMip = RHI::FilterMode::Anisotropic;
        desc.addressU = RHI::TextureAddressMode::Wrap;
        desc.addressV = RHI::TextureAddressMode::Wrap;
        desc.addressW = RHI::TextureAddressMode::Wrap;
        desc.maxAnisotropy = 4;

        auto rhiSampler = m_Device->CreateSampler(desc);
        if (!rhiSampler)
        {
            NORVES_LOG_ERROR("RenderResources", "Failed to create default sampler");
            return SamplerHandle::Invalid();
        }

        m_DefaultSampler = AllocateHandle<SamplerHandle>();

        SamplerResourceData data;
        data.RHISampler = rhiSampler;
        data.RefCount = 1;
        data.DebugName = "DefaultSampler";

        m_Samplers[m_DefaultSampler.Id] = std::move(data);

        return m_DefaultSampler;
    }

    SamplerHandle GpuResourceStore::GetPointSampler()
    {
        Thread::ScopedLock lock(m_Mutex);
        if (m_PointSampler.IsValid())
        {
            return m_PointSampler;
        }

        if (!m_Device)
        {
            return SamplerHandle::Invalid();
        }

        RHI::SamplerDesc desc;
        desc.filterMin = RHI::FilterMode::Point;
        desc.filterMag = RHI::FilterMode::Point;
        desc.filterMip = RHI::FilterMode::Point;
        desc.addressU = RHI::TextureAddressMode::Clamp;
        desc.addressV = RHI::TextureAddressMode::Clamp;
        desc.addressW = RHI::TextureAddressMode::Clamp;

        auto rhiSampler = m_Device->CreateSampler(desc);
        if (!rhiSampler)
        {
            NORVES_LOG_ERROR("RenderResources", "Failed to create point sampler");
            return SamplerHandle::Invalid();
        }

        m_PointSampler = AllocateHandle<SamplerHandle>();

        SamplerResourceData data;
        data.RHISampler = rhiSampler;
        data.RefCount = 1;
        data.DebugName = "PointSampler";

        m_Samplers[m_PointSampler.Id] = std::move(data);

        return m_PointSampler;
    }

    void GpuResourceStore::ReleaseSampler(SamplerHandle handle)
    {
        if (!handle.IsValid())
        {
            return;
        }

        Thread::ScopedLock lock(m_Mutex);
        m_Samplers.erase(handle.Id);
    }

    ShaderHandle GpuResourceStore::CreateShader(const ShaderCreateInfo &createInfo)
    {
        (void)createInfo;
        return ShaderHandle::Invalid();
    }

    ShaderHandle GpuResourceStore::LoadShader(const Container::String &path, ShaderStage stage)
    {
        (void)path;
        (void)stage;
        return ShaderHandle::Invalid();
    }

    void GpuResourceStore::ReleaseShader(ShaderHandle handle)
    {
        if (!handle.IsValid())
        {
            return;
        }

        Thread::ScopedLock lock(m_Mutex);
        m_Shaders.erase(handle.Id);
    }

    VertexLayoutHandle GpuResourceStore::RegisterVertexLayout(const VertexLayout &layout)
    {
        auto handle = AllocateHandle<VertexLayoutHandle>();
        Thread::ScopedLock lock(m_Mutex);
        m_VertexLayouts[handle.Id] = layout;
        return handle;
    }

    const VertexLayout *GpuResourceStore::GetVertexLayout(VertexLayoutHandle handle) const
    {
        Thread::ScopedLock lock(m_Mutex);
        auto it = m_VertexLayouts.find(handle.Id);
        if (it != m_VertexLayouts.end())
        {
            return &it->second;
        }
        return nullptr;
    }

    RHI::IBuffer *GpuResourceStore::GetRHIBuffer(BufferHandle handle) const
    {
        Thread::ScopedLock lock(m_Mutex);
        auto it = m_Buffers.find(handle.Id);
        if (it != m_Buffers.end())
        {
            return it->second.RHIBuffer.get();
        }
        return nullptr;
    }

    RHI::ITexture *GpuResourceStore::GetRHITexture(TextureHandle handle) const
    {
        Thread::ScopedLock lock(m_Mutex);
        auto it = m_Textures.find(handle.Id);
        if (it != m_Textures.end())
        {
            return it->second.RHITexture.get();
        }
        return nullptr;
    }

    Container::TSharedPtr<RHI::ITexture> GpuResourceStore::GetRHITexturePtr(TextureHandle handle) const
    {
        Thread::ScopedLock lock(m_Mutex);
        auto it = m_Textures.find(handle.Id);
        if (it != m_Textures.end())
        {
            return it->second.RHITexture;
        }
        return nullptr;
    }

    RHI::IShader *GpuResourceStore::GetRHIShader(ShaderHandle handle) const
    {
        Thread::ScopedLock lock(m_Mutex);
        auto it = m_Shaders.find(handle.Id);
        if (it != m_Shaders.end())
        {
            return it->second.RHIShader.get();
        }
        return nullptr;
    }

    void GpuResourceStore::Clear()
    {
        Thread::ScopedLock lock(m_Mutex);
        m_Buffers.clear();
        m_Textures.clear();
        m_Samplers.clear();
        m_Shaders.clear();
        m_Pipelines.clear();
        m_VertexLayouts.clear();
        m_DefaultSampler = SamplerHandle::Invalid();
        m_PointSampler = SamplerHandle::Invalid();
    }

    ResourceStats GpuResourceStore::GetResourceStats() const
    {
        Thread::ScopedLock lock(m_Mutex);

        ResourceStats stats;
        stats.BufferCount = static_cast<uint32_t>(m_Buffers.size());
        stats.TextureCount = static_cast<uint32_t>(m_Textures.size());
        stats.ShaderCount = static_cast<uint32_t>(m_Shaders.size());
        stats.SamplerCount = static_cast<uint32_t>(m_Samplers.size());

        for (const auto &[id, data] : m_Buffers)
        {
            (void)id;
            stats.TotalBufferMemory += data.Size;
        }

        for (const auto &[id, data] : m_Textures)
        {
            (void)id;
            // sparse のテクスチャは、いま結んでいる物理メモリの量で数える。
            if (data.RHITexture && data.RHITexture->IsSparse())
            {
                stats.TextureBytes += static_cast<size_t>(data.RHITexture->GetSparseBoundBytes());
                continue;
            }
            stats.TextureBytes += data.Bytes;
        }
        stats.TotalTextureMemory = stats.TextureBytes;

        return stats;
    }
}
