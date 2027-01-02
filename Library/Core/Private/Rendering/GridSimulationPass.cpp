#include "Rendering/GridSimulationPass.h"

namespace NorvesLib::Core::Rendering
{
    GridSimulationPass::~GridSimulationPass()
    {
        Shutdown();
    }

    bool GridSimulationPass::Initialize(ViewRenderContext& context)
    {
        if (!m_bInitialized)
        {
            m_Simulation->Initialize(context);
            m_bInitialized = true;
        }
        return true;
    }

    void GridSimulationPass::Shutdown()
    {
        m_Simulation->Shutdown();
        m_bInitialized = false;
    }

    void GridSimulationPass::Setup(ViewRenderContext& context)
    {
        m_Simulation->Prepare(m_bEnabled ? &context : nullptr, nullptr);
    }

    void GridSimulationPass::Declare(RenderGraphBuilder& builder)
    {
        if (!m_Simulation->HasDomains())
        {
            return;
        }
        m_Simulation->Prepare(m_bEnabled ? builder.GetContext() : nullptr, &builder);
    }

    void GridSimulationPass::Execute(RenderGraphResources&, ViewRenderContext& context)
    {
        m_Simulation->Execute(context);
    }

    void GridSimulationPass::Execute(ViewRenderContext& context)
    {
        // 開始時の画像の状態は記録の直前に取得するので、グラフがない場合も同じ手順で遷移できる。
        m_Simulation->Execute(context);
    }
} // 名前空間 NorvesLib::Core::Rendering
