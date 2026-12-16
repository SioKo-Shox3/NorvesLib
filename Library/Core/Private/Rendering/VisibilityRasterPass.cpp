#include "Rendering/VisibilityRasterPass.h"

#include "Logging/LogMacros.h"
#include "RHI/DeviceCapabilities.h"
#include "RHI/IBuffer.h"
#include "RHI/ICommandList.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/IDevice.h"
#include "RHI/IFramebuffer.h"
#include "RHI/IPipeline.h"
#include "RHI/ISampler.h"
#include "RHI/ITexture.h"
#include "Rendering/CameraViewConstants.h"
#include "Rendering/DepthConvention.h"
#include "Rendering/FrameCommand.h"
#include "Rendering/GBufferPass.h"
#include "Rendering/MegaGeometryPass.h"
#include "Rendering/ProceduralMeshGenerator.h"
#include "Rendering/RenderGraph/RenderGraphBuilder.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Rendering/RenderGraph/RenderGraphResources.h"
#include "Rendering/RenderResources.h"
#include "Rendering/RenderTypes.h"
#include "Rendering/SceneProxy.h"
#include "Rendering/ScopedGpuTimestamp.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/SkinningComputePass.h"
#include "Rendering/VertexAnimation.h"
#include "Rendering/ViewRenderContext.h"
#include "Rendering/VisibilityResolvePass.h"
#include "ShaderReloadSet.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <limits>

namespace NorvesLib::Core::Rendering
{
    using namespace Container;

    namespace
    {
        struct alignas(16) VisFrameConstants
        {
            float View[16];
            float Projection[16];
            float VertexAnimTime[4];
        };
        static_assert(sizeof(VisFrameConstants) == 144, "VisFrame は行列 2 つと vec4 1 つ");

        constexpr uint32_t FrameUniformBytes = sizeof(VisFrameConstants);
        constexpr uint32_t RecordParamsBytes = 16;                 // uvec4 counts
        constexpr uint32_t DebugParamsBytes = 16;                  // vec4 params
        constexpr uint32_t IndirectCommandBytes = static_cast<uint32_t>(sizeof(MegaGeometry::DrawIndexedIndirectCommand));
        constexpr uint32_t RecordBytes = static_cast<uint32_t>(sizeof(VisibilityBuffer::DrawRecord));
        // 間接 dispatch の引数（VkDispatchIndirectCommand 3 語 + ワークグループの総数 1 語）の後ろに、区間の表の添え字ごとの
        // 先頭のワークグループの番号が続く（最後の 1 語は総数）。visbuffer_records_args.comp が書く
        constexpr uint32_t RecordArgsHeaderWords = 4;
        // 記録を書く計算の 1 ワークグループのスレッド数と、間接 dispatch の x の上限（visbuffer_records*.comp と一致させる）
        constexpr uint32_t RecordThreadsPerGroup = 64;
        constexpr uint32_t RecordMaxGroupsX = 65535;

        uint32_t ClampBindSize(uint64_t size)
        {
            return size > std::numeric_limits<uint32_t>::max() ? std::numeric_limits<uint32_t>::max()
                                                               : static_cast<uint32_t>(size);
        }

        uint32_t NextPowerOfTwo(uint32_t value)
        {
            uint32_t result = 1;
            while (result < value && result < (1u << 31))
            {
                result <<= 1;
            }
            return result;
        }

        // 記録の表の容量。LargeCapacityStep までは 2 の累乗、それより上は LargeCapacityStep の倍数へ切り上げる
        // （最も細かい LOD の 800 万を超える枠を 2 の累乗へ丸めると、使わない枠だけで数百 MB の VRAM を取る）
        uint32_t RoundUpRecordCapacity(uint32_t value)
        {
            constexpr uint32_t LargeCapacityStep = 1u << 22;
            if (value <= LargeCapacityStep)
            {
                return NextPowerOfTwo(value);
            }
            const uint64_t rounded =
                (static_cast<uint64_t>(value) + LargeCapacityStep - 1u) / LargeCapacityStep * LargeCapacityStep;
            return static_cast<uint32_t>(std::min<uint64_t>(rounded, std::numeric_limits<uint32_t>::max()));
        }

        void AddBinding(RHI::DescriptorSetDesc& desc,
                        uint32_t binding,
                        RHI::ResourceBindType type,
                        RHI::ShaderStage stages)
        {
            RHI::DescriptorBinding descriptorBinding;
            descriptorBinding.binding = binding;
            descriptorBinding.type = type;
            descriptorBinding.stages = stages;
            desc.bindings.push_back(descriptorBinding);
        }

        // 描画のディスクリプタセット（3種類の描画で同じ形）: 0 = カメラと頂点アニメの定数、1・2 = 種類ごとの表
        //   MegaGeometry: 1 = インスタンスの表、2 = コマンドごとの描画情報
        //   手続き: 1 = 描画のインスタンスの表、2 = 記録の表
        //   スキニング: 1 = 変形した頂点、2 = 記録の表、3 = 頂点アニメの生の値の表
        // MegaGeometry のメッシュの表の binding（Common/MegaInstanceTable.glsl の MEGA_MESH_BINDING）
        constexpr uint32_t MegaMeshTableBinding = 22;

        RHI::DescriptorSetDesc MakeDrawDescriptorSetDesc()
        {
            RHI::DescriptorSetDesc desc;
            AddBinding(desc, 0, RHI::ResourceBindType::ConstantBuffer, RHI::ShaderStage::Vertex);
            AddBinding(desc, 1, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Vertex);
            AddBinding(desc, 2, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Vertex);
            AddBinding(desc, 3, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Vertex);
            // MegaGeometry のメッシュの表（visbuffer_mega.vert の MEGA_MESH_BINDING。手続き・スキニングの描画は読まない）
            AddBinding(desc, MegaMeshTableBinding, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Vertex);
            return desc;
        }

        // 記録を書く計算のディスクリプタセット（visbuffer_records.comp の binding 0〜10。引数を作る計算
        // visbuffer_records_args.comp も同じ組を使う。binding 8 は引数を書く側が RW、記録を書く側が読み取り）
        RHI::DescriptorSetDesc MakeRecordDescriptorSetDesc()
        {
            RHI::DescriptorSetDesc desc;
            AddBinding(desc, 0, RHI::ResourceBindType::ConstantBuffer, RHI::ShaderStage::Compute);
            for (uint32_t binding = 1; binding <= 5; ++binding)
            {
                AddBinding(desc, binding, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Compute);
            }
            AddBinding(desc, 6, RHI::ResourceBindType::RWBuffer, RHI::ShaderStage::Compute);
            AddBinding(desc, 7, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Compute);
            AddBinding(desc, 8, RHI::ResourceBindType::RWBuffer, RHI::ShaderStage::Compute);
            AddBinding(desc, 9, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Compute);
            AddBinding(desc, 10, RHI::ResourceBindType::RWBuffer, RHI::ShaderStage::Compute);
            return desc;
        }

        // 検証表示のディスクリプタセット（visbuffer_debug.frag の binding 0〜2）
        RHI::DescriptorSetDesc MakeDebugDescriptorSetDesc()
        {
            RHI::DescriptorSetDesc desc;
            AddBinding(desc, 0, RHI::ResourceBindType::CombinedImageSampler, RHI::ShaderStage::Pixel);
            AddBinding(desc, 1, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Pixel);
            AddBinding(desc, 2, RHI::ResourceBindType::ConstantBuffer, RHI::ShaderStage::Pixel);
            return desc;
        }

        VisibilityBuffer::DrawRecord MakeChunkRecord(VisibilityBuffer::RecordKind kind,
                                                     uint32_t instanceIndex,
                                                     uint32_t materialIndex,
                                                     uint32_t triangleCount,
                                                     uint32_t firstIndex,
                                                     uint32_t vertexBase)
        {
            VisibilityBuffer::DrawRecord record;
            record.Kind = static_cast<uint32_t>(kind);
            record.InstanceIndex = instanceIndex;
            record.MaterialIndex = materialIndex;
            record.TriangleCount = triangleCount;
            record.FirstIndex = firstIndex;
            record.VertexBase = vertexBase;
            return record;
        }
    } // namespace

    // ========================================
    // VisibilityMerge
    // ========================================

    namespace
    {
        // 合流のパスのディスクリプタセット（visbuffer_merge.frag の binding 0・1）
        RHI::DescriptorSetDesc MakeMergeDescriptorSetDesc()
        {
            RHI::DescriptorSetDesc desc;
            AddBinding(desc, 0, RHI::ResourceBindType::StructuredBuffer, RHI::ShaderStage::Pixel);
            AddBinding(desc, 1, RHI::ResourceBindType::ConstantBuffer, RHI::ShaderStage::Pixel);
            return desc;
        }

        constexpr uint32_t MergeParamsBytes = 16; // uvec4（x = 幅、y = 高さ）
        // 作り直しで手放した 64bit のバッファを持っておくフレーム数（飛行中のフレームの数より長く）
        constexpr uint64_t MergeRetiredBufferFrames = FrameUseRingMaxInFlightSlots + 1;
        constexpr double BytesPerMegabyte = 1024.0 * 1024.0;
    } // namespace

    VisibilityMerge::VisibilityMerge() = default;

    VisibilityMerge::~VisibilityMerge()
    {
        Shutdown();
    }

    bool VisibilityMerge::IsSupported(const RHI::DeviceCapabilities& capabilities)
    {
        // bShaderBufferInt64Atomics は、64bit 整数（shaderInt64）が有効になったときだけ true になる
        return capabilities.bShaderBufferInt64Atomics && capabilities.bShaderInt64;
    }

    RHI::RenderPassDesc VisibilityMerge::MakeLoadRenderPassDesc()
    {
        RHI::RenderPassDesc desc;

        // ID: 前の描画の内容へ重ねる。ShaderResource の状態から始まり、ShaderResource で終わる
        RHI::AttachmentDesc idAttachment;
        idAttachment.format = RHI::Format::R32_UINT;
        idAttachment.isDepthStencil = false;
        idAttachment.clear = false;
        idAttachment.loadOp = RHI::AttachmentLoadOp::Load;
        idAttachment.storeOp = RHI::AttachmentStoreOp::Store;
        idAttachment.initialState = RHI::ResourceState::ShaderResource;
        idAttachment.finalState = RHI::ResourceState::ShaderResource;
        desc.colorAttachments.push_back(idAttachment);

        desc.hasDepthStencil = true;
        desc.depthStencilAttachment.format = RHI::Format::D32_FLOAT;
        desc.depthStencilAttachment.isDepthStencil = true;
        desc.depthStencilAttachment.clear = false;
        desc.depthStencilAttachment.loadOp = RHI::AttachmentLoadOp::Load;
        desc.depthStencilAttachment.storeOp = RHI::AttachmentStoreOp::Store;
        desc.depthStencilAttachment.initialState = RHI::ResourceState::ShaderResource;
        desc.depthStencilAttachment.finalState = RHI::ResourceState::ShaderResource;
        return desc;
    }

    bool VisibilityMerge::Initialize(RHI::IDevice* device,
                                     ShaderManager* shaderManager,
                                     const RHI::RenderPassPtr& loadRenderPass)
    {
        Shutdown();
        if (!device || !shaderManager || !loadRenderPass || !IsSupported(device->GetCapabilities()))
        {
            return false;
        }

        m_VertexShader = shaderManager->LoadShader("fullscreen.vert", RHI::ShaderStage::Vertex);
        m_FragmentShader = shaderManager->LoadShader("visbuffer_merge.frag", RHI::ShaderStage::Pixel);
        if (!m_VertexShader || !m_FragmentShader)
        {
            NORVES_LOG_WARNING("VisibilityMerge", "64bit のバッファの合流のシェーダーの読み込みに失敗。合流は行いません");
            Shutdown();
            return false;
        }

        RHI::GraphicsPipelineDesc pipelineDesc;
        pipelineDesc.vertexShader = m_VertexShader;
        pipelineDesc.pixelShader = m_FragmentShader;
        pipelineDesc.primitiveTopology = RHI::PrimitiveTopology::TriangleList;
        pipelineDesc.rasterState.polygonMode = RHI::PolygonMode::Fill;
        pipelineDesc.rasterState.cullMode = RHI::CullMode::None;
        pipelineDesc.rasterState.frontFace = RHI::FrontFace::Clockwise;
        pipelineDesc.rasterState.lineWidth = 1.0f;
        // ハードのラスタ（LessOrEqual）と同じ比較。同じ深度ならソフトウェアラスタの ID が残る
        pipelineDesc.depthStencilState.depthTestEnable = true;
        pipelineDesc.depthStencilState.depthWriteEnable = true;
        pipelineDesc.depthStencilState.depthCompareOp = DepthConvention::DepthCompareOpOrEqual();
        RHI::BlendAttachmentDesc blendAttachment;
        blendAttachment.blendEnable = false;
        blendAttachment.colorWriteMask = RHI::ColorWriteMask::All;
        pipelineDesc.blendState.attachments.push_back(blendAttachment);
        pipelineDesc.renderPass = loadRenderPass;
        pipelineDesc.descriptorSetLayouts.push_back(MakeMergeDescriptorSetDesc());
        m_Pipeline = device->CreateGraphicsPipeline(pipelineDesc);
        if (!m_Pipeline)
        {
            NORVES_LOG_WARNING("VisibilityMerge", "64bit のバッファの合流のパイプラインの作成に失敗。合流は行いません");
            Shutdown();
            return false;
        }

        m_Device = device;
        return true;
    }

    void VisibilityMerge::Shutdown()
    {
        m_Uses.Clear();
        m_RetiredBuffers.clear();
        m_KeyBuffer.reset();
        m_KeyWidth = 0;
        m_KeyHeight = 0;
        m_KeyBufferCreateCount = 0;
        m_KeyState = RHI::ResourceState::Common;
        m_FrameSerial = 0;
        m_Pipeline.reset();
        m_VertexShader.reset();
        m_FragmentShader.reset();
        m_Device = nullptr;
    }

    void VisibilityMerge::BeginFrame(uint32_t inFlightIndex, uint64_t frameSerial)
    {
        m_Uses.BeginFrame(inFlightIndex, frameSerial);
        m_ReservedCount = 0;
        m_ReservedNext = 0;
        m_FrameSerial = frameSerial;
        ReleaseStaleBuffers();
    }

    void VisibilityMerge::ReleaseStaleBuffers()
    {
        for (size_t index = 0; index < m_RetiredBuffers.size();)
        {
            if (m_FrameSerial > m_RetiredBuffers[index].RetiredSerial &&
                m_FrameSerial - m_RetiredBuffers[index].RetiredSerial > MergeRetiredBufferFrames)
            {
                m_RetiredBuffers[index] = m_RetiredBuffers.back();
                m_RetiredBuffers.pop_back();
            }
            else
            {
                ++index;
            }
        }
    }

    bool VisibilityMerge::EnsureKeyBuffer(uint32_t width, uint32_t height)
    {
        if (!IsReady() || !m_Device || width == 0 || height == 0)
        {
            return false;
        }
        if (m_KeyBuffer && m_KeyWidth == width && m_KeyHeight == height)
        {
            return true;
        }

        // 大きさが変わったので作り直す。古いバッファは、GPU が前のフレームで使っているかもしれないので、数フレーム持っておく
        const uint64_t bytes = static_cast<uint64_t>(width) * height * VisibilityBuffer::KEY_BYTES;
        RHI::BufferDesc desc(bytes, RHI::ResourceUsage::StorageBuffer | RHI::ResourceUsage::TransferDst, false, "VisBuffer_Key64");
        RHI::BufferPtr buffer = m_Device->CreateBuffer(desc);
        if (!buffer)
        {
            NORVES_LOG_ERROR("VisibilityMerge", "64bit のバッファ（%ux%u、%llu バイト）を作れませんでした",
                             width, height, static_cast<unsigned long long>(bytes));
            return false;
        }
        if (m_KeyBuffer)
        {
            m_RetiredBuffers.push_back(RetiredBuffer{m_KeyBuffer, m_FrameSerial});
        }
        m_KeyBuffer = buffer;
        m_KeyWidth = width;
        m_KeyHeight = height;
        m_KeyState = RHI::ResourceState::Common;
        ++m_KeyBufferCreateCount;
        NORVES_LOG_INFO("VisibilityMerge",
                        "VRAM_LEDGER visbuffer64 width=%u height=%u mb=%.2f",
                        width,
                        height,
                        static_cast<double>(bytes) / BytesPerMegabyte);
        return true;
    }

