#include "Rendering/ShadowMapPass.h"
#include "Rendering/ShadowCasterCollection.h"
#include "Rendering/GBufferPass.h"
#include "Rendering/LayerImpostor.h"
#include "Rendering/SkinnedShadowComponentBindings.h"
#include "Rendering/SkinnedShadowStorage.h"
#include "Rendering/DirectionalShadowLightMatrices.h"
#include "Rendering/CascadedShadowLightMatrices.h"
#include "Rendering/PointShadowSnapshot.h"
#include "Rendering/MegaGeometry/MegaGeometryLODSelection.h"
#include "Rendering/ViewRenderContext.h"
#include "Rendering/VertexAnimation.h"
#include "Rendering/SharedResourceRegistry.h"
#include "Rendering/RenderResources.h"
#include "Rendering/CameraViewConstants.h"
#include "Rendering/SkinnedLodSelection.h"
#include "Rendering/SceneView.h"
#include "Rendering/RenderExtension/RenderExtensionShadowCaster.h"
#include "Rendering/VirtualShadowMapPass.h"
#include "Rendering/SceneRenderer.h"
#include "Rendering/ProceduralMeshGenerator.h"
#include "Rendering/SceneProxy.h"
#include "Rendering/ShadowCasterRanges.h"
#include "Rendering/MegaGeometryMirror.h"
#include "Rendering/ShaderManager.h"
#include "Rendering/SparseResidencyShading.h"
#include "Rendering/RenderGraph/RenderGraphBuilder.h"
#include "Rendering/RenderGraph/RenderGraphResourceNames.h"
#include "Rendering/RenderGraph/RenderGraphResources.h"
#include "RHI/IDevice.h"
#include "RHI/ICommandList.h"
#include "RHI/IBuffer.h"
#include "RHI/IGPUResourceAllocator.h"
#include "RHI/TransientResourcePool.h"
#include "Math/MatrixUtils.h"
#include "Logging/LogMacros.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        // 点光源の既存の224バイトは不透明・切り抜き・スキンで共通の配置を保つ。
        struct PointShadowBaseUBO
        {
            float lightView[16];
            float lightProjection[16];
            float lightPositionAndInvRange[4];
            // worldSource[0]=1 の描画はインスタンスではなくこの行列で置く。
            float world[16];
            float worldSource[4];
        };
        static_assert(sizeof(PointShadowBaseUBO) == 224);
        static_assert(offsetof(PointShadowBaseUBO, lightView) == 0 && sizeof(PointShadowBaseUBO::lightView) == 64);
        static_assert(offsetof(PointShadowBaseUBO, lightProjection) == 64 && sizeof(PointShadowBaseUBO::lightProjection) == 64);
        static_assert(offsetof(PointShadowBaseUBO, lightPositionAndInvRange) == 128 && sizeof(PointShadowBaseUBO::lightPositionAndInvRange) == 16);
        static_assert(offsetof(PointShadowBaseUBO, world) == 144 && sizeof(PointShadowBaseUBO::world) == 64);
        static_assert(offsetof(PointShadowBaseUBO, worldSource) == 208 && sizeof(PointShadowBaseUBO::worldSource) == 16);

        // 不透明の点光源の影には切り抜きの予約欄の後ろへ頂点アニメと風を渡す。
        struct PointShadowFaceUBO
        {
            PointShadowBaseUBO Base;
            float reservedAlphaClip[4];
            float vertexAnimTime[4];
            float vertexAnimMaterial0[4];
            float vertexAnimMaterial1[4];
            float windA[4];
            float windB[4];
        };
        static_assert(sizeof(PointShadowFaceUBO) == 320 && offsetof(PointShadowFaceUBO, Base) == 0);
        static_assert(offsetof(PointShadowFaceUBO, reservedAlphaClip) == 224 && sizeof(PointShadowFaceUBO::reservedAlphaClip) == 16);
        static_assert(offsetof(PointShadowFaceUBO, vertexAnimTime) == 240 && sizeof(PointShadowFaceUBO::vertexAnimTime) == 16);
        static_assert(offsetof(PointShadowFaceUBO, vertexAnimMaterial0) == 256 && sizeof(PointShadowFaceUBO::vertexAnimMaterial0) == 16);
        static_assert(offsetof(PointShadowFaceUBO, vertexAnimMaterial1) == 272 && sizeof(PointShadowFaceUBO::vertexAnimMaterial1) == 16);
        static_assert(offsetof(PointShadowFaceUBO, windA) == 288 && sizeof(PointShadowFaceUBO::windA) == 16);
        static_assert(offsetof(PointShadowFaceUBO, windB) == 304 && sizeof(PointShadowFaceUBO::windB) == 16);

        // 点光源の切り抜きとディゾルブの配置を288バイトで保つ。
        struct PointShadowAlphaClipUBO
        {
            PointShadowBaseUBO Base;
            float alphaClip[4];
            float dissolveSweep[4];
            float dissolveParams[4];
            uint32_t dissolveProtectBones[4];
        };
        static_assert(sizeof(PointShadowAlphaClipUBO) == 288 && offsetof(PointShadowAlphaClipUBO, Base) == 0);
        static_assert(offsetof(PointShadowAlphaClipUBO, alphaClip) == 224 && sizeof(PointShadowAlphaClipUBO::alphaClip) == 16);
        static_assert(offsetof(PointShadowAlphaClipUBO, dissolveSweep) == 240 && sizeof(PointShadowAlphaClipUBO::dissolveSweep) == 16);
        static_assert(offsetof(PointShadowAlphaClipUBO, dissolveParams) == 256 && sizeof(PointShadowAlphaClipUBO::dissolveParams) == 16);
        static_assert(offsetof(PointShadowAlphaClipUBO, dissolveProtectBones) == 272 && sizeof(PointShadowAlphaClipUBO::dissolveProtectBones) == 16);

        // CSMの既存の224バイトは不透明・切り抜きで共通の配置を保つ。
        struct ShadowBaseUBO
        {
            float lightView[16];
            float lightProjection[16];
            // worldSource[0]=1 の描画はインスタンスではなくこの行列で置く。
            float world[16];
            float worldSource[4];
            float vertexAnimTime[4];
        };
        static_assert(sizeof(ShadowBaseUBO) == 224);
        static_assert(offsetof(ShadowBaseUBO, lightView) == 0 && sizeof(ShadowBaseUBO::lightView) == 64);
        static_assert(offsetof(ShadowBaseUBO, lightProjection) == 64 && sizeof(ShadowBaseUBO::lightProjection) == 64);
        static_assert(offsetof(ShadowBaseUBO, world) == 128 && sizeof(ShadowBaseUBO::world) == 64);
        static_assert(offsetof(ShadowBaseUBO, worldSource) == 192 && sizeof(ShadowBaseUBO::worldSource) == 16);
        static_assert(offsetof(ShadowBaseUBO, vertexAnimTime) == 208 && sizeof(ShadowBaseUBO::vertexAnimTime) == 16);

        // 不透明のCSMには切り抜きの予約欄の後ろへ材質と風を渡す。
        struct ShadowPerObjectUBO
        {
            ShadowBaseUBO Base;
            float reservedAlphaClip[4];
            float vertexAnimMaterial0[4];
            float vertexAnimMaterial1[4];
            float windA[4];
            float windB[4];
        };
        static_assert(sizeof(ShadowPerObjectUBO) == 304 && offsetof(ShadowPerObjectUBO, Base) == 0);
        static_assert(offsetof(ShadowPerObjectUBO, reservedAlphaClip) == 224 && sizeof(ShadowPerObjectUBO::reservedAlphaClip) == 16);
        static_assert(offsetof(ShadowPerObjectUBO, vertexAnimMaterial0) == 240 && sizeof(ShadowPerObjectUBO::vertexAnimMaterial0) == 16);
        static_assert(offsetof(ShadowPerObjectUBO, vertexAnimMaterial1) == 256 && sizeof(ShadowPerObjectUBO::vertexAnimMaterial1) == 16);
        static_assert(offsetof(ShadowPerObjectUBO, windA) == 272 && sizeof(ShadowPerObjectUBO::windA) == 16);
        static_assert(offsetof(ShadowPerObjectUBO, windB) == 288 && sizeof(ShadowPerObjectUBO::windB) == 16);

        // CSMの切り抜きとディゾルブの配置を288バイトで保つ。
        struct ShadowAlphaClipUBO
        {
            ShadowBaseUBO Base;
            float alphaClip[4];
            float dissolveSweep[4];
            float dissolveParams[4];
            uint32_t dissolveProtectBones[4];
        };
        static_assert(sizeof(ShadowAlphaClipUBO) == 288 && offsetof(ShadowAlphaClipUBO, Base) == 0);
        static_assert(offsetof(ShadowAlphaClipUBO, alphaClip) == 224 && sizeof(ShadowAlphaClipUBO::alphaClip) == 16);
        static_assert(offsetof(ShadowAlphaClipUBO, dissolveSweep) == 240 && sizeof(ShadowAlphaClipUBO::dissolveSweep) == 16);
        static_assert(offsetof(ShadowAlphaClipUBO, dissolveParams) == 256 && sizeof(ShadowAlphaClipUBO::dissolveParams) == 16);
        static_assert(offsetof(ShadowAlphaClipUBO, dissolveProtectBones) == 272 && sizeof(ShadowAlphaClipUBO::dissolveProtectBones) == 16);

        constexpr uint32_t CsmImpostorBatchCapacity = 64u;

        // std140 の定数は 4272 バイトに収め、最小の UBO 上限でも 64 本をまとめる。
        struct ImpostorShadowCardData
        {
            float CenterAndHalfSize[4];
            float AxisX[4];
            float AxisY[4];
            float AxisZ[4];
        };
        struct ImpostorShadowUBO
        {
            float LightView[16];
            float LightProjection[16];
            float TowardLight[4];
            float GridAndAtlasSize[4];
            int32_t Layout[4];
            ImpostorShadowCardData Cards[CsmImpostorBatchCapacity];
        };
        static_assert(sizeof(ImpostorShadowCardData) == 64);
        static_assert(offsetof(ImpostorShadowUBO, Cards) == 176 && sizeof(ImpostorShadowUBO) == 4272);

        struct ImpostorShadowAtlasBatch
        {
            const ImpostorShadowAtlas* Atlas = nullptr;
            RHI::TexturePtr Albedo;
            Container::VariableArray<const ImpostorShadowCaster*> Casters;
        };

        BoundingSphere MakeImpostorShadowBounds(const ImpostorShadowCaster& caster)
        {
            return {caster.Center[0], caster.Center[1], caster.Center[2], caster.HalfSize};
        }

        // 材質の解決結果をカスケードと点光源の面の間で共有する。
        struct ShadowAlphaClipMaterial
        {
            RHI::TexturePtr Albedo;
            float Cutoff = 0.0f;
            float Coverage = 1.0f;
            bool bMasked = false;
            bool bSparse = false;
            bool bDissolve = false;
            float DissolveSweep[4] = {};
            float DissolveNoiseScale = 0.0f;
            float DissolveThreshold = 0.0f;
            uint32_t DissolveProtectBones[4] = {};

            bool UsesAlphaClip() const
            {
                return bMasked || bDissolve;
            }
        };

        const MaterialResourceData* GetShadowMaterialData(const ViewRenderContext& context, MaterialHandle handle)
        {
            return handle.IsValid() && context.Resources.Materials ? context.Resources.Materials->GetData(handle) : nullptr;
        }

        ShadowAlphaClipMaterial ResolveShadowAlphaClipMaterial(const ViewRenderContext& context,
                                                              const MaterialResourceData* data,
                                                              const RHI::TexturePtr& defaultWhiteTexture,
                                                              const DrawCommand* command = nullptr)
        {
            ShadowAlphaClipMaterial material;
            if (data)
            {
                material.bDissolve = IsDissolveMaterial(data);
                if (data->Blend == BlendMode::Masked)
                {
                    material.bMasked = true;
                    material.Cutoff = data->AlphaCutoff;
                    material.Coverage = data->ShadingParams[3] >= 0.0f ? data->ShadingParams[3] : 1.0f;
                }
                if (material.UsesAlphaClip())
                {
                    if (data->AlbedoTexture.IsValid() && context.Resources.Textures)
                    {
                        material.Albedo = context.Resources.Textures->GetRHITexturePtr(data->AlbedoTexture);
                        material.bSparse = AnySparseTexture(material.Albedo);
                    }
                    if (material.bDissolve)
                    {
                        if (!material.Albedo)
                        {
                            material.Albedo = defaultWhiteTexture;
                        }
                        std::memcpy(material.DissolveSweep, data->Dissolve.Direction, sizeof(data->Dissolve.Direction));
                        material.DissolveSweep[3] = data->Dissolve.DirectionBias;
                        material.DissolveNoiseScale = data->Dissolve.NoiseScale;
                        const float instanceP0 = command && command->Draw.PayloadKind == DrawPayloadKind::Skinned
                            ? command->Draw.ShadingParams[0] : -1.0f;
                        material.DissolveThreshold = ResolveDissolveThreshold(instanceP0, data);
                        std::memcpy(material.DissolveProtectBones, data->Dissolve.ProtectBoneGroup,
                                    sizeof(material.DissolveProtectBones));
                    }
                }
            }
            return material;
        }

        ShadowAlphaClipMaterial ResolveShadowAlphaClipMaterial(const ViewRenderContext& context,
                                                              MaterialHandle handle,
                                                              const RHI::TexturePtr& defaultWhiteTexture)
        {
            return ResolveShadowAlphaClipMaterial(context, GetShadowMaterialData(context, handle), defaultWhiteTexture);
        }

        ShadowAlphaClipMaterial ResolveShadowAlphaClipMaterial(const ViewRenderContext& context,
                                                              const DrawCommand& command,
                                                              const RHI::TexturePtr& defaultWhiteTexture)
        {
            return ResolveShadowAlphaClipMaterial(context, GetShadowMaterialData(context, command.Draw.MaterialHandle),
                                                  defaultWhiteTexture, &command);
        }

        // 同じ View の描画中は束が変わらない。空なら既存の描画経路だけを使う。
        const RenderExtensionShadowCasterFrame* GetExtensionShadowCasters(const SceneView* sceneView)
        {
            if (!sceneView)
            {
                return nullptr;
            }
            const RenderExtensionShadowCasterFrame& frame =
                sceneView->GetRenderExtensionRegistry().GetShadowCasters();
            return frame.IsEmpty() ? nullptr : &frame;
        }

#if NORVES_ENABLE_LOGGING
        // 確保できなくなった位置から、実際に描くはずだった残りだけを数える。
        template <typename Predicate>
        uint32_t CountRemainingExtensionCasters(const RenderExtensionShadowCasterFrame& frame,
                                                size_t firstDrawIndex,
                                                uint32_t firstInstanceIndex,
                                                const Predicate& mayDraw)
        {
            const auto& draws = frame.GetDraws();
            const auto& instances = frame.GetInstances();
            uint32_t count = 0;
            for (size_t drawIndex = firstDrawIndex; drawIndex < draws.size(); ++drawIndex)
            {
                const RenderExtensionShadowCasterDraw& draw = draws[drawIndex];
                const uint32_t start = drawIndex == firstDrawIndex ? firstInstanceIndex : 0u;
                for (uint32_t instanceIndex = start; instanceIndex < draw.InstanceCount; ++instanceIndex)
                {
                    if (mayDraw(draw, instances[draw.FirstInstance + instanceIndex]))
                    {
                        ++count;
                    }
                }
            }
            return count;
        }
