// 撮影用の Capture.ObjectId に、GBuffer の深度と一致した最初の有効な ID を記録するパスを定義する。
#pragma once

#include "Debug/DebugConfig.h"

#if NORVES_ENABLE_STATS

#include "Container/FixedArray.h"
#include "Container/UnorderedMap.h"
#include "Container/VariableArray.h"
#include "Rendering/IViewPass.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"
#include "RHI/IDevice.h"
#include "Text/IdentityPool.h"

namespace NorvesLib::Core::Rendering::RenderGraphResourceNames
{
    inline constexpr Identity CaptureObjectId = Identity::Literal("Capture.ObjectId", sizeof("Capture.ObjectId") - 1);
    inline constexpr Identity CaptureObjectIdVisDepth = Identity::Literal("Capture.ObjectIdVisDepth", sizeof("Capture.ObjectIdVisDepth") - 1);
}

namespace NorvesLib::Core::Rendering
{
    /**
     * @brief 添付のアルファが 0 のときだけ ID を受け入れ、以降は先に書いた ID を保持する。
     * @note 描き直しは GBuffer の断片の破棄(Masked の alpha test・ディゾルブのしきい値・LOD のクロスフェードと
     *       視界確保のディザ・毛の切り抜き)を再現しない。そのため別の物の断片と最終の深度がちょうど一致する画素では、
     *       ID が GBuffer の勝者とずれることがある。
     */
    inline constexpr RHI::BlendAttachmentDesc ObjectIdBlendAttachment{
        .blendEnable = true,
        .srcColorBlendFactor = RHI::BlendFactor::InvDstAlpha,
        .dstColorBlendFactor = RHI::BlendFactor::DstAlpha,
    };

    struct FrameUploadAllocation;
    class GBufferProgramRegistry;
    class MegaGeometryPass;
    class SkinningComputePass;
    class VisibilityRasterPass;
    class VisibilityResolvePass;

    /** @brief 可視バッファの解決直後の深度を、撮影用 ID の照合のために保存する。 */
    class ObjectIdVisDepthSnapshotPass final : public IViewPass, public IRenderGraphPass
    {
    public:
        const char* GetName() const override { return "ObjectIdVisDepthSnapshotPass"; }

        bool Initialize(ViewRenderContext& context) override;
        void Shutdown() override;
        void Setup(ViewRenderContext&) override {}
        void Execute(ViewRenderContext&) override {}

        void Declare(RenderGraphBuilder& builder) override;
        void Execute(RenderGraphResources& resources, ViewRenderContext& context) override;

        void SetResolvePass(const VisibilityResolvePass* pass) { m_ResolvePass = pass; }
        bool HasSnapshot(uint64_t frameNumber) const
        {
            return m_SnapshotFrameNumber != UINT64_MAX && m_SnapshotFrameNumber == frameNumber;
        }

    private:
        const VisibilityResolvePass* m_ResolvePass = nullptr;
        RHI::RenderPassPtr m_RenderPass;
        RHI::PipelinePtr m_Pipeline;
        RHI::SamplerPtr m_Sampler;
        RHI::DescriptorSetLayoutPtr m_DescriptorSetLayout;
        RGTextureHandle m_DepthHandle;
        RGTextureHandle m_OutputHandle;
        uint64_t m_SnapshotFrameNumber = UINT64_MAX;
    };

    /** @brief 撮影用の連番と元のオブジェクト ID の対応表。連番 0 は画素に対応が無いことを示す。 */
    class ObjectIdTable
    {
    public:
        /** @brief 撮影用 ID の 24bit の上限。AovExport の AOV_OBJECT_ID_MAX と同じ値。 */
        static constexpr uint32_t MAX_ID = 0xFFFFFFu;

        explicit ObjectIdTable(uint32_t maxId = MAX_ID);
        void Reset();
        uint32_t Assign(uint64_t objectId);

        const Container::VariableArray<uint64_t>& GetObjectIds() const { return m_ObjectIds; }
        uint32_t GetCount() const { return static_cast<uint32_t>(m_ObjectIds.size()); }
        uint32_t GetRejectedCount() const { return m_RejectedCount; }

    private:
        uint32_t m_MaxId;
        uint32_t m_RejectedCount = 0;
        Container::UnorderedMap<uint64_t, uint32_t> m_Ids;
        Container::VariableArray<uint64_t> m_ObjectIds;
    };

    /**
     * @brief 可視バッファの解決とメッシュの再描画で ID を RGBA32F の赤に書き、アルファで最初の書き込みを保持する。
     * Masked 材質と毛の切り抜きは再現しない。切り抜いた断片が最終深度とちょうど一致する画素では ID がずれることがある。
     */
    class ObjectIdExportPass final : public IViewPass, public IRenderGraphPass
    {
    public:
        const char* GetName() const override { return "ObjectIdExportPass"; }

        bool Initialize(ViewRenderContext& context) override;
        void Shutdown() override;
        void Setup(ViewRenderContext&) override {}
        void Execute(ViewRenderContext&) override {}

        void Declare(RenderGraphBuilder& builder) override;
        void Execute(RenderGraphResources& resources, ViewRenderContext& context) override;

        void SetRasterPass(const VisibilityRasterPass* pass) { m_RasterPass = pass; }
        void SetVisDepthSnapshotPass(const ObjectIdVisDepthSnapshotPass* pass) { m_VisDepthSnapshotPass = pass; }
        void SetMegaGeometryPass(MegaGeometryPass* pass) { m_MegaGeometryPass = pass; }
        void SetSkinningComputePass(const SkinningComputePass* pass) { m_SkinningComputePass = pass; }
        void SetGBufferProgramRegistry(const GBufferProgramRegistry* registry) { m_GBufferPrograms = registry; }