    bool VisibilityMerge::RecordClear(RHI::ICommandList* commandList)
    {
        if (!IsReady() || !commandList || !m_KeyBuffer)
        {
            return false;
        }

        // すべてのビットを 1 にする（32bit の語を 0xFFFFFFFF で埋める）。次の書き込み（転送）は前のフレームの読み取りの後に並ぶ
        const uint64_t bytes = m_KeyBuffer->GetSize();
        commandList->BufferBarrier(m_KeyBuffer, m_KeyState, RHI::ResourceState::CopyDest);
        commandList->FillBuffer(m_KeyBuffer, 0, bytes, VisibilityBuffer::KEY_EMPTY_WORD);
        commandList->BufferBarrier(m_KeyBuffer, RHI::ResourceState::CopyDest, RHI::ResourceState::GenericRead);
        m_KeyState = RHI::ResourceState::GenericRead;
        return true;
    }

    bool VisibilityMerge::RecordBeginSoftwareWrite(RHI::ICommandList* commandList)
    {
        if (!IsReady() || !commandList || !m_KeyBuffer || m_KeyState != RHI::ResourceState::GenericRead)
        {
            return false;
        }
        commandList->BufferBarrier(m_KeyBuffer, RHI::ResourceState::GenericRead, RHI::ResourceState::UnorderedAccess);
        m_KeyState = RHI::ResourceState::UnorderedAccess;
        return true;
    }

    bool VisibilityMerge::RecordEndSoftwareWrite(RHI::ICommandList* commandList)
    {
        if (!IsReady() || !commandList || !m_KeyBuffer || m_KeyState != RHI::ResourceState::UnorderedAccess)
        {
            return false;
        }
        commandList->BufferBarrier(m_KeyBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::GenericRead);
        m_KeyState = RHI::ResourceState::GenericRead;
        return true;
    }

    bool VisibilityMerge::PrepareUse(Use& use)
    {
        // FrameUseRing の枠の資源。作る所で守られていない上書きの見張りへ「守られている」と登録する
        RHI::FrameResourceProtectedCreationScope protectedCreation;
        if (!use.Params)
        {
            use.Params = m_Device->CreateBuffer(
                RHI::BufferDesc(MergeParamsBytes, RHI::ResourceUsage::ConstantBuffer, true, "VisBuffer_MergeParams"));
        }
        if (!use.DescriptorSet)
        {
            use.DescriptorSet = m_Device->CreateDescriptorSet(MakeMergeDescriptorSetDesc());
        }
        return use.Params && use.DescriptorSet;
    }

    bool VisibilityMerge::ReserveFrameResources(uint32_t count)
    {
        m_ReservedCount = 0;
        m_ReservedNext = 0;
        if (!IsReady() || !m_Device || count > MaxReservedUses)
        {
            return false;
        }
        for (uint32_t index = 0; index < count; ++index)
        {
            Use& use = m_Uses.Acquire();
            if (!PrepareUse(use))
            {
                m_ReservedCount = 0;
                return false;
            }
            m_Reserved[m_ReservedCount++] = &use;
        }
        return true;
    }

    bool VisibilityMerge::RecordMerge(RHI::ICommandList* commandList,
                                      const RHI::RenderPassPtr& renderPass,
                                      const RHI::FramebufferPtr& framebuffer,
                                      const RHI::Viewport& viewport,
                                      const RHI::ScissorRect& scissor)
    {
        if (!IsReady() || !m_Device || !commandList || !renderPass || !framebuffer || !m_KeyBuffer ||
            m_KeyState != RHI::ResourceState::GenericRead)
        {
            return false;
        }

        // 資源は呼び出しの回数ではなくフレームの枠で決める（提出前・GPU が読み終わる前の資源を上書きしない）。
        // カリングの前に取っておいた分を先に使い、無ければその場で作る
        Use* reserved = (m_ReservedNext < m_ReservedCount) ? m_Reserved[m_ReservedNext++] : nullptr;
        if (!reserved)
        {
            Use& acquired = m_Uses.Acquire();
            if (!PrepareUse(acquired))
            {
                NORVES_LOG_WARNING("VisibilityMerge", "合流の資源の作成に失敗。この合流は何もしません");
                return false;
            }
            reserved = &acquired;
        }
        Use& use = *reserved;

        const uint32_t params[4] = {m_KeyWidth, m_KeyHeight, 0u, 0u};
        use.Params->Update(params, sizeof(params));
        use.DescriptorSet->BindStorageBuffer(0, m_KeyBuffer, 0, ClampBindSize(m_KeyBuffer->GetSize()));
        use.DescriptorSet->BindConstantBuffer(1, use.Params, 0, MergeParamsBytes);
        use.DescriptorSet->Update();

        commandList->BeginRenderPass(renderPass, framebuffer);
        commandList->SetViewport(viewport);
        commandList->SetScissor(scissor);
        commandList->SetPipeline(m_Pipeline);
        commandList->SetDescriptorSet(use.DescriptorSet, 0);
        commandList->Draw(3, 0);
        commandList->EndRenderPass();
        return true;
    }

    // ========================================
    // VisibilityRasterPass
    // ========================================

    // ビジビリティバッファを使わない設定（VisibilityBufferMode::Off）のときは、SceneView がこのパスを足さない
    VisibilityRasterPass::VisibilityRasterPass() = default;

    VisibilityRasterPass::~VisibilityRasterPass()
    {
        Shutdown();
    }

    bool VisibilityRasterPass::Initialize(ViewRenderContext& context)
    {
        m_Device = context.Device;
        m_bInitialized = true;
        if (!m_Device || !context.ShaderMgr)
        {
            return true;
        }

        // gl_PrimitiveID（フラグメントシェーダー）には geometryShader の機能が要る
        const RHI::DeviceCapabilities& caps = m_Device->GetCapabilities();
        if (!caps.bGeometryShader || !caps.bDrawIndirectFirstInstance)
        {
            if (!m_bLoggedUnsupported)
            {
                NORVES_LOG_WARNING("VisibilityRasterPass",
                                   "VIS_RASTER_UNSUPPORTED geometry_shader=%d "
                                   "draw_indirect_first_instance=%d "
                                   "ビジビリティバッファの描画に対応しないため、このパスは何もしません",
                                   caps.bGeometryShader ? 1 : 0,
                                   caps.bDrawIndirectFirstInstance ? 1 : 0);
                m_bLoggedUnsupported = true;
            }
            return true;
        }

        m_ShaderManager = context.ShaderMgr;
        if (!InitializePipelines())
        {
            return true;
        }

        // 64bit のバッファの合流は、ソフトウェアラスタが有効で、ソフトウェアラスタを使える装置のときだけ作る（合流はソフトの結果を受けるためだけにある）。
        // 作れなくても ID の描画は使える（合流だけが無い）
        // BDA が無い装置は、64bit のアトミックの有無によらず理由を 1 回だけ残す（MegaGeometryPass の理由は sink が無いので別の文言になる）
        if (m_bSwRasterEnabled && !caps.bBufferDeviceAddress)
        {
            NORVES_LOG_INFO("VisibilityRasterPass", "SW_RASTER_FALLBACK reason=bda_unsupported");
        }
        if (m_bSwRasterEnabled && VisibilitySwRaster::IsSupported(caps))
        {
            // ソフトウェアラスタの計算は、合流が作れたときだけ作る（書いた値を受ける合流が無ければ、ソフトに回さない）
            if (m_Merge.Initialize(m_Device, m_ShaderManager, m_SecondRenderPass))
            {
                m_SwRaster.Initialize(m_Device, m_ShaderManager);
            }
        }
        return true;
    }

    bool VisibilityRasterPass::InitializePipelines()
    {
        m_MegaVertexShader = m_ShaderManager->LoadShader("visbuffer_mega.vert", RHI::ShaderStage::Vertex);
        m_MeshVertexShader = m_ShaderManager->LoadShader("visbuffer_mesh.vert", RHI::ShaderStage::Vertex);
        m_SkinnedVertexShader = m_ShaderManager->LoadShader("visbuffer_skinned.vert", RHI::ShaderStage::Vertex);
        m_FragmentShader = m_ShaderManager->LoadShader("visbuffer.frag", RHI::ShaderStage::Pixel);
        m_CrossfadeFragmentShader = m_ShaderManager->LoadShader("visbuffer_crossfade.frag", RHI::ShaderStage::Pixel);
        m_RecordsShader = m_ShaderManager->LoadShader("visbuffer_records.comp", RHI::ShaderStage::Compute);
        m_RecordArgsShader = m_ShaderManager->LoadShader("visbuffer_records_args.comp", RHI::ShaderStage::Compute);
        if (!m_MegaVertexShader || !m_MeshVertexShader || !m_SkinnedVertexShader || !m_FragmentShader ||
            !m_RecordsShader || !m_RecordArgsShader)
        {
            NORVES_LOG_WARNING("VisibilityRasterPass", "ビジビリティバッファのシェーダーの読み込みに失敗。この"
                                                       "パスは何もしません");
            return false;
        }

        // 再読み込みでは初期化時のレンダーパスをそのまま使う。
        const bool bRenderPassesReady = (m_RenderPass && m_SecondRenderPass) || CreateRenderPass();
        if (!bRenderPassesReady || !CreatePipelines())
        {
            ReleaseShadersAndPipelines();
            NORVES_LOG_WARNING("VisibilityRasterPass", "ビジビリティバッファのパイプラインの作成に失敗。このパスは何もしません");
            return false;
        }
        return true;
    }

    void VisibilityRasterPass::ReleaseShadersAndPipelines()
    {
        // 描画を見送ると次の Execute が呼ばれず、前の描画のパイプラインが残る。
        m_Work = FrameWork{};
        m_MegaPipeline.reset();
        m_MegaTwoSidedPipeline.reset();
        m_MegaCrossfadePipeline.reset();
        m_MegaTwoSidedCrossfadePipeline.reset();
        m_MeshPipeline.reset();
        m_SkinnedPipeline.reset();
        m_RecordsPipeline.reset();
        m_RecordArgsPipeline.reset();
        m_MegaWireframePipeline.reset();
        m_MeshWireframePipeline.reset();
        m_SkinnedWireframePipeline.reset();
        m_MegaVertexShader.reset();
        m_MeshVertexShader.reset();
        m_SkinnedVertexShader.reset();
        m_FragmentShader.reset();
        m_CrossfadeFragmentShader.reset();
        m_RecordsShader.reset();
        m_RecordArgsShader.reset();
    }

    void VisibilityRasterPass::OnShadersReloaded(const ShaderReloadSet& shaders)
    {
        if (!m_Device || !m_ShaderManager)
        {
            return;
        }

        if (shaders.Contains("visbuffer_mega.vert") || shaders.Contains("visbuffer_mesh.vert") ||
            shaders.Contains("visbuffer_skinned.vert") || shaders.Contains("visbuffer.frag") ||
            shaders.Contains("visbuffer_crossfade.frag") || shaders.Contains("visbuffer_records.comp") ||
            shaders.Contains("visbuffer_records_args.comp"))
        {
            ReleaseShadersAndPipelines();
            m_bRasterReloadPending = true;
        }

        const bool bReloadMerge = shaders.Contains("fullscreen.vert") || shaders.Contains("visbuffer_merge.frag");
        const bool bReloadSwRaster = shaders.Contains("visbuffer_sw_raster.comp");
        if ((!bReloadMerge && !bReloadSwRaster) || !m_bSwRasterEnabled || !m_SecondRenderPass ||
            !VisibilitySwRaster::IsSupported(m_Device->GetCapabilities()))
        {
            return;
        }

        // 合流を手放すときは、合流に結果を渡すソフトウェアラスタも止める。
        m_SwRaster.Shutdown();
        m_bSwRasterReloadPending = true;
        if (bReloadMerge)
        {
            m_Merge.Shutdown();
            m_bMergeReloadPending = true;
        }
    }

    void VisibilityRasterPass::PrepareReloadedShaders(ViewRenderContext& /*context*/)
    {
        // GBufferPass が IsDrawReady を調べる前に作り直す。失敗したら次の通知まで待つ。
        if (m_bRasterReloadPending)
        {
            m_bRasterReloadPending = false;
            try
            {
                InitializePipelines();
            }
            catch (const std::exception& error)
            {
                ReleaseShadersAndPipelines();
                NORVES_LOG_WARNING("VisibilityRasterPass", "描画パイプラインを再作成できませんでした。%s", error.what());
            }
        }

        if (!m_bSwRasterReloadPending)
        {
            return;
        }

        m_bSwRasterReloadPending = false;
        const bool bReloadMerge = m_bMergeReloadPending;
        m_bMergeReloadPending = false;
        try
        {
            if (bReloadMerge)
            {
                m_Merge.Initialize(m_Device, m_ShaderManager, m_SecondRenderPass);
            }
            if (!m_Merge.IsReady())
            {
                m_SwRaster.Shutdown();
            }
            else
            {
                m_SwRaster.Initialize(m_Device, m_ShaderManager);
            }
        }
        catch (const std::exception& error)
        {
            m_SwRaster.Shutdown();
            if (!m_Merge.IsReady())
            {
                m_Merge.Shutdown();
            }
            NORVES_LOG_WARNING("VisibilityRasterPass", "ソフトウェアラスタを再初期化できませんでした。%s", error.what());
        }
    }

    bool VisibilityRasterPass::IsDrawReady(DebugViewMode mode) const
    {
        const bool bFillReady = m_bInitialized && m_RenderPass && m_MegaPipeline && m_MeshPipeline &&
                                m_SkinnedPipeline && m_RecordsPipeline && m_RecordArgsPipeline;
        return bFillReady && (mode != DebugViewMode::Wireframe || HasWireframePipelines());
    }

    bool VisibilityRasterPass::HasWireframePipelines() const
    {
#if NORVES_BUILD_DEVELOPMENT
        return m_MegaWireframePipeline && m_MeshWireframePipeline && m_SkinnedWireframePipeline;
#else
        return false;
#endif
    }

    void VisibilityRasterPass::Shutdown()
    {
        m_bRasterReloadPending = false;
        m_bMergeReloadPending = false;
        m_bSwRasterReloadPending = false;
        m_LastMaterialOwners.clear();
        m_LastMaterialEntries.clear();
        m_LastMaterialTerrain.clear();
        m_SwRaster.Shutdown();
        m_Merge.Shutdown();
        m_FrameSlots.Clear();
        m_RecordTable.reset();
        m_ExtraVertexAddressTable.reset();
        m_RecordCapacity = 0;
        m_RecordState = RHI::ResourceState::Common;
        m_ExtraVertexAddressState = RHI::ResourceState::Common;
        m_ProceduralChunkScratch = Container::VariableArray<MeshIndexChunk>{};
        m_SkinnedChunkScratch = Container::VariableArray<MeshIndexChunk>{};
        m_SkinnedVertexAnimParamsScratch = Container::VariableArray<SkinnedVertexAnimParams>{};
        m_MaterialEntryScratch = Container::VariableArray<VisibilityBuffer::MaterialEntry>{};
        m_SectionMaterialScratch = Container::VariableArray<uint32_t>{};
        ReleaseShadersAndPipelines();
        m_Framebuffer.reset();
        m_SecondFramebuffer.reset();
        m_SecondRenderPass.reset();
        m_ShaderManager = nullptr;
        m_FramebufferId = nullptr;
        m_FramebufferDepth = nullptr;
        m_RenderPass.reset();
        m_IdHandle = {};
        m_DepthHandle = {};
        m_SkinnedVerticesHandle = {};
        m_LastRecordTable.reset();
        m_LastRecordTableBytes = 0;
        m_LastExtraVertexAddressTable.reset();
        m_LastExtraVertexAddressTableBytes = 0;
        m_LastSkinnedVertexAnimParamsTable.reset();
        m_LastSkinnedVertexAnimParamsTableBytes = 0;
        m_Stats = VisibilityRasterFrameStats{};
        m_Device = nullptr;
        m_bInitialized = false;
    }

    void VisibilityRasterPass::Setup(ViewRenderContext& /*context*/)
    {
    }

    void VisibilityRasterPass::Execute(ViewRenderContext& /*context*/)
    {
        // RenderGraph 経由（Execute(resources, context)）でだけ動く。
    }

