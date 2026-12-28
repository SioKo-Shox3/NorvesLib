#include "Rendering/GBufferPass.h"
#include "Rendering/FrameResourceOwner.h"
#include "Rendering/MaterialDescriptorCache.h"
#include "Rendering/EnvironmentGpuParams.h"
#include "Rendering/PuddleSurfaceParams.h"
#include "Rendering/ViewRenderContext.h"
#include "Rendering/VertexAnimation.h"
#include "Rendering/VertexLayout.h"
#include "Rendering/ViewClearance.h"
#include "Rendering/SharedResourceRegistry.h"
#include "Rendering/SceneView.h"
#include "Rendering/SceneRenderer.h"
#include "Rendering/RenderResources.h"
#include "Rendering/ProceduralMeshGenerator.h"
#include "Rendering/SceneProxy.h"
#include "Rendering/CameraViewConstants.h"
#include "Rendering/DepthConvention.h"
#include "Rendering/SkinnedLodSelection.h"
#include "Rendering/FurShellLod.h"
#include "Rendering/ShaderManager.h"
#include "ShaderBinaryCache.h"
#include "ShaderReloadSet.h"
#include "Rendering/SparseResidencyShading.h"
#include "Rendering/SpecularAntiAliasing.h"
#include "Rendering/VirtualTextureFeedbackMaterial.h"
#include "Rendering/VisibilityResolvePass.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Debug/DebugConfig.h"
#include "RHI/IDevice.h"
#include "RHI/ICommandList.h"
#include "RHI/IBuffer.h"
#include "RHI/IGPUResourceAllocator.h"
#include "RHI/ITexture.h"
#include "RHI/ISampler.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/TransientResourcePool.h"
#include "Math/MatrixUtils.h"
#include "Logging/LogMacros.h"

#include <algorithm>
#include <cstddef>
#include <iterator>

