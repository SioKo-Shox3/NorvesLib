// 撮影の AOV 用に、物に 1 から連番を割り当てる表と、画素ごとの連番を R32F の Capture.ObjectId に書くパスを定義する。
#pragma once

#include "Debug/DebugConfig.h"

#if NORVES_ENABLE_STATS

#include "Container/UnorderedMap.h"
#include "Container/VariableArray.h"
#include "Rendering/IViewPass.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"
#include "RHI/IDevice.h"
#include "Text/IdentityPool.h"

namespace NorvesLib::Core::Rendering::RenderGraphResourceNames
{
    inline constexpr Identity CaptureObjectId = Identity::Literal("Capture.ObjectId", sizeof("Capture.ObjectId") - 1);
}

namespace NorvesLib::Core::Rendering
{
    class MegaGeometryPass;
    class SkinningComputePass;
    class VisibilityRasterPass;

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

    /** @brief 可視バッファの記録から撮影用の連番を R32F へ書く。 */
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
        void SetMegaGeometryPass(const MegaGeometryPass* pass) { m_MegaGeometryPass = pass; }
        void SetSkinningComputePass(const SkinningComputePass* pass) { m_SkinningComputePass = pass; }

        const ObjectIdTable& GetTable() const { return m_Table; }
        /** @brief 表を画素への書き出しに使ったフレームの番号。対応表が無ければ UINT64_MAX。 */
        uint64_t GetTableFrameNumber() const { return m_TableFrameNumber; }

    private:
        Container::VariableArray<uint32_t> BuildLookup(const ViewRenderContext& context);

        const VisibilityRasterPass* m_RasterPass = nullptr;
        const MegaGeometryPass* m_MegaGeometryPass = nullptr;
        const SkinningComputePass* m_SkinningComputePass = nullptr;

        RHI::RenderPassPtr m_RenderPass;
        RHI::PipelinePtr m_Pipeline;
        RHI::SamplerPtr m_Sampler;
        RHI::DescriptorSetLayoutPtr m_DescriptorSetLayout;
        RGTextureHandle m_OutputHandle;
        RGTextureHandle m_VisibilityHandle;

        ObjectIdTable m_Table;
        uint64_t m_TableFrameNumber = UINT64_MAX;
    };
} // namespace NorvesLib::Core::Rendering

#endif // NORVES_ENABLE_STATS