    bool VisibilityRasterPass::CreateRenderPass()
    {
        RHI::RenderPassDesc desc;

        // ID: 空（0）で消し、描いた画素へ ID を書く。後の材質の解決が ShaderResource として読む
        RHI::AttachmentDesc idAttachment;
        idAttachment.format = RHI::Format::R32_UINT;
        idAttachment.isDepthStencil = false;
        idAttachment.clear = true;
        idAttachment.clearColorUint[0] = VisibilityBuffer::EMPTY_ID;
        idAttachment.loadOp = RHI::AttachmentLoadOp::Clear;
        idAttachment.storeOp = RHI::AttachmentStoreOp::Store;
        idAttachment.initialState = RHI::ResourceState::RenderTarget;
        idAttachment.finalState = RHI::ResourceState::ShaderResource;
        desc.colorAttachments.push_back(idAttachment);

        // 深度: GBuffer が書いた深度を読み、同じ値以下の描画で書き直す
        desc.hasDepthStencil = true;
        desc.depthStencilAttachment.format = RHI::Format::D32_FLOAT;
        desc.depthStencilAttachment.isDepthStencil = true;
        desc.depthStencilAttachment.clear = false;
        desc.depthStencilAttachment.loadOp = RHI::AttachmentLoadOp::Load;
        desc.depthStencilAttachment.storeOp = RHI::AttachmentStoreOp::Store;
        desc.depthStencilAttachment.initialState = RHI::ResourceState::DepthWrite;
        desc.depthStencilAttachment.finalState = RHI::ResourceState::ShaderResource;

        m_RenderPass = m_Device->CreateRenderPass(desc);
        if (!m_RenderPass)
        {
            return false;
        }

        // 2 回目の render pass: 1 回目の描画の後に続けて開くので、ID・深度とも ShaderResource の状態から始まり、内容を Load する
        // （2 パスの遮蔽で、HZB を作った後に MegaGeometry の 2 パス目を描く。64bit のバッファの合流も同じ形で描く）
        m_SecondRenderPass = m_Device->CreateRenderPass(VisibilityMerge::MakeLoadRenderPassDesc());
        return m_SecondRenderPass != nullptr;
    }

    bool VisibilityRasterPass::CreatePipelines()
    {
        if (!m_Device || !m_RenderPass)
        {
            return false;
        }

        // 3種類の描画のパイプライン。ID を書く1枚のカラー添付と深度だけが違わず、頂点シェーダーと頂点入力だけが違う。
        // 線の描き方（ワイヤーフレーム）は polygonMode だけが違い、ID は塗りと同じく三角形の gl_PrimitiveID を書く
        const auto createGraphics = [this](const RHI::ShaderPtr& vertexShader,
                                           bool bVertexInput,
                                           RHI::PolygonMode polygonMode,
                                           RHI::CullMode cullMode,
                                           RHI::PipelinePtr& outPipeline,
                                           const RHI::ShaderPtr& fragmentShader = {}) -> bool
        {
            RHI::GraphicsPipelineDesc pipelineDesc;
            pipelineDesc.vertexShader = vertexShader;
            pipelineDesc.pixelShader = fragmentShader ? fragmentShader : m_FragmentShader;
            pipelineDesc.primitiveTopology = RHI::PrimitiveTopology::TriangleList;

            if (bVertexInput)
            {
                // 頂点入力は Mesh3DVertex と同じ並び（位置だけを読む。法線・UV は GBuffer と同じ頂点バッファを使うため並びを合わせる）
                RHI::VertexBindingDesc vertexBinding;
                vertexBinding.binding = 0;
                vertexBinding.stride = sizeof(Mesh3DVertex);
                vertexBinding.inputRate = RHI::VertexInputRate::Vertex;
                pipelineDesc.vertexBindings.push_back(vertexBinding);

                RHI::VertexAttributeDesc positionAttribute;
                positionAttribute.location = 0;
                positionAttribute.binding = 0;
                positionAttribute.format = RHI::Format::R32G32B32_FLOAT;
                positionAttribute.offset = 0;
                pipelineDesc.vertexAttributes.push_back(positionAttribute);
            }

            // 時計回りを表とし、材質に応じて裏面を捨てるかを選ぶ
            pipelineDesc.rasterState.polygonMode = polygonMode;
            pipelineDesc.rasterState.cullMode = cullMode;
            pipelineDesc.rasterState.frontFace = RHI::FrontFace::Clockwise;
            pipelineDesc.rasterState.lineWidth = 1.0f;

            // 同じ値以下なら ID を書く（同じ式の位置は同じ深度になる）。GBuffer の描画（Less）と比較をそろえない理由:
            //  - 解決を使わないとき（Debug と、On でも GetFallbackReason が予備を選んだとき）は、GBuffer が先に同じ式の位置の
            //    深度を書き、このパスはその深度を Load して描く。Less だと手続きメッシュと MegaGeometry の同じ深度の画素の ID が
            //    落ちる（スキニングは計算シェーダーで変形するので深度はビット単位では一致しない）。LessOrEqual が必須。
            //  - 解決を使うときも、MegaGeometry が全区間を先に描いた場合は、標準の区間が同じ深度で ID を書く。
            //    独自プログラムで描いた区間は ID を書かず、手前にあれば奥の ID を深度で落とす。
            //    同じ深度（共有の辺・同一平面の面）では後に ID を描いた側が勝つ（GBuffer の Less は先に描いた側が勝つ）。
            //    塗りでは top-left 規則で共有の辺が二重に塗られないので
            //    起動画面の差は 0〜2 階調だが、ワイヤーフレームの表示では材質の境目の線の色が入れ替わる（約 50 階調）。
            pipelineDesc.depthStencilState.depthTestEnable = true;
            pipelineDesc.depthStencilState.depthWriteEnable = true;
            pipelineDesc.depthStencilState.depthCompareOp = DepthConvention::DepthCompareOpOrEqual();

            // 整数の添付はブレンドしない
            RHI::BlendAttachmentDesc blendAttachment;
            blendAttachment.blendEnable = false;
            blendAttachment.colorWriteMask = RHI::ColorWriteMask::All;
            pipelineDesc.blendState.attachments.push_back(blendAttachment);

            pipelineDesc.renderPass = m_RenderPass;
            pipelineDesc.descriptorSetLayouts.push_back(MakeDrawDescriptorSetDesc());

            outPipeline = m_Device->CreateGraphicsPipeline(pipelineDesc);
            return outPipeline != nullptr;
        };

        if (!createGraphics(m_MegaVertexShader, true, RHI::PolygonMode::Fill, RHI::CullMode::Back, m_MegaPipeline) ||
            !createGraphics(m_MeshVertexShader, true, RHI::PolygonMode::Fill, RHI::CullMode::Back, m_MeshPipeline) ||
            !createGraphics(m_SkinnedVertexShader, false, RHI::PolygonMode::Fill, RHI::CullMode::Back, m_SkinnedPipeline))
        {
            return false;
        }

        // 両面の塗りを作れない装置でも片面の描画は使い続ける。
        try
        {
            createGraphics(m_MegaVertexShader, true, RHI::PolygonMode::Fill, RHI::CullMode::None,
                           m_MegaTwoSidedPipeline);
        }
        catch (const std::exception&)
        {
            m_MegaTwoSidedPipeline.reset();
        }
        if (!m_MegaTwoSidedPipeline && !m_bLoggedMegaTwoSidedFallback)
        {
            m_bLoggedMegaTwoSidedFallback = true;
            NORVES_LOG_WARNING("VisibilityRasterPass", "両面の描画パイプラインを作れません。"
                                                       "MegaGeometry は裏面を捨てる描画を使います");
        }

        // 遷移用の塗りは任意。片面・両面を独立に作り、失敗した側は既存の塗りで区間を描く。
        if (m_CrossfadeFragmentShader)
        {
            try
            {
                createGraphics(m_MegaVertexShader, true, RHI::PolygonMode::Fill, RHI::CullMode::Back,
                               m_MegaCrossfadePipeline, m_CrossfadeFragmentShader);
            }
            catch (const std::exception&)
            {
                m_MegaCrossfadePipeline.reset();
            }
            try
            {
                createGraphics(m_MegaVertexShader, true, RHI::PolygonMode::Fill, RHI::CullMode::None,
                               m_MegaTwoSidedCrossfadePipeline, m_CrossfadeFragmentShader);
            }
            catch (const std::exception&)
            {
                m_MegaTwoSidedCrossfadePipeline.reset();
            }
        }
        if ((!m_MegaCrossfadePipeline || !m_MegaTwoSidedCrossfadePipeline) && !m_bLoggedMegaCrossfadeFallback)
        {
            m_bLoggedMegaCrossfadeFallback = true;
            NORVES_LOG_WARNING("VisibilityRasterPass", "遷移用の描画パイプラインを作れません。"
                                                       "作れなかった側の MegaGeometry はディザ無しで描きます");
        }

#if NORVES_BUILD_DEVELOPMENT
        // 線のパイプラインが作れなくても塗りの描画は使える。3 種が揃わないときは作れたぶんも捨て、
        // IsDrawReady(Wireframe) を false にして GBuffer のワイヤーフレームの描画へ戻す
        if (!createGraphics(m_MegaVertexShader, true, RHI::PolygonMode::Line, RHI::CullMode::Back, m_MegaWireframePipeline) ||
            !createGraphics(m_MeshVertexShader, true, RHI::PolygonMode::Line, RHI::CullMode::Back, m_MeshWireframePipeline) ||
            !createGraphics(m_SkinnedVertexShader, false, RHI::PolygonMode::Line, RHI::CullMode::Back, m_SkinnedWireframePipeline))
        {
            m_MegaWireframePipeline.reset();
            m_MeshWireframePipeline.reset();
            m_SkinnedWireframePipeline.reset();
            NORVES_LOG_WARNING("VisibilityRasterPass", "VIS_RASTER_WIREFRAME_UNAVAILABLE "
                                                       "線の描き方のパイプラインを作れません。"
                               "ワイヤーフレームの表示では従来の GBuffer の描画を使います");
        }
#endif

        RHI::ComputePipelineDesc computeDesc;
        computeDesc.computeShader = m_RecordsShader;
        computeDesc.descriptorSetLayouts.push_back(MakeRecordDescriptorSetDesc());
        m_RecordsPipeline = m_Device->CreateComputePipeline(computeDesc);
        if (!m_RecordsPipeline)
        {
            return false;
        }

        // 引数を作る計算は、記録を書く計算と同じディスクリプタセットの形を使う
        computeDesc.computeShader = m_RecordArgsShader;
        m_RecordArgsPipeline = m_Device->CreateComputePipeline(computeDesc);
        return m_RecordArgsPipeline != nullptr;
    }

    bool VisibilityRasterPass::EnsureFramebuffer(const RHI::TexturePtr& idTexture, const RHI::TexturePtr& depthTexture)
    {
        if (m_Framebuffer && m_SecondFramebuffer && m_FramebufferId == idTexture.get() &&
            m_FramebufferDepth == depthTexture.get())
        {
            return true;
        }

        RHI::FramebufferDesc desc;
        desc.renderPass = m_RenderPass;
        desc.colorTargets.push_back(idTexture);
        desc.depthStencilTarget = depthTexture;
        desc.width = idTexture->GetWidth();
        desc.height = idTexture->GetHeight();
        m_Framebuffer = m_Device->CreateFramebuffer(desc);
        m_SecondFramebuffer.reset();
        if (m_Framebuffer)
        {
            RHI::FramebufferDesc secondDesc = desc;
            secondDesc.renderPass = m_SecondRenderPass;
            m_SecondFramebuffer = m_Device->CreateFramebuffer(secondDesc);
        }
        const bool bCreated = m_Framebuffer && m_SecondFramebuffer;
        m_FramebufferId = bCreated ? idTexture.get() : nullptr;
        m_FramebufferDepth = bCreated ? depthTexture.get() : nullptr;
        return bCreated;
    }

