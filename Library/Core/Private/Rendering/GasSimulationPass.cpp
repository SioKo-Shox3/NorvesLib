#include "Rendering/GasSimulationPass.h"
#include "Logging/LogMacros.h"
#include "Rendering/ViewRenderContext.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace NorvesLib::Core::Rendering
{
    bool GasSimulationPass::Initialize(ViewRenderContext&)
    {
        m_bInitialized = true;
        return true;
    }

    void GasSimulationPass::Shutdown()
    {
        // 気体のパスだけが外れたときは、残る格子から自分の登録を外す。
        if (const auto simulation = m_Simulation.lock())
        {
            for (const auto& entry : m_Active)
            {
                if (entry.second.IsRegistered(*simulation))
                {
                    simulation->UnregisterDomain(entry.second.GridName);
                }
            }
        }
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
        if (!GridSimulation::CanUpdate(context))
        {
            return;
        }
        const auto simulation = m_Simulation.lock();
        if (!simulation)
        {
            m_Active.clear();
            return;
        }
        // パスが呼ばれなかった間に格子側で外れた登録は、枠数にも距離の割引にも含めない。
        for (auto it = m_Active.begin(); it != m_Active.end();)
        {
            // 登録が外れた後に別の利用者が同じ名前を使っている場合もある。
            if (it->second.IsRegistered(*simulation))
            {
                ++it;
            }
            else
            {
                it = m_Active.erase(it);
            }
        }

        const auto* scene = context.SnapshotGasScene;
        if (!m_bEnabled || !scene || scene->Domains.empty())
        {
            for (const auto& entry : m_Active)
            {
                simulation->UnregisterDomain(entry.second.GridName);
            }
            m_Active.clear();
            return;
        }

        const uint32_t otherCount = simulation->GetDomainCount() - static_cast<uint32_t>(m_Active.size());
        const uint32_t availableSlots = GridSimulationMaxDomains - otherCount;
        const auto* camera = context.GetActiveCamera();
        const uint64_t limitBytes = simulation->GetMemorySettings().LimitBytes;
        const double position[] = {camera->PositionX, camera->PositionY, camera->PositionZ};
        m_Candidates.clear();
        m_Candidates.reserve(scene->Domains.size());
        for (const auto& desc : scene->Domains)
        {
            // 選べない領域も場面と同じ添字に残し、距離の上限内でだけ名前とメモリを調べる。
            auto& candidate = m_Candidates.emplace_back();
            candidate.bEnabled = desc.Settings.bEnabled;
            candidate.DistanceMeters = CalculateGasDomainDistance(desc, position);
            if (candidate.DistanceMeters <= scene->Limits.MaxDistanceMeters)
            {
                candidate.bActive = m_Active.contains(desc.Name);
                const bool bConflict = otherCount != 0 && !candidate.bActive && candidate.bEnabled &&
                    simulation->HasDomain(GetGasGridDomainName(desc.Name));
                if (bConflict || ((candidate.bEnabled || candidate.bActive) && GetMemoryBytes(desc) > limitBytes))
                {
                    candidate.DistanceMeters = std::numeric_limits<double>::infinity();
                }
            }
        }
        const uint32_t limit = std::min(scene->Limits.MaxActiveDomains, m_Quality.MaxActiveDomains);
        SelectGasDomains({m_Candidates.data(), m_Candidates.size()}, scene->Limits, limit, availableSlots,
            m_Selected, m_Retained);
#if NORVES_ENABLE_LOGGING
        if (!m_bLimitWarned && m_Selected.size() < scene->Domains.size())
        {
            const size_t enabled = std::count_if(m_Candidates.begin(), m_Candidates.end(),
                [](const GasDomainCandidate& candidate) { return candidate.bEnabled; });
            if (enabled > m_Selected.size())
            {
                NORVES_LOG_WARNING("GasSimulation", "距離・稼働数・画像メモリの上限または登録枠・名前の制約により、気体の領域 %zu 件を停止しました。",
                    enabled - m_Selected.size());
                m_bLimitWarned = true;
            }
        }
#endif

        // 選外の登録を先に外し、同じ更新で空いた枠を使う。
        for (auto it = m_Active.begin(); it != m_Active.end();)
        {
            const auto matches = [&](uint32_t index) { return scene->Domains[index].Name == it->first; };
            if (std::any_of(m_Selected.begin(), m_Selected.end(), matches) ||
                std::any_of(m_Retained.begin(), m_Retained.end(), matches))
            {
                ++it;
            }
            else
            {
                simulation->UnregisterDomain(it->second.GridName);
                it = m_Active.erase(it);
            }
        }
        for (uint32_t index : m_Selected)
        {
            UpdateDomain(*simulation, context, scene->Domains[index]);
        }
        for (uint32_t index : m_Retained)
        {
            UpdateDomain(*simulation, context, scene->Domains[index]);
        }
    }

    uint64_t GasSimulationPass::GetMemoryBytes(const GasDomainDesc& desc)
    {
        // 気体の格子の構成は共通で、画像の大きさは幅と高さだけで決まる。
        const uint64_t resolution = (static_cast<uint64_t>(desc.Width) << 32u) | desc.Height;
        const auto it = m_MemoryBytesByResolution.find(resolution);
        if (it != m_MemoryBytesByResolution.end())
        {
            return it->second;
        }
        const uint64_t bytes = GetGridSimulationMemoryBytes(BuildGasGridDomain(desc, desc.Settings.PressureIterations));
        m_MemoryBytesByResolution.emplace(resolution, bytes);
        return bytes;
    }

    void GasSimulationPass::UpdateDomain(GridSimulation& simulation, const ViewRenderContext& context,
        const GasDomainDesc& desc)
    {
        auto it = m_Active.find(desc.Name);
        const bool bNew = it == m_Active.end();
        const float scaled = desc.Settings.PressureIterations * m_Quality.PressureIterationScale;
        const auto iterations = static_cast<uint32_t>(std::clamp(std::round(scaled), 1.0f,
            static_cast<float>(GridSimulationMaxStageIterations)));
        const bool bReset = !bNew && desc.ResetSerial != it->second.ResetSerial;
        if (bNew || desc.Width != it->second.Width || desc.Height != it->second.Height ||
            desc.CellSizeMeters != it->second.CellSizeMeters)
        {
            const auto grid = BuildGasGridDomain(desc, iterations);
            if (!simulation.RegisterDomain(grid))
            {
                if (!bNew)
                {
                    simulation.UnregisterDomain(grid.Name);
                    m_Active.erase(it);
                }
                return;
            }
            m_Active[desc.Name] = {grid.Name, simulation.GetDomainRegistrationId(grid.Name),
                desc.Width, desc.Height, desc.CellSizeMeters, iterations, desc.ResetSerial};
        }
        else
        {
            auto& active = it->second;
            if (iterations != active.PressureIterations)
            {
                if (!simulation.SetStageIterations(active.GridName, GasPressureStageName, iterations))
                {
                    return;
                }
                active.PressureIterations = iterations;
            }
            active.ResetSerial = desc.ResetSerial;
        }
        simulation.SetDomainInput(context, BuildGasFrameInput(desc, bReset));
    }

    bool GasSimulationPass::GetDomainState(Identity name, GasDomainState& outState) const
    {
        outState = {};
        const auto simulation = m_Simulation.lock();
        const auto it = m_Active.find(name);
        if (!m_bEnabled || !simulation || it == m_Active.end() || !it->second.IsRegistered(*simulation))
        {
            return false;
        }
        const Identity domain = it->second.GridName;
        const auto read = [&](Identity currentName, Identity previousName, GridSimulationGridState& state)
        {
            GridSimulationGridState previous;
            if (!simulation->GetGridState(domain, currentName, state) ||
                !simulation->GetGridState(domain, previousName, previous))
            {
                return false;
            }
            state.Previous = previous.Current;
            state.PreviousName = previous.CurrentName;
            std::copy_n(previous.CurrentOriginXZ, 2, state.PreviousOriginXZ);
            state.bPreviousValid = previous.bValid;
            return true;
        };
        return read(GasVelocityGridName, GasPreviousVelocityGridName, outState.Velocity) &&
            read(GasDensityTemperatureGridName, GasPreviousDensityTemperatureGridName, outState.DensityTemperature);
    }
} // 名前空間 NorvesLib::Core::Rendering
