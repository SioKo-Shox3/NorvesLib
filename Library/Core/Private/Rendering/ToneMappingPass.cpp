#include "Rendering/ToneMappingPass.h"
#include "Rendering/AccessibilityRenderSettings.h"
#include "Rendering/FrameResourceOwner.h"
#include "Rendering/HdrTestPattern.h"
#include "Rendering/ViewRenderContext.h"
#include "Rendering/RenderTypes.h"
#include "Rendering/ToneMappingPassGpuTypes.h"
#include "Rendering/BloomPass.h"
#include "Rendering/RenderGraph/RenderGraphBuilder.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Rendering/RenderGraph/RenderGraphResources.h"
#include "Rendering/SharedResourceRegistry.h"
#include "Rendering/ShaderManager.h"
#include "ShaderReloadSet.h"
#include "RHI/IDevice.h"
#include "RHI/ICommandList.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/IGPUResourceAllocator.h"
#include "RHI/TransientResourcePool.h"
#include "Logging/LogMacros.h"
#include "Math/HalfFloat.h"
#include "FileStream/FileStream.h"
#include "Engine/NorvesEngine.h"
#include "Platform/RuntimePaths.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <exception>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        // tonemapping.frag の operatorType と一致させる
        constexpr uint32_t Aces20LutOperatorType = 4u;
        constexpr uint32_t AcesFilmicOperatorType = 1u;
        constexpr uint32_t NeutralLinearOperatorType = 5u;
        constexpr uint32_t Aces20HdrLutOperatorType = static_cast<uint32_t>(ToneMappingOperator::Aces20HdrLut);

        bool IsAces20Lut(uint32_t operatorType)
        {
            return operatorType == Aces20LutOperatorType || operatorType == Aces20HdrLutOperatorType;
        }

        float ResolveHdrNits(float value, float fallback)
        {
            return std::isfinite(value) && value > 0.0f ? std::clamp(value, 1.0f, 10000.0f) : fallback;
        }

        void SetHdrTestPatternParams(GPUToneMappingParams& params, const HdrTestPattern& pattern)
        {
            params.patternRectCount = std::min(pattern.RectCount, HdrTestPattern::MaxRects);
            for (uint32_t i = 0; i < params.patternRectCount; ++i)
            {
                const HdrTestRect& rect = pattern.Rects[i];
                if (!std::isfinite(rect.Left) || !std::isfinite(rect.Top) ||
                    !std::isfinite(rect.Right) || !std::isfinite(rect.Bottom))
                {
                    // 不正な座標でほかの矩形を覆わないよう、初期値の空矩形のままにする。
                    continue;
                }
                float* bounds = params.patternRects[i];
                bounds[0] = std::clamp(std::min(rect.Left, rect.Right), 0.0f, 1.0f);
                bounds[1] = std::clamp(std::min(rect.Top, rect.Bottom), 0.0f, 1.0f);
                bounds[2] = std::clamp(std::max(rect.Left, rect.Right), 0.0f, 1.0f);
                bounds[3] = std::clamp(std::max(rect.Top, rect.Bottom), 0.0f, 1.0f);
                params.patternNits[i] = std::isfinite(rect.Nits)
                    ? std::clamp(rect.Nits, 0.0f, HdrTestPattern::MaxNits) : 0.0f;
            }
        }

        // ディザにはグレインと別の開始値を使い、同じフレームでも模様を分ける。
        constexpr uint32_t DitherBaseSeed = 0xD1B54A35u;
        // プロファイルのグレインは View の設定に依存しない開始値を使う。
        constexpr uint32_t ProfileFilmGrainBaseSeed = 0xA511E9B3u;

        // Scripts/BakeAcesOutputLut.py が書く見出し（32 byte、little-endian）
        constexpr char Aces20LutMagic[8] = {'N', 'L', 'U', 'T', '3', 'D', '0', '1'};
        // Scripts/BakeLookLut.py が書く見た目のLUTの見出し（並びは ACES のLUTと同じで、shaper の値は使わない）。
        // RGB は格子点の座標からの差分（sRGBの符号化値）で、恒等のLUTは全て0になる
        constexpr char LookLutMagic[8] = {'N', 'L', 'U', 'T', 'L', 'K', '0', '2'};
        constexpr uint32_t Lut3dHeaderSize = 32u;
        constexpr uint32_t Lut3dFormatRgba16F = 1u;
        constexpr uint32_t Lut3dBytesPerTexel = 8u;
        // shaper はシェーダに固定してあるので、見出しの値が一致するLUTだけを受け入れる
        constexpr float Aces20LutShaperOffset = 0.00390625f; // 2^-8
        constexpr float Aces20LutShaperMax = 256.0f;
        constexpr float Aces20HdrLutShaperMax = 1024.0f;

        struct Lut3dHeader
        {
            char Magic[8];
            uint32_t Size;
            uint32_t Channels;
            uint32_t Format;
            uint32_t Reserved;
            float ShaperOffset;
            float ShaperMax;
        };
        static_assert(sizeof(Lut3dHeader) == Lut3dHeaderSize);

        Container::String ResolveAssetPath(const char* relativePath)
        {
            return GEngine.GetRuntimePaths().ResolveAssetPath(Container::String(relativePath));
        }

        RHI::TexturePtr ResolveSharedTexturePtr(ViewRenderContext& context, const char* name)
        {
            if (!context.SharedResources)
            {
                return nullptr;
            }

            RHI::TexturePtr texturePtr = context.SharedResources->GetTexturePtr(name);
            if (texturePtr)
            {
                return texturePtr;
            }

            RHI::ITexture* rawTexture = context.SharedResources->GetTexture(name);
            if (!rawTexture)
            {
                return nullptr;
            }

            return RHI::TexturePtr(rawTexture, [](RHI::ITexture*) {});
        }

        // 3D LUT ファイルを読み、magic・格子の大きさ・成分数・形式・ファイルの長さを確かめる。
        bool ReadLut3dFile(const Container::String& path,
                           const char (&expectedMagic)[8],
                           Lut3dHeader& outHeader,
                           Container::VariableArray<uint8_t>& outTexels)
        {
            auto file = FileStream::FileStream::CreateUnique(
                path, FileStream::FileMode::Read, FileStream::FileAccess::Read, FileStream::FileShare::ReadWrite);
            const int64_t fileSize = file && file->IsOpen() ? file->GetSize() : -1;
            if (fileSize < 0)
            {
                NORVES_LOG_ERROR("ToneMappingPass", "色のLUTを開けません: %s", path.c_str());
                return false;
            }

            outHeader = {};
            if (fileSize < Lut3dHeaderSize ||
                file->Read(&outHeader, sizeof(outHeader)) != sizeof(outHeader))
            {
                NORVES_LOG_ERROR("ToneMappingPass", "色のLUTの見出しが途中で切れています: %s", path.c_str());
                return false;
            }

            const uint64_t lutSize = outHeader.Size;
            const uint64_t payloadSize = lutSize * lutSize * lutSize * Lut3dBytesPerTexel;
            if (std::memcmp(outHeader.Magic, expectedMagic, sizeof(expectedMagic)) != 0 ||
                outHeader.Size < 2u || outHeader.Size > 256u ||
                outHeader.Channels != 4u ||
                outHeader.Format != Lut3dFormatRgba16F ||
                static_cast<uint64_t>(fileSize) != Lut3dHeaderSize + payloadSize)
            {
                NORVES_LOG_ERROR("ToneMappingPass", "色のLUTの見出しが想定の並びと一致しません: %s",
                                 path.c_str());
                return false;
            }

            outTexels.resize(static_cast<size_t>(payloadSize));
            if (file->Read(outTexels.data(), payloadSize) != payloadSize)
            {
                NORVES_LOG_ERROR("ToneMappingPass", "色のLUTのテクセルを読めません: %s", path.c_str());
                return false;
            }
            return true;
        }

        // RGBA16F の3D textureを作って texel を転送する。作成・転送の例外はここで受け止める。
        RHI::TexturePtr CreateLut3dTexture(RHI::IDevice* device,
                                           uint32_t size,
                                           const Container::VariableArray<uint8_t>& texels,
                                           const char* debugName)
        {
            // x=R, y=G, z=B の順（R が最も速く変わる）はそのまま3D textureの行・スライスの並びになる
            RHI::TextureDesc lutDesc;
            lutDesc.Width = size;
            lutDesc.Height = size;
            lutDesc.Depth = size;
            lutDesc.Dimension = RHI::TextureDimension::Texture3D;
            lutDesc.TextureFormat = RHI::Format::R16G16B16A16_FLOAT;
            lutDesc.Usage = RHI::ResourceUsage::ShaderRead | RHI::ResourceUsage::TransferDst;
            lutDesc.DebugName = debugName;
            const uint32_t rowPitch = size * Lut3dBytesPerTexel;
            const uint32_t slicePitch = rowPitch * size;
            RHI::TexturePtr lutTexture;
            try
            {
                lutTexture = device->CreateTexture(lutDesc);
                if (!lutTexture)
                {
                    NORVES_LOG_ERROR("ToneMappingPass", "色のLUTのテクスチャを作成できません");
                    return nullptr;
                }
                lutTexture->Update(texels.data(), rowPitch, slicePitch);
            }
            catch (const std::exception& exception)
            {
                NORVES_LOG_ERROR("ToneMappingPass", "色のLUTの作成または転送に失敗しました: %s", exception.what());
                return nullptr;
            }
            return lutTexture;
        }

        const char* GetLegacyLookLutPath(const CameraProxy* camera)
        {
            if (camera && std::isfinite(camera->LookLut.Intensity) && camera->LookLut.Intensity > 0.0f)
            {
                return camera->LookLut.AssetPath;
            }
            return nullptr;
        }

        void SetProfileGradeParams(GPUToneMappingParams& params, const PostProcessGrade& grade)
        {
            params.gradeExposureScale = std::exp2(grade.ExposureBias);
            params.gradeContrast = grade.Contrast;
            params.gradeContrastPivot = grade.ContrastPivot;
            params.gradeSaturation = grade.Saturation;

            const float temperature = grade.WhiteBalance.Temperature;
            const float tint = grade.WhiteBalance.Tint;
            const float gain[3] = {1.0f + 0.2f * temperature, 1.0f - 0.2f * tint, 1.0f - 0.2f * temperature};
            // 中立では倍率を厳密に 1 に保ち、それ以外では Rec.709 の輝度で正規化する。
            const float luminance = temperature == 0.0f && tint == 0.0f
                                        ? 1.0f
                                        : 0.2126f * gain[0] + 0.7152f * gain[1] + 0.0722f * gain[2];
            for (uint32_t i = 0; i < 3; ++i)
            {
                params.gradeWhiteBalanceGain[i] = gain[i] / luminance;
                params.gradeShadowTint[i] = grade.ShadowTint[i];
                params.gradeHighlightTint[i] = grade.HighlightTint[i];
            }
            params.gradeShadowLiftFloor = grade.ShadowLift.Amount * grade.ContrastPivot * std::exp2(-grade.ShadowLift.RangeEV);
            params.gradeHighlightRolloffStart = grade.HighlightRolloff.Start;
            params.gradeHighlightRolloffStrength = grade.HighlightRolloff.Strength;
            params.gradeProtectedHueKeep = grade.ProtectedHue.bEnabled ? grade.ProtectedHue.Keep : 0.0f;
            params.gradeProtectedHueCenterDeg = grade.ProtectedHue.CenterDeg;
            params.gradeProtectedHueHalfWidthDeg = grade.ProtectedHue.WidthDeg * 0.5f;
        }

        // binding 0: SceneColor（combined image sampler）
        // binding 1: ToneMappingParams UBO
        // binding 2: 表示変換の3D LUT（combined image sampler）
        // binding 3・4: 見た目の3D LUT A・B とサンプラー
        RHI::DescriptorSetDesc CreateToneMappingDescriptorSetDesc()
        {
            RHI::DescriptorSetDesc dsDesc;

            RHI::DescriptorBinding sceneColorBinding;
            sceneColorBinding.binding = 0;
            sceneColorBinding.type = RHI::ResourceBindType::CombinedImageSampler;
            sceneColorBinding.stages = RHI::ShaderStage::Pixel;
            dsDesc.bindings.push_back(sceneColorBinding);

            RHI::DescriptorBinding paramsBinding;
            paramsBinding.binding = 1;
            paramsBinding.type = RHI::ResourceBindType::ConstantBuffer;
            paramsBinding.stages = RHI::ShaderStage::Pixel;
            dsDesc.bindings.push_back(paramsBinding);

            RHI::DescriptorBinding colorLutBinding;
            colorLutBinding.binding = 2;
            colorLutBinding.type = RHI::ResourceBindType::CombinedImageSampler;
            colorLutBinding.stages = RHI::ShaderStage::Pixel;
            dsDesc.bindings.push_back(colorLutBinding);

            RHI::DescriptorBinding lookLutBinding;
            lookLutBinding.binding = 3;
            lookLutBinding.type = RHI::ResourceBindType::CombinedImageSampler;
            lookLutBinding.stages = RHI::ShaderStage::Pixel;
            dsDesc.bindings.push_back(lookLutBinding);

            RHI::DescriptorBinding lookLutBindingB;
            lookLutBindingB.binding = 4;
            lookLutBindingB.type = RHI::ResourceBindType::CombinedImageSampler;
            lookLutBindingB.stages = RHI::ShaderStage::Pixel;
            dsDesc.bindings.push_back(lookLutBindingB);
            return dsDesc;
        }
    } // namespace

    const HdrTestPattern* FindActiveHdrTestPattern(const ViewRenderContext& context)
    {
        if (!context.PresentationSurface.bHdr)
        {
            return nullptr;
        }
        const HdrTestPattern* pattern = context.FindExtension(kHdrTestPatternKey);
        return pattern && pattern->RectCount > 0u ? pattern : nullptr;
    }

    static constexpr uint32_t TONEMAPPING_PARAMS_SIZE = sizeof(GPUToneMappingParams);

    // フィルムグレインのフレームごとのseed。seedとフレーム番号をsplitmix64で混ぜ、同じフレームなら同じ模様にする。
    static uint32_t MakeFilmGrainFrameSeed(uint32_t seed, uint64_t frameNumber)
    {
        uint64_t state = (static_cast<uint64_t>(seed) << 32u) ^ frameNumber;
        state += 0x9E3779B97F4A7C15ull;
        state = (state ^ (state >> 30u)) * 0xBF58476D1CE4E5B9ull;
        state = (state ^ (state >> 27u)) * 0x94D049BB133111EBull;
        return static_cast<uint32_t>(state ^ (state >> 31u));
    }

    ToneMappingPass::ToneMappingPass(const ToneMappingSettings& settings)
        : m_Settings(settings)
    {
    }

    ToneMappingPass::~ToneMappingPass()
    {
        Shutdown();
    }

    bool ToneMappingPass::Initialize(ViewRenderContext &context)
    {
        if (m_bInitialized)
        {
            return true;
        }

        if (!context.Device)
        {
            NORVES_LOG_ERROR("ToneMappingPass", "デバイスがありません");
            return false;
        }

        m_Device = context.Device;

        // ========================================
        // フルスクリーン頂点シェーダー作成（LightingPassとキャッシュ共有）
        // ========================================
        if (!context.ShaderMgr)
        {
            NORVES_LOG_ERROR("ToneMappingPass", "ShaderManager がありません");
            return false;
        }

        m_ToneMappingVertexShader = context.ShaderMgr->LoadShader("fullscreen.vert", RHI::ShaderStage::Vertex);
        if (!m_ToneMappingVertexShader)
        {
            NORVES_LOG_ERROR("ToneMappingPass", "Failed to create fullscreen vertex shader");
            return false;
        }

        // ========================================
        // トーンマッピングフラグメントシェーダー作成
        // ========================================
        m_ToneMappingFragmentShader = context.ShaderMgr->LoadShader("tonemapping.frag", RHI::ShaderStage::Pixel);
        if (!m_ToneMappingFragmentShader)
        {
            NORVES_LOG_ERROR("ToneMappingPass", "Failed to create tone mapping fragment shader");
            return false;
        }

        // ========================================
        // SceneColorサンプラー作成（リニアフィルタ）
        // ========================================
        RHI::SamplerDesc samplerDesc;
        samplerDesc.filterMin = RHI::FilterMode::Linear;
        samplerDesc.filterMag = RHI::FilterMode::Linear;
        samplerDesc.filterMip = RHI::FilterMode::Linear;
        samplerDesc.addressU = RHI::TextureAddressMode::Clamp;
        samplerDesc.addressV = RHI::TextureAddressMode::Clamp;
        samplerDesc.addressW = RHI::TextureAddressMode::Clamp;

        m_SceneColorSampler = m_Device->CreateSampler(samplerDesc);
        if (!m_SceneColorSampler)
        {
            NORVES_LOG_ERROR("ToneMappingPass", "Failed to create scene color sampler");
            return false;
        }

        // 3D LUT は格子点の中心を引くので、三線形補間・端で飽和させる
        RHI::SamplerDesc colorLutSamplerDesc = samplerDesc;
        colorLutSamplerDesc.filterMip = RHI::FilterMode::Point;
        m_ColorLutSampler = m_Device->CreateSampler(colorLutSamplerDesc);
        if (!m_ColorLutSampler)
        {
            NORVES_LOG_ERROR("ToneMappingPass", "Failed to create color LUT sampler");
            return false;
        }

        // ========================================
        // 記述子セットのレイアウト（同じ形のパスと共有する 1 つをデバイスから引く。セットと定数は Execute ごとに借りる）
        // ========================================
        m_ToneMappingDescriptorSetLayout =
            m_Device->GetOrCreateDescriptorSetLayout(CreateToneMappingDescriptorSetDesc());
        if (!m_ToneMappingDescriptorSetLayout)
        {
            NORVES_LOG_ERROR("ToneMappingPass", "記述子セットのレイアウトを作れませんでした");
            return false;
        }

        m_bInitialized = true;
        NORVES_LOG_INFO("ToneMappingPass", "ToneMappingPass initialized (Operator=%d)",
                        static_cast<int>(m_Settings.Operator));
        return true;
    }

    void ToneMappingPass::Shutdown()
    {
        if (!m_bInitialized)
        {
            return;
        }

        m_OutputTexture.reset();
        m_ToneMappingRenderPass.reset();
        m_ToneMappingFramebuffer.reset();
        m_ToneMappingPipeline.reset();
        m_ToneMappingVertexShader.reset();
        m_ToneMappingFragmentShader.reset();
        m_UnownedDescriptorSets.clear();
        m_UnownedBuffers.clear();
        m_ToneMappingDescriptorSetLayout.reset();
        m_SceneColorSampler.reset();
        m_ColorLutTexture.reset();
        m_HdrColorLutTexture.reset();
        m_ColorLutFallbackTexture.reset();
        m_ColorLutSampler.reset();
        m_bColorLutLoadFailed = false;
        m_bHdrColorLutLoadFailed = false;
        m_LookLutA = {};
        m_LookLutB = {};
        m_PreparedLookLut.reset();
        m_PreparedLookLutB.reset();
        m_bLutsPreparedForRecord = false;
        m_DisplayRampTexture.reset();
        m_DisplayRampWidth = 0;
        m_DisplayRampHeight = 0;
        m_Device = nullptr;
        m_OutputHandle = {};
        m_bRenderPassUsesRenderGraphInitialState = false;
        m_FramebufferOutputTexture = nullptr;
        m_RenderPassSignature = {};

        m_bShaderReloadPending = false;
        m_bInitialized = false;
        NORVES_LOG_INFO("ToneMappingPass", "ToneMappingPass shutdown");
    }

    void ToneMappingPass::OnShadersReloaded(const ShaderReloadSet &shaders)
    {
        if (!m_bInitialized)
        {
            return;
        }

        if (shaders.Contains("fullscreen.vert"))
        {
            m_ToneMappingVertexShader.reset();
            m_ToneMappingPipeline.reset();
            m_bShaderReloadPending = true;
        }
        if (shaders.Contains("tonemapping.frag"))
        {
            m_ToneMappingFragmentShader.reset();
            m_ToneMappingPipeline.reset();
            m_bShaderReloadPending = true;
        }
    }

    void ToneMappingPass::ReloadPendingShaders(const ViewRenderContext &context)
    {
        if (!m_bShaderReloadPending || !context.ShaderMgr)
        {
            return;
        }

        // 取得に失敗しても、次の差し替え通知までは毎フレーム読み直さない。
        m_bShaderReloadPending = false;
        if (!m_ToneMappingVertexShader)
        {
            m_ToneMappingVertexShader = context.ShaderMgr->LoadShader("fullscreen.vert", RHI::ShaderStage::Vertex);
        }
        if (!m_ToneMappingFragmentShader)
        {
            m_ToneMappingFragmentShader = context.ShaderMgr->LoadShader("tonemapping.frag", RHI::ShaderStage::Pixel);
        }
    }

    void ToneMappingPass::Setup(ViewRenderContext &context)
    {
        ReloadPendingShaders(context);
        uint32_t width = context.GetActiveRenderWidth();
        uint32_t height = context.GetActiveRenderHeight();

        if (width == 0 || height == 0 || !m_Device)
        {
            return;
        }

        const bool bNeedsOutputTexture =
            !m_OutputTexture ||
            width != m_CurrentWidth ||
            height != m_CurrentHeight ||
            m_bRenderPassUsesRenderGraphInitialState;

        if (bNeedsOutputTexture)
        {
            // display-linear Rec.709出力テクスチャ作成
            RHI::TextureDesc outputDesc =
                RHI::TextureDesc::RenderTarget(width,
                                               height,
                                               RHI::Format::R16G16B16A16_FLOAT,
                                               "ToneMappedColor");
            outputDesc.Usage = outputDesc.Usage | RHI::ResourceUsage::TransferSrc;
            m_OutputTexture = m_Device->CreateTexture(outputDesc);

            if (!m_OutputTexture)
            {
                NORVES_LOG_ERROR("ToneMappingPass", "Failed to create output texture");
                return;
            }
        }

        const bool bNeedsPrepare =
            bNeedsOutputTexture ||
            !m_ToneMappingRenderPass ||
            !m_ToneMappingFramebuffer ||
            !m_ToneMappingPipeline ||
            m_FramebufferOutputTexture != m_OutputTexture.get() ||
            m_bRenderPassUsesRenderGraphInitialState;

        if (bNeedsPrepare)
        {
            if (PrepareResources(width, height, m_OutputTexture, false))
            {
                NORVES_LOG_INFO("ToneMappingPass", "ToneMapping resources resized (%ux%u)", width, height);
            }
        }
    }

    bool ToneMappingPass::PrepareResources(uint32_t width,
                                           uint32_t height,
                                           const RHI::TexturePtr& outputTexture,
                                           bool bUseRenderGraphInitialState)
    {
        if (!m_Device ||
            !outputTexture ||
            !m_ToneMappingVertexShader ||
            !m_ToneMappingFragmentShader)
        {
            return false;
        }

        const RenderPassSignature signature = CreateToneMappingRenderPassSignature(width,
                                                                                   height,
                                                                                   outputTexture,
                                                                                   bUseRenderGraphInitialState);
        const bool bResourcesChanged =
            !RenderPassSignatureEquals(m_RenderPassSignature, signature) ||
            !m_ToneMappingRenderPass ||
            !m_ToneMappingFramebuffer ||
            !m_ToneMappingPipeline;

        m_OutputTexture = outputTexture;
        if (!bResourcesChanged)
        {
            return true;
        }

        m_ToneMappingRenderPass.reset();
        m_ToneMappingFramebuffer.reset();
        m_ToneMappingPipeline.reset();
        m_RenderPassSignature = {};

        // ========================================
        // レンダーパス作成（1カラー、デプスなし）
        // ========================================
        RHI::RenderPassDesc rpDesc;

        RHI::AttachmentDesc colorAttach;
        colorAttach.format = signature.Output.Format;
        colorAttach.isDepthStencil = false;
        colorAttach.clear = false;
        colorAttach.loadOp = signature.Output.LoadOp;
        colorAttach.storeOp = signature.Output.StoreOp;
        colorAttach.initialState = signature.Output.InitialState;
        colorAttach.finalState = signature.Output.FinalState;
        rpDesc.colorAttachments.push_back(colorAttach);

        rpDesc.hasDepthStencil = false;

        m_ToneMappingRenderPass = m_Device->CreateRenderPass(rpDesc);
        if (!m_ToneMappingRenderPass)
        {
            NORVES_LOG_ERROR("ToneMappingPass", "Failed to create tone mapping render pass");
            return false;
        }

        // ========================================
        // フレームバッファ作成
        // ========================================
        RHI::FramebufferDesc fbDesc;
        fbDesc.renderPass = m_ToneMappingRenderPass;
        fbDesc.colorTargets.push_back(outputTexture);
        fbDesc.width = width;
        fbDesc.height = height;

        m_ToneMappingFramebuffer = m_Device->CreateFramebuffer(fbDesc);
        if (!m_ToneMappingFramebuffer)
        {
            NORVES_LOG_ERROR("ToneMappingPass", "Failed to create tone mapping framebuffer");
            return false;
        }

        // ディスクリプタセットの形（セットは Execute のたびに借りる）
        const RHI::DescriptorSetDesc dsDesc = CreateToneMappingDescriptorSetDesc();

        // ========================================
        // パイプライン作成（フルスクリーン描画）
        // ========================================
        RHI::GraphicsPipelineDesc pipelineDesc;
        pipelineDesc.vertexShader = m_ToneMappingVertexShader;
        pipelineDesc.pixelShader = m_ToneMappingFragmentShader;
        pipelineDesc.primitiveTopology = RHI::PrimitiveTopology::TriangleList;

        // 頂点入力なし

        // ラスタライザ
        pipelineDesc.rasterState.polygonMode = RHI::PolygonMode::Fill;
        pipelineDesc.rasterState.cullMode = RHI::CullMode::None;
        pipelineDesc.rasterState.frontFace = RHI::FrontFace::CounterClockwise;
        pipelineDesc.rasterState.lineWidth = 1.0f;

        // デプステスト無効
        pipelineDesc.depthStencilState.depthTestEnable = false;
        pipelineDesc.depthStencilState.depthWriteEnable = false;

        // ブレンド無効
        RHI::BlendAttachmentDesc blendAttachment;
        blendAttachment.blendEnable = false;
        blendAttachment.colorWriteMask = RHI::ColorWriteMask::All;
        pipelineDesc.blendState.attachments.push_back(blendAttachment);

        pipelineDesc.renderPass = m_ToneMappingRenderPass;
        pipelineDesc.descriptorSetLayouts.push_back(dsDesc);

        m_ToneMappingPipeline = m_Device->CreateGraphicsPipeline(pipelineDesc);
        if (!m_ToneMappingPipeline)
        {
            NORVES_LOG_ERROR("ToneMappingPass", "Failed to create tone mapping pipeline");
            return false;
        }

        m_CurrentWidth = width;
        m_CurrentHeight = height;
        m_FramebufferOutputTexture = outputTexture.get();
        m_bRenderPassUsesRenderGraphInitialState =
            signature.Output.InitialState == RHI::ResourceState::RenderTarget;
        m_RenderPassSignature = signature;
        return true;
    }

    bool ToneMappingPass::AttachmentSignatureEquals(const AttachmentSignature& lhs,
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

    bool ToneMappingPass::RenderPassSignatureEquals(const RenderPassSignature& lhs,
                                                    const RenderPassSignature& rhs) const
    {
        return lhs.bValid == rhs.bValid &&
               AttachmentSignatureEquals(lhs.Output, rhs.Output);
    }

    ToneMappingPass::RenderPassSignature ToneMappingPass::CreateToneMappingRenderPassSignature(
        uint32_t width,
        uint32_t height,
        const RHI::TexturePtr& outputTexture,
        bool bUseRenderGraphInitialState) const
    {
        RenderPassSignature signature;
        signature.bValid = true;
        signature.Output = {RGAttachmentKind::Color,
                            outputTexture ? outputTexture->GetFormat() : RHI::Format::R16G16B16A16_FLOAT,
                            RHI::AttachmentLoadOp::DontCare,
                            RHI::AttachmentStoreOp::Store,
                            bUseRenderGraphInitialState ? RHI::ResourceState::RenderTarget : RHI::ResourceState::Undefined,
                            RHI::ResourceState::ShaderResource,
                            outputTexture.get(),
                            width,
                            height,
                            false};
        return signature;
    }

    void ToneMappingPass::Execute(ViewRenderContext& context)
    {
        if (!context.CommandList ||
            (m_bInitialized && (!m_ToneMappingVertexShader || !m_ToneMappingFragmentShader)))
        {
            return;
        }

        if (!m_ToneMappingRenderPass || !m_ToneMappingFramebuffer || !m_ToneMappingPipeline)
        {
            NORVES_LOG_WARNING("ToneMappingPass", "ToneMapping resources not ready, skipping");
            return;
        }

        // HDRシーンカラーをSharedResourceRegistryから取得（TexturePtr版）
        RHI::TexturePtr sceneColorPtr;
        sceneColorPtr = ResolveSharedTexturePtr(context, "SceneColor");

        if (!sceneColorPtr)
        {
            NORVES_LOG_WARNING("ToneMappingPass", "SceneColor not available, skipping tone mapping");
            return;
        }

        ExecuteWithInput(context, sceneColorPtr, true, false);
    }

    void ToneMappingPass::Declare(RenderGraphBuilder &builder)
    {
        m_LastCaptureRecord = {};
        m_bLegacyInputFallbackActive = false;
        const ViewRenderContext *context = builder.GetContext();
        if (context)
        {
            ReloadPendingShaders(*context);
        }
        const uint32_t width = context ? context->GetActiveRenderWidth() : 1u;
        const uint32_t height = context ? context->GetActiveRenderHeight() : 1u;

        m_InputSceneColorHandle = {};

        RGTextureHandle sceneColorHandle;
        if (builder.TryReadTexture(RenderGraphResourceNames::BloomSceneColor,
                                   sceneColorHandle,
                                   RHI::ResourceState::ShaderResource))
        {
            m_InputSceneColorHandle = sceneColorHandle.ToResourceHandle();
        }
        else if (builder.TryReadTexture(RenderGraphResourceNames::SSRSceneColor,
                                        sceneColorHandle,
                                        RHI::ResourceState::ShaderResource))
        {
            m_InputSceneColorHandle = sceneColorHandle.ToResourceHandle();
        }
        else if (builder.TryReadTexture(RenderGraphResourceNames::SceneColor,
                                        sceneColorHandle,
                                        RHI::ResourceState::ShaderResource))
        {
            m_InputSceneColorHandle = sceneColorHandle.ToResourceHandle();
        }
        else if (m_InputPass)
        {
            const RGResourceHandle fallbackSceneColorHandle = m_InputPass->GetSceneColorHandle();
            if (fallbackSceneColorHandle.IsValid())
            {
                builder.Read(fallbackSceneColorHandle, RHI::ResourceState::ShaderResource);
                m_InputSceneColorHandle = fallbackSceneColorHandle;
                m_bLegacyInputFallbackActive = true;
            }
        }

        RGTextureDesc outputDesc = RGTextureDesc::RenderTarget(width,
                                                               height,
                                                               RHI::Format::R16G16B16A16_FLOAT,
                                                               "ToneMappedColor");
        outputDesc.Usage = outputDesc.Usage | RHI::ResourceUsage::TransferSrc;

        RGTextureHandle outputHandle = builder.WriteTextureAttachment(
            RenderGraphResourceNames::ToneMappedColor,
            outputDesc,
            RGAttachmentKind::Color,
            RHI::AttachmentLoadOp::DontCare,
            RHI::AttachmentStoreOp::Store,
            RHI::ResourceState::RenderTarget,
            RHI::ResourceState::ShaderResource);
        m_OutputHandle = outputHandle.ToResourceHandle();
        builder.ExportTexture(RenderGraphResourceNames::ToneMappedColor, outputHandle);
        builder.PreserveInsertionOrder();
    }

    void ToneMappingPass::Execute(RenderGraphResources &resources, ViewRenderContext &context)
    {
        // 準備段の LUT はこのフレームの Execute だけが使う（準備段の無い Serial のフレームへ持ち越さない）
        const bool bLutsPrepared = m_bLutsPreparedForRecord;
        m_bLutsPreparedForRecord = false;

        if (!m_bInitialized)
        {
            if (!Initialize(context))
            {
                NORVES_LOG_ERROR("ToneMappingPass", "Failed to initialize native RenderGraph execution");
                return;
            }
        }

        RHI::TexturePtr outputTexture = resources.GetTexture(m_OutputHandle);
        if (!outputTexture)
        {
            NORVES_LOG_ERROR("ToneMappingPass", "Failed to resolve native tone mapping output texture");
            return;
        }

        if (!PrepareResources(outputTexture->GetWidth(), outputTexture->GetHeight(), outputTexture, true))
        {
            return;
        }

        RHI::TexturePtr sceneColorPtr;
        if (m_InputSceneColorHandle.IsValid())
        {
            sceneColorPtr = resources.GetTexture(m_InputSceneColorHandle);
        }
        if (m_InputPass)
        {
            const RGResourceHandle sceneColorHandle = m_InputPass->GetSceneColorHandle();
            if (!sceneColorPtr && sceneColorHandle.IsValid())
            {
                sceneColorPtr = resources.GetTexture(sceneColorHandle);
            }
        }

        bool bUsedSharedResourceFallback = false;
        if (!sceneColorPtr)
        {
            sceneColorPtr = ResolveSharedTexturePtr(context, "SceneColor");
            bUsedSharedResourceFallback = sceneColorPtr != nullptr;
        }

        if (!sceneColorPtr)
        {
            EnqueueEmptyNativePass(context);
            return;
        }

        ExecuteWithInput(context,
                         sceneColorPtr,
                         m_bLegacyInputFallbackActive || bUsedSharedResourceFallback,
                         bLutsPrepared);
    }

    void ToneMappingPass::PrepareParallelRecord(RenderGraphResources& resources, ViewRenderContext& context)
    {
        m_bLutsPreparedForRecord = false;
        m_PreparedLookLut.reset();
        m_PreparedLookLutB.reset();
        // Parallel の判定は初期化済みが前提（初期化の無いフレームは Serial の Execute が初期化する）
        if (!m_bInitialized)
        {
            return;
        }

        // 出力の大きさ・テクスチャが変わったフレームの作り直しを、Execute より先に済ませる
        // （Execute の PrepareResources は同じシグネチャなら何も作らない）
        if (RHI::TexturePtr outputTexture = resources.GetTexture(m_OutputHandle))
        {
            PrepareResources(outputTexture->GetWidth(), outputTexture->GetHeight(), outputTexture, true);
        }

        // 3D LUT の作成・転送は単発のコマンドの提出・待ちとバリアを伴うので、ここで直列に行う
        const CameraProxy* activeCamera = context.GetActiveCamera();
        m_PreparedOperatorType = PrepareColorLut(activeCamera, context.PresentationSurface.bHdr);
        if (activeCamera && activeCamera->PostProcess.bValid)
        {
            PostProcessSettings pp = activeCamera->PostProcess;
            pp.Sanitize();
            if (pp.Look.Intensity > 0.0f)
            {
                m_PreparedLookLut = PrepareLookLut(m_LookLutA, pp.Look.LutA);
                m_PreparedLookLutB = PrepareLookLut(m_LookLutB, pp.Look.LutB);
            }
        }
        else if (!IsAces20Lut(m_PreparedOperatorType))
        {
            m_PreparedLookLut = PrepareLookLut(m_LookLutA, GetLegacyLookLutPath(activeCamera));
        }
        PrepareDisplayRamp();
        m_bLutsPreparedForRecord = true;
    }

    void ToneMappingPass::ExecuteWithInput(ViewRenderContext& context,
                                           const RHI::TexturePtr& sceneColorPtr,
                                           bool bRegisterLegacyBridge,
                                           bool bLutsPrepared)
    {
        if (!m_ToneMappingRenderPass ||
            !m_ToneMappingFramebuffer ||
            !m_ToneMappingPipeline ||
            !m_ToneMappingDescriptorSetLayout)
        {
            NORVES_LOG_WARNING("ToneMappingPass", "ToneMapping resources not ready, skipping");
            return;
        }

        // カメラがトーンマップの曲線を差し替えていればそれを使う（起動画面など、検証シーンの既定を変えずに切り替える）。
        const CameraProxy* activeCamera = context.GetActiveCamera();
        // 準備段を通ったフレーム（区間ごとの記録）は、用意済みの LUT を読むだけにする
        const bool bHdr = context.PresentationSurface.bHdr;
        const uint32_t operatorType = bLutsPrepared ? m_PreparedOperatorType : PrepareColorLut(activeCamera, bHdr);
        const RHI::TexturePtr& colorLut = operatorType == Aces20HdrLutOperatorType ? m_HdrColorLutTexture
                                          : operatorType == Aces20LutOperatorType ? m_ColorLutTexture
                                                                                  : m_ColorLutFallbackTexture;
        if (!colorLut)
        {
            NORVES_LOG_WARNING("ToneMappingPass", "色の LUT の準備ができていないため描画を省きます");
            return;
        }

        // パラメータバッファ更新
        GPUToneMappingParams params = {};
        params.operatorType = operatorType;
        params.bHdr = bHdr ? 1u : 0u;
        const HdrTestPattern* pattern = FindActiveHdrTestPattern(context);
        if (pattern || operatorType == Aces20HdrLutOperatorType)
        {
            // 提示時に掛け戻す白は、3D 映像の露出を変えても表示の設定と揃える。
            params.paperWhiteNits = ResolveHdrNits(context.PaperWhiteNits, RHI::kDefaultPresentationPaperWhiteNits);
            if (pattern)
            {
                SetHdrTestPatternParams(params, *pattern);
            }
            else
            {
                const float exposureWhiteNits = ResolveHdrNits(m_Settings.PaperWhiteNits, params.paperWhiteNits);
                params.hdrLutExposure = ComputeHdrLutExposure(exposureWhiteNits);
                // HDR10 の提示時に RGB が成分ごとに切られないよう、表示のピークを上限にする。
                const float displayPeakNits = ResolveHdrNits(context.PeakNits, RHI::kDefaultPresentationPeakNits);
                const float requestedPeakNits = ResolveHdrNits(m_Settings.OutputPeakNits, displayPeakNits);
                params.outputPeakNits = std::min(requestedPeakNits, displayPeakNits);
            }
        }
        const bool bDebugPostProcessBypass =
            IsDebugPostProcessBypassMode(context.GetActiveDebugMode());
        params.bBypass = bDebugPostProcessBypass ? 1u : 0u;
        RHI::TexturePtr lookLut;
        RHI::TexturePtr lookLutB;
        if (activeCamera && activeCamera->PostProcess.bValid)
        {
            PostProcessSettings pp = activeCamera->PostProcess;
            pp.Sanitize();
            params.gradingMode = 2u;
            for (float& component : params.colorFilter)
            {
                component = 1.0f;
            }
            params.contrast = 1.0f;
            params.saturation = 1.0f;
            params.contrastPivot = 0.18f;
            SetProfileGradeParams(params, pp.Grade);

            if (pp.Look.Intensity > 0.0f)
            {
                lookLut = bLutsPrepared ? m_PreparedLookLut : PrepareLookLut(m_LookLutA, pp.Look.LutA);
                lookLutB = bLutsPrepared ? m_PreparedLookLutB : PrepareLookLut(m_LookLutB, pp.Look.LutB);
            }
            params.lookLutWeightA = lookLut ? 1.0f - pp.Look.Blend : 0.0f;
            params.lookLutWeightB = lookLutB ? pp.Look.Blend : 0.0f;
            params.lookLutIntensity = (lookLut || lookLutB) ? std::clamp(pp.Look.Intensity, 0.0f, 1.0f) : 0.0f;

            params.vignetteIntensity = pp.Lens.Vignette.Intensity;
            params.vignetteRadius = pp.Lens.Vignette.Radius;
            params.vignetteSoftness = pp.Lens.Vignette.Softness;
            params.filmGrainStrength = pp.Lens.Grain;
            params.filmGrainSeed = params.filmGrainStrength > 0.0f
                                       ? MakeFilmGrainFrameSeed(ProfileFilmGrainBaseSeed, context.FrameNumber)
                                       : 0u;
            params.ditherStrength = pp.DitherStrength;
            params.ditherSeed = MakeFilmGrainFrameSeed(DitherBaseSeed, context.FrameNumber);
        }
        else
        {
            if (!IsAces20Lut(operatorType))
            {
                lookLut = bLutsPrepared ? m_PreparedLookLut : PrepareLookLut(m_LookLutA, GetLegacyLookLutPath(activeCamera));
            }
            params.lookLutIntensity = lookLut ? std::clamp(activeCamera->LookLut.Intensity, 0.0f, 1.0f) : 0.0f;
            params.vignetteIntensity = m_Settings.VignetteIntensity;
            if (bHdr)
            {
                params.vignetteIntensity = std::isfinite(params.vignetteIntensity)
                                               ? std::clamp(params.vignetteIntensity, 0.0f, 1.0f)
                                               : 0.0f;
            }
            params.vignetteRadius = m_Settings.VignetteRadius;
            params.vignetteSoftness = m_Settings.VignetteSoftness;
            params.filmGrainStrength = m_Settings.FilmGrainStrength > 0.0f ? m_Settings.FilmGrainStrength : 0.0f;
            params.filmGrainSeed = params.filmGrainStrength > 0.0f
                                       ? MakeFilmGrainFrameSeed(m_Settings.FilmGrainSeed, context.FrameNumber)
                                       : 0u;
            params.gradingMode = 0u;
            params.colorFilter[0] = m_Settings.ColorFilter[0];
            params.colorFilter[1] = m_Settings.ColorFilter[1];
            params.colorFilter[2] = m_Settings.ColorFilter[2];
            params.colorFilter[3] = m_Settings.ColorFilterIntensity;
            // カメラがコントラストを指定していればそれを使う（起動画面など、検証シーンの既定を変えずに切り替える）。
            params.contrast = activeCamera != nullptr && std::isfinite(activeCamera->GradingContrast) &&
                                      activeCamera->GradingContrast >= 0.0f
                                  ? activeCamera->GradingContrast
                                  : m_Settings.Contrast;
            params.saturation = m_Settings.Saturation;
            params.brightness = m_Settings.Brightness;
            params.temperature = m_Settings.Temperature;
            // カメラがグレーディングを差し替えていれば、コントラスト・彩度・色温度をその値と式にする
            // （有限でない値は差し替えない）。
            if (activeCamera != nullptr && activeCamera->GradingOverride.bEnabled)
            {
                const CameraGradingOverride& grading = activeCamera->GradingOverride;
                if (std::isfinite(grading.Contrast) && grading.Contrast > 0.0f &&
                    std::isfinite(grading.ContrastPivot) && grading.ContrastPivot > 0.0f &&
                    std::isfinite(grading.Saturation) && grading.Saturation >= 0.0f &&
                    std::isfinite(grading.Temperature))
                {
                    params.gradingMode = 1u;
                    params.contrast = grading.Contrast;
                    params.contrastPivot = std::clamp(grading.ContrastPivot, 1.0e-4f, 1.0f);
                    params.saturation = grading.Saturation;
                    params.temperature = std::clamp(grading.Temperature, -1.0f, 1.0f);
                }
            }
        }

        const AccessibilityRenderSettings accessibility = SanitizeAccessibilityRenderSettings(
            context.SnapshotScene ? context.SnapshotScene->Accessibility : MakeDefaultAccessibilityRenderSettings());
        params.filmGrainScale = accessibility.FilmGrainScale;
        params.contrastGain = accessibility.ContrastGain;
        params.vignetteIntensity *= accessibility.VignetteScale;
        params.colorVisionEnabled = IsColorVisionCorrectionActive(accessibility) ? 1.0f : 0.0f;
        const ColorVisionMatrix colorVision = ComputeAccessibilityColorVisionMatrix(accessibility);
        for (uint32_t column = 0; column < 3; ++column)
        {
            params.colorVisionRow0[column] = colorVision.M[0][column];
            params.colorVisionRow1[column] = colorVision.M[1][column];
            params.colorVisionRow2[column] = colorVision.M[2][column];
        }
        params.colorVisionRow0[3] = 0.0f;
        params.colorVisionRow1[3] = 0.0f;
        params.colorVisionRow2[3] = 0.0f;

        m_PreparedLookLut.reset();
        m_PreparedLookLutB.reset();

        // 表示変換の照合の色の階段を、シーンの色の代わりに結ぶ（準備段の無いフレームはここで用意する）
        if (!bLutsPrepared)
        {
            PrepareDisplayRamp();
        }
        const bool bDisplayRamp = m_bDisplayRampInput && m_DisplayRampTexture != nullptr;
        const RHI::TexturePtr& inputTexture = bDisplayRamp ? m_DisplayRampTexture : sceneColorPtr;

        // 撮影時の HDR 表示変換の記録には、利用者の倍率を掛けた値を残す。
        m_LastCaptureRecord.bRecorded = true;
        m_LastCaptureRecord.OperatorType = params.operatorType;
        m_LastCaptureRecord.bBypass = params.bBypass != 0u;
        m_LastCaptureRecord.GradingMode = params.gradingMode;
        for (uint32_t i = 0; i < 4u; ++i)
        {
            m_LastCaptureRecord.ColorFilter[i] = params.colorFilter[i];
        }
        m_LastCaptureRecord.Contrast = params.contrast * params.contrastGain;
        m_LastCaptureRecord.ContrastPivot = params.contrastPivot;
        m_LastCaptureRecord.Saturation = params.saturation;
        m_LastCaptureRecord.Brightness = params.brightness;
        m_LastCaptureRecord.Temperature = params.temperature;
        m_LastCaptureRecord.LookLutIntensity = params.lookLutIntensity;
        m_LastCaptureRecord.Vignette[0] = params.vignetteIntensity;
        m_LastCaptureRecord.Vignette[1] = params.vignetteRadius;
        m_LastCaptureRecord.Vignette[2] = params.vignetteSoftness;
        m_LastCaptureRecord.FilmGrainStrength = params.filmGrainStrength * params.filmGrainScale;
        m_LastCaptureRecord.bDisplayRamp = bDisplayRamp;

        // 定数と記述子セットはこの Execute の分をフレームの持ち主から借りる。持ち主の無い文脈（RenderingCoordinator を
        // 通さない検査）では使い回さない定数と記述子セットを作り、提出の完了を知る手段が無いのでパスを手放すまで持つ
        RHI::DescriptorSetPtr descriptorSet;
        RHI::BufferPtr paramsBuffer;
        uint32_t paramsOffset = 0;
        if (FrameResourceLane* frameResources = context.FrameResources)
        {
            const FrameUploadAllocation paramsAllocation = frameResources->AllocateConstants(params);
            if (paramsAllocation.IsValid())
            {
                paramsBuffer = paramsAllocation.Buffer;
                paramsOffset = paramsAllocation.GetOffset32();
            }
            descriptorSet = frameResources->AllocateDescriptorSet(m_ToneMappingDescriptorSetLayout).Set;
        }
        else if (m_Device)
        {
            paramsBuffer = m_Device->CreateBuffer(RHI::BufferDesc(
                TONEMAPPING_PARAMS_SIZE, RHI::ResourceUsage::ConstantBuffer, true, "ToneMappingParamsUBO.Unowned"));
            if (paramsBuffer)
            {
                paramsBuffer->Update(&params, TONEMAPPING_PARAMS_SIZE);
                m_UnownedBuffers.push_back(paramsBuffer);
            }
            descriptorSet = m_Device->CreateDescriptorSet(CreateToneMappingDescriptorSetDesc());
            if (descriptorSet)
            {
                m_UnownedDescriptorSets.push_back(descriptorSet);
            }
        }
        if (!paramsBuffer || !descriptorSet)
        {
            NORVES_LOG_ERROR("ToneMappingPass", "定数か記述子セットを借りられないため、このフレームはトーンマップを描きません");
            EnqueueEmptyNativePass(context);
            return;
        }

        // トーンマッピング結果をSharedResourceRegistryに登録
        if (bRegisterLegacyBridge && context.SharedResources)
        {
            context.SharedResources->RegisterTexturePtr("ToneMappedColor", m_OutputTexture);
        }

        // 定数と、SceneColor・LUT のテクスチャを借りたディスクリプタセットにバインド
        descriptorSet->BindConstantBuffer(1, paramsBuffer, paramsOffset, TONEMAPPING_PARAMS_SIZE);
        descriptorSet->BindTexture(0, inputTexture);
        descriptorSet->BindSampler(0, m_SceneColorSampler);
        descriptorSet->BindTexture(2, colorLut);
        descriptorSet->BindSampler(2, m_ColorLutSampler);
        descriptorSet->BindTexture(3, lookLut ? lookLut : m_ColorLutFallbackTexture);
        descriptorSet->BindSampler(3, m_ColorLutSampler);
        descriptorSet->BindTexture(4, lookLutB ? lookLutB : m_ColorLutFallbackTexture);
        descriptorSet->BindSampler(4, m_ColorLutSampler);
        descriptorSet->Update();

        RHI::Viewport viewport = context.GetActiveLocalViewport();
        RHI::ScissorRect scissor = context.GetActiveLocalScissor();

        context.EnqueueFullscreenPass(m_ToneMappingRenderPass,
                                      m_ToneMappingFramebuffer,
                                      viewport,
                                      scissor,
                                      m_ToneMappingPipeline,
                                      descriptorSet);
    }

    void ToneMappingPass::SetDisplayRampInput(bool bEnabled)
    {
#if NORVES_BUILD_DEVELOPMENT
        m_bDisplayRampInput = bEnabled;
#else
        (void)bEnabled;
#endif
    }

    void ToneMappingPass::PrepareDisplayRamp()
    {
#if NORVES_BUILD_DEVELOPMENT
        if (!m_bDisplayRampInput || !m_Device || m_CurrentWidth == 0 || m_CurrentHeight == 0)
        {
            return;
        }
        if (m_DisplayRampTexture && m_DisplayRampWidth == m_CurrentWidth && m_DisplayRampHeight == m_CurrentHeight)
        {
            return;
        }

        // 列 i の明るさ 2^(i − 8) の半精度のビット（指数の偏り 15、仮数 0）。行の成分は 0 か明るさ
        constexpr uint16_t HalfOne = 0x3C00u;
        constexpr uint32_t RampExponentOffset = 8u;
        constexpr uint8_t RowMasks[kDisplayRampRows] = {
            0b001u, // R
            0b010u, // G
            0b100u, // B
            0b110u, // C
            0b101u, // M
            0b011u, // Y
            0b111u, // 灰
        };
        const uint32_t width = m_CurrentWidth;
        const uint32_t height = m_CurrentHeight;
        Container::VariableArray<uint16_t> texels(static_cast<size_t>(width) * height * 4u, 0u);
        for (uint32_t y = 0; y < height; ++y)
        {
            const uint32_t row = static_cast<uint32_t>(static_cast<uint64_t>(y) * kDisplayRampRows / height);
            for (uint32_t x = 0; x < width; ++x)
            {
                const uint32_t column = static_cast<uint32_t>(static_cast<uint64_t>(x) * kDisplayRampColumns / width);
                const uint16_t value = static_cast<uint16_t>(((15u + column - RampExponentOffset) & 0x1Fu) << 10u);
                uint16_t* texel = texels.data() + (static_cast<size_t>(y) * width + x) * 4u;
                for (uint32_t channel = 0; channel < 3u; ++channel)
                {
                    texel[channel] = (RowMasks[row] >> channel) & 1u ? value : 0u;
                }
                texel[3] = HalfOne;
            }
        }

        RHI::TextureDesc rampDesc;
        rampDesc.Width = width;
        rampDesc.Height = height;
        rampDesc.Depth = 1u;
        rampDesc.TextureFormat = RHI::Format::R16G16B16A16_FLOAT;
        rampDesc.Usage = RHI::ResourceUsage::ShaderRead | RHI::ResourceUsage::TransferDst;
        rampDesc.DebugName = "ToneMappingDisplayRamp";
        try
        {
            m_DisplayRampTexture = m_Device->CreateTexture(rampDesc);
            if (m_DisplayRampTexture)
            {
                const uint32_t rowPitch = width * 8u;
                m_DisplayRampTexture->Update(texels.data(), rowPitch, rowPitch * height);
            }
        }
        catch (const std::exception& exception)
        {
            NORVES_LOG_ERROR("ToneMappingPass", "表示変換の照合の色の階段を作れません: %s", exception.what());
            m_DisplayRampTexture.reset();
        }
        if (!m_DisplayRampTexture)
        {
            // 作れないときはシーンの色のまま描き、記録の bDisplayRamp が false になる
            m_bDisplayRampInput = false;
            return;
        }
        m_DisplayRampWidth = width;
        m_DisplayRampHeight = height;
        NORVES_LOG_INFO("ToneMappingPass", "DISPLAY_RAMP_INPUT width=%u height=%u columns=%u rows=%u",
                        width, height, kDisplayRampColumns, kDisplayRampRows);
#endif
    }

    uint32_t ToneMappingPass::PrepareColorLut(const CameraProxy* camera, bool bHdr)
    {
        if (m_Device && !m_ColorLutFallbackTexture)
        {
            // LUT演算子以外でも binding 2 を有効な3D textureで満たす
            RHI::TextureDesc fallbackDesc;
            fallbackDesc.Width = 1u;
            fallbackDesc.Height = 1u;
            fallbackDesc.Depth = 1u;
            fallbackDesc.Dimension = RHI::TextureDimension::Texture3D;
            fallbackDesc.TextureFormat = RHI::Format::R16G16B16A16_FLOAT;
            fallbackDesc.Usage = RHI::ResourceUsage::ShaderRead | RHI::ResourceUsage::TransferDst;
            fallbackDesc.DebugName = "ToneMappingColorLutFallback";
            // 作成・転送の例外はここで受け止め、RenderThreadへ伝えない
            try
            {
                m_ColorLutFallbackTexture = m_Device->CreateTexture(fallbackDesc);
                if (m_ColorLutFallbackTexture)
                {
                    const uint16_t zeroTexel[4] = {0u, 0u, 0u, 0u};
                    m_ColorLutFallbackTexture->Update(zeroTexel,
                                                      Lut3dBytesPerTexel,
                                                      Lut3dBytesPerTexel);
                }
            }
            catch (const std::exception& exception)
            {
                NORVES_LOG_ERROR("ToneMappingPass",
                                 "色の LUT の代替テクスチャを初期化できません: %s",
                                 exception.what());
                m_ColorLutFallbackTexture.reset();
            }
        }

        if (camera && camera->ToneMapCurve == CameraToneMapCurve::NeutralLinear)
        {
            return NeutralLinearOperatorType;
        }
        const uint32_t viewOperator = static_cast<uint32_t>(m_Settings.Operator);
        if (!IsAces20Lut(viewOperator))
        {
            return viewOperator;
        }

        if (!m_Device)
        {
            return AcesFilmicOperatorType;
        }

        // 読み込み側で原因を一度だけ記録し、失敗した LUT は再初期化まで読み直さない。
        if (bHdr && !m_bHdrColorLutLoadFailed)
        {
            if (!m_HdrColorLutTexture)
            {
                m_HdrColorLutTexture = LoadAces20Lut(true);
                m_bHdrColorLutLoadFailed = !m_HdrColorLutTexture;
            }
            if (m_HdrColorLutTexture)
            {
                return Aces20HdrLutOperatorType;
            }
        }
        if (!m_ColorLutTexture && !m_bColorLutLoadFailed)
        {
            m_ColorLutTexture = LoadAces20Lut(false);
            m_bColorLutLoadFailed = !m_ColorLutTexture;
        }

        return m_ColorLutTexture ? Aces20LutOperatorType : AcesFilmicOperatorType;
    }

    RHI::TexturePtr ToneMappingPass::LoadAces20Lut(bool bHdr)
    {
        const Container::String path = ResolveAssetPath(bHdr ? Aces20HdrLutAssetPath : Aces20SdrLutAssetPath);
        Lut3dHeader header = {};
        Container::VariableArray<uint8_t> texels;
        if (!ReadLut3dFile(path, Aces20LutMagic, header, texels))
        {
            return nullptr;
        }
        const float shaperMax = bHdr ? Aces20HdrLutShaperMax : Aces20LutShaperMax;
        if (header.ShaperOffset != Aces20LutShaperOffset || header.ShaperMax != shaperMax ||
            (bHdr && (header.Size != HdrLutSize || header.Reserved != 0u)))
        {
            NORVES_LOG_ERROR("ToneMappingPass", "ACES 2.0 の LUT の見出しが想定と異なります: %s", path.c_str());
            return nullptr;
        }

        if (bHdr)
        {
            // 灰の軸では RGB が等しい。生成時と同じく緑を使い、1.0 = 100 nit の値を輝度に戻す。
            constexpr uint32_t stride = (HdrLutSize * HdrLutSize + HdrLutSize + 1u) * Lut3dBytesPerTexel;
            for (uint32_t i = 0; i < HdrLutSize; ++i)
            {
                uint16_t green;
                std::memcpy(&green, texels.data() + i * stride + sizeof(uint16_t), sizeof(green));
                const float nits = Math::HalfToFloat(green) * 100.0f;
                if (!std::isfinite(nits) || (i == 0 && nits != 0.0f) ||
                    (i > 0 && nits < m_HdrGrayNits[i - 1]) || (i == HdrLutSize - 1 && nits != 1000.0f))
                {
                    NORVES_LOG_ERROR("ToneMappingPass", "HDR の LUT の灰の軸が不正です: %s", path.c_str());
                    return nullptr;
                }
                m_HdrGrayNits[i] = nits;
            }
        }

        const char* name = bHdr ? "Aces20HdrRec2020Lut" : "Aces20SdrRec709Lut";
        RHI::TexturePtr lutTexture = CreateLut3dTexture(m_Device, header.Size, texels, name);
        if (lutTexture)
        {
            NORVES_LOG_INFO("ToneMappingPass", "ACES 2.0 の LUT を読み込みました（%u^3）: %s", header.Size, path.c_str());
        }
        return lutTexture;
    }

    float ToneMappingPass::ComputeHdrLutExposure(float paperWhiteNits) const
    {
        // 中間灰が基準白の 10% になる位置を格子上で補間し、shaper の逆関数で入力に戻す。
        const float target = 0.10f * paperWhiteNits;
        for (uint32_t i = 1; i < HdrLutSize; ++i)
        {
            const float low = m_HdrGrayNits[i - 1];
            const float high = m_HdrGrayNits[i];
            if (target <= high && high > low)
            {
                const float fraction = (target - low) / (high - low);
                const float u = (static_cast<float>(i - 1) + fraction) / (HdrLutSize - 1);
                const float span = std::log2(Aces20HdrLutShaperMax / Aces20LutShaperOffset + 1.0f);
                const float k = Aces20LutShaperOffset * (std::exp2(u * span) - 1.0f) / 0.18f;
                return std::isfinite(k) && k > 0.0f ? k : 1.0f;
            }
        }
        return 1.0f;
    }

    RHI::TexturePtr ToneMappingPass::PrepareLookLut(LookLutSlot& slot, const char* assetPath)
    {
        if (!m_Device || assetPath == nullptr || assetPath[0] == '\0')
        {
            return nullptr;
        }

        // パスが変わったら読み直す（失敗したパスは、パスが変わるまで読み直さない）
        if (slot.Path != assetPath)
        {
            slot.Path = assetPath;
            slot.Texture.reset();
            slot.bLoadFailed = false;
        }
        if (!slot.Texture && !slot.bLoadFailed)
        {
            slot.Texture = LoadLookLut(slot.Path.c_str());
            slot.bLoadFailed = !slot.Texture;
            if (slot.bLoadFailed)
            {
                NORVES_LOG_ERROR("ToneMappingPass", "見た目のLUTを使えないため、掛けずに描画します: %s",
                                 slot.Path.c_str());
            }
        }
        return slot.Texture;
    }

    RHI::TexturePtr ToneMappingPass::LoadLookLut(const char* assetPath) const
    {
        const Container::String path = ResolveAssetPath(assetPath);
        Lut3dHeader header = {};
        Container::VariableArray<uint8_t> texels;
        if (!ReadLut3dFile(path, LookLutMagic, header, texels))
        {
            return nullptr;
        }

        RHI::TexturePtr lutTexture = CreateLut3dTexture(m_Device, header.Size, texels, "ToneMappingLookLut");
        if (lutTexture)
        {
            NORVES_LOG_INFO("ToneMappingPass", "見た目のLUTを読み込みました（%u^3）: %s", header.Size, assetPath);
        }
        return lutTexture;
    }

    bool ToneMappingPass::EnqueueEmptyNativePass(ViewRenderContext &context) const
    {
        if (!m_ToneMappingRenderPass || !m_ToneMappingFramebuffer)
        {
            return false;
        }

        context.EnqueueFullscreenPass(m_ToneMappingRenderPass,
                                      m_ToneMappingFramebuffer,
                                      context.GetActiveLocalViewport(),
                                      context.GetActiveLocalScissor(),
                                      nullptr,
                                      nullptr);
        return true;
    }

    bool ToneMappingPass::DeclaresAllLayoutChanges() const
    {
        // 入力をグラフから読めるフレーム（SharedResources の旧経路を読み書きしない）で、パイプラインと
        // ディスクリプタセットのレイアウトが揃っているときだけ。それ以外は Serial に残す。
        return IsInitialized() && !m_bLegacyInputFallbackActive && m_InputSceneColorHandle.IsValid() &&
               m_OutputHandle.IsValid() && m_ToneMappingRenderPass && m_ToneMappingFramebuffer &&
               m_ToneMappingPipeline && m_ToneMappingDescriptorSetLayout;
    }

    RGRecordPolicy ToneMappingPass::GetRecordPolicy() const
    {
        return DeclaresAllLayoutChanges() ? RGRecordPolicy::Parallel : RGRecordPolicy::Serial;
    }

} // namespace NorvesLib::Core::Rendering
