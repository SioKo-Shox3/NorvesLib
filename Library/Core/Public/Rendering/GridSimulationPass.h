#pragma once

#include "Container/PointerTypes.h"
#include "Rendering/GridSimulation.h"
#include "Rendering/IViewPass.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"

namespace NorvesLib::Core::Rendering
{
    /** @brief 登録された領域の格子を更新し、後続のパスに画像を公開する。 */
    class GridSimulationPass final : public IViewPass, public IRenderGraphPass
    {
    public:
        ~GridSimulationPass() override;
        const char* GetName() const override { return "GridSimulationPass"; }
        bool Initialize(ViewRenderContext& context) override;
        void Shutdown() override;
        void Setup(ViewRenderContext& context) override;
        void Execute(ViewRenderContext& context) override;
        void Declare(RenderGraphBuilder& builder) override;
        void Execute(RenderGraphResources& resources, ViewRenderContext& context) override;

        GridSimulation& GetSimulation() { return *m_Simulation; }
        const GridSimulation& GetSimulation() const { return *m_Simulation; }
        Container::TSharedPtr<GridSimulation> GetSharedSimulation() { return m_Simulation; }

    private:
        Container::TSharedPtr<GridSimulation> m_Simulation = Container::MakeShared<GridSimulation>();
    };
} // 名前空間 NorvesLib::Core::Rendering
