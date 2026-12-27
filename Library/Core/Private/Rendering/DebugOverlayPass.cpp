// 名前つきテクスチャのデバッグ表示: 選択の解析・名前の照合・名前の一覧の板と、全画面に重ねるパスの実装
//
// 起動引数 --debug-overlay= の値の解析（純関数）、RenderThread が書いた名前の一覧を GameThread が読む板、
// 選んだ名前のテクスチャを最後の出力の前に全画面で描く DebugOverlayPass を置く。
// 統計が有効な構成（NORVES_ENABLE_STATS。Debug・RelWithDebInfo）だけに存在し、Release の Core には入らない。

#include "DebugOverlayPass.h"

#if NORVES_ENABLE_STATS

#include "Logging/LogMacros.h"
#include "Rendering/FrameResourceOwner.h"
#include "Rendering/RenderGraph/RenderGraph.h"
#include "Rendering/RenderGraph/RenderGraphBuilder.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Rendering/RenderGraph/RenderGraphResources.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/ViewRenderContext.h"
#include "RHI/FormatInfo.h"
#include "RHI/IDevice.h"
#include "RHI/IFramebuffer.h"
#include "RHI/ITexture.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        bool IsBlank(char character)
        {
            return character == ' ' || character == '\t' || character == '\r' || character == '\n';
        }

        void SetError(Container::String* outError, const char* message)
        {
            if (outError)
            {
                *outError = message;
            }
        }

        // 後ろに余りの無い有限の小数を読む（数字・符号・小数点・指数の文字だけを許す。空白・inf・nan・16 進は不正）
        bool TryParseFiniteFloat(const Container::String& text, float& outValue)
        {
            if (text.empty())
            {
                return false;
            }
            for (size_t i = 0; i < text.size(); ++i)
            {
                const char character = text[i];
                const bool bAllowed = (character >= '0' && character <= '9') || character == '+' || character == '-' ||
                                      character == '.' || character == 'e' || character == 'E';
                if (!bAllowed)
                {
                    return false;
                }
            }
            char* end = nullptr;
            const double value = std::strtod(text.c_str(), &end);
            if (end != text.c_str() + text.size())
            {
                return false;
            }
            if (!std::isfinite(value) || std::fabs(value) > static_cast<double>(std::numeric_limits<float>::max()))
            {
                return false;
            }
            outValue = static_cast<float>(value);
            return true;
        }

        bool TryParseDebugOverlayRange(const Container::String& range,
                                       DebugOverlaySelection& outSelection,
                                       Container::String* outError)
        {
            const size_t comma = range.find(',');
            if (comma == Container::String::npos || range.find(',', comma + 1) != Container::String::npos)
            {
                SetError(outError, "範囲は「最小,最大」の形（カンマ 1 つ）にする");
                return false;
            }
            float rangeMin = 0.0f;
            float rangeMax = 0.0f;
            if (!TryParseFiniteFloat(range.substr(0, comma), rangeMin) ||
                !TryParseFiniteFloat(range.substr(comma + 1), rangeMax))
            {
                SetError(outError, "範囲の最小・最大は有限の小数にする");
                return false;
            }
            if (!(rangeMin < rangeMax))
            {
                SetError(outError, "範囲は最小 < 最大にする");
                return false;
            }
            outSelection.RangeMin = rangeMin;
            outSelection.RangeMax = rangeMax;
            return true;
        }
    } // namespace

    const char* DebugOverlayModeToString(DebugOverlayMode mode)
    {
        switch (mode)
        {
        case DebugOverlayMode::Rgb:
            return "rgb";
        case DebugOverlayMode::Heat:
            return "heat";
        case DebugOverlayMode::Vector:
            return "vector";
        }
        return "rgb";
    }

    bool ParseDebugOverlaySpec(const Container::String& spec,
                               DebugOverlaySelection& outSelection,
                               Container::String* outError)
    {
        // 「:」で最大 3 つ（名前・形・範囲）に分ける
        Container::String parts[3];
        size_t partCount = 0;
        size_t start = 0;
        for (;;)
        {
            const size_t colon = spec.find(':', start);
            const size_t end = colon == Container::String::npos ? spec.size() : colon;
            if (partCount == 3)
            {
                SetError(outError, "区切りの「:」が多すぎる（<名前>[:rgb|heat|vector][:最小,最大] の形にする）");
                return false;
            }
            parts[partCount++] = spec.substr(start, end - start);
            if (colon == Container::String::npos)
            {
                break;
            }
            start = colon + 1;
        }

        DebugOverlaySelection selection;

        const Container::String& name = parts[0];
        if (name.empty())
        {
            SetError(outError, "名前が空（描画のグラフに公開されたテクスチャの名前を書く）");
            return false;
        }
        for (size_t i = 0; i < name.size(); ++i)
        {
            if (IsBlank(name[i]))
            {
                SetError(outError, "名前に空白を含めない");
                return false;
            }
        }
        selection.Name = name;

        const bool bRangeWithoutMode = partCount == 2 && parts[1].find(',') != Container::String::npos;
        if (partCount >= 2 && !bRangeWithoutMode)
        {
            const Container::String& mode = parts[1];
            if (mode == "rgb")
            {
                selection.Mode = DebugOverlayMode::Rgb;
            }
            else if (mode == "heat")
            {
                selection.Mode = DebugOverlayMode::Heat;
            }
            else if (mode == "vector")
            {
                selection.Mode = DebugOverlayMode::Vector;
            }
            else
            {
                SetError(outError, "形は rgb・heat・vector のどれか（小文字）");
                return false;
            }
        }

        if ((partCount == 3 || bRangeWithoutMode) &&
            !TryParseDebugOverlayRange(parts[partCount - 1], selection, outError))
        {
            return false;
        }

        outSelection = std::move(selection);
        return true;
    }

    bool DebugOverlayNameMatches(Container::StringView graphName, Container::StringView selectedName)
    {
        if (selectedName.size() == 0)
        {
            return false;
        }

        // 「.」を除いて比べる（完全一致はもちろん、"GBufferVelocity" と "GBuffer.Velocity" も同じとみなす）
        size_t graphIndex = 0;
        size_t selectedIndex = 0;
        for (;;)
        {
            while (graphIndex < graphName.size() && graphName[graphIndex] == '.')
            {
                ++graphIndex;
            }
            while (selectedIndex < selectedName.size() && selectedName[selectedIndex] == '.')
            {
                ++selectedIndex;
            }
            const bool bGraphEnd = graphIndex >= graphName.size();
            const bool bSelectedEnd = selectedIndex >= selectedName.size();
            if (bGraphEnd || bSelectedEnd)
            {
                return bGraphEnd && bSelectedEnd;
            }
            if (graphName[graphIndex] != selectedName[selectedIndex])
            {
                return false;
            }
            ++graphIndex;
            ++selectedIndex;
        }
    }

    void DebugOverlayTextureNameBoard::AddFrameNames(Container::VariableArray<Container::String>&& names,
                                                     uint64_t frameNumber)
    {
        Thread::ScopedLock lock(m_Mutex);
        if (m_bCollecting && m_CollectingFrameNumber != frameNumber)
        {
            std::sort(m_CollectingNames.begin(), m_CollectingNames.end());
            m_PublishedNames.swap(m_CollectingNames);
            m_PublishedFrameNumber = m_CollectingFrameNumber;
            m_CollectingNames.clear();
        }

        m_bCollecting = true;
        m_CollectingFrameNumber = frameNumber;
        for (Container::String& name : names)
        {
            if (std::find(m_CollectingNames.begin(), m_CollectingNames.end(), name) == m_CollectingNames.end())
            {
                m_CollectingNames.push_back(std::move(name));
            }
        }
    }

    uint64_t DebugOverlayTextureNameBoard::CopyTo(Container::VariableArray<Container::String>& outNames) const
    {
        Thread::ScopedLock lock(m_Mutex);
        outNames = m_PublishedNames;
        return m_PublishedFrameNumber;
    }

    void DebugOverlayProblemLog::BeginFrame(const DebugOverlaySelection& selection)
    {
        Thread::ScopedLock lock(m_Mutex);
        if (selection != m_Selection)
        {
            m_Selection = selection;
            m_bLoggedForSelection = false;
        }

        m_bAnyDrawn = false;
        m_ProblemKey = m_ProblemReason = nullptr;
        m_ProblemViewCount = 0;
    }

    void DebugOverlayProblemLog::AddViewReport(const DebugOverlayViewReport& report)
    {
        Thread::ScopedLock lock(m_Mutex);
        if (!report.bDeclared)
        {
            return;
        }
        if (report.bDrawn)
        {
            m_bAnyDrawn = true;
        }
        else if (report.ProblemKey)
        {
            if (!m_ProblemKey)
            {
                m_ProblemKey = report.ProblemKey;
                m_ProblemReason = report.ProblemReason;
            }
            ++m_ProblemViewCount;
        }
    }

    void DebugOverlayProblemLog::FinishFrame()
    {
        Thread::ScopedLock lock(m_Mutex);
        if (m_Selection.IsActive() && !m_bLoggedForSelection && !m_bAnyDrawn && m_ProblemKey)
        {
            NORVES_LOG_WARNING("DebugOverlay", "%s name=%s mode=%s views=%u どのビューでもデバッグ表示を描けない: %s",
                               m_ProblemKey, m_Selection.Name.c_str(), DebugOverlayModeToString(m_Selection.Mode),
                               m_ProblemViewCount, m_ProblemReason);
            m_bLoggedForSelection = true;
        }
    }

    // ========================================
    // DebugOverlayPass
    // ========================================

    namespace
    {
        // デバッグ表示の両シェーダーで共通の binding 1（std140 の vec4 1 つ）
        struct DebugOverlayGpuParams
        {
            float Params[4] = {0.0f, 0.0f, 1.0f, 0.0f};
        };
        static_assert(sizeof(DebugOverlayGpuParams) == 16, "debug_overlay.frag の DebugOverlayParams と同じ大きさにする");

        RHI::DescriptorSetDesc CreateDescriptorSetDesc()
        {
            RHI::DescriptorSetDesc desc;
            desc.bindings.push_back({0, RHI::ResourceBindType::CombinedImageSampler, RHI::ShaderStage::Pixel});
            desc.bindings.push_back({1, RHI::ResourceBindType::ConstantBuffer, RHI::ShaderStage::Pixel});
            return desc;
        }

        // sampler2D または usampler2D で読める 2D のテクスチャか。読めなければ理由を返す
        const char* FindUnsampleableReason(const RHI::ITexture& texture)
        {
            const RHI::Format format = texture.GetFormat();
            const RHI::FormatInfo& info = RHI::GetFormatInfo(format);
            if (format == RHI::Format::UNKNOWN)
            {
                return "形式が分からない";
            }
            if (info.bStencil)
            {
                return "ステンシル付きの深度の形式は標本にしない";
            }
            if (texture.IsCubemap() || texture.GetDepth() > 1u || texture.GetArraySize() > 1u)
            {
                return "2D のテクスチャでない（キューブ・3D・配列）";
            }
            if ((static_cast<uint32_t>(texture.GetUsage()) & static_cast<uint32_t>(RHI::ResourceUsage::ShaderRead)) == 0u)
            {
                return "シェーダーから読む用途で作られていない";
            }
            if (texture.GetWidth() == 0u || texture.GetHeight() == 0u)
            {
                return "大きさが 0";
            }
            return nullptr;
        }
    } // namespace

    DebugOverlayPass::~DebugOverlayPass()
    {
        Shutdown();
    }

    bool DebugOverlayPass::Initialize(ViewRenderContext& context)
    {
        (void)context;
        // 後段の束は無効のパスも起動時に初期化するので、ここでは何も作らない
        // （選ばないかぎり資源を作らない。初めて選ばれたフレームに EnsureShaders で作る）
        m_bInitialized = true;
        return true;
    }

    void DebugOverlayPass::Shutdown()
    {
        m_Framebuffer.reset();
        m_Pipeline.reset();
        m_PipelineUint.reset();
        m_RenderPass.reset();
        m_Sampler.reset();
        m_DescriptorSetLayout.reset();
        m_FragmentShader.reset();
        m_FragmentShaderUint.reset();
        m_VertexShader.reset();
        m_ColorFormat = RHI::Format::UNKNOWN;
        m_bShadersTried = false;
        m_bFragmentShaderTried = false;
        m_bFragmentShaderUintTried = false;
        m_PresentationColorHandle = {};
        m_SourceHandle = {};
        m_bInitialized = false;
    }

    void DebugOverlayPass::BeginFrame(const DebugOverlaySelection& selection, bool bCollectInputNames)
    {
        m_Selection = selection;
        m_bCollectInputNames = bCollectInputNames;
        m_Report = {};
        m_InputTextureNames.clear();
        m_bInputTextureNamesCollected = false;
    }

    bool DebugOverlayPass::TakeInputTextureNames(Container::VariableArray<Container::String>& outNames)
    {
        if (!m_bInputTextureNamesCollected)
        {
            return false;
        }

        outNames = std::move(m_InputTextureNames);
        m_bInputTextureNamesCollected = false;
        return true;
    }

    void DebugOverlayPass::SetProblem(const char* key, const char* reason)
    {
        if (!m_Report.ProblemKey)
        {
            m_Report.ProblemKey = key;
            m_Report.ProblemReason = reason;
        }
    }

    bool DebugOverlayPass::EnsureShaders(const ViewRenderContext& context)
    {
        if (m_bShadersTried)
        {
            return m_VertexShader && m_DescriptorSetLayout && m_Sampler;
        }
        m_bShadersTried = true;
        if (!context.Device || !context.ShaderMgr)
        {
            return false;
        }

        m_VertexShader = context.ShaderMgr->LoadShader("fullscreen.vert", RHI::ShaderStage::Vertex);
        m_DescriptorSetLayout = context.Device->GetOrCreateDescriptorSetLayout(CreateDescriptorSetDesc());

        // 値をそのまま見るのでフィルターしない（texelFetch で読む）
        RHI::SamplerDesc samplerDesc;
        samplerDesc.filterMin = RHI::FilterMode::Point;
        samplerDesc.filterMag = RHI::FilterMode::Point;
        samplerDesc.filterMip = RHI::FilterMode::Point;
        samplerDesc.addressU = RHI::TextureAddressMode::Clamp;
        samplerDesc.addressV = RHI::TextureAddressMode::Clamp;
        samplerDesc.addressW = RHI::TextureAddressMode::Clamp;
        m_Sampler = context.Device->CreateSampler(samplerDesc);

        return m_VertexShader && m_DescriptorSetLayout && m_Sampler;
    }

    void DebugOverlayPass::Declare(RenderGraphBuilder& builder)
    {
        m_PresentationColorHandle = {};
        m_SourceHandle = {};
        if (!m_Selection.IsActive())
        {
            return;
        }
        const ViewRenderContext* context = builder.GetContext();
        if (!context || !context->Graph)
        {
            return;
        }
        m_Report.bDeclared = true;
        if (m_bCollectInputNames)
        {
            // ここには先行パスが公開した名前だけがあり、このパスが後で公開する PresentationColor や後続パスの名前は入らない。
            context->Graph->ForEachNamedTexture([this](const Identity& name) {
                m_InputTextureNames.push_back(Container::String(name.GetView()));
            });
            m_bInputTextureNamesCollected = true;
        }

        // このパスより前に宣言されたパスがテクスチャとして公開した名前から選ぶ（完全一致を優先し、無ければ「.」を除いて合う名前）
        const Container::StringView selectedName(m_Selection.Name);
        Identity sourceName;
        bool bExact = false;
        context->Graph->ForEachNamedTexture([&](const Identity& name) {
            if (bExact)
            {
                return;
            }
            const Container::StringView graphName = name.GetView();
            if (graphName == selectedName)
            {
                sourceName = name;
                bExact = true;
            }
            else if (!sourceName.IsValid() && DebugOverlayNameMatches(graphName, selectedName))
            {
                sourceName = name;
            }
        });
        if (!sourceName.IsValid() || !context->Graph->HasNamedTexture(sourceName))
        {
            if (builder.HasBuffer(Identity(m_Selection.Name)))
            {
                SetProblem("DEBUG_OVERLAY_NOT_TEXTURE", "この名前はバッファでテクスチャではない");
            }
            else
            {
                SetProblem("DEBUG_OVERLAY_MISSING",
                           "このフレームの描画のグラフに、この名前のテクスチャが公開されていない（このパスより前に宣言されたパスが公開した名前だけを選べる）");
            }
            return;
        }

        if (!EnsureShaders(*context))
        {
            SetProblem("DEBUG_OVERLAY_INIT_FAILED", "頂点シェーダー・記述子セットのレイアウト・サンプラーを用意できない");
            return;
        }

        const Identity presentationName = RenderGraphResourceNames::PresentationColor;
        const bool bHasPresentation = context->Graph->HasNamedTexture(presentationName);
        RGTextureHandle presentationHandle;
        if (bHasPresentation && !builder.TryGetTexture(presentationName, presentationHandle))
        {
            SetProblem("DEBUG_OVERLAY_TARGET_UNAVAILABLE", "最後の出力 PresentationColor を描き先にできない");
            return;
        }

        // PresentationColor が選ばれた場合も、新しい描き先を公開する前に元の資源を読む。
        RGTextureHandle sourceHandle;
        if (!builder.TryReadTexture(sourceName, sourceHandle, RHI::ResourceState::ShaderResource))
        {
            SetProblem("DEBUG_OVERLAY_MISSING", "この名前のテクスチャを引けない");
            return;
        }

        m_bClearTarget = !bHasPresentation || sourceHandle == presentationHandle;
        if (m_bClearTarget)
        {
            const uint32_t screenWidth = context->ScreenWidth > 0 ? context->ScreenWidth : context->GetActiveRenderWidth();
            const uint32_t screenHeight = context->ScreenHeight > 0 ? context->ScreenHeight : context->GetActiveRenderHeight();
            RGTextureDesc desc = RGTextureDesc::RenderTarget(screenWidth, screenHeight,
                                                             RHI::Format::R16G16B16A16_FLOAT, "PresentationColor");
            desc.Usage = desc.Usage | RHI::ResourceUsage::TransferSrc;
            presentationHandle = builder.WriteTexture(presentationName, desc,
                                                       RHI::ResourceState::RenderTarget, RHI::ResourceState::ShaderResource);
        }
        else if (!builder.TryLoadStoreColorAttachment(presentationName, presentationHandle,
                                                      RHI::AttachmentLoadOp::Load, RHI::AttachmentStoreOp::Store,
                                                      RHI::ResourceState::RenderTarget, RHI::ResourceState::ShaderResource))
        {
            SetProblem("DEBUG_OVERLAY_TARGET_UNAVAILABLE", "最後の出力 PresentationColor を描き先にできない");
            return;
        }
        m_SourceHandle = sourceHandle;
        m_PresentationColorHandle = presentationHandle.ToResourceHandle();
        builder.ExportTexture(presentationName, presentationHandle);
        builder.PreserveInsertionOrder();
    }

    bool DebugOverlayPass::PrepareResources(RHI::IDevice& device, const RHI::TexturePtr& target)
    {
        if (!m_RenderPass || m_ColorFormat != target->GetFormat() || m_bRenderPassClearsTarget != m_bClearTarget)
        {
            RHI::AttachmentDesc color;
            color.format = target->GetFormat();
            // 新しい描き先には保存すべき色がないため、描画を見送った場合にも黒を残す。
            color.clear = m_bClearTarget;
            color.loadOp = m_bClearTarget ? RHI::AttachmentLoadOp::Clear : RHI::AttachmentLoadOp::Load;
            color.storeOp = RHI::AttachmentStoreOp::Store;
            color.initialState = RHI::ResourceState::RenderTarget;
            color.finalState = RHI::ResourceState::ShaderResource;
            RHI::RenderPassDesc passDesc;
            passDesc.colorAttachments.push_back(color);
            const RHI::RenderPassPtr renderPass = device.CreateRenderPass(passDesc);
            if (!renderPass)
            {
                SetProblem("DEBUG_OVERLAY_INIT_FAILED", "レンダーパスを作成できない");
                return false;
            }

            m_Framebuffer.reset();
            m_Pipeline.reset();
            m_PipelineUint.reset();
            m_RenderPass = renderPass;
            m_ColorFormat = color.format;
            m_bRenderPassClearsTarget = m_bClearTarget;
        }

        if (!m_Framebuffer || m_Framebuffer->GetColorAttachment(0) != target ||
            m_Framebuffer->GetWidth() != target->GetWidth() || m_Framebuffer->GetHeight() != target->GetHeight())
        {
            RHI::FramebufferDesc desc;
            desc.renderPass = m_RenderPass;
            desc.colorTargets.push_back(target);
            desc.width = target->GetWidth();
            desc.height = target->GetHeight();
            m_Framebuffer = device.CreateFramebuffer(desc);
            if (!m_Framebuffer)
            {
                SetProblem("DEBUG_OVERLAY_INIT_FAILED", "フレームバッファを作成できない");
                return false;
            }
        }
        return true;
    }

    RHI::PipelinePtr DebugOverlayPass::PreparePipeline(const ViewRenderContext& context, bool bUnsignedInteger)
    {
        RHI::PipelinePtr& pipeline = bUnsignedInteger ? m_PipelineUint : m_Pipeline;
        if (pipeline)
        {
            return pipeline;
        }

        RHI::ShaderPtr& fragmentShader = bUnsignedInteger ? m_FragmentShaderUint : m_FragmentShader;
        bool& bShaderTried = bUnsignedInteger ? m_bFragmentShaderUintTried : m_bFragmentShaderTried;
        const char* shaderName = bUnsignedInteger ? "debug_overlay_uint.frag" : "debug_overlay.frag";
        if (!bShaderTried && context.ShaderMgr)
        {
            bShaderTried = true;
            fragmentShader = context.ShaderMgr->LoadShader(shaderName, RHI::ShaderStage::Pixel);
        }
        if (!fragmentShader)
        {
            SetProblem("DEBUG_OVERLAY_INIT_FAILED",
                       bUnsignedInteger ? "符号なし整数用のフラグメントシェーダーを用意できない"
                                        : "浮動小数用のフラグメントシェーダーを用意できない");
            return {};
        }

        // 選んだ値で全画面を上書きする。
        RHI::BlendAttachmentDesc blend;
        blend.blendEnable = false;

        RHI::GraphicsPipelineDesc pipelineDesc;
        pipelineDesc.vertexShader = m_VertexShader;
        pipelineDesc.pixelShader = fragmentShader;
        pipelineDesc.rasterState.cullMode = RHI::CullMode::None;
        pipelineDesc.depthStencilState.depthTestEnable = false;
        pipelineDesc.depthStencilState.depthWriteEnable = false;
        pipelineDesc.blendState.attachments.push_back(blend);
        pipelineDesc.descriptorSetLayouts.push_back(CreateDescriptorSetDesc());
        pipelineDesc.renderPass = m_RenderPass;
        pipeline = context.Device->CreateGraphicsPipeline(pipelineDesc);
        if (!pipeline)
        {
            SetProblem("DEBUG_OVERLAY_INIT_FAILED", "描画パイプラインを作成できない");
        }
        return pipeline;
    }

    void DebugOverlayPass::Execute(RenderGraphResources& resources, ViewRenderContext& context)
    {
        if (!m_PresentationColorHandle.IsValid() || !m_SourceHandle.IsValid())
        {
            return;
        }
        if (!context.Device || !context.FrameResources)
        {
            SetProblem("DEBUG_OVERLAY_INIT_FAILED", "デバイスかフレームの資源の持ち主が無い");
            return;
        }
        const RHI::TexturePtr target = resources.GetTexture(m_PresentationColorHandle);
        if (!target || target->GetWidth() == 0u || target->GetHeight() == 0u)
        {
            SetProblem("DEBUG_OVERLAY_TARGET_UNAVAILABLE", "描き先の実体が無いか大きさが 0");
            return;
        }
        if (!PrepareResources(*context.Device, target))
        {
            return;
        }

        const uint32_t width = target->GetWidth();
        const uint32_t height = target->GetHeight();
        RHI::Viewport viewport;
        viewport.width = static_cast<float>(width);
        viewport.height = static_cast<float>(height);
        const RHI::ScissorRect scissor{0, 0, static_cast<int32_t>(width), static_cast<int32_t>(height)};

        const RHI::TexturePtr source = resources.GetTexture(m_SourceHandle);
        const char* unsampleableReason = source ? FindUnsampleableReason(*source) : "テクスチャの実体が無い";
        if (unsampleableReason)
        {
            SetProblem("DEBUG_OVERLAY_UNSAMPLEABLE", unsampleableReason);
            // 描けない場合も添付を保存し、宣言した最終状態に戻す。
            context.EnqueueFullscreenPass(m_RenderPass, m_Framebuffer, viewport, scissor, nullptr, nullptr);
            return;
        }

        const bool bUnsignedInteger = RHI::GetFormatInfo(source->GetFormat()).bUnsignedInteger;
        const RHI::PipelinePtr pipeline = PreparePipeline(context, bUnsignedInteger);
        if (!pipeline)
        {
            context.EnqueueFullscreenPass(m_RenderPass, m_Framebuffer, viewport, scissor, nullptr, nullptr);
            return;
        }

        DebugOverlayGpuParams params;
        params.Params[0] = static_cast<float>(static_cast<uint32_t>(m_Selection.Mode));
        params.Params[1] = m_Selection.RangeMin;
        params.Params[2] = m_Selection.RangeMax;
        params.Params[3] = 0.0f;
        const auto constants = context.FrameResources->AllocateConstants(params);
        const auto descriptor = context.FrameResources->AllocateDescriptorSet(m_DescriptorSetLayout);
        if (!constants.IsValid() || !descriptor.IsValid())
        {
            SetProblem("DEBUG_OVERLAY_FRAME_RESOURCES_UNAVAILABLE", "定数または記述子セットを借りられない");
            context.EnqueueFullscreenPass(m_RenderPass, m_Framebuffer, viewport, scissor, nullptr, nullptr);
            return;
        }
        descriptor.Set->BindTexture(0, source);
        descriptor.Set->BindSampler(0, m_Sampler);
        descriptor.Set->BindConstantBuffer(1, constants.Buffer, constants.GetOffset32(), constants.GetSize32());
        descriptor.Set->Update();
        context.EnqueueFullscreenPass(m_RenderPass, m_Framebuffer, viewport, scissor, pipeline, descriptor.Set);
        m_Report.bDrawn = true;
    }

} // namespace NorvesLib::Core::Rendering

#endif // NORVES_ENABLE_STATS
