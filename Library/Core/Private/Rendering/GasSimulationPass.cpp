#include "Rendering/GasSimulationPass.h"
#include "Logging/LogMacros.h"
#include "Rendering/ViewRenderContext.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <type_traits>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        template<typename TDomain>
        constexpr bool IsVolume = std::is_same_v<TDomain, GasVolumeDesc>;

        template<typename TDomain>
        uint32_t DepthOf(const TDomain& desc)
        {
            if constexpr (IsVolume<TDomain>)
            {
                return desc.Depth;
            }
            return 1u;
        }
    }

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
        m_StoppedByMemory.clear();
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
            m_StoppedByMemory.clear();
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
        if (!m_bEnabled || !scene || (scene->Domains.empty() && scene->Volumes.empty()))
        {
            for (const auto& entry : m_Active)
            {
                simulation->UnregisterDomain(entry.second.GridName);
            }
            m_Active.clear();
            m_StoppedByMemory.clear();
            return;
        }

        const uint32_t otherCount = simulation->GetDomainCount() - static_cast<uint32_t>(m_Active.size());
        const auto* camera = context.GetActiveCamera();
        const double position[] = {camera->PositionX, camera->PositionY, camera->PositionZ};
        m_Candidates.clear();
        m_Candidates.reserve(scene->Domains.size() + scene->Volumes.size());
        // 2 次元の列の後ろに 3 次元の列をつなぎ、選外の領域も元の添字で参照できるようにする。
        const auto addCandidate = [&]<typename TDomain>(const TDomain& desc)
        {
            auto& candidate = m_Candidates.emplace_back();
            candidate.bVolume = IsVolume<TDomain>;
            candidate.bEnabled = desc.Settings.bEnabled;
            candidate.DistanceMeters = CalculateGasDomainDistance(desc, position);
            if (!std::isfinite(candidate.DistanceMeters) || candidate.DistanceMeters > scene->Limits.MaxDistanceMeters)
            {
                return;
            }

            const DomainKey key{desc.Name, candidate.bVolume};
            candidate.bActive = m_Active.contains(key);
            candidate.bStoppedByMemory =
                std::find(m_StoppedByMemory.begin(), m_StoppedByMemory.end(), key) != m_StoppedByMemory.end();
            if (!candidate.bEnabled && !candidate.bActive)
            {
                return;
            }
            candidate.MemoryBytes = GetMemoryBytes(desc);
            if (!candidate.bActive && otherCount != 0 &&
                simulation->HasDomain(candidate.bVolume ? GetGasVolumeGridDomainName(desc.Name) : GetGasGridDomainName(desc.Name)))
            {
                candidate.DistanceMeters = std::numeric_limits<double>::infinity();
            }
        };
        for (const auto& desc : scene->Domains)
        {
            addCandidate(desc);
        }
        for (const auto& desc : scene->Volumes)
        {
            addCandidate(desc);
        }

        // ほかの格子との合計は格子の側が割り当てる。入らない間も登録は残り、容量が戻れば格子が画像を作り直す。
        const GasDomainBudget budget{
            std::min(scene->Limits.MaxActiveDomains, m_Quality.MaxActiveDomains),
            std::min(scene->Limits.MaxActiveVolumes, m_Quality.MaxActiveVolumes),
            GridSimulationMaxDomains - otherCount,
            scene->Limits.MaxMemoryBytes,
            simulation->GetMemorySettings().LimitBytes};
        SelectGasDomains({m_Candidates.data(), m_Candidates.size()}, scene->Limits, budget, m_Selected, m_Retained,
            m_NewlyStoppedByMemory);
#if NORVES_ENABLE_LOGGING
        if (!m_bLimitWarned && m_Selected.size() < m_Candidates.size())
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

        // 停止中の領域にも毎回入力を渡す。ここからは稼働中の領域とまとめて扱う。
        m_Selected.insert(m_Selected.end(), m_Retained.begin(), m_Retained.end());
        const auto visit = [&](uint32_t index, const auto& action)
        {
            if (m_Candidates[index].bVolume)
            {
                return action(scene->Volumes[index - scene->Domains.size()]);
            }
            return action(scene->Domains[index]);
        };

        // 選外の登録を先に外し、同じ更新で空いた枠を使う。
        for (auto it = m_Active.begin(); it != m_Active.end();)
        {
            const auto matches = [&](uint32_t index)
            {
                return m_Candidates[index].bVolume == it->first.bVolume &&
                    visit(index, [&](const auto& desc) { return desc.Name == it->first.Name; });
            };
            if (std::any_of(m_Selected.begin(), m_Selected.end(), matches))
            {
                ++it;
            }
            else
            {
                simulation->UnregisterDomain(it->second.GridName);
                it = m_Active.erase(it);
            }
        }
#if NORVES_ENABLE_LOGGING
        uint64_t totalBytes = 0;
        for (uint32_t index : m_Selected)
        {
            totalBytes += m_Candidates[index].MemoryBytes;
        }