    bool VisibilityRasterPass::EnsureFrameSlot(FrameSlot& slot,
                                               uint32_t recordCapacity,
                                               uint32_t recordCapacityCeiling,
                                               uint32_t sectionCount,
                                               uint32_t sectionSlotCount,
                                               uint32_t cpuRecordCount,
                                               uint32_t materialCount,
                                               uint32_t skinnedVertexAnimParamsCount)
    {
        // FrameUseRing の枠の資源。作る所で守られていない上書きの見張りへ「守られている」と登録する
        RHI::FrameResourceProtectedCreationScope protectedCreation;
        if (!m_Device)
        {
            return false;
        }

        // 記録と拡張頂点のアドレスの表はパスに 1 組。参照を落とした後も RHI の遅延破棄が前の表を
        // 今の提出の完了まで残す。両方の確保に成功したらまとめて置き換え、Common から使い始める。
        if (!m_RecordTable || m_RecordCapacity < recordCapacity)
        {
            // 詰めた経路は最初に必要数で作り、次の拡張で可視列と CPU の記録を収める天井まで広げる。
            const uint32_t capacity = recordCapacityCeiling != 0
                ? std::max(recordCapacity, m_RecordTable ? recordCapacityCeiling : 0u)
                : std::max(64u, RoundUpRecordCapacity(recordCapacity));
            // GPU 専用のメモリ（ホストが書く記録は RecordUpload からのコピーで入れる）
            RHI::BufferDesc desc(static_cast<uint64_t>(capacity) * RecordBytes,
                                 RHI::ResourceUsage::StorageBuffer | RHI::ResourceUsage::TransferDst,
                                 false,
                                 "VisBuffer_DrawRecords");
            RHI::BufferPtr buffer = m_Device->CreateBuffer(desc);
            if (!buffer)
            {
                return false;
            }
            RHI::BufferDesc extraDesc(static_cast<uint64_t>(capacity) * VisibilityBuffer::EXTRA_VERTEX_ADDRESS_BYTES,
                                      RHI::ResourceUsage::StorageBuffer | RHI::ResourceUsage::TransferDst,
                                      false,
                                      "VisBuffer_ExtraVertexAddresses");
            RHI::BufferPtr extraBuffer = m_Device->CreateBuffer(extraDesc);
            if (!extraBuffer)
            {
                return false;
            }
#if NORVES_BUILD_DEVELOPMENT
            if (m_MegaGeometryPass)
            {
                m_MegaGeometryPass->NoteGpuSceneBuffer(buffer, desc, false);
                m_MegaGeometryPass->NoteGpuSceneBuffer(extraBuffer, extraDesc, false);
            }
#endif
            m_RecordTable = buffer;
            m_ExtraVertexAddressTable = extraBuffer;
            m_RecordCapacity = capacity;
            m_RecordState = RHI::ResourceState::Common;
            m_ExtraVertexAddressState = RHI::ResourceState::Common;
            NORVES_LOG_INFO("VisibilityRasterPass",
                            "VRAM_LEDGER visbuffer_records mb=%.2f",
                            static_cast<double>(desc.Size) / BytesPerMegabyte);
            NORVES_LOG_INFO("VisibilityRasterPass",
                            "VRAM_LEDGER visbuffer_extra_addresses mb=%.2f",
                            static_cast<double>(extraDesc.Size) / BytesPerMegabyte);
        }

        if (cpuRecordCount > 0 && (!slot.RecordUpload || slot.RecordUploadCapacity < cpuRecordCount))
        {
            const uint32_t capacity = std::max(16u, NextPowerOfTwo(cpuRecordCount));
            RHI::BufferDesc desc(static_cast<uint64_t>(capacity) * RecordBytes,
                                 RHI::ResourceUsage::TransferSrc,
                                 true,
                                 "VisBuffer_RecordUpload");
            RHI::BufferPtr buffer = m_Device->CreateBuffer(desc);
            if (!buffer)
            {
                return false;
            }
            RHI::BufferDesc extraDesc(static_cast<uint64_t>(capacity) * VisibilityBuffer::EXTRA_VERTEX_ADDRESS_BYTES,
                                      RHI::ResourceUsage::TransferSrc,
                                      true,
                                      "VisBuffer_ExtraVertexAddressUpload");
            RHI::BufferPtr extraBuffer = m_Device->CreateBuffer(extraDesc);
            if (!extraBuffer)
            {
                return false;
            }
            slot.RecordUpload = buffer;
            slot.ExtraVertexAddressUpload = extraBuffer;
            slot.RecordUploadCapacity = capacity;
        }

        if (!slot.SectionAddresses || slot.SectionAddressCapacity < sectionCount)
        {
            const uint32_t capacity = std::max(16u, NextPowerOfTwo(sectionCount));
            RHI::BufferDesc desc(static_cast<uint64_t>(capacity) * 4u * sizeof(uint32_t),
                                 RHI::ResourceUsage::StorageBuffer,
                                 true,
                                 "VisBuffer_SectionAddresses");
            RHI::BufferPtr buffer = m_Device->CreateBuffer(desc);
            if (!buffer)
            {
                return false;
            }
            slot.SectionAddresses = buffer;
            slot.SectionAddressCapacity = capacity;
        }

        if (!slot.SectionMaterials || slot.SectionMaterialCapacity < sectionCount)
        {
            const uint32_t capacity = std::max(16u, NextPowerOfTwo(sectionCount));
            RHI::BufferDesc desc(static_cast<uint64_t>(capacity) * sizeof(uint32_t),
                                 RHI::ResourceUsage::StorageBuffer,
                                 true,
                                 "VisBuffer_SectionMaterials");
            RHI::BufferPtr buffer = m_Device->CreateBuffer(desc);
            if (!buffer)
            {
                return false;
            }
            slot.SectionMaterials = buffer;
            slot.SectionMaterialCapacity = capacity;
        }

        if (!slot.RecordArgs || slot.RecordArgsCapacity < sectionSlotCount)
        {
            const uint32_t capacity = std::max(16u, NextPowerOfTwo(sectionSlotCount));
            // GPU だけが書き、記録を書く計算の間接 dispatch の引数として読む
            RHI::BufferDesc desc(static_cast<uint64_t>(RecordArgsHeaderWords + capacity + 1u) * sizeof(uint32_t),
                                 RHI::ResourceUsage::StorageBuffer | RHI::ResourceUsage::IndirectBuffer,
                                 false,
                                 "VisBuffer_RecordArgs");
            RHI::BufferPtr buffer = m_Device->CreateBuffer(desc);
            if (!buffer)
            {
                return false;
            }
            slot.RecordArgs = buffer;
            slot.RecordArgsCapacity = capacity;
            slot.RecordArgsState = RHI::ResourceState::Common;
        }

        if (!slot.MaterialTable || slot.MaterialTableCapacity < materialCount)
        {
            const uint32_t capacity = std::max(16u, NextPowerOfTwo(materialCount));
            RHI::BufferDesc desc(static_cast<uint64_t>(capacity) * sizeof(VisibilityBuffer::MaterialEntry),
                                 RHI::ResourceUsage::StorageBuffer,
                                 true,
                                 "VisBuffer_MaterialTable");
            RHI::BufferPtr buffer = m_Device->CreateBuffer(desc);
            if (!buffer)
            {
                return false;
            }
            slot.MaterialTable = buffer;
            slot.MaterialTableCapacity = capacity;
        }

        if (skinnedVertexAnimParamsCount > 0 &&
            (!slot.SkinnedVertexAnimParamsTable || slot.SkinnedVertexAnimParamsCapacity < skinnedVertexAnimParamsCount))
        {
            const uint32_t capacity = std::max(16u, NextPowerOfTwo(skinnedVertexAnimParamsCount));
            RHI::BufferDesc desc(static_cast<uint64_t>(capacity) * sizeof(SkinnedVertexAnimParams),
                                 RHI::ResourceUsage::StorageBuffer,
                                 true,
                                 "VisBuffer_SkinnedVertexAnimParams");
            RHI::BufferPtr buffer = m_Device->CreateBuffer(desc);
            if (!buffer)
            {
                return false;
            }
            slot.SkinnedVertexAnimParamsTable = buffer;
            slot.SkinnedVertexAnimParamsCapacity = capacity;
        }

        if (!slot.FrameUniform)
        {
            slot.FrameUniform = m_Device->CreateBuffer(
                RHI::BufferDesc(FrameUniformBytes, RHI::ResourceUsage::ConstantBuffer, true, "VisBuffer_FrameUBO"));
        }
        if (!slot.RecordParams)
        {
            slot.RecordParams = m_Device->CreateBuffer(
                RHI::BufferDesc(RecordParamsBytes, RHI::ResourceUsage::ConstantBuffer, true, "VisBuffer_RecordParams"));
        }
        if (!slot.MegaSet)
        {
            slot.MegaSet = m_Device->CreateDescriptorSet(MakeDrawDescriptorSetDesc());
        }
        if (!slot.MeshSet)
        {
            slot.MeshSet = m_Device->CreateDescriptorSet(MakeDrawDescriptorSetDesc());
        }
        if (!slot.SkinnedSet)
        {
            slot.SkinnedSet = m_Device->CreateDescriptorSet(MakeDrawDescriptorSetDesc());
        }
        if (!slot.RecordSet)
        {
            slot.RecordSet = m_Device->CreateDescriptorSet(MakeRecordDescriptorSetDesc());
        }
        return slot.FrameUniform && slot.RecordParams && slot.MegaSet && slot.MeshSet && slot.SkinnedSet &&
               slot.RecordSet && slot.RecordArgs;
    }

    void VisibilityRasterPass::Declare(RenderGraphBuilder& builder)
    {
        m_IdHandle = {};
        m_DepthHandle = {};
        m_SkinnedVerticesHandle = {};

        const ViewRenderContext* context = builder.GetContext();
        if (!context)
        {
            return;
        }
        // 初期化を済ませたのにパイプラインが無い（対応しないデバイス・シェーダーの失敗）ときは何も宣言しない。
        // ID の添付を宣言すると、描かないまま ShaderResource の状態を前提に読まれてしまうため
        if (m_bInitialized && !m_MegaPipeline)
        {
            return;
        }
        // 解決が使えず予備の GBuffer の描画へ戻るフレームは、ID を誰も読まない。描かない（分類も ID が無いので何もしない）
        if (m_ResolvePass && !m_ResolvePass->CanResolve(context->Device, context->GetActiveDebugMode()))
        {
            return;
        }
        const uint32_t width = context->GetActiveRenderWidth();
        const uint32_t height = context->GetActiveRenderHeight();
        if (width == 0 || height == 0)
        {
            return;
        }

        // 深度は GBuffer が書いたものを読み、描き直す（MegaGeometryPass と同じ宣言）。無ければ（GBuffer が無い構成）何もしない
        RGTextureHandle depthHandle;
        if (!builder.TryUseAttachment(RenderGraphResourceNames::GBufferDepth,
                                      depthHandle,
                                      RGAttachmentKind::DepthStencil,
                                      RGAttachmentMutability::Write,
                                      RHI::AttachmentLoadOp::Load,
                                      RHI::AttachmentStoreOp::Store,
                                      RHI::ResourceState::DepthWrite,
                                      RHI::ResourceState::ShaderResource))
        {
            return;
        }
        m_DepthHandle = depthHandle.ToResourceHandle();

        m_IdHandle = builder.WriteTextureAttachment(RenderGraphResourceNames::VisBufferId,
                                                    VisibilityBuffer::MakeIdTextureDesc(width, height),
                                                    RGAttachmentKind::Color,
                                                    RHI::AttachmentLoadOp::Clear,
                                                    RHI::AttachmentStoreOp::Store,
                                                    RHI::ResourceState::RenderTarget,
                                                    RHI::ResourceState::ShaderResource);

        // スキニングの変形した頂点を、頂点シェーダーが storage buffer として読む。SkinningComputePass が、このフレームに
        // 変形するインスタンスを持つときだけ宣言する（名前を持たないフレームに TryGetBuffer すると、グラフのエラーになる）
        if (m_SkinningComputePass)
        {
            const RGResourceHandle skinnedVertices = m_SkinningComputePass->GetCurrentVerticesHandle();
            if (skinnedVertices.IsValid())
            {
                builder.Read(skinnedVertices, RHI::ResourceState::GenericRead);
                m_SkinnedVerticesHandle = skinnedVertices;
            }
        }

        builder.PreserveInsertionOrder();
    }

    void VisibilityRasterPass::LogChunkFailureOnce()
    {
        if (m_bLoggedChunkFailure)
        {
            return;
        }
        m_bLoggedChunkFailure = true;
        NORVES_LOG_WARNING("VisibilityRasterPass", "インデックスを塊に分けられないメッシュがあります。そのメ"
                                                   "ッシュはビジビリティバッファへ描きません");
    }

    void VisibilityRasterPass::CollectProceduralChunks(ViewRenderContext& context,
                                                       uint32_t recordBase,
                                                       VisibilityBuffer::MaterialTable& materials,
                                                       VariableArray<VisibilityBuffer::DrawRecord>& records,
                                                       VariableArray<uint64_t>& extraVertexAddresses,
                                                       VariableArray<ChunkDraw>& draws)
    {
        MeshResources* meshes = context.Resources.Meshes;
        if (!meshes || !context.InstanceDataBuffer)
        {
            return;
        }

        const DrawCommandView commands = context.GetActiveOpaqueCommands();
        VariableArray<MeshIndexChunk>& chunks = m_ProceduralChunkScratch;
        for (uint32_t commandIndex = 0; commandIndex < commands.Count; ++commandIndex)
        {
            const DrawCommand& command = commands.Data[commandIndex];
            if (command.Draw.PayloadKind != DrawPayloadKind::Mesh || !command.Draw.MeshHandle.IsValid())
            {
                continue;
            }
            const auto* gpuData = meshes->GetGPUData(command.Draw.MeshHandle);
            if (!gpuData || !gpuData->VertexBuffer || !gpuData->IndexBuffer)
            {
                continue;
            }

            // GBuffer の経路（SceneRenderer::RecordMeshDrawCall）と同じ範囲・インスタンスの選び方
            const bool bHasRange = command.Draw.IndexCount > 0;
            const uint32_t indexCount = bHasRange ? command.Draw.IndexCount : gpuData->IndexCount;
            const uint32_t firstIndex = bHasRange ? command.Draw.IndexOffset : 0u;
            const uint32_t vertexOffset = bHasRange ? command.Draw.VertexOffset : 0u;
            const uint32_t instanceCount = std::max(1u, command.Draw.InstanceCount);

            // 実物の材質（GBuffer の経路が引くものと同じ）を、フレームの材質の表の番号にする
            const MaterialResourceData* materialData =
                (command.Draw.MaterialHandle.IsValid() && context.Resources.Materials)
                    ? context.Resources.Materials->GetData(command.Draw.MaterialHandle)
                    : nullptr;
            // 重ね描きの材質と段の遷移の描画は ID のラスタに載せず、解決後に重ねる。
            if (command.Draw.bLodCrossfade || RequiresGBufferOverlayDraw(materialData))
            {
                continue;
            }
            const uint32_t materialIndex = materials.Add(VisibilityBuffer::MakeMaterialEntry(materialData));

            // 描画の範囲（サブメッシュ・インスタンス）ごとに範囲が違うので、塊は範囲から作る。
            // 登録時にメッシュ全体で分けた塊は持たない（範囲に合わないので読まない）
            if (!BuildMeshIndexChunks(indexCount, nullptr, 0, chunks))
            {
                LogChunkFailureOnce();
                continue;
            }
            const uint64_t vertexAddress = gpuData->VertexBuffer->GetDeviceAddress();
            // 拡張も頂点と同じ並びなので、VertexBase はアドレスに足さない。
            const uint64_t extraVertexAddress =
                gpuData->ExtraVertexBuffer ? gpuData->ExtraVertexBuffer->GetDeviceAddress() : 0;
            const uint64_t indexAddress = gpuData->IndexBuffer->GetDeviceAddress();
            for (uint32_t instanceOffset = 0; instanceOffset < instanceCount; ++instanceOffset)
            {
                const uint32_t instanceIndex = command.Draw.FirstInstance + instanceOffset;
                for (const MeshIndexChunk& chunk : chunks)
                {
                    const uint32_t recordNumber = recordBase + static_cast<uint32_t>(records.size());
                    if (!VisibilityBuffer::IsValidRecordNumber(recordNumber))
                    {
                        ++m_Stats.DroppedChunks;
                        continue;
                    }

                    VisibilityBuffer::DrawRecord record = MakeChunkRecord(VisibilityBuffer::RecordKind::ProceduralChunk,
                                                                          instanceIndex,
                                                                          materialIndex,
                                                                          chunk.IndexCount / 3u,
                                                                          firstIndex + chunk.FirstIndex,
                                                                          vertexOffset);
                    // 前のフレームの変換は、描画のインスタンスの表の同じ要素（previousWorld）にある
                    record.PreviousTransformIndex = instanceIndex;
                    record.VertexAddress = vertexAddress;
                    record.IndexAddress = indexAddress;
                    if (!VisibilityBuffer::IsValidRecord(record))
                    {
                        ++m_Stats.DroppedChunks;
                        continue;
                    }
                    records.push_back(record);
                    extraVertexAddresses.push_back(extraVertexAddress);

                    ChunkDraw draw;
                    draw.VertexBuffer = gpuData->VertexBuffer;
                    draw.IndexBuffer = gpuData->IndexBuffer;
                    draw.IndexCount = chunk.IndexCount;
                    draw.FirstIndex = record.FirstIndex;
                    draw.VertexOffset = static_cast<int32_t>(vertexOffset);
                    draw.RecordNumber = recordNumber;
                    draws.push_back(draw);
                    ++m_Stats.ProceduralRecords;
                }
            }
        }
    }

    void VisibilityRasterPass::CollectSkinnedChunks(ViewRenderContext& context,
                                                    uint32_t recordBase,
                                                    VisibilityBuffer::MaterialTable& materials,
                                                    VariableArray<VisibilityBuffer::DrawRecord>& records,
                                                    VariableArray<uint64_t>& extraVertexAddresses,
                                                    VariableArray<ChunkDraw>& draws)
    {
        if (!m_SkinningComputePass)
        {
            return;
        }

        const VariableArray<SkinningComputeInstance>& instances = m_SkinningComputePass->GetInstances();
        VariableArray<MeshIndexChunk>& chunks = m_SkinnedChunkScratch;
        for (uint32_t instanceIndex = 0; instanceIndex < instances.size(); ++instanceIndex)
        {
            const SkinningComputeInstance& instance = instances[instanceIndex];
            // 半透明や主カメラに見えない描画は影のために変形していても、ID のラスタには描かない。
            // 記録の instanceIndex は GetInstances() の添字のままにする（飛ばしても詰めない）
            if (!instance.bOpaque || !instance.bMainViewVisible || !instance.IndexBuffer || instance.IndexCount < 3)
            {
                continue;
            }

            const MaterialResourceData* materialData =
                (instance.Material.IsValid() && context.Resources.Materials)
                    ? context.Resources.Materials->GetData(instance.Material)
                    : nullptr;
            // 重ね描きの対象となる材質（プログラム・Masked・両面・頂点アニメ）と残像は ID のラスタに載せず、解決後に重ねる。
            if (RequiresGBufferOverlayDraw(materialData, instance.Opacity))
            {
                continue;
            }

            const SkinnedMeshIndexChunkResult chunkResult = BuildSkinnedMeshIndexChunks(
                instance.IndexCount, instance.SourceFirstIndex, instance.SourceIndexCount, chunks);
            if (chunkResult == SkinnedMeshIndexChunkResult::Failure)
            {
                LogChunkFailureOnce();
                continue;
            }
            if (chunkResult == SkinnedMeshIndexChunkResult::WholeMesh)
            {
                // 登録時に分けた塊を使い、無ければインデックスの全体を分ける
                if (!context.SkinnedMeshes || !context.SkinnedMeshes->TryGetChunks(instance.MeshHandle, chunks) ||
                    chunks.empty())
                {
                    if (!BuildMeshIndexChunks(instance.IndexCount, nullptr, 0, chunks))
                    {
                        LogChunkFailureOnce();
                        continue;
                    }
                }
            }

            const uint64_t indexAddress = instance.IndexBuffer->GetDeviceAddress();
            const uint64_t extraVertexAddress =
                instance.bHasVertexExtra && instance.ExtraVertexAddress != 0 ? instance.ExtraVertexAddress : 0;
            const uint32_t materialIndex = materials.Add(VisibilityBuffer::MakeMaterialEntry(materialData, instance.ShadingParams));
            uint32_t paramsIndex = std::numeric_limits<uint32_t>::max();
            const auto firstRecord = records.size();
            for (const MeshIndexChunk& chunk : chunks)
            {
                const uint32_t recordNumber = recordBase + static_cast<uint32_t>(records.size());
                if (!VisibilityBuffer::IsValidRecordNumber(recordNumber))
                {
                    ++m_Stats.DroppedChunks;
                    continue;
                }

                VisibilityBuffer::DrawRecord record = MakeChunkRecord(VisibilityBuffer::RecordKind::SkinnedChunk,
                                                                      instanceIndex,
                                                                      materialIndex,
                                                                      chunk.IndexCount / 3u,
                                                                      chunk.FirstIndex,
                                                                      0u);
                // 頂点のアドレスはインスタンスの先頭まで加算済みなので、記録の頂点の基点は0にする（二重に加えない）
                record.VertexAddress = instance.CurrentVertexAddress;
                record.IndexAddress = indexAddress;
                record.PreviousVertexAddress = instance.PreviousVertexAddress;
                if (!VisibilityBuffer::IsValidRecord(record))
                {
                    ++m_Stats.DroppedChunks;
                    continue;
                }
                if (paramsIndex == std::numeric_limits<uint32_t>::max())
                {
                    // 生の 4 成分を描画ごとに 1 つ用意し、同じ描画の塊から共有する。
                    SkinnedVertexAnimParams params;
                    std::memcpy(params.Values, instance.ShadingParams, sizeof(params.Values));
                    paramsIndex = static_cast<uint32_t>(m_SkinnedVertexAnimParamsScratch.size());
                    m_SkinnedVertexAnimParamsScratch.push_back(params);
                }
                record.Reserved = paramsIndex;
                records.push_back(record);
                extraVertexAddresses.push_back(extraVertexAddress);

                ChunkDraw draw;
                draw.IndexBuffer = instance.IndexBuffer;
                draw.IndexCount = chunk.IndexCount;
                draw.FirstIndex = chunk.FirstIndex;
                draw.VertexOffset = static_cast<int32_t>(instance.VertexBase);
                draw.RecordNumber = recordNumber;
                draws.push_back(draw);
                ++m_Stats.SkinnedRecords;
            }
            if (records.size() > firstRecord)
            {
                ++m_Work.SkinnedRecordedDrawCount;
            }
        }
    }

