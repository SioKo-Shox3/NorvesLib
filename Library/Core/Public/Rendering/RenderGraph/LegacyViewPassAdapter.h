#pragma once

#include "Rendering/RenderGraph/IRenderGraphPass.h"

namespace NorvesLib::Core::Rendering
{
    class IViewPass;
    class PostProcessStack;

    class LegacyViewPassAdapter final : public IRenderGraphPass
    {
    public:
        explicit LegacyViewPassAdapter(IViewPass* pass);
        explicit LegacyViewPassAdapter(PostProcessStack* postProcessStack);

        const char* GetName() const override;
        void Declare(RenderGraphBuilder& builder) override;
        void Execute(RenderGraphResources& resources, ViewRenderContext& context) override;

        /** @brief 直近の Execute で包んだパスか後段スタックの Initialize に失敗したら true を返す。 */
        bool HasInitializeFailed() const { return m_bInitializeFailed; }

    private:
        IViewPass* m_ViewPass = nullptr;
        PostProcessStack* m_PostProcessStack = nullptr;
        bool m_bInitializeFailed = false;
    };

} // namespace NorvesLib::Core::Rendering
