#include "Rendering/GasSimulationPass.h"
#include "Logging/LogMacros.h"
#include "Rendering/ViewRenderContext.h"
#include <algorithm>
#include <cmath>

namespace NorvesLib::Core::Rendering
{
    bool GasSimulationPass::Initialize(ViewRenderContext&)
    {
        m_bInitialized = true;
        return true;
    }

    void GasSimulationPass::Shutdown()
    {
        // 後ろの GridSimulationPass が先に領域を解放し、破棄される。
        // ここでもデストラクタでも、借りていた GridSimulation には触れない。
        m_Active.clear();
        m_bInitialized = false;
    }

    void GasSimulationPass::Setup(ViewRenderContext& context)
    {
        Update(context);
    }

    void GasSimulationPass::Declare(RenderGraphBuilder& builder)
    {
        if (const auto* context = builder.GetContext())
        {
            Update(*context);
        }
    }

    void GasSimulationPass::Update(const ViewRenderContext& context)
    {
        // GridSimulation::Prepare と同じビューでだけ登録を変更する。
        const auto* camera = context.GetActiveCamera();
        if (!camera || !context.CommandList || !std::isfinite(context.TotalTime) ||
            (context.MainCamera && camera->CameraId != context.MainCamera->CameraId))
        {
            return;
        }

        const auto* scene = context.SnapshotGasScene;
        if (!m_bEnabled || !scene || scene->Domains.empty())
        {
            for (const auto& entry : m_Active)
            {
                m_Simulation.UnregisterDomain(entry.second.GridName);
            }
            m_Active.clear();
            return;
        }

        const double position[] = {camera->PositionX, camera->PositionY, camera->PositionZ};
        m_Candidates.clear();
        m_Candidates.reserve(scene->Domains.size());
        for (const auto& desc : scene->Domains)
        {
            const auto it = m_Active.find(desc.Name);
            const bool bActive = it != m_Active.end() && m_Simulation.HasDomain(it->second.GridName);
            m_Candidates.push_back({CalculateGasDomainDistance(desc, position), bActive});
        }
        const uint32_t limit = std::min(scene->Limits.MaxActiveDomains, m_Quality.MaxActiveDomains);
        SelectGasDomains({m_Candidates.data(), m_Candidates.size()}, scene->Limits, limit, m_Selected);
#if NORVES_ENABLE_LOGGING
        if (!m_bLimitWarned && m_Selected.size() < scene->Domains.size())
        {
            NORVES_LOG_WARNING("GasSimulation", "距離または領域数の上限により気体の領域 %zu 件を停止しました。",
                scene->Domains.size() - m_Selected.size());
            m_bLimitWarned = true;
        }
#endif

        // 選外の領域を先に外す。同じ更新で空いた枠を使い、登録が消えた領域も新規として扱う。
        for (auto it = m_Active.begin(); it != m_Active.end();)
        {
            const bool bKeep = std::any_of(m_Selected.begin(), m_Selected.end(), [&](uint32_t index)
            {
                return m_Candidates[index].bActive && scene->Domains[index].Name == it->first;
            });
            if (bKeep)
            {
                ++it;
            }
            else
            {
                m_Simulation.UnregisterDomain(it->second.GridName);
                it = m_Active.erase(it);
            }
        }
        for (uint32_t index : m_Selected)
        {
            UpdateDomain(scene->Domains[index]);
        }
    }

    void GasSimulationPass::UpdateDomain(const GasDomainDesc& desc)
    {
        auto it = m_Active.find(desc.Name);
        const bool bNew = it == m_Active.end();
        // 満杯の間は登録を試みず、ほかの利用者が枠を空けたら再開する。
        if (bNew && m_Simulation.GetDomainCount() >= GridSimulationMaxDomains)
        {
#if NORVES_ENABLE_LOGGING
            if (!m_bCapacityWarned)
            {
                NORVES_LOG_WARNING("GasSimulation", "格子の登録枠が埋まっているため、気体の領域「%s」を停止しました。",
                    desc.Name.ToString().c_str());
                m_bCapacityWarned = true;
            }
#endif
            return;
        }

        const float scaled = desc.Settings.PressureIterations * m_Quality.PressureIterationScale;
        const auto iterations = static_cast<uint32_t>(std::clamp(std::round(scaled), 1.0f,
            static_cast<float>(GridSimulationMaxStageIterations)));
        const bool bReset = !bNew && desc.ResetSerial != it->second.ResetSerial;
        if (bNew || desc.Width != it->second.Width || desc.Height != it->second.Height ||
            desc.CellSizeMeters != it->second.CellSizeMeters)
        {
            const auto grid = BuildGasGridDomain(desc, iterations);
            if (bNew && m_Simulation.HasDomain(grid.Name))
            {
                // ほかの利用者が同名で登録した領域を上書きしない。
                return;
            }
            if (!m_Simulation.RegisterDomain(grid))
            {
                if (!bNew)
                {
                    m_Simulation.UnregisterDomain(grid.Name);
                    m_Active.erase(it);
                }
                return;
            }
            m_Active[desc.Name] = {grid.Name, desc.Width, desc.Height, desc.CellSizeMeters, iterations, desc.ResetSerial};
        }
        else
        {
            auto& active = it->second;
            if (iterations != active.PressureIterations)
            {
                if (!m_Simulation.SetStageIterations(active.GridName, GasPressureStageName, iterations))
                {
                    return;
                }
                active.PressureIterations = iterations;
            }
            active.ResetSerial = desc.ResetSerial;
        }
        m_Simulation.SetDomainInput(BuildGasFrameInput(desc, bReset));
    }

    bool GasSimulationPass::GetDomainState(Identity name, GasDomainState& outState) const
    {
        outState = {};
        const auto it = m_Active.find(name);
        if (it == m_Active.end())
        {
            return false;
        }
        const Identity grid = it->second.GridName;
        return m_Simulation.GetGridState(grid, GasVelocityGridName, outState.Velocity) &&
            m_Simulation.GetGridState(grid, GasDensityTemperatureGridName, outState.DensityTemperature);
    }
} // 名前空間 NorvesLib::Core::Rendering