    void VisibilityRasterPass::ReleaseStaleFrameSlotDescriptors(FrameSlot& slot,
                                                                  const MegaGeometryPass::VisibilityDrawPlan* plan)
    {
        // 未使用の組は同じ枠の前の提出を GPU が読み終えている。現在の提出で使った組は触らない。
        const auto stale = [](const Container::TWeakPtr<RHI::IBuffer>& bound, const RHI::BufferPtr& current)
        {
            return !bound.expired() &&
                   (!current || bound.owner_before(current) || current.owner_before(bound));
        };
        const RHI::BufferPtr empty;
        const RHI::BufferPtr& instance = plan ? plan->InstanceBuffer : empty;
        const RHI::BufferPtr& mesh = plan ? plan->MeshBuffer : empty;
        const RHI::BufferPtr& indirect = plan ? plan->IndirectBuffer : empty;
        const RHI::BufferPtr& drawInfo = plan ? plan->DrawInfoBuffer : empty;
        const RHI::BufferPtr& drawExtra = plan ? plan->DrawExtraBuffer : empty;
        if (stale(slot.MegaInstanceBinding, instance) || stale(slot.MegaMeshBinding, mesh) ||
            stale(slot.MegaDrawInfoBinding, drawInfo))
        {
            slot.MegaSet.reset();
            slot.MegaInstanceBinding.reset();
            slot.MegaMeshBinding.reset();
            slot.MegaDrawInfoBinding.reset();
        }
        if (stale(slot.RecordIndirectBinding, indirect) || stale(slot.RecordDrawInfoBinding, drawInfo) ||
            stale(slot.RecordDrawExtraBinding, drawExtra) || stale(slot.RecordTableBinding, m_RecordTable) ||
            stale(slot.RecordExtraAddressBinding, m_ExtraVertexAddressTable))
        {
            slot.RecordSet.reset();
            slot.RecordIndirectBinding.reset();
            slot.RecordDrawInfoBinding.reset();
            slot.RecordDrawExtraBinding.reset();
            slot.RecordTableBinding.reset();
            slot.RecordExtraAddressBinding.reset();
        }
        if (stale(slot.MeshRecordTableBinding, m_RecordTable))
        {
            slot.MeshSet.reset();
            slot.MeshRecordTableBinding.reset();
        }
        if (stale(slot.SkinnedRecordTableBinding, m_RecordTable))
        {
            slot.SkinnedSet.reset();
            slot.SkinnedRecordTableBinding.reset();
        }
    }

    VisibilityRasterPass::PrepareResult VisibilityRasterPass::PrepareFrame(const MegaGeometryPass::VisibilityDrawPlan* plan)
    {
        ViewRenderContext& context = *m_Work.Context;
        const CameraProxy* camera = m_Work.Camera;
        const bool bHasPlan = plan != nullptr;

        // 描くものの記録と描画を集める（MegaGeometry の記録の枠 → 手続き → スキニングの順に番号を振る）
        const uint32_t megaSlots = bHasPlan ? plan->RecordSlots : 0u;
        const uint32_t recordBase = 1u + megaSlots;
        VariableArray<VisibilityBuffer::DrawRecord>& cpuRecords = m_Work.CpuRecords;
        VariableArray<uint64_t>& cpuExtraVertexAddresses = m_Work.CpuExtraVertexAddresses;
        VariableArray<ChunkDraw>& meshDraws = m_Work.MeshDraws;
        VariableArray<ChunkDraw>& skinnedDraws = m_Work.SkinnedDraws;

        // フレームの材質の表: MegaGeometry の区間 → 手続き → スキニングの順に、実物の材質を 0 から詰めた番号にする
        m_MaterialTable.Clear();
        m_MaterialTerrainScratch.clear();
        m_SkinnedVertexAnimParamsScratch.clear();
        VariableArray<uint32_t>& sectionMaterials = m_SectionMaterialScratch;
        sectionMaterials.clear();
        if (bHasPlan && camera)
        {
            sectionMaterials.reserve(plan->Sections.size());
            for (const MegaGeometryPass::VisibilityDrawPlan::Section& section : plan->Sections)
            {
                const uint32_t materialIndex = m_MaterialTable.Add(VisibilityBuffer::MakeMaterialEntry(section.Material));
                sectionMaterials.push_back(materialIndex);
                // 地形の混ぜ合わせ（と地形の面の印）は表の件に入りきらないので、同じ添え字の並びで材質の解決へ渡す
                // （予備の番号へ寄せた件は渡さない）
                if (section.Material.TerrainBlend.IsTerrainSurface() && materialIndex != m_MaterialTable.GetFallbackIndex())
                {
                    if (m_MaterialTerrainScratch.size() <= materialIndex)
                    {
                        m_MaterialTerrainScratch.resize(static_cast<size_t>(materialIndex) + 1u);
                    }
                    m_MaterialTerrainScratch[materialIndex] = section.Material.TerrainBlend;
                }
                for (const auto &owner : section.Material.TextureOwners)
                {
                    m_LastMaterialOwners.push_back(owner);
                }
            }
        }
        if (camera)
        {
            CollectProceduralChunks(context, recordBase, m_MaterialTable, cpuRecords, cpuExtraVertexAddresses, meshDraws);
            CollectSkinnedChunks(context, recordBase, m_MaterialTable, cpuRecords, cpuExtraVertexAddresses, skinnedDraws);
        }
        m_Work.bHasMegaDraw = bHasPlan && camera && megaSlots > 0 && VisibilityBuffer::IsValidRecordNumber(megaSlots) &&
                              plan->InstanceBuffer && plan->DrawInfoBuffer && plan->DrawExtraBuffer &&
                              plan->IndirectBuffer && plan->CountBuffer && plan->SectionBuffer && plan->RecordSectionBuffer;
        const bool bHasMegaDraw = m_Work.bHasMegaDraw;
        m_FrameSlots.BeginFrame(context.FrameIndex, context.ResolveRenderFrameSerial());
        m_FrameSlots.ForEachIdleInActiveSlot([this, plan, bHasMegaDraw](FrameSlot& idle)
        {
            ReleaseStaleFrameSlotDescriptors(idle, bHasMegaDraw ? plan : nullptr);
        });
        if (!camera || (!bHasMegaDraw && cpuRecords.empty()))
        {
            return PrepareResult::ClearOnly;
        }

        const uint32_t totalSlots = recordBase + static_cast<uint32_t>(cpuRecords.size());
        const uint32_t recordCapacityCeiling = bHasMegaDraw && plan->bCompactRecords
            ? static_cast<uint32_t>(std::min<uint64_t>(1ull + plan->RecordSlotCeiling + cpuRecords.size(),
                                                       std::numeric_limits<uint32_t>::max()))
            : 0u;
        m_Stats.MegaCommandSlots = bHasMegaDraw ? megaSlots : 0u;
        m_Stats.TotalSlots = totalSlots;

        FrameSlot& slot = m_FrameSlots.Acquire();
        m_Work.Slot = &slot;
        m_MaterialTable.BuildGpuEntriesInto(m_MaterialEntryScratch);
        const VariableArray<VisibilityBuffer::MaterialEntry>& materialEntries = m_MaterialEntryScratch;
        m_Stats.MaterialUnique = m_MaterialTable.GetUniqueCount();
        m_Stats.MaterialLimit = m_MaterialTable.GetLimit();
        m_Stats.MaterialOverflowed = m_MaterialTable.GetOverflowedCount();
        if (!EnsureFrameSlot(slot,
                             totalSlots,
                             recordCapacityCeiling,
                             bHasMegaDraw ? plan->SectionCount : 1u,
                             bHasMegaDraw ? plan->SectionCount * plan->PassCount : 1u,
                             static_cast<uint32_t>(cpuRecords.size()),
                             static_cast<uint32_t>(materialEntries.size()),
                             static_cast<uint32_t>(m_SkinnedVertexAnimParamsScratch.size())))
        {
            NORVES_LOG_ERROR("VisibilityRasterPass", "ビジビリティバッファの資源を用意できませんでした");
            return PrepareResult::Failed;
        }

        // view・projection と頂点アニメの時刻（3 種類の頂点シェーダーで共通）
        {
            const CameraViewConstants cameraConstants =
                CameraViewConstants::BuildForDevice(*camera, context.GetActiveAspectRatio(), context.Device);
            VisFrameConstants frameData{};
            cameraConstants.CopyShaderView(frameData.View);
            cameraConstants.CopyShaderProjection(frameData.Projection);
            MakeVertexAnimationTimeConstants(context.ExtensionFrame, context.bVertexAnimationTestDisplacement,
                                             frameData.VertexAnimTime);
            slot.FrameUniform->Update(&frameData, sizeof(frameData));
        }

        // 手続き・スキニングの記録と拡張頂点のアドレスは、どちらも MegaGeometry の直後から転送する。
        m_Work.UploadRecordBase = recordBase;
        if (!cpuRecords.empty())
        {
            const uint64_t count = cpuRecords.size();
            slot.RecordUpload->Update(cpuRecords.data(), count * RecordBytes, 0);
            slot.ExtraVertexAddressUpload->Update(cpuExtraVertexAddresses.data(),
                                                  count * VisibilityBuffer::EXTRA_VERTEX_ADDRESS_BYTES, 0);
        }
        const uint64_t tableBytes = static_cast<uint64_t>(totalSlots) * RecordBytes;
        m_Work.TableBytes = tableBytes;

        // 材質の表（ホストが書く。材質の解決が記録の MaterialIndex で引く）
        if (!materialEntries.empty())
        {
            slot.MaterialTable->Update(materialEntries.data(),
                                       static_cast<uint64_t>(materialEntries.size()) * sizeof(VisibilityBuffer::MaterialEntry));
        }

        // スキンの生の値の表はホストが書き、ラスタと解決が記録の Reserved から引く。
        if (!m_SkinnedVertexAnimParamsScratch.empty())
        {
            slot.SkinnedVertexAnimParamsTable->Update(
                m_SkinnedVertexAnimParamsScratch.data(),
                static_cast<uint64_t>(m_SkinnedVertexAnimParamsScratch.size()) * sizeof(SkinnedVertexAnimParams));
        }

        // MegaGeometry の記録は、そのフレームに積まれたコマンドから GPU が書く（計算は RecordMegaRecords）。
        // ここでは、計算が読む区間のアドレス・材質の番号・パラメータと、ディスクリプタセットをホストで書く
        if (bHasMegaDraw)
        {
            VariableArray<uint32_t>& addresses = m_Work.SectionAddresses;
            addresses.clear();
            addresses.reserve(static_cast<size_t>(plan->SectionCount) * 4u);
            for (const MegaGeometryPass::VisibilityDrawPlan::Section& section : plan->Sections)
            {
                const uint64_t vertexAddress = section.VertexBuffer ? section.VertexBuffer->GetDeviceAddress() : 0ull;
                const uint64_t indexAddress = section.IndexBuffer ? section.IndexBuffer->GetDeviceAddress() : 0ull;
                addresses.push_back(static_cast<uint32_t>(vertexAddress & 0xFFFFFFFFull));
                addresses.push_back(static_cast<uint32_t>(vertexAddress >> 32));
                addresses.push_back(static_cast<uint32_t>(indexAddress & 0xFFFFFFFFull));
                addresses.push_back(static_cast<uint32_t>(indexAddress >> 32));
            }
            slot.SectionAddresses->Update(addresses.data(), addresses.size() * sizeof(uint32_t));

            // 区間ごとの材質の表の番号（plan.Sections と同じ並び）
            slot.SectionMaterials->Update(sectionMaterials.data(), sectionMaterials.size() * sizeof(uint32_t));

            // z・w: 詰めた経路では、記録用のコマンドの先頭と、区間の表の y を数に使う印（visbuffer_records*.comp）
            const uint32_t params[4] = {plan->SectionCount, plan->SectionCount * plan->PassCount, plan->RecordCommandBase,
                                        plan->bCompactRecords ? 1u : 0u};
            slot.RecordParams->Update(params, sizeof(params));

            slot.RecordSet->BindConstantBuffer(0, slot.RecordParams, 0, RecordParamsBytes);
            slot.RecordSet->BindStorageBuffer(1, plan->IndirectBuffer, 0, ClampBindSize(plan->IndirectBuffer->GetSize()));
            slot.RecordSet->BindStorageBuffer(2, plan->CountBuffer, 0, ClampBindSize(plan->CountBuffer->GetSize()));
            slot.RecordSet->BindStorageBuffer(3, plan->RecordSectionBuffer, plan->RecordSectionOffset,
                                              ClampBindSize(plan->RecordSectionBytes));
            slot.RecordSet->BindStorageBuffer(4, plan->DrawInfoBuffer, 0, ClampBindSize(plan->DrawInfoBuffer->GetSize()));
            slot.RecordSet->BindStorageBuffer(5, slot.SectionAddresses, 0, ClampBindSize(addresses.size() * sizeof(uint32_t)));
            slot.RecordSet->BindStorageBuffer(6, m_RecordTable, 0, ClampBindSize(tableBytes));
            slot.RecordSet->BindStorageBuffer(7, slot.SectionMaterials, 0, ClampBindSize(sectionMaterials.size() * sizeof(uint32_t)));
            slot.RecordSet->BindStorageBuffer(8, slot.RecordArgs, 0, ClampBindSize(slot.RecordArgs->GetSize()));
            slot.RecordSet->BindStorageBuffer(9, plan->DrawExtraBuffer, 0, ClampBindSize(plan->DrawExtraBuffer->GetSize()));
            const uint64_t extraTableBytes = static_cast<uint64_t>(totalSlots) * VisibilityBuffer::EXTRA_VERTEX_ADDRESS_BYTES;
            slot.RecordSet->BindStorageBuffer(10, m_ExtraVertexAddressTable, 0, ClampBindSize(extraTableBytes));
            slot.RecordSet->Update();
            slot.RecordIndirectBinding = plan->IndirectBuffer;
            slot.RecordDrawInfoBinding = plan->DrawInfoBuffer;
            slot.RecordDrawExtraBinding = plan->DrawExtraBuffer;
            slot.RecordTableBinding = m_RecordTable;
            slot.RecordExtraAddressBinding = m_ExtraVertexAddressTable;

            m_Work.MegaInstanceBuffer = plan->InstanceBuffer;
            m_Work.MegaInstanceBytes = plan->InstanceBufferBytes;
            m_Work.MegaMeshBuffer = plan->MeshBuffer;
            m_Work.MegaMeshBytes = plan->MeshBufferBytes;
        }

        // 描画のディスクリプタセット
        if (bHasMegaDraw)
        {
            slot.MegaSet->BindConstantBuffer(0, slot.FrameUniform, 0, FrameUniformBytes);
            slot.MegaSet->BindStorageBuffer(1, plan->InstanceBuffer, 0, ClampBindSize(plan->InstanceBufferBytes));
            slot.MegaSet->BindStorageBuffer(MegaMeshTableBinding, plan->MeshBuffer, 0, ClampBindSize(plan->MeshBufferBytes));
            slot.MegaSet->BindStorageBuffer(2, plan->DrawInfoBuffer, 0, ClampBindSize(plan->DrawInfoBuffer->GetSize()));
            slot.MegaSet->BindStorageBuffer(3, plan->DrawInfoBuffer, 0, ClampBindSize(plan->DrawInfoBuffer->GetSize()));
            slot.MegaSet->Update();
            slot.MegaInstanceBinding = plan->InstanceBuffer;
            slot.MegaMeshBinding = plan->MeshBuffer;
            slot.MegaDrawInfoBinding = plan->DrawInfoBuffer;
        }
        m_Work.bDrawMesh = !meshDraws.empty();
        if (m_Work.bDrawMesh)
        {
            slot.MeshSet->BindConstantBuffer(0, slot.FrameUniform, 0, FrameUniformBytes);
            slot.MeshSet->BindStorageBuffer(1, context.InstanceDataBuffer, 0, ClampBindSize(context.InstanceDataBuffer->GetSize()));
            slot.MeshSet->BindStorageBuffer(2, m_RecordTable, 0, ClampBindSize(tableBytes));
            slot.MeshSet->BindStorageBuffer(3, m_RecordTable, 0, ClampBindSize(tableBytes));
            // メッシュの表は読まないが、同じ形のセットなので有効なバッファを結んでおく
            slot.MeshSet->BindStorageBuffer(MegaMeshTableBinding, m_RecordTable, 0, ClampBindSize(tableBytes));
            slot.MeshSet->Update();
            slot.MeshRecordTableBinding = m_RecordTable;
        }
        const RHI::BufferPtr& skinnedVertices = m_Work.SkinnedVertices;
        m_Work.bDrawSkinned = !skinnedDraws.empty() && skinnedVertices;
        if (m_Work.bDrawSkinned)
        {
            slot.SkinnedSet->BindConstantBuffer(0, slot.FrameUniform, 0, FrameUniformBytes);
            slot.SkinnedSet->BindStorageBuffer(1, skinnedVertices, 0, ClampBindSize(skinnedVertices->GetSize()));
            slot.SkinnedSet->BindStorageBuffer(2, m_RecordTable, 0, ClampBindSize(tableBytes));
            slot.SkinnedSet->BindStorageBuffer(3, slot.SkinnedVertexAnimParamsTable, 0,
                                               ClampBindSize(m_SkinnedVertexAnimParamsScratch.size() * sizeof(SkinnedVertexAnimParams)));
            slot.SkinnedSet->BindStorageBuffer(MegaMeshTableBinding, m_RecordTable, 0, ClampBindSize(tableBytes));
            slot.SkinnedSet->Update();
            slot.SkinnedRecordTableBinding = m_RecordTable;
        }
        return PrepareResult::Ready;
    }

