// 線分を短く分け、各升目を通った距離に応じて日と通り手ごとにまとめる。
#include "Vegetation/TrailDepositQueue.h"

#include "Logging/LogMacros.h"
#include "SimulationChunk.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Core::Vegetation
{
    TrailDepositQueue::TrailDepositQueue(const WorldSimulationClock& clock, TrailField& field) noexcept
        : m_Clock(clock), m_Field(field)
    {
    }

    bool TrailDepositQueue::SetConfig(const TrailDepositQueueConfig& config) noexcept
    {
        if (config.MaxPendingSegments == 0)
        {
            return false;
        }
        m_Config = config;
        CompactIfFull();
        return true;
    }

    bool TrailDepositQueue::IsValidMovement(const TrailMovement& movement) const noexcept
    {
        return (movement.StartX != movement.EndX || movement.StartZ != movement.EndZ) &&
               m_Field.CollectCells({movement.StartX, movement.StartZ}, {movement.EndX, movement.EndZ},
                                    movement.WidthMeters, movement.Weight, nullptr);
    }

    bool TrailDepositQueue::Add(TrailWalkerId walker, const TrailMovement& movement) noexcept
    {
        if (m_Clock.IsBusy() || !IsValidMovement(movement))
        {
            return false;
        }

        const auto day = m_Clock.m_TotalMicroseconds / WorldSimulationClock::MicrosecondsPerDay;
        m_Segments.push_back({{day, walker}, movement});
        CompactIfFull();
        return true;
    }

    void TrailDepositQueue::CompactIfFull() noexcept
    {
        if (m_Segments.size() >= m_Config.MaxPendingSegments)
        {
            // 上限が奇数のときは、古い側を 1 本多くまとめる。
            Accumulate(m_Segments.size() - m_Config.MaxPendingSegments / 2);
        }
    }

    void TrailDepositQueue::Clear() noexcept
    {
        m_Segments.clear();
        m_Groups.clear();
        m_CellCount = 0;
    }

    void TrailDepositQueue::Accumulate(size_t count) noexcept
    {
        const auto& config = m_Field.GetConfig();
        if (!m_Groups.empty() && (m_CellSizeMeters != config.CellSizeMeters || m_ChunkSizeMeters != config.ChunkSizeMeters))
        {
            NORVES_LOG_WARNING("TrailDepositQueue", "升目かチャンクの寸法が変わったため、未反映の升目 %zu 件を破棄します。",
                               m_CellCount);
            m_Groups.clear();
            m_CellCount = 0;
        }
        m_CellSizeMeters = config.CellSizeMeters;
        m_ChunkSizeMeters = config.ChunkSizeMeters;

        Container::VariableArray<TrailField::CellDeposit> cells;
        for (size_t i = 0; i < count; ++i)
        {
            const auto& [key, segment] = m_Segments[i];
            // 寸法が変わると世界の端も動くので、小片の数を求める前に範囲を確かめる。
            if (!IsValidMovement(segment))
            {
                continue;
            }
            const double dx = static_cast<double>(segment.EndX) - segment.StartX;
            const double dz = static_cast<double>(segment.EndZ) - segment.StartZ;
            const double length = std::sqrt(dx * dx + dz * dz);
            const double span = (std::max)(m_CellSizeMeters, segment.WidthMeters);
            const auto pieces = static_cast<size_t>(std::ceil(8 * length / span));
            const double amount = segment.Weight * (length / pieces) / span;
            Group& group = m_Groups[key];

            // 小片ごとに到着順で足し続ける。まとめる回数で浮動小数点の加算順を変えない。
            for (size_t j = 0; j < pieces; ++j)
            {
                const double t = (j + 0.5) / pieces;
                const TrailField::DepositPoint midpoint{segment.StartX + dx * t, segment.StartZ + dz * t};
                cells.clear();
                if (!m_Field.CollectCells(midpoint, midpoint, segment.WidthMeters, amount, &cells))
                {
                    continue;
                }
                for (const auto& cell : cells)
                {
                    auto& offsets = group.Offsets[Simulation::MakeChunkKey(cell.Coord)];
                    const auto [it, inserted] = offsets.try_emplace(cell.Index, group.Cells.size());
                    if (inserted)
                    {
                        group.Cells.push_back({cell.Coord, cell.Index, 0});
                        ++m_CellCount;
                    }
                    group.Cells[it->second].Amount += cell.Amount;
                }
            }
        }
        m_Segments.erase(m_Segments.begin(), m_Segments.begin() + count);
    }

    void TrailDepositQueue::OnWorldSimulationStep(WorldSimulationPhase phase, const WorldSimulationStep& step) noexcept
    {
        if (phase != WorldSimulationPhase::TrailDeposit || (m_Segments.empty() && m_Groups.empty()))
        {
            return;
        }

        Accumulate(m_Segments.size());
        // 段の実行中、時計の通算は直前の刻みの終わりを指す。
        constexpr auto perDay = WorldSimulationClock::MicrosecondsPerDay;
        const auto start = m_Clock.m_TotalMicroseconds / perDay;
        const auto end = static_cast<int64_t>(step.StepIndex) * m_Clock.m_StepMicroseconds / perDay;
        using Day = TrailField::DepositDay;
        for (const auto& [key, group] : m_Groups)
        {
            const auto day = key.Day == start ? Day::Start : key.Day == end ? Day::End : Day::Intermediate;
            m_Field.AddCells(key.Walker, day, group.Cells);
        }
        Clear();
    }
}