        const ObjectIdTable& GetTable() const { return m_Table; }
        /** @brief 表を画素への書き出しに使ったフレームの番号。対応表が無ければ UINT64_MAX。 */
        uint64_t GetTableFrameNumber() const { return m_TableFrameNumber; }

    private:
        friend class ObjectIdMegaRedrawPass;

        Container::VariableArray<uint32_t> BuildLookup(const ViewRenderContext& context);

        /** @brief 深度形式に合う解決・再描画用のパイプラインとフレームバッファを準備する。 */
        RHI::FramebufferPtr PrepareRedrawFramebuffer(ViewRenderContext& context,
                                                     const RHI::TexturePtr& color, const RHI::TexturePtr& depth,
                                                     bool bResolve);
        /** @brief 深度と照合する静的メッシュとスキンメッシュの描画を積む。毛は GBuffer と同じ枚数の殻を描く。 */
        bool EnqueueRedraw(ViewRenderContext& context, const RHI::FramebufferPtr& framebuffer,
                           const FrameUploadAllocation& lookup, bool bRedrawMesh, bool bRedrawSkinned);

        const VisibilityRasterPass* m_RasterPass = nullptr;
        const ObjectIdVisDepthSnapshotPass* m_VisDepthSnapshotPass = nullptr;
        MegaGeometryPass* m_MegaGeometryPass = nullptr;
        const SkinningComputePass* m_SkinningComputePass = nullptr;
        const GBufferProgramRegistry* m_GBufferPrograms = nullptr;

        RHI::RenderPassPtr m_RenderPass;
        RHI::PipelinePtr m_ResolvePipeline;
        RHI::ShaderPtr m_ResolveVertexShader;
        RHI::ShaderPtr m_ResolvePixelShader;
        RHI::SamplerPtr m_ResolveSampler;
        RHI::DescriptorSetLayoutPtr m_ResolveDescriptorSetLayout;
        RGTextureHandle m_OutputHandle;
        RGTextureHandle m_VisibilityHandle;
        RGTextureHandle m_VisDepthSnapshotHandle;

        /** @brief ID を保持し、最終深度と照合して解決・再描画するレンダーパス。 */
        RHI::RenderPassPtr m_RedrawRenderPass;
        /** @brief 深度形式とカリングに対応する再描画用パイプライン。 */
        Container::FixedArray<RHI::PipelinePtr, 3> m_RedrawPipelines;
        Container::FixedArray<RHI::PipelinePtr, 3> m_SkinnedRedrawPipelines;
        Container::FixedArray<RHI::PipelinePtr, 3> m_FurRedrawPipelines;
        /** @brief GBuffer と頂点位置の計算を共有する再描画用シェーダー。 */
        RHI::ShaderPtr m_RedrawVertexShader;
        /** @brief インスタンスの連番を出力する再描画用シェーダー。 */
        RHI::ShaderPtr m_RedrawPixelShader;
        /** @brief 材質の定数、インスタンス表、風の定数、連番表を結ぶレイアウト。 */
        RHI::DescriptorSetLayoutPtr m_RedrawDescriptorSetLayout;
        /** @brief GBuffer と殻の頂点処理を共有する頂点シェーダー。 */
        RHI::ShaderPtr m_FurRedrawVertexShader;
        /** @brief GBuffer と頂点処理を共有する標準・ディゾルブのスキンメッシュ用頂点シェーダー。 */
        RHI::ShaderPtr m_SkinnedRedrawVertexShader;
        /** @brief 描画ごとの定数から ID を出力するフラグメントシェーダー。 */
        RHI::ShaderPtr m_SkinnedRedrawPixelShader;
        /** @brief 通常のスキンと毛で共用する、頂点の定数・スキンのパレットと頂点・風・ID のレイアウト。 */
        RHI::DescriptorSetLayoutPtr m_SkinnedRedrawDescriptorSetLayout;
        /** @brief MegaGeometry の再描画で連番表を結ぶ set 1 のレイアウト。 */
        RHI::DescriptorSetLayoutPtr m_MegaRedrawDescriptorSetLayout;
        /** @brief 直後の MegaGeometry 再描画に渡すフレームバッファと、アップロードした表を参照する記述子。 */
        RHI::FramebufferPtr m_MegaRedrawFramebuffer;
        RHI::DescriptorSetPtr m_MegaRedrawLookupSet;
        /** @brief 当該フレームの GBuffer の読み取り専用深度添付。 */
        RGTextureHandle m_DepthHandle;

        ObjectIdTable m_Table;
        uint64_t m_TableFrameNumber = UINT64_MAX;
    };

    /** @brief 通常メッシュの再描画が流れた後で、GBuffer の間接描画を同じ順とカリングで再発行する。 */
    class ObjectIdMegaRedrawPass final : public IViewPass, public IRenderGraphPass
    {
    public:
        explicit ObjectIdMegaRedrawPass(ObjectIdExportPass& exportPass) : m_ExportPass(exportPass) {}

        const char* GetName() const override { return "ObjectIdMegaRedrawPass"; }
        bool Initialize(ViewRenderContext&) override
        {
            m_bInitialized = true;
            return true;
        }
        void Shutdown() override { m_bInitialized = false; }
        void Setup(ViewRenderContext&) override {}
        void Execute(ViewRenderContext&) override {}

        void Declare(RenderGraphBuilder& builder) override;
        void Execute(RenderGraphResources& resources, ViewRenderContext& context) override;

    private:
        ObjectIdExportPass& m_ExportPass;
        bool m_bAttachmentsDeclared = false;
    };
} // namespace NorvesLib::Core::Rendering

#endif // NORVES_ENABLE_STATS