    void VisibilityRasterPass::RecordClearOnlyRenderPass()
    {
        // 描くものが無いフレームも、ID を空で消して ShaderResource へ渡す
        RHI::ICommandList* commandList = m_Work.CommandList;
        commandList->BeginRenderPass(m_RenderPass, m_Framebuffer);
        commandList->SetViewport(m_Work.Viewport);
        commandList->SetScissor(m_Work.Scissor);
        commandList->EndRenderPass();
    }

    void VisibilityRasterPass::TransitionRecordTables(RHI::ResourceState state)
    {
        m_Work.CommandList->BufferBarrier(m_RecordTable, m_RecordState, state);
        m_Work.CommandList->BufferBarrier(m_ExtraVertexAddressTable, m_ExtraVertexAddressState, state);
        m_RecordState = state;
        m_ExtraVertexAddressState = state;
    }

    bool VisibilityRasterPass::RecordCpuRecordUpload()
    {
        RHI::ICommandList* commandList = m_Work.CommandList;
        const uint64_t count = m_Work.CpuRecords.size();
        if (count == 0)
        {
            return false;
        }

        FrameSlot& slot = *m_Work.Slot;
        const uint64_t base = m_Work.UploadRecordBase;
        constexpr uint32_t addressBytes = VisibilityBuffer::EXTRA_VERTEX_ADDRESS_BYTES;
        TransitionRecordTables(RHI::ResourceState::CopyDest);
        commandList->CopyBuffer(slot.RecordUpload, m_RecordTable, count * RecordBytes, 0, base * RecordBytes);
        commandList->CopyBuffer(slot.ExtraVertexAddressUpload, m_ExtraVertexAddressTable,
                                count * addressBytes, 0, base * addressBytes);
        TransitionRecordTables(RHI::ResourceState::GenericRead);
        return true;
    }

    void VisibilityRasterPass::RecordMegaRecords(const MegaGeometryPass::VisibilityDrawPlan& plan, const char* timestampName)
    {
        RHI::ICommandList* commandList = m_Work.CommandList;
        FrameSlot& slot = *m_Work.Slot;
        ScopedGpuTimestamp gpuTimestamp(commandList, timestampName);

        // コマンド・カウンタを計算が読めるようにする（描画情報と拡張の位置は GenericRead で渡される）
        commandList->BufferBarrier(plan.IndirectBuffer, m_Work.IndirectState, RHI::ResourceState::GenericRead);
        commandList->BufferBarrier(plan.CountBuffer, m_Work.IndirectState, RHI::ResourceState::GenericRead);
        m_Work.IndirectState = RHI::ResourceState::GenericRead;

        // 区間ごとに積まれたコマンドの数から、記録を書く計算の dispatch の引数を作る（1 スレッドの小さな計算）
        commandList->BufferBarrier(slot.RecordArgs, slot.RecordArgsState, RHI::ResourceState::UnorderedAccess);
        commandList->SetPipeline(m_RecordArgsPipeline);
        commandList->SetDescriptorSet(slot.RecordSet, 0);
        commandList->Dispatch(1u, 1u, 1u);
        commandList->BufferBarrier(slot.RecordArgs, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::GenericRead);
        slot.RecordArgsState = RHI::ResourceState::GenericRead;

        // 積まれたコマンドの数だけのワークグループで記録を書く
        TransitionRecordTables(RHI::ResourceState::UnorderedAccess);
        commandList->SetPipeline(m_RecordsPipeline);
        commandList->SetDescriptorSet(slot.RecordSet, 0);
        if (!commandList->DispatchIndirect(slot.RecordArgs, 0))
        {
            // 間接 dispatch を断るコマンドリスト: 区間の容量から数えた上限のグループ数で直接 dispatch する。
            // 余りのグループはシェーダーが引数の合計（[3]）で捨てる
            uint64_t groupLimit = 0;
            if (plan.bCompactRecords)
            {
                // 詰めた経路: 区間の表の要素ごとの範囲は記録の枠を分け合うので、枠の数と要素ごとの端数のグループの和が上限
                groupLimit = (static_cast<uint64_t>(plan.RecordSlots) + RecordThreadsPerGroup - 1u) / RecordThreadsPerGroup +
                             static_cast<uint64_t>(plan.SectionCount) * std::max(plan.PassCount, 1u);
            }
            else
            {
                for (const MegaGeometryPass::VisibilityDrawPlan::Section& section : plan.Sections)
                {
                    groupLimit += (static_cast<uint64_t>(section.Capacity) + RecordThreadsPerGroup - 1u) / RecordThreadsPerGroup;
                }
                groupLimit *= std::max(plan.PassCount, 1u);
            }
            groupLimit = std::max<uint64_t>(groupLimit, 1u);
            const uint32_t groupsX = static_cast<uint32_t>(std::min<uint64_t>(groupLimit, RecordMaxGroupsX));
            const uint32_t groupsY = static_cast<uint32_t>((groupLimit + RecordMaxGroupsX - 1u) / RecordMaxGroupsX);
            commandList->Dispatch(groupsX, groupsY, 1u);
            if (!m_bLoggedRecordsDirectFallback)
            {
                m_bLoggedRecordsDirectFallback = true;
                NORVES_LOG_WARNING("VisibilityRasterPass",
                                   "VIS_RASTER_RECORDS_DIRECT_FALLBACK groups=%llu "
                                   "間接 dispatch を断られたため、記録の計算を直接の "
                                   "dispatch で走らせます",
                                   static_cast<unsigned long long>(groupLimit));
            }
        }
        TransitionRecordTables(RHI::ResourceState::GenericRead);
    }

    void VisibilityRasterPass::RecordMegaDraws(const MegaGeometryPass::VisibilityDrawPlan& plan,
                                               uint32_t firstPass,
                                               uint32_t endPass)
    {
        RHI::ICommandList* commandList = m_Work.CommandList;
        RHI::PipelinePtr boundPipeline = m_Work.MegaPipeline;
        commandList->SetPipeline(boundPipeline);
        commandList->SetDescriptorSet(m_Work.Slot->MegaSet, 0);
        const bool bMultiDrawIndirect = m_Device && m_Device->GetCapabilities().bMultiDrawIndirect;
        for (uint32_t passIndex = firstPass; passIndex < endPass; ++passIndex)
        {
            // 区間の名前は MegaGeometryPass の予備の描画と同じ（off と比べられる）
            ScopedGpuTimestamp drawTimestamp(commandList, passIndex == 0 ? "MegaGeometryDraw1" : "MegaGeometryDraw2");
            for (uint32_t sectionIndex = 0; sectionIndex < plan.Sections.size(); ++sectionIndex)
            {
                const MegaGeometryPass::VisibilityDrawPlan::Section& section = plan.Sections[sectionIndex];
                if (section.bRasterOnly || section.Capacity == 0 || !section.VertexBuffer || !section.IndexBuffer)
                {
                    continue;
                }
                const RHI::PipelinePtr& pipeline = section.bLodCrossfade
                    ? (section.Material.bTwoSided ? m_Work.MegaTwoSidedCrossfadePipeline : m_Work.MegaCrossfadePipeline)
                    : (section.Material.bTwoSided ? m_Work.MegaTwoSidedPipeline : m_Work.MegaPipeline);
                if (pipeline != boundPipeline)
                {
                    // 両方のレイアウトは同一なので、結んだ記述子セットは切り替え後も有効。
                    commandList->SetPipeline(pipeline);
                    boundPipeline = pipeline;
                }
                commandList->SetVertexBuffer(section.VertexBuffer, 0, 0);
                commandList->SetIndexBuffer(section.IndexBuffer, 0);

                const uint64_t commandOffsetBytes =
                    (static_cast<uint64_t>(passIndex) * plan.CommandsPerPass + section.CommandBase) * IndirectCommandBytes;
                if (plan.bUseIndirectCount)
                {
                    commandList->DrawIndexedIndirectCount(
                        plan.IndirectBuffer, commandOffsetBytes,
                        plan.CountBuffer,
                        static_cast<uint64_t>(passIndex * plan.SectionCount + sectionIndex) * sizeof(uint32_t),
                        section.Capacity,
                        IndirectCommandBytes);
                }
                else if (bMultiDrawIndirect)
                {
                    commandList->DrawIndexedIndirect(plan.IndirectBuffer, commandOffsetBytes, section.Capacity,
                                                     IndirectCommandBytes);
                }
                else
                {
                    for (uint32_t i = 0; i < section.Capacity; ++i)
                    {
                        commandList->DrawIndexedIndirect(plan.IndirectBuffer,
                                                         commandOffsetBytes + static_cast<uint64_t>(i) * IndirectCommandBytes,
                                                         1, IndirectCommandBytes);
                    }
                }
            }
        }
    }

    void VisibilityRasterPass::RecordChunkDraws()
    {
        if (!m_Work.bDrawMesh && !m_Work.bDrawSkinned)
        {
            return;
        }

        RHI::ICommandList* commandList = m_Work.CommandList;
        FrameSlot& slot = *m_Work.Slot;
        ScopedGpuTimestamp gpuTimestamp(commandList, "VisRasterChunks");

        if (m_Work.bDrawMesh)
        {
            commandList->SetPipeline(m_Work.MeshPipeline);
            commandList->SetDescriptorSet(slot.MeshSet, 0);
            const RHI::IBuffer* boundVertex = nullptr;
            const RHI::IBuffer* boundIndex = nullptr;
            for (const ChunkDraw& draw : m_Work.MeshDraws)
            {
                if (draw.VertexBuffer.get() != boundVertex)
                {
                    commandList->SetVertexBuffer(draw.VertexBuffer, 0, 0);
                    boundVertex = draw.VertexBuffer.get();
                }
                if (draw.IndexBuffer.get() != boundIndex)
                {
                    commandList->SetIndexBuffer(draw.IndexBuffer, 0);
                    boundIndex = draw.IndexBuffer.get();
                }
                commandList->DrawIndexedInstanced(draw.IndexCount, 1, draw.FirstIndex, draw.VertexOffset, draw.RecordNumber);
            }
        }

        if (m_Work.bDrawSkinned)
        {
            commandList->SetPipeline(m_Work.SkinnedPipeline);
            commandList->SetDescriptorSet(slot.SkinnedSet, 0);
            const RHI::IBuffer* boundIndex = nullptr;
            for (const ChunkDraw& draw : m_Work.SkinnedDraws)
            {
                if (draw.IndexBuffer.get() != boundIndex)
                {
                    commandList->SetIndexBuffer(draw.IndexBuffer, 0);
                    boundIndex = draw.IndexBuffer.get();
                }
                commandList->DrawIndexedInstanced(draw.IndexCount, 1, draw.FirstIndex, draw.VertexOffset, draw.RecordNumber);
            }
            // 描画を記録できたときだけ、同じフレームの別のビューポートと合算する。
            const uint64_t frameSerial = m_Work.Context->ResolveRenderFrameSerial();
            if (m_RecordedSkinnedDrawSerial != frameSerial)
            {
                m_RecordedSkinnedDrawSerial = frameSerial;
                m_RecordedSkinnedDrawCount = 0;
            }
            m_RecordedSkinnedDrawCount += m_Work.SkinnedRecordedDrawCount;
        }
    }

    void VisibilityRasterPass::RecordFirstPassDraws(RHI::ICommandList* /*commandList*/,
                                                    const MegaGeometryPass::VisibilityDrawPlan& plan)
    {
        m_Work.bSinkUsed = true;
        if (PrepareFrame(&plan) != PrepareResult::Ready)
        {
            // 描くものが無い・準備できない: ID を空で消すだけ（MegaGeometryPass の HZB は空の深度から作られ、判定は描く側に倒れる）
            RecordClearOnlyRenderPass();
            return;
        }

        RHI::ICommandList* commandList = m_Work.CommandList;
        FrameSlot& slot = *m_Work.Slot;

        // ホストが書いた記録（手続き・スキニング）を表へコピーし、頂点シェーダーが読めるようにする。
        // MegaGeometry の範囲は、1 パス目のソフトウェアラスタの前と 2 パス目のカリングの後に計算が書く。
        if (!RecordCpuRecordUpload())
        {
            TransitionRecordTables(RHI::ResourceState::GenericRead);
        }

        // 64bit のバッファを空で埋める（ソフトウェアラスタが書く前。1 回目の合流が読む）
        RecordMergeClear();

        // 1 回目: 手続き・スキニングの塊と MegaGeometry の 1 パス目。この深度から MegaGeometryPass が HZB を作る
        commandList->BeginRenderPass(m_RenderPass, m_Framebuffer);
        commandList->SetViewport(m_Work.Viewport);
        commandList->SetScissor(m_Work.Scissor);
        RecordChunkDraws();
        if (m_Work.bHasMegaDraw)
        {
            RecordMegaDraws(plan, 0, 1);
        }
        commandList->EndRenderPass();
        m_Work.bStagedReady = true;
    }

    bool VisibilityRasterPass::PrepareSwRaster()
    {
        // ソフトに回したクラスタは、ソフトの dispatch と合流でしか ID・深度へ入らない。両方の資源（2 パス分）を
        // カリングの前に作れたフレームだけ、カリングにハードの描画を空振りにさせる（2 パスの遮蔽で振り分けるフレームだけ呼ばれる）
        m_Work.bSwRasterResources = m_Work.bMerge && m_SwRaster.IsReady() && m_Merge.ReserveFrameResources(2) &&
                                    m_SwRaster.ReserveFrameResources(2);
        return IsSwRasterAvailable();
    }