#endif

        bool HasSameShadowAlphaClipValues(const ShadowAlphaClipMaterial& lhs,
                                         const ShadowAlphaClipMaterial& rhs)
        {
            if (lhs.Albedo != rhs.Albedo || lhs.Cutoff != rhs.Cutoff ||
                lhs.Coverage != rhs.Coverage || lhs.bSparse != rhs.bSparse ||
                lhs.bDissolve != rhs.bDissolve || lhs.DissolveNoiseScale != rhs.DissolveNoiseScale ||
                lhs.DissolveThreshold != rhs.DissolveThreshold)
            {
                return false;
            }
            for (uint32_t index = 0; index < 4u; ++index)
            {
                if (lhs.DissolveSweep[index] != rhs.DissolveSweep[index] ||
                    lhs.DissolveProtectBones[index] != rhs.DissolveProtectBones[index])
                {
                    return false;
                }
            }
            return true;
        }

        // CSM を読むのがボリュームのフォグだけのときに描く MegaGeometry の投影物の上限（境界の半径の大きい順）。
        // 荒野の地形の区画・遠景・建物・大岩（約 300）が入り、崖錐の小片（27 万）は入らない
        constexpr uint32_t CsmFogMegaCasterBudget = 384;

        // 世界空間の箱を包む球を作る。非有限のときは呼び出し側で描画を残す。
        bool TryMakeSkinnedPartBoundsSphere(const Math::AABB& worldBounds, BoundingSphere& outSphere)
        {
            const Math::Vector3 center = worldBounds.Center();
            const float radius = worldBounds.HalfExtents().Length();
            if (!std::isfinite(center.x) || !std::isfinite(center.y) ||
                !std::isfinite(center.z) || !std::isfinite(radius))
            {
                return false;
            }

            outSphere = {center.x, center.y, center.z, radius};
            return true;
        }

        // 点光源のキューブの1面（90°の正方形の視錐台）に境界球がかかるか。かからない面へは描かない。
        bool PointShadowFaceMayContainSphere(const PointShadowLightSnapshot& light,
                                             uint32_t faceIndex,
                                             const BoundingSphere& bounds)
        {
            if (!(bounds.Radius > 0.0f) || !std::isfinite(bounds.Radius))
            {
                return true;
            }
            const PointShadowDetail::PointShadowFaceBasis& basis = PointShadowDetail::GetFaceBasis(faceIndex);
            const float px = bounds.CenterX - light.Position.x;
            const float py = bounds.CenterY - light.Position.y;
            const float pz = bounds.CenterZ - light.Position.z;
            const float forward = px * basis.Forward.x + py * basis.Forward.y + pz * basis.Forward.z;
            const float up = px * basis.Up.x + py * basis.Up.y + pz * basis.Up.z;
            // 面の右方向（Forward × Up）。面は軸に沿うので、残りの軸の成分で足りる。
            const float rightX = basis.Forward.y * basis.Up.z - basis.Forward.z * basis.Up.y;
            const float rightY = basis.Forward.z * basis.Up.x - basis.Forward.x * basis.Up.z;
            const float rightZ = basis.Forward.x * basis.Up.y - basis.Forward.y * basis.Up.x;
            const float right = px * rightX + py * rightY + pz * rightZ;
            // 4つの側面（法線 (Forward ± 軸)/√2 が内向き）から球が外へ出きっていなければかかる。
            const float margin = bounds.Radius * 1.41421356f;
            return forward - up >= -margin && forward + up >= -margin &&
                   forward - right >= -margin && forward + right >= -margin;
        }

        // MegaGeometry の投影物になれるメッシュの GPU データ（区画へのコピーが GPU で完了し、影に使う段を持つ）。無ければ null
        const MegaGeometry::MegaMeshGPUData* FindMegaShadowMesh(const MegaGeometryResources& resources,
                                                               MegaGeometry::MegaMeshHandle handle)
        {
            const MegaGeometry::MegaMeshGPUData* gpuData = resources.GetReadyMegaMeshGPUData(handle);
            if (!IsMegaShadowMeshUsable(gpuData))
            {
                return nullptr;
            }
            return gpuData;
        }

        // MegaGeometryの影に使う段の範囲を描く深度描画のコマンドを作る（記述子セットは呼び出し側で用意する）。
        DrawCommand MakeMegaShadowDrawCommand(const MegaShadowCaster& caster,
                                              const MegaShadowRange& range,
                                              const RHI::PipelinePtr& pipeline,
                                              const RHI::DescriptorSetPtr& descriptorSet)
        {
            DrawCommand command;
            command.Type = DrawCommandType::DrawIndexed;
            command.Pipeline = pipeline;
            command.DescriptorSet = descriptorSet;
            command.DescriptorSetSlot = 0;
            command.Draw.PayloadKind = DrawPayloadKind::Mesh2D;
            command.Draw.bCastShadow = true;
            command.Mesh2D.VertexBuffer = caster.VertexBuffer;
            command.Mesh2D.IndexBuffer = caster.IndexBuffer;
            command.Mesh2D.VertexBufferOffsetBytes = caster.VertexBufferOffsetBytes;
            command.Mesh2D.IndexBufferOffsetBytes = caster.IndexBufferOffsetBytes;
            command.Mesh2D.IndexCount = range.IndexCount;
            command.Mesh2D.IndexOffset = range.FirstIndex;
            command.Mesh2D.VertexOffset = 0;
            command.Mesh2D.IndexType = RHI::IndexType::Uint32;
            return command;
        }

        // 拡張の束を、影のパスで使う頂点・インデックス描画へ変える。
        DrawCommand MakeExtensionShadowDrawCommand(const RenderExtensionShadowCasterDraw& draw,
                                                   const RHI::PipelinePtr& pipeline,
                                                   const RHI::DescriptorSetPtr& descriptorSet)
        {
            DrawCommand command;
            command.Type = DrawCommandType::DrawIndexed;
            command.Pipeline = pipeline;
            command.DescriptorSet = descriptorSet;
            command.DescriptorSetSlot = 0;
            command.Draw.PayloadKind = DrawPayloadKind::Mesh2D;
            command.Draw.bCastShadow = true;
            command.Mesh2D.VertexBuffer = draw.VertexBuffer;
            command.Mesh2D.IndexBuffer = draw.IndexBuffer;
            command.Mesh2D.VertexBufferOffsetBytes = 0;
            command.Mesh2D.IndexBufferOffsetBytes = 0;
            command.Mesh2D.IndexCount = draw.IndexCount;
            command.Mesh2D.IndexOffset = draw.FirstIndex;
            command.Mesh2D.VertexOffset = static_cast<int32_t>(draw.VertexOffset);
            command.Mesh2D.IndexType = RHI::IndexType::Uint32;
            return command;
        }

        // マスク用の資源を使えなければ、不透明の定数を借りて描く。
        DynamicUniformAllocator::Allocation AllocateExtensionShadowUniform(
            ViewRenderContext& context,
            const ShadowAlphaClipMaterial& material,
            const RHI::PipelinePtr& alphaPipeline,
            const RHI::SamplerPtr& alphaSampler,
            const DynamicUniformAllocator& alphaAllocator,
            const DynamicUniformAllocator& opaqueAllocator,
            bool& bAlphaClip)
        {
            DynamicUniformAllocator::Allocation allocation;
            bAlphaClip = false;
            if (material.UsesAlphaClip() && material.Albedo && alphaPipeline && alphaSampler &&
                alphaAllocator.IsInitialized())
            {
                allocation = alphaAllocator.Allocate(context.FrameResources);
                bAlphaClip = allocation.IsValid();
            }
            if (!bAlphaClip)
            {
                allocation = opaqueAllocator.Allocate(context.FrameResources);
            }
            return allocation;
        }

        // 行列は定数から読むが、記述子のレイアウトを満たすためインスタンスも結ぶ。
        void BindExtensionShadowResources(const DynamicUniformAllocator::Allocation& allocation,
                                          const ViewRenderContext& context,
                                          uint32_t instanceDataSize,
                                          const ShadowAlphaClipMaterial& material,
                                          const RHI::SamplerPtr& alphaSampler,
                                          bool bAlphaClip)
        {
            allocation.DescriptorSet->BindStorageBuffer(7, context.InstanceDataBuffer, 0, instanceDataSize);
            if (bAlphaClip)
            {
                allocation.DescriptorSet->BindTexture(10, material.Albedo);
                allocation.DescriptorSet->BindSampler(10, alphaSampler);
            }
            allocation.DescriptorSet->Update();
        }

        // 物体IDで引くMeshProxyの境界球
        struct ShadowCasterMeshBounds
        {
            uint64_t ObjectId = 0;
            MeshDataHandle Mesh;
            BoundingSphere Bounds;
        };

        // 点光源とCSMが共有する、影を落とす可視のMeshProxyの境界球を物体ID順に並べる。
        void BuildShadowCasterMeshBounds(
            const Container::VariableArray<MeshProxy>* meshProxies,
            Container::VariableArray<ShadowCasterMeshBounds>& meshBoundsByObject)
        {
            meshBoundsByObject.clear();
            if (meshProxies != nullptr)
            {
                meshBoundsByObject.reserve(meshProxies->size());
                for (const MeshProxy& proxy : *meshProxies)
                {
                    if (!proxy.bVisible || !proxy.bCastShadow)
                    {
                        continue;
                    }
                    ShadowCasterMeshBounds entry;
                    entry.ObjectId = proxy.ObjectId;
                    entry.Mesh = proxy.MeshHandle;
                    entry.Bounds = proxy.WorldBounds;
                    meshBoundsByObject.push_back(entry);
                }
                std::sort(meshBoundsByObject.begin(),
                          meshBoundsByObject.end(),
                          [](const ShadowCasterMeshBounds& lhs, const ShadowCasterMeshBounds& rhs)
                          {
                              return lhs.ObjectId < rhs.ObjectId;
                          });
            }
        }

        BoundingSphere MergeBoundingSpheres(const BoundingSphere& lhs, const BoundingSphere& rhs)
        {
            if (!(lhs.Radius > 0.0f))
            {
                return rhs;
            }
            if (!(rhs.Radius > 0.0f))
            {
                return lhs;
            }
            const float dx = rhs.CenterX - lhs.CenterX;
            const float dy = rhs.CenterY - lhs.CenterY;
            const float dz = rhs.CenterZ - lhs.CenterZ;
            const float distance = std::sqrt(dx * dx + dy * dy + dz * dz);
            if (distance + rhs.Radius <= lhs.Radius)
            {
                return lhs;
            }
            if (distance + lhs.Radius <= rhs.Radius)
            {
                return rhs;
            }
            BoundingSphere merged;
            merged.Radius = 0.5f * (distance + lhs.Radius + rhs.Radius);
            const float t = distance > 0.0f ? (merged.Radius - lhs.Radius) / distance : 0.0f;
            merged.CenterX = lhs.CenterX + dx * t;
            merged.CenterY = lhs.CenterY + dy * t;
            merged.CenterZ = lhs.CenterZ + dz * t;
            return merged;
        }

        // 描画コマンドのワールド境界球を求める。求められないときはfalse（選別せずに描く）。
        // インスタンシング描画は同じメッシュを持つ影を落とすMeshProxyの境界球をすべて包む球にする。
        bool ResolveShadowCasterDrawBounds(
            const DrawCommand& command,
            const Container::VariableArray<ShadowCasterMeshBounds>& meshBoundsByObject,
            const Container::VariableArray<SkinnedMeshProxy>* skinnedMeshProxies,
            BoundingSphere& outBounds)
        {
            if (command.Draw.PayloadKind == DrawPayloadKind::Skinned)
            {
                if (skinnedMeshProxies == nullptr)
                {
                    return false;
                }
                for (const SkinnedMeshProxy& proxy : *skinnedMeshProxies)
                {
                    if (proxy.ComponentId == command.Draw.SourceMeshComponentId)
                    {
                        return BuildSkinnedShadowCasterWorldBounds(proxy, outBounds);
                    }
                }
                return false;
            }

            if (command.Draw.bInstanced || command.Draw.InstanceCount != 1)
            {
                BoundingSphere merged;
                bool bFound = false;
                for (const ShadowCasterMeshBounds& entry : meshBoundsByObject)
                {
                    if (entry.Mesh == command.Draw.MeshHandle)
                    {
                        merged = MergeBoundingSpheres(merged, entry.Bounds);
                        bFound = true;
                    }
                }
                outBounds = merged;
                return bFound && merged.Radius > 0.0f;
            }

            const auto found = std::lower_bound(
                meshBoundsByObject.begin(),
                meshBoundsByObject.end(),
                command.Draw.ObjectId,
                [](const ShadowCasterMeshBounds& entry, uint64_t objectId)
                {
                    return entry.ObjectId < objectId;
                });
            for (auto it = found;
                 it != meshBoundsByObject.end() && it->ObjectId == command.Draw.ObjectId;
                 ++it)
            {
                if (it->Mesh == command.Draw.MeshHandle)
                {
                    outBounds = it->Bounds;
                    return outBounds.Radius > 0.0f;
                }
            }
            return false;
        }
    } // namespace

    /**
     * @brief CSM・点光源のキューブへ描く MegaGeometry の投影物を、RenderThread の写しの席ごとに保つ
     *
     * 写し（MegaGeometryMirror）が前に見た版から数えた変わった席だけを直し、範囲の AABB（ShadowCasterRangeSet）も
     * その席だけ置き直す。直せない（全部が変わった・別の写し・席を持たない proxy の番号と重なる）ときと、全量の同期
     * （写しが無い）のときだけ全部を作り直す。メッシュの GPU データは同期のたびにメッシュごとに 1 回引き、
     * 描けるかどうか・境界が変わったメッシュがあれば、全部の席の範囲を置き直す（読み込みの完了のときだけ起きる）。
     */
    struct ShadowMapMegaCasterCache
    {
        struct Entry
        {
            float World[16] = {};
            MegaGeometry::MegaMeshHandle Handle;
            // proxy が有効で影を落とす
            bool bCastShadow = false;
        };

        struct MeshState
        {
            MegaGeometry::MegaMeshHandle Handle;
            // 同期で引いた、投影物になれる GPU データ（なれなければ null）
            const MegaGeometry::MegaMeshGPUData* GpuData = nullptr;
            BoundingSphere TotalBounds;
        };

        // 席（SceneSlot）で引く投影物（0 は使わない）と、席を持たない proxy（範囲の番号は UnslottedBase + 位置）
        Container::VariableArray<Entry> Slots;
        Container::VariableArray<Entry> Unslotted;
        uint32_t UnslottedBase = 1;
        Container::UnorderedMap<uint64_t, MeshState> Meshes;
        ShadowCasterRangeSet Ranges;
        // 前に見た写しと版（全量の同期で作ったときは bFromMirror が false）
        const MegaGeometryMirror* Source = nullptr;
        uint64_t Generation = 0;
        uint64_t Revision = 0;
        bool bFromMirror = false;
        bool bValid = false;

        // CSM をフォグだけが読むときに描く投影物の番号（境界の半径の大きい順に上限まで。席の順に並べる）。
        // 作り直し・メッシュの変化で選び直し、席の差分では選んでいない席が上限の半径以上になったときだけ選び直す
        Container::VariableArray<uint32_t> FogIds;
        Container::VariableArray<uint8_t> FogSelected;
        float FogCutRadius = 0.0f;
        uint32_t FogDropped = 0;
        bool bFogDirty = true;

        void Clear()
        {
            FogIds.clear();
            FogSelected.clear();
            FogCutRadius = 0.0f;
            FogDropped = 0;
            bFogDirty = true;
            Slots.clear();
            Unslotted.clear();
            UnslottedBase = 1;
            Meshes.clear();
            Ranges.Clear();
            Source = nullptr;
            Generation = 0;
            Revision = 0;
            bFromMirror = false;
            bValid = false;
        }

        void AddMesh(const MegaGeometryResources& resources, MegaGeometry::MegaMeshHandle handle)
        {
            if (Meshes.find(handle.Id) != Meshes.end())
            {
                return;
            }
            MeshState state;
            state.Handle = handle;
            state.GpuData = FindMegaShadowMesh(resources, handle);
            if (state.GpuData)
            {
                state.TotalBounds = state.GpuData->TotalBounds;
            }
            Meshes.emplace(handle.Id, state);
        }

        void MakeEntry(const MegaGeometryResources& resources, const MegaGeometryProxy* proxy, Entry& out)
        {
            out = Entry{};
            if (!proxy || !proxy->IsValid() || !proxy->bCastShadow)
            {
                return;
            }
            std::memcpy(out.World, &proxy->WorldTransform, sizeof(out.World));
            out.Handle = proxy->MegaMeshHandle;
            out.bCastShadow = true;
            AddMesh(resources, out.Handle);
        }

        // 投影物 1 つの範囲を置き直す（描けない物は外す）
        void Place(uint32_t id, const Entry& entry)
        {
            const auto mesh = entry.bCastShadow ? Meshes.find(entry.Handle.Id) : Meshes.end();
            if (mesh == Meshes.end() || !mesh->second.GpuData)
            {
                Ranges.Remove(id);
                return;
            }
            const BoundingSphere bounds = TransformMegaBounds(mesh->second.TotalBounds, entry.World);
            if (!IsDrawableMegaBounds(bounds))
            {
                Ranges.Remove(id);
                return;
            }
            Ranges.Set(id, bounds);
        }

        // 番号（席、または UnslottedBase + 位置）の投影物
        const Entry* FindEntry(uint32_t id) const
        {
            if (id < Slots.size())
            {
                return id != 0 ? &Slots[id] : nullptr;
            }
            if (id >= UnslottedBase && id - UnslottedBase < Unslotted.size())
            {
                return &Unslotted[id - UnslottedBase];
            }
            return nullptr;
        }

        // 描ける投影物の世界の境界の半径（描けなければ負）
        float EntryRadius(const Entry& entry) const
        {
            const auto mesh = entry.bCastShadow ? Meshes.find(entry.Handle.Id) : Meshes.end();
            if (mesh == Meshes.end() || !mesh->second.GpuData)
            {
                return -1.0f;
            }
            const BoundingSphere bounds = TransformMegaBounds(mesh->second.TotalBounds, entry.World);
            return IsDrawableMegaBounds(bounds) ? bounds.Radius : -1.0f;
        }

        // 席の差分で直した席が、選んでいないのに上限の半径以上なら選び直す
        void MarkFogPatched(uint32_t slot)
        {
            if (bFogDirty || (slot < FogSelected.size() && FogSelected[slot] != 0))
            {
                return;
            }
            const float radius = EntryRadius(Slots[slot]);
            bFogDirty = radius >= 0.0f && radius >= FogCutRadius;
        }

        // フォグだけが読む CSM の投影物を選ぶ（選び直しが要るときだけ）
        void UpdateFogSelection(uint32_t budget)
        {
            if (!bFogDirty)
            {
                return;
            }
            bFogDirty = false;
            struct Candidate
            {
                float Radius = 0.0f;
                uint32_t Id = 0;
            };
            Container::VariableArray<Candidate> candidates;
            candidates.reserve(Slots.size() + Unslotted.size());
            const auto consider = [&](uint32_t id, const Entry& entry)
            {
                const float radius = EntryRadius(entry);
                if (radius >= 0.0f)
                {
                    candidates.push_back({radius, id});
                }
            };
            for (size_t slot = 1; slot < Slots.size(); ++slot)
            {
                consider(static_cast<uint32_t>(slot), Slots[slot]);
            }
            for (size_t index = 0; index < Unslotted.size(); ++index)
            {
                consider(UnslottedBase + static_cast<uint32_t>(index), Unslotted[index]);
            }
            FogDropped = 0;
            FogCutRadius = 0.0f;
            if (candidates.size() > budget)
            {
                std::nth_element(candidates.begin(),
                                 candidates.begin() + budget,
                                 candidates.end(),
                                 [](const Candidate& a, const Candidate& b)
                                 { return a.Radius > b.Radius || (a.Radius == b.Radius && a.Id < b.Id); });
                FogDropped = static_cast<uint32_t>(candidates.size() - budget);
                candidates.resize(budget);
                FogCutRadius = candidates.front().Radius;
                for (const Candidate& candidate : candidates)
                {
                    FogCutRadius = std::min(FogCutRadius, candidate.Radius);
                }
            }
            FogIds.clear();
            // 席の差分で Slots は UnslottedBase を越えて伸びることがある（Unslotted が空のとき）
            FogSelected.assign(std::max(Slots.size(), static_cast<size_t>(UnslottedBase) + Unslotted.size()), 0u);
            for (const Candidate& candidate : candidates)
            {
                FogIds.push_back(candidate.Id);
                FogSelected[candidate.Id] = 1u;
            }
            std::sort(FogIds.begin(), FogIds.end());
        }

        void PlaceAll()
        {
            bFogDirty = true;
            for (size_t slot = 1; slot < Slots.size(); ++slot)
            {
                Place(static_cast<uint32_t>(slot), Slots[slot]);
            }
            for (size_t index = 0; index < Unslotted.size(); ++index)
            {
                Place(UnslottedBase + static_cast<uint32_t>(index), Unslotted[index]);
            }
        }

        // メッシュの GPU データを引き直す。描けるかどうか・境界が変わったメッシュがあれば true
        bool RefreshMeshes(const MegaGeometryResources& resources)
        {
            bool bChanged = false;
            for (auto& [id, state] : Meshes)
            {
                const MegaGeometry::MegaMeshGPUData* gpuData = FindMegaShadowMesh(resources, state.Handle);
                if ((gpuData == nullptr) != (state.GpuData == nullptr) ||
                    (gpuData && std::memcmp(&gpuData->TotalBounds, &state.TotalBounds, sizeof(BoundingSphere)) != 0))
                {
                    bChanged = true;
                }
                state.GpuData = gpuData;
                if (gpuData)
                {
                    state.TotalBounds = gpuData->TotalBounds;
                }
            }
            return bChanged;
        }

        // 全部を作り直す（mirror が null なら全量の同期の配列から、席を使わずに並びの番号で置く）
        void Rebuild(const MegaGeometryResources& resources,
                     const MegaGeometryMirror* mirror,
                     const Container::VariableArray<MegaGeometryProxy>* proxies)
        {
            Clear();
            if (proxies)
            {
                for (const MegaGeometryProxy& proxy : *proxies)
                {
                    if (mirror && proxy.SceneSlot != 0)
                    {
                        if (proxy.SceneSlot >= Slots.size())
                        {
                            Slots.resize(static_cast<size_t>(proxy.SceneSlot) + 1u);
                        }
                        MakeEntry(resources, &proxy, Slots[proxy.SceneSlot]);
                        continue;
                    }
                    Unslotted.emplace_back();
                    MakeEntry(resources, &proxy, Unslotted.back());
                }
            }
            UnslottedBase = static_cast<uint32_t>(std::max<size_t>(Slots.size(), 1u));
            Source = mirror;
            bFromMirror = mirror != nullptr;
            Generation = mirror ? mirror->GetGeneration() : 0;
            Revision = mirror ? mirror->GetRevision() : 0;
            bValid = true;
            PlaceAll();
        }

        void Sync(const ViewRenderContext& context)
        {
            const MegaGeometryResources& resources = *context.Resources.MegaGeometry;
            const MegaGeometryMirror* mirror =
                context.SnapshotMegaChangedSlots != nullptr ? context.SnapshotMegaMirror : nullptr;
            if (!mirror)
            {
                // 全量の同期: 写しが無いので、毎フレーム全部を作り直す
                Rebuild(resources, nullptr, context.SnapshotMegaGeometryProxies);
                return;
            }
            const bool bMeshChanged = RefreshMeshes(resources);
            const bool bSameSource = bValid && bFromMirror && Source == mirror && Generation == mirror->GetGeneration();
            if (bSameSource && Revision == mirror->GetRevision())
            {
                if (bMeshChanged)
                {
                    PlaceAll();
                }
                return;
            }
            if (bSameSource && mirror->CanPatchFrom(Revision))
            {
                // 前に見た版から数えた変わった席だけを直す（外れた席は写しに無いので投影物でなくなる）
                const Container::VariableArray<uint32_t>& changedSlots = mirror->GetChangedSlots();
                bool bOverlapsUnslotted = false;
                for (const uint32_t slot : changedSlots)
                {
                    bOverlapsUnslotted = bOverlapsUnslotted || (!Unslotted.empty() && slot >= UnslottedBase);
                }
                if (!bOverlapsUnslotted)
                {
                    for (const uint32_t slot : changedSlots)
                    {
                        if (slot == 0)
                        {
                            continue;
                        }
                        if (slot >= Slots.size())
                        {
                            Slots.resize(static_cast<size_t>(slot) + 1u);
                        }
                        MakeEntry(resources, mirror->FindBySlot(slot), Slots[slot]);
                        Place(slot, Slots[slot]);
                        MarkFogPatched(slot);
                    }
                    Revision = mirror->GetRevision();
                    if (bMeshChanged)
                    {
                        PlaceAll();
                    }
                    return;
                }
            }
            // 直せない（全部が変わった・前に見た版から数えていない・別の写し）ので作り直す
            Rebuild(resources, mirror, &mirror->GetProxies());
        }
    };

    namespace
    {
        // 投影物の写しを同期し、CSM の深度範囲と描画に使える投影物の数を返す（描けない構成は 0）
        uint32_t SyncMegaShadowCasters(Container::TUniquePtr<ShadowMapMegaCasterCache>& cache,
                                       const ViewRenderContext& context,
                                       uint32_t instanceDataSize)
        {
            if (!context.SnapshotMegaGeometryProxies || !context.Resources.MegaGeometry)
            {
                if (cache)
                {
                    cache->Clear();
                }
                return 0u;
            }
            if (!cache)
            {
                cache = Container::MakeUnique<ShadowMapMegaCasterCache>();
            }
            cache->Sync(context);
            // インスタンスのバッファは読まないが記述子のレイアウトを満たすために結ぶので、無ければ描かない
            if (!context.InstanceDataBuffer || instanceDataSize == 0)
            {
                return 0u;
            }
            return cache->Ranges.GetCount();
        }

        // 影を落とす MegaGeometry（岩・小屋など）の描画の一覧を、席ごとの写しから作る（描くフレームだけ）。GBuffer ではクラスタ単位で
        // GPU が LOD を選ぶが、影へはメッシュが指定した段（既定は LOD0）か、それより粗く 1 回の範囲で描ける段を描く（読み込んだ
        // モデルは LOD0 だけを持ち、実行時に作る階層も段ごとに頂点の基点が違ううえ簡略化に失敗した群を飛ばすため、
        // 1 段を 1 回の範囲で描けない。手続きで作る球は粗い段を連続した範囲として持ち、テクセルに見合う段を使う）。
        // 行列は MegaGeometryPass と同じくプロキシの行列をそのままシェーダーへ渡す
        // ids を渡したときは、その番号（席の順）の投影物だけを集める
        void CollectMegaShadowCasters(const ShadowMapMegaCasterCache& cache,
                                      Container::VariableArray<MegaShadowCaster>& outCasters,
                                      const Container::VariableArray<uint32_t>* ids = nullptr)
        {
            outCasters.clear();
            outCasters.reserve(ids != nullptr ? ids->size() : cache.Ranges.GetCount());
            const auto append = [&](const ShadowMapMegaCasterCache::Entry& entry)
            {
                const auto mesh = entry.bCastShadow ? cache.Meshes.find(entry.Handle.Id) : cache.Meshes.end();
                const MegaGeometry::MegaMeshGPUData* gpuData = mesh != cache.Meshes.end() ? mesh->second.GpuData : nullptr;
                MegaShadowCaster caster;
                if (TryMakeMegaShadowCaster(entry.World, entry.bCastShadow, gpuData, entry.Handle.Id, caster))
                {
                    outCasters.push_back(caster);
                }
            };
            if (ids != nullptr)
            {
                for (const uint32_t id : *ids)
                {
                    if (const ShadowMapMegaCasterCache::Entry* entry = cache.FindEntry(id))
                    {
                        append(*entry);
                    }
                }
                return;
            }
            for (size_t slot = 1; slot < cache.Slots.size(); ++slot)
            {
                append(cache.Slots[slot]);
            }
            for (const ShadowMapMegaCasterCache::Entry& entry : cache.Unslotted)
            {
                append(entry);
            }
        }
    } // namespace

    // PlanShadowFrame が作るフレームの行列。Execute が描画の定数に使う
    struct ShadowMapFramePlan
    {
        CascadedShadowMatrixResult Cascades;
        ShadowCasterBudgetWarnings MegaBudgetWarnings;
        // 最後に記録した分割の λ。フレームをまたいで保持し、変わったときだけ記録する。
        float LoggedSplitLambda = -1.0f;
#if NORVES_ENABLE_LOGGING
        bool LoggedSunShadowAutoDisabled = false;
        uint32_t LoggedVsmOverBudgetMeshes = 0;
        uint32_t LoggedVsmBudget = 0;
        // パスが所有する計画に前回の描画数と候補数を保ち、変わったときだけ記録する。
        uint32_t LoggedCasterDraws[PhysicalLightingShadowCascadeCount] = {~0u, ~0u, ~0u, ~0u};
        uint32_t LoggedCasterCandidates = ~0u;
        uint32_t LoggedAlphaClipDraws[PhysicalLightingShadowCascadeCount] = {~0u, ~0u, ~0u, ~0u};
        uint32_t LoggedAlphaClipFallback = ~0u;
        uint32_t LoggedPointAlphaClipDraws = ~0u;
        uint32_t LoggedPointAlphaClipFallback = ~0u;
        // 拡張の束が一度も無い間はログを出さない。
        uint32_t LoggedExtensionDraws[PhysicalLightingShadowCascadeCount] = {};
        uint32_t LoggedExtensionMasked = 0;
        uint32_t LoggedExtensionFallback = 0;
        uint32_t LoggedExtensionOmitted = 0;
        uint32_t LoggedPointExtensionDraws = 0;
        uint32_t LoggedPointExtensionMasked = 0;
        uint32_t LoggedPointExtensionFallback = 0;
        uint32_t LoggedPointExtensionOmitted = 0;
        // インポスターが無い間は記録せず、描いた後に空になった変化も記録する。
        uint32_t LoggedImpostorDraws[PhysicalLightingShadowCascadeCount] = {};
        uint32_t LoggedImpostorCasters[PhysicalLightingShadowCascadeCount] = {};
        uint32_t LoggedImpostorOmitted[PhysicalLightingShadowCascadeCount] = {};
#endif
        // 同じ束の材質を CSM と点光源で共有する。描画が終わったら参照を手放す。
        Container::VariableArray<ShadowAlphaClipMaterial> ExtensionMaterials;
        // 1回の記録で詰めた時刻と風をCSM・点光源の全描画へ渡す。
        float VertexAnimTime[4] = {};
        float WindA[4] = {};
        float WindB[4] = {};
        float LightView[PhysicalLightingShadowCascadeCount][16] = {};
        float LightProjection[PhysicalLightingShadowCascadeCount][16] = {};
        uint32_t MegaCasterCount = 0u;
        uint32_t InstanceDataSize = 0u;
        // 作ってから Execute がまだ読んでいない
        bool bPlanned = false;
    };

    ShadowMapPass::ShadowMapPass(const ShadowMapPassSettings &settings)
        : m_Settings(settings)
    {
    }

    ShadowMapPass::~ShadowMapPass()
    {
        Shutdown();
    }

    namespace
    {
        // 設定時と再利用の判定時に、CSM の一辺を同じ範囲に収める。
        constexpr uint32_t ClampShadowMapResolution(uint32_t resolution)
        {
            return std::clamp(resolution, 256u, 8192u);
        }

        // 設定時と再利用の判定時に、点光源の影の一面を同じ範囲に収める。
        constexpr uint32_t ClampPointShadowResolution(uint32_t resolution)
        {
            return std::clamp(resolution, 64u, 4096u);
        }
    } // namespace

    void ShadowMapPass::SetResolution(uint32_t resolution)
    {
        resolution = ClampShadowMapResolution(resolution);
        if (resolution == m_Settings.Resolution)
        {
            return;
        }
        m_Settings.Resolution = resolution;
        if (!m_bInitialized)
        {
            return;
        }

        m_ShadowMapHandle = {};
        m_ShadowFramebuffers.clear();
        m_ShadowMapTexture.reset();
        m_bShadowMapTargetsFailed = false;
        if (m_FramePlan)
        {
            m_FramePlan->bPlanned = false;
        }
    }

    void ShadowMapPass::SetPointShadowResolution(uint32_t resolution)
    {
        resolution = ClampPointShadowResolution(resolution);
        if (resolution == m_Settings.PointShadowResolution)
        {
            return;
        }
        m_Settings.PointShadowResolution = resolution;
        if (!m_bInitialized)
        {
            return;
        }

        m_PointShadowCubeHandle = {};
        m_PointShadowFramebuffers.clear();
        m_PointShadowCubeTexture.reset();
        m_bPointShadowResourcesFailed = false;
    }

    void ShadowMapPass::SetMaxDistanceLimit(float limit)
    {
        m_MaxDistanceLimit = std::isfinite(limit) && limit > 0.0f ? limit : 0.0f;
    }

    namespace
    {
        // CreateShadowTargets は深度配列と同じ寸法のフレームバッファを全層分まとめて渡すため、寸法は配列で確認する。
        bool HasShadowTargets(const RHI::TexturePtr& texture, const Container::VariableArray<RHI::FramebufferPtr>& framebuffers,
                              uint32_t resolution, uint32_t layerCount)
        {
            return texture && texture->GetWidth() == resolution && texture->GetHeight() == resolution &&
                   framebuffers.size() == layerCount;
        }

        /** @brief 深度配列と全層のフレームバッファを作り、すべて揃ったときだけ渡します。 */
        bool CreateShadowTargets(RHI::IDevice& device, const RHI::RenderPassPtr& renderPass,
                                 const RHI::TextureDesc& desc, RHI::TexturePtr& outTexture,
                                 Container::VariableArray<RHI::FramebufferPtr>& outFramebuffers)
        {
            try
            {
                RHI::TexturePtr texture = device.CreateTexture(desc);
                if (!texture)
                {
                    return false;
                }

                RHI::FramebufferDesc fbDesc;
                fbDesc.renderPass = renderPass;
                fbDesc.depthStencilTarget = texture;
                fbDesc.width = desc.Width;
                fbDesc.height = desc.Height;
                const uint32_t layerCount = desc.ArraySize * (desc.IsCubemap ? PointShadowFaceCount : 1u);
                Container::VariableArray<RHI::FramebufferPtr> framebuffers;
                framebuffers.reserve(layerCount);
                for (uint32_t layer = 0; layer < layerCount; ++layer)
                {
                    fbDesc.depthStencilArrayLayer = layer;
                    RHI::FramebufferPtr framebuffer = device.CreateFramebuffer(fbDesc);
                    if (!framebuffer)
                    {
                        return false;
                    }
                    framebuffers.push_back(std::move(framebuffer));
                }
                outTexture = std::move(texture);
                outFramebuffers = std::move(framebuffers);
                return true;
            }
            catch (...)
            {
                // RHI が確保失敗を例外で伝えた場合も、呼び出し元で失敗を記録して影を省く。
                return false;
            }
        }
    } // namespace

    bool ShadowMapPass::HasShadowMapTargetsFor(uint32_t resolution) const
    {
        return HasShadowTargets(m_ShadowMapTexture, m_ShadowFramebuffers,
                                ClampShadowMapResolution(resolution), CSM_CASCADE_COUNT);
    }

    bool ShadowMapPass::EnsureShadowMapTargets()
    {
        // コンストラクタに範囲外の解像度を渡した場合も、SetResolution で変更するまでは作成時の寸法を保つ。
        if (HasShadowMapTargetsFor(m_Settings.Resolution) ||
            (m_ShadowMapTexture && m_Settings.Resolution != ClampShadowMapResolution(m_Settings.Resolution)))
        {
            return true;
        }
        if (m_bShadowMapTargetsFailed || !m_Device || !m_ShadowRenderPass)
        {
            return false;
        }

        RHI::TextureDesc desc = RHI::TextureDesc::DepthStencil(
            m_Settings.Resolution, m_Settings.Resolution, m_Settings.DepthFormat, "ShadowMap");
        desc.ArraySize = CSM_CASCADE_COUNT;
        if (!CreateShadowTargets(*m_Device, m_ShadowRenderPass, desc, m_ShadowMapTexture, m_ShadowFramebuffers))
        {
            NORVES_LOG_ERROR("ShadowMapPass", "CSM の深度配列またはフレームバッファを作成できません resolution=%u",
                             m_Settings.Resolution);
            m_bShadowMapTargetsFailed = true;
            return false;
        }
        return true;
    }

    bool ShadowMapPass::Initialize(ViewRenderContext &context)
    {
        if (m_bInitialized)
        {
            return true;
        }

        const auto failInitialize = [this]()
        {
            Shutdown();
            return false;
        };

        if (!context.Device)
        {
            NORVES_LOG_ERROR("ShadowMapPass", "Device is null");
            return failInitialize();
        }

        m_Device = context.Device;

        // アルベドのないディゾルブ材質も切り抜きの経路へ渡せるよう、白を用意する。
        RHI::TextureDesc whiteDesc;
        whiteDesc.Width = 1;
        whiteDesc.Height = 1;
        whiteDesc.TextureFormat = RHI::Format::R8G8B8A8_UNORM;
        whiteDesc.Usage = RHI::ResourceUsage::ShaderRead;
        whiteDesc.DebugName = "ShadowDefaultWhite1x1";
        m_DefaultWhiteTexture = m_Device->CreateTexture(whiteDesc);
        if (!m_DefaultWhiteTexture)
        {
            NORVES_LOG_ERROR("ShadowMapPass", "影の既定の白テクスチャを作成できません");
            return failInitialize();
        }
        uint8_t whitePixel[4] = {255, 255, 255, 255};
        m_DefaultWhiteTexture->Update(whitePixel, 4, 4);

        // ========================================
        // シャドウ用シェーダーの作成
        // ========================================
        if (!context.ShaderMgr)
        {
            NORVES_LOG_ERROR("ShadowMapPass", "ShaderManager is null");
            return failInitialize();
        }

        m_ShadowVertexShader = context.ShaderMgr->LoadShader("shadow.vert", RHI::ShaderStage::Vertex);
        if (!m_ShadowVertexShader)
        {
            NORVES_LOG_ERROR("ShadowMapPass", "Failed to create shadow vertex shader");
            return failInitialize();
        }

        m_SkinnedShadowVertexShader =
            context.ShaderMgr->LoadShader("skinned_shadow.vert", RHI::ShaderStage::Vertex);
        if (!m_SkinnedShadowVertexShader)
        {
            NORVES_LOG_ERROR("ShadowMapPass", "Failed to create skinned shadow vertex shader");
            return failInitialize();
        }
        m_ShadowFragmentShader = context.ShaderMgr->LoadShader("shadow.frag", RHI::ShaderStage::Pixel);
        if (!m_ShadowFragmentShader)
        {
            NORVES_LOG_ERROR("ShadowMapPass", "Failed to create shadow fragment shader");
            return failInitialize();
        }

        RHI::SamplerDesc shadowSamplerDesc;
        shadowSamplerDesc.filterMin = RHI::FilterMode::Linear;
        shadowSamplerDesc.filterMag = RHI::FilterMode::Linear;
        shadowSamplerDesc.filterMip = RHI::FilterMode::Point;
        shadowSamplerDesc.addressU = RHI::TextureAddressMode::Clamp;
        shadowSamplerDesc.addressV = RHI::TextureAddressMode::Clamp;
        shadowSamplerDesc.addressW = RHI::TextureAddressMode::Clamp;
        m_ShadowSampler = m_Device->CreateSampler(shadowSamplerDesc);
        if (!m_ShadowSampler)
        {
            NORVES_LOG_ERROR("ShadowMapPass", "Failed to create shadow sampler");
            return failInitialize();
        }

        // ========================================
        // 深度オンリーレンダーパス作成
        // ========================================
        RHI::RenderPassDesc rpDesc;
        rpDesc.hasDepthStencil = true;
        rpDesc.depthStencilAttachment.format = m_Settings.DepthFormat;
        rpDesc.depthStencilAttachment.isDepthStencil = true;
        rpDesc.depthStencilAttachment.clear = true;
        rpDesc.depthStencilAttachment.clearDepth = 1.0f;
        rpDesc.depthStencilAttachment.clearStencil = 0;
        rpDesc.depthStencilAttachment.loadOp = RHI::AttachmentLoadOp::Clear;
        rpDesc.depthStencilAttachment.storeOp = RHI::AttachmentStoreOp::Store;
        rpDesc.depthStencilAttachment.initialState = RHI::ResourceState::Undefined;
        rpDesc.depthStencilAttachment.finalState = RHI::ResourceState::ShaderResource;

        m_ShadowRenderPass = m_Device->CreateRenderPass(rpDesc);
        if (!m_ShadowRenderPass)
        {
            NORVES_LOG_ERROR("ShadowMapPass", "Failed to create shadow render pass");
            return failInitialize();
        }

        if (!EnsureShadowMapTargets())
        {
            return failInitialize();
        }

        // ========================================
        // DynamicUniformAllocator初期化
        // ========================================
        {
            // 既存の224バイト・切り抜きの予約16バイト・材質と風64バイトの計304バイト。
            // 定数と記述子セットは描画ごと・カスケードごとに FrameResources から借りる（数の上限は無い）
            constexpr uint32_t UBO_SIZE = sizeof(ShadowPerObjectUBO);

            RHI::DescriptorSetDesc uboDescSetDesc;
            RHI::DescriptorBinding uboBinding;
            uboBinding.binding = 0;
            uboBinding.type = RHI::ResourceBindType::ConstantBuffer;
            uboBinding.stages = RHI::ShaderStage::Vertex;
            uboDescSetDesc.bindings.push_back(uboBinding);

            RHI::DescriptorBinding instanceBinding;
            instanceBinding.binding = 7;
            instanceBinding.type = RHI::ResourceBindType::StructuredBuffer;
            instanceBinding.stages = RHI::ShaderStage::Vertex;
            uboDescSetDesc.bindings.push_back(instanceBinding);

            for (uint32_t bindingIndex = 8; bindingIndex <= 9; ++bindingIndex)
            {
                RHI::DescriptorBinding storageBinding;
                storageBinding.binding = bindingIndex;
                storageBinding.type = RHI::ResourceBindType::StructuredBuffer;
                storageBinding.stages = RHI::ShaderStage::Vertex;
                uboDescSetDesc.bindings.push_back(storageBinding);
            }
            if (!m_UniformAllocator.Initialize(m_Device, UBO_SIZE, uboDescSetDesc))
            {
                NORVES_LOG_ERROR("ShadowMapPass", "Failed to initialize DynamicUniformAllocator");
                return failInitialize();
            }
        }

        // ========================================
        // パイプライン作成（深度オンリー）
        // ========================================
        RHI::GraphicsPipelineDesc pipelineDesc;
        pipelineDesc.vertexShader = m_ShadowVertexShader;
        pipelineDesc.pixelShader = m_ShadowFragmentShader;
        pipelineDesc.primitiveTopology = RHI::PrimitiveTopology::TriangleList;

        // 頂点入力レイアウト（GBufferPassと同じ: Position + Normal）
        RHI::VertexBindingDesc vertexBinding;
        vertexBinding.binding = 0;
        vertexBinding.stride = sizeof(Mesh3DVertex);
        vertexBinding.inputRate = RHI::VertexInputRate::Vertex;
        pipelineDesc.vertexBindings.push_back(vertexBinding);

        // Position: location=0, vec3
        RHI::VertexAttributeDesc posAttr;
        posAttr.location = 0;
        posAttr.binding = 0;
        posAttr.format = RHI::Format::R32G32B32_FLOAT;
        posAttr.offset = 0;
        pipelineDesc.vertexAttributes.push_back(posAttr);

        // Normal: location=1, vec3（頂点レイアウト一致のため含む）
        RHI::VertexAttributeDesc normalAttr;
        normalAttr.location = 1;
        normalAttr.binding = 0;
        normalAttr.format = RHI::Format::R32G32B32_FLOAT;
        normalAttr.offset = sizeof(float) * 3;
        pipelineDesc.vertexAttributes.push_back(normalAttr);

        // ラスタライザ
        pipelineDesc.rasterState.polygonMode = RHI::PolygonMode::Fill;
        // Shadow casters are allowed to face away from the light; the fixture and
        // two-sided materials must still contribute to the depth map.
        pipelineDesc.rasterState.cullMode = RHI::CullMode::None;
        pipelineDesc.rasterState.frontFace = RHI::FrontFace::Clockwise;
        pipelineDesc.rasterState.lineWidth = 1.0f;

        // デプステスト有効
        pipelineDesc.depthStencilState.depthTestEnable = true;
        pipelineDesc.depthStencilState.depthWriteEnable = true;
        pipelineDesc.depthStencilState.depthCompareOp = RHI::CompareOp::Less;

        // カラーアタッチメントなし（深度描画のみ）

        pipelineDesc.renderPass = m_ShadowRenderPass;

        // ディスクリプタセットレイアウト（set=0: UBO）
        RHI::DescriptorSetDesc dsDesc;
        RHI::DescriptorBinding dsUboBinding;
        dsUboBinding.binding = 0;
        dsUboBinding.type = RHI::ResourceBindType::ConstantBuffer;
        dsUboBinding.stages = RHI::ShaderStage::Vertex;
        dsDesc.bindings.push_back(dsUboBinding);

        RHI::DescriptorBinding instanceBinding;
        instanceBinding.binding = 7;
        instanceBinding.type = RHI::ResourceBindType::StructuredBuffer;
        instanceBinding.stages = RHI::ShaderStage::Vertex;
        dsDesc.bindings.push_back(instanceBinding);

        for (uint32_t bindingIndex = 8; bindingIndex <= 9; ++bindingIndex)
        {
            RHI::DescriptorBinding storageBinding;
            storageBinding.binding = bindingIndex;
            storageBinding.type = RHI::ResourceBindType::StructuredBuffer;
            storageBinding.stages = RHI::ShaderStage::Vertex;
            dsDesc.bindings.push_back(storageBinding);
        }
        pipelineDesc.descriptorSetLayouts.push_back(dsDesc);

        m_ShadowPipeline = m_Device->CreateGraphicsPipeline(pipelineDesc);
        if (!m_ShadowPipeline)
        {
            NORVES_LOG_ERROR("ShadowMapPass", "Failed to create shadow pipeline");
            return failInitialize();
        }

        RHI::GraphicsPipelineDesc skinnedPipelineDesc = pipelineDesc;
        skinnedPipelineDesc.vertexShader = m_SkinnedShadowVertexShader;
        skinnedPipelineDesc.vertexBindings.clear();
        skinnedPipelineDesc.vertexAttributes.clear();

        RHI::VertexBindingDesc skinnedVertexBinding;
        skinnedVertexBinding.binding = 0;
        skinnedVertexBinding.stride = sizeof(SkinnedMeshVertex);
        skinnedVertexBinding.inputRate = RHI::VertexInputRate::Vertex;
        skinnedPipelineDesc.vertexBindings.push_back(skinnedVertexBinding);

        RHI::VertexAttributeDesc skinnedPosition;
        skinnedPosition.location = 0;
        skinnedPosition.binding = 0;
        skinnedPosition.format = RHI::Format::R32G32B32_FLOAT;
        skinnedPosition.offset = 0;
        skinnedPipelineDesc.vertexAttributes.push_back(skinnedPosition);

        m_SkinnedShadowPipeline = m_Device->CreateGraphicsPipeline(skinnedPipelineDesc);
        if (!m_SkinnedShadowPipeline)
        {
            NORVES_LOG_ERROR("ShadowMapPass", "Failed to create skinned shadow pipeline");
            return failInitialize();
        }

        // 静的メッシュとスキンのうち、拡張入力を準備できた方だけで使う。
        const auto createExtraPipeline = [&](const char* filename, const RHI::GraphicsPipelineDesc& base,
                                             RHI::ShaderPtr& shader) -> RHI::PipelinePtr
        {
            shader = context.ShaderMgr->LoadShader(filename, RHI::ShaderStage::Vertex);
            if (!shader)
            {
                return nullptr;
            }
            RHI::GraphicsPipelineDesc desc = base;
            desc.vertexShader = shader;
            return AppendMeshVertexExtraInput(desc) ? m_Device->CreateGraphicsPipeline(desc) : nullptr;
        };
        m_ShadowExtraPipeline = createExtraPipeline("shadow_ext.vert", pipelineDesc, m_ShadowExtraVertexShader);
        m_SkinnedShadowExtraPipeline = createExtraPipeline("skinned_shadow_ext.vert", skinnedPipelineDesc,
                                                           m_SkinnedShadowExtraVertexShader);
        if (!m_ShadowExtraPipeline || !m_SkinnedShadowExtraPipeline)
        {
            NORVES_LOG_WARNING("ShadowMapPass", "方向光の影で拡張頂点の入力を準備できなかったメッシュには通常の頂点シェーダーを使います");
        }

        // マスク用の資源を作れない場合も、不透明の経路で影を残す。
        m_AlphaClipVertexShader = context.ShaderMgr->LoadShader("shadow_alphaclip.vert", RHI::ShaderStage::Vertex);
        m_SkinnedAlphaClipVertexShader =
            context.ShaderMgr->LoadShader("skinned_shadow_alphaclip.vert", RHI::ShaderStage::Vertex);
        m_AlphaClipFragmentShader = context.ShaderMgr->LoadShader("shadow_alphaclip.frag", RHI::ShaderStage::Pixel);
        bool bAlphaClipReady = m_AlphaClipVertexShader && m_SkinnedAlphaClipVertexShader && m_AlphaClipFragmentShader;
        if (bAlphaClipReady)
        {
            RHI::SamplerDesc alphaSamplerDesc;
            alphaSamplerDesc.filterMin = RHI::FilterMode::Linear;
            alphaSamplerDesc.filterMag = RHI::FilterMode::Linear;
            alphaSamplerDesc.filterMip = RHI::FilterMode::Linear;
            alphaSamplerDesc.addressU = RHI::TextureAddressMode::Wrap;
            alphaSamplerDesc.addressV = RHI::TextureAddressMode::Wrap;
            alphaSamplerDesc.addressW = RHI::TextureAddressMode::Wrap;
            m_AlphaClipSampler = m_Device->CreateSampler(alphaSamplerDesc);
            bAlphaClipReady = static_cast<bool>(m_AlphaClipSampler);
        }
        if (bAlphaClipReady)
        {
            RHI::DescriptorSetDesc alphaDesc = dsDesc;
            alphaDesc.bindings[0].stages = RHI::ShaderStage::Vertex | RHI::ShaderStage::Pixel;
            RHI::DescriptorBinding albedoBinding;
            albedoBinding.binding = 10;
            albedoBinding.type = RHI::ResourceBindType::CombinedImageSampler;
            albedoBinding.stages = RHI::ShaderStage::Pixel;
            alphaDesc.bindings.push_back(albedoBinding);
            bAlphaClipReady = m_AlphaClipUniformAllocator.Initialize(m_Device, sizeof(ShadowAlphaClipUBO), alphaDesc);
            if (bAlphaClipReady)
            {
                RHI::GraphicsPipelineDesc alphaPipelineDesc = pipelineDesc;
                alphaPipelineDesc.vertexShader = m_AlphaClipVertexShader;
                alphaPipelineDesc.pixelShader = m_AlphaClipFragmentShader;
                alphaPipelineDesc.descriptorSetLayouts.clear();
                alphaPipelineDesc.descriptorSetLayouts.push_back(alphaDesc);
                RHI::VertexAttributeDesc uvAttr;
                uvAttr.location = 2;
                uvAttr.binding = 0;
                uvAttr.format = RHI::Format::R32G32_FLOAT;
                uvAttr.offset = sizeof(float) * 6;
                alphaPipelineDesc.vertexAttributes.push_back(uvAttr);
                m_AlphaClipPipeline = m_Device->CreateGraphicsPipeline(alphaPipelineDesc);

                RHI::GraphicsPipelineDesc skinnedAlphaPipelineDesc = skinnedPipelineDesc;
                skinnedAlphaPipelineDesc.vertexShader = m_SkinnedAlphaClipVertexShader;
                skinnedAlphaPipelineDesc.pixelShader = m_AlphaClipFragmentShader;
                skinnedAlphaPipelineDesc.descriptorSetLayouts.clear();
                skinnedAlphaPipelineDesc.descriptorSetLayouts.push_back(alphaDesc);
                m_SkinnedAlphaClipPipeline = m_Device->CreateGraphicsPipeline(skinnedAlphaPipelineDesc);
                bAlphaClipReady = m_AlphaClipPipeline && m_SkinnedAlphaClipPipeline;
            }
        }
        if (!bAlphaClipReady)
        {
            NORVES_LOG_WARNING("ShadowMapPass", "CSM の切り抜き用資源を作れないため、不透明の影を描きます");
            m_AlphaClipPipeline.reset();
            m_SkinnedAlphaClipPipeline.reset();
            m_AlphaClipVertexShader.reset();
            m_SkinnedAlphaClipVertexShader.reset();
            m_AlphaClipFragmentShader.reset();
            m_AlphaClipSampler.reset();
            m_AlphaClipUniformAllocator.Shutdown();
        }

        m_ImpostorShadowVertexShader = context.ShaderMgr->LoadShader("impostor_shadow.vert", RHI::ShaderStage::Vertex);
        m_ImpostorShadowFragmentShader = context.ShaderMgr->LoadShader("impostor_shadow.frag", RHI::ShaderStage::Pixel);
        bool bImpostorReady = m_ImpostorShadowVertexShader && m_ImpostorShadowFragmentShader && m_AlphaClipSampler;
        if (bImpostorReady)
        {
            RHI::DescriptorSetDesc impostorDesc;
            RHI::DescriptorBinding uniformBinding;
            uniformBinding.binding = 0;
            uniformBinding.type = RHI::ResourceBindType::ConstantBuffer;
            uniformBinding.stages = RHI::ShaderStage::Vertex;
            impostorDesc.bindings.push_back(uniformBinding);
            RHI::DescriptorBinding atlasBinding;
            atlasBinding.binding = 1;
            atlasBinding.type = RHI::ResourceBindType::CombinedImageSampler;
            atlasBinding.stages = RHI::ShaderStage::Pixel;
            impostorDesc.bindings.push_back(atlasBinding);
            bImpostorReady = m_ImpostorShadowUniformAllocator.Initialize(m_Device, sizeof(ImpostorShadowUBO), impostorDesc);
            if (bImpostorReady)
            {
                // 既存の切り抜きと同じ深度・バイアス・ラスタ設定で、頂点入力だけを省く。
                RHI::GraphicsPipelineDesc impostorPipelineDesc = pipelineDesc;
                impostorPipelineDesc.vertexShader = m_ImpostorShadowVertexShader;
                impostorPipelineDesc.pixelShader = m_ImpostorShadowFragmentShader;
                impostorPipelineDesc.vertexBindings.clear();
                impostorPipelineDesc.vertexAttributes.clear();
                impostorPipelineDesc.descriptorSetLayouts.clear();
                impostorPipelineDesc.descriptorSetLayouts.push_back(impostorDesc);
                m_ImpostorShadowPipeline = m_Device->CreateGraphicsPipeline(impostorPipelineDesc);
                bImpostorReady = static_cast<bool>(m_ImpostorShadowPipeline);
            }
        }
        if (!bImpostorReady)
        {
#if NORVES_ENABLE_LOGGING
            NORVES_LOG_WARNING("ShadowMapPass", "インポスターの CSM 用資源を作れないため、板の影を無効にします");
#endif
            m_ImpostorShadowPipeline.reset();
            m_ImpostorShadowVertexShader.reset();
            m_ImpostorShadowFragmentShader.reset();
            m_ImpostorShadowUniformAllocator.Shutdown();
        }

        m_bInitialized = true;
        NORVES_LOG_INFO("ShadowMapPass", "ShadowMapPass initialized");
        return true;
    }

    void ShadowMapPass::Shutdown()
    {
        m_ImpostorShadowPipeline.reset();
        m_ImpostorShadowVertexShader.reset();
        m_ImpostorShadowFragmentShader.reset();
        m_ImpostorShadowUniformAllocator.Shutdown();
        m_AlphaClipPipeline.reset();
        m_SkinnedAlphaClipPipeline.reset();
        m_AlphaClipVertexShader.reset();
        m_SkinnedAlphaClipVertexShader.reset();
        m_AlphaClipFragmentShader.reset();
        m_AlphaClipSampler.reset();
        m_AlphaClipUniformAllocator.Shutdown();
        m_DefaultWhiteTexture.reset();
        m_ShadowMapTexture.reset();
        m_ShadowSampler.reset();
        m_ShadowMapHandle = {};
        m_ShadowRenderPass.reset();
        m_ShadowExtraPipeline.reset();
        m_SkinnedShadowExtraPipeline.reset();
        m_ShadowExtraVertexShader.reset();
        m_SkinnedShadowExtraVertexShader.reset();
        m_SkinnedShadowPipeline.reset();
        m_ShadowFramebuffers.clear();
        m_bShadowMapTargetsFailed = false;
        m_SkinnedShadowVertexShader.reset();
        m_ShadowPipeline.reset();
        m_ShadowVertexShader.reset();
        m_ShadowFragmentShader.reset();
        m_UniformAllocator.Shutdown();
        m_PointShadowCubeTexture.reset();
        m_PointShadowCubeHandle = {};
        m_PointShadowFramebuffers.clear();
        m_PointShadowVertexShader.reset();
        m_SkinnedPointShadowVertexShader.reset();
        m_PointShadowFragmentShader.reset();
        m_PointShadowPipeline.reset();
        m_SkinnedPointShadowPipeline.reset();
        m_PointShadowUniformAllocator.Shutdown();
        ReleasePointShadowAlphaClipResources();
        m_bPointShadowResourcesFailed = false;
        m_bLoggedPointShadowAlphaClipFailure = false;
        m_LoggedPointShadowLightCount = 0;
        m_MegaCasters.reset();
        m_SceneView = nullptr;
        m_SceneRenderer = nullptr;
        m_Device = nullptr;

        m_bInitialized = false;
        NORVES_LOG_INFO("ShadowMapPass", "ShadowMapPass shutdown");
    }

    void ShadowMapPass::Setup(ViewRenderContext &context)
    {
        if (m_bInitialized)
        {
            EnsureShadowMapTargets();
        }
    }

    void ShadowMapPass::Declare(RenderGraphBuilder &builder)
    {
        m_ShadowMapHandle = {};
        // 前のフレームで準備したまま描かなかった行列は使わない
        if (m_FramePlan)
        {
            m_FramePlan->bPlanned = false;
        }
        m_bHasSkinnedCasters = false;
        if (const ViewRenderContext* skinnedContext = builder.GetContext())
        {
            for (const DrawCommand& command : skinnedContext->GetActiveDrawCommands())
            {
                if (command.Draw.bCastShadow && command.Draw.PayloadKind == DrawPayloadKind::Skinned)
                {
                    m_bHasSkinnedCasters = true;
                    break;
                }
            }
        }
        // 描画グラフ経由では Setup を通らないため、取り込む前に解像度の変更を反映する。
        if (m_bInitialized && EnsureShadowMapTargets())
        {
            m_ShadowMapHandle = builder.ImportTexture(m_ShadowMapTexture,
                                                      RHI::ResourceState::DepthWrite,
                                                      "ShadowMap");
            if (m_ShadowMapHandle.IsValid())
            {
                builder.Write(m_ShadowMapHandle,
                              RHI::ResourceState::DepthWrite,
                              RHI::ResourceState::ShaderResource);
                builder.PublishTexture(RenderGraphResourceNames::ShadowMap, m_ShadowMapHandle);
                builder.ExportTexture(RenderGraphResourceNames::ShadowMap, m_ShadowMapHandle);
            }
        }

        // 影を落とす点光源があるフレームだけキューブ配列を公開する（無いフレームは何も描かない）。
        m_PointShadowCubeHandle = {};
        const ViewRenderContext* declareContext = builder.GetContext();
        if (m_bInitialized && m_ShadowMapTexture &&
            declareContext != nullptr &&
            declareContext->SnapshotPointShadows != nullptr &&
            !declareContext->SnapshotPointShadows->IsEmpty() &&
            EnsurePointShadowResources(*declareContext))
        {
            m_PointShadowCubeHandle = builder.ImportTexture(m_PointShadowCubeTexture,
                                                            RHI::ResourceState::DepthWrite,
                                                            "PointShadowCubeMap");
            if (m_PointShadowCubeHandle.IsValid())
            {
                builder.Write(m_PointShadowCubeHandle,
                              RHI::ResourceState::DepthWrite,
                              RHI::ResourceState::ShaderResource);
                builder.PublishTexture(RenderGraphResourceNames::PointShadowCubeMap,
                                       m_PointShadowCubeHandle);
                builder.ExportTexture(RenderGraphResourceNames::PointShadowCubeMap,
                                      m_PointShadowCubeHandle);
            }
        }

        builder.PreserveInsertionOrder();
    }

    namespace
    {
        // 太陽のクリップマップの設定と、受け手の距離ごとの texel の一辺（クリップマップと、同じカメラの CSM のカスケード）を 1 回だけ記録する
        void LogVirtualShadowMapClipmapOnce(const VirtualShadowMapClipmap& clipmap,
                                            const CascadedShadowMatrixResult& cascades,
                                            const CameraProxy& camera,
                                            uint32_t screenHeight)
        {
            const VirtualShadowMapClipmapSettings& settings = clipmap.Settings;
            NORVES_LOG_INFO("ShadowMapPass",
                            "VSM_CLIPMAP levels=%u first_width_m=%.3f bias=%.3f depth_range_m=%.1f",
                            clipmap.LevelCount,
                            settings.FirstWidthMeters,
                            settings.BiasLevels,
                            settings.DepthRangeMeters);
            constexpr float Distances[] = {1.0f, 2.5f, 5.0f, 10.0f, 20.0f, 40.0f, 80.0f};
            for (const float distance : Distances)
            {
                const int32_t level = SelectVirtualShadowMapLevel(settings, distance, camera.FieldOfView,
                                                                  static_cast<float>(screenHeight));
                const float vsmMillimeters =
                    level >= 0 ? clipmap.Levels[level].TexelMeters * 1000.0f : 0.0f;
                float csmMillimeters = 0.0f;
                if (cascades.bEnabled)
                {
                    uint32_t cascade = 0u;
                    while (cascade + 1u < cascades.CascadeCount && distance >= cascades.Cascades[cascade].FarDistance)
                    {
                        ++cascade;
                    }
                    csmMillimeters = cascades.Cascades[cascade].TexelSize * 1000.0f;
                }
                NORVES_LOG_INFO("ShadowMapPass", "VSM_TEXEL d_m=%.1f vsm_mm=%.4f csm_mm=%.4f",
                                distance, vsmMillimeters, csmMillimeters);
            }
        }
    } // namespace

    void ShadowMapPass::Execute(RenderGraphResources &resources, ViewRenderContext &context)
    {
        (void)resources;
        Execute(context);
    }

    void ShadowMapPass::Execute(ViewRenderContext &context)
    {
        if (!context.CommandList)
        {
            return;
        }

        if (!AreShadowResourcesReady())
        {
            NORVES_LOG_WARNING("ShadowMapPass", "Shadow resources not ready, skipping");
            return;
        }

        // 行列と影の公開は、準備段が作ったフレームなら作り直さない（1 本の記録ではここで作る）
        if (!m_FramePlan || !m_FramePlan->bPlanned)
        {
            PlanShadowFrame(context);
        }
        const uint32_t budget = context.SnapshotScene != nullptr
                                    ? context.SnapshotScene->SunShadow.MaxShadowCasterTriangles
                                    : SunShadowParameters{}.MaxShadowCasterTriangles;
        const ShadowMapFramePlan& plan = *m_FramePlan;
        m_FramePlan->bPlanned = false;
        const CascadedShadowMatrixResult& cascadedShadowMatrices = plan.Cascades;
        const auto& lightViewData = plan.LightView;
        const auto& lightProjData = plan.LightProjection;
        const uint32_t megaCasterCount = plan.MegaCasterCount;
        const uint32_t instanceDataSize = plan.InstanceDataSize;
        const RenderExtensionShadowCasterFrame* extensionCasters = GetExtensionShadowCasters(m_SceneView);
        auto& extensionMaterials = m_FramePlan->ExtensionMaterials;
        const CameraProxy* mainCamera = context.GetActiveCamera();
        const SkinnedLodView mainSkinnedLodView = mainCamera
            ? MakeSkinnedLodView(CameraViewConstants::BuildForDevice(
                                     *mainCamera, context.GetActiveAspectRatio(), context.Device),
                                 context.GetActiveRenderHeight())
            : SkinnedLodView{};
        extensionMaterials.clear();
        if (extensionCasters)
        {
            const auto& draws = extensionCasters->GetDraws();
            extensionMaterials.reserve(draws.size());
            for (const RenderExtensionShadowCasterDraw& draw : draws)
            {
                ShadowAlphaClipMaterial material = ResolveShadowAlphaClipMaterial(context, draw.Material, m_DefaultWhiteTexture);
                if (material.bMasked && draw.CoverageMultiplier >= 0.0f)
                {
                    material.Coverage = draw.CoverageMultiplier;
                }
                extensionMaterials.push_back(material);
            }
        }
        auto& vertexAnimTime = m_FramePlan->VertexAnimTime;
        MakeVertexAnimationTimeConstants(context.ExtensionFrame, context.bVertexAnimationTestDisplacement, vertexAnimTime);
        PackVertexAnimationWindConstants(context.Wind, m_FramePlan->WindA, m_FramePlan->WindB);

        RHI::Viewport viewport;
        viewport.x = 0.0f;
        viewport.y = 0.0f;
        viewport.width = static_cast<float>(m_Settings.Resolution);
        viewport.height = static_cast<float>(m_Settings.Resolution);
        viewport.minDepth = 0.0f;
        viewport.maxDepth = 1.0f;

        RHI::ScissorRect scissor;
        scissor.left = 0;
        scissor.top = 0;
        scissor.right = static_cast<int32_t>(m_Settings.Resolution);
        scissor.bottom = static_cast<int32_t>(m_Settings.Resolution);

        // ========================================
        // DrawCommand駆動の描画（影を落とすメッシュのみ）
        // ========================================
        const DrawCommandView drawCommands = context.GetActiveDrawCommands();
        auto *meshes = context.Resources.Meshes;
        const bool bCanBuildShadowCommands =
            cascadedShadowMatrices.bEnabled &&
            m_SceneRenderer &&
            (meshes || context.SkinnedMeshes) &&
            !drawCommands.empty();
        // 太陽の影を VSM が受け持つ間は、CSM へ MegaGeometry を描かない。CSM を読む物（半透明・ボリュームのフォグ・検証表示・
        // 影の測定）が無いときだけ。MegaGeometry の描画は（インスタンス数 × 根の段の三角形数 × カスケード数）で増え、
        // 1 万本のバナナでは CSM だけでフレームの GPU 時間の約 6 割になる。カスケードの行列は変えない（上の境界の計算に含めたまま）
        const bool bVsmOwnsSurfaceShadow =
            m_ShadowMethod == ShadowMethod::Vsm && m_pSunVsmPass != nullptr && m_pSunVsmPass->IsActive() &&
            context.PhysicalLighting.SunClipmap.bEnabled && context.GetActiveTransparentCommands().empty() &&
            context.GetActiveDebugMode() == DebugViewMode::Normal;
        const bool bVolumetricFog = context.SnapshotScene != nullptr && context.SnapshotScene->VolumetricFog.bEnabled;
        const bool bVsmOwnsSunShadow = bVsmOwnsSurfaceShadow && !bVolumetricFog;
        // CSM を読むのがボリュームのフォグだけのとき。フォグの影はカスケードのテクセル（0.7 m〜）の粗さなので、
        // 大きい順に上限までの投影物だけを描く（崖錐の小片のように VSM の細かい影のために影を落とす物が多数あっても止まらない）
        const bool bCsmReadOnlyByFog = bVsmOwnsSurfaceShadow && bVolumetricFog;
        const bool bSkipMegaCasters = bVsmOwnsSunShadow && megaCasterCount != 0u;
        if (bSkipMegaCasters != m_bLoggedCsmMegaSkipped)
        {
            m_bLoggedCsmMegaSkipped = bSkipMegaCasters;
            NORVES_LOG_INFO("ShadowMapPass",
                            "CSM_MEGA_SKIPPED skipped=%d reason=vsm_owns_sun casters=%u",
                            bSkipMegaCasters ? 1 : 0,
                            megaCasterCount);
        }
        const bool bCanDrawMegaCasters = cascadedShadowMatrices.bEnabled && megaCasterCount != 0u && !bSkipMegaCasters;
        // 描く一覧は描くフレームだけ作る
        Container::VariableArray<MegaShadowCaster> megaCasters;
        uint32_t fogBudgetDropped = 0;
        if (bCanDrawMegaCasters)
        {
            if (bCsmReadOnlyByFog)
            {
                m_MegaCasters->UpdateFogSelection(CsmFogMegaCasterBudget);
                fogBudgetDropped = m_MegaCasters->FogDropped;
                CollectMegaShadowCasters(*m_MegaCasters, megaCasters, &m_MegaCasters->FogIds);
            }
            else
            {
                CollectMegaShadowCasters(*m_MegaCasters, megaCasters);
            }
        }
        if (fogBudgetDropped != m_LoggedCsmFogBudgetDropped)
        {
            m_LoggedCsmFogBudgetDropped = fogBudgetDropped;
            NORVES_LOG_INFO("ShadowMapPass",
                            "CSM_MEGA_FOG_BUDGET budget=%u dropped=%u",
                            CsmFogMegaCasterBudget,
                            fogBudgetDropped);
        }

        // MegaGeometry と同じ影の持ち主の判断を使う。元のメッシュが全て隠れていても VSM に任せる。
        const bool bCanDrawImpostors = cascadedShadowMatrices.bEnabled && !bVsmOwnsSunShadow &&
            m_ImpostorShadowPipeline && m_AlphaClipSampler && m_ImpostorShadowUniformAllocator.IsInitialized() &&
            context.SnapshotImpostorShadowCasters && !context.SnapshotImpostorShadowCasters->empty();
        Container::VariableArray<ImpostorShadowAtlasBatch> impostorBatches;
        if (bCanDrawImpostors)
        {
            const size_t atlasCount = context.SnapshotImpostorShadowAtlases
                ? context.SnapshotImpostorShadowAtlases->size() : 0u;
            // 最後の束はアトラス番号が不正な個体を受け、省いた本数に含める。
            impostorBatches.resize(atlasCount + 1u);
            for (const ImpostorShadowCaster& caster : *context.SnapshotImpostorShadowCasters)
            {
                const size_t batchIndex = caster.AtlasIndex < atlasCount ? caster.AtlasIndex : atlasCount;
                impostorBatches[batchIndex].Casters.push_back(&caster);
            }
            for (size_t atlasIndex = 0; atlasIndex < atlasCount; ++atlasIndex)
            {
                auto& batch = impostorBatches[atlasIndex];
                batch.Atlas = &(*context.SnapshotImpostorShadowAtlases)[atlasIndex];
                const auto& atlas = *batch.Atlas;
                if (!batch.Casters.empty() && context.Resources.Textures && atlas.AlbedoAtlas.IsValid() &&
                    atlas.AxisCellCountX > 0u && atlas.AxisCellCountY > 0u &&
                    atlas.AtlasWidth >= atlas.AxisCellCountX && atlas.AtlasHeight >= atlas.AxisCellCountY)
                {
                    batch.Albedo = context.Resources.Textures->GetRHITexturePtr(atlas.AlbedoAtlas);
                }
            }
        }

        // 境界の解決は影を落とす描画ごとに1回だけ行い、元の描画順のまま候補を保つ。
        Container::VariableArray<const DrawCommand*> casterCommands;
        Container::VariableArray<CascadedShadowDrawBounds> casterDrawBounds;
        struct CascadedCasterMaterial
        {
            ShadowAlphaClipMaterial AlphaClip;
            VertexAnimationParams VertexAnimation;
            bool bDisplacesVertices = false;
        };
        Container::VariableArray<CascadedCasterMaterial> casterMaterials;
        if (bCanBuildShadowCommands)
        {
            Container::VariableArray<ShadowCasterMeshBounds> meshBoundsByObject;
            BuildShadowCasterMeshBounds(context.SnapshotMeshProxies, meshBoundsByObject);
            casterCommands.reserve(drawCommands.size());
            casterDrawBounds.reserve(drawCommands.size());
            casterMaterials.reserve(drawCommands.size());
            for (const DrawCommand& command : drawCommands)
            {
                if (!command.Draw.bCastShadow)
                {
                    continue;
                }
                CascadedShadowDrawBounds bounds;
                bounds.bHasBounds = ResolveShadowCasterDrawBounds(command,
                                                                  meshBoundsByObject,
                                                                  context.SnapshotSkinnedMeshProxies,
                                                                  bounds.Bounds);
                // 有限な境界を求められない描画は、保守的にすべてのカスケードへ残す。
                bounds.bHasBounds = bounds.bHasBounds && IsDrawableMegaBounds(bounds.Bounds);
                // 材質とプログラムは全カスケードで共有する。
                const auto* data = GetShadowMaterialData(context, command.Draw.MaterialHandle);
                CascadedCasterMaterial material;
                material.AlphaClip = ResolveShadowAlphaClipMaterial(context, data, m_DefaultWhiteTexture, &command);
                if (data)
                {
                    material.VertexAnimation = data->VertexAnimation;
                    if (m_SceneView && data->ProgramId != kStandardGBufferProgramId)
                    {
                        const auto* program = m_SceneView->GetGBufferProgramRegistry().Find(data->ProgramId);
                        material.bDisplacesVertices = program && program->bDisplacesVertices;
                    }
                }
                casterCommands.push_back(&command);
                casterDrawBounds.push_back(bounds);
                casterMaterials.push_back(material);
            }
        }
        const uint32_t casterCandidateCount = static_cast<uint32_t>(casterDrawBounds.size());
        Container::VariableArray<uint32_t> selectedCasterIndices;
        Container::VariableArray<uint8_t> skinnedPartVisibility;
#if NORVES_ENABLE_LOGGING
        uint32_t casterDrawCounts[PhysicalLightingShadowCascadeCount] = {};
        uint32_t alphaClipDrawCounts[PhysicalLightingShadowCascadeCount] = {};
        uint32_t alphaClipFallbackCount = 0;
        uint32_t extensionDrawCounts[PhysicalLightingShadowCascadeCount] = {};
        uint32_t extensionMaskedCount = 0;
        uint32_t extensionFallbackCount = 0;
        uint32_t extensionOmittedCount = 0;
        uint32_t impostorDrawCounts[PhysicalLightingShadowCascadeCount] = {};
        uint32_t impostorCasterCounts[PhysicalLightingShadowCascadeCount] = {};
        uint32_t impostorOmittedCounts[PhysicalLightingShadowCascadeCount] = {};
#endif

        // 4つのFramebufferで同じキャスターを記録するため、カスケードごとに別の定数と記述子セットを借りる。
        uint32_t megaDrawCounts[PhysicalLightingShadowCascadeCount] = {};
        uint32_t megaTriangleCounts[PhysicalLightingShadowCascadeCount] = {};
        // 定数・記述子セットを借りられず、影を描けなかったMegaGeometryの数（カスケードごと）
        uint32_t megaOmittedCounts[PhysicalLightingShadowCascadeCount] = {};
        // カスケードごとに描いたMegaGeometryの段（「c0=メッシュ名:段/三角形数,...」）
        Container::String csmMegaLevels;
        for (uint32_t cascadeIndex = 0;
             cascadeIndex < PhysicalLightingShadowCascadeCount;
             ++cascadeIndex)
        {
            auto shadowCommands = MakeShared<Container::VariableArray<DrawCommand>>();
            if (bCanBuildShadowCommands)
            {
                const auto& cascade = cascadedShadowMatrices.Cascades[cascadeIndex];
                SelectCascadedShadowCasterDraws(cascade,
                                                casterDrawBounds.data(),
                                                casterCandidateCount,
                                                selectedCasterIndices);
                // 選ばれた描画だけ準備する。どこにも描かないスキンはパレットも借りない。
                for (const uint32_t drawIndex : selectedCasterIndices)
                {
                    const DrawCommand& cmd = *casterCommands[drawIndex];
                    DrawCommand drawCommand = cmd;
                    const bool bSkinned = cmd.Draw.PayloadKind == DrawPayloadKind::Skinned;
                    if (bSkinned)
                    {
                        if (!TryPrepareSkinnedCommand(context, cmd, drawCommand))
                        {
                            continue;
                        }
                        const auto& frameLease = drawCommand.Skinned.FrameLease;
                        skinnedPartVisibility.clear();
                        if (frameLease->AssetLease->HasLodTables())
                        {
                            BuildSkinnedPartVisibility(
                                frameLease->AssetLease->GetLodTables(), drawCommand.Draw.SubMeshIndex, drawCommand,
                                [&](Math::AABB worldBounds)
                                {
                                    BoundingSphere sphere;
                                    return !TryMakeSkinnedPartBoundsSphere(worldBounds, sphere) ||
                                        CascadedShadowCascadeMayContainCaster(cascade, sphere);
                                },
                                skinnedPartVisibility);
                        }

                        const float cascadeTexelSize = cascade.TexelSize;
                        const float shadowTexelSize = std::isfinite(cascadeTexelSize) && cascadeTexelSize > 0.0f
                            ? cascadeTexelSize
                            : 0.0f;
                        if (context.SkinnedMeshes->ResolvePartDraws(
                                frameLease, drawCommand, mainSkinnedLodView, shadowTexelSize,
                                drawCommand.Skinned.PartDraws, nullptr, SkinnedPartDrawOptions{skinnedPartVisibility}) &&
                            drawCommand.Skinned.PartDraws.empty())
                        {
                            continue;
                        }
                    }
                    else if (!context.InstanceDataBuffer || instanceDataSize == 0)
                    {
                        continue;
                    }
                    const auto& casterMaterial = casterMaterials[drawIndex];
                    const ShadowAlphaClipMaterial& material = casterMaterial.AlphaClip;
                    const RHI::PipelinePtr& alphaPipeline = bSkinned ? m_SkinnedAlphaClipPipeline : m_AlphaClipPipeline;
                    DynamicUniformAllocator::Allocation allocation;
                    bool bAlphaClip = false;
                    if (material.UsesAlphaClip() && material.Albedo && alphaPipeline && m_AlphaClipSampler &&
                        m_AlphaClipUniformAllocator.IsInitialized())
                    {
                        allocation = m_AlphaClipUniformAllocator.Allocate(context.FrameResources);
                        bAlphaClip = allocation.IsValid();
                    }
                    if (!bAlphaClip)
                    {
                        allocation = m_UniformAllocator.Allocate(context.FrameResources);
                        if (!allocation.UniformBuffer)
                        {
                            if (material.UsesAlphaClip())
                            {
                                NORVES_LOG_WARNING("ShadowMapPass", "影の定数を借りられないため、この描画を省きます");
                                continue;
                            }
                            NORVES_LOG_WARNING("ShadowMapPass", "UBO allocation failed, skipping remaining objects");
                            break;
                        }
                    }

                    // UBOデータ構築（worldSourceは0のままにしてインスタンスの行列で置く）
                    ShadowPerObjectUBO uboData = {};
                    std::memcpy(uboData.Base.lightView,
                                lightViewData[cascadeIndex],
                                sizeof(uboData.Base.lightView));
                    std::memcpy(uboData.Base.lightProjection,
                                lightProjData[cascadeIndex],
                                sizeof(uboData.Base.lightProjection));

                    std::memcpy(uboData.Base.vertexAnimTime, vertexAnimTime, sizeof(uboData.Base.vertexAnimTime));
                    if (!bSkinned && !material.UsesAlphaClip())
                    {
                        PackVertexAnimationMaterialConstants(casterMaterial.VertexAnimation,
                            uboData.vertexAnimMaterial0, uboData.vertexAnimMaterial1);
                        std::memcpy(uboData.windA, plan.WindA, sizeof(uboData.windA));
                        std::memcpy(uboData.windB, plan.WindB, sizeof(uboData.windB));
                    }

                    // UBO更新
                    if (bAlphaClip)
                    {
                        ShadowAlphaClipUBO alphaUbo = {};
                        alphaUbo.Base = uboData.Base;
                        alphaUbo.alphaClip[0] = material.Cutoff;
                        alphaUbo.alphaClip[1] = material.bMasked && bSkinned && cmd.Draw.ShadingParams[3] >= 0.0f
                                                    ? cmd.Draw.ShadingParams[3]
                                                    : material.Coverage;
                        alphaUbo.alphaClip[2] = material.bSparse ? 1.0f : 0.0f;
                        std::memcpy(alphaUbo.dissolveSweep, material.DissolveSweep, sizeof(alphaUbo.dissolveSweep));
                        alphaUbo.dissolveParams[0] = material.bDissolve ? 1.0f : 0.0f;
                        alphaUbo.dissolveParams[1] = material.DissolveNoiseScale;
                        alphaUbo.dissolveParams[2] = material.DissolveThreshold;
                        std::memcpy(alphaUbo.dissolveProtectBones, material.DissolveProtectBones,
                                    sizeof(alphaUbo.dissolveProtectBones));
                        allocation.Write(&alphaUbo, sizeof(alphaUbo));
                    }
                    else
                    {
                        allocation.Write(&uboData, sizeof(ShadowPerObjectUBO));
                    }
                    if (bSkinned)
                    {
                        allocation.DescriptorSet->BindStorageBuffer(
                            8,
                            drawCommand.Skinned.Prepared.PaletteBuffer,
                            0,
                            static_cast<uint32_t>(drawCommand.Skinned.Prepared.PaletteBuffer->GetSize()));
                        allocation.DescriptorSet->BindStorageBuffer(
                            9,
                            drawCommand.Skinned.Prepared.VertexBuffer,
                            0,
                            static_cast<uint32_t>(drawCommand.Skinned.Prepared.VertexBuffer->GetSize()));
                    }
                    else
                    {
                        allocation.DescriptorSet->BindStorageBuffer(7,
                                                                    context.InstanceDataBuffer,
                                                                    0,
                                                                    instanceDataSize);
                    }
                    if (bAlphaClip)
                    {
                        allocation.DescriptorSet->BindTexture(10, material.Albedo);
                        allocation.DescriptorSet->BindSampler(10, m_AlphaClipSampler);
                    }
                    allocation.DescriptorSet->Update();

                    if (bAlphaClip)
                    {
                        drawCommand.Pipeline = alphaPipeline;
                    }
                    else if (bSkinned)
                    {
                        // 通常のパイプラインは TryPrepareSkinnedCommand で設定済み。
                        if (casterMaterial.bDisplacesVertices && m_SkinnedShadowExtraPipeline &&
                            drawCommand.Skinned.Prepared.ExtraVertexBuffer)
                        {
                            drawCommand.Pipeline = m_SkinnedShadowExtraPipeline;
                        }
                    }
                    else
                    {
                        drawCommand.Pipeline = m_ShadowPipeline;
                        if (casterMaterial.bDisplacesVertices && m_ShadowExtraPipeline && meshes &&
                            cmd.Draw.PayloadKind == DrawPayloadKind::Mesh)
                        {
                            const auto* gpuData = meshes->GetGPUData(cmd.Draw.MeshHandle);
                            if (gpuData && gpuData->ExtraVertexBuffer)
                            {
                                drawCommand.Pipeline = m_ShadowExtraPipeline;
                            }
                        }
                    }
                    drawCommand.DescriptorSet = allocation.DescriptorSet;
                    drawCommand.DescriptorSetSlot = 0;
                    shadowCommands->push_back(drawCommand);
#if NORVES_ENABLE_LOGGING
                    ++casterDrawCounts[cascadeIndex];
                    if (bAlphaClip)
                    {
                        ++alphaClipDrawCounts[cascadeIndex];
                    }
                    else if (material.UsesAlphaClip())
                    {
                        ++alphaClipFallbackCount;
                    }
#endif
                }
            }

            // 拡張の束は通常の投影物の後、MegaGeometry の前に描く。
            if (cascadedShadowMatrices.bEnabled && extensionCasters)
            {
                const CascadedShadowCascade& cascade = cascadedShadowMatrices.Cascades[cascadeIndex];
                const auto& draws = extensionCasters->GetDraws();
                const auto& instances = extensionCasters->GetInstances();
                bool bOutOfConstants = false;
                for (size_t drawIndex = 0; drawIndex < draws.size(); ++drawIndex)
                {
                    const RenderExtensionShadowCasterDraw& draw = draws[drawIndex];
                    const ShadowAlphaClipMaterial& material = extensionMaterials[drawIndex];
                    for (uint32_t instanceIndex = 0; instanceIndex < draw.InstanceCount; ++instanceIndex)
                    {
                        const RenderExtensionShadowCasterInstance& instance =
                            instances[draw.FirstInstance + instanceIndex];
                        if (!CascadedShadowCascadeMayContainCaster(cascade, instance.WorldSphere))
                        {
                            continue;
                        }
                        if (!context.InstanceDataBuffer || instanceDataSize == 0)
                        {
#if NORVES_ENABLE_LOGGING
                            ++extensionOmittedCount;
#endif
                            continue;
                        }
                        bool bAlphaClip = false;
                        auto allocation = AllocateExtensionShadowUniform(context, material,
                            m_AlphaClipPipeline, m_AlphaClipSampler, m_AlphaClipUniformAllocator,
                            m_UniformAllocator, bAlphaClip);
                        if (!allocation.IsValid())
                        {
                            // このカスケードの残りを数えて、拡張の描画を抜ける。
#if NORVES_ENABLE_LOGGING
                            extensionOmittedCount += CountRemainingExtensionCasters(
                                *extensionCasters, drawIndex, instanceIndex,
                                [&](const RenderExtensionShadowCasterDraw&,
                                    const RenderExtensionShadowCasterInstance& remaining)
                                {
                                    return CascadedShadowCascadeMayContainCaster(cascade, remaining.WorldSphere);
                                });
#endif
                            bOutOfConstants = true;
                            break;
                        }

                        ShadowPerObjectUBO ubo = {};
                        std::memcpy(ubo.Base.lightView, lightViewData[cascadeIndex], sizeof(ubo.Base.lightView));
                        std::memcpy(ubo.Base.lightProjection, lightProjData[cascadeIndex], sizeof(ubo.Base.lightProjection));
                        std::memcpy(ubo.Base.world, instance.World, sizeof(ubo.Base.world));
                        ubo.Base.worldSource[0] = 1.0f;
                        std::memcpy(ubo.Base.vertexAnimTime, vertexAnimTime, sizeof(ubo.Base.vertexAnimTime));
                        if (bAlphaClip)
                        {
                            ShadowAlphaClipUBO alphaUbo = {};
                            alphaUbo.Base = ubo.Base;
                            alphaUbo.alphaClip[0] = material.Cutoff;
                            alphaUbo.alphaClip[1] = material.Coverage;
                            alphaUbo.alphaClip[2] = material.bSparse ? 1.0f : 0.0f;
                            std::memcpy(alphaUbo.dissolveSweep, material.DissolveSweep, sizeof(alphaUbo.dissolveSweep));
                            alphaUbo.dissolveParams[0] = material.bDissolve ? 1.0f : 0.0f;
                            alphaUbo.dissolveParams[1] = material.DissolveNoiseScale;
                            alphaUbo.dissolveParams[2] = material.DissolveThreshold;
                            std::memcpy(alphaUbo.dissolveProtectBones, material.DissolveProtectBones,
                                        sizeof(alphaUbo.dissolveProtectBones));
                            allocation.Write(&alphaUbo, sizeof(alphaUbo));
                        }
                        else
                        {
                            allocation.Write(&ubo, sizeof(ubo));
                        }
                        BindExtensionShadowResources(allocation, context, instanceDataSize,
                                                     material, m_AlphaClipSampler, bAlphaClip);
                        shadowCommands->push_back(MakeExtensionShadowDrawCommand(
                            draw, bAlphaClip ? m_AlphaClipPipeline : m_ShadowPipeline, allocation.DescriptorSet));
#if NORVES_ENABLE_LOGGING
                        ++extensionDrawCounts[cascadeIndex];
                        if (bAlphaClip)
                        {
                            ++extensionMaskedCount;
                        }
                        else if (material.UsesAlphaClip())
                        {
                            ++extensionFallbackCount;
                        }
#endif
                    }
                    if (bOutOfConstants)
                    {
                        break;
                    }
                }
            }

            // 板も同じ深度へ書くため、既存の投影物の後・MegaGeometry の前に追加できる。
            if (bCanDrawImpostors && cascadedShadowMatrices.Cascades[cascadeIndex].bEnabled)
            {
                const auto& cascade = cascadedShadowMatrices.Cascades[cascadeIndex];
                for (const auto& batch : impostorBatches)
                {
                    ImpostorShadowUBO ubo = {};
                    std::memcpy(ubo.LightView, lightViewData[cascadeIndex], sizeof(ubo.LightView));
                    std::memcpy(ubo.LightProjection, lightProjData[cascadeIndex], sizeof(ubo.LightProjection));
                    ubo.TowardLight[0] = -cascade.Direction.x;
                    ubo.TowardLight[1] = -cascade.Direction.y;
                    ubo.TowardLight[2] = -cascade.Direction.z;
                    if (batch.Albedo)
                    {
                        ubo.GridAndAtlasSize[0] = static_cast<float>(batch.Atlas->AxisCellCountX);
                        ubo.GridAndAtlasSize[1] = static_cast<float>(batch.Atlas->AxisCellCountY);
                        ubo.GridAndAtlasSize[2] = static_cast<float>(batch.Atlas->AtlasWidth);
                        ubo.GridAndAtlasSize[3] = static_cast<float>(batch.Atlas->AtlasHeight);
                        ubo.Layout[0] = static_cast<int32_t>(batch.Atlas->Layout);
                    }
                    uint32_t cardCount = 0;
                    const auto flushCards = [&]()
                    {
                        if (cardCount == 0u)
                        {
                            return;
                        }
                        const auto allocation = m_ImpostorShadowUniformAllocator.Allocate(context.FrameResources);
                        if (allocation.IsValid())
                        {
                            allocation.Write(&ubo, sizeof(ubo));
                            allocation.DescriptorSet->BindTexture(1, batch.Albedo);
                            allocation.DescriptorSet->BindSampler(1, m_AlphaClipSampler);
                            allocation.DescriptorSet->Update();
                            DrawCommand command;
                            command.Type = DrawCommandType::DrawInstanced;
                            command.Pipeline = m_ImpostorShadowPipeline;
                            command.DescriptorSet = allocation.DescriptorSet;
                            // 頂点バッファなしの経路は VertexOffset を頂点数として読む。
                            command.Draw.VertexOffset = 6u;
                            command.Draw.bInstanced = true;
                            command.Draw.InstanceCount = cardCount;
                            shadowCommands->push_back(command);
#if NORVES_ENABLE_LOGGING
                            ++impostorDrawCounts[cascadeIndex];
                            impostorCasterCounts[cascadeIndex] += cardCount;
#endif
                        }
                        else
                        {
#if NORVES_ENABLE_LOGGING
                            impostorOmittedCounts[cascadeIndex] += cardCount;
#endif
                        }
                        cardCount = 0;
                    };
                    for (const ImpostorShadowCaster* caster : batch.Casters)
                    {
                        if (!CascadedShadowCascadeMayContainCaster(cascade, MakeImpostorShadowBounds(*caster)))
                        {
                            continue;
                        }
                        if (!batch.Albedo)
                        {
#if NORVES_ENABLE_LOGGING
                            ++impostorOmittedCounts[cascadeIndex];
#endif
                            continue;
                        }
                        auto& card = ubo.Cards[cardCount++];
                        std::memcpy(card.CenterAndHalfSize, caster->Center, sizeof(caster->Center));
                        card.CenterAndHalfSize[3] = caster->HalfSize;
                        std::memcpy(card.AxisX, caster->AxisX, sizeof(caster->AxisX));
                        std::memcpy(card.AxisY, caster->AxisY, sizeof(caster->AxisY));
                        std::memcpy(card.AxisZ, caster->AxisZ, sizeof(caster->AxisZ));
                        if (cardCount == CsmImpostorBatchCapacity)
                        {
                            flushCards();
                        }
                    }
                    flushCards();
                }
            }

            // MegaGeometryはカスケードの影の地図のXYにかかる物だけを描く。段は、影に指定された段を最も細かい段とし、
            // 誤差がそのカスケードの1テクセル以下の最も粗い段を使う（遠いカスケードほどテクセルが大きく粗い段になる）。
            if (bCanDrawMegaCasters)
            {
                const CascadedShadowCascade& cascade = cascadedShadowMatrices.Cascades[cascadeIndex];
                csmMegaLevels += csmMegaLevels.empty() ? "c" : " c";
                csmMegaLevels += static_cast<char>('0' + cascadeIndex);
                csmMegaLevels += "=";
                Container::String cascadeLevels;
                for (size_t casterIndex = 0; casterIndex < megaCasters.size(); ++casterIndex)
                {
                    const MegaShadowCaster& megaCaster = megaCasters[casterIndex];
                    if (!CascadedShadowCascadeMayContainCaster(cascade, megaCaster.Bounds))
                    {
                        continue;
                    }
                    const MegaShadowRange range = ResolveMegaShadowRange(megaCaster, cascade.TexelSize);
                    if (!AdmitMegaShadowCasterDraw(megaCaster, range, budget, m_FramePlan->MegaBudgetWarnings))
                    {
                        continue;
                    }
                    auto allocation = m_UniformAllocator.Allocate(context.FrameResources);
                    if (!allocation.UniformBuffer)
                    {
                        // 残りのこのカスケードにかかる投影物は影を描かれない。数を数えて記録に出す（0 が合格）
                        for (size_t omittedIndex = casterIndex; omittedIndex < megaCasters.size(); ++omittedIndex)
                        {
                            if (CascadedShadowCascadeMayContainCaster(cascade, megaCasters[omittedIndex].Bounds))
                            {
                                ++megaOmittedCounts[cascadeIndex];
                            }
                        }
                        break;
                    }
                    ShadowPerObjectUBO megaUboData = {};
                    std::memcpy(megaUboData.Base.lightView,
                                lightViewData[cascadeIndex],
                                sizeof(megaUboData.Base.lightView));
                    std::memcpy(megaUboData.Base.lightProjection,
                                lightProjData[cascadeIndex],
                                sizeof(megaUboData.Base.lightProjection));
                    std::memcpy(megaUboData.Base.world, megaCaster.World, sizeof(megaUboData.Base.world));
                    megaUboData.Base.worldSource[0] = 1.0f;
                    std::memcpy(megaUboData.Base.vertexAnimTime, vertexAnimTime, sizeof(megaUboData.Base.vertexAnimTime));
                    allocation.Write(&megaUboData, sizeof(megaUboData));
                    // インスタンスは読まないが、レイアウトの束縛を満たすために結ぶ。
                    allocation.DescriptorSet->BindStorageBuffer(7,
                                                                context.InstanceDataBuffer,
                                                                0,
                                                                instanceDataSize);
                    allocation.DescriptorSet->Update();
                    shadowCommands->push_back(
                        MakeMegaShadowDrawCommand(megaCaster, range, m_ShadowPipeline, allocation.DescriptorSet));
                    ++megaDrawCounts[cascadeIndex];
                    megaTriangleCounts[cascadeIndex] += range.IndexCount / 3u;
                    AppendMegaShadowLevel(cascadeLevels, megaCaster, range);
                }
                csmMegaLevels += cascadeLevels;
            }

            context.EnqueueFrameCommand(FrameCommand::CreateGeometryPass(
                m_ShadowRenderPass,
                m_ShadowFramebuffers[cascadeIndex],
                shadowCommands,
                viewport,
                scissor,
                meshes));
        }

#if NORVES_ENABLE_LOGGING
        bool bImpostorCountsChanged = false;
        for (uint32_t cascadeIndex = 0; cascadeIndex < PhysicalLightingShadowCascadeCount; ++cascadeIndex)
        {
            bImpostorCountsChanged = bImpostorCountsChanged ||
                impostorDrawCounts[cascadeIndex] != m_FramePlan->LoggedImpostorDraws[cascadeIndex] ||
                impostorCasterCounts[cascadeIndex] != m_FramePlan->LoggedImpostorCasters[cascadeIndex] ||
                impostorOmittedCounts[cascadeIndex] != m_FramePlan->LoggedImpostorOmitted[cascadeIndex];
            m_FramePlan->LoggedImpostorDraws[cascadeIndex] = impostorDrawCounts[cascadeIndex];
            m_FramePlan->LoggedImpostorCasters[cascadeIndex] = impostorCasterCounts[cascadeIndex];
            m_FramePlan->LoggedImpostorOmitted[cascadeIndex] = impostorOmittedCounts[cascadeIndex];
        }
        if (bImpostorCountsChanged)
        {
            NORVES_LOG_INFO("ShadowMapPass",
                            "CSM_IMPOSTOR_CASTERS c0=%u/%u c1=%u/%u c2=%u/%u c3=%u/%u omitted=%u/%u/%u/%u",
                            impostorDrawCounts[0], impostorCasterCounts[0],
                            impostorDrawCounts[1], impostorCasterCounts[1],
                            impostorDrawCounts[2], impostorCasterCounts[2],
                            impostorDrawCounts[3], impostorCasterCounts[3],
                            impostorOmittedCounts[0], impostorOmittedCounts[1],
                            impostorOmittedCounts[2], impostorOmittedCounts[3]);
        }

        bool bExtensionCountsChanged = extensionMaskedCount != m_FramePlan->LoggedExtensionMasked ||
            extensionFallbackCount != m_FramePlan->LoggedExtensionFallback ||
            extensionOmittedCount != m_FramePlan->LoggedExtensionOmitted;
        m_FramePlan->LoggedExtensionMasked = extensionMaskedCount;
        m_FramePlan->LoggedExtensionFallback = extensionFallbackCount;
        m_FramePlan->LoggedExtensionOmitted = extensionOmittedCount;
        for (uint32_t cascadeIndex = 0; cascadeIndex < PhysicalLightingShadowCascadeCount; ++cascadeIndex)
        {
            bExtensionCountsChanged = bExtensionCountsChanged ||
                extensionDrawCounts[cascadeIndex] != m_FramePlan->LoggedExtensionDraws[cascadeIndex];
            m_FramePlan->LoggedExtensionDraws[cascadeIndex] = extensionDrawCounts[cascadeIndex];
        }
        if (bExtensionCountsChanged)
        {
            NORVES_LOG_INFO("ShadowMapPass",
                            "CSM_EXTENSION_CASTERS c0=%u c1=%u c2=%u c3=%u masked=%u fallback=%u omitted=%u",
                            extensionDrawCounts[0], extensionDrawCounts[1], extensionDrawCounts[2],
                            extensionDrawCounts[3], extensionMaskedCount, extensionFallbackCount, extensionOmittedCount);
        }

        bool bAlphaClipCountsChanged = alphaClipFallbackCount != m_FramePlan->LoggedAlphaClipFallback;
        m_FramePlan->LoggedAlphaClipFallback = alphaClipFallbackCount;
        for (uint32_t cascadeIndex = 0; cascadeIndex < PhysicalLightingShadowCascadeCount; ++cascadeIndex)
        {
            bAlphaClipCountsChanged = bAlphaClipCountsChanged ||
                alphaClipDrawCounts[cascadeIndex] != m_FramePlan->LoggedAlphaClipDraws[cascadeIndex];
            m_FramePlan->LoggedAlphaClipDraws[cascadeIndex] = alphaClipDrawCounts[cascadeIndex];
        }
        if (bAlphaClipCountsChanged)
        {
            NORVES_LOG_INFO("ShadowMapPass",
                            "CSM の切り抜きの描画: CSM_ALPHA_CLIP c0=%u c1=%u c2=%u c3=%u fallback=%u",
                            alphaClipDrawCounts[0], alphaClipDrawCounts[1],
                            alphaClipDrawCounts[2], alphaClipDrawCounts[3], alphaClipFallbackCount);
        }

        // 候補数との差が省いた描画数になる。描画数か候補数が変わったときだけ記録する。
        bool bCasterCountsChanged = casterCandidateCount != m_FramePlan->LoggedCasterCandidates;
        m_FramePlan->LoggedCasterCandidates = casterCandidateCount;
        for (uint32_t cascadeIndex = 0; cascadeIndex < PhysicalLightingShadowCascadeCount; ++cascadeIndex)
        {
            bCasterCountsChanged = bCasterCountsChanged ||
                casterDrawCounts[cascadeIndex] != m_FramePlan->LoggedCasterDraws[cascadeIndex];
            m_FramePlan->LoggedCasterDraws[cascadeIndex] = casterDrawCounts[cascadeIndex];
        }
        if (bCasterCountsChanged)
        {
            NORVES_LOG_INFO("ShadowMapPass",
                            "CSM_CASTER_CULL c0=%u/%u c1=%u/%u c2=%u/%u c3=%u/%u",
                            casterDrawCounts[0], casterCandidateCount,
                            casterDrawCounts[1], casterCandidateCount,
                            casterDrawCounts[2], casterCandidateCount,
                            casterDrawCounts[3], casterCandidateCount);
        }
#endif

        // カスケードごとに描いたMegaGeometryの数と三角形数を、変わったときだけ記録する。
        bool bMegaCountsChanged = false;
        for (uint32_t cascadeIndex = 0; cascadeIndex < PhysicalLightingShadowCascadeCount; ++cascadeIndex)
        {
            bMegaCountsChanged = bMegaCountsChanged ||
                                 megaDrawCounts[cascadeIndex] != m_LoggedCsmMegaDraws[cascadeIndex] ||
                                 megaTriangleCounts[cascadeIndex] != m_LoggedCsmMegaTriangles[cascadeIndex] ||
                                 megaOmittedCounts[cascadeIndex] != m_LoggedCsmMegaOmitted[cascadeIndex];
            m_LoggedCsmMegaOmitted[cascadeIndex] = megaOmittedCounts[cascadeIndex];
            m_LoggedCsmMegaDraws[cascadeIndex] = megaDrawCounts[cascadeIndex];
            m_LoggedCsmMegaTriangles[cascadeIndex] = megaTriangleCounts[cascadeIndex];
        }
        if (csmMegaLevels != m_LoggedCsmMegaLevels)
        {
            bMegaCountsChanged = true;
            m_LoggedCsmMegaLevels = csmMegaLevels;
        }
        if (bMegaCountsChanged)
        {
            NORVES_LOG_INFO("ShadowMapPass",
                            "CSMへ描くMegaGeometry: csm_mega_casters=%u "
                            "csm_mega_draws=%u,%u,%u,%u csm_mega_omitted=%u,%u,%u,%u "
                            "csm_mega_triangles=%u,%u,%u,%u csm_mega_levels=\"%s\"",
                            megaCasterCount,
                            megaDrawCounts[0],
                            megaDrawCounts[1],
                            megaDrawCounts[2],
                            megaDrawCounts[3],
                            megaOmittedCounts[0],
                            megaOmittedCounts[1],
                            megaOmittedCounts[2],
                            megaOmittedCounts[3],
                            megaTriangleCounts[0],
                            megaTriangleCounts[1],
                            megaTriangleCounts[2],
                            megaTriangleCounts[3],
                            csmMegaLevels.empty() ? "" : csmMegaLevels.c_str());
        }

        ExecutePointShadows(context);
        extensionMaterials.clear();
    }

    bool ShadowMapPass::AreShadowResourcesReady() const
    {
        return m_ShadowRenderPass && m_ShadowFramebuffers.size() == CSM_CASCADE_COUNT && m_ShadowPipeline &&
               m_SkinnedShadowPipeline;
    }

    void ShadowMapPass::PlanShadowFrame(ViewRenderContext &context)
    {
        if (!m_FramePlan)
        {
            m_FramePlan = Container::MakeUnique<ShadowMapFramePlan>();
        }
        ShadowMapFramePlan& plan = *m_FramePlan;
        // 太陽の影の有効・自動停止は、このフレームのシーンの写しだけから決める。
        // 停止時は無効の行列とクリップマップを公開し、VSM も太陽の段を省く。
        const SunShadowFrameState sunShadow = context.SnapshotScene != nullptr
            ? EvaluateSunShadowFrameState(context.SnapshotScene->SunShadow, context.SnapshotScene->SkyAtmosphere)
            : SunShadowFrameState{};
#if NORVES_ENABLE_LOGGING
        if (sunShadow.bAutoDisabled != plan.LoggedSunShadowAutoDisabled)
        {
            plan.LoggedSunShadowAutoDisabled = sunShadow.bAutoDisabled;
            const float threshold = context.SnapshotScene != nullptr
                ? SanitizeSunShadowParameters(context.SnapshotScene->SunShadow).AutoDisableBelowSunIlluminanceLux
                : SunShadowParameters{}.AutoDisableBelowSunIlluminanceLux;
            NORVES_LOG_INFO("ShadowMapPass", "SUN_SHADOW_AUTO_DISABLED disabled=%d sun_lux=%.1f threshold=%.1f",
                            sunShadow.bAutoDisabled ? 1 : 0, sunShadow.SunIlluminanceLux, threshold);
        }
#endif
        context.ActiveShadowMapSettings = &m_Settings;
        // シーンの指定か既定の距離に上限を掛け、CSM と VSM で同じ到達距離を使う。
        float maxShadowDistance = m_Settings.MaxShadowDistance;
        if (context.SnapshotScene && context.SnapshotScene->SunShadow.MaxDistance > 0.0f)
        {
            maxShadowDistance = context.SnapshotScene->SunShadow.MaxDistance;
        }
        if (m_MaxDistanceLimit > 0.0f && maxShadowDistance > 0.0f)
        {
            maxShadowDistance = std::min(maxShadowDistance, m_MaxDistanceLimit);
        }
        CascadedShadowMatrixSettings cascadedSettings =
            MakeDefaultCascadedShadowMatrixSettings();
        cascadedSettings.ShadowMapResolution = m_Settings.Resolution;
        cascadedSettings.MaxShadowDistance = maxShadowDistance;
        cascadedSettings.Directional = MakeDirectionalShadowMatrixSettings(m_Settings);
        if (context.SnapshotScene != nullptr && context.SnapshotScene->SunShadow.SplitLambda > 0.0f)
        {
            cascadedSettings.SplitLambda = context.SnapshotScene->SunShadow.SplitLambda;
        }
        if (maxShadowDistance != m_LoggedMaxShadowDistance || cascadedSettings.SplitLambda != plan.LoggedSplitLambda)
        {
            m_LoggedMaxShadowDistance = maxShadowDistance;
            plan.LoggedSplitLambda = cascadedSettings.SplitLambda;
            NORVES_LOG_INFO("ShadowMapPass", "太陽の影の到達距離: sun_shadow_max_distance=%.1f m split_lambda=%.2f",
                            maxShadowDistance, cascadedSettings.SplitLambda);
        }

        const uint64_t instanceDataSize64 = context.InstanceDataBuffer
                                                ? context.InstanceDataBuffer->GetSize()
                                                : 0;
        const uint32_t instanceDataSize = instanceDataSize64 > 0xFFFFFFFFull
                                              ? 0xFFFFFFFFu
                                              : static_cast<uint32_t>(instanceDataSize64);

        // カスケードの視錐台の切片より光源側の遮蔽物もnear面で切り取らないよう、影を落とす
        // 物体の境界球を光源側の深度範囲に含める。MegaGeometryは上限を超える物も残し、
        // 粗いカスケードで上限内の段を描くときにnear面で切らない。
        // MegaGeometry は RenderThread の写しの変わった席だけを直した席ごとの写しから、範囲（格子）ごとの AABB を含める
        // （物の数ではなく範囲の数だけを見る。範囲に物が 1 つなら、その物の境界球そのもの）
        const uint32_t megaCasterCount = SyncMegaShadowCasters(m_MegaCasters, context, instanceDataSize);
#if NORVES_ENABLE_LOGGING
        if (m_ShadowMethod == ShadowMethod::Vsm)
        {
            const uint32_t budget = context.SnapshotScene != nullptr
                                        ? context.SnapshotScene->SunShadow.MaxShadowCasterTriangles
                                        : SunShadowParameters{}.MaxShadowCasterTriangles;
            uint32_t overBudgetMeshes = 0;
            if (m_MegaCasters)
            {
                for (const auto& [meshId, state] : m_MegaCasters->Meshes)
                {
                    if (IsMegaShadowMeshOverTriangleBudget(state.GpuData, budget))
                    {
                        ++overBudgetMeshes;
                    }
                }
            }
            if (overBudgetMeshes != plan.LoggedVsmOverBudgetMeshes || budget != plan.LoggedVsmBudget)
            {
                plan.LoggedVsmOverBudgetMeshes = overBudgetMeshes;
                plan.LoggedVsmBudget = budget;
                NORVES_LOG_INFO("ShadowMapPass", "VSM_SHADOW_CASTER_BUDGET over_budget_meshes=%u budget=%u kept_in_vsm=1",
                                overBudgetMeshes, budget);
            }
        }
#endif
        Container::VariableArray<BoundingSphere> casterBounds;
        CollectDirectionalShadowCasterBounds(context.SnapshotMeshProxies,
                                             context.SnapshotSkinnedMeshProxies,
                                             nullptr,
                                             casterBounds);
        if (megaCasterCount != 0u)
        {
            m_MegaCasters->Ranges.AppendBounds(casterBounds);
        }
        if (const RenderExtensionShadowCasterFrame* extensionCasters = GetExtensionShadowCasters(m_SceneView))
        {
            for (const RenderExtensionShadowCasterInstance& instance : extensionCasters->GetInstances())
            {
                casterBounds.push_back(instance.WorldSphere);
            }
        }
        // 元の Mega が隠れた個体も光源側の深度範囲に含め、板を near 面で欠けさせない。
        if (m_ImpostorShadowPipeline && context.Resources.Textures && context.SnapshotImpostorShadowCasters &&
            !context.SnapshotImpostorShadowCasters->empty() && context.SnapshotImpostorShadowAtlases)
        {
            const auto& atlases = *context.SnapshotImpostorShadowAtlases;
            Container::VariableArray<uint8_t> atlasReady;
            atlasReady.resize(atlases.size());
            // 解決はアトラスごとに一度だけ行い、描けない板で既存の深度範囲を広げない。
            for (size_t atlasIndex = 0; atlasIndex < atlases.size(); ++atlasIndex)
            {
                const auto& atlas = atlases[atlasIndex];
                atlasReady[atlasIndex] = atlas.AlbedoAtlas.IsValid() &&
                    atlas.AxisCellCountX > 0u && atlas.AxisCellCountY > 0u &&
                    atlas.AtlasWidth >= atlas.AxisCellCountX && atlas.AtlasHeight >= atlas.AxisCellCountY &&
                    context.Resources.Textures->GetRHITexturePtr(atlas.AlbedoAtlas) ? uint8_t{1} : uint8_t{0};
            }
            for (const ImpostorShadowCaster& caster : *context.SnapshotImpostorShadowCasters)
            {
                if (caster.AtlasIndex < atlasReady.size() && atlasReady[caster.AtlasIndex] != 0u)
                {
                    const BoundingSphere bounds = MakeImpostorShadowBounds(caster);
                    if (IsDrawableMegaBounds(bounds))
                    {
                        casterBounds.push_back(bounds);
                    }
                }
            }
        }
        const CascadedShadowMatrixResult cascadedShadowMatrices =
            sunShadow.bActive
                ? BuildCascadedShadowLightMatrices(context.SnapshotLightProxies,
                                                  context.GetActiveCamera(),
                                                  cascadedSettings,
                                                  &casterBounds)
                : CascadedShadowMatrixResult{};

        // 各カスケードのライトビュー・プロジェクションをGPU用データへ変換する。
        float lightViewData[PhysicalLightingShadowCascadeCount][16] = {};
        float lightProjData[PhysicalLightingShadowCascadeCount][16] = {};
        float splitDistances[PhysicalLightingShadowSplitCount] = {};
        for (uint32_t cascadeIndex = 0;
             cascadeIndex < PhysicalLightingShadowCascadeCount;
             ++cascadeIndex)
        {
            if (cascadedShadowMatrices.bEnabled)
            {
                const Math::Matrix4x4 lightProjMat =
                    context.Device->AdjustProjectionForClipSpace(
                        cascadedShadowMatrices.Cascades[cascadeIndex].Projection,
                        false);
                CopyShadowMatrixToShaderData(
                    cascadedShadowMatrices.Cascades[cascadeIndex].View,
                    lightViewData[cascadeIndex]);
                CopyShadowMatrixToShaderData(lightProjMat, lightProjData[cascadeIndex]);
            }
            else
            {
                CopyIdentityShadowMatricesToShaderData(
                    lightViewData[cascadeIndex],
                    lightProjData[cascadeIndex]);
            }
        }
        if (cascadedShadowMatrices.bEnabled)
        {
            for (uint32_t splitIndex = 0;
                 splitIndex < PhysicalLightingShadowSplitCount;
                 ++splitIndex)
            {
                splitDistances[splitIndex] = cascadedShadowMatrices.SplitDistances[splitIndex];
            }

            // 分割とテクセルの大きさはカメラのnear・画角・影の最大距離・分割の λ で決まるため、
            // 分割の奥が変わったときだけ記録する。
            const float splitFar = cascadedShadowMatrices.SplitDistances[CSM_CASCADE_COUNT];
            if (splitFar != m_LoggedCascadeSplitFar)
            {
                m_LoggedCascadeSplitFar = splitFar;
                NORVES_LOG_INFO("ShadowMapPass",
                                "CSMの分割: csm_splits=%.3f,%.3f,%.3f,%.3f,%.3f m "
                                "csm_texel_m=%.4f,%.4f,%.4f,%.4f",
                                cascadedShadowMatrices.SplitDistances[0],
                                cascadedShadowMatrices.SplitDistances[1],
                                cascadedShadowMatrices.SplitDistances[2],
                                cascadedShadowMatrices.SplitDistances[3],
                                cascadedShadowMatrices.SplitDistances[4],
                                cascadedShadowMatrices.Cascades[0].TexelSize,
                                cascadedShadowMatrices.Cascades[1].TexelSize,
                                cascadedShadowMatrices.Cascades[2].TexelSize,
                                cascadedShadowMatrices.Cascades[3].TexelSize);
            }
        }
        context.PhysicalLighting.PublishCascadedShadow(
            &lightViewData[0][0],
            &lightProjData[0][0],
            splitDistances,
            cascadedShadowMatrices.bEnabled ? cascadedShadowMatrices.CascadeCount : 0u,
            cascadedShadowMatrices.LightId,
            cascadedShadowMatrices.bEnabled);
        // --shadow-method=vsm: 太陽のクリップマップを CSM の行列と同じ太陽・カメラから毎フレーム作って公開する。描画は CSM のまま
        if (m_ShadowMethod == ShadowMethod::Vsm)
        {
            VirtualShadowMapClipmapSettings clipmapSettings;
            clipmapSettings.MaxShadowDistance = maxShadowDistance;
            // 影の距離が既定の段の被覆を超える（荒野の数 km）ときは、段 0 の幅と深度の範囲を広げて最も粗い段で覆う
            clipmapSettings = FitVirtualShadowMapClipmapToShadowDistance(clipmapSettings);
            const CameraProxy* activeCamera = context.GetActiveCamera();
            const VirtualShadowMapClipmap clipmap =
                sunShadow.bActive && activeCamera != nullptr
                    ? BuildVirtualShadowMapClipmap(context.SnapshotLightProxies, *activeCamera, clipmapSettings)
                    : VirtualShadowMapClipmap{};
            context.PhysicalLighting.PublishSunClipmap(clipmap);
            if (clipmap.bEnabled && !m_bLoggedVsmClipmap)
            {
                m_bLoggedVsmClipmap = true;
                LogVirtualShadowMapClipmapOnce(clipmap, cascadedShadowMatrices, *activeCamera,
                                               context.GetActiveRenderHeight());
            }
        }
        // R1の単一行列利用者にはcascade 0を公開し、P6移行まで互換性を保つ。
        context.PhysicalLighting.PublishDirectionalShadow(
            lightViewData[0],
            lightProjData[0],
            cascadedShadowMatrices.LightId,
            cascadedShadowMatrices.bEnabled,
            m_ShadowMapTexture,
            m_ShadowSampler);

        // SharedResourceRegistry は legacy/fallback bridge の互換経路でのみ公開する。
        if (m_bRegisterLegacyBridge && context.SharedResources)
        {
            context.SharedResources->RegisterTexturePtr("ShadowMap", m_ShadowMapTexture);
        }

        plan.Cascades = cascadedShadowMatrices;
        std::memcpy(plan.LightView, lightViewData, sizeof(plan.LightView));
        std::memcpy(plan.LightProjection, lightProjData, sizeof(plan.LightProjection));
        plan.MegaCasterCount = megaCasterCount;
        plan.InstanceDataSize = instanceDataSize;
        plan.bPlanned = true;
    }

    bool ShadowMapPass::DeclaresAllLayoutChanges() const
    {
        // グラフの Texture は影の地図とキューブ配列だけで、どちらも render pass の finalState（ShaderResource）が宣言と一致する。
        // 旧経路の SharedResources へは登録しない
        return m_bInitialized && !m_bRegisterLegacyBridge;
    }

    RGRecordPolicy ShadowMapPass::GetRecordPolicy() const
    {
        // 行列と PhysicalLighting への公開は準備段で済ませ、Execute は区間の借りる口から定数を借りて描画を積むだけ。
        // スキンの影の描画は共有のパレットの記録へ書くので、あるフレームは直列で記録する
        return DeclaresAllLayoutChanges() && !m_bHasSkinnedCasters ? RGRecordPolicy::Parallel : RGRecordPolicy::Serial;
    }

    void ShadowMapPass::PrepareParallelRecord(RenderGraphResources &resources, ViewRenderContext &context)
    {
        (void)resources;
        // VSM・照明・ボリュームのフォグが読むカスケードとクリップマップを、写す前の context へ公開する
        if (context.CommandList && AreShadowResourcesReady())
        {
            PlanShadowFrame(context);
        }
    }

    void ShadowMapPass::ReleasePointShadowAlphaClipResources()
    {
        m_PointShadowAlphaClipPipeline.reset();
        m_SkinnedPointShadowAlphaClipPipeline.reset();
        m_PointShadowAlphaClipVertexShader.reset();
        m_SkinnedPointShadowAlphaClipVertexShader.reset();
        m_PointShadowAlphaClipFragmentShader.reset();
        m_PointShadowAlphaClipUniformAllocator.Shutdown();
    }

    bool ShadowMapPass::HasPointShadowTargetsFor(uint32_t resolution) const
    {
        return HasShadowTargets(m_PointShadowCubeTexture, m_PointShadowFramebuffers,
                                ClampPointShadowResolution(resolution), PointShadowMaxLights * PointShadowFaceCount);
    }

    bool ShadowMapPass::HasPointShadowPipelines() const
    {
        return m_PointShadowPipeline && m_SkinnedPointShadowPipeline;
    }

    bool ShadowMapPass::HasPointShadowResourcesFor(uint32_t resolution) const
    {
        return HasPointShadowTargetsFor(resolution) && HasPointShadowPipelines();
    }

    bool ShadowMapPass::EnsurePointShadowResources(const ViewRenderContext& context)
    {
        // CSM と同様に、初期設定の解像度は SetPointShadowResolution で変更するまで保つ。
        const uint32_t faceResolution = m_Settings.PointShadowResolution;
        if (HasPointShadowTargetsFor(faceResolution) ||
            (m_PointShadowCubeTexture && faceResolution != ClampPointShadowResolution(faceResolution)))
        {
            return true;
        }
        if (m_bPointShadowResourcesFailed || !m_Device || !m_ShadowRenderPass || !context.ShaderMgr)
        {
            return false;
        }

        // 途中で失敗したら作りかけを捨て、以後は点光源の影を描かない（CSMと既存の描画は続ける）。
        const auto failPointShadow = [this](const char* reason)
        {
            NORVES_LOG_ERROR("ShadowMapPass", "点光源のキューブシャドウを作れません: %s", reason);
            m_PointShadowCubeTexture.reset();
            m_PointShadowFramebuffers.clear();
            m_PointShadowVertexShader.reset();
            m_SkinnedPointShadowVertexShader.reset();
            m_PointShadowFragmentShader.reset();
            m_PointShadowPipeline.reset();
            m_SkinnedPointShadowPipeline.reset();
            m_PointShadowUniformAllocator.Shutdown();
            ReleasePointShadowAlphaClipResources();
            m_bPointShadowResourcesFailed = true;
            return false;
        };

        // 灯ごとに6面（層 = 灯の番号 * 6 + 面）のキューブ配列。CSMと同じ深度形式で描き、
        // 深度には光源からの線形距離を範囲で割った値を書く。
        RHI::TextureDesc cubeDesc = RHI::TextureDesc::DepthStencil(
            faceResolution, faceResolution, m_Settings.DepthFormat, "PointShadowCubeMap");
        cubeDesc.ArraySize = PointShadowMaxLights;
        cubeDesc.Dimension = RHI::TextureDimension::Texture2D;
        cubeDesc.IsCubemap = true;
        if (!CreateShadowTargets(*m_Device, m_ShadowRenderPass, cubeDesc,
                                 m_PointShadowCubeTexture, m_PointShadowFramebuffers))
        {
            return failPointShadow("キューブのテクスチャかフレームバッファ");
        }

        // 解像度だけが変わったときは、シェーダー、パイプライン、定数の割り当てをそのまま使う。
        if (HasPointShadowPipelines())
        {
            return true;
        }

        m_PointShadowVertexShader =
            context.ShaderMgr->LoadShader("point_shadow.vert", RHI::ShaderStage::Vertex);
        m_SkinnedPointShadowVertexShader =
            context.ShaderMgr->LoadShader("skinned_point_shadow.vert", RHI::ShaderStage::Vertex);
        m_PointShadowFragmentShader =
            context.ShaderMgr->LoadShader("point_shadow.frag", RHI::ShaderStage::Pixel);
        if (!m_PointShadowVertexShader || !m_SkinnedPointShadowVertexShader ||
            !m_PointShadowFragmentShader)
        {
            return failPointShadow("シェーダー");
        }

        // set=0: 0=面のUBO（頂点・フラグメント）、7=インスタンス、8・9=スキニング
        RHI::DescriptorSetDesc setDesc;
        RHI::DescriptorBinding uboBinding;
        uboBinding.binding = 0;
        uboBinding.type = RHI::ResourceBindType::ConstantBuffer;
        uboBinding.stages = RHI::ShaderStage::Vertex | RHI::ShaderStage::Pixel;
        setDesc.bindings.push_back(uboBinding);
        for (uint32_t bindingIndex = 7; bindingIndex <= 9; ++bindingIndex)
        {
            RHI::DescriptorBinding storageBinding;
            storageBinding.binding = bindingIndex;
            storageBinding.type = RHI::ResourceBindType::StructuredBuffer;
            storageBinding.stages = RHI::ShaderStage::Vertex;
            setDesc.bindings.push_back(storageBinding);
        }
        if (!m_PointShadowUniformAllocator.Initialize(m_Device, sizeof(PointShadowFaceUBO), setDesc))
        {
            return failPointShadow("定数の割り当て");
        }

        RHI::GraphicsPipelineDesc pipelineDesc;
        pipelineDesc.vertexShader = m_PointShadowVertexShader;
        pipelineDesc.pixelShader = m_PointShadowFragmentShader;
        pipelineDesc.primitiveTopology = RHI::PrimitiveTopology::TriangleList;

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

        RHI::VertexAttributeDesc normalAttribute;
        normalAttribute.location = 1;
        normalAttribute.binding = 0;
        normalAttribute.format = RHI::Format::R32G32B32_FLOAT;
        normalAttribute.offset = sizeof(float) * 3;
        pipelineDesc.vertexAttributes.push_back(normalAttribute);

        // CSMと同じく、光源に背を向けた面や両面の材質もキューブへ描く。
        pipelineDesc.rasterState.polygonMode = RHI::PolygonMode::Fill;
        pipelineDesc.rasterState.cullMode = RHI::CullMode::None;
        pipelineDesc.rasterState.frontFace = RHI::FrontFace::Clockwise;
        pipelineDesc.rasterState.lineWidth = 1.0f;
        pipelineDesc.depthStencilState.depthTestEnable = true;
        pipelineDesc.depthStencilState.depthWriteEnable = true;
        pipelineDesc.depthStencilState.depthCompareOp = RHI::CompareOp::Less;
        pipelineDesc.renderPass = m_ShadowRenderPass;
        pipelineDesc.descriptorSetLayouts.push_back(setDesc);

        m_PointShadowPipeline = m_Device->CreateGraphicsPipeline(pipelineDesc);
        if (!m_PointShadowPipeline)
        {
            return failPointShadow("パイプライン");
        }

        RHI::GraphicsPipelineDesc skinnedPipelineDesc = pipelineDesc;
        skinnedPipelineDesc.vertexShader = m_SkinnedPointShadowVertexShader;
        skinnedPipelineDesc.vertexBindings.clear();
        skinnedPipelineDesc.vertexAttributes.clear();

        RHI::VertexBindingDesc skinnedVertexBinding;
        skinnedVertexBinding.binding = 0;
        skinnedVertexBinding.stride = sizeof(SkinnedMeshVertex);
        skinnedVertexBinding.inputRate = RHI::VertexInputRate::Vertex;
        skinnedPipelineDesc.vertexBindings.push_back(skinnedVertexBinding);

        RHI::VertexAttributeDesc skinnedPosition;
        skinnedPosition.location = 0;
        skinnedPosition.binding = 0;
        skinnedPosition.format = RHI::Format::R32G32B32_FLOAT;
        skinnedPosition.offset = 0;
        skinnedPipelineDesc.vertexAttributes.push_back(skinnedPosition);

        m_SkinnedPointShadowPipeline = m_Device->CreateGraphicsPipeline(skinnedPipelineDesc);
        if (!m_SkinnedPointShadowPipeline)
        {
            return failPointShadow("スキニング用のパイプライン");
        }

        // 不透明の資源を保ったまま、マスク用の記述子とパイプラインを別に作る。
        ReleasePointShadowAlphaClipResources();
        m_PointShadowAlphaClipVertexShader =
            context.ShaderMgr->LoadShader("point_shadow_alphaclip.vert", RHI::ShaderStage::Vertex);
        m_SkinnedPointShadowAlphaClipVertexShader =
            context.ShaderMgr->LoadShader("skinned_point_shadow_alphaclip.vert", RHI::ShaderStage::Vertex);
        m_PointShadowAlphaClipFragmentShader =
            context.ShaderMgr->LoadShader("point_shadow_alphaclip.frag", RHI::ShaderStage::Pixel);
        bool bAlphaClipReady = m_AlphaClipSampler && m_PointShadowAlphaClipVertexShader &&
                               m_SkinnedPointShadowAlphaClipVertexShader && m_PointShadowAlphaClipFragmentShader;
        if (bAlphaClipReady)
        {
            RHI::DescriptorSetDesc alphaDesc = setDesc;
            RHI::DescriptorBinding albedoBinding;
            albedoBinding.binding = 10;
            albedoBinding.type = RHI::ResourceBindType::CombinedImageSampler;
            albedoBinding.stages = RHI::ShaderStage::Pixel;
            alphaDesc.bindings.push_back(albedoBinding);
            bAlphaClipReady = m_PointShadowAlphaClipUniformAllocator.Initialize(
                m_Device, sizeof(PointShadowAlphaClipUBO), alphaDesc);
            if (bAlphaClipReady)
            {
                RHI::GraphicsPipelineDesc alphaPipelineDesc = pipelineDesc;
                alphaPipelineDesc.vertexShader = m_PointShadowAlphaClipVertexShader;
                alphaPipelineDesc.pixelShader = m_PointShadowAlphaClipFragmentShader;
                alphaPipelineDesc.descriptorSetLayouts.clear();
                alphaPipelineDesc.descriptorSetLayouts.push_back(alphaDesc);
                RHI::VertexAttributeDesc uvAttribute;
                uvAttribute.location = 2;
                uvAttribute.binding = 0;
                uvAttribute.format = RHI::Format::R32G32_FLOAT;
                uvAttribute.offset = sizeof(float) * 6;
                alphaPipelineDesc.vertexAttributes.push_back(uvAttribute);
                m_PointShadowAlphaClipPipeline = m_Device->CreateGraphicsPipeline(alphaPipelineDesc);

                RHI::GraphicsPipelineDesc skinnedAlphaPipelineDesc = skinnedPipelineDesc;
                skinnedAlphaPipelineDesc.vertexShader = m_SkinnedPointShadowAlphaClipVertexShader;
                skinnedAlphaPipelineDesc.pixelShader = m_PointShadowAlphaClipFragmentShader;
                skinnedAlphaPipelineDesc.descriptorSetLayouts.clear();
                skinnedAlphaPipelineDesc.descriptorSetLayouts.push_back(alphaDesc);
                m_SkinnedPointShadowAlphaClipPipeline = m_Device->CreateGraphicsPipeline(skinnedAlphaPipelineDesc);
                bAlphaClipReady = m_PointShadowAlphaClipPipeline && m_SkinnedPointShadowAlphaClipPipeline;
            }
        }
        if (!bAlphaClipReady)
        {
            if (!m_bLoggedPointShadowAlphaClipFailure)
            {
                NORVES_LOG_WARNING("ShadowMapPass", "点光源のキューブの切り抜き用資源を作れないため、不透明の影を描きます");
                m_bLoggedPointShadowAlphaClipFailure = true;
            }
            ReleasePointShadowAlphaClipResources();
        }

        NORVES_LOG_INFO("ShadowMapPass",
                        "点光源のキューブシャドウを作成: point_shadow_face_resolution=%u "
                        "point_shadow_max_lights=%u",
                        faceResolution,
                        PointShadowMaxLights);
        return true;
    }

    void ShadowMapPass::ExecutePointShadows(ViewRenderContext& context)
    {
        const uint32_t budget = context.SnapshotScene != nullptr
                                    ? context.SnapshotScene->SunShadow.MaxShadowCasterTriangles
                                    : SunShadowParameters{}.MaxShadowCasterTriangles;
        const PointShadowSnapshot* snapshot = context.SnapshotPointShadows;
        const uint32_t lightCount =
            snapshot != nullptr ? std::min(snapshot->LightCount, PointShadowMaxLights) : 0u;
        if (lightCount != m_LoggedPointShadowLightCount)
        {
            m_LoggedPointShadowLightCount = lightCount;
            NORVES_LOG_INFO("ShadowMapPass",
                            "点光源のキューブシャドウ: point_shadow_lights=%u",
                            lightCount);
        }
#if NORVES_ENABLE_LOGGING
        uint32_t alphaClipDrawCount = 0;
        uint32_t alphaClipFallbackCount = 0;
        const auto logAlphaClipCounts = [&]()
        {
            if (m_FramePlan && (alphaClipDrawCount != m_FramePlan->LoggedPointAlphaClipDraws ||
                                alphaClipFallbackCount != m_FramePlan->LoggedPointAlphaClipFallback))
            {
                m_FramePlan->LoggedPointAlphaClipDraws = alphaClipDrawCount;
                m_FramePlan->LoggedPointAlphaClipFallback = alphaClipFallbackCount;
                NORVES_LOG_INFO("ShadowMapPass",
                                "点光源のキューブの影の切り抜きの描画: POINT_SHADOW_ALPHA_CLIP draws=%u fallback=%u",
                                alphaClipDrawCount, alphaClipFallbackCount);
            }
        };
        uint32_t extensionDrawCount = 0;
        uint32_t extensionMaskedCount = 0;
        uint32_t extensionFallbackCount = 0;
        uint32_t extensionOmittedCount = 0;
        const auto logExtensionCounts = [&]()
        {
            if (m_FramePlan && (extensionDrawCount != m_FramePlan->LoggedPointExtensionDraws ||
                                extensionMaskedCount != m_FramePlan->LoggedPointExtensionMasked ||
                                extensionFallbackCount != m_FramePlan->LoggedPointExtensionFallback ||
                                extensionOmittedCount != m_FramePlan->LoggedPointExtensionOmitted))
            {
                m_FramePlan->LoggedPointExtensionDraws = extensionDrawCount;
                m_FramePlan->LoggedPointExtensionMasked = extensionMaskedCount;
                m_FramePlan->LoggedPointExtensionFallback = extensionFallbackCount;
                m_FramePlan->LoggedPointExtensionOmitted = extensionOmittedCount;
                NORVES_LOG_INFO("ShadowMapPass",
                                "POINT_SHADOW_EXTENSION_CASTERS draws=%u masked=%u fallback=%u omitted=%u",
                                extensionDrawCount, extensionMaskedCount, extensionFallbackCount, extensionOmittedCount);
            }
        };
#endif
        // 影を落とす点光源が無いフレームは何も描かない（Declareも公開しない）。
        if (lightCount == 0 || !m_PointShadowCubeHandle.IsValid() ||
            !EnsurePointShadowResources(context))
        {
#if NORVES_ENABLE_LOGGING
            logAlphaClipCounts();
            logExtensionCounts();
#endif
            return;
        }

        Container::VariableArray<ShadowCasterMeshBounds> meshBoundsByObject;
        BuildShadowCasterMeshBounds(context.SnapshotMeshProxies, meshBoundsByObject);

        const uint64_t instanceDataSize64 = context.InstanceDataBuffer
                                                ? context.InstanceDataBuffer->GetSize()
                                                : 0;
        const uint32_t instanceDataSize = instanceDataSize64 > 0xFFFFFFFFull
                                              ? 0xFFFFFFFFu
                                              : static_cast<uint32_t>(instanceDataSize64);

        // 影を落とす描画と境界球を用意し、スキンはパレットと主カメラの部位LODをここで確定する。
        struct PointShadowCaster
        {
            DrawCommand Command;
            ShadowAlphaClipMaterial Material;
            float VertexAnimMaterial0[4] = {};
            float VertexAnimMaterial1[4] = {};
            bool bVertexAnimated = false;
            BoundingSphere Bounds;
            bool bHasBounds = false;
            bool bSkinned = false;
            Container::VariableArray<uint8_t> GBufferPartLods;
            float MaxWorldScale = 1.0f;
            float ShadowTexelSize = 0.0f;
            bool bHasLodTables = false;
        };
        Container::VariableArray<PointShadowCaster> casters;
        Container::VariableArray<SkinnedPartDraw> scratchPartDraws;
        Container::VariableArray<uint8_t> scratchPartLods;
        Container::VariableArray<uint8_t> skinnedPartVisibility;
        const CameraProxy* mainCamera = context.GetActiveCamera();
        const SkinnedLodView mainSkinnedLodView = mainCamera
            ? MakeSkinnedLodView(CameraViewConstants::BuildForDevice(
                                     *mainCamera, context.GetActiveAspectRatio(), context.Device),
                                 context.GetActiveRenderHeight())
            : SkinnedLodView{};
        const DrawCommandView drawCommands = context.GetActiveDrawCommands();
        auto* meshes = context.Resources.Meshes;
        if (m_SceneRenderer && (meshes || context.SkinnedMeshes))
        {
            for (const DrawCommand& command : drawCommands)
            {
                if (!command.Draw.bCastShadow)
                {
                    continue;
                }
                PointShadowCaster caster;
                caster.bSkinned = command.Draw.PayloadKind == DrawPayloadKind::Skinned;
                if (caster.bSkinned)
                {
                    if (!TryPrepareSkinnedCommand(context, command, caster.Command))
                    {
                        continue;
                    }
                    caster.Command.Pipeline = m_SkinnedPointShadowPipeline;
                    caster.Command.Skinned.PartDraws.clear();
                }
                else
                {
                    if (!context.InstanceDataBuffer || instanceDataSize == 0)
                    {
                        continue;
                    }
                    caster.Command = command;
                    caster.Command.Pipeline = m_PointShadowPipeline;
                }
                caster.Material = ResolveShadowAlphaClipMaterial(context, command, m_DefaultWhiteTexture);
                if (!caster.bSkinned && !caster.Material.UsesAlphaClip())
                {
                    const MaterialResourceData* materialData = context.Resources.Materials && command.Draw.MaterialHandle.IsValid()
                        ? context.Resources.Materials->GetData(command.Draw.MaterialHandle) : nullptr;
                    caster.bVertexAnimated = MaterialHasVertexAnimation(materialData);
                    if (caster.bVertexAnimated)
                    {
                        PackVertexAnimationMaterialConstants(materialData->VertexAnimation,
                            caster.VertexAnimMaterial0, caster.VertexAnimMaterial1);
                    }
                }
                if (caster.Material.bMasked && caster.bSkinned && command.Draw.ShadingParams[3] >= 0.0f)
                {
                    caster.Material.Coverage = command.Draw.ShadingParams[3];
                }
                caster.bHasBounds = ResolveShadowCasterDrawBounds(command,
                                                                 meshBoundsByObject,
                                                                 context.SnapshotSkinnedMeshProxies,
                                                                 caster.Bounds);
                if (caster.bSkinned &&
                    context.SkinnedMeshes->ResolvePartDraws(
                        caster.Command.Skinned.FrameLease, caster.Command, mainSkinnedLodView,
                        0.0f, scratchPartDraws, &caster.GBufferPartLods))
                {
                    caster.bHasLodTables = true;
                    caster.MaxWorldScale = ComputeSkinnedMaxWorldScale(caster.Command.Draw.WorldMatrix);
                }
                casters.push_back(caster);
            }
        }

        // MegaGeometry（岩・小屋など）はCSMと同じ集め方で、境界球がかかる面へだけ、光源からの距離のテクセルに見合う段を描く。
        Container::VariableArray<MegaShadowCaster> megaCasters;
        if (SyncMegaShadowCasters(m_MegaCasters, context, instanceDataSize) != 0u)
        {
            CollectMegaShadowCasters(*m_MegaCasters, megaCasters);
        }

        const RenderExtensionShadowCasterFrame* extensionCasters = GetExtensionShadowCasters(m_SceneView);
        bool bPointExtensionCasters = false;
        if (extensionCasters)
        {
            for (const RenderExtensionShadowCasterDraw& draw : extensionCasters->GetDraws())
            {
                if (draw.bPointLightShadow)
                {
                    bPointExtensionCasters = true;
                    break;
                }
            }
        }

        RHI::Viewport viewport;
        viewport.x = 0.0f;
        viewport.y = 0.0f;
        viewport.width = static_cast<float>(m_Settings.PointShadowResolution);
        viewport.height = static_cast<float>(m_Settings.PointShadowResolution);
        viewport.minDepth = 0.0f;
        viewport.maxDepth = 1.0f;

        RHI::ScissorRect scissor;
        scissor.left = 0;
        scissor.top = 0;
        scissor.right = static_cast<int32_t>(m_Settings.PointShadowResolution);
        scissor.bottom = static_cast<int32_t>(m_Settings.PointShadowResolution);

        // 面ごとに描いたMegaGeometryの段（「l灯f面=メッシュ名:段/三角形数,...」）
        Container::String pointMegaLevels;

        // 使わないキューブの面も消去だけ行い、配列の全層を読める状態にする。
        for (uint32_t cubeIndex = 0; cubeIndex < PointShadowMaxLights; ++cubeIndex)
        {
            const bool bActiveLight = cubeIndex < lightCount;
            const PointShadowLightSnapshot* light =
                bActiveLight ? &snapshot->Lights[cubeIndex] : nullptr;
            const Math::Matrix4x4 projection =
                bActiveLight ? context.Device->AdjustProjectionForClipSpace(light->Faces.Projection,
                                                                            false)
                             : Math::Matrix4x4::Identity;

            // 部位の描画範囲は面ごとに組み立て、LOD に使うテクセル幅は光源ごとに求めて6面で共有する。
            if (bActiveLight)
            {
                for (PointShadowCaster& caster : casters)
                {
                    if (!caster.bHasLodTables)
                    {
                        continue;
                    }

                    caster.ShadowTexelSize = 0.0f;
                    if (caster.bHasBounds && m_Settings.PointShadowResolution != 0u &&
                        PointShadowCasterIntersectsLight(caster.Bounds, *light))
                    {
                        const Math::Vector3 center(caster.Bounds.CenterX, caster.Bounds.CenterY, caster.Bounds.CenterZ);
                        const float texelSize = ComputeSkinnedCubeFaceTexelMeters(
                            center, caster.Bounds.Radius, light->Position, m_Settings.PointShadowResolution);
                        if (texelSize > 0.0f && std::isfinite(texelSize))
                        {
                            caster.ShadowTexelSize = texelSize;
                        }
                    }
                }
            }

            for (uint32_t faceIndex = 0; faceIndex < PointShadowFaceCount; ++faceIndex)
            {
                auto faceCommands = MakeShared<Container::VariableArray<DrawCommand>>();
                if (bActiveLight && (!casters.empty() || !megaCasters.empty() || bPointExtensionCasters))
                {
                    PointShadowFaceUBO faceData = {};
                    CopyShadowMatrixToShaderData(light->Faces.Views[faceIndex], faceData.Base.lightView);
                    CopyShadowMatrixToShaderData(projection, faceData.Base.lightProjection);
                    faceData.Base.lightPositionAndInvRange[0] = light->Position.x;
                    faceData.Base.lightPositionAndInvRange[1] = light->Position.y;
                    faceData.Base.lightPositionAndInvRange[2] = light->Position.z;
                    faceData.Base.lightPositionAndInvRange[3] = 1.0f / light->Range;
                    std::memcpy(faceData.vertexAnimTime, m_FramePlan->VertexAnimTime, sizeof(faceData.vertexAnimTime));
                    std::memcpy(faceData.windA, m_FramePlan->WindA, sizeof(faceData.windA));
                    std::memcpy(faceData.windB, m_FramePlan->WindB, sizeof(faceData.windB));

                    // 頂点アニメの無い非スキンの描画は、この面の定数と記述子セットを共有する。
                    RHI::DescriptorSetPtr sharedFaceSet;
                    // 頂点アニメのある不透明材質は、面の中で材質ごとに定数と記述子セットを共有する。
                    struct AnimatedFaceBinding
                    {
                        MaterialHandle Handle;
                        RHI::DescriptorSetPtr Set;
                    };
                    Container::VariableArray<AnimatedFaceBinding> animatedFaceSets;
                    SkinnedShadowComponentBindings<RHI::DescriptorSetPtr> skinnedFaceSets;
                    // 静的は解決済みの値で共有し、スキンは材質ごとに部品の共有を分ける。
                    struct AlphaClipFaceBindings
                    {
                        MaterialHandle Handle;
                        ShadowAlphaClipMaterial Material;
                        bool bSkinned = false;
                        RHI::DescriptorSetPtr StaticSet;
                        SkinnedShadowComponentBindings<RHI::DescriptorSetPtr> SkinnedSets;
                    };
                    Container::VariableArray<AlphaClipFaceBindings> alphaFaceSets;
                    for (const PointShadowCaster& caster : casters)
                    {
                        if (caster.bHasBounds &&
                            !PointShadowCasterIntersectsLight(caster.Bounds, *light))
                        {
                            continue;
                        }

                        if (caster.bHasLodTables)
                        {
                            const auto& skinned = caster.Command.Skinned;
                            const auto& tables = skinned.FrameLease->AssetLease->GetLodTables();
                            const uint32_t subMeshIndex = caster.Command.Draw.SubMeshIndex;
                            BuildSkinnedPartVisibility(
                                tables, subMeshIndex, caster.Command,
                                [&](Math::AABB worldBounds)
                                {
                                    BoundingSphere sphere;
                                    return !TryMakeSkinnedPartBoundsSphere(worldBounds, sphere) ||
                                        (PointShadowCasterIntersectsLight(sphere, *light) &&
                                         PointShadowFaceMayContainSphere(*light, faceIndex, sphere));
                                },
                                skinnedPartVisibility);
                            BuildSkinnedShadowPartDraws(
                                tables, subMeshIndex, caster.GBufferPartLods, caster.MaxWorldScale,
                                caster.ShadowTexelSize, skinned.MinLod, skinned.ForcedLod,
                                scratchPartLods, scratchPartDraws, DefaultSkinnedLodSettings, skinnedPartVisibility);
                            if (scratchPartDraws.empty())
                            {
                                continue;
                            }
                        }

                        DrawCommand drawCommand = caster.Command;
                        const ShadowAlphaClipMaterial& material = caster.Material;
                        const RHI::PipelinePtr& alphaPipeline = caster.bSkinned
                            ? m_SkinnedPointShadowAlphaClipPipeline : m_PointShadowAlphaClipPipeline;
                        bool bAlphaClip = false;
                        if (material.UsesAlphaClip() && material.Albedo && alphaPipeline && m_AlphaClipSampler &&
                            m_PointShadowAlphaClipUniformAllocator.IsInitialized())
                        {
                            const auto createAlphaSet = [&]() -> RHI::DescriptorSetPtr
                            {
                                auto allocation = m_PointShadowAlphaClipUniformAllocator.Allocate(context.FrameResources);
                                if (!allocation.IsValid())
                                {
                                    return {};
                                }
                                PointShadowAlphaClipUBO alphaUbo = {};
                                alphaUbo.Base = faceData.Base;
                                alphaUbo.alphaClip[0] = material.Cutoff;
                                alphaUbo.alphaClip[1] = material.Coverage;
                                alphaUbo.alphaClip[2] = material.bSparse ? 1.0f : 0.0f;
                                std::memcpy(alphaUbo.dissolveSweep, material.DissolveSweep, sizeof(alphaUbo.dissolveSweep));
                                alphaUbo.dissolveParams[0] = material.bDissolve ? 1.0f : 0.0f;
                                alphaUbo.dissolveParams[1] = material.DissolveNoiseScale;
                                alphaUbo.dissolveParams[2] = material.DissolveThreshold;
                                std::memcpy(alphaUbo.dissolveProtectBones, material.DissolveProtectBones,
                                            sizeof(alphaUbo.dissolveProtectBones));
                                allocation.Write(&alphaUbo, sizeof(alphaUbo));
                                allocation.DescriptorSet->BindTexture(10, material.Albedo);
                                allocation.DescriptorSet->BindSampler(10, m_AlphaClipSampler);
                                if (caster.bSkinned)
                                {
                                    if (!BindSkinnedShadowStorage(drawCommand.Skinned.Prepared, allocation.DescriptorSet.get()))
                                    {
                                        return {};
                                    }
                                }
                                else
                                {
                                    allocation.DescriptorSet->BindStorageBuffer(7, context.InstanceDataBuffer, 0, instanceDataSize);
                                    allocation.DescriptorSet->Update();
                                }
                                return allocation.DescriptorSet;
                            };
                            size_t bindingIndex = 0;
                            for (; bindingIndex < alphaFaceSets.size(); ++bindingIndex)
                            {
                                const AlphaClipFaceBindings& binding = alphaFaceSets[bindingIndex];
                                if (binding.bSkinned == caster.bSkinned &&
                                    (!caster.bSkinned || binding.Handle == drawCommand.Draw.MaterialHandle) &&
                                    HasSameShadowAlphaClipValues(binding.Material, material))
                                {
                                    break;
                                }
                            }
                            if (bindingIndex == alphaFaceSets.size())
                            {
                                AlphaClipFaceBindings binding;
                                binding.Handle = drawCommand.Draw.MaterialHandle;
                                binding.Material = material;
                                binding.bSkinned = caster.bSkinned;
                                if (!caster.bSkinned)
                                {
                                    binding.StaticSet = createAlphaSet();
                                }
                                alphaFaceSets.push_back(binding);
                            }
                            AlphaClipFaceBindings& binding = alphaFaceSets[bindingIndex];
                            if (caster.bSkinned)
                            {
                                const auto& prepared = drawCommand.Skinned.Prepared;
                                const SkinnedShadowBindingKey key{prepared.ComponentId, prepared.PreparationEpoch,
                                    prepared.MeshHandle.Id, prepared.MeshHandle.Generation,
                                    prepared.PaletteBuffer.get(), prepared.VertexBuffer.get()};
                                bAlphaClip = binding.SkinnedSets.TryGet(key, createAlphaSet, drawCommand.DescriptorSet);
                            }
                            else
                            {
                                drawCommand.DescriptorSet = binding.StaticSet;
                                bAlphaClip = static_cast<bool>(binding.StaticSet);
                            }
                        }
                        if (bAlphaClip)
                        {
                            drawCommand.Pipeline = alphaPipeline;
                        }
                        else if (caster.bSkinned)
                        {
                            const auto& prepared = drawCommand.Skinned.Prepared;
                            const SkinnedShadowBindingKey key{prepared.ComponentId,prepared.PreparationEpoch,
                                prepared.MeshHandle.Id,prepared.MeshHandle.Generation,
                                prepared.PaletteBuffer.get(),prepared.VertexBuffer.get()};
                            const auto createSet = [&]() -> RHI::DescriptorSetPtr
                            {
                                auto allocation = m_PointShadowUniformAllocator.Allocate(context.FrameResources);
                                if (!allocation.UniformBuffer || !allocation.DescriptorSet)
                                {
                                    NORVES_LOG_WARNING("ShadowMapPass",
                                        "点光源の影のUBOが足りないためcomponent全体を省きます");
                                    return {};
                                }
                                allocation.Write(&faceData, sizeof(faceData));
                                if (!BindSkinnedShadowStorage(prepared,allocation.DescriptorSet.get()))
                                {
                                    return {};
                                }
                                return allocation.DescriptorSet;
                            };
                            if (!skinnedFaceSets.TryGet(key,createSet,drawCommand.DescriptorSet))
                            {
                                continue;
                            }
                        }
                        else if (caster.bVertexAnimated)
                        {
                            size_t bindingIndex = 0;
                            for (; bindingIndex < animatedFaceSets.size(); ++bindingIndex)
                            {
                                if (animatedFaceSets[bindingIndex].Handle == drawCommand.Draw.MaterialHandle)
                                {
                                    break;
                                }
                            }
                            if (bindingIndex == animatedFaceSets.size())
                            {
                                AnimatedFaceBinding binding;
                                binding.Handle = drawCommand.Draw.MaterialHandle;
                                auto allocation = m_PointShadowUniformAllocator.Allocate(context.FrameResources);
                                if (allocation.IsValid())
                                {
                                    PointShadowFaceUBO animatedFaceData = faceData;
                                    std::memcpy(animatedFaceData.vertexAnimMaterial0, caster.VertexAnimMaterial0,
                                                sizeof(animatedFaceData.vertexAnimMaterial0));
                                    std::memcpy(animatedFaceData.vertexAnimMaterial1, caster.VertexAnimMaterial1,
                                                sizeof(animatedFaceData.vertexAnimMaterial1));
                                    allocation.Write(&animatedFaceData, sizeof(animatedFaceData));
                                    allocation.DescriptorSet->BindStorageBuffer(7, context.InstanceDataBuffer, 0, instanceDataSize);
                                    allocation.DescriptorSet->Update();
                                    binding.Set = allocation.DescriptorSet;
                                }
                                else
                                {
                                    NORVES_LOG_WARNING("ShadowMapPass",
                                        "点光源の影のUBOが足りないため、この面の頂点アニメ材質の描画を省きます");
                                }
                                animatedFaceSets.push_back(binding);
                            }
                            drawCommand.DescriptorSet = animatedFaceSets[bindingIndex].Set;
                            if (!drawCommand.DescriptorSet)
                            {
                                continue;
                            }
                        }
                        else
                        {
                            if (!sharedFaceSet)
                            {
                                auto allocation = m_PointShadowUniformAllocator.Allocate(context.FrameResources);
                                if (!allocation.UniformBuffer)
                                {
                                    NORVES_LOG_WARNING("ShadowMapPass",
                                                       "点光源の影のUBOが足りないため面の描画を省きます");
                                    break;
                                }
                                allocation.Write(&faceData, sizeof(faceData));
                                allocation.DescriptorSet->BindStorageBuffer(7,
                                                                            context.InstanceDataBuffer,
                                                                            0,
                                                                            instanceDataSize);
                                allocation.DescriptorSet->Update();
                                sharedFaceSet = allocation.DescriptorSet;
                            }
                            drawCommand.DescriptorSet = sharedFaceSet;
                        }
                        drawCommand.DescriptorSetSlot = 0;
                        if (caster.bHasLodTables)
                        {
                            drawCommand.Skinned.PartDraws = scratchPartDraws;
                        }
                        faceCommands->push_back(std::move(drawCommand));
#if NORVES_ENABLE_LOGGING
                        if (bAlphaClip)
                        {
                            ++alphaClipDrawCount;
                        }
                        else if (material.UsesAlphaClip())
                        {
                            ++alphaClipFallbackCount;
                        }
#endif
                    }

                    // 点光源へ描く印のある束だけを、光源とこの面にかかる場合に描く。
                    if (bPointExtensionCasters)
                    {
                        const auto& draws = extensionCasters->GetDraws();
                        const auto& instances = extensionCasters->GetInstances();
                        const auto& materials = m_FramePlan->ExtensionMaterials;
                        bool bOutOfConstants = false;
                        for (size_t drawIndex = 0; drawIndex < draws.size(); ++drawIndex)
                        {
                            const RenderExtensionShadowCasterDraw& draw = draws[drawIndex];
                            if (!draw.bPointLightShadow)
                            {
                                continue;
                            }
                            const ShadowAlphaClipMaterial& material = materials[drawIndex];
                            for (uint32_t instanceIndex = 0; instanceIndex < draw.InstanceCount; ++instanceIndex)
                            {
                                const RenderExtensionShadowCasterInstance& instance =
                                    instances[draw.FirstInstance + instanceIndex];
                                if (!PointShadowCasterIntersectsLight(instance.WorldSphere, *light) ||
                                    !PointShadowFaceMayContainSphere(*light, faceIndex, instance.WorldSphere))
                                {
                                    continue;
                                }
                                if (!context.InstanceDataBuffer || instanceDataSize == 0)
                                {
#if NORVES_ENABLE_LOGGING
                                    ++extensionOmittedCount;
#endif
                                    continue;
                                }
                                bool bAlphaClip = false;
                                auto allocation = AllocateExtensionShadowUniform(context, material,
                                    m_PointShadowAlphaClipPipeline, m_AlphaClipSampler,
                                    m_PointShadowAlphaClipUniformAllocator, m_PointShadowUniformAllocator, bAlphaClip);
                                if (!allocation.IsValid())
                                {
                                    // この面の残りを数えて、拡張の描画を抜ける。
#if NORVES_ENABLE_LOGGING
                                    extensionOmittedCount += CountRemainingExtensionCasters(
                                        *extensionCasters, drawIndex, instanceIndex,
                                        [&](const RenderExtensionShadowCasterDraw& remainingDraw,
                                            const RenderExtensionShadowCasterInstance& remaining)
                                        {
                                            return remainingDraw.bPointLightShadow &&
                                                PointShadowCasterIntersectsLight(remaining.WorldSphere, *light) &&
                                                PointShadowFaceMayContainSphere(*light, faceIndex, remaining.WorldSphere);
                                        });
#endif
                                    bOutOfConstants = true;
                                    break;
                                }

                                PointShadowFaceUBO ubo = faceData;
                                std::memcpy(ubo.Base.world, instance.World, sizeof(ubo.Base.world));
                                ubo.Base.worldSource[0] = 1.0f;
                                if (bAlphaClip)
                                {
                                    PointShadowAlphaClipUBO alphaUbo = {};
                                    alphaUbo.Base = ubo.Base;
                                    alphaUbo.alphaClip[0] = material.Cutoff;
                                    alphaUbo.alphaClip[1] = material.Coverage;
                                    alphaUbo.alphaClip[2] = material.bSparse ? 1.0f : 0.0f;
                                    std::memcpy(alphaUbo.dissolveSweep, material.DissolveSweep, sizeof(alphaUbo.dissolveSweep));
                                    alphaUbo.dissolveParams[0] = material.bDissolve ? 1.0f : 0.0f;
                                    alphaUbo.dissolveParams[1] = material.DissolveNoiseScale;
                                    alphaUbo.dissolveParams[2] = material.DissolveThreshold;
                                    std::memcpy(alphaUbo.dissolveProtectBones, material.DissolveProtectBones,
                                                sizeof(alphaUbo.dissolveProtectBones));
                                    allocation.Write(&alphaUbo, sizeof(alphaUbo));
                                }
                                else
                                {
                                    allocation.Write(&ubo, sizeof(ubo));
                                }
                                BindExtensionShadowResources(allocation, context, instanceDataSize,
                                                             material, m_AlphaClipSampler, bAlphaClip);
                                faceCommands->push_back(MakeExtensionShadowDrawCommand(
                                    draw, bAlphaClip ? m_PointShadowAlphaClipPipeline : m_PointShadowPipeline,
                                    allocation.DescriptorSet));
#if NORVES_ENABLE_LOGGING
                                ++extensionDrawCount;
                                if (bAlphaClip)
                                {
                                    ++extensionMaskedCount;
                                }
                                else if (material.UsesAlphaClip())
                                {
                                    ++extensionFallbackCount;
                                }
#endif
                            }
                            if (bOutOfConstants)
                            {
                                break;
                            }
                        }
                    }

                    Container::String faceLevels;
                    for (const MegaShadowCaster& megaCaster : megaCasters)
                    {
                        if (!PointShadowCasterIntersectsLight(megaCaster.Bounds, *light) ||
                            !PointShadowFaceMayContainSphere(*light, faceIndex, megaCaster.Bounds))
                        {
                            continue;
                        }
                        // 90°の面では、光源から距離 d の所の1テクセルは 2d/解像度。物の最も近い所で測る。
                        const float dx = megaCaster.Bounds.CenterX - light->Position.x;
                        const float dy = megaCaster.Bounds.CenterY - light->Position.y;
                        const float dz = megaCaster.Bounds.CenterZ - light->Position.z;
                        const float nearestDistance =
                            std::sqrt(dx * dx + dy * dy + dz * dz) - megaCaster.Bounds.Radius;
                        const float texelSize = nearestDistance > 0.0f
                                                    ? 2.0f * nearestDistance /
                                                          static_cast<float>(m_Settings.PointShadowResolution)
                                                    : 0.0f;
                        const MegaShadowRange range = ResolveMegaShadowRange(megaCaster, texelSize);
                        if (m_FramePlan
                                ? !AdmitMegaShadowCasterDraw(megaCaster, range, budget, m_FramePlan->MegaBudgetWarnings)
                                : ExceedsShadowCasterTriangleBudget(range.IndexCount / 3u, budget))
                        {
                            continue;
                        }
                        auto allocation = m_PointShadowUniformAllocator.Allocate(context.FrameResources);
                        if (!allocation.UniformBuffer)
                        {
                            NORVES_LOG_WARNING("ShadowMapPass",
                                               "点光源の影のUBOが足りないためMegaGeometryの描画を省きます");
                            break;
                        }
                        PointShadowFaceUBO megaFaceData = faceData;
                        std::memcpy(megaFaceData.Base.world, megaCaster.World, sizeof(megaFaceData.Base.world));
                        megaFaceData.Base.worldSource[0] = 1.0f;
                        allocation.Write(&megaFaceData, sizeof(megaFaceData));
                        // インスタンスは読まないが、レイアウトの束縛を満たすために結ぶ。
                        allocation.DescriptorSet->BindStorageBuffer(7,
                                                                    context.InstanceDataBuffer,
                                                                    0,
                                                                    instanceDataSize);
                        allocation.DescriptorSet->Update();
                        faceCommands->push_back(MakeMegaShadowDrawCommand(
                            megaCaster, range, m_PointShadowPipeline, allocation.DescriptorSet));
                        AppendMegaShadowLevel(faceLevels, megaCaster, range);
                    }
                    if (!megaCasters.empty())
                    {
                        char faceLabel[32] = {};
                        std::snprintf(faceLabel,
                                      sizeof(faceLabel),
                                      "%sl%uf%u=",
                                      pointMegaLevels.empty() ? "" : " ",
                                      cubeIndex,
                                      faceIndex);
                        pointMegaLevels += faceLabel;
                        pointMegaLevels += faceLevels;
                    }
                }

                context.EnqueueFrameCommand(FrameCommand::CreateGeometryPass(
                    m_ShadowRenderPass,
                    m_PointShadowFramebuffers[cubeIndex * PointShadowFaceCount + faceIndex],
                    faceCommands,
                    viewport,
                    scissor,
                    meshes));
            }
        }

#if NORVES_ENABLE_LOGGING
        logAlphaClipCounts();
        logExtensionCounts();
#endif
        if (pointMegaLevels != m_LoggedPointMegaLevels)
        {
            m_LoggedPointMegaLevels = pointMegaLevels;
            NORVES_LOG_INFO("ShadowMapPass",
                            "点光源のキューブへ描くMegaGeometry: point_mega_levels=\"%s\"",
                            pointMegaLevels.empty() ? "" : pointMegaLevels.c_str());
        }
    }

    bool ShadowMapPass::TryPrepareSkinnedCommand(
        ViewRenderContext& context,
        const DrawCommand& source,
        DrawCommand& outCommand) const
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
        if (!frameLease || (frameLease->ComponentId != 0 && frameLease->ComponentId != source.Draw.SourceMeshComponentId))
        {
            return false;
        }
        SkinnedMeshPreparedDraw prepared;
        if (!context.SkinnedMeshes->PrepareDraw(frameLease,
                                                source.Skinned.BonePalette,
                                                source.Draw.WorldMatrix,
                                                prepared))
        {
            return false;
        }

        outCommand = source;
        outCommand.Draw.InstanceCount = 1;
        outCommand.Draw.bInstanced = false;
        outCommand.Skinned.PassKind = SkinnedMeshPassKind::Shadow;
        outCommand.Skinned.FrameLease = frameLease;
        outCommand.Skinned.Prepared = prepared;
        outCommand.Pipeline = m_SkinnedShadowPipeline;
        return true;
    }

} // namespace NorvesLib::Core::Rendering
