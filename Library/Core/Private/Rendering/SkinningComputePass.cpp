#include "Rendering/SkinningComputePass.h"

#include "Logging/LogMacros.h"
#include "Rendering/CameraViewConstants.h"
#include "Rendering/RenderGraph/RenderGraphBuilder.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Rendering/RenderGraph/RenderGraphResources.h"
#include "Rendering/RenderResources.h"
#include "Rendering/SceneProxy.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/SkinnedLodSelection.h"
#include "Rendering/VertexAnimation.h"
#include "Rendering/ViewRenderContext.h"
#include "Rendering/VisibilityResolvePass.h"
#include "RHI/IBuffer.h"
#include "RHI/ICommandList.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/IDevice.h"
#include "RHI/IPipeline.h"

#include <algorithm>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        // シェーダーの SkinningParams（uvec4 counts）と同じ並び
        constexpr uint32_t ParamsBytes = 16;
        constexpr uint64_t OutputVertexBytes = sizeof(SkinnedOutputVertex);
        constexpr uint64_t MaxComponentVertices = SKINNING_MAX_BINDING_BYTES / sizeof(SkinnedMeshVertex);

        // 変形の対象を選ぶ描画の一覧。影の描画が読むときは影の描画（CSM）と同じ全描画、でなければ不透明のみ。
        // Declare と記録で同じ一覧を使う（計画の描画の番号がこの一覧の添字）
        DrawCommandView SelectCommands(const ViewRenderContext& context, bool bShadowCasterOutput)
        {
            return bShadowCasterOutput ? context.GetActiveDrawCommands() : context.GetActiveOpaqueCommands();
        }

        RHI::DescriptorSetDesc MakeDescriptorSetDesc(bool bUseExtra)
        {
            RHI::DescriptorSetDesc desc;
            const RHI::ResourceBindType types[] = {
                RHI::ResourceBindType::ConstantBuffer,   // 0 パラメータ
                RHI::ResourceBindType::StructuredBuffer, // 1 入力の頂点
                RHI::ResourceBindType::StructuredBuffer, // 2 今のフレームの変換とパレット
                RHI::ResourceBindType::StructuredBuffer, // 3 直前のフレームの変換とパレット
                RHI::ResourceBindType::RWBuffer,         // 4 今のフレームの頂点
                RHI::ResourceBindType::RWBuffer,         // 5 直前のフレームの頂点
                RHI::ResourceBindType::StructuredBuffer, // 6 入力の拡張頂点
                RHI::ResourceBindType::RWBuffer,         // 7 今のフレームの拡張頂点
            };
            const uint32_t bindingCount = bUseExtra ? 8u : 6u;
            for (uint32_t bindingIndex = 0; bindingIndex < bindingCount; ++bindingIndex)
            {
                RHI::DescriptorBinding binding;
                binding.binding = bindingIndex;
                binding.type = types[bindingIndex];
                binding.stages = RHI::ShaderStage::Compute;
                desc.bindings.push_back(binding);
            }
            return desc;
        }

        // 1 インスタンスの入力の束縛（SKINNING_MAX_BINDING_BYTES）に収まる頂点数の dispatch は、x のグループ数の上限に必ず収まる
        // （グループ数は dispatch と同じく切り上げで数える）。y へ広げる経路（ComputeGroupCounts）は、上限を明示するテストでだけ通る。
        static_assert((SKINNING_MAX_BINDING_BYTES / sizeof(SkinnedMeshVertex) + SkinningCompute::ThreadsPerGroup - 1) /
                              SkinningCompute::ThreadsPerGroup <=
                          SKINNING_MAX_GROUP_COUNT,
                      "入力の束縛に収まる 1 インスタンスの dispatch が x のグループ数の上限を超える");

        // 束縛する範囲は SKINNING_MAX_BINDING_BYTES 以下に確かめてあるので、uint32_t に収まる
        uint32_t BindSize(const RHI::BufferPtr& buffer)
        {
            return static_cast<uint32_t>(buffer->GetSize());
        }

        // 書き込み先の頂点バッファを、宣言した最終の状態（GenericRead）へ遷移させる。RenderGraph は終わった状態を
        // 信じて、後のパスの読み取りの前にバリアを足さないので、書き込んだこのパスが dispatch の後に出す。
        void RecordFinalBarriers(RHI::ICommandList* commandList,
                                 const RHI::BufferPtr& currentVertices,
                                 const RHI::BufferPtr& previousVertices,
                                 const RHI::BufferPtr& extraVertices)
        {
            if (!commandList)
            {
                return;
            }
            for (const RHI::BufferPtr& buffer : {currentVertices, previousVertices, extraVertices})
            {
                if (buffer)
                {
                    commandList->BufferBarrier(buffer, RHI::ResourceState::UnorderedAccess,
                                               RHI::ResourceState::GenericRead, 0u, buffer->GetSize());
                }
            }
        }
    } // namespace

    void BuildSkinningComputePlan(const SkinningComputePlanDraw* draws,
                                  uint32_t drawCount,
                                  bool bShadowCastersOnly,
                                  uint32_t maxOutputVertices,
                                  SkinningComputePlan& outPlan)
    {
        outPlan.Clear();
        if (!draws)
        {
            return;
        }

        // 最初に現れた順にコンポーネントを決め、外したリースも記録して重複して数えない。
        for (uint32_t drawIndex = 0; drawIndex < drawCount; ++drawIndex)
        {
            const SkinningComputePlanDraw& draw = draws[drawIndex];
            if (bShadowCastersOnly && !draw.bCastShadow)
            {
                continue;
            }

            auto [entry, bInserted] = outPlan.ComponentByLease.try_emplace(draw.FrameLeaseIndex, UINT32_MAX);
            if (bInserted)
            {
                if (draw.VertexCount == 0)
                {
                    continue;
                }
                if (draw.VertexCount > MaxComponentVertices ||
                    draw.VertexCount > static_cast<uint64_t>(maxOutputVertices) - outPlan.TotalVertices)
                {
                    ++outPlan.DroppedComponentCount;
                    continue;
                }

                entry->second = static_cast<uint32_t>(outPlan.Components.size());
                SkinningComputePlanComponent component;
                component.FrameLeaseIndex = draw.FrameLeaseIndex;
                component.VertexBase = static_cast<uint32_t>(outPlan.TotalVertices);
                component.VertexCount = static_cast<uint32_t>(draw.VertexCount);
                outPlan.Components.push_back(component);
                outPlan.TotalVertices += draw.VertexCount;
            }
            if (entry->second != UINT32_MAX)
            {
                ++outPlan.Components[entry->second].DrawCount;
            }
        }

        // コンポーネントごとの連続した区間を確保し、元の順序で描画を書き込む。
        uint32_t firstDraw = 0;
        for (SkinningComputePlanComponent& component : outPlan.Components)
        {
            component.FirstDraw = firstDraw;
            outPlan.NextDraw.push_back(firstDraw);
            firstDraw += component.DrawCount;
        }
        outPlan.Draws.resize(firstDraw);
        for (uint32_t drawIndex = 0; drawIndex < drawCount; ++drawIndex)
        {
            const SkinningComputePlanDraw& draw = draws[drawIndex];
            if (bShadowCastersOnly && !draw.bCastShadow)
            {
                continue;
            }
            const auto entry = outPlan.ComponentByLease.find(draw.FrameLeaseIndex);
            if (entry == outPlan.ComponentByLease.end() || entry->second == UINT32_MAX)
            {
                continue;
            }
            const uint32_t componentIndex = entry->second;
            const SkinningComputePlanComponent& component = outPlan.Components[componentIndex];
            SkinningComputePlannedDraw& planned = outPlan.Draws[outPlan.NextDraw[componentIndex]++];
            planned.CommandIndex = draw.CommandIndex;
            planned.FrameLeaseIndex = draw.FrameLeaseIndex;
            planned.ComponentIndex = componentIndex;
            planned.VertexBase = component.VertexBase;
            planned.VertexCount = component.VertexCount;
            planned.SourceFirstIndex = draw.SourceFirstIndex;
            planned.SourceIndexCount = draw.SourceIndexCount;
            planned.bCastShadow = draw.bCastShadow;
            planned.bMainViewVisible = draw.bMainViewVisible;
            planned.bShadowLodPerSlice = draw.bShadowLodPerSlice;
            planned.ShadowPartLodOffset = draw.ShadowPartLodOffset;
            planned.ShadowPartLodCount = draw.ShadowPartLodCount;
        }
    }

    // ========================================
    // SkinningCompute
    // ========================================

    SkinningCompute::SkinningCompute() = default;

    SkinningCompute::~SkinningCompute()
    {
        Shutdown();
    }

    bool SkinningCompute::Initialize(RHI::IDevice* device, ShaderManager* shaderManager)
    {
        Shutdown();
        if (!device || !shaderManager)
        {
            return false;
        }

        m_Shader = shaderManager->LoadShader("skinning_compute.comp", RHI::ShaderStage::Compute);
        if (!m_Shader)
        {
            NORVES_LOG_WARNING("SkinningCompute", "スキニングの計算シェーダーの読み込みに失敗");
            return false;
        }

        RHI::ComputePipelineDesc pipelineDesc;
        pipelineDesc.computeShader = m_Shader;
        pipelineDesc.descriptorSetLayouts.push_back(MakeDescriptorSetDesc(false));
        m_Pipeline = device->CreateComputePipeline(pipelineDesc);
        if (!m_Pipeline)
        {
            NORVES_LOG_WARNING("SkinningCompute", "スキニングの計算パイプラインの作成に失敗");
            Shutdown();
            return false;
        }

        // 拡張用の作成に失敗しても、通常のパイプラインで今と前の頂点を出力できる。
        try
        {
            m_ExtraShader = shaderManager->LoadShader("skinning_compute_ext.comp", RHI::ShaderStage::Compute);
            if (m_ExtraShader)
            {
                RHI::ComputePipelineDesc extraDesc;
                extraDesc.computeShader = m_ExtraShader;
                extraDesc.descriptorSetLayouts.push_back(MakeDescriptorSetDesc(true));
                m_ExtraPipeline = device->CreateComputePipeline(extraDesc);
            }
        }
        catch (...)
        {
            m_ExtraPipeline.reset();
        }
        if (!m_ExtraPipeline)
        {
            m_ExtraShader.reset();
            NORVES_LOG_WARNING("SkinningCompute", "拡張用の計算パイプラインを作成できないため、接線・色・UV1 の出力を省きます");
        }

        m_Device = device;
        return true;
    }

    void SkinningCompute::Shutdown()
    {
        m_ExtraUses.Clear();
        m_ExtraPipeline.reset();
        m_ExtraShader.reset();
        m_Uses.Clear();
        m_Pipeline.reset();
        m_Shader.reset();
        m_Device = nullptr;
    }

    void SkinningCompute::BeginFrame(uint32_t inFlightIndex, uint64_t frameSerial)
    {
        m_Uses.BeginFrame(inFlightIndex, frameSerial);
        m_ExtraUses.BeginFrame(inFlightIndex, frameSerial);
    }

    bool SkinningCompute::ComputeGroupCounts(uint32_t vertexCount,
                                             uint32_t groupCountXLimit,
                                             uint32_t& outX,
                                             uint32_t& outY)
    {
        outX = 0;
        outY = 0;
        const uint32_t limitX = std::min(groupCountXLimit, SKINNING_MAX_GROUP_COUNT);
        if (vertexCount == 0 || limitX == 0)
        {
            return false;
        }
        const uint64_t groups = (static_cast<uint64_t>(vertexCount) + ThreadsPerGroup - 1u) / ThreadsPerGroup;
        const uint64_t groupsX = std::min<uint64_t>(groups, limitX);
        const uint64_t groupsY = (groups + groupsX - 1u) / groupsX;
        if (groupsY > SKINNING_MAX_GROUP_COUNT)
        {
            return false;
        }
        outX = static_cast<uint32_t>(groupsX);
        outY = static_cast<uint32_t>(groupsY);
        return true;
    }

    bool SkinningCompute::Record(RHI::ICommandList* commandList, const SkinningComputeDispatch& dispatch)
    {
        if (!m_Device || !m_Pipeline || !commandList || dispatch.VertexCount == 0 || !dispatch.SkinVertices ||
            !dispatch.Palette || !dispatch.PreviousPalette || !dispatch.CurrentVertices || !dispatch.PreviousVertices)
        {
            return false;
        }

        // 束縛が maxStorageBufferRange の保証された最小値を超えると、検証エラーか範囲外の読み書きになる
        for (const RHI::BufferPtr& bound : {dispatch.SkinVertices, dispatch.Palette, dispatch.PreviousPalette,
                                            dispatch.CurrentVertices, dispatch.PreviousVertices})
        {
            if (bound->GetSize() > SKINNING_MAX_BINDING_BYTES)
            {
                NORVES_LOG_WARNING("SkinningCompute", "storage buffer の束縛が上限（%llu バイト）を超えるので変形を記録しない: %llu バイト",
                                   static_cast<unsigned long long>(SKINNING_MAX_BINDING_BYTES),
                                   static_cast<unsigned long long>(bound->GetSize()));
                return false;
            }
        }

        uint32_t groupsX = 0;
        uint32_t groupsY = 0;
        if (!ComputeGroupCounts(dispatch.VertexCount, dispatch.GroupCountXLimit, groupsX, groupsY))
        {
            NORVES_LOG_WARNING("SkinningCompute", "頂点数 %u がグループ数の上限に収まらないので変形を記録しない",
                               dispatch.VertexCount);
            return false;
        }

        const uint64_t vertexEnd = static_cast<uint64_t>(dispatch.OutputVertexBase) + dispatch.VertexCount;
        const uint64_t outputEnd = vertexEnd * OutputVertexBytes;
        if (dispatch.CurrentVertices->GetSize() < outputEnd || dispatch.PreviousVertices->GetSize() < outputEnd ||
            dispatch.SkinVertices->GetSize() < static_cast<uint64_t>(dispatch.VertexCount) * sizeof(SkinnedMeshVertex))
        {
            return false;
        }

        const bool bUseExtra = IsExtraReady() && dispatch.SourceExtras && dispatch.ExtraVertices;
        if (bUseExtra)
        {
            const uint64_t sourceBytes = dispatch.SourceExtras->GetSize();
            const uint64_t extraBytes = dispatch.ExtraVertices->GetSize();
            if (sourceBytes > SKINNING_MAX_BINDING_BYTES || extraBytes > SKINNING_MAX_BINDING_BYTES)
            {
                NORVES_LOG_WARNING("SkinningCompute", "拡張頂点の束縛が上限を超えるので変形を記録しない");
                return false;
            }
            if (sourceBytes < static_cast<uint64_t>(dispatch.VertexCount) * MeshVertexExtraSize ||
                extraBytes < vertexEnd * MeshVertexExtraSize)
            {
                return false;
            }
        }

        // 束縛数が違う記述子を混ぜない。資源の作成に失敗した Use は、次の Record が作り直す。
        Use& use = bUseExtra ? m_ExtraUses.Acquire() : m_Uses.Acquire();
        if (!use.Uniform)
        {
            RHI::FrameResourceProtectedCreationScope protectedCreation;
            use.Uniform = m_Device->CreateBuffer(
                RHI::BufferDesc(ParamsBytes, RHI::ResourceUsage::ConstantBuffer, true, "SkinningComputeParams"));
        }
        if (!use.DescriptorSet)
        {
            RHI::FrameResourceProtectedCreationScope protectedCreation;
            use.DescriptorSet = m_Device->CreateDescriptorSet(MakeDescriptorSetDesc(bUseExtra));
        }
        if (!use.Uniform || !use.DescriptorSet)
        {
            return false;
        }

        // z は dispatch の 1 行ぶんのスレッド数（シェーダーが y 方向の行から頂点の番号を求める）
        const uint32_t params[4] = {dispatch.VertexCount, dispatch.OutputVertexBase, groupsX * ThreadsPerGroup, 0u};
        use.Uniform->Update(params, ParamsBytes);

        use.DescriptorSet->BindConstantBuffer(0, use.Uniform, 0, ParamsBytes);
        use.DescriptorSet->BindStorageBuffer(1, dispatch.SkinVertices, 0, BindSize(dispatch.SkinVertices));
        use.DescriptorSet->BindStorageBuffer(2, dispatch.Palette, 0, BindSize(dispatch.Palette));
        use.DescriptorSet->BindStorageBuffer(3, dispatch.PreviousPalette, 0, BindSize(dispatch.PreviousPalette));
        use.DescriptorSet->BindStorageBuffer(4, dispatch.CurrentVertices, 0, BindSize(dispatch.CurrentVertices));
        use.DescriptorSet->BindStorageBuffer(5, dispatch.PreviousVertices, 0, BindSize(dispatch.PreviousVertices));
        if (bUseExtra)
        {
            use.DescriptorSet->BindStorageBuffer(6, dispatch.SourceExtras, 0, BindSize(dispatch.SourceExtras));
            use.DescriptorSet->BindStorageBuffer(7, dispatch.ExtraVertices, 0, BindSize(dispatch.ExtraVertices));
        }
        use.DescriptorSet->Update();

        commandList->SetPipeline(bUseExtra ? m_ExtraPipeline : m_Pipeline);
        commandList->SetDescriptorSet(use.DescriptorSet, 0);
        commandList->Dispatch(groupsX, groupsY, 1u);
        return true;
    }

    // ========================================
    // SkinningComputePass
    // ========================================

    SkinningComputePass::SkinningComputePass()
    {
        // 今の GBuffer の経路は頂点シェーダーのスキニングのままなので、ビジビリティバッファを使うときだけ有効にする。
        m_bEnabled = false;
    }

    SkinningComputePass::~SkinningComputePass()
    {
        Shutdown();
    }

    bool SkinningComputePass::Initialize(ViewRenderContext& context)
    {
        // 計算パイプラインを作れなくても描画全体は止めない（Declare が何も宣言せず、このパスは何もしない）。
        if (!m_Compute.Initialize(context.Device, context.ShaderMgr))
        {
            NORVES_LOG_WARNING("SkinningComputePass", "計算スキニングを使えないので、このパスは何もしない");
        }
        m_bInitialized = true;
        return true;
    }

    void SkinningComputePass::Shutdown()
    {
        m_Compute.Shutdown();
        m_CurrentHandle = {};
        m_PreviousHandle = {};
        m_ExtraHandle = {};
        m_PlanDraws.clear();
        m_Plan.Clear();
        m_Instances.clear();
        m_ShadowPartLods.clear();
        m_DroppedInstanceCount = 0;
        m_FrameDroppedSerial = 0;
        m_FrameDroppedInstanceCount = 0;
        m_bLoggedDrop = false;
        m_bInitialized = false;
    }

    void SkinningComputePass::Setup(ViewRenderContext& /*context*/)
    {
    }

    void SkinningComputePass::Execute(ViewRenderContext& /*context*/)
    {
        // RenderGraph 経由（Execute(resources, context)）でだけ動く。
    }

    void SkinningComputePass::AccumulateFrameDroppedInstances(uint64_t frameSerial, uint32_t count)
    {
        if (m_FrameDroppedSerial != frameSerial)
        {
            m_FrameDroppedSerial = frameSerial;
            m_FrameDroppedInstanceCount = 0;
        }
        m_FrameDroppedInstanceCount += count;
    }

    void SkinningComputePass::SetMaxOutputVertices(uint32_t maxOutputVertices)
    {
        m_MaxOutputVertices = std::min(maxOutputVertices, SKINNING_MAX_OUTPUT_VERTICES);
    }

    Container::Span<const uint8_t> SkinningComputePass::GetShadowPartLods(const SkinningComputeInstance& instance) const
    {
        const uint64_t end = uint64_t{instance.ShadowPartLodOffset} + instance.ShadowPartLodCount;
        if (instance.ShadowPartLodCount == 0 || end > m_ShadowPartLods.size())
        {
            return {};
        }
        return {m_ShadowPartLods.data() + instance.ShadowPartLodOffset, instance.ShadowPartLodCount};
    }

    void SkinningComputePass::Declare(RenderGraphBuilder& builder)
    {
        m_ShadowPartLods.clear();
        m_CurrentHandle = {};
        m_PreviousHandle = {};
        m_ExtraHandle = {};
        m_PlanDraws.clear();
        m_Plan.Clear();
        m_DroppedInstanceCount = 0;

        const ViewRenderContext* context = builder.GetContext();
        if (!context || !m_Compute.IsReady() || !context->SnapshotSkinnedMeshFrameLeases)
        {
            return;
        }
        // 解決が使えず予備の GBuffer の描画へ戻るフレームは、スキニングの頂点を解決もラスタも読まない（GBuffer は頂点シェーダーで
        // スキニングする）。影の描画（VSM）が読むときだけは、影を落とす描画に限って変形する
        const bool bResolveUsable = !m_ResolvePass || m_ResolvePass->CanResolve(context->Device, context->GetActiveDebugMode());
        if (!bResolveUsable && !m_bShadowCasterOutput)
        {
            return;
        }

        SkinnedViewFrustum skinnedViewFrustum;
        SkinnedLodView lodView;
        if (const CameraProxy* camera = context->GetActiveCamera())
        {
            const CameraViewConstants cameraConstants =
                CameraViewConstants::BuildForDevice(*camera, context->GetActiveAspectRatio(), context->Device);
            lodView = MakeSkinnedLodView(cameraConstants, context->GetActiveRenderHeight());
            if (context->SnapshotScene && context->SnapshotScene->bSkinnedViewCulling)
            {
                skinnedViewFrustum = MakeSkinnedViewFrustum(cameraConstants.ViewProjectionMatrix);
            }
        }

        // 主カメラに見える描画と、影の出力を読むときは視錐台外でも影を落とす描画を変形する。
        // 同じリースの描画には同じ出力範囲を割り当てる。
        const DrawCommandView commands = SelectCommands(*context, m_bShadowCasterOutput);
        for (uint32_t commandIndex = 0; commandIndex < commands.Count; ++commandIndex)
        {
            const DrawCommand& command = commands.Data[commandIndex];
            if (command.Draw.PayloadKind != DrawPayloadKind::Skinned || command.Draw.bInstanced ||
                command.Draw.InstanceCount != 1 ||
                command.Skinned.FrameLeaseIndex >= context->SnapshotSkinnedMeshFrameLeases->size())
            {
                continue;
            }
            const auto& frameLease = (*context->SnapshotSkinnedMeshFrameLeases)[command.Skinned.FrameLeaseIndex];
            if (!frameLease || !frameLease->IsValid() || command.Skinned.BonePalette.empty())
            {
                continue;
            }
            const uint64_t vertexCount = frameLease->AssetLease->GetVertices().size();
            if (vertexCount == 0)
            {
                continue;
            }

            const bool bMainViewVisible = IsSkinnedDrawInView(command, skinnedViewFrustum,
                context->bVertexAnimationTestDisplacement);
            const bool bShadowCaster = m_bShadowCasterOutput && command.Draw.bCastShadow;
            SkinningComputePlanDraw draw;
            draw.CommandIndex = commandIndex;
            draw.FrameLeaseIndex = command.Skinned.FrameLeaseIndex;
            draw.VertexCount = vertexCount;
            draw.SourceFirstIndex = command.Draw.IndexOffset;
            draw.SourceIndexCount = command.Draw.IndexCount;
            draw.bCastShadow = command.Draw.bCastShadow;
            draw.bMainViewVisible = bMainViewVisible;

            if (!frameLease->AssetLease->HasLodTables() || !context->SkinnedMeshes)
            {
                if (bMainViewVisible || bShadowCaster)
                {
                    m_PlanDraws.push_back(draw);
                }
                continue;
            }

            Container::Span<const uint8_t> partVisible;
            if (skinnedViewFrustum.bValid && bMainViewVisible)
            {
                BuildSkinnedPartVisibility(
                    frameLease->AssetLease->GetLodTables(), command.Draw.SubMeshIndex, command,
                    [&](Math::AABB partWorldBounds)
                    {
                        ExpandBoundsForVertexAnimationTest(partWorldBounds, context->bVertexAnimationTestDisplacement,
                                                           command.Draw.ShadingParams[2]);
                        return IsSkinnedBoundsInView(partWorldBounds, Math::Matrix4x4::Identity, skinnedViewFrustum);
                    },
                    m_DeclarePartVisible);
                partVisible = m_DeclarePartVisible;
            }

            // 視錐台の外でも主カメラの LOD を更新し、影の LOD 選択の入力にする。
            context->SkinnedMeshes->ResolvePartDraws(
                frameLease, command, lodView, 0.0f, m_DeclareParts, &m_DeclarePartLods,
                SkinnedPartDrawOptions{partVisible});
            if (bMainViewVisible && bResolveUsable)
            {
                for (const SkinnedPartDraw& part : m_DeclareParts)
                {
                    if (part.IndexCount == 0)
                    {
                        continue;
                    }
                    SkinningComputePlanDraw mainDraw = draw;
                    mainDraw.SourceFirstIndex = part.FirstIndex;
                    mainDraw.SourceIndexCount = part.IndexCount;
                    mainDraw.bMainViewVisible = true;
                    mainDraw.bCastShadow = false;
                    m_PlanDraws.push_back(mainDraw);
                }
            }

            // 影の元にはサブメッシュの範囲を載せ、0（メッシュ全体を表す値）は渡さない。
            if (bShadowCaster && draw.SourceIndexCount != 0)
            {
                draw.bMainViewVisible = false;
                draw.bCastShadow = true;
                draw.bShadowLodPerSlice = true;
                draw.ShadowPartLodOffset = static_cast<uint32_t>(m_ShadowPartLods.size());
                draw.ShadowPartLodCount = static_cast<uint32_t>(m_DeclarePartLods.size());
                m_PlanDraws.push_back(draw);
                m_ShadowPartLods.insert(m_ShadowPartLods.end(), m_DeclarePartLods.begin(), m_DeclarePartLods.end());
            }
        }
        BuildSkinningComputePlan(m_PlanDraws.data(), static_cast<uint32_t>(m_PlanDraws.size()),
                                 !bResolveUsable, m_MaxOutputVertices, m_Plan);
        m_DroppedInstanceCount = m_Plan.DroppedComponentCount;
        // 外した数はフレームの通し番号ごとに持ち、RenderingCoordinator が GetDroppedInstanceCountForFrame の合算を
        // 統計（SkinningComputeDroppedInstances）へ設定する。ログは初回だけ。
        // 同じフレームの別のビューポートの Declare とは通し番号で合算する。
        AccumulateFrameDroppedInstances(context->ResolveRenderFrameSerial(), m_DroppedInstanceCount);
        if (m_DroppedInstanceCount > 0 && !m_bLoggedDrop)
        {
            m_bLoggedDrop = true;
            NORVES_LOG_WARNING("SkinningComputePass",
                               "計算スキニングへ載せられないコンポーネントを %u 個外した（頂点の合計の上限 %u 頂点、1 コンポーネントの上限 %llu 頂点）。数は毎フレーム統計の SkinningComputeDroppedInstances に出す（このログは 1 回だけ）",
                               m_DroppedInstanceCount,
                               m_MaxOutputVertices,
                               static_cast<unsigned long long>(MaxComponentVertices));
        }
        if (m_Plan.Components.empty() || m_Plan.TotalVertices == 0)
        {
            return;
        }

        // 今・前のフレームの頂点を詰めた 2 本のバッファ。計算シェーダーが書き、後のパスがアドレスか storage で読む。
        RGBufferDesc desc;
        desc.Size = m_Plan.TotalVertices * OutputVertexBytes;
        desc.Usage = RHI::ResourceUsage::StorageBuffer | RHI::ResourceUsage::ShaderRead |
                     RHI::ResourceUsage::BufferDeviceAddress;
        desc.bCPUAccessible = false;

        desc.DebugName = "Skinning_CurrentVertices";
        m_CurrentHandle = builder.WriteBuffer(RenderGraphResourceNames::SkinningCurrentVertices,
                                              desc,
                                              RHI::ResourceState::UnorderedAccess,
                                              RHI::ResourceState::GenericRead);
        desc.DebugName = "Skinning_PreviousVertices";
        m_PreviousHandle = builder.WriteBuffer(RenderGraphResourceNames::SkinningPreviousVertices,
                                               desc,
                                               RHI::ResourceState::UnorderedAccess,
                                               RHI::ResourceState::GenericRead);
        if (!m_CurrentHandle.IsValid() || !m_PreviousHandle.IsValid())
        {
            m_CurrentHandle = {};
            m_PreviousHandle = {};
            m_Plan.Clear();
            return;
        }
        // PrepareDraw は Execute で行うため、計画に残った資産で拡張の有無を判定する。
        if (m_Compute.IsExtraReady())
        {
            for (const SkinningComputePlanComponent& component : m_Plan.Components)
            {
                const auto& frameLease = (*context->SnapshotSkinnedMeshFrameLeases)[component.FrameLeaseIndex];
                if (frameLease->AssetLease->HasVertexExtras())
                {
                    desc.Size = m_Plan.TotalVertices * MeshVertexExtraSize;
                    desc.DebugName = "Skinning_ExtraVertices";
                    m_ExtraHandle = builder.WriteBuffer(RenderGraphResourceNames::SkinningExtraVertices,
                                                       desc,
                                                       RHI::ResourceState::UnorderedAccess,
                                                       RHI::ResourceState::GenericRead);
                    break;
                }
            }
        }
        builder.PreserveInsertionOrder();
    }

    void SkinningComputePass::Execute(RenderGraphResources& resources, ViewRenderContext& context)
    {
        m_Instances.clear();
        if (m_Plan.Components.empty() || !m_CurrentHandle.IsValid() || !m_PreviousHandle.IsValid() || !context.CommandList)
        {
            return;
        }

        const RHI::BufferPtr currentVertices = resources.GetBuffer(m_CurrentHandle);
        const RHI::BufferPtr previousVertices = resources.GetBuffer(m_PreviousHandle);
        if (!currentVertices || !previousVertices)
        {
            return;
        }

        const RHI::BufferPtr extraVertices =
            m_ExtraHandle.IsValid() ? resources.GetBuffer(m_ExtraHandle) : RHI::BufferPtr{};

        // 1 つも記録できないフレームでも、宣言したバッファは遷移させる（宣言した状態と実際の状態を合わせる）。
        if (m_Compute.IsReady() && context.SkinnedMeshes && context.SnapshotSkinnedMeshFrameLeases)
        {
            RecordInstances(context, currentVertices, previousVertices, extraVertices);
        }
        RecordFinalBarriers(context.CommandList, currentVertices, previousVertices, extraVertices);
    }

    void SkinningComputePass::RecordInstances(ViewRenderContext& context,
                                              const RHI::BufferPtr& currentVertices,
                                              const RHI::BufferPtr& previousVertices,
                                              const RHI::BufferPtr& extraVertices)
    {
        const DrawCommandView commands = SelectCommands(context, m_bShadowCasterOutput);
        const DrawCommandView opaqueCommands = context.GetActiveOpaqueCommands();
        m_Compute.BeginFrame(context.FrameIndex, context.ResolveRenderFrameSerial());
        for (uint32_t componentIndex = 0; componentIndex < m_Plan.Components.size(); ++componentIndex)
        {
            const SkinningComputePlanComponent& component = m_Plan.Components[componentIndex];
            if (component.DrawCount == 0 || component.FirstDraw >= m_Plan.Draws.size() ||
                component.DrawCount > m_Plan.Draws.size() - component.FirstDraw ||
                component.FrameLeaseIndex >= context.SnapshotSkinnedMeshFrameLeases->size())
            {
                continue;
            }
            const SkinningComputePlannedDraw& firstDraw = m_Plan.Draws[component.FirstDraw];
            if (firstDraw.ComponentIndex != componentIndex || firstDraw.FrameLeaseIndex != component.FrameLeaseIndex ||
                firstDraw.CommandIndex >= commands.Count)
            {
                continue;
            }
            const DrawCommand& source = commands.Data[firstDraw.CommandIndex];
            if (source.Draw.PayloadKind != DrawPayloadKind::Skinned || source.Draw.bInstanced ||
                source.Draw.InstanceCount != 1 || source.Skinned.FrameLeaseIndex != component.FrameLeaseIndex)
            {
                continue;
            }
            const auto& frameLease = (*context.SnapshotSkinnedMeshFrameLeases)[component.FrameLeaseIndex];
            if (!frameLease || !frameLease->IsValid())
            {
                continue;
            }

            // GBuffer の経路と同じく、直前のフレームの値が無ければ今の値で代用して動きを 0 にする。
            const bool bHasPrevious = source.Skinned.bHasPrevious &&
                                      source.Skinned.PreviousBonePalette.size() == source.Skinned.BonePalette.size();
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
                continue;
            }
            // 提出するフレームの番号を結び、GPU が使い終わるまでパレットを保つ。
            if (!context.SkinnedMeshes->MarkLastUse(prepared, frameLease))
            {
                continue;
            }

            SkinningComputeDispatch dispatch;
            dispatch.SkinVertices = prepared.VertexBuffer;
            dispatch.Palette = prepared.PaletteBuffer;
            dispatch.PreviousPalette = prepared.PreviousPaletteBuffer;
            dispatch.CurrentVertices = currentVertices;
            dispatch.PreviousVertices = previousVertices;
            dispatch.VertexCount = component.VertexCount;
            dispatch.OutputVertexBase = component.VertexBase;
            if (extraVertices && prepared.ExtraVertexBuffer)
            {
                dispatch.SourceExtras = prepared.ExtraVertexBuffer;
                dispatch.ExtraVertices = extraVertices;
            }
            if (!m_Compute.Record(context.CommandList, dispatch))
            {
                continue;
            }

            const uint64_t currentAddress = currentVertices->GetDeviceAddress();
            const uint64_t previousAddress = previousVertices->GetDeviceAddress();
            const uint64_t byteOffset = static_cast<uint64_t>(component.VertexBase) * OutputVertexBytes;
            const uint64_t extraAddress = dispatch.ExtraVertices ? dispatch.ExtraVertices->GetDeviceAddress() : 0;
            const uint64_t firstExtraAddress =
                extraAddress != 0 ? extraAddress + uint64_t{component.VertexBase} * MeshVertexExtraSize : 0;
            for (uint32_t drawOffset = 0; drawOffset < component.DrawCount; ++drawOffset)
            {
                const SkinningComputePlannedDraw& planned = m_Plan.Draws[component.FirstDraw + drawOffset];
                if (planned.ComponentIndex != componentIndex || planned.FrameLeaseIndex != component.FrameLeaseIndex ||
                    planned.CommandIndex >= commands.Count)
                {
                    continue;
                }
                const DrawCommand& draw = commands.Data[planned.CommandIndex];
                if (draw.Draw.PayloadKind != DrawPayloadKind::Skinned || draw.Draw.bInstanced ||
                    draw.Draw.InstanceCount != 1 || draw.Skinned.FrameLeaseIndex != component.FrameLeaseIndex)
                {
                    continue;
                }
                if (planned.SourceIndexCount != 0 &&
                    uint64_t{planned.SourceFirstIndex} + planned.SourceIndexCount > prepared.IndexCount)
                {
                    continue;
                }

                SkinningComputeInstance instance;
                instance.MeshHandle = prepared.MeshHandle;
                instance.ObjectId = draw.Draw.ObjectId;
                instance.SourceMeshComponentId = draw.Draw.SourceMeshComponentId;
                instance.MaterialIndex = draw.Draw.MaterialIndex;
                instance.Material = draw.Draw.MaterialHandle;
                for (uint32_t channel = 0; channel < ShadingParamCount; ++channel)
                {
                    instance.ShadingParams[channel] = draw.Draw.ShadingParams[channel];
                }
                instance.bOpaque = &draw >= opaqueCommands.Data && &draw < opaqueCommands.Data + opaqueCommands.Count;
                instance.bMainViewVisible = planned.bMainViewVisible;
                instance.bCastShadow = planned.bCastShadow;
                instance.bShadowLodPerSlice = planned.bShadowLodPerSlice;
                instance.FrameLeaseIndex = draw.Skinned.FrameLeaseIndex;
                instance.SubMeshIndex = draw.Draw.SubMeshIndex;
                instance.MinLod = draw.Skinned.MinLod;
                instance.ForcedLod = draw.Skinned.ForcedLod;
                instance.MaxWorldScale = ComputeSkinnedMaxWorldScale(draw.Draw.WorldMatrix);
                instance.ShadowPartLodOffset = planned.ShadowPartLodOffset;
                instance.ShadowPartLodCount = planned.ShadowPartLodCount;
                instance.Opacity = draw.Skinned.Opacity;
                instance.SourceFirstIndex = planned.SourceFirstIndex;
                instance.SourceIndexCount = planned.SourceIndexCount;
                instance.VertexBase = component.VertexBase;
                instance.VertexCount = component.VertexCount;
                instance.IndexCount = prepared.IndexCount;
                instance.IndexBuffer = prepared.IndexBuffer;
                instance.CurrentVertexAddress = currentAddress != 0 ? currentAddress + byteOffset : 0;
                instance.PreviousVertexAddress = previousAddress != 0 ? previousAddress + byteOffset : 0;
                instance.bHasVertexExtra = dispatch.ExtraVertices != nullptr;
                instance.ExtraVertexAddress = firstExtraAddress;
                // 計算シェーダーは入力の頂点 i を出力の VertexBase + i に書くので、この 2 つの先頭からの番号は一致する。
                instance.SourceVertexAddress = dispatch.SkinVertices->GetDeviceAddress();
                m_Instances.push_back(instance);
            }
        }
    }

} // namespace NorvesLib::Core::Rendering