#endif
        for (uint32_t index : m_Selected)
        {
            visit(index, [&]<typename TDomain>(const TDomain& desc)
            {
                [[maybe_unused]] const bool bRegistered = UpdateDomain(*simulation, context, desc);
#if NORVES_ENABLE_LOGGING
                if (bRegistered)
                {
                    constexpr double mib = 1024.0 * 1024.0;
                    NORVES_LOG_INFO("GasSimulation", "気体の領域「%s」を登録しました。%u 次元、升目 %u×%u×%u、画像 %.9g MiB、気体の画像の合計 %.9g MiB（上限 %.9g MiB）。",
                        desc.Name.ToString().c_str(), IsVolume<TDomain> ? 3u : 2u, desc.Width, desc.Height, DepthOf(desc),
                        m_Candidates[index].MemoryBytes / mib, totalBytes / mib, budget.AvailableMemoryBytes / mib);
                }
#endif
            });
        }

        // 登録できた領域は忘れる。場面から消えた領域と距離の上限を超えた領域は、印が無いので引き継がれない。
        for (uint32_t index : m_NewlyStoppedByMemory)
        {
            m_Candidates[index].bStoppedByMemory = true;
        }
        m_StoppedByMemory.clear();
        for (uint32_t index = 0; index < m_Candidates.size(); ++index)
        {
            if (m_Candidates[index].bStoppedByMemory)
            {
                const DomainKey key{visit(index, [](const auto& desc) { return desc.Name; }), m_Candidates[index].bVolume};
                if (!m_Active.contains(key))
                {
                    m_StoppedByMemory.push_back(key);
                }
            }
        }
    }

    template<typename TDomain>
    uint64_t GasSimulationPass::GetMemoryBytes(const TDomain& desc)
    {
        // 整えた幅・高さ・奥行きはそれぞれ 16 ビットに収まる。奥行きが同じでも次元を区別する。
        const uint64_t resolution = (static_cast<uint64_t>(IsVolume<TDomain>) << 48u) |
            (static_cast<uint64_t>(desc.Width) << 32u) | (static_cast<uint64_t>(desc.Height) << 16u) | DepthOf(desc);
        const auto it = m_MemoryBytesByResolution.find(resolution);
        if (it != m_MemoryBytesByResolution.end())
        {
            return it->second;
        }
        const uint64_t bytes = GetGridSimulationMemoryBytes(BuildGasGridDomain(desc, desc.Settings.PressureIterations));
        m_MemoryBytesByResolution.emplace(resolution, bytes);
        return bytes;
    }

    template<typename TDomain>
    bool GasSimulationPass::UpdateDomain(GridSimulation& simulation, const ViewRenderContext& context, const TDomain& desc)
    {
        const DomainKey key{desc.Name, IsVolume<TDomain>};
        auto it = m_Active.find(key);
        const bool bNew = it == m_Active.end();
        const float scaled = desc.Settings.PressureIterations * m_Quality.PressureIterationScale;
        const auto iterations = static_cast<uint32_t>(std::clamp(std::round(scaled), 1.0f,
            static_cast<float>(GridSimulationMaxStageIterations)));
        const bool bReset = !bNew && desc.ResetSerial != it->second.ResetSerial;
        const bool bRegister = bNew || desc.Width != it->second.Width || desc.Height != it->second.Height ||
            DepthOf(desc) != it->second.Depth || desc.CellSizeMeters != it->second.CellSizeMeters;
        if (bRegister)
        {
            const auto grid = BuildGasGridDomain(desc, iterations);
            if (!simulation.RegisterDomain(grid))
            {
                if (!bNew)
                {
                    simulation.UnregisterDomain(grid.Name);
                    m_Active.erase(it);
                }
                return false;
            }
            m_Active[key] = {grid.Name, simulation.GetDomainRegistrationId(grid.Name),
                desc.Width, desc.Height, desc.CellSizeMeters, iterations, desc.ResetSerial, DepthOf(desc)};
        }
        else
        {
            auto& active = it->second;
            if (iterations != active.PressureIterations)
            {
                if (!simulation.SetStageIterations(active.GridName, GasPressureStageName, iterations))
                {
                    return false;
                }
                active.PressureIterations = iterations;
            }
            active.ResetSerial = desc.ResetSerial;
        }
        simulation.SetDomainInput(context, BuildGasFrameInput(desc, bReset));
        return bRegister;
    }

    bool GasSimulationPass::GetDomainState(Identity name, GasDomainState& outState) const
    {
        return GetState({name, false}, outState);
    }

    bool GasSimulationPass::GetVolumeState(Identity name, GasDomainState& outState) const
    {
        return GetState({name, true}, outState);
    }

    bool GasSimulationPass::GetState(DomainKey key, GasDomainState& outState) const
    {
        outState = {};
        const auto simulation = m_Simulation.lock();
        const auto it = m_Active.find(key);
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
            state.PreviousOriginY = previous.CurrentOriginY;
            state.bPreviousValid = previous.bValid;
            return true;
        };
        return read(GasVelocityGridName, GasPreviousVelocityGridName, outState.Velocity) &&
            read(GasDensityTemperatureGridName, GasPreviousDensityTemperatureGridName, outState.DensityTemperature);
    }
} // 名前空間 NorvesLib::Core::Rendering