    bool VisibilityRasterPass::IsSwRasterAvailable() const
    {
        // m_Work.bMerge・bSwRasterResources は Execute が MegaGeometryPass の記録を駆動する前に決める（ワイヤーフレーム・
        // バッファを用意できないフレーム、ソフトの dispatch と合流の資源を先に作れなかったフレームは false）
        return m_Work.bMerge && m_Work.bSwRasterResources && m_SwRaster.IsReady();
    }

    void VisibilityRasterPass::RecordMergeBeforeHiZ(RHI::ICommandList* /*commandList*/,
                                                    const MegaGeometryPass::VisibilityDrawPlan& plan)
    {
        if (!m_Work.bStagedReady)
        {
            return;
        }

        // ソフトウェアラスタ（1 パス目）: 1 パス目のコマンドの記録を書いて、小さいクラスタを 64bit のバッファへ描く。
        // ハードのコマンドは空振りにしてあるので、ここで描かなければそのクラスタは HZB の元の深度にも入らない。
        // ソフトが走らないフレーム（ワイヤーフレーム・パイプラインの失敗など。カリングは振り分けるだけでハードがすべて描く）は、記録も戻しも要らない
        if (m_Work.bHasMegaDraw && plan.SwRasterBuffer && IsSwRasterAvailable())
        {
            RHI::ICommandList* commandList = m_Work.CommandList;
            RecordMegaRecords(plan, "VisRasterRecords1");
            RecordSwRaster(plan, 0, "VisRasterSw1");

            // 2 パス目のカリングが、コマンド・カウンタ・描画情報へ続けて書く（読み取りの後に書き込みを並べる）。
            // カリングは書いた後 IndirectArgument（描画情報は GenericRead）へ進めるので、次の記録の元の状態は IndirectArgument
            commandList->BufferBarrier(plan.IndirectBuffer, m_Work.IndirectState, RHI::ResourceState::UnorderedAccess);
            commandList->BufferBarrier(plan.CountBuffer, m_Work.IndirectState, RHI::ResourceState::UnorderedAccess);
            commandList->BufferBarrier(plan.DrawInfoBuffer, RHI::ResourceState::GenericRead, RHI::ResourceState::UnorderedAccess);
            m_Work.IndirectState = RHI::ResourceState::IndirectArgument;
        }

        // 1 回目の描画の後の深度（HZB の元）へ、64bit のバッファの値を合流させる
        RecordMergePass("VisRasterMerge1");
    }

    void VisibilityRasterPass::RecordSecondPassDraws(RHI::ICommandList* /*commandList*/,
                                                     const MegaGeometryPass::VisibilityDrawPlan& plan)
    {
        if (!m_Work.bStagedReady || !m_Work.bHasMegaDraw)
        {
            return;
        }

        // 2 パス目のカリングの結果から MegaGeometry の記録を書き、2 回目の render pass で 2 パス目を描く
        RecordMegaRecords(plan);
        RHI::ICommandList* commandList = m_Work.CommandList;
        commandList->BeginRenderPass(m_SecondRenderPass, m_SecondFramebuffer);
        commandList->SetViewport(m_Work.Viewport);
        commandList->SetScissor(m_Work.Scissor);
        RecordMegaDraws(plan, 1, 2);
        commandList->EndRenderPass();

        // ソフトウェアラスタ（2 パス目）。記録は RecordMegaRecords が全パスぶん書き直した後（1 パス目のぶんは同じ値）
        if (plan.SwRasterBuffer)
        {
            RecordSwRaster(plan, 1, "VisRasterSw2");
        }

        // 2 パス目の後の ID・深度へ、64bit のバッファの値（1 パス目・2 パス目のぶん）を合流させる
        RecordMergePass("VisRasterMerge2");
    }

