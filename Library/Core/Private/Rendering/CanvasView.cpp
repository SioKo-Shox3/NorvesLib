#include "Rendering/CanvasView.h"
#include "Rendering/DrawCommand.h"
#include "Rendering/FrameResourceOwner.h"
#include "Rendering/ParticleFlipbook.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"
#include "Rendering/RenderGraph/RenderGraph.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Rendering/RenderResources.h"
#include "Rendering/SceneRenderer.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/Viewport.h"
#include "Rendering/ViewRenderContext.h"
#include "Math/MatrixUtils.h"
#include "RHI/IBuffer.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/IDevice.h"
#include "RHI/ICommandList.h"
#include "RHI/IFramebuffer.h"
#include "RHI/IPipeline.h"
#include "RHI/IRenderPass.h"
#include "RHI/IShader.h"
#include "RHI/ITexture.h"
#include "Logging/LogMacros.h"
#include <algorithm>
#include <utility>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        constexpr uint32_t MaxRetainedBoardFrameResources = 8;
        constexpr uint32_t BoardPipelineVariantCount = 3;
        constexpr uint32_t BoardShaderKindCount = static_cast<uint32_t>(BoardShaderKind::Flipbook) + 1u;
        constexpr uint32_t CanvasLayerOpacityParamsSize = 16;

        struct SortedBoardEntry
        {
            const BoardProxy* Proxy = nullptr;
            uint64_t CanvasInsertionSequence = 0;
            uint32_t TransientOrdinal = 0;
            bool bTransient = false;
        };

        struct BoardBatchKey
        {
            TextureHandle Texture = TextureHandle::Invalid();
            BlendMode BlendModeProp = BlendMode::Translucent;
            uint32_t PipelineIndex = 0;
            BoardSampler Sampler = BoardSampler::Point;
            BoardShaderKind ShaderKind = BoardShaderKind::Standard;
            uint32_t FlipbookIndex = kInvalidParticleFlipbook;

            bool operator==(const BoardBatchKey &other) const
            {
                return Texture == other.Texture &&
                       BlendModeProp == other.BlendModeProp &&
                       PipelineIndex == other.PipelineIndex &&
                       Sampler == other.Sampler &&
                       ShaderKind == other.ShaderKind &&
                       FlipbookIndex == other.FlipbookIndex;
            }

            bool operator!=(const BoardBatchKey &other) const
            {
                return !(*this == other);
            }
        };

        struct CanvasLayerBuildState
        {
            uint32_t LayerPriority = 0;
            uint32_t FirstCommand = 0;
            uint32_t CommandCount = 0;
            bool bHasCommand = false;
        };

        struct CanvasLayerRenderState
        {
            RGTextureHandle TextureHandle;
        };

        struct CanvasLayerOpacityParams
        {
            float Opacity = 1.0f;
            float Padding[3] = {0.0f, 0.0f, 0.0f};
        };

        enum class CanvasBoardPassMode : uint8_t
        {
            CanvasClearAndDraw,
            CanvasClearOnly,
            InlineLayer,
            OwnRTLayer
        };

        uint32_t GetBoardBlendPipelineIndex(BlendMode blendMode)
        {
            switch (CanvasView::NormalizeBoardBlendMode(blendMode))
            {
            case BlendMode::Opaque:
                return 0;

            case BlendMode::Additive:
                return 2;

            case BlendMode::Translucent:
            default:
                return 1;
            }
        }

        BoardSampler NormalizeBoardSampler(BoardSampler sampler)
        {
            switch (sampler)
            {
            case BoardSampler::LinearClamp:
            case BoardSampler::LinearMipClamp:
                return sampler;
            default:
                return BoardSampler::Point;
            }
        }

        BoardShaderKind NormalizeBoardShaderKind(BoardShaderKind kind)
        {
            switch (kind)
            {
            case BoardShaderKind::RadialFill:
            case BoardShaderKind::CircleMask:
            case BoardShaderKind::Flipbook:
                return kind;
            default:
                return BoardShaderKind::Standard;
            }
        }

        // 板の描画コマンドの Draw.MaterialIndex は材質を引かないので、Canvas の板ではサンプラーと
        // シェーダーの種類を詰める。既定（Point・Standard）は 0 で変更の前と同じ値。
        uint32_t EncodeBoardDrawVariant(BoardSampler sampler, BoardShaderKind kind)
        {
            return static_cast<uint32_t>(sampler) | (static_cast<uint32_t>(kind) << 8u);
        }

        BoardSampler DecodeBoardDrawSampler(uint32_t variant)
        {
            return NormalizeBoardSampler(static_cast<BoardSampler>(variant & 0xffu));
        }

        BoardShaderKind DecodeBoardDrawShaderKind(uint32_t variant)
        {
            return NormalizeBoardShaderKind(static_cast<BoardShaderKind>((variant >> 8u) & 0xffu));
        }

        float NormalizeBoardFlipFlag(bool bFlip)
        {
            return bFlip ? 1.0f : 0.0f;
        }

        float ClampCanvasLayerOpacity(float opacity)
        {
            if (opacity < 0.0f)
            {
                return 0.0f;
            }

            if (opacity > 1.0f)
            {
                return 1.0f;
            }

            return opacity;
        }

        RHI::DescriptorSetDesc CreateBoardDescriptorSetDesc(BoardShaderKind shaderKind)
        {
            RHI::DescriptorSetDesc descriptorSetDesc;

            RHI::DescriptorBinding textureBinding;
            textureBinding.binding = 0;
            textureBinding.type = RHI::ResourceBindType::CombinedImageSampler;
            textureBinding.stages = RHI::ShaderStage::Pixel;
            descriptorSetDesc.bindings.push_back(textureBinding);

            if (shaderKind == BoardShaderKind::Flipbook)
            {
                textureBinding.binding = 1;
                descriptorSetDesc.bindings.push_back(textureBinding);

                RHI::DescriptorBinding paramsBinding;
                paramsBinding.binding = 2;
                paramsBinding.type = RHI::ResourceBindType::ConstantBuffer;
                paramsBinding.stages = RHI::ShaderStage::Pixel;
                descriptorSetDesc.bindings.push_back(paramsBinding);
            }

            RHI::DescriptorBinding instanceBinding;
            instanceBinding.binding = 7;
            instanceBinding.type = RHI::ResourceBindType::StructuredBuffer;
            instanceBinding.stages = RHI::ShaderStage::Vertex;
            descriptorSetDesc.bindings.push_back(instanceBinding);
            return descriptorSetDesc;
        }

        RHI::DescriptorSetDesc CreateCanvasLayerCompositeDescriptorSetDesc()
        {
            RHI::DescriptorSetDesc descriptorSetDesc;

            RHI::DescriptorBinding textureBinding;
            textureBinding.binding = 0;
            textureBinding.type = RHI::ResourceBindType::CombinedImageSampler;
            textureBinding.stages = RHI::ShaderStage::Pixel;
            descriptorSetDesc.bindings.push_back(textureBinding);

            RHI::DescriptorBinding opacityBinding;
            opacityBinding.binding = 1;
            opacityBinding.type = RHI::ResourceBindType::ConstantBuffer;
            opacityBinding.stages = RHI::ShaderStage::Pixel;
            descriptorSetDesc.bindings.push_back(opacityBinding);
            return descriptorSetDesc;
        }

        RHI::BlendAttachmentDesc CreatePremultipliedAlphaOverBlendAttachmentDesc()
        {
            RHI::BlendAttachmentDesc blendDesc;
            blendDesc.blendEnable = true;
            blendDesc.srcColorBlendFactor = RHI::BlendFactor::One;
            blendDesc.dstColorBlendFactor = RHI::BlendFactor::InvSrcAlpha;
            blendDesc.colorBlendOp = RHI::BlendOp::Add;
            blendDesc.srcAlphaBlendFactor = RHI::BlendFactor::One;
            blendDesc.dstAlphaBlendFactor = RHI::BlendFactor::InvSrcAlpha;
            blendDesc.alphaBlendOp = RHI::BlendOp::Add;
            blendDesc.colorWriteMask = RHI::ColorWriteMask::All;
            return blendDesc;
        }

        RHI::TexturePtr ResolveBoardTexture(const DrawCommand &command,
                                           ViewRenderContext &context,
                                           const RHI::TexturePtr &fallbackTexture)
        {
            if (command.Draw.Texture.IsValid() && context.Resources.Textures)
            {
                RHI::TexturePtr texture = context.Resources.Textures->GetRHITexturePtr(command.Draw.Texture);
                if (texture)
                {
                    return texture;
                }
            }

            return fallbackTexture;
        }

        void FillBoardInstanceData(const BoardProxy &proxy,
                                   BoardShaderKind shaderKind,
                                   const ViewportRenderPlan &viewportPlan,
                                   GPUSceneInstanceData &outData)
        {
            Math::MatrixUtils::CopyToShaderData(proxy.WorldTransform, outData.World);
            Math::MatrixUtils::CopyToShaderData(proxy.PreviousWorldTransform, outData.PreviousWorld);

            for (float &value : outData.NormalMatrix)
            {
                value = 0.0f;
            }

            outData.NormalMatrix[0] = proxy.SizePx.x;
            outData.NormalMatrix[1] = proxy.SizePx.y;
            outData.NormalMatrix[2] = proxy.Pivot.x;
            outData.NormalMatrix[3] = proxy.Pivot.y;
            outData.NormalMatrix[4] = NormalizeBoardFlipFlag(proxy.bFlipX);
            outData.NormalMatrix[5] = NormalizeBoardFlipFlag(proxy.bFlipY);

            // 連番画像はコマ全体を使い、板ごとの経過時間と寿命から読み取るコマを決める。
            const bool bFlipbook = shaderKind == BoardShaderKind::Flipbook;
            const Math::Vector4 fullRect(0.0f, 0.0f, 1.0f, 1.0f);
            const auto &uvRect = bFlipbook ? fullRect : proxy.UVRect;
            const auto params = bFlipbook ? Math::Vector4(proxy.FlipbookAge, proxy.FlipbookLifetime, 0.0f, 0.0f)
                                          : proxy.ShaderParams;
            outData.NormalMatrix[6] = uvRect.x;
            outData.NormalMatrix[7] = uvRect.y;
            outData.NormalMatrix[8] = uvRect.z;
            outData.NormalMatrix[9] = uvRect.w;
            // 板ごとの値を NormalMatrix[10..11] と CustomData[2..3] に格納する。
            // 頂点シェーダーは vec4(normalRows[2].zw, customData.zw) として読む。
            outData.NormalMatrix[10] = params.x;
            outData.NormalMatrix[11] = params.y;

            const BlendMode normalizedBlendMode = CanvasView::NormalizeBoardBlendMode(proxy.BlendModeProp);
            outData.ObjectColor[0] = proxy.Tint.x;
            outData.ObjectColor[1] = proxy.Tint.y;
            outData.ObjectColor[2] = proxy.Tint.z;
            outData.ObjectColor[3] = normalizedBlendMode == BlendMode::Opaque ? 1.0f : proxy.Tint.w;
            outData.CustomData[0] = viewportPlan.PixelRect.Width > 0.0f
                                        ? viewportPlan.PixelRect.Width
                                        : static_cast<float>(viewportPlan.RenderWidth);
            outData.CustomData[1] = viewportPlan.PixelRect.Height > 0.0f
                                        ? viewportPlan.PixelRect.Height
                                        : static_cast<float>(viewportPlan.RenderHeight);
            outData.CustomData[2] = params.z;
            outData.CustomData[3] = params.w;
            // Standard の board2d.frag は fragLocalUV を読まないため、従来の -1 を保つ。
            for (float &value : outData.ShadingParams)
            {
                value = -1.0f;
            }

            if (bFlipbook || shaderKind == BoardShaderKind::RadialFill || shaderKind == BoardShaderKind::CircleMask)
            {
                const auto &localRect = bFlipbook ? fullRect : proxy.LocalUVRect;
                outData.ShadingParams[0] = localRect.x;
                outData.ShadingParams[1] = localRect.y;
                outData.ShadingParams[2] = localRect.z;
                outData.ShadingParams[3] = localRect.w;
            }
        }

        BoardBatchKey MakeBoardBatchKey(const BoardProxy &proxy)
        {
            BoardBatchKey key;
            key.BlendModeProp = CanvasView::NormalizeBoardBlendMode(proxy.BlendModeProp);
            key.PipelineIndex = GetBoardBlendPipelineIndex(key.BlendModeProp);
            key.FlipbookIndex = proxy.FlipbookIndex;
            if (key.FlipbookIndex != kInvalidParticleFlipbook)
            {
                key.Sampler = BoardSampler::LinearMipClamp;
                key.ShaderKind = BoardShaderKind::Flipbook;
            }
            else
            {
                key.Texture = proxy.Texture;
                key.Sampler = NormalizeBoardSampler(proxy.Sampler);
                key.ShaderKind = proxy.ShaderKind == BoardShaderKind::Flipbook
                                     ? BoardShaderKind::Standard
                                     : NormalizeBoardShaderKind(proxy.ShaderKind);
            }
            return key;
        }

        DrawCommand MakeBoardDrawCommand(const BoardProxy &proxy,
                                         const BoardBatchKey &key,
                                         uint32_t firstInstance,
                                         uint32_t instanceCount)
        {
            DrawCommand command = DrawCommand::CreateDraw();
            command.Type = DrawCommandType::DrawInstanced;
            command.Draw.PayloadKind = DrawPayloadKind::Board;
            command.Draw.VertexOffset = 6;
            command.Draw.InstanceCount = instanceCount;
            command.Draw.FirstInstance = firstInstance;
            command.Draw.InstanceDataOffset = firstInstance;
            command.Draw.bInstanced = true;
            command.Draw.MaterialBlendMode = key.BlendModeProp;
            command.Draw.MaterialIndex = EncodeBoardDrawVariant(key.Sampler, key.ShaderKind);
            command.Draw.Texture = key.Texture;
            command.Draw.ParticleFlipbookIndex = key.FlipbookIndex;
            command.Draw.ObjectId = proxy.ObjectId;
            command.SortKey = proxy.SortKey;
            return command;
        }

        DrawCommandView ResolveSnapshotDrawCommands(ViewRenderContext &context, const CommandRange &range)
        {
            if (!context.SnapshotDrawCommandSource || range.IsEmpty())
            {
                return DrawCommandView{};
            }

            return DrawCommandView::FromRange(*context.SnapshotDrawCommandSource, range);
        }

        bool HasOwnRTComposite(const ViewportRenderPlan &viewportPlan)
        {
            for (const CanvasLayerCompositeSnapshot &snapshot : viewportPlan.CanvasLayerComposites)
            {
                if (snapshot.Mode == CanvasLayerCompositeMode::OwnRT && !snapshot.DrawCommandRange.IsEmpty())
                {
                    return true;
                }
            }

            return false;
        }
    } // namespace

    class CanvasBoardPass final : public IRenderGraphPass
    {
    public:
        CanvasBoardPass(CanvasView *owner, CanvasView::RetainedBoardFrameResources *retainedResources)
            : m_Owner(owner),
              m_RetainedResources(retainedResources)
        {
        }

        CanvasBoardPass(CanvasView *owner,
                        CanvasView::RetainedBoardFrameResources *retainedResources,
                        CanvasBoardPassMode mode)
            : m_Owner(owner),
              m_RetainedResources(retainedResources),
              m_Mode(mode)
        {
        }

        CanvasBoardPass(CanvasView *owner,
                        CanvasView::RetainedBoardFrameResources *retainedResources,
                        const CanvasLayerCompositeSnapshot &snapshot,
                        CanvasLayerRenderState *layerState)
            : m_Owner(owner),
              m_RetainedResources(retainedResources),
              m_Mode(snapshot.Mode == CanvasLayerCompositeMode::OwnRT
                         ? CanvasBoardPassMode::OwnRTLayer
                         : CanvasBoardPassMode::InlineLayer),
              m_LayerSnapshot(snapshot),
              m_LayerState(layerState)
        {
        }

        const char* GetName() const override
        {
            switch (m_Mode)
            {
            case CanvasBoardPassMode::CanvasClearOnly:
                return "CanvasClearPass";

            case CanvasBoardPassMode::InlineLayer:
                return "CanvasInlineLayerPass";

            case CanvasBoardPassMode::OwnRTLayer:
                return "CanvasOwnRTLayerPass";

            case CanvasBoardPassMode::CanvasClearAndDraw:
            default:
                break;
            }

            return "CanvasBoardPass";
        }

        bool WasCleared() const
        {
            return m_bCleared;
        }

        RHI::TexturePtr GetOutputTexture() const
        {
            return m_OutputTexture;
        }

        void Declare(RenderGraphBuilder& builder) override
        {
            const ViewRenderContext* context = builder.GetContext();
            const uint32_t width = std::max(1u, context ? context->GetActiveRenderWidth() : 1u);
            const uint32_t height = std::max(1u, context ? context->GetActiveRenderHeight() : 1u);

            if (m_Mode == CanvasBoardPassMode::CanvasClearAndDraw ||
                m_Mode == CanvasBoardPassMode::CanvasClearOnly)
            {
                m_OutputHandle = builder.WriteTextureAttachment(
                    RenderGraphResourceNames::CanvasColor,
                    RGTextureDesc::RenderTarget(width,
                                                height,
                                                RHI::Format::R16G16B16A16_FLOAT,
                                                "Canvas.Color"),
                    RGAttachmentKind::Color,
                    RHI::AttachmentLoadOp::Clear,
                    RHI::AttachmentStoreOp::Store,
                    RHI::ResourceState::RenderTarget,
                    RHI::ResourceState::ShaderResource);
                builder.ExportTexture(RenderGraphResourceNames::CanvasColor, m_OutputHandle);
            }
            else if (m_Mode == CanvasBoardPassMode::InlineLayer)
            {
                builder.TryLoadStoreColorAttachment(RenderGraphResourceNames::CanvasColor,
                                                    m_OutputHandle,
                                                    RHI::AttachmentLoadOp::Load,
                                                    RHI::AttachmentStoreOp::Store,
                                                    RHI::ResourceState::RenderTarget,
                                                    RHI::ResourceState::ShaderResource);
                builder.ExportTexture(RenderGraphResourceNames::CanvasColor, m_OutputHandle);
            }
            else
            {
                m_OutputHandle = builder.CreateTextureHandle(
                    RGTextureDesc::RenderTarget(width,
                                                height,
                                                RHI::Format::R16G16B16A16_FLOAT,
                                                "Canvas.LayerRT"));
                builder.UseAttachment(m_OutputHandle.ToResourceHandle(),
                                      RGAttachmentKind::Color,
                                      RGAttachmentMutability::Write,
                                      RHI::AttachmentLoadOp::Clear,
                                      RHI::AttachmentStoreOp::Store,
                                      RHI::ResourceState::RenderTarget,
                                      RHI::ResourceState::ShaderResource);
                if (m_LayerState)
                {
                    m_LayerState->TextureHandle = m_OutputHandle;
                }
            }
            builder.PreserveInsertionOrder();
        }

        void Execute(RenderGraphResources& resources, ViewRenderContext& context) override
        {
            m_bCleared = false;
            m_OutputTexture.reset();

            RHI::TexturePtr outputTexture = resources.GetTexture(m_OutputHandle);
            if (!outputTexture || !context.Device || !context.CommandList)
            {
                return;
            }

            if (m_Owner && !m_Owner->EnsureBoardSharedResources(context.Device))
            {
                return;
            }

            const bool bClearAttachment = m_Mode == CanvasBoardPassMode::CanvasClearAndDraw ||
                                          m_Mode == CanvasBoardPassMode::CanvasClearOnly ||
                                          m_Mode == CanvasBoardPassMode::OwnRTLayer;

            RHI::RenderPassDesc renderPassDesc;
            RHI::AttachmentDesc colorAttachment;
            colorAttachment.format = outputTexture->GetFormat();
            colorAttachment.isDepthStencil = false;
            colorAttachment.clear = bClearAttachment;
            colorAttachment.clearColor[0] = 0.0f;
            colorAttachment.clearColor[1] = 0.0f;
            colorAttachment.clearColor[2] = 0.0f;
            colorAttachment.clearColor[3] = 0.0f;
            colorAttachment.loadOp = bClearAttachment ? RHI::AttachmentLoadOp::Clear : RHI::AttachmentLoadOp::Load;
            colorAttachment.storeOp = RHI::AttachmentStoreOp::Store;
            colorAttachment.initialState = RHI::ResourceState::RenderTarget;
            colorAttachment.finalState = RHI::ResourceState::ShaderResource;
            renderPassDesc.colorAttachments.push_back(colorAttachment);
            renderPassDesc.hasDepthStencil = false;

            RHI::RenderPassPtr renderPass = context.Device->CreateRenderPass(renderPassDesc);
            if (!renderPass)
            {
                NORVES_LOG_ERROR("CanvasView", "Failed to create canvas clear render pass");
                return;
            }

            RHI::FramebufferDesc framebufferDesc;
            framebufferDesc.renderPass = renderPass;
            framebufferDesc.colorTargets.push_back(outputTexture);
            framebufferDesc.width = outputTexture->GetWidth();
            framebufferDesc.height = outputTexture->GetHeight();

            RHI::FramebufferPtr framebuffer = context.Device->CreateFramebuffer(framebufferDesc);
            if (!framebuffer)
            {
                NORVES_LOG_ERROR("CanvasView", "Failed to create canvas clear framebuffer");
                return;
            }

            if (m_RetainedResources)
            {
                if (m_Mode != CanvasBoardPassMode::OwnRTLayer)
                {
                    m_RetainedResources->OutputTexture = outputTexture;
                }
                CanvasView::AddRetainedTexture(*m_RetainedResources, outputTexture);
                CanvasView::AddRetainedTexture(*m_RetainedResources, m_Owner ? m_Owner->m_BoardFallbackWhiteTexture : nullptr);
                CanvasView::AddRetainedRenderPass(*m_RetainedResources, renderPass);
                CanvasView::AddRetainedFramebuffer(*m_RetainedResources, framebuffer);
                CanvasView::AddRetainedSampler(*m_RetainedResources, m_Owner ? m_Owner->m_BoardPointClampSampler : nullptr);
                CanvasView::AddRetainedSampler(*m_RetainedResources, m_Owner ? m_Owner->m_BoardLinearClampSampler : nullptr);
                CanvasView::AddRetainedSampler(*m_RetainedResources, m_Owner ? m_Owner->m_BoardLinearMipClampSampler : nullptr);
            }

            context.CommandList->BeginRenderPass(renderPass, framebuffer);
            context.CommandList->SetViewport(context.GetActiveLocalViewport());
            context.CommandList->SetScissor(context.GetActiveLocalScissor());
            if (m_RetainedResources)
            {
                DrawCommandView boardCommands;
                if (m_Mode == CanvasBoardPassMode::CanvasClearAndDraw)
                {
                    boardCommands = context.GetActiveDrawCommands();
                }
                else if (m_Mode == CanvasBoardPassMode::InlineLayer ||
                         m_Mode == CanvasBoardPassMode::OwnRTLayer)
                {
                    boardCommands = ResolveSnapshotDrawCommands(context, m_LayerSnapshot.DrawCommandRange);
                }

                RecordBoardDrawCommands(renderPass,
                                        context,
                                        *m_RetainedResources,
                                        boardCommands);
            }
            context.CommandList->EndRenderPass();

            m_OutputTexture = outputTexture;
            m_bCleared = true;
        }

    private:
        struct BoardBindings
        {
            RHI::TexturePtr Texture;
            RHI::TexturePtr MotionTexture;
            RHI::BufferPtr FlipbookBuffer;
            uint32_t FlipbookOffset = 0;
        };

        bool PrepareBoardFlipbook(uint32_t index, ViewRenderContext &context,
                                  CanvasView::RetainedBoardFrameResources &retainedResources,
                                  BoardBindings &bindings)
        {
            if (!context.SnapshotScene || !context.Resources.Textures)
            {
                return false;
            }
            const auto &flipbooks = context.SnapshotScene->GpuParticles.Flipbooks;
            if (index >= flipbooks.size() || flipbooks[index].State != ParticleFlipbookState::Ready ||
                !flipbooks[index].Texture.IsValid())
            {
                return false;
            }

            ParticleFlipbookFrame frame = flipbooks[index];
            bindings.Texture = context.Resources.Textures->GetRHITexturePtr(frame.Texture);
            if (!bindings.Texture)
            {
                return false;
            }

            if (frame.Interpolation == ParticleFlipbookInterpolation::Motion)
            {
                if (frame.MotionTexture.IsValid())
                {
                    bindings.MotionTexture = context.Resources.Textures->GetRHITexturePtr(frame.MotionTexture);
                }
                if (!bindings.MotionTexture)
                {
                    // 同じ写しを読むほかの描画に影響しないよう、この命令の分だけ補間方式を変える。
                    frame.Interpolation = ParticleFlipbookInterpolation::Blend;
                }
            }
            if (!bindings.MotionTexture)
            {
                bindings.MotionTexture = m_Owner->m_BoardFallbackWhiteTexture;
            }

            const auto params = BuildParticleFlipbookGpuParams(frame, MakeDisplayParticleFlipbookLighting());
            if (params.Grid[2] == 0u)
            {
                return false;
            }
            if (context.FrameResources)
            {
                const auto allocation = context.FrameResources->AllocateConstants(params);
                if (!allocation.IsValid())
                {
                    return false;
                }
                bindings.FlipbookBuffer = allocation.Buffer;
                bindings.FlipbookOffset = allocation.GetOffset32();
            }
            else
            {
                bindings.FlipbookBuffer = context.Device->CreateBuffer(
                    RHI::BufferDesc(sizeof(params), RHI::ResourceUsage::ConstantBuffer, true, "CanvasBoardFlipbookParams"));
                if (!bindings.FlipbookBuffer)
                {
                    return false;
                }
                bindings.FlipbookBuffer->Update(&params, sizeof(params), 0u);
                CanvasView::AddRetainedConstantBuffer(retainedResources, bindings.FlipbookBuffer);
            }
            return true;
        }

        // 板 1 枚の記述子セットを用意する。フレームの持ち主がいればこの描画の分を借りる（借りたフレームの回収まで
        // 使えるので保持は要らない）。持ち主の無い文脈では使い回さないセットを作り、保持の組に入れて持つ
        RHI::DescriptorSetPtr CreateBoardDescriptorSet(ViewRenderContext& context,
                                                       CanvasView::RetainedBoardFrameResources &retainedResources,
                                                       BoardShaderKind shaderKind,
                                                       const BoardBindings &bindings,
                                                       const RHI::SamplerPtr &sampler)
        {
            if (!context.Device ||
                !context.InstanceDataBuffer ||
                !bindings.Texture ||
                !sampler)
            {
                return nullptr;
            }

            RHI::DescriptorSetPtr descriptorSet;
            if (FrameResourceLane* frameResources = context.FrameResources)
            {
                const bool bFlipbook = shaderKind == BoardShaderKind::Flipbook;
                auto &layout = bFlipbook ? m_Owner->m_BoardFlipbookDescriptorSetLayout
                                         : m_Owner->m_BoardDescriptorSetLayout;
                if (bFlipbook && !layout)
                {
                    layout = context.Device->GetOrCreateDescriptorSetLayout(CreateBoardDescriptorSetDesc(shaderKind));
                }
                if (layout)
                {
                    descriptorSet = frameResources->AllocateDescriptorSet(layout).Set;
                }
            }
            else
            {
                descriptorSet = context.Device->CreateDescriptorSet(CreateBoardDescriptorSetDesc(shaderKind));
                if (descriptorSet)
                {
                    retainedResources.DescriptorSets.push_back(descriptorSet);
                }
            }
            if (!descriptorSet)
            {
                NORVES_LOG_ERROR("CanvasView", "板の記述子セットを用意できません");
                return nullptr;
            }

            descriptorSet->BindTexture(0, bindings.Texture);
            descriptorSet->BindSampler(0, sampler);
            if (shaderKind == BoardShaderKind::Flipbook)
            {
                descriptorSet->BindTexture(1, bindings.MotionTexture);
                descriptorSet->BindSampler(1, sampler);
                descriptorSet->BindConstantBuffer(2, bindings.FlipbookBuffer, bindings.FlipbookOffset,
                                                  sizeof(GpuParticleFlipbookParams));
            }
            descriptorSet->BindStorageBuffer(7,
                                             context.InstanceDataBuffer,
                                             0,
                                             static_cast<uint32_t>(context.InstanceDataBuffer->GetSize()));
            descriptorSet->Update();
            return descriptorSet;
        }

        struct BoardPipelineTable
        {
            RHI::ShaderPtr VertexShader;
            RHI::ShaderPtr PixelShaders[BoardShaderKindCount];
            bool bVertexShaderRequested = false;
            bool bPixelShaderRequested[BoardShaderKindCount] = {};
            RHI::PipelinePtr Pipelines[BoardPipelineVariantCount][BoardShaderKindCount];
            bool bFailed[BoardPipelineVariantCount][BoardShaderKindCount] = {};
        };

        RHI::PipelinePtr GetOrCreateBoardPipeline(BoardPipelineTable &table,
                                                  const RHI::RenderPassPtr &renderPass,
                                                  ViewRenderContext &context,
                                                  CanvasView::RetainedBoardFrameResources &retainedResources,
                                                  uint32_t blendIndex,
                                                  BoardShaderKind shaderKind)
        {
            const uint32_t shaderIndex = static_cast<uint32_t>(shaderKind);
            RHI::PipelinePtr &pipeline = table.Pipelines[blendIndex][shaderIndex];
            bool &failed = table.bFailed[blendIndex][shaderIndex];
            if (pipeline || failed)
            {
                return pipeline;
            }

            constexpr const char *pixelShaderFiles[BoardShaderKindCount] =
            {
                "board2d.frag", "board2d_ring.frag", "board2d_circle.frag", "board2d_flipbook.frag"
            };
            constexpr BlendMode boardBlendModes[BoardPipelineVariantCount] =
            {
                BlendMode::Opaque,
                BlendMode::Translucent,
                BlendMode::Additive
            };

            if (!table.bVertexShaderRequested)
            {
                table.bVertexShaderRequested = true;
                table.VertexShader = context.ShaderMgr->LoadShader("board2d.vert", RHI::ShaderStage::Vertex);
            }
            if (!table.bPixelShaderRequested[shaderIndex])
            {
                table.bPixelShaderRequested[shaderIndex] = true;
                table.PixelShaders[shaderIndex] = context.ShaderMgr->LoadShader(pixelShaderFiles[shaderIndex], RHI::ShaderStage::Pixel);
            }

            if (table.VertexShader && table.PixelShaders[shaderIndex])
            {
                RHI::GraphicsPipelineDesc pipelineDesc;
                pipelineDesc.vertexShader = table.VertexShader;
                pipelineDesc.pixelShader = table.PixelShaders[shaderIndex];
                pipelineDesc.primitiveTopology = RHI::PrimitiveTopology::TriangleList;
                pipelineDesc.rasterState.polygonMode = RHI::PolygonMode::Fill;
                pipelineDesc.rasterState.cullMode = RHI::CullMode::None;
                pipelineDesc.rasterState.frontFace = RHI::FrontFace::CounterClockwise;
                pipelineDesc.rasterState.lineWidth = 1.0f;
                pipelineDesc.depthStencilState.depthTestEnable = false;
                pipelineDesc.depthStencilState.depthWriteEnable = false;
                pipelineDesc.renderPass = renderPass;
                pipelineDesc.descriptorSetLayouts.push_back(CreateBoardDescriptorSetDesc(shaderKind));
                pipelineDesc.blendState.attachments.push_back(
                    CanvasView::CreateBoardBlendAttachmentDesc(boardBlendModes[blendIndex], shaderKind));
                pipeline = context.Device->CreateGraphicsPipeline(pipelineDesc);
            }
            if (!pipeline)
            {
                failed = true;
                NORVES_LOG_ERROR("CanvasView", "板のパイプラインを作成できません（ブレンド番号 %u、シェーダー %s）",
                                 blendIndex, pixelShaderFiles[shaderIndex]);
                return nullptr;
            }

            retainedResources.Pipelines.push_back(pipeline);
            return pipeline;
        }

        void RecordBoardDrawCommands(RHI::RenderPassPtr renderPass,
                                     ViewRenderContext& context,
                                     CanvasView::RetainedBoardFrameResources &retainedResources,
                                     DrawCommandView boardCommands)
        {
            if (boardCommands.empty() || !renderPass || !context.Device || !context.ShaderMgr ||
                !context.Renderer || !m_Owner || !m_Owner->m_BoardFallbackWhiteTexture ||
                !m_Owner->m_BoardPointClampSampler || !m_Owner->m_BoardLinearClampSampler ||
                !m_Owner->m_BoardLinearMipClampSampler)
            {
                return;
            }

            // パイプラインは描画パスに結び付くので、この記録の中だけで共有する。
            BoardPipelineTable table;
            Container::VariableArray<DrawCommand> executableCommands;
            executableCommands.reserve(boardCommands.size());
            for (const DrawCommand &command : boardCommands)
            {
                const uint32_t variant = command.Draw.MaterialIndex;
                const uint32_t blendIndex = GetBoardBlendPipelineIndex(command.Draw.MaterialBlendMode);
                const BoardShaderKind shaderKind = DecodeBoardDrawShaderKind(variant);
                const RHI::PipelinePtr pipeline = GetOrCreateBoardPipeline(table, renderPass, context, retainedResources,
                                                                           blendIndex, shaderKind);
                if (!pipeline)
                {
                    continue;
                }
                const RHI::SamplerPtr sampler = m_Owner->GetBoardSampler(DecodeBoardDrawSampler(variant));
                BoardBindings bindings;
                if (shaderKind == BoardShaderKind::Flipbook)
                {
                    if (!PrepareBoardFlipbook(command.Draw.ParticleFlipbookIndex, context, retainedResources, bindings))
                    {
                        continue;
                    }
                }
                else
                {
                    bindings.Texture = ResolveBoardTexture(command, context, m_Owner->m_BoardFallbackWhiteTexture);
                }
                RHI::DescriptorSetPtr descriptorSet =
                    CreateBoardDescriptorSet(context, retainedResources, shaderKind, bindings, sampler);
                if (!descriptorSet)
                {
                    if (shaderKind == BoardShaderKind::Flipbook)
                    {
                        continue;
                    }
                    return;
                }

                DrawCommand executableCommand = command;
                executableCommand.Pipeline = pipeline;
                executableCommand.DescriptorSet = descriptorSet;
                executableCommand.DescriptorSetSlot = 0;
                retainedResources.BoundTextures.push_back(bindings.Texture);
                if (bindings.MotionTexture)
                {
                    retainedResources.BoundTextures.push_back(bindings.MotionTexture);
                }
                executableCommands.push_back(executableCommand);
            }

            context.Renderer->ExecuteDrawCommands(executableCommands, context.CommandList);
        }

        CanvasView *m_Owner = nullptr;
        CanvasView::RetainedBoardFrameResources *m_RetainedResources = nullptr;
        CanvasBoardPassMode m_Mode = CanvasBoardPassMode::CanvasClearAndDraw;
        CanvasLayerCompositeSnapshot m_LayerSnapshot;
        CanvasLayerRenderState *m_LayerState = nullptr;
        RGTextureHandle m_OutputHandle;
        RHI::TexturePtr m_OutputTexture;
        bool m_bCleared = false;
    };

    class CanvasLayerCompositePass final : public IRenderGraphPass
    {
    public:
        CanvasLayerCompositePass(CanvasView *owner,
                                 CanvasView::RetainedBoardFrameResources *retainedResources,
                                 const CanvasLayerCompositeSnapshot &snapshot,
                                 CanvasLayerRenderState *layerState)
            : m_Owner(owner),
              m_RetainedResources(retainedResources),
              m_LayerSnapshot(snapshot),
              m_LayerState(layerState)
        {
        }

        const char* GetName() const override
        {
            return "CanvasLayerCompositePass";
        }

        void Declare(RenderGraphBuilder& builder) override
        {
            if (!m_LayerState || !m_LayerState->TextureHandle.IsValid())
            {
                return;
            }

            builder.Read(m_LayerState->TextureHandle.ToResourceHandle(), RHI::ResourceState::ShaderResource);
            builder.TryLoadStoreColorAttachment(RenderGraphResourceNames::CanvasColor,
                                                m_CanvasHandle,
                                                RHI::AttachmentLoadOp::Load,
                                                RHI::AttachmentStoreOp::Store,
                                                RHI::ResourceState::RenderTarget,
                                                RHI::ResourceState::ShaderResource);
            builder.ExportTexture(RenderGraphResourceNames::CanvasColor, m_CanvasHandle);
            builder.PreserveInsertionOrder();
        }

        void Execute(RenderGraphResources& resources, ViewRenderContext& context) override
        {
            if (!m_Owner || !m_RetainedResources || !m_LayerState ||
                !m_LayerState->TextureHandle.IsValid() ||
                !m_CanvasHandle.IsValid() ||
                !context.Device || !context.CommandList)
            {
                return;
            }

            if (!m_Owner->EnsureBoardSharedResources(context.Device))
            {
                return;
            }

            RHI::TexturePtr layerTexture = resources.GetTexture(m_LayerState->TextureHandle);
            RHI::TexturePtr canvasTexture = resources.GetTexture(m_CanvasHandle);
            if (!layerTexture || !canvasTexture)
            {
                return;
            }

            RHI::RenderPassDesc renderPassDesc;
            RHI::AttachmentDesc colorAttachment;
            colorAttachment.format = canvasTexture->GetFormat();
            colorAttachment.isDepthStencil = false;
            colorAttachment.clear = false;
            colorAttachment.loadOp = RHI::AttachmentLoadOp::Load;
            colorAttachment.storeOp = RHI::AttachmentStoreOp::Store;
            colorAttachment.initialState = RHI::ResourceState::RenderTarget;
            colorAttachment.finalState = RHI::ResourceState::ShaderResource;
            renderPassDesc.colorAttachments.push_back(colorAttachment);
            renderPassDesc.hasDepthStencil = false;

            RHI::RenderPassPtr renderPass = context.Device->CreateRenderPass(renderPassDesc);
            if (!renderPass)
            {
                NORVES_LOG_ERROR("CanvasView", "Failed to create canvas layer composite render pass");
                return;
            }

            RHI::FramebufferDesc framebufferDesc;
            framebufferDesc.renderPass = renderPass;
            framebufferDesc.colorTargets.push_back(canvasTexture);
            framebufferDesc.width = canvasTexture->GetWidth();
            framebufferDesc.height = canvasTexture->GetHeight();

            RHI::FramebufferPtr framebuffer = context.Device->CreateFramebuffer(framebufferDesc);
            if (!framebuffer)
            {
                NORVES_LOG_ERROR("CanvasView", "Failed to create canvas layer composite framebuffer");
                return;
            }

            RHI::PipelinePtr pipeline = CreateCompositePipeline(renderPass, context);
            RHI::DescriptorSetPtr descriptorSet = CreateCompositeDescriptorSet(context, layerTexture);
            if (!pipeline || !descriptorSet)
            {
                return;
            }

            m_RetainedResources->OutputTexture = canvasTexture;
            CanvasView::AddRetainedTexture(*m_RetainedResources, canvasTexture);
            CanvasView::AddRetainedTexture(*m_RetainedResources, layerTexture);
            CanvasView::AddRetainedTexture(*m_RetainedResources, m_Owner->m_BoardFallbackWhiteTexture);
            CanvasView::AddRetainedRenderPass(*m_RetainedResources, renderPass);
            CanvasView::AddRetainedFramebuffer(*m_RetainedResources, framebuffer);
            CanvasView::AddRetainedSampler(*m_RetainedResources, m_Owner->m_BoardPointClampSampler);
            m_RetainedResources->Pipelines.push_back(pipeline);
            m_RetainedResources->BoundTextures.push_back(layerTexture);

            context.CommandList->BeginRenderPass(renderPass, framebuffer);
            context.CommandList->SetViewport(context.GetActiveLocalViewport());
            context.CommandList->SetScissor(context.GetActiveLocalScissor());
            context.CommandList->SetPipeline(pipeline);
            context.CommandList->SetDescriptorSet(descriptorSet, 0);
            context.CommandList->Draw(3u, 0u);
            context.CommandList->EndRenderPass();
        }

    private:
        RHI::PipelinePtr CreateCompositePipeline(RHI::RenderPassPtr renderPass, ViewRenderContext& context)
        {
            if (!renderPass || !context.Device || !context.ShaderMgr)
            {
                return nullptr;
            }

            RHI::ShaderPtr vertexShader = context.ShaderMgr->LoadShader("fullscreen.vert", RHI::ShaderStage::Vertex);
            RHI::ShaderPtr pixelShader = context.ShaderMgr->LoadShader("canvas_layer_opacity.frag",
                                                                       RHI::ShaderStage::Pixel);
            if (!vertexShader || !pixelShader)
            {
                return nullptr;
            }

            RHI::GraphicsPipelineDesc pipelineDesc;
            pipelineDesc.vertexShader = vertexShader;
            pipelineDesc.pixelShader = pixelShader;
            pipelineDesc.primitiveTopology = RHI::PrimitiveTopology::TriangleList;
            pipelineDesc.rasterState.polygonMode = RHI::PolygonMode::Fill;
            pipelineDesc.rasterState.cullMode = RHI::CullMode::None;
            pipelineDesc.rasterState.frontFace = RHI::FrontFace::CounterClockwise;
            pipelineDesc.rasterState.lineWidth = 1.0f;
            pipelineDesc.depthStencilState.depthTestEnable = false;
            pipelineDesc.depthStencilState.depthWriteEnable = false;
            pipelineDesc.renderPass = renderPass;
            pipelineDesc.descriptorSetLayouts.push_back(CreateCanvasLayerCompositeDescriptorSetDesc());
            pipelineDesc.blendState.attachments.push_back(CreatePremultipliedAlphaOverBlendAttachmentDesc());
            return context.Device->CreateGraphicsPipeline(pipelineDesc);
        }

        // 層の合成の不透明度の定数と記述子セットを用意する。フレームの持ち主がいればこの合成の分を借りる（借りたフレームの
        // 回収まで使えるので保持は要らない）。持ち主の無い文脈では使い回さない定数とセットを作り、保持の組に入れて持つ
        RHI::DescriptorSetPtr CreateCompositeDescriptorSet(ViewRenderContext& context,
                                                          const RHI::TexturePtr &layerTexture)
        {
            if (!context.Device || !layerTexture || !m_Owner->m_BoardPointClampSampler)
            {
                return nullptr;
            }

            CanvasLayerOpacityParams params;
            params.Opacity = ClampCanvasLayerOpacity(m_LayerSnapshot.Opacity);
            static_assert(sizeof(CanvasLayerOpacityParams) == CanvasLayerOpacityParamsSize,
                          "層の不透明度の定数の大きさがシェーダの UBO と合わない");

            RHI::BufferPtr opacityBuffer;
            uint32_t opacityOffset = 0u;
            RHI::DescriptorSetPtr descriptorSet;
            if (FrameResourceLane* frameResources = context.FrameResources)
            {
                const FrameUploadAllocation opacityAllocation = frameResources->AllocateConstants(params);
                if (opacityAllocation.IsValid())
                {
                    opacityBuffer = opacityAllocation.Buffer;
                    opacityOffset = opacityAllocation.GetOffset32();
                }
                if (m_Owner->m_LayerCompositeDescriptorSetLayout)
                {
                    descriptorSet =
                        frameResources->AllocateDescriptorSet(m_Owner->m_LayerCompositeDescriptorSetLayout).Set;
                }
            }
            else
            {
                opacityBuffer = context.Device->CreateBuffer(
                    RHI::BufferDesc(CanvasLayerOpacityParamsSize,
                                    RHI::ResourceUsage::ConstantBuffer,
                                    true,
                                    "CanvasLayerOpacityParams"));
                if (opacityBuffer)
                {
                    opacityBuffer->Update(&params, CanvasLayerOpacityParamsSize, 0u);
                    CanvasView::AddRetainedConstantBuffer(*m_RetainedResources, opacityBuffer);
                }
                descriptorSet = context.Device->CreateDescriptorSet(CreateCanvasLayerCompositeDescriptorSetDesc());
                if (descriptorSet)
                {
                    m_RetainedResources->DescriptorSets.push_back(descriptorSet);
                }
            }
            if (!opacityBuffer || !descriptorSet)
            {
                NORVES_LOG_ERROR("CanvasView", "層の合成の定数か記述子セットを用意できないため、このフレームはこの層を合成しません");
                return nullptr;
            }

            descriptorSet->BindTexture(0, layerTexture);
            descriptorSet->BindSampler(0, m_Owner->m_BoardPointClampSampler);
            descriptorSet->BindConstantBuffer(1, opacityBuffer, opacityOffset, CanvasLayerOpacityParamsSize);
            descriptorSet->Update();
            return descriptorSet;
        }

        CanvasView *m_Owner = nullptr;
        CanvasView::RetainedBoardFrameResources *m_RetainedResources = nullptr;
        CanvasLayerCompositeSnapshot m_LayerSnapshot;
        CanvasLayerRenderState *m_LayerState = nullptr;
        RGTextureHandle m_CanvasHandle;
    };

    CanvasView::CanvasView() = default;

    CanvasView::~CanvasView()
    {
        ReleaseRetainedBoardFrameResources();
    }

    BlendMode CanvasView::NormalizeBoardBlendMode(BlendMode blendMode)
    {
        switch (blendMode)
        {
        case BlendMode::Opaque:
        case BlendMode::Translucent:
        case BlendMode::Additive:
            return blendMode;

        case BlendMode::Masked:
        case BlendMode::Modulate:
        default:
            return BlendMode::Translucent;
        }
    }

    RHI::BlendAttachmentDesc CanvasView::CreateBoardBlendAttachmentDesc(BlendMode blendMode)
    {
        RHI::BlendAttachmentDesc blendDesc;
        blendDesc.colorWriteMask = RHI::ColorWriteMask::All;

        switch (NormalizeBoardBlendMode(blendMode))
        {
        case BlendMode::Opaque:
            blendDesc.blendEnable = false;
            break;

        case BlendMode::Additive:
            blendDesc.blendEnable = true;
            blendDesc.srcColorBlendFactor = RHI::BlendFactor::One;
            blendDesc.dstColorBlendFactor = RHI::BlendFactor::One;
            blendDesc.colorBlendOp = RHI::BlendOp::Add;
            blendDesc.srcAlphaBlendFactor = RHI::BlendFactor::Zero;
            blendDesc.dstAlphaBlendFactor = RHI::BlendFactor::One;
            blendDesc.alphaBlendOp = RHI::BlendOp::Add;
            break;

        case BlendMode::Translucent:
        default:
            blendDesc.blendEnable = true;
            blendDesc.srcColorBlendFactor = RHI::BlendFactor::One;
            blendDesc.dstColorBlendFactor = RHI::BlendFactor::InvSrcAlpha;
            blendDesc.colorBlendOp = RHI::BlendOp::Add;
            blendDesc.srcAlphaBlendFactor = RHI::BlendFactor::One;
            blendDesc.dstAlphaBlendFactor = RHI::BlendFactor::InvSrcAlpha;
            blendDesc.alphaBlendOp = RHI::BlendOp::Add;
            break;
        }

        return blendDesc;
    }

    RHI::BlendAttachmentDesc CanvasView::CreateBoardBlendAttachmentDesc(BlendMode blendMode, BoardShaderKind shaderKind)
    {
        if (NormalizeBoardShaderKind(shaderKind) != BoardShaderKind::Standard && NormalizeBoardBlendMode(blendMode) == BlendMode::Opaque)
        {
            return CreateBoardBlendAttachmentDesc(BlendMode::Translucent);
        }
        return CreateBoardBlendAttachmentDesc(blendMode);
    }

    bool CanvasView::Initialize(const ViewSettings& settings)
    {
        ViewSettings canvasSettings = settings;
        canvasSettings.Type = ViewType::UI;
        canvasSettings.bClearColor = true;
        canvasSettings.ClearColor[0] = 0.0f;
        canvasSettings.ClearColor[1] = 0.0f;
        canvasSettings.ClearColor[2] = 0.0f;
        canvasSettings.ClearColor[3] = 0.0f;
        canvasSettings.bClearDepth = false;
        if (!View::Initialize(canvasSettings))
        {
            return false;
        }

        auto viewport = Container::MakeShared<Viewport>();
        ViewportSettings viewportSettings;
        viewportSettings.X = 0.0f;
        viewportSettings.Y = 0.0f;
        viewportSettings.Width = 1.0f;
        viewportSettings.Height = 1.0f;
        viewportSettings.MinDepth = 0.0f;
        viewportSettings.MaxDepth = 1.0f;
        if (!viewport->Initialize(viewportSettings))
        {
            View::Shutdown();
            return false;
        }

        viewport->SetEnabled(true);
        AddViewport(viewport);
        return true;
    }

    void CanvasView::Shutdown()
    {
        ReleaseRetainedBoardFrameResources();
        ClearBoardDrawCommands();
        m_BoardProxies.clear();
        m_BoardProxyIndex.clear();
        m_BoardInsertionSequenceByComponentId.clear();
        m_LayerCompositeConfigs.clear();
        m_NextBoardInsertionSequence = 0;
        m_BoardFallbackWhiteTexture.reset();
        m_BoardPointClampSampler.reset();
        m_BoardLinearClampSampler.reset();
        m_BoardLinearMipClampSampler.reset();
        m_BoardFlipbookDescriptorSetLayout.reset();
        View::Shutdown();
    }

    void CanvasView::SetLayerCompositeMode(uint32_t layerPriority, CanvasLayerCompositeMode mode)
    {
        CanvasLayerCompositeConfig config = GetLayerCompositeConfig(layerPriority);
        config.Mode = mode;
        if (config.Mode == CanvasLayerCompositeMode::Inline && config.Opacity == 1.0f)
        {
            m_LayerCompositeConfigs.erase(layerPriority);
            return;
        }

        m_LayerCompositeConfigs[layerPriority] = config;
    }

    CanvasLayerCompositeMode CanvasView::GetLayerCompositeMode(uint32_t layerPriority) const
    {
        return GetLayerCompositeConfig(layerPriority).Mode;
    }

    void CanvasView::SetLayerOpacity(uint32_t layerPriority, float opacity)
    {
        CanvasLayerCompositeConfig config = GetLayerCompositeConfig(layerPriority);
        config.Opacity = ClampCanvasLayerOpacity(opacity);
        if (config.Mode == CanvasLayerCompositeMode::Inline && config.Opacity == 1.0f)
        {
            m_LayerCompositeConfigs.erase(layerPriority);
            return;
        }

        m_LayerCompositeConfigs[layerPriority] = config;
    }

    float CanvasView::GetLayerOpacity(uint32_t layerPriority) const
    {
        return GetLayerCompositeConfig(layerPriority).Opacity;
    }

    CanvasView::CanvasLayerCompositeConfig CanvasView::GetLayerCompositeConfig(uint32_t layerPriority) const
    {
        auto configIt = m_LayerCompositeConfigs.find(layerPriority);
        if (configIt != m_LayerCompositeConfigs.end())
        {
            return configIt->second;
        }

        return CanvasLayerCompositeConfig{};
    }

    void CanvasView::UpdateBoardProxy(uint64_t componentId, const BoardProxy &proxy)
    {
        if (componentId == 0 || !proxy.IsValid())
        {
            RemoveBoardProxy(componentId);
            return;
        }

        auto indexIt = m_BoardProxyIndex.find(componentId);
        if (indexIt != m_BoardProxyIndex.end())
        {
            m_BoardProxies[indexIt->second] = proxy;
            return;
        }

        const uint32_t index = static_cast<uint32_t>(m_BoardProxies.size());
        auto sequenceIt = m_BoardInsertionSequenceByComponentId.find(componentId);
        if (sequenceIt == m_BoardInsertionSequenceByComponentId.end())
        {
            m_BoardInsertionSequenceByComponentId[componentId] = m_NextBoardInsertionSequence++;
        }
        m_BoardProxies.push_back(proxy);
        m_BoardProxyIndex[componentId] = index;
    }

    void CanvasView::RemoveBoardProxy(uint64_t componentId)
    {
        auto indexIt = m_BoardProxyIndex.find(componentId);
        if (indexIt == m_BoardProxyIndex.end())
        {
            return;
        }

        const uint32_t removeIndex = indexIt->second;
        const uint32_t lastIndex = static_cast<uint32_t>(m_BoardProxies.size() - 1);
        m_BoardProxyIndex.erase(indexIt);
        m_BoardInsertionSequenceByComponentId.erase(componentId);

        if (removeIndex != lastIndex)
        {
            m_BoardProxies[removeIndex] = m_BoardProxies[lastIndex];
            m_BoardProxyIndex[m_BoardProxies[removeIndex].ComponentId] = removeIndex;
        }

        m_BoardProxies.pop_back();
    }

    void CanvasView::RemoveStaleBoardProxies(const Container::UnorderedSet<uint64_t> &liveComponentIds)
    {
        uint32_t index = 0;
        while (index < m_BoardProxies.size())
        {
            const uint64_t componentId = m_BoardProxies[index].ComponentId;
            if (liveComponentIds.find(componentId) != liveComponentIds.end())
            {
                ++index;
                continue;
            }

            const uint32_t lastIndex = static_cast<uint32_t>(m_BoardProxies.size() - 1);
            m_BoardProxyIndex.erase(componentId);
            m_BoardInsertionSequenceByComponentId.erase(componentId);
            if (index != lastIndex)
            {
                m_BoardProxies[index] = m_BoardProxies[lastIndex];
                m_BoardProxyIndex[m_BoardProxies[index].ComponentId] = index;
            }
            m_BoardProxies.pop_back();
        }
    }

    void CanvasView::SetTransientBoardProxies(const Container::VariableArray<BoardProxy>& proxies)
    {
        m_TransientBoardProxies = proxies;
    }

    void CanvasView::PrepareBoardDrawCommands(ViewportRenderPlan &viewportPlan, uint32_t packetCommandBase)
    {
        ClearBoardDrawCommands();
        viewportPlan.CanvasLayerComposites.clear();

        if (!m_bEnabled || !m_bInitialized || !viewportPlan.HasDrawableExtent())
        {
            return;
        }

        Container::VariableArray<SortedBoardEntry> sortedBoards;
        sortedBoards.reserve(m_BoardProxies.size());
        for (const BoardProxy &proxy : m_BoardProxies)
        {
            if (!proxy.IsValid() ||
                proxy.Space != BoardSpace::ScreenSpace ||
                !HasFlag(viewportPlan.Camera.CullingMask, proxy.LayerMask))
            {
                continue;
            }

            auto sequenceIt = m_BoardInsertionSequenceByComponentId.find(proxy.ComponentId);
            if (sequenceIt == m_BoardInsertionSequenceByComponentId.end())
            {
                continue;
            }

            SortedBoardEntry entry;
            entry.Proxy = &proxy;
            entry.CanvasInsertionSequence = sequenceIt->second;
            sortedBoards.push_back(entry);
        }

        for (uint32_t ordinal = 0; ordinal < m_TransientBoardProxies.size(); ++ordinal)
        {
            const BoardProxy& proxy = m_TransientBoardProxies[ordinal];
            if (!proxy.IsValid() ||
                proxy.Space != BoardSpace::ScreenSpace ||
                !HasFlag(viewportPlan.Camera.CullingMask, proxy.LayerMask))
            {
                continue;
            }

            SortedBoardEntry entry;
            entry.Proxy = &proxy;
            entry.TransientOrdinal = ordinal;
            entry.bTransient = true;
            sortedBoards.push_back(entry);
        }

        std::stable_sort(sortedBoards.begin(),
                         sortedBoards.end(),
                         [](const SortedBoardEntry &lhs, const SortedBoardEntry &rhs)
                         {
                             if (lhs.Proxy->SortKey != rhs.Proxy->SortKey)
                             {
                                 return lhs.Proxy->SortKey < rhs.Proxy->SortKey;
                             }

                             if (lhs.bTransient != rhs.bTransient)
                             {
                                 return !lhs.bTransient;
                             }

                             if (!lhs.bTransient && lhs.CanvasInsertionSequence != rhs.CanvasInsertionSequence)
                             {
                                 return lhs.CanvasInsertionSequence < rhs.CanvasInsertionSequence;
                             }

                             if (lhs.bTransient && lhs.TransientOrdinal != rhs.TransientOrdinal)
                             {
                                 return lhs.TransientOrdinal < rhs.TransientOrdinal;
                             }

                             return lhs.Proxy->ComponentId < rhs.Proxy->ComponentId;
                         });

        bool bSplitBatchesByLayer = false;
        for (const SortedBoardEntry &entry : sortedBoards)
        {
            const CanvasLayerCompositeConfig config = GetLayerCompositeConfig(entry.Proxy->LayerPriority);
            if (config.Mode == CanvasLayerCompositeMode::OwnRT)
            {
                bSplitBatchesByLayer = true;
                break;
            }
        }

        Container::VariableArray<CanvasLayerBuildState> layerStates;
        auto findLayerStateIndex = [&layerStates](uint32_t layerPriority) -> uint32_t
        {
            for (uint32_t index = 0; index < layerStates.size(); ++index)
            {
                if (layerStates[index].LayerPriority == layerPriority)
                {
                    return index;
                }
            }

            CanvasLayerBuildState state;
            state.LayerPriority = layerPriority;
            layerStates.push_back(state);
            return static_cast<uint32_t>(layerStates.size() - 1);
        };

        auto markLayerCommand = [&layerStates, &findLayerStateIndex](uint32_t layerPriority, uint32_t commandIndex)
        {
            const uint32_t layerIndex = findLayerStateIndex(layerPriority);
            CanvasLayerBuildState &state = layerStates[layerIndex];
            if (!state.bHasCommand)
            {
                state.FirstCommand = commandIndex;
                state.CommandCount = 1;
                state.bHasCommand = true;
                return;
            }

            const uint32_t commandEnd = commandIndex + 1u;
            const uint32_t currentEnd = state.FirstCommand + state.CommandCount;
            if (commandEnd > currentEnd)
            {
                state.CommandCount = commandEnd - state.FirstCommand;
            }
        };

        bool bHasActiveBatch = false;
        BoardBatchKey activeBatchKey;
        uint32_t activeBatchLayerPriority = 0;
        for (const SortedBoardEntry &entry : sortedBoards)
        {
            const BoardProxy &proxy = *entry.Proxy;
            const BoardBatchKey batchKey = MakeBoardBatchKey(proxy);
            GPUSceneInstanceData instanceData;
            FillBoardInstanceData(proxy, batchKey.ShaderKind, viewportPlan, instanceData);
            const uint32_t instanceIndex = static_cast<uint32_t>(m_BoardInstanceData.size());
            m_BoardInstanceData.push_back(instanceData);

            if (!m_bBoardInstanceBatchingEnabled)
            {
                m_BoardDrawCommands.push_back(MakeBoardDrawCommand(proxy, batchKey, instanceIndex, 1u));
                markLayerCommand(proxy.LayerPriority, static_cast<uint32_t>(m_BoardDrawCommands.size() - 1u));
                continue;
            }

            if (!bHasActiveBatch ||
                batchKey != activeBatchKey ||
                (bSplitBatchesByLayer && activeBatchLayerPriority != proxy.LayerPriority))
            {
                activeBatchKey = batchKey;
                activeBatchLayerPriority = proxy.LayerPriority;
                bHasActiveBatch = true;
                m_BoardDrawCommands.push_back(MakeBoardDrawCommand(proxy, batchKey, instanceIndex, 1u));
                markLayerCommand(proxy.LayerPriority, static_cast<uint32_t>(m_BoardDrawCommands.size() - 1u));
                continue;
            }

            DrawCommand &activeCommand = m_BoardDrawCommands.back();
            ++activeCommand.Draw.InstanceCount;
            markLayerCommand(proxy.LayerPriority, static_cast<uint32_t>(m_BoardDrawCommands.size() - 1u));
        }

        viewportPlan.CanvasLayerComposites.reserve(layerStates.size());
        for (const CanvasLayerBuildState &layerState : layerStates)
        {
            if (!layerState.bHasCommand)
            {
                continue;
            }

            const CanvasLayerCompositeConfig config = GetLayerCompositeConfig(layerState.LayerPriority);
            CanvasLayerCompositeSnapshot snapshot;
            snapshot.LayerPriority = layerState.LayerPriority;
            snapshot.Mode = config.Mode;
            snapshot.Opacity = config.Opacity;
            snapshot.DrawCommandRange.First = packetCommandBase + layerState.FirstCommand;
            snapshot.DrawCommandRange.Count = layerState.CommandCount;
            viewportPlan.CanvasLayerComposites.push_back(snapshot);
        }
    }

    void CanvasView::ClearBoardDrawCommands()
    {
        m_BoardDrawCommands.clear();
        m_BoardInstanceData.clear();
    }

    void CanvasView::RetainBoardFrameResources(const RetainedBoardFrameResources &resources)
    {
        if (!resources.OutputTexture || resources.RenderPasses.empty() || resources.Framebuffers.empty())
        {
            return;
        }

        m_RetainedBoardFrameResources.push_back(resources);
        while (m_RetainedBoardFrameResources.size() > MaxRetainedBoardFrameResources)
        {
            m_RetainedBoardFrameResources.erase(m_RetainedBoardFrameResources.begin());
        }
    }

    void CanvasView::ReleaseRetainedBoardFrameResources()
    {
        m_RetainedBoardFrameResources.clear();
    }

    void CanvasView::AddRetainedTexture(RetainedBoardFrameResources &resources, RHI::TexturePtr texture)
    {
        if (texture)
        {
            resources.Textures.push_back(texture);
        }
    }

    void CanvasView::AddRetainedRenderPass(RetainedBoardFrameResources &resources, RHI::RenderPassPtr renderPass)
    {
        if (renderPass)
        {
            resources.RenderPasses.push_back(renderPass);
        }
    }

    void CanvasView::AddRetainedFramebuffer(RetainedBoardFrameResources &resources, RHI::FramebufferPtr framebuffer)
    {
        if (framebuffer)
        {
            resources.Framebuffers.push_back(framebuffer);
        }
    }

    void CanvasView::AddRetainedSampler(RetainedBoardFrameResources &resources, RHI::SamplerPtr sampler)
    {
        if (sampler)
        {
            resources.Samplers.push_back(sampler);
        }
    }

    void CanvasView::AddRetainedConstantBuffer(RetainedBoardFrameResources &resources, RHI::BufferPtr buffer)
    {
        if (buffer)
        {
            resources.ConstantBuffers.push_back(buffer);
        }
    }

    RHI::SamplerPtr CanvasView::GetBoardSampler(BoardSampler sampler) const
    {
        switch (sampler)
        {
        case BoardSampler::LinearClamp:
            return m_BoardLinearClampSampler;
        case BoardSampler::LinearMipClamp:
            return m_BoardLinearMipClampSampler;
        default:
            return m_BoardPointClampSampler;
        }
    }

    bool CanvasView::EnsureBoardSharedResources(RHI::IDevice *device)
    {
        if (!device)
        {
            return false;
        }

        if (!m_BoardFallbackWhiteTexture)
        {
            RHI::TextureDesc textureDesc;
            textureDesc.Width = 1;
            textureDesc.Height = 1;
            textureDesc.TextureFormat = RHI::Format::R8G8B8A8_UNORM;
            textureDesc.Usage = RHI::ResourceUsage::ShaderRead;
            textureDesc.DebugName = "CanvasBoardFallbackWhite";

            m_BoardFallbackWhiteTexture = device->CreateTexture(textureDesc);
            if (!m_BoardFallbackWhiteTexture)
            {
                NORVES_LOG_ERROR("CanvasView", "Failed to create board fallback texture");
                return false;
            }

            const uint8_t whitePixel[4] = {255u, 255u, 255u, 255u};
            m_BoardFallbackWhiteTexture->Update(whitePixel, 4u, 4u);
        }

        auto createSampler = [device](BoardSampler sampler)
        {
            RHI::SamplerDesc samplerDesc;
            samplerDesc.filterMin = sampler == BoardSampler::Point ? RHI::FilterMode::Point : RHI::FilterMode::Linear;
            samplerDesc.filterMag = samplerDesc.filterMin;
            samplerDesc.filterMip = sampler == BoardSampler::LinearMipClamp ? RHI::FilterMode::Linear : RHI::FilterMode::Point;
            samplerDesc.addressU = RHI::TextureAddressMode::Clamp;
            samplerDesc.addressV = RHI::TextureAddressMode::Clamp;
            samplerDesc.addressW = RHI::TextureAddressMode::Clamp;
            if (sampler == BoardSampler::LinearClamp)
            {
                samplerDesc.maxLOD = 0.0f;
            }
            return device->CreateSampler(samplerDesc);
        };

        if (!m_BoardPointClampSampler)
        {
            m_BoardPointClampSampler = createSampler(BoardSampler::Point);
            if (!m_BoardPointClampSampler)
            {
                NORVES_LOG_ERROR("CanvasView", "板の Point サンプラーを作成できません");
                return false;
            }
        }
        if (!m_BoardLinearClampSampler)
        {
            m_BoardLinearClampSampler = createSampler(BoardSampler::LinearClamp);
            if (!m_BoardLinearClampSampler)
            {
                NORVES_LOG_ERROR("CanvasView", "板の LinearClamp サンプラーを作成できません");
                return false;
            }
        }
        if (!m_BoardLinearMipClampSampler)
        {
            m_BoardLinearMipClampSampler = createSampler(BoardSampler::LinearMipClamp);
            if (!m_BoardLinearMipClampSampler)
            {
                NORVES_LOG_ERROR("CanvasView", "板の LinearMipClamp サンプラーを作成できません");
                return false;
            }
        }

        // フレームの持ち主から借りるセットのレイアウト。作れない描画バックエンドでは null のままで、借りる経路だけが
        // 描かない（持ち主の無い文脈はレイアウトを使わない）
        if (!m_BoardDescriptorSetLayout)
        {
            m_BoardDescriptorSetLayout =
                device->GetOrCreateDescriptorSetLayout(CreateBoardDescriptorSetDesc(BoardShaderKind::Standard));
        }
        if (!m_LayerCompositeDescriptorSetLayout)
        {
            m_LayerCompositeDescriptorSetLayout =
                device->GetOrCreateDescriptorSetLayout(CreateCanvasLayerCompositeDescriptorSetDesc());
        }

        return true;
    }

    void CanvasView::Render(ViewRenderContext& context)
    {
        ResetFrameOutput();
        context.CurrentGraphExecutionResult = nullptr;
        context.bPresentationGraphPassHandled = false;

        if (!m_bEnabled || !m_bInitialized)
        {
            return;
        }

        if (!context.Graph)
        {
            NORVES_LOG_ERROR("CanvasView", "RenderGraph context is required");
            return;
        }

        context.Graph->Reset();

        RetainedBoardFrameResources retainedResources;
        const bool bUseLayerCompositeGraph =
            context.CurrentViewport && HasOwnRTComposite(*context.CurrentViewport);

        CanvasBoardPass singleCanvasPass(this, &retainedResources);
        CanvasBoardPass *completionPass = &singleCanvasPass;

        Container::VariableArray<Container::TUniquePtr<IRenderGraphPass>> layerPasses;
        Container::VariableArray<CanvasLayerRenderState> layerRenderStates;
        if (!bUseLayerCompositeGraph)
        {
            context.Graph->AddPass(&singleCanvasPass);
        }
        else
        {
            const auto &composites = context.CurrentViewport->CanvasLayerComposites;
            layerPasses.reserve(1u + composites.size() * 2u);
            layerRenderStates.resize(composites.size());

            auto clearPass = Container::MakeUnique<CanvasBoardPass>(this,
                                                                    &retainedResources,
                                                                    CanvasBoardPassMode::CanvasClearOnly);
            completionPass = clearPass.get();
            context.Graph->AddPass(clearPass.get());
            layerPasses.push_back(std::move(clearPass));

            for (uint32_t index = 0; index < composites.size(); ++index)
            {
                const CanvasLayerCompositeSnapshot &snapshot = composites[index];
                if (snapshot.DrawCommandRange.IsEmpty())
                {
                    continue;
                }

                if (snapshot.Mode == CanvasLayerCompositeMode::Inline)
                {
                    auto inlinePass = Container::MakeUnique<CanvasBoardPass>(this,
                                                                             &retainedResources,
                                                                             snapshot,
                                                                             nullptr);
                    context.Graph->AddPass(inlinePass.get());
                    layerPasses.push_back(std::move(inlinePass));
                    continue;
                }

                auto ownRTPass = Container::MakeUnique<CanvasBoardPass>(this,
                                                                        &retainedResources,
                                                                        snapshot,
                                                                        &layerRenderStates[index]);
                context.Graph->AddPass(ownRTPass.get());
                layerPasses.push_back(std::move(ownRTPass));

                auto compositePass = Container::MakeUnique<CanvasLayerCompositePass>(this,
                                                                                    &retainedResources,
                                                                                    snapshot,
                                                                                    &layerRenderStates[index]);
                context.Graph->AddPass(compositePass.get());
                layerPasses.push_back(std::move(compositePass));
            }
        }

        if (!context.Graph->Compile(context))
        {
            NORVES_LOG_ERROR("CanvasView", "RenderGraph compile failed");
            ResetFrameOutput();
            return;
        }

        RenderGraphExecutionResult executionResult = context.Graph->ExecuteWithResult(context);
        if (!executionResult.bSuccess)
        {
            NORVES_LOG_ERROR("CanvasView",
                             "RenderGraph execution failed after %u pass(es)",
                             context.Graph->GetLastExecutedPassCount());
            ResetFrameOutput();
            return;
        }

        const RenderGraphExecutionResult& lastResult = context.Graph->GetLastExecutionResult();
        if (!completionPass || !completionPass->WasCleared() || !retainedResources.OutputTexture)
        {
            ResetFrameOutput();
            return;
        }

        SetFrameOutputTexture(retainedResources.OutputTexture);
        RetainBoardFrameResources(retainedResources);
        context.CurrentGraphExecutionResult = &lastResult;
    }

} // namespace NorvesLib::Core::Rendering
