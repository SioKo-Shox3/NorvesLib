// 線分を短く分け、各升目を通った距離に応じて日と通り手ごとにまとめる。
#include "Vegetation/TrailDepositQueue.h"

#include "Component/TrailDepositComponent.h"
#include "Logging/LogMacros.h"
#include "SimulationSave.h"
#include "TrailFieldSave.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace NorvesLib::Core::Vegetation
{
    TrailDepositQueue::TrailDepositQueue(const WorldSimulationClock& clock, TrailField& field) noexcept
        : m_Clock(clock), m_Field(field)
    {
    }

    bool TrailDepositQueue::SetConfig(const TrailDepositQueueConfig& config) noexcept
    {
        if (m_Clock.IsBusy() || config.MaxPendingSegments == 0)
        {
            return false;
        }
        m_Config = config;
        CompactIfFull();
        return true;
    }

    bool TrailDepositQueue::IsValidMovement(const TrailField& field, const TrailMovement& movement) noexcept
    {
        return (movement.StartX != movement.EndX || movement.StartZ != movement.EndZ) &&
               field.CollectCells({movement.StartX, movement.StartZ}, {movement.EndX, movement.EndZ},
                                  movement.WidthMeters, movement.Weight, nullptr);
    }

    int64_t TrailDepositQueue::CurrentDay() const noexcept
    {
        return m_Clock.m_TotalMicroseconds / WorldSimulationClock::MicrosecondsPerDay;
    }

    bool TrailDepositQueue::Add(TrailWalkerId walker, const TrailMovement& movement) noexcept
    {
        return AddPending({{CurrentDay(), walker}, movement});
    }

    bool TrailDepositQueue::AddPending(const PendingSegment& segment) noexcept
    {
        if (m_Clock.IsBusy() || !IsValidMovement(m_Field, segment.Movement))
        {
            return false;
        }

        m_Segments.push_back(segment);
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

    namespace
    {
        constexpr uint32_t DepositSaveVersion = 1;
    }

    bool TrailDepositQueue::Serialize(Simulation::Bytes& bytes) const noexcept
    {
        using Simulation::Write;
        const auto& config = m_Field.GetConfig();
        bytes = {'N', 'V', 'T', 'Q'};
        Write(bytes, DepositSaveVersion);
        Write(bytes, config.ChunkSizeMeters);
        Write(bytes, m_Field.m_CellsPerSide);
        // 保存で端数を使い切ると次の歩で線分の切れ目が変わるため、端数だけを別に写す。
        Container::VariableArray<PendingSegment> remainders;
        if (m_Gatherer)
        {
            m_Gatherer->AppendRemainders(remainders, false);
        }
        Write(bytes, static_cast<uint64_t>(m_Segments.size() + remainders.size()));
        const auto writeSegment = [&bytes](const PendingSegment& segment)
        {
            const auto& [key, movement] = segment;
            Write(bytes, key.Walker);
            Write(bytes, key.Day);
            Write(bytes, movement.StartX);
            Write(bytes, movement.StartZ);
            Write(bytes, movement.EndX);
            Write(bytes, movement.EndZ);
            Write(bytes, movement.WidthMeters);
            Write(bytes, movement.Weight);
        };
        for (const auto& segment : m_Segments)
        {
            // 受付後に世界の端が動いた場合も、復元できない線分は書かない。
            if (!IsValidMovement(m_Field, segment.Movement))
            {
                return false;
            }
            writeSegment(segment);
        }
        for (const auto& remainder : remainders)
        {
            writeSegment(remainder);
        }

        // 寸法が変わった升目は、次に線分をまとめるときと同じく除く。
        if (m_CellSizeMeters != config.CellSizeMeters || m_ChunkSizeMeters != config.ChunkSizeMeters)
        {
            Write(bytes, uint64_t{0});
            return true;
        }
        Write(bytes, static_cast<uint64_t>(m_Groups.size()));
        for (const auto& [key, group] : m_Groups)
        {
            Write(bytes, key.Day);
            Write(bytes, key.Walker);
            Write(bytes, static_cast<uint64_t>(group.Cells.size()));
            for (const auto& cell : group.Cells)
            {
                Write(bytes, cell.Coord.X);
                Write(bytes, cell.Coord.Z);
                Write(bytes, cell.Index);
                Write(bytes, cell.Amount);
            }
        }
        return true;
    }

    VegetationRestoreResult TrailDepositQueue::ReadSave(Container::Span<const uint8_t> bytes,
                                                        const WorldSimulationClockState& clock,
                                                        const TrailField::SavedState& trails, SavedState& out) noexcept
    {
        using Result = VegetationRestoreResult;
        if (bytes.size() < 8 || bytes[0] != 'N' || bytes[1] != 'V' || bytes[2] != 'T' || bytes[3] != 'Q')
        {
            return Result::InvalidData;
        }
        Simulation::SaveReader reader{bytes, 4};
        uint32_t version;
        if (!reader.Read(version) || version != DepositSaveVersion)
        {
            return Result::UnsupportedVersion;
        }

        // 復元先と寸法が違っても、保存時の世界の端を使って線分を検査する。
        TrailFieldConfig config;
        uint32_t side;
        if (!reader.Read(config.ChunkSizeMeters) || !Simulation::SameBits(config.ChunkSizeMeters, trails.ChunkSizeMeters) ||
            !reader.Read(side) || side != trails.CellsPerSide)
        {
            return Result::InvalidData;
        }
        config.CellSizeMeters = config.ChunkSizeMeters / side;
        TrailField field;
        WorldSimulationClock savedClock;
        if (!field.SetConfig(config) || field.m_CellsPerSide != side || !savedClock.RestoreState(clock))
        {
            return Result::InvalidData;
        }

        // 一時的な時計で通算が収まることを確かめてから、直前の刻みの終わりまでさかのぼる。
        constexpr auto perDay = WorldSimulationClock::MicrosecondsPerDay;
        const auto firstDay = (savedClock.m_TotalMicroseconds - clock.RemainderMicroseconds) / perDay;
        const auto lastDay = savedClock.m_TotalMicroseconds / perDay;
        constexpr size_t keyBytes = sizeof(int64_t) + sizeof(TrailWalkerId);
        constexpr size_t segmentBytes = keyBytes + 6 * sizeof(float);
        constexpr size_t cellBytes = 2 * sizeof(int32_t) + sizeof(uint32_t) + sizeof(double);
        constexpr size_t groupBytes = keyBytes + sizeof(uint64_t) + cellBytes;
        uint64_t count;
        if (!reader.Read(count) || count > reader.Remaining() / segmentBytes)
        {
            return Result::InvalidData;
        }
        for (uint64_t i = 0; i < count; ++i)
        {
            GroupKey key;
            TrailMovement movement;
            if (!reader.Read(key.Walker) || !reader.Read(key.Day) || key.Day < firstDay || key.Day > lastDay ||
                !reader.Read(movement.StartX) || !reader.Read(movement.StartZ) ||
                !reader.Read(movement.EndX) || !reader.Read(movement.EndZ) ||
                !reader.Read(movement.WidthMeters) || !reader.Read(movement.Weight) || !IsValidMovement(field, movement))
            {
                return Result::InvalidData;
            }
            out.Segments.push_back({key, movement});
        }

        if (!reader.Read(count) || count > reader.Remaining() / groupBytes)
        {
            return Result::InvalidData;
        }
        for (uint64_t i = 0; i < count; ++i)
        {
            GroupKey key;
            uint64_t cells;
            if (!reader.Read(key.Day) || key.Day < firstDay || key.Day > lastDay || !reader.Read(key.Walker) ||
                (!out.Groups.empty() && !(out.Groups.rbegin()->first < key)) ||
                !reader.Read(cells) || cells == 0 || cells > reader.Remaining() / cellBytes)
            {
                return Result::InvalidData;
            }
            // 合計の上限に達する升目が変わらないよう、保存順を保って位置の索引だけを作り直す。
            auto& group = out.Groups[key];
            for (uint64_t j = 0; j < cells; ++j)
            {
                TrailField::CellDeposit cell;
                if (!reader.Read(cell.Coord.X) || !reader.Read(cell.Coord.Z) ||
                    !reader.Read(cell.Index) || cell.Index >= side * side ||
                    !reader.Read(cell.Amount) || !std::isfinite(cell.Amount) || cell.Amount <= 0)
                {
                    return Result::InvalidData;
                }
                auto& offsets = group.Offsets[Simulation::MakeChunkKey(cell.Coord)];
                if (!offsets.try_emplace(cell.Index, group.Cells.size()).second)
                {
                    return Result::InvalidData;
                }
                group.Cells.push_back(cell);
                ++out.CellCount;
            }
        }
        return reader.Remaining() == 0 ? Result::Restored : Result::InvalidData;
    }

    void TrailDepositQueue::ApplySave(SavedState&& saved, VegetationRestoreResult trailResult) noexcept
    {
        if (trailResult != VegetationRestoreResult::Restored)
        {
            if (!saved.Segments.empty() || saved.CellCount != 0)
            {
                NORVES_LOG_WARNING("TrailDepositQueue", "踏み跡の差とともに未反映の線分 %zu 本と升目 %zu 件を破棄します。",
                                   saved.Segments.size(), saved.CellCount);
            }
            Clear();
            return;
        }

        m_Segments = std::move(saved.Segments);
        m_Groups = std::move(saved.Groups);
        m_CellCount = saved.CellCount;
        m_CellSizeMeters = m_Field.GetConfig().CellSizeMeters;
        m_ChunkSizeMeters = m_Field.GetConfig().ChunkSizeMeters;
        CompactIfFull();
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
            if (!IsValidMovement(m_Field, segment))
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
        if (phase != WorldSimulationPhase::TrailDeposit)
        {
            return;
        }
        if (m_Gatherer)
        {
            m_Gatherer->AppendRemainders(m_Segments, true);
        }
        if (m_Segments.empty() && m_Groups.empty())
        {
            return;
        }

        Accumulate(m_Segments.size());
        // 段の実行中、時計の通算は直前の刻みの終わりを指す。
        constexpr auto perDay = WorldSimulationClock::MicrosecondsPerDay;
        const auto start = CurrentDay();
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