    bool VisibilityRasterPass::RecordSwRaster(const MegaGeometryPass::VisibilityDrawPlan& plan,
                                              uint32_t passIndex,
                                              const char* timestampName)
    {
        if (!IsSwRasterAvailable() || !m_Work.bHasMegaDraw || !plan.SwRasterBuffer || plan.SwRasterCapacity == 0)
        {
            return false;
        }

        RHI::ICommandList* commandList = m_Work.CommandList;
        ScopedGpuTimestamp gpuTimestamp(commandList, timestampName);

        // 64bit のバッファを atomicMin で書ける状態へ（合流が読み終えた GenericRead から）
        if (!m_Merge.RecordBeginSoftwareWrite(commandList))
        {
            return false;
        }
        // 一覧を、間接 dispatch の引数と読み取りに使う状態へ（カリングが書き終えた UnorderedAccess から）
        commandList->BufferBarrier(plan.SwRasterBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::GenericRead);
        // 統計を数えるフレームは、カリングが書いた統計の後にソフトの dispatch が続けて足す（UnorderedAccess のまま書き込みの順を並べる）
        if (plan.bStatsEnabled && plan.StatsBuffer)
        {
            commandList->BufferBarrier(plan.StatsBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
        }

        VisibilitySwRaster::Inputs inputs;
        inputs.FrameUniform = m_Work.Slot->FrameUniform;
        inputs.InstanceBuffer = plan.InstanceBuffer;
        inputs.InstanceBufferBytes = plan.InstanceBufferBytes;
        inputs.MeshBuffer = plan.MeshBuffer;
        inputs.MeshBufferBytes = plan.MeshBufferBytes;
        inputs.RecordTable = m_RecordTable;
        inputs.RecordTableBytes = m_Work.TableBytes;
        inputs.KeyBuffer = m_Merge.GetKeyBuffer();
        inputs.KeyWidth = m_Merge.GetKeyWidth();
        inputs.KeyHeight = m_Merge.GetKeyHeight();
        inputs.List = plan.SwRasterBuffer;
        inputs.ListCapacity = plan.SwRasterCapacity;
        inputs.SwRasterMaxPixels = plan.SwRasterMaxPixels;
        inputs.Stats = plan.StatsBuffer;
        inputs.bStatsEnabled = plan.bStatsEnabled;
        inputs.Viewport = m_Work.Viewport;
        inputs.Scissor = m_Work.Scissor;
        const bool bRecorded = m_SwRaster.RecordDispatch(commandList, passIndex, inputs);

        // 一覧は次のカリング（2 パス目）・最後の Common への戻しが続けて扱うので UnorderedAccess へ戻す。
        // 64bit のバッファの書き込みは、合流の読み取りへ見せる
        commandList->BufferBarrier(plan.SwRasterBuffer, RHI::ResourceState::GenericRead, RHI::ResourceState::UnorderedAccess);
        if (plan.bStatsEnabled && plan.StatsBuffer)
        {
            commandList->BufferBarrier(plan.StatsBuffer, RHI::ResourceState::UnorderedAccess, RHI::ResourceState::UnorderedAccess);
        }
        m_Merge.RecordEndSoftwareWrite(commandList);
        if (bRecorded)
        {
            ++m_Stats.SwRasterDispatchCount;
        }
        return bRecorded;
    }

    void VisibilityRasterPass::RecordMergeClear()
    {
        if (!m_Work.bMerge)
        {
            return;
        }
        ScopedGpuTimestamp gpuTimestamp(m_Work.CommandList, "VisRasterMergeClear");
        m_Merge.RecordClear(m_Work.CommandList);
    }

    void VisibilityRasterPass::RecordMergePass(const char* timestampName)
    {
        if (!m_Work.bMerge)
        {
            return;
        }

        ScopedGpuTimestamp gpuTimestamp(m_Work.CommandList, timestampName);
        if (m_Merge.RecordMerge(m_Work.CommandList, m_SecondRenderPass, m_SecondFramebuffer, m_Work.Viewport, m_Work.Scissor))
        {
            ++m_Stats.MergeCount;
        }
    }

    void VisibilityRasterPass::FinishFrame()
    {
        // MegaGeometryPass が残したバッファを次のフレーム用に戻す
        if (m_MegaGeometryPass)
        {
            m_MegaGeometryPass->ReleaseVisibilityDrawBuffers(m_Work.CommandList, m_Work.IndirectState);
        }

        FrameSlot& slot = *m_Work.Slot;
        const VariableArray<VisibilityBuffer::MaterialEntry>& materialEntries = m_MaterialEntryScratch;
        m_Stats.bRendered = true;
        m_Stats.bMerged = m_Stats.MergeCount > 0;
        m_Stats.KeyBufferBytes = m_Work.bMerge ? m_Merge.GetKeyBufferBytes() : 0u;
        m_LastRecordTable = m_RecordTable;
        m_LastRecordTableBytes = m_Work.TableBytes;
        m_LastExtraVertexAddressTable = m_ExtraVertexAddressTable;
        m_LastExtraVertexAddressTableBytes =
            static_cast<uint64_t>(m_Stats.TotalSlots) * VisibilityBuffer::EXTRA_VERTEX_ADDRESS_BYTES;
        if (!m_SkinnedVertexAnimParamsScratch.empty())
        {
            m_LastSkinnedVertexAnimParamsTable = slot.SkinnedVertexAnimParamsTable;
            m_LastSkinnedVertexAnimParamsTableBytes =
                static_cast<uint64_t>(m_SkinnedVertexAnimParamsScratch.size()) * sizeof(SkinnedVertexAnimParams);
        }
        m_LastMaterialTable = slot.MaterialTable;
        m_LastMaterialTableCount = static_cast<uint32_t>(materialEntries.size());
        m_LastMaterialEntries.assign(materialEntries.begin(), materialEntries.end());
        m_LastMaterialTerrain.assign(m_MaterialTerrainScratch.begin(), m_MaterialTerrainScratch.end());
        if (m_Work.bHasMegaDraw)
        {
            m_LastMegaInstanceBuffer = m_Work.MegaInstanceBuffer;
            m_LastMegaInstanceBytes = m_Work.MegaInstanceBytes;
            m_LastMegaMeshBuffer = m_Work.MegaMeshBuffer;
            m_LastMegaMeshBytes = m_Work.MegaMeshBytes;
        }

        // 材質の数は、変わったときだけログへ書く。上限を超えたら、通知を一度だけ出す
        if (!m_bLoggedMaterials || m_LoggedMaterialUnique != m_Stats.MaterialUnique ||
            m_LoggedMaterialLimit != m_Stats.MaterialLimit)
        {
            m_bLoggedMaterials = true;
            m_LoggedMaterialUnique = m_Stats.MaterialUnique;
            m_LoggedMaterialLimit = m_Stats.MaterialLimit;
            NORVES_LOG_INFO("VisibilityRasterPass",
                            "VISBUFFER_MATERIALS unique=%u limit=%u",
                            m_Stats.MaterialUnique,
                            m_Stats.MaterialLimit);
        }
        if (m_Stats.MaterialOverflowed > 0 && !m_bLoggedMaterialOverflow)
        {
            m_bLoggedMaterialOverflow = true;
            NORVES_LOG_WARNING("VisibilityRasterPass",
                               "VISBUFFER_MATERIAL_OVERFLOW unique=%u limit=%u "
                               "overflowed=%u 材質の数が表の上限を超えました。"
                               "溢れた材質は予備の番号（%u）へ寄せます",
                               m_Stats.MaterialUnique,
                               m_Stats.MaterialLimit,
                               m_Stats.MaterialOverflowed,
                               m_MaterialTable.GetFallbackIndex());
        }

        // 描画の内訳が変わったときだけ記録する（毎フレームは書かない）
        if (!m_bLoggedStats || m_LoggedStats.MegaCommandSlots != m_Stats.MegaCommandSlots ||
            m_LoggedStats.ProceduralRecords != m_Stats.ProceduralRecords ||
            m_LoggedStats.SkinnedRecords != m_Stats.SkinnedRecords ||
            m_LoggedStats.DroppedChunks != m_Stats.DroppedChunks)
        {
            m_LoggedStats = m_Stats;
            m_bLoggedStats = true;
            NORVES_LOG_INFO("VisibilityRasterPass",
                            "VIS_RASTER mega_command_slots=%u procedural_chunks=%u "
                            "skinned_chunks=%u dropped_chunks=%u "
                            "record_slots=%u",
                            m_Stats.MegaCommandSlots,
                            m_Stats.ProceduralRecords,
                            m_Stats.SkinnedRecords,
                            m_Stats.DroppedChunks,
                            m_Stats.TotalSlots);
        }
    }

    void VisibilityRasterPass::Execute(RenderGraphResources& resources, ViewRenderContext& context)
    {
        m_Stats = VisibilityRasterFrameStats{};
        m_LastRecordTable.reset();
        m_LastRecordTableBytes = 0;
        m_LastExtraVertexAddressTable.reset();
        m_LastExtraVertexAddressTableBytes = 0;
        m_LastSkinnedVertexAnimParamsTable.reset();
        m_LastSkinnedVertexAnimParamsTableBytes = 0;
        m_LastMaterialTable.reset();
        m_LastMaterialTableCount = 0;
        m_LastMaterialEntries.clear();
        m_LastMaterialTerrain.clear();
        m_LastMaterialOwners.clear();
        m_LastMegaInstanceBuffer.reset();
        m_LastMegaInstanceBytes = 0;
        m_LastMegaMeshBuffer.reset();
        m_LastMegaMeshBytes = 0;
        m_Work = FrameWork{};

        RHI::ICommandList* commandList = context.CommandList;

        // GBuffer の描画を止める構成は、MegaGeometryPass が記録をこのパスへ移す。必要なものを確かめた後、下でここから記録を駆動する。
        // 移さないフレームは、MegaGeometryPass が先に記録して残した描画の写しを取り出す。
        // 取り出すと、MegaGeometryPass が残したバッファの戻しはこのパスの責任になる
        const bool bDeferred = m_MegaGeometryPass && m_MegaGeometryPass->TakeFrameRecordDeferred();
        MegaGeometryPass::VisibilityDrawPlan plan;
        bool bHasPlan = !bDeferred && m_MegaGeometryPass && m_MegaGeometryPass->TakeVisibilityDrawPlan(plan);

        // 描けないときは、残してあったバッファをそのまま戻して終える
        const auto bail = [&]() -> void
        {
            if (m_MegaGeometryPass)
            {
                m_MegaGeometryPass->ReleaseVisibilityDrawBuffers(commandList);
            }
        };

        if (!m_bInitialized && !Initialize(context))
        {
            bail();
            return;
        }
        if (!commandList || !m_RenderPass || !m_SecondRenderPass || !m_MegaPipeline || !m_MeshPipeline ||
            !m_SkinnedPipeline || !m_RecordsPipeline || !m_RecordArgsPipeline || !m_IdHandle.IsValid() || !m_DepthHandle.IsValid())
        {
            bail();
            return;
        }

        const RHI::TexturePtr idTexture = resources.GetTexture(m_IdHandle);
        const RHI::TexturePtr depthTexture = resources.GetTexture(m_DepthHandle);
        if (!idTexture || !depthTexture || idTexture->GetWidth() != depthTexture->GetWidth() ||
            idTexture->GetHeight() != depthTexture->GetHeight() || !EnsureFramebuffer(idTexture, depthTexture))
        {
            bail();
            return;
        }

        m_Work.Context = &context;
        m_Work.CommandList = commandList;
        m_Work.Viewport = context.GetActiveLocalViewport();
        m_Work.Scissor = context.GetActiveLocalScissor();
        m_Work.Camera = context.GetActiveCamera();
        m_Work.SkinnedVertices =
            m_SkinnedVerticesHandle.IsValid() ? resources.GetBuffer(m_SkinnedVerticesHandle) : RHI::BufferPtr{};

        // ワイヤーフレームの表示では、塗りの代わりに線のパイプラインで描く（GBuffer のワイヤーフレームと同じ線になる。
        // 解決が線の画素を GBuffer へ書く）。線のパイプラインが揃わないときは、解決のパスが従来の GBuffer の描画へ戻している
        const bool bWireframe = context.GetActiveDebugMode() == DebugViewMode::Wireframe && HasWireframePipelines();
        m_Work.MegaPipeline = bWireframe ? m_MegaWireframePipeline : m_MegaPipeline;
        m_Work.MegaTwoSidedPipeline = !bWireframe && m_MegaTwoSidedPipeline
                                          ? m_MegaTwoSidedPipeline
                                          : m_Work.MegaPipeline;
        // 線の表示と専用パイプラインの失敗時は、区間の印によらず既存のパイプラインへ戻す。
        m_Work.MegaCrossfadePipeline = !bWireframe && m_MegaCrossfadePipeline
                                          ? m_MegaCrossfadePipeline
                                          : m_Work.MegaPipeline;
        m_Work.MegaTwoSidedCrossfadePipeline = !bWireframe && m_MegaTwoSidedCrossfadePipeline
                                                  ? m_MegaTwoSidedCrossfadePipeline
                                                  : m_Work.MegaTwoSidedPipeline;
        m_Work.MeshPipeline = bWireframe ? m_MeshWireframePipeline : m_MeshPipeline;
        m_Work.SkinnedPipeline = bWireframe ? m_SkinnedWireframePipeline : m_SkinnedPipeline;

        // 64bit のバッファ: 対応する装置で、ワイヤーフレームの表示でないときだけ使う（ワイヤーフレームは誰も書かない）
        if (m_Merge.IsReady() && !bWireframe)
        {
            m_Merge.BeginFrame(context.FrameIndex, context.ResolveRenderFrameSerial());
            m_Work.bMerge = m_Merge.EnsureKeyBuffer(idTexture->GetWidth(), idTexture->GetHeight());
            if (m_SwRaster.IsReady())
            {
                m_SwRaster.BeginFrame(context.FrameIndex, context.ResolveRenderFrameSerial());
            }
        }

        if (bDeferred)
        {
            // 2 パスの遮蔽になるときは、MegaGeometryPass の記録の途中（IDrawSink）で ID・深度へ描く。
            // 1 回の判定になったとき・記録できなかったときは呼ばれないので、残った描画の写しを下で取り出して全部を 1 回で描く
            FrameCommand command = context.BuildMegaGeometryPassCommand(m_MegaGeometryPass);
            m_MegaGeometryPass->RecordFrameCommand(command.MegaGeometry, commandList, this);
            if (!m_Work.bSinkUsed)
            {
                bHasPlan = m_MegaGeometryPass->TakeVisibilityDrawPlan(plan);
            }
        }

        if (m_Work.bSinkUsed)
        {
            if (!m_Work.bStagedReady)
            {
                // 1 回目の呼び出しで描くものが無かった・準備できなかった（ID は空で消してある）
                m_Stats.bRendered = true;
                bail();
                return;
            }
            FinishFrame();
            return;
        }

        const PrepareResult prepared = PrepareFrame(bHasPlan ? &plan : nullptr);
        if (prepared == PrepareResult::ClearOnly)
        {
            RecordClearOnlyRenderPass();
            m_Stats.bRendered = true;
            bail();
            return;
        }
        if (prepared == PrepareResult::Failed)
        {
            bail();
            return;
        }

        // MegaGeometry の記録は、そのフレームに積まれたコマンドから GPU が書く
        FrameSlot& slot = *m_Work.Slot;
        const bool bUploaded = RecordCpuRecordUpload();
        if (m_Work.bHasMegaDraw)
        {
            RecordMegaRecords(plan);
        }
        else if (!bUploaded)
        {
            TransitionRecordTables(RHI::ResourceState::GenericRead);
        }

        // 64bit のバッファを空で埋める（ソフトウェアラスタが書く前。描画の後の合流が読む）
        RecordMergeClear();

        // ID と深度へ、MegaGeometry の全パス → 手続き・スキニングの塊の順に 1 回の render pass で描く
        commandList->BeginRenderPass(m_RenderPass, m_Framebuffer);
        commandList->SetViewport(m_Work.Viewport);
        commandList->SetScissor(m_Work.Scissor);
        if (m_Work.bHasMegaDraw)
        {
            RecordMegaDraws(plan, 0, plan.PassCount);
        }
        RecordChunkDraws();
        commandList->EndRenderPass();

        // 1 回の判定は HZB を作らないので、描画の後に 1 回だけ 64bit のバッファの値を合流させる
        RecordMergePass("VisRasterMerge1");

        FinishFrame();
    }

    // ========================================
    // VisibilityDebugPass
    // ========================================

    VisibilityDebugPass::VisibilityDebugPass() = default;

    VisibilityDebugPass::~VisibilityDebugPass()
    {
        Shutdown();
    }

    bool VisibilityDebugPass::Initialize(ViewRenderContext& context)
    {
        m_Device = context.Device;
        m_bInitialized = true;
        if (!m_Device || !context.ShaderMgr)
        {
            return true;
        }

        m_VertexShader = context.ShaderMgr->LoadShader("fullscreen.vert", RHI::ShaderStage::Vertex);
        m_FragmentShader = context.ShaderMgr->LoadShader("visbuffer_debug.frag", RHI::ShaderStage::Pixel);
        if (!m_VertexShader || !m_FragmentShader)
        {
            NORVES_LOG_WARNING("VisibilityDebugPass", "検証表示のシェーダーの読み込みに失敗。このパスは何もしません");
            return true;
        }

        // ID は整数なのでフィルターしない（texelFetch で読む）
        RHI::SamplerDesc samplerDesc;
        samplerDesc.filterMin = RHI::FilterMode::Point;
        samplerDesc.filterMag = RHI::FilterMode::Point;
        samplerDesc.filterMip = RHI::FilterMode::Point;
        samplerDesc.addressU = RHI::TextureAddressMode::Clamp;
        samplerDesc.addressV = RHI::TextureAddressMode::Clamp;
        samplerDesc.addressW = RHI::TextureAddressMode::Clamp;
        m_Sampler = m_Device->CreateSampler(samplerDesc);
        if (!m_Sampler)
        {
            NORVES_LOG_WARNING("VisibilityDebugPass", "検証表示のサンプラーの作成に失敗。このパスは何もしません");
        }
        return true;
    }

    void VisibilityDebugPass::Shutdown()
    {
        m_Pipeline.reset();
        m_RenderPass.reset();
        m_Framebuffer.reset();
        m_FramebufferColor = nullptr;
        m_ColorFormat = RHI::Format::UNKNOWN;
        m_Sampler.reset();
        m_Uses.Clear();
        m_VertexShader.reset();
        m_FragmentShader.reset();
        m_ColorHandle = {};
        m_IdHandle = {};
        m_Device = nullptr;
        m_bInitialized = false;
    }

    void VisibilityDebugPass::Setup(ViewRenderContext& /*context*/)
    {
    }

    void VisibilityDebugPass::Execute(ViewRenderContext& /*context*/)
    {
        // RenderGraph 経由（Execute(resources, context)）でだけ動く。
    }

    void VisibilityDebugPass::Declare(RenderGraphBuilder& builder)
    {
        m_ColorHandle = {};
        m_IdHandle = {};

        // ID は VisibilityRasterPass が書いたもの。無ければ（描画のパスが何も宣言しなかった）色の添付も宣言しない
        RGTextureHandle idHandle;
        if (!builder.TryReadTexture(RenderGraphResourceNames::VisBufferId, idHandle, RHI::ResourceState::ShaderResource))
        {
            return;
        }

        // 最後のシーンの色（SSR があればその出力）へ書く
        RGTextureHandle colorHandle;
        if (!builder.TryLoadStoreColorAttachment(RenderGraphResourceNames::SSRSceneColor,
                                                 colorHandle,
                                                 RHI::AttachmentLoadOp::Load,
                                                 RHI::AttachmentStoreOp::Store,
                                                 RHI::ResourceState::RenderTarget,
                                                 RHI::ResourceState::ShaderResource) &&
            !builder.TryLoadStoreColorAttachment(RenderGraphResourceNames::SceneColor,
                                                 colorHandle,
                                                 RHI::AttachmentLoadOp::Load,
                                                 RHI::AttachmentStoreOp::Store,
                                                 RHI::ResourceState::RenderTarget,
                                                 RHI::ResourceState::ShaderResource))
        {
            return;
        }

        m_ColorHandle = colorHandle.ToResourceHandle();
        m_IdHandle = idHandle;
        builder.PreserveInsertionOrder();
    }

    void VisibilityDebugPass::Execute(RenderGraphResources& resources, ViewRenderContext& context)
    {
        if (!m_bInitialized && !Initialize(context))
        {
            return;
        }
        if (!context.CommandList || !m_Device || !m_ColorHandle.IsValid() || !m_IdHandle.IsValid())
        {
            return;
        }

        const RHI::TexturePtr colorTexture = resources.GetTexture(m_ColorHandle);
        const RHI::TexturePtr idTexture = resources.GetTexture(m_IdHandle);
        if (!colorTexture || !idTexture)
        {
            return;
        }

        // 色の添付の形式が変わったときだけ、レンダーパス・パイプラインを作り直す
        if (!m_RenderPass || m_ColorFormat != colorTexture->GetFormat())
        {
            m_Pipeline.reset();
            m_RenderPass.reset();
            m_Framebuffer.reset();
            m_FramebufferColor = nullptr;

            RHI::RenderPassDesc renderPassDesc;
            RHI::AttachmentDesc colorAttachment;
            colorAttachment.format = colorTexture->GetFormat();
            colorAttachment.isDepthStencil = false;
            colorAttachment.clear = false;
            colorAttachment.loadOp = RHI::AttachmentLoadOp::Load;
            colorAttachment.storeOp = RHI::AttachmentStoreOp::Store;
            colorAttachment.initialState = RHI::ResourceState::RenderTarget;
            colorAttachment.finalState = RHI::ResourceState::ShaderResource;
            renderPassDesc.colorAttachments.push_back(colorAttachment);
            m_RenderPass = m_Device->CreateRenderPass(renderPassDesc);
            m_ColorFormat = colorTexture->GetFormat();

            if (m_RenderPass && m_VertexShader && m_FragmentShader)
            {
                RHI::GraphicsPipelineDesc pipelineDesc;
                pipelineDesc.vertexShader = m_VertexShader;
                pipelineDesc.pixelShader = m_FragmentShader;
                pipelineDesc.primitiveTopology = RHI::PrimitiveTopology::TriangleList;
                pipelineDesc.rasterState.polygonMode = RHI::PolygonMode::Fill;
                pipelineDesc.rasterState.cullMode = RHI::CullMode::None;
                pipelineDesc.rasterState.frontFace = RHI::FrontFace::Clockwise;
                pipelineDesc.rasterState.lineWidth = 1.0f;
                pipelineDesc.depthStencilState.depthTestEnable = false;
                pipelineDesc.depthStencilState.depthWriteEnable = false;
                RHI::BlendAttachmentDesc blendAttachment;
                blendAttachment.blendEnable = false;
                blendAttachment.colorWriteMask = RHI::ColorWriteMask::All;
                pipelineDesc.blendState.attachments.push_back(blendAttachment);
                pipelineDesc.renderPass = m_RenderPass;
                pipelineDesc.descriptorSetLayouts.push_back(MakeDebugDescriptorSetDesc());
                m_Pipeline = m_Device->CreateGraphicsPipeline(pipelineDesc);
            }
        }
        if (!m_RenderPass)
        {
            return;
        }

        if (!m_Framebuffer || m_FramebufferColor != colorTexture.get())
        {
            RHI::FramebufferDesc framebufferDesc;
            framebufferDesc.renderPass = m_RenderPass;
            framebufferDesc.colorTargets.push_back(colorTexture);
            framebufferDesc.width = colorTexture->GetWidth();
            framebufferDesc.height = colorTexture->GetHeight();
            m_Framebuffer = m_Device->CreateFramebuffer(framebufferDesc);
            m_FramebufferColor = m_Framebuffer ? colorTexture.get() : nullptr;
        }
        if (!m_Framebuffer)
        {
            return;
        }

        // 記録の表が無い（VisibilityRasterPass がこのフレームに書かなかった）ときは、色を触らずに添付の状態だけを進める
        const RHI::BufferPtr recordTable = m_RasterPass ? m_RasterPass->GetRecordTable() : RHI::BufferPtr{};
        // 資源は Execute の回数ではなくフレームの枠で決める（同じフレームに何回 Execute されても提出前の資源を上書きしない）
        m_Uses.BeginFrame(context.FrameIndex, context.ResolveRenderFrameSerial());
        Use* use = nullptr;
        if (m_Pipeline && recordTable && m_Sampler)
        {
            use = &m_Uses.Acquire();
            if (!use->ParamsUniform)
            {
                RHI::FrameResourceProtectedCreationScope protectedCreation;
                use->ParamsUniform = m_Device->CreateBuffer(
                    RHI::BufferDesc(DebugParamsBytes, RHI::ResourceUsage::ConstantBuffer, true, "VisBuffer_DebugParams"));
            }
            if (!use->DescriptorSet)
            {
                RHI::FrameResourceProtectedCreationScope protectedCreation;
                use->DescriptorSet = m_Device->CreateDescriptorSet(MakeDebugDescriptorSetDesc());
            }
            if (!use->ParamsUniform || !use->DescriptorSet)
            {
                NORVES_LOG_WARNING("VisibilityDebugPass", "検証表示の資源の作成に失敗。この描画は何もしません");
                use = nullptr;
            }
        }
        const bool bCanDraw = use != nullptr;
        if (bCanDraw)
        {
            const float params[4] = {1.0f, 0.0f, 0.0f, 0.0f};
            use->ParamsUniform->Update(params, sizeof(params));
            RHI::DescriptorSetPtr& descriptorSet = use->DescriptorSet;
            descriptorSet->BindTexture(0, idTexture);
            descriptorSet->BindSampler(0, m_Sampler);
            descriptorSet->BindStorageBuffer(1, recordTable, 0, ClampBindSize(m_RasterPass->GetRecordTableBytes()));
            descriptorSet->BindConstantBuffer(2, use->ParamsUniform, 0, DebugParamsBytes);
            descriptorSet->Update();
        }

        RHI::ICommandList* commandList = context.CommandList;
        commandList->BeginRenderPass(m_RenderPass, m_Framebuffer);
        commandList->SetViewport(context.GetActiveLocalViewport());
        commandList->SetScissor(context.GetActiveLocalScissor());
        if (bCanDraw)
        {
            commandList->SetPipeline(m_Pipeline);
            commandList->SetDescriptorSet(use->DescriptorSet, 0);
            commandList->Draw(3, 0);
        }
        commandList->EndRenderPass();
    }

    bool VisibilityRasterPass::DeclaresAllLayoutChanges() const
    {
        // グラフの Texture は ID と深度の添付で、render pass の finalState（ShaderResource）が宣言と一致する。HZB の深度の
        // バリアは ShaderResource のまま、ピラミッドはこのパスだけが持つ（TransitionPassOwnedTexture）
        return m_bInitialized && m_IdHandle.IsValid() && m_DepthHandle.IsValid();
    }

    RGRecordPolicy VisibilityRasterPass::GetRecordPolicy() const
    {
        // Execute が書くのは自分の表・統計と MegaGeometry の記録の状態（後のパスは ReadsRecordingOf で並びを分ける）。
        // 単発の提出を伴う材質の定数のテクスチャは MegaGeometryPass の準備段が作る
        return DeclaresAllLayoutChanges() ? RGRecordPolicy::Parallel : RGRecordPolicy::Serial;
    }

    void VisibilityRasterPass::PrepareParallelRecord(RenderGraphResources& resources, ViewRenderContext& context)
    {
        // 初期化（パイプライン・既定の資源）と framebuffer の作り直しを、記録の前に RenderThread で済ませる
        if (!m_bInitialized && !Initialize(context))
        {
            return;
        }
        const RHI::TexturePtr idTexture = m_IdHandle.IsValid() ? resources.GetTexture(m_IdHandle) : RHI::TexturePtr{};
        const RHI::TexturePtr depthTexture = m_DepthHandle.IsValid() ? resources.GetTexture(m_DepthHandle) : RHI::TexturePtr{};
        if (idTexture && depthTexture && idTexture->GetWidth() == depthTexture->GetWidth() &&
            idTexture->GetHeight() == depthTexture->GetHeight())
        {
            EnsureFramebuffer(idTexture, depthTexture);
        }
    }

    bool VisibilityRasterPass::ReadsRecordingOf(const IRenderGraphPass& earlierPass) const
    {
        // スキニングの instance の並び（SkinningComputePass の Execute が作る）を読む。MegaGeometryPass の表と記録の移し先は、
        // 並列の記録では MegaGeometryPass の準備段が決める
        return m_SkinningComputePass && &earlierPass == static_cast<const IRenderGraphPass*>(m_SkinningComputePass);
    }

} // namespace NorvesLib::Core::Rendering