#include <Windows.h>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        // VT の要求のバッファの binding（gbuffer.frag の VT_FEEDBACK_BINDING と同じ。スキニングの binding 8-10 の次）
        constexpr uint32_t VirtualTextureFeedbackBindingIndex = 11;
        // 頂点アニメに渡す世界の風の定数の binding
        constexpr uint32_t VertexAnimationWindBindingIndex = 12;
        // 濡れに使う環境の定数の binding（Common/GBufferFragment.glsl の NORVES_DECLARE_ENVIRONMENT_UBO と同じ）
        constexpr uint32_t EnvironmentBindingIndex = 13;
        // 材質の発光テクスチャの binding
        constexpr uint32_t EmissiveTextureBindingIndex = 14;

        // 水たまりの定数・雨の遮蔽・世界フィールドの層の binding。
        constexpr uint32_t PuddleSurfaceBindingIndex = 15;
        constexpr uint32_t OverheadHeightMapBindingIndex = 16;
        constexpr uint32_t PuddleFieldBindingIndex = 17;

        void AddPuddleSurfaceBindings(RHI::DescriptorSetDesc& desc)
        {
            RHI::DescriptorBinding binding;
            binding.binding = PuddleSurfaceBindingIndex;
            binding.type = RHI::ResourceBindType::ConstantBuffer;
            binding.stages = RHI::ShaderStage::Pixel;
            desc.bindings.push_back(binding);
            binding.type = RHI::ResourceBindType::CombinedImageSampler;
            binding.binding = OverheadHeightMapBindingIndex;
            desc.bindings.push_back(binding);
            binding.binding = PuddleFieldBindingIndex;
            desc.bindings.push_back(binding);
        }

        bool IsFurShellDraw(const DrawCommand& command)
        {
            return command.Draw.PayloadKind == DrawPayloadKind::Skinned && command.Skinned.Fur;
        }

        GBufferProgramId ResolveGBufferProgramOverride(const DrawCommand& command)
        {
            return IsFurShellDraw(command) ? MakeGBufferProgramId(FurShellGBufferProgramName)
                                           : kStandardGBufferProgramId;
        }

        bool HasGBufferVertexExtras(const ViewRenderContext& context, const DrawCommand& command)
        {
            if (command.Draw.PayloadKind == DrawPayloadKind::Skinned)
            {
                // 事前準備では Prepared がまだないため、同じフレームの資産を参照する。
                const auto* leases = context.SnapshotSkinnedMeshFrameLeases;
                if (!leases || command.Skinned.FrameLeaseIndex >= leases->size())
                {
                    return false;
                }
                const auto& lease = (*leases)[command.Skinned.FrameLeaseIndex];
                return lease && lease->AssetLease && lease->AssetLease->HasVertexExtras();
            }
            const auto* meshes = context.Resources.Meshes;
            const auto* gpuData = meshes && command.Draw.PayloadKind == DrawPayloadKind::Mesh
                                      ? meshes->GetGPUData(command.Draw.MeshHandle) : nullptr;
            return gpuData && gpuData->ExtraVertexBuffer;
        }

        float ResolveGBufferDrawOpacity(const DrawCommand& command)
        {
            return command.Draw.PayloadKind == DrawPayloadKind::Skinned ? command.Skinned.Opacity : 1.0f;
        }
        bool IsGBufferOverlayDraw(const DrawCommand& command, const MaterialResourceData* material)
        {
            return IsGBufferOverlayDrawCommand(command, material);
        }
    } // namespace

    bool AppendMeshVertexExtraInput(RHI::GraphicsPipelineDesc& desc)
    {
        const VertexLayout layout = VertexLayout::CreateMeshVertexExtraStream();
        Container::FixedArray<RHI::VertexAttributeDesc, 3> attributes;
        if (layout.ElementCount != attributes.size())
        {
            return false;
        }
        for (uint32_t i = 0; i < layout.ElementCount; ++i)
        {
            const VertexElement& element = layout.Elements[i];
            auto& attribute = attributes[i];
            attribute.location = 3 + i;
            attribute.binding = element.BufferSlot;
            attribute.offset = element.Offset;
            switch (element.Format)
            {
            case VertexFormat::Half4:
                attribute.format = RHI::Format::R16G16B16A16_FLOAT;
                break;
            case VertexFormat::UByte4N:
                attribute.format = RHI::Format::R8G8B8A8_UNORM;
                break;
            case VertexFormat::Half2:
                attribute.format = RHI::Format::R16G16_FLOAT;
                break;
            default:
                return false;
            }
        }
        desc.vertexBindings.push_back({layout.Elements[0].BufferSlot, layout.Stride, RHI::VertexInputRate::Vertex});
        for (const auto& attribute : attributes)
        {
            desc.vertexAttributes.push_back(attribute);
        }
        return true;
    }

    bool IsGBufferOverlayDrawCommand(const DrawCommand& command, const MaterialResourceData* material)
    {
        return IsFurShellDraw(command) || command.Draw.bLodCrossfade ||
               RequiresGBufferOverlayDraw(material, ResolveGBufferDrawOpacity(command));
    }

    GBufferPass::GBufferPass(const GBufferPassSettings& settings)
        : m_Settings(settings)
    {
    }

    GBufferPass::~GBufferPass()
    {
        Shutdown();
    }

    struct GBufferPass::StandardShader
    {
        const char* Filename;
        RHI::ShaderStage Stage;
        RHI::ShaderPtr GBufferPass::*Target;
        bool bRequired;
        const char* FailureMessage;
    };

    const GBufferPass::StandardShader GBufferPass::s_StandardShaders[] = {
        {"gbuffer.vert", RHI::ShaderStage::Vertex, &GBufferPass::m_GBufferVertexShader, true,
         "GBuffer の頂点シェーダーを読み込めません"},
        {"skinned_gbuffer.vert", RHI::ShaderStage::Vertex, &GBufferPass::m_SkinnedGBufferVertexShader, true,
         "GBuffer のスキニング用頂点シェーダーを読み込めません"},
        {"gbuffer.frag", RHI::ShaderStage::Pixel, &GBufferPass::m_GBufferFragmentShader, true,
         "GBuffer のフラグメントシェーダーを読み込めません"},
        {"gbuffer_alphaclip.frag", RHI::ShaderStage::Pixel, &GBufferPass::m_GBufferAlphaClipFragmentShader, false,
         "切り抜きのシェーダーを読み込めないため、切り抜きなしで描画します"},
        {"gbuffer_crossfade.frag", RHI::ShaderStage::Pixel, &GBufferPass::m_GBufferCrossfadeFragmentShader, false,
         "段の遷移のシェーダーを読み込めないため、遷移のディザなしで描画します"},
        // 拡張用の読み込みに失敗しても、標準のパイプラインは利用できる。
        {"gbuffer_ext.vert", RHI::ShaderStage::Vertex, &GBufferPass::m_GBufferExtraVertexShader, false,
         "拡張用の頂点シェーダーを読み込めないため、拡張の描画を省きます"},
        {"skinned_gbuffer_ext.vert", RHI::ShaderStage::Vertex, &GBufferPass::m_SkinnedGBufferExtraVertexShader, false,
         "拡張用のスキニングの頂点シェーダーを読み込めないため、拡張の描画を省きます"},
        {"gbuffer_ext.frag", RHI::ShaderStage::Pixel, &GBufferPass::m_GBufferExtraFragmentShader, false,
         "拡張用のフラグメントシェーダーを読み込めないため、拡張の描画を省きます"},
        {"gbuffer_alphaclip_ext.frag", RHI::ShaderStage::Pixel, &GBufferPass::m_GBufferAlphaClipExtraFragmentShader, false,
         "拡張用の切り抜きのシェーダーを読み込めないため、拡張の切り抜きの描画を省きます"},
        {"gbuffer_crossfade_ext.frag", RHI::ShaderStage::Pixel, &GBufferPass::m_GBufferCrossfadeExtraFragmentShader, false,
         "拡張用の段の遷移のシェーダーを読み込めないため、拡張の遷移の描画を省きます"},
    };

    bool GBufferPass::LoadStandardShaders(const ViewRenderContext& context)
    {
        if (!context.ShaderMgr)
        {
            if (!m_bInitialized)
            {
                NORVES_LOG_ERROR("GBufferPass", "ShaderManager がありません");
            }
            return false;
        }

        static_assert(std::size(s_StandardShaders) <= 32);
        for (size_t i = 0; i < std::size(s_StandardShaders); ++i)
        {
            const uint32_t bit = 1u << i;
            if (m_bInitialized && !(m_PendingShaderMask & bit))
            {
                continue;
            }
            const auto& source = s_StandardShaders[i];
            auto& shader = this->*source.Target;
            shader = context.ShaderMgr->LoadShader(source.Filename, source.Stage);
            m_PendingShaderMask &= ~bit;
            if (!shader)
            {
                if (source.bRequired)
                {
                    NORVES_LOG_ERROR("GBufferPass", "%s", source.FailureMessage);
                    return false;
                }
                NORVES_LOG_WARNING("GBufferPass", "%s", source.FailureMessage);
            }
        }
        return true;
    }

    void GBufferPass::ReloadPendingShaders(const ViewRenderContext& context)
    {
        if (m_PendingShaderMask)
        {
            LoadStandardShaders(context);
        }
    }

    void GBufferPass::OnShadersReloaded(const ShaderReloadSet& shaders)
    {
        if (!m_bInitialized)
        {
            return;
        }

        uint32_t changed = 0;
        for (size_t i = 0; i < std::size(s_StandardShaders); ++i)
        {
            const auto& source = s_StandardShaders[i];
            if (shaders.Contains(source.Filename))
            {
                (this->*source.Target).reset();
                changed |= 1u << i;
            }
        }

        bool programChanged = false;
        if (!changed && m_ProgramRegistry)
        {
            for (const auto& entry : m_ProgramShaders)
            {
                const auto* desc = m_ProgramRegistry->Find(entry.first);
                if (desc && (shaders.Contains(NormalizeShaderFileName(desc->VertexShader)) ||
                             shaders.Contains(NormalizeShaderFileName(desc->FragmentShader)) ||
                             shaders.Contains(NormalizeShaderFileName(desc->SkinnedVertexShader)) ||
                             shaders.Contains(NormalizeShaderFileName(desc->ExtraVertexShader)) ||
                             shaders.Contains(NormalizeShaderFileName(desc->SkinnedExtraVertexShader))))
                {
                    programChanged = true;
                    break;
                }
            }
        }
        if (!changed && !programChanged)
        {
            return;
        }

        // 材質プログラムはファイル名を省略すると標準シェーダーへの参照を持つ。
        m_PendingShaderMask |= changed;
        m_Pipelines.Clear();
        m_ProgramShaders.clear();
        m_bPipelinesPrepared = false;
        m_bParallelAttachmentsReady = false;
        m_bProgramOverlayPrepared = false;
    }

    bool GBufferPass::Initialize(ViewRenderContext &context)
    {
        if (m_bInitialized)
        {
            return true;
        }

        if (!context.Device)
        {
            NORVES_LOG_ERROR("GBufferPass", "デバイスがありません");
            return false;
        }

        m_Device = context.Device;

        // ========================================
        // GBuffer用シェーダーの作成
        // ========================================
        if (!LoadStandardShaders(context))
        {
            return false;
        }

        m_bInitialized = true;

        // 部分的に作った資源を手放し、再試行に必要なパスの接続先を残す。
        const auto cleanupFailedInitialization = [this]()
        {
            SceneView* sceneView = m_SceneView;
            SceneRenderer* sceneRenderer = m_SceneRenderer;
            Shutdown();
            m_SceneView = sceneView;
            m_SceneRenderer = sceneRenderer;
        };

        // フレームの持ち主が無い文脈でも、濡れの無い環境定数を常に束縛する。初期化後は書き換えない。
        const GPUEnvironmentParams defaultEnvironment = MakeDefaultEnvironmentGpuParams();
        RHI::BufferDesc environmentDesc(sizeof(GPUEnvironmentParams), RHI::ResourceUsage::ConstantBuffer,
                                        true, "GBufferDefaultEnvironment");
        m_DefaultEnvironmentBuffer = m_Device->CreateBuffer(environmentDesc);
        if (!m_DefaultEnvironmentBuffer)
        {
            NORVES_LOG_ERROR("GBufferPass", "既定の環境定数バッファを作れませんでした");
            return false;
        }
        m_DefaultEnvironmentBuffer->Update(&defaultEnvironment, sizeof(defaultEnvironment));

        // 借りられない場合は、雨の遮蔽と水たまりの層が無効な定数を使う。
        const PuddleSurfaceGpuParams defaultPuddleSurface{};
        RHI::BufferDesc puddleDesc(sizeof(PuddleSurfaceGpuParams), RHI::ResourceUsage::ConstantBuffer,
                                   true, "GBufferDefaultPuddleSurface");
        m_DefaultPuddleSurfaceBuffer = m_Device->CreateBuffer(puddleDesc);
        if (!m_DefaultPuddleSurfaceBuffer)
        {
            NORVES_LOG_ERROR("GBufferPass", "既定の水たまり定数バッファを作れませんでした");
            cleanupFailedInitialization();
            return false;
        }
        m_DefaultPuddleSurfaceBuffer->Update(&defaultPuddleSurface, sizeof(defaultPuddleSurface));

        // ========================================
        // DynamicUniformAllocator初期化
        // ========================================
        {
            // UBO レイアウト: 現在・前回のビューと射影（256）+ カメラ・発光・POM・フレーム（64）
            // + VT のフィードバック（16）+ 材質のシェーディングパラメータ・ID（32）
            // + 頂点アニメのインスタンス値・時刻（32）+ 鏡面の AA（16）+ 頂点アニメの材質（32）
            // + 視界の確保（64）+ ディゾルブの材質（64）= 576 バイト
            constexpr uint32_t UBO_SIZE = 576;

            RHI::DescriptorSetDesc uboDescSetDesc;
            RHI::DescriptorBinding uboBinding;
            uboBinding.binding = 0;
            uboBinding.type = RHI::ResourceBindType::ConstantBuffer;
            uboBinding.stages = RHI::ShaderStage::Vertex | RHI::ShaderStage::Pixel;
            uboDescSetDesc.bindings.push_back(uboBinding);

            // PBRテクスチャサンプラー（binding 1-6: albedo, normal, metallic, roughness, ao, height）
            for (uint32_t i = 1; i <= 6; ++i)
            {
                RHI::DescriptorBinding texBinding;
                texBinding.binding = i;
                texBinding.type = RHI::ResourceBindType::CombinedImageSampler;
                texBinding.stages = RHI::ShaderStage::Pixel;
                uboDescSetDesc.bindings.push_back(texBinding);
            }

            RHI::DescriptorBinding instanceBinding;
            instanceBinding.binding = 7;
            instanceBinding.type = RHI::ResourceBindType::StructuredBuffer;
            instanceBinding.stages = RHI::ShaderStage::Vertex;
            uboDescSetDesc.bindings.push_back(instanceBinding);

            RHI::DescriptorBinding paletteBinding;
            paletteBinding.binding = 8;
            paletteBinding.type = RHI::ResourceBindType::StructuredBuffer;
            paletteBinding.stages = RHI::ShaderStage::Vertex;
            uboDescSetDesc.bindings.push_back(paletteBinding);

            RHI::DescriptorBinding skinVertexBinding;
            skinVertexBinding.binding = 9;
            skinVertexBinding.type = RHI::ResourceBindType::StructuredBuffer;
            skinVertexBinding.stages = RHI::ShaderStage::Vertex;
            uboDescSetDesc.bindings.push_back(skinVertexBinding);

            // スキニングの直前のフレームの変換とパレット（velocity 用）
            RHI::DescriptorBinding previousPaletteBinding;
            previousPaletteBinding.binding = 10;
            previousPaletteBinding.type = RHI::ResourceBindType::StructuredBuffer;
            previousPaletteBinding.stages = RHI::ShaderStage::Vertex;
            uboDescSetDesc.bindings.push_back(previousPaletteBinding);

            // VT の要求のバッファ（対応するデバイスだけ。gbuffer.frag の VT_FEEDBACK_BINDING）
            if (UsesVirtualTextureFeedbackBinding(m_Device))
            {
                AddVirtualTextureFeedbackBinding(uboDescSetDesc, VirtualTextureFeedbackBindingIndex);
            }

            RHI::DescriptorBinding windBinding;
            windBinding.binding = VertexAnimationWindBindingIndex;
            windBinding.type = RHI::ResourceBindType::ConstantBuffer;
            windBinding.stages = RHI::ShaderStage::Vertex;
            uboDescSetDesc.bindings.push_back(windBinding);
            RHI::DescriptorBinding environmentBinding;
            environmentBinding.binding = EnvironmentBindingIndex;
            environmentBinding.type = RHI::ResourceBindType::ConstantBuffer;
            environmentBinding.stages = RHI::ShaderStage::Pixel;
            uboDescSetDesc.bindings.push_back(environmentBinding);
            RHI::DescriptorBinding emissiveBinding;
            emissiveBinding.binding = EmissiveTextureBindingIndex;
            emissiveBinding.type = RHI::ResourceBindType::CombinedImageSampler;
            emissiveBinding.stages = RHI::ShaderStage::Pixel;
            uboDescSetDesc.bindings.push_back(emissiveBinding);
            AddPuddleSurfaceBindings(uboDescSetDesc);

            if (!m_UniformAllocator.Initialize(m_Device, UBO_SIZE, uboDescSetDesc))
            {
                NORVES_LOG_ERROR("GBufferPass", "Failed to initialize DynamicUniformAllocator");
                return false;
            }
            if (!m_FurUniformAllocator.Initialize(m_Device, 1104u, uboDescSetDesc))
            {
                NORVES_LOG_ERROR("GBufferPass", "ファーの定数アロケータを初期化できませんでした");
                cleanupFailedInitialization();
                return false;
            }
        }

        // ========================================
        // デフォルトPBRテクスチャとLinearサンプラーの作成
        // ========================================
        {
            // ヘルパー: 1x1テクスチャ作成
            auto CreateDefault1x1 = [this](const char* debugName, uint8_t r, uint8_t g, uint8_t b, uint8_t a) -> RHI::TexturePtr
            {
                RHI::TextureDesc texDesc;
                texDesc.Width = 1;
                texDesc.Height = 1;
                texDesc.TextureFormat = RHI::Format::R8G8B8A8_UNORM;
                texDesc.Usage = RHI::ResourceUsage::ShaderRead;
                texDesc.DebugName = debugName;

                auto tex = m_Device->CreateTexture(texDesc);
                if (tex)
                {
                    uint8_t pixel[4] = {r, g, b, a};
                    tex->Update(pixel, 4, 4);
                }
                return tex;
            };

            // 1x1白テクスチャ（アルベド・AOデフォルト）
            m_DefaultWhiteTexture = CreateDefault1x1("DefaultWhite1x1", 255, 255, 255, 255);
            if (!m_DefaultWhiteTexture)
            {
                NORVES_LOG_ERROR("GBufferPass", "Failed to create default white texture");
                return false;
            }

            // 1x1フラット法線テクスチャ（ノーマルマップデフォルト: (0.5, 0.5, 1.0) → (128, 128, 255)）
            m_DefaultFlatNormalTexture = CreateDefault1x1("DefaultFlatNormal1x1", 128, 128, 255, 255);
            if (!m_DefaultFlatNormalTexture)
            {
                NORVES_LOG_ERROR("GBufferPass", "Failed to create default flat normal texture");
                return false;
            }

            // 1x1黒テクスチャ（メタリックデフォルト: 0.0 = 非金属）
            m_DefaultBlackTexture = CreateDefault1x1("DefaultBlack1x1", 0, 0, 0, 255);
            if (!m_DefaultBlackTexture)
            {
                NORVES_LOG_ERROR("GBufferPass", "Failed to create default black texture");
                return false;
            }

            // 1x1中間灰テクスチャ（ラフネスデフォルト: 0.5）
            m_DefaultMidGrayTexture = CreateDefault1x1("DefaultMidGray1x1", 128, 128, 128, 255);
            if (!m_DefaultMidGrayTexture)
            {
                NORVES_LOG_ERROR("GBufferPass", "Failed to create default mid-gray texture");
                return false;
            }

            RHI::SamplerDesc sampDesc;
            sampDesc.filterMin = RHI::FilterMode::Anisotropic;
            sampDesc.filterMag = RHI::FilterMode::Anisotropic;
            sampDesc.filterMip = RHI::FilterMode::Anisotropic;
            sampDesc.addressU = RHI::TextureAddressMode::Wrap;
            sampDesc.addressV = RHI::TextureAddressMode::Wrap;
            sampDesc.addressW = RHI::TextureAddressMode::Wrap;
            sampDesc.maxAnisotropy = 4;

            m_DefaultLinearSampler = m_Device->CreateSampler(sampDesc);
            if (!m_DefaultLinearSampler)
            {
                NORVES_LOG_ERROR("GBufferPass", "Failed to create default sampler");
                return false;
            }

            // 水たまりの層は端を固定して線形に標本する。
            RHI::SamplerDesc puddleSamplerDesc;
            puddleSamplerDesc.filterMin = RHI::FilterMode::Linear;
            puddleSamplerDesc.filterMag = RHI::FilterMode::Linear;
            puddleSamplerDesc.filterMip = RHI::FilterMode::Linear;
            puddleSamplerDesc.addressU = RHI::TextureAddressMode::Clamp;
            puddleSamplerDesc.addressV = RHI::TextureAddressMode::Clamp;
            puddleSamplerDesc.addressW = RHI::TextureAddressMode::Clamp;
            m_PuddleFieldSampler = m_Device->CreateSampler(puddleSamplerDesc);
            if (!m_PuddleFieldSampler)
            {
                NORVES_LOG_ERROR("GBufferPass", "水たまりの層のサンプラーを作れませんでした");
                cleanupFailedInitialization();
                return false;
            }
        }

        NORVES_LOG_INFO("GBufferPass", "GBufferPass initialized");
        return true;
    }

    void GBufferPass::Shutdown()
    {
        if (!m_bInitialized)
        {
            return;
        }

        m_AlbedoTexture.reset();
        m_NormalTexture.reset();
        m_MaterialTexture.reset();
        m_EmissiveTexture.reset();
        m_VelocityTexture.reset();
        m_DepthTexture.reset();
        m_AlbedoHandle = {};
        m_NormalHandle = {};
        m_MaterialHandle = {};
        m_EmissiveHandle = {};
        m_VelocityHandle = {};
        m_DepthHandle = {};
        m_PuddleFieldHandle = {};
        m_PuddleFieldTexture.reset();
        m_GBufferRenderPass.reset();
        m_GBufferFramebuffer.reset();
        m_Pipelines.Clear();
        m_ProgramShaders.clear();
        m_WarnedPrograms.clear();
        m_ProgramRegistry = nullptr;
        m_ProgramRegistryRevision = 0;
        m_bPipelinesPrepared = false;
        m_bParallelAttachmentsReady = false;
        m_bProgramOverlayPrepared = false;
        m_SkinnedGBufferVertexShader.reset();
        m_GBufferVertexShader.reset();
        m_GBufferFragmentShader.reset();
        m_GBufferAlphaClipFragmentShader.reset();
        m_GBufferCrossfadeFragmentShader.reset();
        m_PendingShaderMask = 0;
        m_GBufferExtraVertexShader.reset();
        m_SkinnedGBufferExtraVertexShader.reset();
        m_GBufferExtraFragmentShader.reset();
        m_GBufferAlphaClipExtraFragmentShader.reset();
        m_GBufferCrossfadeExtraFragmentShader.reset();
        m_DefaultWhiteTexture.reset();
        m_DefaultFlatNormalTexture.reset();
        m_DefaultBlackTexture.reset();
        m_DefaultMidGrayTexture.reset();
        m_ConstantGrayTextures.clear();
        m_DefaultLinearSampler.reset();
        m_PuddleFieldSampler.reset();
        m_UniformAllocator.Shutdown();
        m_FurUniformAllocator.Shutdown();
        m_DefaultEnvironmentBuffer.reset();
        m_DefaultPuddleSurfaceBuffer.reset();
        m_SceneView = nullptr;
        m_SceneRenderer = nullptr;
        m_Device = nullptr;
        m_CurrentWidth = 0;
        m_CurrentHeight = 0;
        m_bUsingRenderGraphResources = false;
        m_bRenderPassUsesRenderGraphInitialStates = false;
        m_FramebufferAlbedoTexture = nullptr;
        m_FramebufferNormalTexture = nullptr;
        m_FramebufferMaterialTexture = nullptr;
        m_FramebufferEmissiveTexture = nullptr;
        m_FramebufferVelocityTexture = nullptr;
        m_FramebufferDepthTexture = nullptr;
        m_FramebufferWidth = 0;
        m_FramebufferHeight = 0;

        m_bInitialized = false;
        NORVES_LOG_INFO("GBufferPass", "GBufferPass shutdown");
    }

    void GBufferPass::Setup(ViewRenderContext &context)
    {
        ReloadPendingShaders(context);
        // GBufferサイズを決定
        uint32_t width = ResolveGBufferWidth(context);
        uint32_t height = ResolveGBufferHeight(context);

        if (width == 0 || height == 0)
        {
            return;
        }

        // サイズ変更があればGBufferリソースを再作成
        const bool bGBufferResourcesReady = AreGBufferResourcesReady();

        if (width != m_CurrentWidth ||
            height != m_CurrentHeight ||
            m_bUsingRenderGraphResources ||
            !m_AlbedoTexture ||
            !m_NormalTexture ||
            !m_MaterialTexture ||
            !m_EmissiveTexture ||
            !m_VelocityTexture ||
            !m_DepthTexture ||
            !m_GBufferRenderPass ||
            !m_GBufferFramebuffer ||
            !bGBufferResourcesReady)
        {
            CreateGBufferResources(width, height, context);
        }
    }

    bool GBufferPass::ShouldSkipDraws(const RHI::IDevice *device, DebugViewMode mode) const
    {
        if (!m_bVisibilityResolveActive || !device)
        {
            return false;
        }
        // 解決のパスが分かるときは、パイプラインの準備まで含めて判定する（使えないのに止めると画面が空になる）
        if (m_ResolvePass)
        {
            return m_ResolvePass->CanResolve(device, mode);
        }
        return VisibilityResolveGeometry::IsSupported(device->GetCapabilities());
    }

    bool GBufferPass::HasOverlayDraws(const ViewRenderContext& context) const
    {
        const auto* materials = context.Resources.Materials;
        if (!materials)
        {
            return false;
        }
        for (const DrawCommand& command : context.GetActiveOpaqueCommands())
        {
            const MaterialResourceData* material = command.Draw.MaterialHandle.IsValid()
                                                       ? materials->GetData(command.Draw.MaterialHandle)
                                                       : nullptr;
            if (IsGBufferOverlayDraw(command, material))
            {
                return true;
            }
        }
        return false;
    }

    bool GBufferPass::IsDrawingSkippedForVisibility(const ViewRenderContext& context) const
    {
        return ShouldSkipDraws(context.Device, context.GetActiveDebugMode());
    }

    void GBufferPass::Declare(RenderGraphBuilder &builder)
    {
        const ViewRenderContext *context = builder.GetContext();
        if (context)
        {
            ReloadPendingShaders(*context);
        }

        // 読めないフレームは既定のテクスチャを使う。
        m_PuddleFieldHandle = {};
        m_PuddleFieldTexture.reset();
        RGTextureHandle overheadHeightMap;
        builder.TryReadTexture(RenderGraphResourceNames::OverheadHeightMap, overheadHeightMap,
                               RHI::ResourceState::ShaderResource);
        builder.TryReadTexture(RenderGraphResourceNames::WorldFieldPuddleNear, m_PuddleFieldHandle,
                               RHI::ResourceState::ShaderResource);
        m_bConstantTexturesPrepared = false;
        m_bPipelinesPrepared = false;
        m_bParallelAttachmentsReady = false;
        m_bHasSkinnedDraws = false;
        m_bProgramOverlayPrepared = false;
        if (context)
        {
            for (const DrawCommand& command : context->GetActiveOpaqueCommands())
            {
                if (command.Draw.PayloadKind == DrawPayloadKind::Skinned)
                {
                    m_bHasSkinnedDraws = true;
                    break;
                }
            }
        }

        uint32_t width = m_Settings.Width;
        uint32_t height = m_Settings.Height;
        if (context)
        {
            width = ResolveGBufferWidth(*context);
            height = ResolveGBufferHeight(*context);
        }

        if (width == 0)
        {
            width = m_CurrentWidth > 0 ? m_CurrentWidth : 1;
        }

        if (height == 0)
        {
            height = m_CurrentHeight > 0 ? m_CurrentHeight : 1;
        }

        // ビジビリティバッファの解決が書く 5 枚（Albedo・Normal・Material・Velocity・Emissive）は、storage image としても使えるようにする
        const bool bResolveWrites = context && ShouldSkipDraws(context->Device, context->GetActiveDebugMode());
        const RHI::ResourceUsage resolveWriteUsage =
            bResolveWrites ? RHI::ResourceUsage::ShaderWrite : RHI::ResourceUsage::None;

        RGTextureDesc albedoDesc = RGTextureDesc::RenderTarget(width, height, m_Settings.AlbedoFormat, "GBuffer_Albedo");
        albedoDesc.Usage = albedoDesc.Usage | resolveWriteUsage;
        RGTextureDesc normalDesc = RGTextureDesc::RenderTarget(width, height, m_Settings.NormalFormat, "GBuffer_Normal");
        normalDesc.Usage = normalDesc.Usage | resolveWriteUsage | RHI::ResourceUsage::TransferSrc;

        m_AlbedoHandle = builder.WriteTextureAttachment(
            RenderGraphResourceNames::GBufferAlbedo,
            albedoDesc,
            RGAttachmentKind::Color,
            RHI::AttachmentLoadOp::Clear,
            RHI::AttachmentStoreOp::Store,
            RHI::ResourceState::RenderTarget,
            RHI::ResourceState::ShaderResource);

        m_NormalHandle = builder.WriteTextureAttachment(
            RenderGraphResourceNames::GBufferNormal,
            normalDesc,
            RGAttachmentKind::Color,
            RHI::AttachmentLoadOp::Clear,
            RHI::AttachmentStoreOp::Store,
            RHI::ResourceState::RenderTarget,
            RHI::ResourceState::ShaderResource);

        RGTextureDesc materialDesc =
            RGTextureDesc::RenderTarget(width, height, m_Settings.MaterialFormat, "GBuffer_Material");
        materialDesc.Usage = materialDesc.Usage | resolveWriteUsage | RHI::ResourceUsage::TransferSrc;
        m_MaterialHandle = builder.WriteTextureAttachment(
            RenderGraphResourceNames::GBufferMaterial,
            materialDesc,
            RGAttachmentKind::Color,
            RHI::AttachmentLoadOp::Clear,
            RHI::AttachmentStoreOp::Store,
            RHI::ResourceState::RenderTarget,
            RHI::ResourceState::ShaderResource);

        RGTextureDesc emissiveDesc = RGTextureDesc::RenderTarget(width, height, m_Settings.EmissiveFormat, "GBuffer_Emissive");
        emissiveDesc.Usage = emissiveDesc.Usage | resolveWriteUsage | RHI::ResourceUsage::TransferSrc;
        m_EmissiveHandle = builder.WriteTextureAttachment(
            RenderGraphResourceNames::GBufferEmissive,
            emissiveDesc,
            RGAttachmentKind::Color,
            RHI::AttachmentLoadOp::Clear,
            RHI::AttachmentStoreOp::Store,
            RHI::ResourceState::RenderTarget,
            RHI::ResourceState::ShaderResource);

        RGTextureDesc velocityDesc = RGTextureDesc::RenderTarget(
            width,
            height,
            m_Settings.VelocityFormat,
            "GBuffer_Velocity");
        velocityDesc.Usage = velocityDesc.Usage | RHI::ResourceUsage::TransferSrc | resolveWriteUsage;
        m_VelocityHandle = builder.WriteTextureAttachment(
            RenderGraphResourceNames::GBufferVelocity,
            velocityDesc,
            RGAttachmentKind::Color,
            RHI::AttachmentLoadOp::Clear,
            RHI::AttachmentStoreOp::Store,
            RHI::ResourceState::RenderTarget,
            RHI::ResourceState::ShaderResource);

        m_DepthHandle = builder.WriteTextureAttachment(
            RenderGraphResourceNames::GBufferDepth,
            RGTextureDesc::DepthStencil(width, height, m_Settings.DepthFormat, "GBuffer_Depth"),
            RGAttachmentKind::DepthStencil,
            RHI::AttachmentLoadOp::Clear,
            RHI::AttachmentStoreOp::Store,
            RHI::ResourceState::DepthWrite,
            RHI::ResourceState::ShaderResource);

        builder.PreserveInsertionOrder();
    }

    void GBufferPass::Execute(RenderGraphResources &resources, ViewRenderContext &context)
    {
        if (!m_bPipelinesPrepared)
        {
            // コンテキストなしでグラフを宣言した場合も、記録前に取り直す。
            ReloadPendingShaders(context);
            // 準備段を経ない直列の記録では、ここで水たまりの層を決める。
            m_PuddleFieldTexture = m_PuddleFieldHandle.IsValid() ? resources.GetTexture(m_PuddleFieldHandle) : RHI::TexturePtr{};
        }
        // 並列の準備に失敗したとき、作業スレッドで資源や表の作成を再試行しない。
        if (m_bPipelinesPrepared && !m_bParallelAttachmentsReady)
        {
            return;
        }
        if (!m_bInitialized)
        {
            if (!Initialize(context))
            {
                NORVES_LOG_ERROR("GBufferPass", "Failed to initialize native RenderGraph execution");
                return;
            }
        }

        RHI::TexturePtr albedo = resources.GetTexture(m_AlbedoHandle);
        RHI::TexturePtr normal = resources.GetTexture(m_NormalHandle);
        RHI::TexturePtr material = resources.GetTexture(m_MaterialHandle);
        RHI::TexturePtr emissive = resources.GetTexture(m_EmissiveHandle);
        RHI::TexturePtr velocity = resources.GetTexture(m_VelocityHandle);
        RHI::TexturePtr depth = resources.GetTexture(m_DepthHandle);

        if (!albedo || !normal || !material || !emissive || !velocity || !depth)
        {
            NORVES_LOG_ERROR("GBufferPass", "Failed to resolve native GBuffer textures");
            return;
        }

        if (m_bPipelinesPrepared)
        {
            // 準備段と異なる添付先なら、作業スレッドで表や render pass を作り直さず描画を飛ばす。
            if (albedo.get() != m_AlbedoTexture.get() || normal.get() != m_NormalTexture.get() ||
                material.get() != m_MaterialTexture.get() || emissive.get() != m_EmissiveTexture.get() ||
                velocity.get() != m_VelocityTexture.get() || depth.get() != m_DepthTexture.get())
            {
                NORVES_LOG_WARNING("GBufferPass", "並列記録の準備後に添付先が変わったため描画を飛ばします");
                return;
            }
        }
        else if (!PrepareGBufferAttachments(albedo->GetWidth(),
                                            albedo->GetHeight(),
                                            albedo,
                                            normal,
                                            material,
                                            emissive,
                                            velocity,
                                            depth,
                                            true))
        {
            return;
        }

        ExecuteWithPuddleField(context, m_PuddleFieldTexture);
        m_bConstantTexturesPrepared = false;
        m_bPipelinesPrepared = false;
        m_bParallelAttachmentsReady = false;
    }

    bool GBufferPass::DeclaresAllLayoutChanges() const
    {
        // 添付はすべてグラフの Texture で、render pass の finalState（ShaderResource）が宣言と一致する。
        // 旧経路の SharedResources へは登録しない
        return m_bInitialized && !m_bRegisterLegacyBridge && m_AlbedoHandle.IsValid() && m_NormalHandle.IsValid() &&
               m_MaterialHandle.IsValid() && m_EmissiveHandle.IsValid() && m_VelocityHandle.IsValid() &&
               m_DepthHandle.IsValid();
    }

    RGRecordPolicy GBufferPass::GetRecordPolicy() const
    {
        // Execute は区間の借りる口から定数と記述子を借りて描画を積むだけ（灰色テクスチャとパイプラインは準備段で作る）。
        // スキンの描画は共有のパレットの記録へ書くので、あるフレームは直列で記録する
        return DeclaresAllLayoutChanges() && !m_bHasSkinnedDraws ? RGRecordPolicy::Parallel : RGRecordPolicy::Serial;
    }

    void GBufferPass::PrepareParallelRecord(RenderGraphResources& resources, ViewRenderContext& context)
    {
        ReloadPendingShaders(context);
        // 記録前に層を決め、GBuffer と重ね描きの並列記録ではどちらも読むだけにする。
        m_PuddleFieldTexture = m_PuddleFieldHandle.IsValid() ? resources.GetTexture(m_PuddleFieldHandle) : RHI::TexturePtr{};
        m_bPipelinesPrepared = false;
        m_bParallelAttachmentsReady = false;
        if (!m_bInitialized && !Initialize(context))
        {
            m_bPipelinesPrepared = true;
            return;
        }
        // 出力が変わったフレームの render pass・framebuffer の作り直しを先に済ませる。
        RHI::TexturePtr albedo = resources.GetTexture(m_AlbedoHandle);
        RHI::TexturePtr normal = resources.GetTexture(m_NormalHandle);
        RHI::TexturePtr material = resources.GetTexture(m_MaterialHandle);
        RHI::TexturePtr emissive = resources.GetTexture(m_EmissiveHandle);
        RHI::TexturePtr velocity = resources.GetTexture(m_VelocityHandle);
        RHI::TexturePtr depth = resources.GetTexture(m_DepthHandle);
        if (albedo && normal && material && emissive && velocity && depth)
        {
            m_bParallelAttachmentsReady =
                PrepareGBufferAttachments(albedo->GetWidth(), albedo->GetHeight(), albedo, normal, material, emissive,
                                          velocity, depth, true);
        }
        if (m_bParallelAttachmentsReady)
        {
            RefreshGBufferPrograms();
            for (const DrawCommand& command : context.GetActiveOpaqueCommands())
            {
                const MaterialResourceData* materialData =
                    context.Resources.Materials && command.Draw.MaterialHandle.IsValid()
                        ? context.Resources.Materials->GetData(command.Draw.MaterialHandle)
                        : nullptr;
                GetGBufferPipeline(context, materialData, command.Draw.PayloadKind == DrawPayloadKind::Skinned,
                                   ResolveGBufferDrawOpacity(command), command.Draw.bLodCrossfade,
                                   HasGBufferVertexExtras(context, command), ResolveGBufferProgramOverride(command));
            }
            PrepareConstantMaterialTextures(context);
            m_bConstantTexturesPrepared = true;
        }
        // 以後の Execute は表を読むだけにする。準備失敗時も作業スレッドで再試行しない。
        m_bPipelinesPrepared = true;
    }

    void GBufferPass::PrepareConstantMaterialTextures(const ViewRenderContext& context, bool bOverlayOnly)
    {
        // Execute の BuildMaterialDescriptor と同じ条件（スカラー値があり、その枠のテクスチャが無い）で作る
        const auto* materials = context.Resources.Materials;
        if (!materials || (!bOverlayOnly && ShouldSkipDraws(context.Device, context.GetActiveDebugMode())))
        {
            return;
        }
        for (const DrawCommand& command : context.GetActiveOpaqueCommands())
        {
            MaterialHandle materialHandle;
            materialHandle.Id = command.Draw.MaterialHandle.Id;
            if (!materialHandle.IsValid())
            {
                continue;
            }
            const auto* matData = materials->GetData(materialHandle);
            if (!matData || (bOverlayOnly && !IsGBufferOverlayDraw(command, matData)))
            {
                continue;
            }
            if (IsFurShellDraw(command))
            {
                bool bWireframe = false;
#if NORVES_BUILD_DEVELOPMENT
                bWireframe = context.GetActiveDebugMode() == DebugViewMode::Wireframe;
#endif
                GBufferPipelineKey furKey = MakeGBufferPipelineKey(matData, true, bWireframe,
                                                                    ResolveGBufferDrawOpacity(command),
                                                                    HasGBufferVertexExtras(context, command));
                furKey.Program = MakeGBufferProgramId(FurShellGBufferProgramName);
                if (m_Pipelines.Find(furKey))
                {
                    continue;
                }
            }
            if (matData->Metallic >= 0.0f && !matData->MetallicTexture.IsValid())
            {
                GetOrCreateConstantGrayTexture(matData->Metallic);
            }
            if (matData->Roughness >= 0.0f && !matData->RoughnessTexture.IsValid())
            {
                GetOrCreateConstantGrayTexture(matData->Roughness);
            }
        }
    }

    void GBufferPass::Execute(ViewRenderContext &context)
    {
        ReloadPendingShaders(context);
        ExecuteWithPuddleField(context, RHI::TexturePtr{});
    }

    void GBufferPass::ExecuteWithPuddleField(ViewRenderContext &context, const RHI::TexturePtr& puddleField)
    {
        if (!context.CommandList)
        {
            return;
        }

        const bool bGBufferResourcesReady = AreGBufferResourcesReady();

        if (!m_GBufferRenderPass || !m_GBufferFramebuffer || !bGBufferResourcesReady)
        {
            NORVES_LOG_WARNING("GBufferPass", "GBuffer の準備ができていないため描画を飛ばします");
            return;
        }

        if (!m_bPipelinesPrepared)
        {
            RefreshGBufferPrograms();
        }

        // SharedResourceRegistry は legacy/fallback bridge の互換経路でのみ公開する。
        if (m_bRegisterLegacyBridge && context.SharedResources)
        {
            context.SharedResources->RegisterTexturePtr("GBuffer_Albedo", m_AlbedoTexture);
            context.SharedResources->RegisterTexturePtr("GBuffer_Normal", m_NormalTexture);
            context.SharedResources->RegisterTexturePtr("GBuffer_Material", m_MaterialTexture);
            context.SharedResources->RegisterTexturePtr("GBuffer_Emissive", m_EmissiveTexture);
            context.SharedResources->RegisterTexturePtr("GBuffer_Velocity", m_VelocityTexture);
            context.SharedResources->RegisterTexturePtr("GBuffer_Depth", m_DepthTexture);
        }

        RHI::Viewport viewport = context.GetActiveLocalViewport();
        RHI::ScissorRect scissor = context.GetActiveLocalScissor();

        // ========================================
        // DrawCommand駆動の描画
        // ========================================
        const DrawCommandView activeOpaqueCommands = context.GetActiveOpaqueCommands();
        auto *materials = context.Resources.Materials;
        auto *textures = context.Resources.Textures;
        auto *meshes = context.Resources.Meshes;
        // ビジビリティバッファの解決が GBuffer を書くときは、描かずにクリアだけを行う
        if (ShouldSkipDraws(context.Device, context.GetActiveDebugMode()))
        {
            TryEnqueueNativeClearPass(context, viewport, scissor, meshes);
            return;
        }
        if (!m_SceneRenderer || !materials || !textures || (!meshes && !context.SkinnedMeshes))
        {
            TryEnqueueNativeClearPass(context, viewport, scissor, meshes);
            return;
        }

        // DrawCommand配列を取得（GameThreadでスナップショット済み）
        const DrawCommandView opaqueCommands = activeOpaqueCommands;
        if (opaqueCommands.empty())
        {
            TryEnqueueNativeClearPass(context, viewport, scissor, meshes);
            return;
        }

        RecordGBufferDraws(context, m_GBufferRenderPass, m_GBufferFramebuffer, DrawSelection::All, puddleField);
    }

    void GBufferPass::PrepareProgramOverlay(const ViewRenderContext& context)
    {
#if NORVES_BUILD_DEVELOPMENT
        // 重ね描きのパスから呼ばれても、シェーダーを保持し、差し替えるのはこのパス。
        ShaderLoadOwnerScope owner(GetName());
#endif
        ReloadPendingShaders(context);
        m_bProgramOverlayPrepared = false;
        if (!m_bInitialized || !context.Resources.Materials)
        {
            return;
        }
        if (!m_GBufferRenderPass || !m_bRenderPassUsesRenderGraphInitialStates)
        {
            // グラフのテクスチャが確保される前でも、設定された形式で互換の render pass を用意できる。
            const RHI::TexturePtr empty;
            const RenderPassSignature signature = CreateGBufferRenderPassSignature(
                ResolveGBufferWidth(context), ResolveGBufferHeight(context), empty, empty, empty, empty, empty, empty, true);
            if (!EnsureGBufferRenderPass(signature))
            {
                return;
            }
        }
        if (!AreGBufferResourcesReady())
        {
            return;
        }
        RefreshGBufferPrograms();
        for (const DrawCommand& command : context.GetActiveOpaqueCommands())
        {
            const MaterialResourceData* material = command.Draw.MaterialHandle.IsValid()
                                                       ? context.Resources.Materials->GetData(command.Draw.MaterialHandle)
                                                       : nullptr;
            if (IsGBufferOverlayDraw(command, material))
            {
                GetGBufferPipeline(context, material, command.Draw.PayloadKind == DrawPayloadKind::Skinned,
                                   ResolveGBufferDrawOpacity(command), command.Draw.bLodCrossfade,
                                   HasGBufferVertexExtras(context, command), ResolveGBufferProgramOverride(command));
            }
        }
        PrepareConstantMaterialTextures(context, true);
        m_bProgramOverlayPrepared = true;
    }

    void GBufferPass::RecordProgramOverlay(ViewRenderContext& context,
                                           const RHI::RenderPassPtr& renderPass,
                                           const RHI::FramebufferPtr& framebuffer)
    {
        if (!m_bProgramOverlayPrepared || !renderPass || !framebuffer || !context.CommandList ||
            !m_SceneRenderer || !context.Resources.Materials || !context.Resources.Textures ||
            (!context.Resources.Meshes && !context.SkinnedMeshes))
        {
            return;
        }
        // 記録中は準備した表とテクスチャを読むだけにする。
        m_bConstantTexturesPrepared = true;
        RecordGBufferDraws(context, renderPass, framebuffer, DrawSelection::OverlayOnly, m_PuddleFieldTexture);
        m_bConstantTexturesPrepared = false;
    }

    void GBufferPass::RecordGBufferDraws(ViewRenderContext& context,
                                         const RHI::RenderPassPtr& renderPass,
                                         const RHI::FramebufferPtr& framebuffer,
                                         DrawSelection selection,
                                         const RHI::TexturePtr& puddleField)
    {
        const DrawCommandView opaqueCommands = context.GetActiveOpaqueCommands();
        auto* materials = context.Resources.Materials;
        auto* textures = context.Resources.Textures;
        auto* meshes = context.Resources.Meshes;
        const RHI::Viewport viewport = context.GetActiveLocalViewport();
        const RHI::ScissorRect scissor = context.GetActiveLocalScissor();
        const uint64_t instanceDataSize64 = context.InstanceDataBuffer
                                                ? context.InstanceDataBuffer->GetSize()
                                                : 0;

        const uint32_t instanceDataSize = instanceDataSize64 > 0xFFFFFFFFull
                                              ? 0xFFFFFFFFu
                                              : static_cast<uint32_t>(instanceDataSize64);

        // カメラ行列の構築
        using namespace NorvesLib::Math;

        CameraViewConstants cameraConstants;
        float cameraPos[4] = {0.0f, 1.5f, 4.0f, 1.0f};

        const CameraProxy *activeCamera = context.GetActiveCamera();
        if (activeCamera)
        {
            cameraConstants =
                CameraViewConstants::BuildForDevice(*activeCamera, context.GetActiveAspectRatio(), context.Device);
            cameraConstants.CopyCameraPosition(cameraPos);
        }

        const SkinnedLodView skinnedLodView = activeCamera
            ? MakeSkinnedLodView(cameraConstants, context.GetActiveRenderHeight())
            : SkinnedLodView{};
        SkinnedViewFrustum skinnedViewFrustum;
        if (activeCamera && context.SnapshotScene && context.SnapshotScene->bSkinnedViewCulling)
        {
            skinnedViewFrustum = MakeSkinnedViewFrustum(cameraConstants.ViewProjectionMatrix);
        }

        const CameraProxy *previousCamera = context.GetPreviousCamera();
        const bool bHasPreviousCamera = activeCamera != nullptr && previousCamera != nullptr;
        CameraViewConstants previousCameraConstants = cameraConstants;
        if (bHasPreviousCamera)
        {
            previousCameraConstants =
                CameraViewConstants::BuildForDevice(*previousCamera,
                                                    context.GetActiveAspectRatio(),
                                                    context.Device);
        }

        // UBOデータ構造体（std140レイアウト）
        struct PerObjectUBO
        {
            float view[16];
            float projection[16];
            float previousView[16];
            float previousProjection[16];
            float cameraPosition[4];
            float emissiveChromaticityAndLuminanceNits[4];
            float pomParams[4];     // x=heightScale, y=hasHeightMap(0 or 1), z=ORMの1枚を metallic の枠に張ったか(0 or 1), w=法線が2チャンネルか(0 or 1)
            float frameParams[4]; // x=前フレームカメラ履歴の有効フラグ, y=発光に掛けるプリエクスポージャ, z=材質のテクスチャが sparse（VT）か（1/0）, w=VT のフィードバックのパラメータ（アルベド。0 は書かない）
            float vtFeedbackParams[4]; // VT のフィードバックのパラメータ: x=法線, y=ORM（metallic の枠）, z=高さ（0 は書かない）, w=鏡面の無い材質か（1/0。gbuffer.frag が > 0.5 を判定し、Normal.w の DIFFUSE_ONLY の受け手の印へ変換）
            float shadingParams[4]; // 材質の値。スキンではインスタンスの値を重ねる。負は未指定。
            float shadingModel[4]; // x=GBuffer の ID、y=cutoff、z=切り抜き方式（0/1/2）、w=Hash の位相
            float vertexAnimInstanceParams[4] = {-1.0f, -1.0f, -1.0f, -1.0f};
            float vertexAnimTime[4];
            float specularAAParams[4]; // x=鏡面の AA の強さ、y=NormalScale、z=材質のテクスチャの印（1=発光テクスチャ、2=NormalScale）、w=発光の VT 要求パラメータ（0 は要求なし）
            float vertexAnimMaterial0[4];
            float vertexAnimMaterial1[4];
            ViewClearanceGpuData viewClearance;
            float dissolveEdge[4]; // rgb=縁の色、a=縁の発光輝度
            float dissolveSweep[4]; // xyz=掃引の向き、w=掃引の強さ
            float dissolveParams[4]; // x=有効の印、y=ノイズのスケール、z=縁の幅、w=ディザの幅
            uint32_t dissolveProtectBones[4]; // 保護する骨のビットの組
        };
        static_assert(offsetof(PerObjectUBO, vertexAnimInstanceParams) == 368u);
        static_assert(offsetof(PerObjectUBO, vertexAnimTime) == 384u);
        static_assert(offsetof(PerObjectUBO, specularAAParams) == 400u);
        static_assert(offsetof(PerObjectUBO, vertexAnimMaterial0) == 416u);
        static_assert(offsetof(PerObjectUBO, vertexAnimMaterial1) == 432u);
        static_assert(offsetof(PerObjectUBO, viewClearance) == 448u);
        static_assert(offsetof(PerObjectUBO, dissolveEdge) == 512u);
        static_assert(offsetof(PerObjectUBO, dissolveSweep) == 528u);
        static_assert(offsetof(PerObjectUBO, dissolveParams) == 544u);
        static_assert(offsetof(PerObjectUBO, dissolveProtectBones) == 560u);
        static_assert(sizeof(PerObjectUBO) == 576u, "UBO_SIZE（Initialize のアロケータの大きさ）と合わせる");

        struct FurPerObjectUBO
        {
            PerObjectUBO Object;
            FurMaterialGpuParams Material;
            FurShellDrawGpuParams Draw;
        };
        static_assert(offsetof(FurPerObjectUBO, Material) == 576u);
        static_assert(offsetof(FurPerObjectUBO, Draw) == 1072u);
        static_assert(sizeof(FurPerObjectUBO) == 1104u);

        // ビュー・プロジェクション行列を事前変換
        float viewData[16];
        float projData[16];
        float previousViewData[16];
        float previousProjData[16];
        cameraConstants.CopyShaderView(viewData);
        cameraConstants.CopyShaderProjection(projData);
        previousCameraConstants.CopyShaderView(previousViewData);
        previousCameraConstants.CopyShaderProjection(previousProjData);

        ViewClearanceGpuData occluderViewClearance{};
        if (activeCamera)
        {
            const bool bApply = activeCamera->ViewClearance.bAffectOccluders;
            occluderViewClearance = MakeViewClearanceGpuData(activeCamera->ViewClearance, bApply);
            if (occluderViewClearance.Control[1] != 0.0f)
            {
                occluderViewClearance.Control[2] = static_cast<float>(context.FrameNumber % 64u);
            }
        }

        PerObjectUBO frameTemplate{};
        MakeSpecularAAConstants(frameTemplate.specularAAParams);
        MakeVertexAnimationTimeConstants(context.ExtensionFrame, context.bVertexAnimationTestDisplacement,
                                         frameTemplate.vertexAnimTime);
        std::memcpy(frameTemplate.view, viewData, sizeof(viewData));
        std::memcpy(frameTemplate.projection, projData, sizeof(projData));
        std::memcpy(frameTemplate.previousView, previousViewData, sizeof(previousViewData));
        std::memcpy(frameTemplate.previousProjection, previousProjData, sizeof(previousProjData));
        std::memcpy(frameTemplate.cameraPosition, cameraPos, sizeof(cameraPos));
        frameTemplate.frameParams[0] = bHasPreviousCamera ? 1.0f : 0.0f;
        // 発光はプリエクスポージャ後の値で GBuffer_Emissive（RGBA16F）へ書く。LightingPass は同じ値を使う。
        frameTemplate.frameParams[1] = ResolveSceneColorPreExposure(activeCamera);

        // 風の定数を記録ごとに一度借り、すべての材質の記述子で共有する。
        struct VertexAnimationWindFrame
        {
            float windA[4];
            float windB[4];
        };
        static_assert(sizeof(VertexAnimationWindFrame) == 32u);
        // フレームの持ち主が無いときや借りられないときは、未束縛のまま描かない。
        if (!context.FrameResources)
        {
            return;
        }
        VertexAnimationWindFrame windFrame{};
        PackVertexAnimationWindConstants(context.Wind, windFrame.windA, windFrame.windB);
        const FrameUploadAllocation windAllocation = context.FrameResources->AllocateConstants(windFrame);
        if (!windAllocation.IsValid())
        {
            return;
        }

        auto gBufferCommands = MakeShared<Container::VariableArray<DrawCommand>>();

        // VT の要求を書く先（このフレームのバッファ。対応しないデバイスでは null で、シェーダーに binding は入らない）
        const TextureResources::VirtualTextureFeedbackTarget feedbackTarget = textures->GetVirtualTextureFeedbackTarget();

        // この記録の中だけで使う（記述子はビュー・フレームの定数と Hash の位相を含み、次の記録へ持ち越さない）
        // 材質 ID と発光テクスチャ ID の組で記述子を共有する。
        using MaterialTextureDescriptorCache = Container::UnorderedMap<uint64_t, RHI::DescriptorSetPtr>;
        Container::UnorderedMap<uint64_t, MaterialTextureDescriptorCache> materialDescriptorCache;
        // 共有の切れ端は読み取りだけ。無いときも現在の記録の口から借り、パスの共有状態へ保存しない。
        const FrameUploadAllocation environmentConstants = AcquireEnvironmentConstants(context);
        const FrameUploadAllocation puddleSurfaceConstants = AcquirePuddleSurfaceConstants(context);
        const bool bOverheadUsable = IsOverheadHeightMapUsable(context);
        const RHI::TexturePtr overheadTexture = bOverheadUsable ? context.OverheadHeightMap.Texture : m_DefaultBlackTexture;
        const RHI::SamplerPtr overheadSampler = bOverheadUsable && context.OverheadHeightMap.Sampler
                                                    ? context.OverheadHeightMap.Sampler : m_PuddleFieldSampler;
        const RHI::TexturePtr puddleTexture = puddleField ? puddleField : m_DefaultBlackTexture;
        const bool bMaterialDescriptorCacheEnabled = IsMaterialDescriptorCacheEnabled();

        auto ResolveTexture = [&](TextureHandle handle, const RHI::TexturePtr& defaultTex) -> RHI::TexturePtr
        {
            if (handle.IsValid() && textures)
            {
                auto tex = textures->GetRHITexturePtr(handle);
                if (tex)
                {
                    return tex;
                }
            }
            return defaultTex;
        };

        auto BuildMaterialDescriptor = [&](const DrawCommand& command) -> RHI::DescriptorSetPtr
        {
            const uint64_t materialKey = command.Draw.MaterialHandle.Id;
            const bool bFurShell = IsFurShellDraw(command);
            auto allocation = (bFurShell ? m_FurUniformAllocator : m_UniformAllocator).Allocate(context.FrameResources);
            if (!allocation.UniformBuffer)
            {
                return nullptr;
            }

            PerObjectUBO uboData = frameTemplate;
            for (uint32_t i = 0; i < ShadingParamCount; ++i)
            {
                uboData.shadingParams[i] = -1.0f;
            }
            uboData.shadingModel[0] = static_cast<float>(ToGBufferShadingModelId(ShadingModel::DefaultLit));
            uboData.shadingModel[1] = 0.0f;
            uboData.shadingModel[2] = 0.0f;
            uboData.shadingModel[3] = 0.0f;

            TextureHandle matAlbedo;
            TextureHandle matNormal;
            TextureHandle matMetallic;
            TextureHandle matRoughness;
            TextureHandle matAO;
            TextureHandle matORM;
            TextureHandle matHeight;
            TextureHandle matEmissive;
            float matNormalScale = 1.0f;
            bool bMatNormalTwoChannel = false;
            float matHeightScale = 0.05f;
            float matMetallicValue = -1.0f;
            float matRoughnessValue = -1.0f;
            float matEmissiveChromaticityR = 0.0f;
            float matEmissiveChromaticityG = 0.0f;
            float matEmissiveChromaticityB = 0.0f;
            float matEmissiveLuminanceNits = 0.0f;
            bool bMatDiffuseOnly = false;

            MaterialHandle materialHandle;
            materialHandle.Id = materialKey;
            const float opacity = ResolveGBufferDrawOpacity(command);
            const MaterialResourceData* matData = nullptr;
            if (materialHandle.IsValid() && materials)
            {
                matData = materials->GetData(materialHandle);
                if (matData)
                {
                    matAlbedo = matData->AlbedoTexture;
                    PackVertexAnimationMaterialConstants(matData->VertexAnimation,
                                                         uboData.vertexAnimMaterial0, uboData.vertexAnimMaterial1);
                    matNormal = matData->NormalTexture;
                    matMetallic = matData->MetallicTexture;
                    matRoughness = matData->RoughnessTexture;
                    matAO = matData->AOTexture;
                    matORM = matData->ORMTexture;
                    matHeight = matData->HeightTexture;
                    matEmissive = matData->EmissiveTexture;
                    matNormalScale = matData->NormalScale;
                    bMatNormalTwoChannel = matData->bNormalTwoChannel;
                    matHeightScale = matData->HeightScale;
                    matMetallicValue = matData->Metallic;
                    matRoughnessValue = matData->Roughness;
                    matEmissiveChromaticityR = matData->EmissiveColor[0];
                    matEmissiveChromaticityG = matData->EmissiveColor[1];
                    matEmissiveChromaticityB = matData->EmissiveColor[2];
                    matEmissiveLuminanceNits = matData->EmissiveLuminanceNits;
                    bMatDiffuseOnly = matData->bDiffuseOnly;
                    if (matData->bViewClearanceOccluder)
                    {
                        uboData.viewClearance = occluderViewClearance;
                    }
                    for (uint32_t i = 0; i < ShadingParamCount; ++i)
                    {
                        uboData.shadingParams[i] = matData->ShadingParams[i];
                    }
                    uboData.shadingModel[0] = static_cast<float>(ToGBufferShadingModelId(matData->Shading));
                    uboData.shadingModel[1] = matData->AlphaCutoff;
                    uboData.shadingModel[2] = static_cast<float>(ResolveGBufferAlphaClip(matData, context.bTemporalAAApplied, opacity));
                    // TAA が掛からないビューでは Hash は Test に落ちるため、位相は使われない。
                    uboData.shadingModel[3] = static_cast<float>(context.bTemporalAAApplied ? context.TemporalAAJitterIndex : 0u);
                }
            }

            if (IsDissolveMaterial(matData))
            {
                const DissolveMaterialData& dissolve = matData->Dissolve;
                for (uint32_t i = 0; i < 3u; ++i)
                {
                    uboData.dissolveEdge[i] = dissolve.EdgeColor[i];
                    uboData.dissolveSweep[i] = dissolve.Direction[i];
                }
                uboData.dissolveEdge[3] = std::min(dissolve.EdgeEmissiveNits, DissolveEdgeEmissiveNitsMax);
                uboData.dissolveSweep[3] = dissolve.DirectionBias;
                uboData.dissolveParams[0] = 1.0f;
                uboData.dissolveParams[1] = dissolve.NoiseScale;
                uboData.dissolveParams[2] = dissolve.EdgeWidth;
                uboData.dissolveParams[3] = context.bTemporalAAApplied ? 0.0f : DissolveNoTemporalAADitherWidth;
                for (uint32_t i = 0; i < DissolveProtectBoneWordCount; ++i)
                {
                    uboData.dissolveProtectBones[i] = dissolve.ProtectBoneGroup[i];
                }
            }

            // スキンの記述子は描画ごとに作るため、インスタンス指定だけをここで重ねる。
            if (command.Draw.PayloadKind == DrawPayloadKind::Skinned)
            {
                for (uint32_t i = 0; i < ShadingParamCount; ++i)
                {
                    uboData.vertexAnimInstanceParams[i] = command.Draw.ShadingParams[i];
                    if (command.Draw.ShadingParams[i] >= 0.0f)
                    {
                        uboData.shadingParams[i] = command.Draw.ShadingParams[i];
                    }
                }
            }

            if (IsSkinnedGhostOpacity(opacity))
            {
                // インスタンスの指定を重ねた被覆率に残像の不透明度を掛ける。未指定は 1 とする。
                const float coverage = uboData.shadingParams[3] >= 0.0f ? uboData.shadingParams[3] : 1.0f;
                uboData.shadingParams[3] = coverage * opacity;
                if (!matData)
                {
                    uboData.shadingModel[1] = MaterialResourceData{}.AlphaCutoff;
                    uboData.shadingModel[2] = static_cast<float>(ResolveGBufferAlphaClip(matData, context.bTemporalAAApplied, opacity));
                    uboData.shadingModel[3] = static_cast<float>(context.bTemporalAAApplied ? context.TemporalAAJitterIndex : 0u);
                }
            }

            uboData.emissiveChromaticityAndLuminanceNits[0] = matEmissiveChromaticityR;
            uboData.emissiveChromaticityAndLuminanceNits[1] = matEmissiveChromaticityG;
            uboData.emissiveChromaticityAndLuminanceNits[2] = matEmissiveChromaticityB;
            uboData.emissiveChromaticityAndLuminanceNits[3] = matEmissiveLuminanceNits;

            const uint32_t materialTextureFlags =
                (matEmissive.IsValid() && matEmissiveLuminanceNits > 0.0f ? 1u : 0u) |
                (matNormalScale != 1.0f ? 2u : 0u);
            if (materialTextureFlags != 0u)
            {
                uboData.specularAAParams[1] = matNormalScale;
                uboData.specularAAParams[2] = static_cast<float>(materialTextureFlags);
            }

            uboData.pomParams[0] = matHeightScale;
            uboData.pomParams[1] = matHeight.IsValid() ? 1.0f : 0.0f;
            // ORM は metallic の枠に張り、シェーダーへフラグで伝える（descriptor の binding は増やさない）。
            // texture が解決できないときは別々の枠（既定値）の経路へ落とす。
            RHI::TexturePtr ormTex = bFurShell ? nullptr : ResolveTexture(matORM, nullptr);
            uboData.pomParams[2] = ormTex ? 1.0f : 0.0f;
            uboData.pomParams[3] = bMatNormalTwoChannel ? 1.0f : 0.0f;

            RHI::TexturePtr albedoTex = ResolveTexture(matAlbedo, m_DefaultWhiteTexture);
            RHI::TexturePtr normalTex = ResolveTexture(matNormal, m_DefaultFlatNormalTexture);
            // テクスチャが無く材質のスカラー値があるときは、その値の 1x1 テクスチャを既定値の代わりに使う。
            RHI::TexturePtr metallicDefault = m_DefaultBlackTexture;
            if (!bFurShell && matMetallicValue >= 0.0f && !matMetallic.IsValid())
            {
                if (RHI::TexturePtr constantTexture = GetOrCreateConstantGrayTexture(matMetallicValue))
                {
                    metallicDefault = constantTexture;
                }
            }
            RHI::TexturePtr roughnessDefault = m_DefaultMidGrayTexture;
            if (!bFurShell && matRoughnessValue >= 0.0f && !matRoughness.IsValid())
            {
                if (RHI::TexturePtr constantTexture = GetOrCreateConstantGrayTexture(matRoughnessValue))
                {
                    roughnessDefault = constantTexture;
                }
            }
            // テクスチャの読み替えは GR26 が材質ごとのテクスチャの枠を持つまでの暫定。
            uint32_t furMapMask = 0u;
            const auto ResolveFurTexture = [&](TextureHandle handle, uint32_t mask,
                                                const RHI::TexturePtr& defaultTexture) -> RHI::TexturePtr
            {
                if (RHI::TexturePtr texture = ResolveTexture(handle, nullptr))
                {
                    furMapMask |= mask;
                    return texture;
                }
                return defaultTexture;
            };
            RHI::TexturePtr metallicTex = bFurShell
                ? ResolveFurTexture(command.Skinned.Fur->Maps.Length, FurMapMaskLength, metallicDefault)
                : ResolveTexture(matMetallic, metallicDefault);
            RHI::TexturePtr roughnessTex = bFurShell
                ? ResolveFurTexture(command.Skinned.Fur->Maps.Flow, FurMapMaskFlow, roughnessDefault)
                : ResolveTexture(matRoughness, roughnessDefault);
            RHI::TexturePtr aoTex = bFurShell
                ? ResolveFurTexture(command.Skinned.Fur->Maps.DensityClump, FurMapMaskDensityClump, m_DefaultWhiteTexture)
                : ResolveTexture(matAO, m_DefaultWhiteTexture);
            if (ormTex)
            {
                // シェーダーは ORM のとき metallic の枠だけを読むが、descriptor の3枠は同じ texture で埋める。
                metallicTex = ormTex;
                roughnessTex = ormTex;
                aoTex = ormTex;
            }
            RHI::TexturePtr heightTex = bFurShell
                ? ResolveFurTexture(command.Skinned.Fur->Maps.Region, FurMapMaskRegion, m_DefaultBlackTexture)
                : ResolveTexture(matHeight, m_DefaultBlackTexture);
            RHI::TexturePtr emissiveTex = ResolveTexture(matEmissive, m_DefaultWhiteTexture);

            // 発光は標本するときだけ判定し、毛の殻ではアルベドだけを VT の対象にする。
            const RHI::ITexture* sampledEmissive = !bFurShell && (materialTextureFlags & 1u) != 0u ? emissiveTex.get() : nullptr;
            const bool bVirtualTexture = bFurShell
                ? AnySparseTexture(albedoTex)
                : AnySparseTexture(albedoTex, normalTex, metallicTex, roughnessTex, aoTex, heightTex, sampledEmissive);
            uboData.frameParams[2] = bVirtualTexture ? 1.0f : 0.0f;
            uboData.specularAAParams[3] = static_cast<float>(
                ResolveVirtualTextureFeedbackParam(textures, matEmissive, sampledEmissive, feedbackTarget));
            // アルベドが VT のとき、シェーダーがこのフレームの要求を書く（24bit 以下の整数は float に正確に載る）
            uboData.frameParams[3] = static_cast<float>(
                ResolveVirtualTextureFeedbackParam(textures, matAlbedo, albedoTex.get(), feedbackTarget));
            // 法線・ORM・高さも VT のとき、それぞれの表の番号で要求を書く（ORM の枠は metallic に張ったテクスチャ）
            uboData.vtFeedbackParams[0] = static_cast<float>(
                ResolveVirtualTextureFeedbackParam(textures, matNormal, normalTex.get(), feedbackTarget));
            uboData.vtFeedbackParams[1] = static_cast<float>(
                ResolveVirtualTextureFeedbackParam(textures, matORM, ormTex.get(), feedbackTarget));
            uboData.vtFeedbackParams[2] = static_cast<float>(
                ResolveVirtualTextureFeedbackParam(textures, matHeight, heightTex.get(), feedbackTarget));
            uboData.vtFeedbackParams[3] = bMatDiffuseOnly ? 1.0f : 0.0f;
            if (bFurShell)
            {
                uboData.pomParams[0] = 0.0f;
                uboData.pomParams[1] = 0.0f;
                uboData.shadingModel[0] = static_cast<float>(ToGBufferShadingModelId(ShadingModel::Fur));
                uboData.shadingModel[1] = 0.5f;
                uboData.shadingModel[2] = static_cast<float>(context.bTemporalAAApplied ? GBufferAlphaClip::Hash
                                                                                     : GBufferAlphaClip::Test);
                uboData.shadingModel[3] = static_cast<float>(context.bTemporalAAApplied ? context.TemporalAAJitterIndex : 0u);
                // ファーのフィードバックはアルベドだけ。ほかの枠はファー専用のマップとして読む。
                uboData.vtFeedbackParams[0] = 0.0f;
                uboData.vtFeedbackParams[1] = 0.0f;
                uboData.vtFeedbackParams[2] = 0.0f;
                uboData.vtFeedbackParams[3] = 0.0f;
                FurPerObjectUBO furUbo{};
                furUbo.Object = uboData;
                furUbo.Material = PackFurMaterialGpuParams(*command.Skinned.Fur,
                                                          std::max(uboData.shadingParams[0], 0.0f));
                // 解決できなかったマップは、既定テクスチャを束縛しても有効の印を立てない。
                furUbo.Material.Counts[2] &= furMapMask;
                furUbo.Draw.Force[0] = command.Skinned.FurForce.x;
                furUbo.Draw.Force[1] = command.Skinned.FurForce.y;
                furUbo.Draw.Force[2] = command.Skinned.FurForce.z;
                furUbo.Draw.Force[3] = 0.0f;
                furUbo.Draw.Shell[0] = static_cast<float>(command.Skinned.ShellCount);
                furUbo.Draw.Shell[1] = command.Skinned.LastShellFraction;
                furUbo.Draw.Shell[2] = static_cast<float>(command.Skinned.ShellCount - 1u) + command.Skinned.LastShellFraction;
                furUbo.Draw.Shell[3] = matRoughnessValue >= 0.0f ? matRoughnessValue : 0.5f;
                allocation.Write(&furUbo, sizeof(furUbo));
            }
            else
            {
                allocation.Write(&uboData, sizeof(PerObjectUBO));
            }

            allocation.DescriptorSet->BindTexture(1, albedoTex);
            allocation.DescriptorSet->BindSampler(1, m_DefaultLinearSampler);
            allocation.DescriptorSet->BindTexture(2, normalTex);
            allocation.DescriptorSet->BindSampler(2, m_DefaultLinearSampler);
            allocation.DescriptorSet->BindTexture(3, metallicTex);
            allocation.DescriptorSet->BindSampler(3, m_DefaultLinearSampler);
            allocation.DescriptorSet->BindTexture(4, roughnessTex);
            allocation.DescriptorSet->BindSampler(4, m_DefaultLinearSampler);
            allocation.DescriptorSet->BindTexture(5, aoTex);
            allocation.DescriptorSet->BindSampler(5, m_DefaultLinearSampler);
            allocation.DescriptorSet->BindTexture(6, heightTex);
            allocation.DescriptorSet->BindSampler(6, m_DefaultLinearSampler);
            allocation.DescriptorSet->BindTexture(EmissiveTextureBindingIndex, emissiveTex);
            allocation.DescriptorSet->BindSampler(EmissiveTextureBindingIndex, m_DefaultLinearSampler);
            if (command.Draw.PayloadKind == DrawPayloadKind::Skinned)
            {
                allocation.DescriptorSet->BindStorageBuffer(8,
                                                            command.Skinned.Prepared.PaletteBuffer,
                                                            0,
                                                            static_cast<uint32_t>(command.Skinned.Prepared.PaletteBuffer->GetSize()));
                allocation.DescriptorSet->BindStorageBuffer(9,
                                                            command.Skinned.Prepared.VertexBuffer,
                                                            0,
                                                            static_cast<uint32_t>(command.Skinned.Prepared.VertexBuffer->GetSize()));
                allocation.DescriptorSet->BindStorageBuffer(10,
                                                            command.Skinned.Prepared.PreviousPaletteBuffer,
                                                            0,
                                                            static_cast<uint32_t>(command.Skinned.Prepared.PreviousPaletteBuffer->GetSize()));
            }
            else if (context.InstanceDataBuffer && instanceDataSize > 0)
            {
                allocation.DescriptorSet->BindStorageBuffer(7,
                                                            context.InstanceDataBuffer,
                                                            0,
                                                            instanceDataSize);
            }
            else
            {
                return nullptr;
            }
            if (environmentConstants.IsValid())
            {
                allocation.DescriptorSet->BindConstantBuffer(EnvironmentBindingIndex, environmentConstants.Buffer,
                                                              environmentConstants.GetOffset32(), environmentConstants.GetSize32());
            }
            else
            {
                allocation.DescriptorSet->BindConstantBuffer(EnvironmentBindingIndex, m_DefaultEnvironmentBuffer,
                                                              0, sizeof(GPUEnvironmentParams));
            }
            if (puddleSurfaceConstants.IsValid())
            {
                allocation.DescriptorSet->BindConstantBuffer(PuddleSurfaceBindingIndex, puddleSurfaceConstants.Buffer,
                                                              puddleSurfaceConstants.GetOffset32(), puddleSurfaceConstants.GetSize32());
            }
            else
            {
                allocation.DescriptorSet->BindConstantBuffer(PuddleSurfaceBindingIndex, m_DefaultPuddleSurfaceBuffer,
                                                              0, sizeof(PuddleSurfaceGpuParams));
            }
            allocation.DescriptorSet->BindTexture(OverheadHeightMapBindingIndex, overheadTexture);
            allocation.DescriptorSet->BindSampler(OverheadHeightMapBindingIndex, overheadSampler);
            allocation.DescriptorSet->BindTexture(PuddleFieldBindingIndex, puddleTexture);
            allocation.DescriptorSet->BindSampler(PuddleFieldBindingIndex, m_PuddleFieldSampler);
            BindVirtualTextureFeedback(*allocation.DescriptorSet, VirtualTextureFeedbackBindingIndex, feedbackTarget);
            allocation.DescriptorSet->BindConstantBuffer(VertexAnimationWindBindingIndex,
                                                         windAllocation.Buffer,
                                                         windAllocation.GetOffset32(),
                                                         windAllocation.GetSize32());
            allocation.DescriptorSet->Update();

            return allocation.DescriptorSet;
        };

        // 同じ種類の並びを保ち、標準の後に重ね描きの材質と段の遷移の描画を積む。
        bool bAllocationFailed = false;
        Container::VariableArray<uint8_t> skinnedPartVisible;
        for (uint32_t overlayPass = 0; overlayPass < 2 && !bAllocationFailed; ++overlayPass)
        {
            if ((selection == DrawSelection::StandardOnly && overlayPass == 1) ||
                (selection == DrawSelection::OverlayOnly && overlayPass == 0))
            {
                continue;
            }
            for (const auto& cmd : opaqueCommands)
            {
                const MaterialResourceData* materialData =
                    materials && cmd.Draw.MaterialHandle.IsValid() ? materials->GetData(cmd.Draw.MaterialHandle) : nullptr;
                const float opacity = ResolveGBufferDrawOpacity(cmd);
                const bool bOverlayMaterial =
                    IsFurShellDraw(cmd) ||
                    ((m_SceneView || selection == DrawSelection::OverlayOnly || IsSkinnedGhostOpacity(opacity) ||
                      cmd.Draw.bLodCrossfade) && IsGBufferOverlayDraw(cmd, materialData));
                if (bOverlayMaterial != (overlayPass == 1))
                {
                    continue;
                }

                DrawCommand drawCommand = cmd;
                const bool bSkinned = cmd.Draw.PayloadKind == DrawPayloadKind::Skinned;
                if (bSkinned)
                {
                    if (!IsGBufferSkinnedDrawInView(cmd, skinnedViewFrustum, context.bVertexAnimationTestDisplacement))
                    {
                        continue;
                    }
                    if (!TryPrepareSkinnedCommand(context, cmd, drawCommand))
                    {
                        continue;
                    }
                    const auto& frameLease = drawCommand.Skinned.FrameLease;
                    SkinnedPartDrawOptions partDrawOptions{.PartVisible = {}, .bFrontToBack = true};
                    if (skinnedViewFrustum.bValid && frameLease && frameLease->IsValid() &&
                        frameLease->AssetLease->HasLodTables())
                    {
                        const float furLength = drawCommand.Skinned.Fur
                            ? ComputeFurMaxShellLengthMeters(*drawCommand.Skinned.Fur) : 0.0f;
                        const Math::Vector3 furExpansion(furLength, furLength, furLength);
                        BuildSkinnedPartVisibility(frameLease->AssetLease->GetLodTables(), drawCommand.Draw.SubMeshIndex,
                            drawCommand,
                            [&](Math::AABB partWorldBounds)
                            {
                                partWorldBounds.Min -= furExpansion;
                                partWorldBounds.Max += furExpansion;
                                ExpandBoundsForVertexAnimationTest(partWorldBounds, context.bVertexAnimationTestDisplacement,
                                                                   drawCommand.Draw.ShadingParams[2]);
                                return IsSkinnedBoundsInView(partWorldBounds, Math::Matrix4x4::Identity, skinnedViewFrustum);
                            },
                            skinnedPartVisible);
                        partDrawOptions.PartVisible = skinnedPartVisible;
                    }
                    if (context.SkinnedMeshes->ResolvePartDraws(frameLease, drawCommand, skinnedLodView, 0.0f,
                                                               drawCommand.Skinned.PartDraws, nullptr, partDrawOptions) &&
                        drawCommand.Skinned.PartDraws.empty())
                    {
                        continue;
                    }
                    if (IsFurShellDraw(drawCommand))
                    {
                        const FurShellSelection shells = SelectFurShellsForDraw(drawCommand.Skinned.Fur->Params,
                            cmd.Draw.WorldMatrix, cmd.Skinned.bHasLocalBounds, cmd.Skinned.LocalBounds,
                            Vector3(cameraPos[0], cameraPos[1], cameraPos[2]));
                        drawCommand.Skinned.ShellCount = shells.ShellCount;
                        drawCommand.Skinned.LastShellFraction = shells.LastShellFraction;
                    }
                }
                else
                {
                    if (!context.InstanceDataBuffer || instanceDataSize == 0)
                    {
                        continue;
                    }
                    drawCommand.Pipeline = GetGBufferPipeline(context, materialData, false, 1.0f, cmd.Draw.bLodCrossfade,
                                                              HasGBufferVertexExtras(context, cmd));
                }
                if (!drawCommand.Pipeline)
                {
                    continue;
                }

                const uint64_t materialKey = drawCommand.Draw.MaterialHandle.Id;
                RHI::DescriptorSetPtr descriptorSet;
                if (!bSkinned && bMaterialDescriptorCacheEnabled)
                {
                    const uint64_t emissiveTextureKey = materialData ? materialData->EmissiveTexture.Id : 0u;
                    descriptorSet = ResolveMaterialDescriptor<MaterialTextureDescriptorCache, RHI::DescriptorSetPtr>(
                        materialDescriptorCache[materialKey],
                        emissiveTextureKey,
                        [&](uint64_t) { return BuildMaterialDescriptor(drawCommand); });
                }
                else
                {
                    descriptorSet = BuildMaterialDescriptor(drawCommand);
                }

                if (!descriptorSet)
                {
                    NORVES_LOG_WARNING("GBufferPass", "UBO の確保に失敗したため残りの描画を飛ばします");
                    bAllocationFailed = true;
                    break;
                }

                drawCommand.DescriptorSet = descriptorSet;
                drawCommand.DescriptorSetSlot = 0;
                gBufferCommands->push_back(drawCommand);
            }
        }

        EnqueueGBufferGeometryPass(context, renderPass, framebuffer, gBufferCommands, viewport, scissor, meshes);
    }

    RHI::TexturePtr GBufferPass::GetOrCreateConstantGrayTexture(float value)
    {
        const float clamped = value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value);
        const uint32_t level = static_cast<uint32_t>(clamped * 255.0f + 0.5f);
        auto found = m_ConstantGrayTextures.find(level);
        if (found != m_ConstantGrayTextures.end())
        {
            return found->second;
        }
        // 準備段を経たフレームの Execute（並列の記録のワーカー）は、転送を伴う作成をしない（呼び出し側は既定の値へ戻る）
        if (!m_Device || m_bConstantTexturesPrepared)
        {
            return nullptr;
        }

        RHI::TextureDesc texDesc;
        texDesc.Width = 1;
        texDesc.Height = 1;
        texDesc.TextureFormat = RHI::Format::R8G8B8A8_UNORM;
        texDesc.Usage = RHI::ResourceUsage::ShaderRead;
        texDesc.DebugName = "MaterialConstantGray1x1";
        RHI::TexturePtr texture = m_Device->CreateTexture(texDesc);
        if (!texture)
        {
            NORVES_LOG_WARNING("GBufferPass", "Failed to create constant material texture level=%u", level);
            return nullptr;
        }
        const uint8_t gray = static_cast<uint8_t>(level);
        uint8_t pixel[4] = {gray, gray, gray, 255};
        texture->Update(pixel, 4, 4);
        m_ConstantGrayTextures[level] = texture;
        return texture;
    }

    bool GBufferPass::IsMaterialDescriptorCacheEnabled()
    {
        if (m_MaterialDescriptorCacheState < 0)
        {
            char disableValue[16] = {};
            const DWORD valueLength = ::GetEnvironmentVariableA("NORVES_DISABLE_MATERIAL_DESCRIPTOR_CACHE",
                                                                disableValue,
                                                                static_cast<DWORD>(sizeof(disableValue)));

            bool bDisabled = false;
            if (valueLength > 0 && valueLength < static_cast<DWORD>(sizeof(disableValue)))
            {
                bDisabled = ::lstrcmpiA(disableValue, "1") == 0 ||
                            ::lstrcmpiA(disableValue, "true") == 0 ||
                            ::lstrcmpiA(disableValue, "on") == 0;
            }

            m_MaterialDescriptorCacheState = bDisabled ? 0 : 1;
        }

        return m_MaterialDescriptorCacheState == 1;
    }

    void GBufferPass::EnqueueGBufferGeometryPass(
        ViewRenderContext &context,
        const RHI::RenderPassPtr& renderPass,
        const RHI::FramebufferPtr& framebuffer,
        Container::TSharedPtr<Container::VariableArray<DrawCommand>> drawCommands,
        const RHI::Viewport &viewport,
        const RHI::ScissorRect &scissor,
        MeshResources *meshes) const
    {
        if (!drawCommands)
        {
            drawCommands = MakeShared<Container::VariableArray<DrawCommand>>();
        }

        context.EnqueueFrameCommand(FrameCommand::CreateGeometryPass(renderPass,
                                                                     framebuffer,
                                                                     drawCommands,
                                                                     viewport,
                                                                     scissor,
                                                                     meshes));
    }

    bool GBufferPass::TryEnqueueNativeClearPass(ViewRenderContext &context,
                                                const RHI::Viewport &viewport,
                                                const RHI::ScissorRect &scissor,
                                                MeshResources *meshes) const
    {
        if (!m_bUsingRenderGraphResources)
        {
            return false;
        }

        EnqueueGBufferGeometryPass(context,
                                   m_GBufferRenderPass,
                                   m_GBufferFramebuffer,
                                   MakeShared<Container::VariableArray<DrawCommand>>(),
                                   viewport,
                                   scissor,
                                   meshes);
        return true;
    }

    bool GBufferPass::CreateGBufferResources(uint32_t width, uint32_t height, ViewRenderContext &context)
    {
        (void)context;

        if (!m_Device)
        {
            return false;
        }

        m_CurrentWidth = width;
        m_CurrentHeight = height;

        // ========================================
        // GBufferテクスチャ作成
        // ========================================
        m_AlbedoTexture = m_Device->CreateTexture(
            RHI::TextureDesc::RenderTarget(width, height, m_Settings.AlbedoFormat, "GBuffer_Albedo"));
        RHI::TextureDesc normalDesc =
            RHI::TextureDesc::RenderTarget(width, height, m_Settings.NormalFormat, "GBuffer_Normal");
        normalDesc.Usage = normalDesc.Usage | RHI::ResourceUsage::TransferSrc;
        m_NormalTexture = m_Device->CreateTexture(normalDesc);
        RHI::TextureDesc materialDesc =
            RHI::TextureDesc::RenderTarget(width, height, m_Settings.MaterialFormat, "GBuffer_Material");
        materialDesc.Usage = materialDesc.Usage | RHI::ResourceUsage::TransferSrc;
        m_MaterialTexture = m_Device->CreateTexture(materialDesc);
        RHI::TextureDesc emissiveDesc =
            RHI::TextureDesc::RenderTarget(width, height, m_Settings.EmissiveFormat, "GBuffer_Emissive");
        emissiveDesc.Usage = emissiveDesc.Usage | RHI::ResourceUsage::TransferSrc;
        m_EmissiveTexture = m_Device->CreateTexture(emissiveDesc);
        RHI::TextureDesc velocityDesc =
            RHI::TextureDesc::RenderTarget(width, height, m_Settings.VelocityFormat, "GBuffer_Velocity");
        velocityDesc.Usage = velocityDesc.Usage | RHI::ResourceUsage::TransferSrc;
        m_VelocityTexture = m_Device->CreateTexture(velocityDesc);
        m_DepthTexture = m_Device->CreateTexture(
            RHI::TextureDesc::DepthStencil(width, height, m_Settings.DepthFormat, "GBuffer_Depth"));

        if (!m_AlbedoTexture || !m_NormalTexture || !m_MaterialTexture || !m_EmissiveTexture ||
            !m_VelocityTexture || !m_DepthTexture)
        {
            NORVES_LOG_ERROR("GBufferPass", "Failed to create GBuffer textures");
            return false;
        }

        return PrepareGBufferAttachments(width,
                                         height,
                                         m_AlbedoTexture,
                                         m_NormalTexture,
                                         m_MaterialTexture,
                                         m_EmissiveTexture,
                                         m_VelocityTexture,
                                         m_DepthTexture,
                                         false);
    }

    uint32_t GBufferPass::ResolveGBufferWidth(const ViewRenderContext &context) const
    {
        return m_Settings.Width > 0 ? m_Settings.Width : context.GetActiveRenderWidth();
    }

    uint32_t GBufferPass::ResolveGBufferHeight(const ViewRenderContext &context) const
    {
        return m_Settings.Height > 0 ? m_Settings.Height : context.GetActiveRenderHeight();
    }

    bool GBufferPass::PrepareGBufferAttachments(uint32_t width,
                                                uint32_t height,
                                                const RHI::TexturePtr& albedo,
                                                const RHI::TexturePtr& normal,
                                                const RHI::TexturePtr& material,
                                                const RHI::TexturePtr& emissive,
                                                const RHI::TexturePtr& velocity,
                                                const RHI::TexturePtr& depth,
                                                bool bUseRenderGraphInitialStates)
    {
        if (!m_Device)
        {
            return false;
        }

        if (!albedo || !normal || !material || !emissive || !velocity || !depth)
        {
            NORVES_LOG_ERROR("GBufferPass", "GBuffer attachment textures are incomplete");
            return false;
        }

        m_AlbedoTexture = albedo;
        m_NormalTexture = normal;
        m_MaterialTexture = material;
        m_EmissiveTexture = emissive;
        m_VelocityTexture = velocity;
        m_DepthTexture = depth;
        m_CurrentWidth = width;
        m_CurrentHeight = height;
        m_bUsingRenderGraphResources = bUseRenderGraphInitialStates;

        const RenderPassSignature signature = CreateGBufferRenderPassSignature(width,
                                                                               height,
                                                                               albedo,
                                                                               normal,
                                                                               material,
                                                                               emissive,
                                                                               velocity,
                                                                               depth,
                                                                               bUseRenderGraphInitialStates);

        if (!EnsureGBufferRenderPass(signature))
        {
            return false;
        }

        if (!EnsureGBufferFramebuffer(width,
                                      height,
                                      albedo,
                                      normal,
                                      material,
                                      emissive,
                                      velocity,
                                      depth))
        {
            return false;
        }

        return AreGBufferResourcesReady();
    }

    bool GBufferPass::AttachmentSignatureEquals(const AttachmentSignature& lhs,
                                                const AttachmentSignature& rhs) const
    {
        return lhs.Kind == rhs.Kind &&
               lhs.Format == rhs.Format &&
               lhs.LoadOp == rhs.LoadOp &&
               lhs.StoreOp == rhs.StoreOp &&
               lhs.InitialState == rhs.InitialState &&
               lhs.FinalState == rhs.FinalState &&
               lhs.Target == rhs.Target &&
               lhs.Width == rhs.Width &&
               lhs.Height == rhs.Height &&
               lhs.bDepthReadOnly == rhs.bDepthReadOnly;
    }

    bool GBufferPass::RenderPassSignatureEquals(const RenderPassSignature& lhs,
                                                const RenderPassSignature& rhs) const
    {
        return lhs.bValid == rhs.bValid &&
               AttachmentSignatureEquals(lhs.Albedo, rhs.Albedo) &&
               AttachmentSignatureEquals(lhs.Normal, rhs.Normal) &&
               AttachmentSignatureEquals(lhs.Material, rhs.Material) &&
               AttachmentSignatureEquals(lhs.Emissive, rhs.Emissive) &&
               AttachmentSignatureEquals(lhs.Velocity, rhs.Velocity) &&
               AttachmentSignatureEquals(lhs.Depth, rhs.Depth);
    }

    GBufferPass::RenderPassSignature GBufferPass::CreateGBufferRenderPassSignature(
        uint32_t width,
        uint32_t height,
        const RHI::TexturePtr& albedo,
        const RHI::TexturePtr& normal,
        const RHI::TexturePtr& material,
        const RHI::TexturePtr& emissive,
        const RHI::TexturePtr& velocity,
        const RHI::TexturePtr& depth,
        bool bUseRenderGraphInitialStates) const
    {
        const RHI::ResourceState colorInitialState = bUseRenderGraphInitialStates
                                                         ? RHI::ResourceState::RenderTarget
                                                         : RHI::ResourceState::Undefined;
        const RHI::ResourceState depthInitialState = bUseRenderGraphInitialStates
                                                         ? RHI::ResourceState::DepthWrite
                                                         : RHI::ResourceState::Undefined;

        RenderPassSignature signature;
        signature.bValid = true;
        signature.Albedo = {RGAttachmentKind::Color,
                            albedo ? albedo->GetFormat() : m_Settings.AlbedoFormat,
                            RHI::AttachmentLoadOp::Clear,
                            RHI::AttachmentStoreOp::Store,
                            colorInitialState,
                            RHI::ResourceState::ShaderResource,
                            albedo.get(),
                            width,
                            height,
                            false};
        signature.Normal = {RGAttachmentKind::Color,
                            normal ? normal->GetFormat() : m_Settings.NormalFormat,
                            RHI::AttachmentLoadOp::Clear,
                            RHI::AttachmentStoreOp::Store,
                            colorInitialState,
                            RHI::ResourceState::ShaderResource,
                            normal.get(),
                            width,
                            height,
                            false};
        signature.Material = {RGAttachmentKind::Color,
                              material ? material->GetFormat() : m_Settings.MaterialFormat,
                              RHI::AttachmentLoadOp::Clear,
                              RHI::AttachmentStoreOp::Store,
                              colorInitialState,
                              RHI::ResourceState::ShaderResource,
                              material.get(),
                              width,
                              height,
                              false};
        signature.Emissive = {RGAttachmentKind::Color,
                              emissive ? emissive->GetFormat() : m_Settings.EmissiveFormat,
                              RHI::AttachmentLoadOp::Clear,
                              RHI::AttachmentStoreOp::Store,
                              colorInitialState,
                              RHI::ResourceState::ShaderResource,
                              emissive.get(),
                            width,
                            height,
                            false};
        signature.Velocity = {RGAttachmentKind::Color,
                              velocity ? velocity->GetFormat() : m_Settings.VelocityFormat,
                              RHI::AttachmentLoadOp::Clear,
                              RHI::AttachmentStoreOp::Store,
                              colorInitialState,
                              RHI::ResourceState::ShaderResource,
                              velocity.get(),
                              width,
                              height,
                              false};
        signature.Depth = {RGAttachmentKind::DepthStencil,
                           depth ? depth->GetFormat() : m_Settings.DepthFormat,
                           RHI::AttachmentLoadOp::Clear,
                           RHI::AttachmentStoreOp::Store,
                           depthInitialState,
                           RHI::ResourceState::ShaderResource,
                           depth.get(),
                           width,
                           height,
                           false};
        return signature;
    }

    bool GBufferPass::EnsureGBufferRenderPass(const RenderPassSignature &signature)
    {
        if (!m_Device)
        {
            return false;
        }

        if (m_GBufferRenderPass &&
            RenderPassSignatureEquals(m_RenderPassSignature, signature))
        {
            return true;
        }

        // デバイスは互換の条件（形式・load/store・layout）が同じなら同じレンダーパスを返すので、
        // 描画先の texture だけが替わったときはパイプラインを作り直さない
        const RHI::RenderPassPtr previousRenderPass = m_GBufferRenderPass;
        const auto resetPipelines = [this]()
        {
            m_Pipelines.Clear();
            m_ProgramShaders.clear();
        };
        m_GBufferRenderPass.reset();
        m_GBufferFramebuffer.reset();
        m_FramebufferAlbedoTexture = nullptr;
        m_FramebufferNormalTexture = nullptr;
        m_FramebufferMaterialTexture = nullptr;
        m_FramebufferEmissiveTexture = nullptr;
        m_FramebufferVelocityTexture = nullptr;
        m_FramebufferDepthTexture = nullptr;
        m_FramebufferWidth = 0;
        m_FramebufferHeight = 0;
        m_RenderPassSignature = {};

        // ========================================
        // MRT対応レンダーパス作成（5カラー + 1デプス）
        // ========================================
        RHI::RenderPassDesc rpDesc;

        // Albedo アタッチメント
        RHI::AttachmentDesc albedoAttach;
        albedoAttach.format = signature.Albedo.Format;
        albedoAttach.isDepthStencil = false;
        albedoAttach.clear = true;
        albedoAttach.clearColor[0] = 0.0f;
        albedoAttach.clearColor[1] = 0.0f;
        albedoAttach.clearColor[2] = 0.0f;
        albedoAttach.clearColor[3] = 0.0f;
        albedoAttach.loadOp = signature.Albedo.LoadOp;
        albedoAttach.storeOp = signature.Albedo.StoreOp;
        albedoAttach.initialState = signature.Albedo.InitialState;
        albedoAttach.finalState = signature.Albedo.FinalState;
        rpDesc.colorAttachments.push_back(albedoAttach);

        // Normal アタッチメント
        RHI::AttachmentDesc normalAttach;
        normalAttach.format = signature.Normal.Format;
        normalAttach.isDepthStencil = false;
        normalAttach.clear = true;
        normalAttach.clearColor[0] = 0.0f;
        normalAttach.clearColor[1] = 0.0f;
        normalAttach.clearColor[2] = 0.0f;
        normalAttach.clearColor[3] = 0.0f;
        normalAttach.loadOp = signature.Normal.LoadOp;
        normalAttach.storeOp = signature.Normal.StoreOp;
        normalAttach.initialState = signature.Normal.InitialState;
        normalAttach.finalState = signature.Normal.FinalState;
        rpDesc.colorAttachments.push_back(normalAttach);

        // Material アタッチメント
        RHI::AttachmentDesc materialAttach;
        materialAttach.format = signature.Material.Format;
        materialAttach.isDepthStencil = false;
        materialAttach.clear = true;
        materialAttach.clearColor[0] = 0.0f;
        materialAttach.clearColor[1] = 0.0f;
        materialAttach.clearColor[2] = 0.0f;
        materialAttach.clearColor[3] = 0.0f;
        materialAttach.loadOp = signature.Material.LoadOp;
        materialAttach.storeOp = signature.Material.StoreOp;
        materialAttach.initialState = signature.Material.InitialState;
        materialAttach.finalState = signature.Material.FinalState;
        rpDesc.colorAttachments.push_back(materialAttach);

        // Emissive アタッチメント（HDR自発光カラー）
        RHI::AttachmentDesc emissiveAttach;
        emissiveAttach.format = signature.Emissive.Format;
        emissiveAttach.isDepthStencil = false;
        emissiveAttach.clear = true;
        emissiveAttach.clearColor[0] = 0.0f;
        emissiveAttach.clearColor[1] = 0.0f;
        emissiveAttach.clearColor[2] = 0.0f;
        emissiveAttach.clearColor[3] = 0.0f;
        emissiveAttach.loadOp = signature.Emissive.LoadOp;
        emissiveAttach.storeOp = signature.Emissive.StoreOp;
        emissiveAttach.initialState = signature.Emissive.InitialState;
        emissiveAttach.finalState = signature.Emissive.FinalState;
        rpDesc.colorAttachments.push_back(emissiveAttach);

        // Velocity アタッチメント
        RHI::AttachmentDesc velocityAttach;
        velocityAttach.format = signature.Velocity.Format;
        velocityAttach.isDepthStencil = false;
        velocityAttach.clear = true;
        velocityAttach.clearColor[0] = 0.0f;
        velocityAttach.clearColor[1] = 0.0f;
        velocityAttach.clearColor[2] = 0.0f;
        velocityAttach.clearColor[3] = 0.0f;
        velocityAttach.loadOp = signature.Velocity.LoadOp;
        velocityAttach.storeOp = signature.Velocity.StoreOp;
        velocityAttach.initialState = signature.Velocity.InitialState;
        velocityAttach.finalState = signature.Velocity.FinalState;
        rpDesc.colorAttachments.push_back(velocityAttach);

        // Depth アタッチメント
        rpDesc.hasDepthStencil = true;
        rpDesc.depthStencilAttachment.format = signature.Depth.Format;
        rpDesc.depthStencilAttachment.isDepthStencil = true;
        rpDesc.depthStencilAttachment.clear = true;
        rpDesc.depthStencilAttachment.clearDepth = DepthConvention::ClearDepth();
        rpDesc.depthStencilAttachment.clearStencil = 0;
        rpDesc.depthStencilAttachment.loadOp = signature.Depth.LoadOp;
        rpDesc.depthStencilAttachment.storeOp = signature.Depth.StoreOp;
        rpDesc.depthStencilAttachment.initialState = signature.Depth.InitialState;
        rpDesc.depthStencilAttachment.finalState = signature.Depth.FinalState;

        m_GBufferRenderPass = m_Device->CreateRenderPass(rpDesc);
        if (!m_GBufferRenderPass)
        {
            resetPipelines();
            NORVES_LOG_ERROR("GBufferPass", "GBuffer の render pass を作れなかった");
            return false;
        }
        if (m_GBufferRenderPass != previousRenderPass)
        {
            resetPipelines();
        }

        m_bRenderPassUsesRenderGraphInitialStates =
            signature.Albedo.InitialState == RHI::ResourceState::RenderTarget &&
            signature.Depth.InitialState == RHI::ResourceState::DepthWrite;
        m_RenderPassSignature = signature;
        return true;
    }

    bool GBufferPass::EnsureGBufferFramebuffer(uint32_t width,
                                               uint32_t height,
                                               const RHI::TexturePtr& albedo,
                                               const RHI::TexturePtr& normal,
                                               const RHI::TexturePtr& material,
                                               const RHI::TexturePtr& emissive,
                                               const RHI::TexturePtr& velocity,
                                               const RHI::TexturePtr& depth)
    {
        if (m_GBufferFramebuffer &&
            m_FramebufferWidth == width &&
            m_FramebufferHeight == height &&
            m_FramebufferAlbedoTexture == albedo.get() &&
            m_FramebufferNormalTexture == normal.get() &&
            m_FramebufferMaterialTexture == material.get() &&
            m_FramebufferEmissiveTexture == emissive.get() &&
            m_FramebufferVelocityTexture == velocity.get() &&
            m_FramebufferDepthTexture == depth.get())
        {
            return true;
        }

        // ========================================
        // フレームバッファ作成
        // ========================================
        RHI::FramebufferDesc fbDesc;
        fbDesc.renderPass = m_GBufferRenderPass;
        fbDesc.colorTargets.push_back(m_AlbedoTexture);
        fbDesc.colorTargets.push_back(m_NormalTexture);
        fbDesc.colorTargets.push_back(m_MaterialTexture);
        fbDesc.colorTargets.push_back(m_EmissiveTexture);
        fbDesc.colorTargets.push_back(m_VelocityTexture);
        fbDesc.depthStencilTarget = m_DepthTexture;
        fbDesc.width = width;
        fbDesc.height = height;

        m_GBufferFramebuffer = m_Device->CreateFramebuffer(fbDesc);
        if (!m_GBufferFramebuffer)
        {
            NORVES_LOG_ERROR("GBufferPass", "Failed to create GBuffer framebuffer");
            return false;
        }

        m_FramebufferAlbedoTexture = albedo.get();
        m_FramebufferNormalTexture = normal.get();
        m_FramebufferMaterialTexture = material.get();
        m_FramebufferEmissiveTexture = emissive.get();
        m_FramebufferVelocityTexture = velocity.get();
        m_FramebufferDepthTexture = depth.get();
        m_FramebufferWidth = width;
        m_FramebufferHeight = height;
        return true;
    }

    bool GBufferPass::AreGBufferResourcesReady() const
    {
        return !m_PendingShaderMask && m_Device && m_GBufferRenderPass && m_GBufferVertexShader &&
               m_SkinnedGBufferVertexShader && m_GBufferFragmentShader;
    }

    void GBufferPass::RefreshGBufferPrograms()
    {
        const GBufferProgramRegistry* registry =
            m_SceneView ? &m_SceneView->GetGBufferProgramRegistry() : nullptr;
        const uint64_t revision = registry ? registry->GetRevision() : 0;
        if (registry != m_ProgramRegistry || revision != m_ProgramRegistryRevision)
        {
            m_Pipelines.Clear();
            m_ProgramShaders.clear();
            m_ProgramRegistry = registry;
            m_ProgramRegistryRevision = revision;
        }
    }

    bool GBufferPass::PrepareProgramShaders(const ViewRenderContext& context, GBufferProgramId id,
                                             const MaterialResourceData* material)
    {
        const auto found = m_ProgramShaders.find(id);
        if (found != m_ProgramShaders.end())
        {
            return found->second.bValid;
        }

        ProgramShaders shaders;
        const GBufferProgramDesc* desc = m_ProgramRegistry ? m_ProgramRegistry->Find(id) : nullptr;
        if (desc)
        {
            shaders.Name = desc->Name;
            shaders.Vertex = desc->VertexShader.empty()
                                 ? m_GBufferVertexShader
                                 : (context.ShaderMgr ? context.ShaderMgr->LoadShader(desc->VertexShader, RHI::ShaderStage::Vertex)
                                                      : nullptr);
            shaders.Fragment = desc->FragmentShader.empty()
                                   ? m_GBufferFragmentShader
                                   : (context.ShaderMgr ? context.ShaderMgr->LoadShader(desc->FragmentShader, RHI::ShaderStage::Pixel)
                                                        : nullptr);
            shaders.SkinnedVertex = desc->SkinnedVertexShader.empty()
                                        ? m_SkinnedGBufferVertexShader
                                        : (context.ShaderMgr
                                               ? context.ShaderMgr->LoadShader(desc->SkinnedVertexShader, RHI::ShaderStage::Vertex)
                                               : nullptr);
            if (context.ShaderMgr && !desc->ExtraVertexShader.empty())
            {
                shaders.ExtraVertex = context.ShaderMgr->LoadShader(desc->ExtraVertexShader, RHI::ShaderStage::Vertex);
            }
            if (context.ShaderMgr && !desc->SkinnedExtraVertexShader.empty())
            {
                shaders.SkinnedExtraVertex = context.ShaderMgr->LoadShader(desc->SkinnedExtraVertexShader, RHI::ShaderStage::Vertex);
            }
            shaders.bValid = shaders.Vertex && shaders.Fragment && shaders.SkinnedVertex &&
                             (desc->ExtraVertexShader.empty() || shaders.ExtraVertex) &&
                             (desc->SkinnedExtraVertexShader.empty() || shaders.SkinnedExtraVertex);
        }

        const bool bValid = shaders.bValid;
        m_ProgramShaders.emplace(id, shaders);
        if (!bValid && m_WarnedPrograms.emplace(id, true).second)
        {
            NORVES_LOG_WARNING("GBufferPass", "プログラム '%s' を読み込めないため標準で描画します (id=%u)",
                               desc ? desc->Name.c_str() : (material ? material->Program.c_str() : ""), id);
        }
        return bValid;
    }

    RHI::PipelinePtr GBufferPass::GetGBufferPipeline(const ViewRenderContext& context,
                                                     const MaterialResourceData* material,
                                                     bool bSkinned, float opacity, bool bLodCrossfade, bool bVertexExtra,
                                                     GBufferProgramId programOverride, bool* outUsingProgramOverride)
    {
        if (outUsingProgramOverride)
        {
            *outUsingProgramOverride = false;
        }
        if (!AreGBufferResourcesReady())
        {
            return nullptr;
        }

        bool bWireframe = false;
#if NORVES_BUILD_DEVELOPMENT
        bWireframe = context.GetActiveDebugMode() == DebugViewMode::Wireframe;
#endif
        GBufferPipelineKey key = MakeGBufferPipelineKey(
            m_SceneView || programOverride != kStandardGBufferProgramId ? material : nullptr,
            bSkinned, bWireframe, opacity, bVertexExtra);
        if (programOverride != kStandardGBufferProgramId)
        {
            key.Program = programOverride;
        }
        if (bLodCrossfade && key.Program == kStandardGBufferProgramId && !key.bAlphaClip)
        {
            key.bLodCrossfade = true;
        }
        if (m_bPipelinesPrepared || m_bProgramOverlayPrepared)
        {
            RHI::PipelinePtr pipeline = m_Pipelines.Find(key);
            if (!pipeline && key.Program != kStandardGBufferProgramId)
            {
                key.Program = kStandardGBufferProgramId;
                pipeline = m_Pipelines.Find(key);
            }
            if (!pipeline && key.bVertexExtra)
            {
                key.bVertexExtra = false;
                pipeline = m_Pipelines.Find(key);
            }
            if (!pipeline && key.bAlphaClip)
            {
                key.bAlphaClip = false;
                pipeline = m_Pipelines.Find(key);
            }
            if (!pipeline && key.bLodCrossfade)
            {
                key.bLodCrossfade = false;
                pipeline = m_Pipelines.Find(key);
            }
            if (outUsingProgramOverride)
            {
                *outUsingProgramOverride = pipeline && key.Program == programOverride;
            }
            return pipeline;
        }

        if (key.Program != kStandardGBufferProgramId && !PrepareProgramShaders(context, key.Program, material))
        {
            key.Program = kStandardGBufferProgramId;
        }
        const auto getOrCreate = [this](const GBufferPipelineKey& pipelineKey)
        {
            const uint32_t previousCount = m_Pipelines.GetCreatedCount();
            RHI::PipelinePtr pipeline = m_Pipelines.GetOrCreate(
                pipelineKey, [this](const GBufferPipelineKey& newKey) { return CreateGBufferPipeline(newKey); });
            if (pipeline && m_Pipelines.GetCreatedCount() != previousCount)
            {
                const auto found = m_ProgramShaders.find(pipelineKey.Program);
                const char* programName = pipelineKey.Program == kStandardGBufferProgramId
                                              ? "standard"
                                              : found->second.Name.c_str();
                const char* polygon = pipelineKey.Polygon == RHI::PolygonMode::Line ? "line" : "fill";
                const char* cull = pipelineKey.Cull == RHI::CullMode::Back
                                       ? "back"
                                       : (pipelineKey.Cull == RHI::CullMode::Front ? "front" : "none");
                NORVES_LOG_INFO("GBufferPass", "GBufferPipelineCreated program=%s skinned=%u polygon=%s cull=%s alphaClip=%u ext=%u total=%u",
                                programName, static_cast<uint32_t>(pipelineKey.bSkinned), polygon, cull,
                                static_cast<uint32_t>(pipelineKey.bAlphaClip), static_cast<uint32_t>(pipelineKey.bVertexExtra),
                                m_Pipelines.GetCreatedCount());
            }
            return pipeline;
        };
        RHI::PipelinePtr pipeline = getOrCreate(key);
        if (!pipeline && key.Program != kStandardGBufferProgramId)
        {
            key.Program = kStandardGBufferProgramId;
            pipeline = getOrCreate(key);
        }
        if (!pipeline && key.bVertexExtra)
        {
            key.bVertexExtra = false;
            pipeline = getOrCreate(key);
        }
        if (!pipeline && key.bAlphaClip)
        {
            key.bAlphaClip = false;
            pipeline = getOrCreate(key);
        }
        if (!pipeline && key.bLodCrossfade)
        {
            key.bLodCrossfade = false;
            pipeline = getOrCreate(key);
        }
        if (outUsingProgramOverride)
        {
            *outUsingProgramOverride = pipeline && key.Program == programOverride;
        }
        return pipeline;
    }

    RHI::PipelinePtr GBufferPass::CreateGBufferPipeline(const GBufferPipelineKey& key)
    {
        if (!AreGBufferResourcesReady())
        {
            return nullptr;
        }

        const ProgramShaders* shaders = nullptr;
        if (key.Program != kStandardGBufferProgramId)
        {
            const auto found = m_ProgramShaders.find(key.Program);
            if (found == m_ProgramShaders.end() || !found->second.bValid)
            {
                return nullptr;
            }
            shaders = &found->second;
        }

        // ========================================
        // GBuffer用パイプライン作成（初回のみ、またはレンダーパス変更時）
        // ========================================
        RHI::GraphicsPipelineDesc pipelineDesc;
        bool bUseVertexExtra = key.bVertexExtra;
        if (shaders)
        {
            // 独自プログラムの切り抜きはプログラム側で行う。
            const auto& extraVertex = key.bSkinned ? shaders->SkinnedExtraVertex : shaders->ExtraVertex;
            bUseVertexExtra = key.bVertexExtra && extraVertex;
            pipelineDesc.vertexShader = bUseVertexExtra ? extraVertex
                                                       : (key.bSkinned ? shaders->SkinnedVertex : shaders->Vertex);
            pipelineDesc.pixelShader = shaders->Fragment;
        }
        else if (key.bVertexExtra)
        {
            pipelineDesc.vertexShader = key.bSkinned ? m_SkinnedGBufferExtraVertexShader : m_GBufferExtraVertexShader;
            pipelineDesc.pixelShader = key.bAlphaClip ? m_GBufferAlphaClipExtraFragmentShader
                                       : key.bLodCrossfade ? m_GBufferCrossfadeExtraFragmentShader
                                                           : m_GBufferExtraFragmentShader;
        }
        else
        {
            pipelineDesc.vertexShader = key.bSkinned ? m_SkinnedGBufferVertexShader : m_GBufferVertexShader;
            pipelineDesc.pixelShader = key.bAlphaClip ? m_GBufferAlphaClipFragmentShader
                                       : key.bLodCrossfade ? m_GBufferCrossfadeFragmentShader
                                                           : m_GBufferFragmentShader;
        }
        if (!pipelineDesc.vertexShader || !pipelineDesc.pixelShader)
        {
            return nullptr;
        }
        pipelineDesc.primitiveTopology = RHI::PrimitiveTopology::TriangleList;

        // 頂点入力レイアウト（Position + Normal = Mesh3DVertexと同じ）
        RHI::VertexBindingDesc vertexBinding;
        vertexBinding.binding = 0;
        vertexBinding.stride = key.bSkinned ? sizeof(SkinnedMeshVertex) : sizeof(Mesh3DVertex);
        vertexBinding.inputRate = RHI::VertexInputRate::Vertex;
        pipelineDesc.vertexBindings.push_back(vertexBinding);

        // 位置: location=0, vec3
        RHI::VertexAttributeDesc posAttr;
        posAttr.location = 0;
        posAttr.binding = 0;
        posAttr.format = RHI::Format::R32G32B32_FLOAT;
        posAttr.offset = 0;
        pipelineDesc.vertexAttributes.push_back(posAttr);

        // 法線: location=1, vec3
        RHI::VertexAttributeDesc normalAttr;
        normalAttr.location = 1;
        normalAttr.binding = 0;
        normalAttr.format = RHI::Format::R32G32B32_FLOAT;
        normalAttr.offset = sizeof(float) * 3;
        pipelineDesc.vertexAttributes.push_back(normalAttr);

        // テクスチャ座標: location=2, vec2
        RHI::VertexAttributeDesc texCoordAttr;
        texCoordAttr.location = 2;
        texCoordAttr.binding = 0;
        texCoordAttr.format = RHI::Format::R32G32_FLOAT;
        texCoordAttr.offset = sizeof(float) * 6;
        pipelineDesc.vertexAttributes.push_back(texCoordAttr);

        if (bUseVertexExtra && !AppendMeshVertexExtraInput(pipelineDesc))
        {
            return nullptr;
        }

        // ラスタライザ
        pipelineDesc.rasterState.polygonMode = key.Polygon;
        pipelineDesc.rasterState.cullMode = key.Cull;
        pipelineDesc.rasterState.frontFace = RHI::FrontFace::Clockwise;
        pipelineDesc.rasterState.lineWidth = 1.0f;

        // デプステスト有効
        pipelineDesc.depthStencilState.depthTestEnable = true;
        pipelineDesc.depthStencilState.depthWriteEnable = true;
        pipelineDesc.depthStencilState.depthCompareOp = DepthConvention::DepthCompareOp();

        // MRT用ブレンドステート（5カラーアタッチメント分）
        for (int i = 0; i < 5; ++i)
        {
            RHI::BlendAttachmentDesc blendAttachment;
            blendAttachment.blendEnable = false;
            blendAttachment.colorWriteMask = RHI::ColorWriteMask::All;
            pipelineDesc.blendState.attachments.push_back(blendAttachment);
        }

        pipelineDesc.renderPass = m_GBufferRenderPass;

        // ディスクリプタセットレイアウト（set=0: MVP・風の UBO、PBR テクスチャ、インスタンス等）
        RHI::DescriptorSetDesc dsDesc;
        RHI::DescriptorBinding uboBinding;
        uboBinding.binding = 0;
        uboBinding.type = RHI::ResourceBindType::ConstantBuffer;
        uboBinding.stages = RHI::ShaderStage::Vertex | RHI::ShaderStage::Pixel;
        dsDesc.bindings.push_back(uboBinding);

        // binding 1-6: albedo, normal, metallic, roughness, ao, height
        for (uint32_t i = 1; i <= 6; ++i)
        {
            RHI::DescriptorBinding texBinding;
            texBinding.binding = i;
            texBinding.type = RHI::ResourceBindType::CombinedImageSampler;
            texBinding.stages = RHI::ShaderStage::Pixel;
            dsDesc.bindings.push_back(texBinding);
        }

        RHI::DescriptorBinding instanceBinding;
        instanceBinding.binding = 7;
        instanceBinding.type = RHI::ResourceBindType::StructuredBuffer;
        instanceBinding.stages = RHI::ShaderStage::Vertex;
        dsDesc.bindings.push_back(instanceBinding);

        // binding 8-10: スキニングの現在のパレット・頂点・直前のフレームのパレット（DynamicUniformAllocator の配置と同じ）
        for (uint32_t bindingIndex = 8; bindingIndex <= 10; ++bindingIndex)
        {
            RHI::DescriptorBinding storageBinding;
            storageBinding.binding = bindingIndex;
            storageBinding.type = RHI::ResourceBindType::StructuredBuffer;
            storageBinding.stages = RHI::ShaderStage::Vertex;
            dsDesc.bindings.push_back(storageBinding);
        }
        if (UsesVirtualTextureFeedbackBinding(m_Device))
        {
            AddVirtualTextureFeedbackBinding(dsDesc, VirtualTextureFeedbackBindingIndex);
        }
        RHI::DescriptorBinding windBinding;
        windBinding.binding = VertexAnimationWindBindingIndex;
        windBinding.type = RHI::ResourceBindType::ConstantBuffer;
        windBinding.stages = RHI::ShaderStage::Vertex;
        dsDesc.bindings.push_back(windBinding);
        // アロケータと同じ set 0 の環境定数の配置を使う。
        RHI::DescriptorBinding environmentBinding;
        environmentBinding.binding = EnvironmentBindingIndex;
        environmentBinding.type = RHI::ResourceBindType::ConstantBuffer;
        environmentBinding.stages = RHI::ShaderStage::Pixel;
        dsDesc.bindings.push_back(environmentBinding);
        RHI::DescriptorBinding emissiveBinding;
        emissiveBinding.binding = EmissiveTextureBindingIndex;
        emissiveBinding.type = RHI::ResourceBindType::CombinedImageSampler;
        emissiveBinding.stages = RHI::ShaderStage::Pixel;
        dsDesc.bindings.push_back(emissiveBinding);
        AddPuddleSurfaceBindings(dsDesc);
        pipelineDesc.descriptorSetLayouts.push_back(dsDesc);

        RHI::PipelinePtr pipeline = m_Device->CreateGraphicsPipeline(pipelineDesc);
        if (!pipeline)
        {
            NORVES_LOG_ERROR("GBufferPass", "GBuffer のパイプラインを作れませんでした");
        }
        return pipeline;
    }

    bool GBufferPass::TryPrepareSkinnedCommand(
        ViewRenderContext& context,
        const DrawCommand& source,
        DrawCommand& outCommand)
    {
        if (source.Draw.PayloadKind != DrawPayloadKind::Skinned ||
            source.Draw.bInstanced || source.Draw.InstanceCount != 1 ||
            !context.SkinnedMeshes || !context.SnapshotSkinnedMeshFrameLeases ||
            source.Skinned.FrameLeaseIndex >= context.SnapshotSkinnedMeshFrameLeases->size())
        {
            return false;
        }

        const auto& frameLease =
            (*context.SnapshotSkinnedMeshFrameLeases)[source.Skinned.FrameLeaseIndex];
        // velocity 用に直前のフレームの変換とパレットも載せる（無ければ現在と同じにして、物体の動きを0にする）。
        const bool bHasPrevious = source.Skinned.bHasPrevious &&
                                  source.Skinned.PreviousBonePalette.size() == source.Skinned.BonePalette.size();
        if (!frameLease || (frameLease->ComponentId != 0 && frameLease->ComponentId != source.Draw.SourceMeshComponentId))
        {
            return false;
        }
        SkinnedMeshPreparedDraw prepared;
        if (!context.SkinnedMeshes->PrepareDraw(frameLease,
                                                source.Skinned.BonePalette,
                                                source.Draw.WorldMatrix,
                                                prepared,
                                                bHasPrevious ? &source.Skinned.PreviousBonePalette
                                                             : &source.Skinned.BonePalette,
                                                bHasPrevious ? &source.Skinned.PreviousWorldMatrix
                                                             : &source.Draw.WorldMatrix) ||
            !prepared.PreviousPaletteBuffer)
        {
            return false;
        }

        outCommand = source;
        outCommand.Draw.InstanceCount = 1;
        outCommand.Draw.bInstanced = false;
        outCommand.Skinned.PassKind = SkinnedMeshPassKind::GBuffer;
        outCommand.Skinned.FrameLease = frameLease;
        outCommand.Skinned.Prepared = prepared;
        const MaterialResourceData* material =
            context.Resources.Materials && source.Draw.MaterialHandle.IsValid()
                ? context.Resources.Materials->GetData(source.Draw.MaterialHandle)
                : nullptr;
        bool bUsingFurProgram = false;
        outCommand.Pipeline = GetGBufferPipeline(context, material, true, source.Skinned.Opacity, false,
                                                 prepared.ExtraVertexBuffer != nullptr,
                                                 ResolveGBufferProgramOverride(source), &bUsingFurProgram);
        // 殻数は GBuffer の写しだけに設定する。標準へ落ちたときは体の面の UBO と束縛へ戻す。
        outCommand.Skinned.ShellCount = 1u;
        outCommand.Skinned.LastShellFraction = 1.0f;
        if (IsFurShellDraw(source) && !bUsingFurProgram)
        {
            outCommand.Skinned.Fur.reset();
        }
        return true;
    }

} // namespace NorvesLib::Core::Rendering
