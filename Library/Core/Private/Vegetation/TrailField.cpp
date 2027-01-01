#include "Vegetation/TrailField.h"

#include "SimulationChunk.h"
#include "SimulationSave.h"
#include "TrailFieldSave.h"
#include "Logging/LogMacros.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace NorvesLib::Core::Vegetation
{
    using Simulation::Bytes;
    using Simulation::SaveReader;
    using Simulation::Write;
    using Simulation::Compact;
    using Simulation::CoordLess;
    using Simulation::MakeChunkKey;
    using Simulation::SameBits;

    namespace
    {
        bool CrossesDay(uint64_t index, double days) noexcept
        {
            if (days >= 1.0)
            {
                return true;
            }
            constexpr uint64_t perDay = 86'400'000'000;
            const auto duration = static_cast<uint64_t>(std::llround(days * perDay));
            // 刻み終わりの日内の時刻が刻み幅より小さければ、直前の境目と日は異なる。
            if (index == 0 || duration <= UINT64_MAX / index)
            {
                return index * duration % perDay < duration;
            }

            // Reset で時計の通算を超える番号を受け取っても、積の余りだけなら求められる。
            uint64_t time = 0;
            for (uint64_t add = duration; index; index >>= 1)
            {
                if (index & 1)
                {
                    time = (time + add) % perDay;
                }
                add = (2 * add) % perDay;
            }
            return time < duration;
        }

        TrailBaseSample SampleGrid(const TrailBaseGrid& grid, VegetationChunkCoord coord, uint32_t index,
                                   uint32_t side, double cell) noexcept
        {
            const double x = (static_cast<double>(coord.X) * side + index % side + 0.5) * cell;
            const double z = (static_cast<double>(coord.Z) * side + index / side + 0.5) * cell;
            return grid.Sample(x, z);
        }

        // 長い方の軸を u として始点から終点に向かって増えるようにそろえる。
        struct Stroke
        {
            double U0, V0, U1, V1, Radius;

            bool Covers(double u, double v, double size) const noexcept
            {
                const double du = U1 - U0;
                const double dv = V1 - V0;
                const auto cross = [&](double x, double y)
                {
                    return du * (y - V0) - dv * (x - U0);
                };

                // 線分と半開の升目が重なるには、両軸の範囲が重なり、直線の両側に角が必要。
                // 右下がりの線が下限同士の角だけに触れた場合は、その角も升目に含む。
                if (U0 < u + size && U1 >= u && (std::min)(V0, V1) < v + size && (std::max)(V0, V1) >= v)
                {
                    if (dv == 0 || (dv > 0 ? cross(u + size, v) < 0 && cross(u, v + size) > 0
                                            : cross(u, v) <= 0 && cross(u + size, v + size) > 0))
                    {
                        return true;
                    }
                }
                if (Radius == 0)
                {
                    return false;
                }

                const double x = u + size * 0.5;
                const double y = v + size * 0.5;
                const double projection = (x - U0) * du + (y - V0) * dv;
                const double lengthSquared = du * du + dv * dv;
                if (projection > 0 && projection < lengthSquared)
                {
                    const double area = cross(x, y);
                    return area * area <= Radius * Radius * lengthSquared;
                }
                const double dx = x - (projection <= 0 ? U0 : U1);
                const double dy = y - (projection <= 0 ? V0 : V1);
                return dx * dx + dy * dy <= Radius * Radius;
            }
        };
    }

    bool TrailField::SetConfig(const TrailFieldConfig& config) noexcept
    {
        if (!m_Chunks.empty() || !m_Detached.empty() ||
            !std::isfinite(config.ChunkSizeMeters) || config.ChunkSizeMeters <= 0 ||
            !std::isfinite(config.CellSizeMeters) || config.CellSizeMeters <= 0 ||
            !std::isfinite(config.RecoveryDays) || config.RecoveryDays <= 0 ||
            !std::isfinite(config.PersistenceMultiplier) || config.PersistenceMultiplier < 1 ||
            !(config.DailyCellLimit > 0 && config.DailyCellLimit <= 1) ||
            !std::isfinite(config.DailyWalkerLimit) || config.DailyWalkerLimit <= 0 ||
            !(config.HideThreshold >= 0 && config.HideThreshold < config.ShowThreshold && config.ShowThreshold <= 1) ||
            !(config.SettleThreshold >= 0 && config.SettleThreshold < 1))
        {
            return false;
        }
        const double side = static_cast<double>(config.ChunkSizeMeters) / config.CellSizeMeters;
        if (side < 1 || side > 256 || std::floor(side) != side)
        {
            return false;
        }
        const bool bResize = m_Config.ChunkSizeMeters != config.ChunkSizeMeters ||
                             m_Config.CellSizeMeters != config.CellSizeMeters;
        m_Config = config;
        m_CellsPerSide = static_cast<uint32_t>(side);
        if (bResize)
        {
            m_Today.clear();
            m_EndDay.clear();
            for (Base& base : m_Bases)
            {
                BuildCoverage(base);
            }
        }
        m_Revisions.clear();
        ++m_Generation;
        return true;
    }

    void TrailField::ResetProtection() noexcept
    {
        m_Protection = {};
        m_NextProtection = {};
        m_bHasNextProtection = false;
        m_bCapturedAtDeposit = false;
        m_ProtectionRevision = 0;
        m_bNeedsProtectionCapture = true;
    }

    bool TrailField::Reset(uint64_t stepIndex) noexcept
    {
        ResetProtection();
        m_Detached.clear();
        m_Active.clear();
        m_Chunks.clear();
        m_Revisions.clear();
        m_Today.clear();
        m_EndDay.clear();
        m_StepIndex = stepIndex;
        m_StepDays = 0;
        ++m_Generation;
        return true;
    }

    namespace
    {
        constexpr uint32_t TrailSaveVersion = 1;

        template<typename Map>
        auto SortedKeys(const Map& entries)
        {
            Container::VariableArray<typename Map::key_type> keys;
            keys.reserve(entries.size());
            for (const auto& [key, value] : entries)
            {
                keys.push_back(key);
            }
            std::sort(keys.begin(), keys.end());
            return keys;
        }

        bool ReadCoord(SaveReader& reader, uint32_t position, VegetationChunkCoord& coord) noexcept
        {
            const auto previous = coord;
            return reader.Read(coord.X) && reader.Read(coord.Z) && (position == 0 || CoordLess(previous, coord));
        }

        // 強さと今日の量はどちらも番号順で、空のチャンクは書かない。
        template<typename ReadValue>
        bool ReadCells(SaveReader& reader, uint32_t cellCount, size_t recordSize, ReadValue readValue) noexcept
        {
            uint32_t count;
            if (!reader.Read(count) || count == 0 || count > cellCount || count > reader.Remaining() / recordSize)
            {
                return false;
            }
            uint32_t previous = 0;
            for (uint32_t i = 0; i < count; ++i)
            {
                uint32_t index;
                float value;
                if (!reader.Read(index) || index >= cellCount || (i != 0 && index <= previous) ||
                    !reader.Read(value) || !Simulation::IsRatio(value) || !readValue(index, value))
                {
                    return false;
                }
                previous = index;
            }
            return true;
        }
    }

    bool TrailField::Serialize(const WorldSimulationClockState& clock, Bytes& outBytes) const noexcept
    {
        if (clock.StepIndex != m_StepIndex || m_Today.size() > UINT32_MAX)
        {
            return false;
        }

        struct ChunkToWrite
        {
            const Chunk* Source;
            uint64_t LastStep;
            Container::VariableArray<uint32_t> Indices;
        };
        Container::VariableArray<ChunkToWrite> chunks;
        for (const auto& [key, chunk] : m_Chunks)
        {
            const auto last = chunk.bStopped ? m_StepIndex : GetLastStepIndex(chunk.Coord);
            ChunkToWrite entry{&chunk, last, {}};
            for (const auto& [index, offset] : chunk.Offsets)
            {
                // 元の値のままでも、遅れを進めるときに上限で切られる升目は起点が要る。
                const auto& cell = chunk.Cells[offset];
                if (DiffersFromBase(cell) ||
                    (last < m_StepIndex && cell.Strength > 1.0f - chunk.Protection.NoTrail.Get(index)))
                {
                    entry.Indices.push_back(index);
                }
            }
            if (!entry.Indices.empty())
            {
                std::sort(entry.Indices.begin(), entry.Indices.end());
                chunks.push_back(std::move(entry));
            }
        }
        if (chunks.size() > UINT32_MAX)
        {
            return false;
        }
        std::sort(chunks.begin(), chunks.end(), [](const ChunkToWrite& a, const ChunkToWrite& b)
        {
            return CoordLess(a.Source->Coord, b.Source->Coord);
        });

        Bytes bytes{'N', 'V', 'T', 'F'};
        Write(bytes, TrailSaveVersion);
        Write(bytes, m_Config.ChunkSizeMeters);
        Write(bytes, m_CellsPerSide);
        Write(bytes, GetBakedAssetHash());
        Write(bytes, m_StepIndex);
        Write(bytes, static_cast<uint32_t>(chunks.size()));
        for (const auto& entry : chunks)
        {
            const Chunk& chunk = *entry.Source;
            Write(bytes, chunk.Coord.X);
            Write(bytes, chunk.Coord.Z);
            Write(bytes, entry.LastStep);
            Write(bytes, static_cast<uint32_t>(entry.Indices.size()));
            for (uint32_t index : entry.Indices)
            {
                const auto& cell = chunk.Cells[chunk.Offsets.at(index)];
                Write(bytes, index);
                Write(bytes, cell.Strength);
                bytes.push_back(cell.bVisible ? 1 : 0);
            }
            if (entry.LastStep < m_StepIndex)
            {
                // 地図が既に変わっていても、遅れた分にはチャンクが持つ写しを使う。
                Simulation::WritePlane(bytes, chunk.Protection.Freeze);
                Simulation::WritePlane(bytes, chunk.Protection.NoTrail);
            }
        }

        Write(bytes, static_cast<uint32_t>(m_Today.size()));
        for (auto walker : SortedKeys(m_Today))
        {
            const auto& today = m_Today.at(walker);
            const auto& amounts = today.Chunks;
            if (amounts.size() > UINT32_MAX)
            {
                return false;
            }
            Container::VariableArray<VegetationChunkCoord> coords;
            for (const auto& [key, cells] : amounts)
            {
                coords.push_back({static_cast<int32_t>(key >> 32), static_cast<int32_t>(key)});
            }
            std::sort(coords.begin(), coords.end(), CoordLess<VegetationChunkCoord>);
            Write(bytes, walker);
            Write(bytes, today.Total);
            Write(bytes, static_cast<uint32_t>(coords.size()));
            for (const auto coord : coords)
            {
                const auto& cells = amounts.at(MakeChunkKey(coord));
                Write(bytes, coord.X);
                Write(bytes, coord.Z);
                Write(bytes, static_cast<uint32_t>(cells.size()));
                for (auto index : SortedKeys(cells))
                {
                    Write(bytes, index);
                    Write(bytes, cells.at(index));
                }
            }
        }
        outBytes = std::move(bytes);
        return true;
    }

    VegetationRestoreResult TrailField::ReadSave(Container::Span<const uint8_t> bytes,
                                                 const WorldSimulationClockState& clock, SavedState& out) const noexcept
    {
        using Result = VegetationRestoreResult;
        if (bytes.size() < 8 || bytes[0] != 'N' || bytes[1] != 'V' || bytes[2] != 'T' || bytes[3] != 'F')
        {
            return Result::InvalidData;
        }
        SaveReader reader{bytes, 4};
        uint32_t version;
        if (!reader.Read(version) || version != TrailSaveVersion)
        {
            return Result::UnsupportedVersion;
        }

        // 件数は少なくとも各チャンクに升目が一つ入る長さで確かめ、読めた分だけ格納する。
        constexpr size_t cellBytes = sizeof(uint32_t) + sizeof(float);
        constexpr size_t chunkBytes = 2 * sizeof(int32_t) + sizeof(uint32_t);
        constexpr size_t trailBytes = chunkBytes + sizeof(uint64_t) + cellBytes + 1;
        constexpr size_t amountBytes = chunkBytes + cellBytes;
        constexpr size_t walkerBytes = sizeof(TrailWalkerId) + sizeof(double) + sizeof(uint32_t) + amountBytes;
        uint64_t step;
        uint32_t count;
        if (!reader.Read(out.ChunkSizeMeters) || !std::isfinite(out.ChunkSizeMeters) || out.ChunkSizeMeters <= 0 ||
            !reader.Read(out.CellsPerSide) || out.CellsPerSide == 0 || out.CellsPerSide > 256 ||
            !reader.Read(out.BakedAssetHash) || !reader.Read(step) || step != clock.StepIndex ||
            !reader.Read(count) || count > reader.Remaining() / trailBytes)
        {
            return Result::InvalidData;
        }

        const uint32_t cellCount = out.CellsPerSide * out.CellsPerSide;
        VegetationChunkCoord coord;
        for (uint32_t i = 0; i < count; ++i)
        {
            uint64_t last;
            if (!ReadCoord(reader, i, coord) || !reader.Read(last) || last > step)
            {
                return Result::InvalidData;
            }
            Chunk& chunk = out.Chunks[MakeChunkKey(coord)];
            chunk.Coord = coord;
            const auto readStrength = [&](uint32_t index, float strength)
            {
                bool bVisible;
                if (!reader.ReadFlag(bVisible))
                {
                    return false;
                }
                chunk.Offsets.emplace(index, chunk.Cells.size());
                chunk.Cells.push_back({strength, 0, 0, bVisible});
                return true;
            };
            if (!ReadCells(reader, cellCount, cellBytes + 1, readStrength))
            {
                return Result::InvalidData;
            }
            if (last < step)
            {
                if (!reader.ReadPlane(chunk.Protection.Freeze, cellCount) ||
                    !reader.ReadPlane(chunk.Protection.NoTrail, cellCount))
                {
                    return Result::InvalidData;
                }
                out.Delays.push_back({{coord, last}});
            }
        }

        if (!reader.Read(count) || count > reader.Remaining() / walkerBytes)
        {
            return Result::InvalidData;
        }
        TrailWalkerId previous = 0;
        for (uint32_t i = 0; i < count; ++i)
        {
            TrailWalkerId walker;
            double total;
            uint32_t chunks;
            if (!reader.Read(walker) || (i != 0 && walker <= previous) ||
                !reader.Read(total) || !std::isfinite(total) || total <= 0 ||
                !reader.Read(chunks) || chunks == 0 || chunks > reader.Remaining() / amountBytes)
            {
                return Result::InvalidData;
            }
            previous = walker;
            auto& today = out.Today[walker];
            today.Total = total;
            for (uint32_t j = 0; j < chunks; ++j)
            {
                if (!ReadCoord(reader, j, coord))
                {
                    return Result::InvalidData;
                }
                auto& cells = today.Chunks[MakeChunkKey(coord)];
                const auto readAmount = [&](uint32_t index, float amount)
                {
                    if (amount <= 0)
                    {
                        return false;
                    }
                    cells.emplace(index, amount);
                    return true;
                };
                if (!ReadCells(reader, cellCount, cellBytes, readAmount))
                {
                    return Result::InvalidData;
                }
            }
        }
        return reader.Remaining() == 0 ? Result::Restored : Result::InvalidData;
    }

    VegetationRestoreResult TrailField::ApplySave(SavedState& saved, bool bStepChanged,
                                                  const WorldSimulationClock& clock) noexcept
    {
        using Result = VegetationRestoreResult;
        Result result = Result::Restored;
        const bool bSizeChanged = !SameBits(saved.ChunkSizeMeters, m_Config.ChunkSizeMeters);
        const bool bCellsChanged = saved.CellsPerSide != m_CellsPerSide;
        if (saved.BakedAssetHash != GetBakedAssetHash())
        {
            NORVES_LOG_WARNING("TrailField", "焼いた資産のハッシュが異なるため踏み跡の差と今日の量を破棄します。");
            result = Result::DiscardedAssetMismatch;
        }
        else if (bStepChanged || bSizeChanged || bCellsChanged)
        {
            NORVES_LOG_WARNING("TrailField", "設定が異なるため踏み跡の差と今日の量を破棄します。"
                               "stepChanged=%d sizeChanged=%d cellsChanged=%d",
                               bStepChanged, bSizeChanged, bCellsChanged);
            result = Result::DiscardedConfigMismatch;
        }
        if (result != Result::Restored)
        {
            saved.Chunks.clear();
            saved.Today.clear();
            saved.Delays.clear();
        }

        m_StepIndex = clock.GetStepIndex();
        m_StepDays = clock.GetStepDays();
        m_Active.clear();
        // 復元前の値は、追いついた後で版を進めるチャンクを選ぶために残す。
        m_Chunks.swap(saved.Chunks);
        m_Today = std::move(saved.Today);
        for (auto& [key, chunk] : m_Chunks)
        {
            for (const auto& [index, offset] : chunk.Offsets)
            {
                const auto initial = InitialCell(chunk.Coord, index);
                auto& cell = chunk.Cells[offset];
                cell.BaseStrength = initial.BaseStrength;
                cell.Persistence = initial.Persistence;
                SetStrength(cell, cell.Strength);
            }
        }

        for (auto& [key, detached] : m_Detached)
        {
            detached.LastStep = m_StepIndex;
        }
        // CatchUpChunkTo が進めるのは外れたチャンクだけなので、遅れている間だけ外す。
        for (auto& delay : saved.Delays)
        {
            const auto key = MakeChunkKey(delay.Chunk.Coord);
            delay.Chunk.bSavedDelay = true;
            delay.bReattach = m_Detached.insert_or_assign(key, delay.Chunk).second;
        }
        m_bRestoring = true;
        return result;
    }

    bool TrailField::ChangedSince(const Chunk& previous) const noexcept
    {
        for (const auto& [index, offset] : previous.Offsets)
        {
            const auto& before = previous.Cells[offset];
            const auto after = ReadCell(previous.Coord, index);
            if (!SameBits(before.Strength, after.Strength) || before.bVisible != after.bVisible)
            {
                return true;
            }
        }
        // 復元前に記録がなかった升目は、焼いた元の値と比べる。
        const auto current = m_Chunks.find(MakeChunkKey(previous.Coord));
        if (current != m_Chunks.end())
        {
            for (const auto& [index, offset] : current->second.Offsets)
            {
                if (!previous.Offsets.contains(index) && DiffersFromBase(current->second.Cells[offset]))
                {
                    return true;
                }
            }
        }
        return false;
    }

    void TrailField::FinishRestore(const SavedState& saved) noexcept
    {
        for (const auto& delay : saved.Delays)
        {
            const auto key = MakeChunkKey(delay.Chunk.Coord);
            auto& detached = m_Detached.at(key);
            CatchUp(detached, m_StepIndex, false);
            detached.bSavedDelay = false;
            if (delay.bReattach)
            {
                m_Detached.erase(key);
            }
        }

        // 次の回復か加算の始めに、記録のない升目への上限も含めて地図から引き直す。
        ResetProtection();
        for (auto& base : m_Bases)
        {
            base.bCheckProtection = true;
        }
        for (auto& [key, chunk] : m_Chunks)
        {
            chunk.Protection = {};
            ResumeChunk(chunk);
            if (!saved.Chunks.contains(key) && HasDifference(chunk.Coord))
            {
                MarkChanged(chunk.Coord);
            }
        }
        for (const auto& [key, previous] : saved.Chunks)
        {
            if (ChangedSince(previous))
            {
                MarkChanged(previous.Coord);
            }
        }
        m_bRestoring = false;
    }

    void TrailField::CaptureProtection() noexcept
    {
        const uint64_t revision = m_pProtectionMap ? m_pProtectionMap->GetRevision() : 0;
        if (!m_bNeedsProtectionCapture && revision == m_ProtectionRevision)
        {
            return;
        }

        m_NextProtection = m_pProtectionMap ? m_pProtectionMap->CaptureSnapshot() : ProtectionSnapshot{};
        m_bHasNextProtection = true;
        m_ProtectionRevision = revision;
        m_bNeedsProtectionCapture = false;
    }

    void TrailField::PrepareStep(bool bStepDaysChanged) noexcept
    {
        // 時計の進行中は、回復を終えた後の加算にも刻みの始めの保護を使う。
        if (!m_bCapturedAtDeposit || (m_pClockAdvancing && !*m_pClockAdvancing))
        {
            CaptureProtection();
        }
        const bool bChanged = m_bHasNextProtection;
        // 格子は末尾に足し、保護の確認はまとめて済ませる。未確認の格子があれば末尾も未確認。
        const bool bNewBase = !m_Bases.empty() && m_Bases.back().bCheckProtection;
        if (!bChanged && !bStepDaysChanged && !bNewBase)
        {
            return;
        }

        Container::VariableArray<ProtectionBounds> ranges;
        if (bChanged)
        {
            ranges = m_Protection.GetChangedBounds(m_NextProtection);
            for (auto& bounds : ranges)
            {
                bounds = Simulation::GetChunkRange(bounds, m_Config.ChunkSizeMeters, m_Config.CellSizeMeters);
            }
        }

        if (bStepDaysChanged || !ranges.empty())
        {
            // 過去の刻みには、切り替える前の保護と刻み幅を使う。
            for (auto& [key, detached] : m_Detached)
            {
                if (bStepDaysChanged || Simulation::OverlapsChunk(ranges, detached.Coord))
                {
                    CatchUp(detached, m_StepIndex);
                }
            }
        }
        if (bChanged)
        {
            m_Protection = std::exchange(m_NextProtection, {});
            m_bHasNextProtection = false;
        }
        if (bStepDaysChanged || !ranges.empty())
        {
            for (auto& [key, chunk] : m_Chunks)
            {
                const bool bAffected = Simulation::OverlapsChunk(ranges, chunk.Coord);
                if (bAffected)
                {
                    SampleProtection(chunk);
                }
                if (bStepDaysChanged)
                {
                    chunk.CoefficientCount = 0;
                }
                if (bAffected || bStepDaysChanged)
                {
                    ResumeChunk(chunk);
                }
            }
        }
        if (!m_Bases.empty() && (bNewBase || !ranges.empty()))
        {
            CheckBaseProtection(ranges);
        }
    }

    TrailField::Chunk& TrailField::GetOrCreateChunk(VegetationChunkCoord coord, bool& outInserted) noexcept
    {
        const auto [it, inserted] = m_Chunks.try_emplace(MakeChunkKey(coord));
        Chunk& chunk = it->second;
        if (inserted)
        {
            chunk.Coord = coord;
            SampleProtection(chunk);
        }
        outInserted = inserted;
        return chunk;
    }

    void TrailField::SampleProtection(Chunk& chunk) const noexcept
    {
        const double size = m_Config.ChunkSizeMeters;
        m_Protection.SampleGrid(chunk.Coord.X * size, chunk.Coord.Z * size, m_Config.CellSizeMeters,
                                m_CellsPerSide, m_CellsPerSide, chunk.Protection);
    }

    void TrailField::CheckBaseProtection(const Container::VariableArray<ProtectionBounds>& changed) noexcept
    {
        auto ranges = m_Protection.GetStageBounds(ProtectionStage::NoTrail);
        for (auto& bounds : ranges)
        {
            bounds = Simulation::GetChunkRange(bounds, m_Config.ChunkSizeMeters, m_Config.CellSizeMeters);
        }
        Container::UnorderedSet<uint64_t> checked;
        for (Base& base : m_Bases)
        {
            // 新しく付けた格子は、保護が変わっていない所も調べる。
            const bool bNew = base.bCheckProtection;
            base.bCheckProtection = false;
            if (ranges.empty() || (!bNew && changed.empty()))
            {
                continue;
            }
            for (const auto& [key, coord] : base.Chunks)
            {
                if ((bNew || Simulation::OverlapsChunk(changed, coord)) &&
                    Simulation::OverlapsChunk(ranges, coord) && checked.insert(key).second)
                {
                    TrackLimitedCells(coord);
                }
            }
        }
    }

    void TrailField::TrackLimitedCells(VegetationChunkCoord coord) noexcept
    {
        // 保護か格子が変わる前の刻みは、外れたチャンクでも既に終わっている。
        bool inserted;
        Chunk& chunk = GetOrCreateChunk(coord, inserted);
        const auto& limits = chunk.Protection.NoTrail;
        const size_t before = chunk.Cells.size();
        const bool bUnlimited = limits.Cells.empty() && limits.Uniform == 0;
        for (uint32_t i = 0; !bUnlimited && i < m_CellsPerSide * m_CellsPerSide; ++i)
        {
            const float limit = 1.0f - limits.Get(i);
            if (limit >= 1.0f || chunk.Offsets.contains(i))
            {
                continue;
            }
            const TrailCell initial = InitialCell(coord, i);
            if (initial.Strength > limit)
            {
                // 強さと印を切り替え、版を進めるのは次の回復時。
                chunk.Offsets.emplace(i, chunk.Cells.size());
                chunk.Cells.push_back(initial);
            }
        }
        if (inserted && chunk.Cells.empty())
        {
            m_Chunks.erase(MakeChunkKey(coord));
        }
        else if (before != chunk.Cells.size())
        {
            ResumeChunk(chunk);
        }
    }

    void TrailField::ResumeChunk(Chunk& chunk) noexcept
    {
        chunk.bStopped = false;
        if (IsAttached(chunk.Coord))
        {
            m_Active.insert(&chunk);
        }
    }

    void TrailField::CatchUpBase(const TrailBaseGrid& grid) noexcept
    {
        // 強さが 0 でも消えにくさが変わるので、格子の端まで含める。
        const ProtectionBounds bounds{grid.OriginX, grid.OriginZ, grid.OriginX + (grid.Columns - 1) * grid.Spacing,
                                      grid.OriginZ + (grid.Rows - 1) * grid.Spacing};
        CatchUpBounds(bounds);
    }

    TrailBaseId TrailField::AttachBase(Container::TSharedPtr<const TrailBaseGrid> grid) noexcept
    {
        if (!grid || m_NextId == 0 || grid->Samples.empty() || grid->Samples.size() % 2 != 0 ||
            grid->Samples.size() / 2 != static_cast<uint64_t>(grid->Columns) * grid->Rows ||
            !std::isfinite(grid->OriginX) || !std::isfinite(grid->OriginZ) ||
            !std::isfinite(grid->Spacing) || grid->Spacing <= 0)
        {
            return 0;
        }
        CatchUpBase(*grid);
        Base& base = m_Bases.emplace_back(Base{m_NextId++, std::move(grid), {}});
        BuildCoverage(base);
        RefreshBase(base);
        return base.Id;
    }

    bool TrailField::DetachBase(TrailBaseId id) noexcept
    {
        const auto it = std::find_if(m_Bases.begin(), m_Bases.end(), [id](const Base& base)
        {
            return base.Id == id;
        });
        if (it == m_Bases.end())
        {
            return false;
        }
        CatchUpBase(*it->Grid);
        Base removed = std::move(*it);
        m_Bases.erase(it);
        RefreshBase(removed);
        if (!m_Bases.empty())
        {
            TrackVisibleCells(removed);
        }
        return true;
    }

    void TrailField::TrackVisibleCells(const Base& removed) noexcept
    {
        // 強さの変化は RefreshBase で版に反映済み。残った格子の値だけでは分からない印を記録する。
        for (const auto& [key, coord] : removed.Chunks)
        {
            const auto it = m_Chunks.find(key);
            Chunk* chunk = it == m_Chunks.end() ? nullptr : &it->second;
            const size_t before = chunk ? chunk->Cells.size() : 0;
            for (uint32_t i = 0; i < m_CellsPerSide * m_CellsPerSide; ++i)
            {
                if (chunk && chunk->Offsets.contains(i))
                {
                    continue;
                }
                const auto sample = SampleGrid(*removed.Grid, coord, i, m_CellsPerSide, m_Config.CellSizeMeters);
                if (sample.Strength < m_Config.ShowThreshold)
                {
                    continue;
                }
                TrailCell cell = InitialCell(coord, i);
                if (cell.Strength <= m_Config.HideThreshold || cell.bVisible)
                {
                    continue;
                }
                if (!chunk)
                {
                    bool inserted;
                    chunk = &GetOrCreateChunk(coord, inserted);
                }
                cell.bVisible = true;
                chunk->Offsets.emplace(i, chunk->Cells.size());
                chunk->Cells.push_back(cell);
            }
            if (chunk && chunk->Cells.size() != before)
            {
                ResumeChunk(*chunk);
            }
        }
    }

    void TrailField::BuildCoverage(Base& base) const noexcept
    {
        base.bCheckProtection = true;
        base.Chunks.clear();
        const auto& grid = *base.Grid;
        const auto chunk = [this](double position)
        {
            return static_cast<int64_t>(std::clamp(std::floor(position / m_Config.ChunkSizeMeters),
                                                   static_cast<double>(INT32_MIN), static_cast<double>(INT32_MAX)));
        };
        // 双線形補間で隣の標本まで届くため、強さが正の並びを上下左右に一標本ずつ広げる。
        for (uint32_t row = 0; row < grid.Rows; ++row)
        {
            const auto* samples = grid.Samples.data() + static_cast<size_t>(row) * grid.Columns * 2;
            const auto firstZ = chunk(grid.OriginZ + (row == 0 ? 0 : row - 1) * grid.Spacing);
            const auto lastZ = chunk(grid.OriginZ + (std::min)(row + 1, grid.Rows - 1) * grid.Spacing);
            for (uint32_t col = 0; col < grid.Columns;)
            {
                if (samples[2ull * col] == 0)
                {
                    ++col;
                    continue;
                }
                const auto firstX = chunk(grid.OriginX + (col == 0 ? 0 : col - 1) * grid.Spacing);
                do
                {
                    ++col;
                } while (col < grid.Columns && samples[2ull * col] != 0);
                const auto lastX = chunk(grid.OriginX + (std::min)(col, grid.Columns - 1) * grid.Spacing);
                for (auto z = firstZ; z <= lastZ; ++z)
                {
                    for (auto x = firstX; x <= lastX; ++x)
                    {
                        const VegetationChunkCoord coord{static_cast<int32_t>(x), static_cast<int32_t>(z)};
                        base.Chunks.try_emplace(MakeChunkKey(coord), coord);
                    }
                }
            }
        }

        // 標本の間隔が升目より狭いと、どの中心にも強さが届かないことがある。
        for (auto it = base.Chunks.begin(); it != base.Chunks.end();)
        {
            uint32_t i = 0;
            while (i < m_CellsPerSide * m_CellsPerSide &&
                   SampleGrid(grid, it->second, i, m_CellsPerSide, m_Config.CellSizeMeters).Strength == 0)
            {
                ++i;
            }
            if (i == m_CellsPerSide * m_CellsPerSide)
            {
                it = base.Chunks.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    TrailCell TrailField::InitialCell(VegetationChunkCoord coord, uint32_t index, TrailBaseId exclude) const noexcept
    {
        TrailCell cell;
        for (const Base& base : m_Bases)
        {
            if (base.Id != exclude)
            {
                const auto sample = SampleGrid(*base.Grid, coord, index, m_CellsPerSide, m_Config.CellSizeMeters);
                cell.BaseStrength = (std::max)(cell.BaseStrength, sample.Strength);
                cell.Persistence = (std::max)(cell.Persistence, sample.Persistence);
            }
        }
        cell.Strength = cell.BaseStrength;
        cell.bVisible = cell.Strength >= m_Config.ShowThreshold;
        return cell;
    }

    bool TrailField::ChangesUntrackedCell(const Base& base, VegetationChunkCoord coord, const Chunk* chunk) const noexcept
    {
        // 付けても外しても、他の格子の最大値を超えた升目だけが変わる。
        for (uint32_t i = 0; i < m_CellsPerSide * m_CellsPerSide; ++i)
        {
            if (chunk && chunk->Offsets.contains(i))
            {
                continue;
            }
            const auto sample = SampleGrid(*base.Grid, coord, i, m_CellsPerSide, m_Config.CellSizeMeters);
            if (sample.Strength > 0 && sample.Strength > InitialCell(coord, i, base.Id).Strength)
            {
                return true;
            }
        }
        return false;
    }

    void TrailField::RefreshBase(const Base& base) noexcept
    {
        Container::VariableArray<uint64_t> hashes;
        for (const Base& entry : m_Bases)
        {
            hashes.push_back(entry.Grid->ContentHash);
        }
        std::sort(hashes.begin(), hashes.end());
        // 格子と同じ FNV-1a で、各ハッシュの下位バイトからまとめる。
        m_BakedAssetHash = hashes.empty() ? 0 : 14695981039346656037ull;
        for (uint64_t hash : hashes)
        {
            for (size_t i = 0; i < sizeof(hash); ++i)
            {
                m_BakedAssetHash ^= static_cast<uint8_t>(hash);
                m_BakedAssetHash *= 1099511628211ull;
                hash >>= 8;
            }
        }

        for (const auto& [key, coord] : base.Chunks)
        {
            if (!m_Chunks.contains(key) && ChangesUntrackedCell(base, coord, nullptr))
            {
                MarkChanged(coord);
            }
        }
        // 強さが 0 の標本も消えにくさを変えるので、記録のある升目は範囲外でも照合する。
        for (auto& [key, chunk] : m_Chunks)
        {
            bool bChanged = false;
            bool bResume = false;
            for (const auto& [index, offset] : chunk.Offsets)
            {
                TrailCell& cell = chunk.Cells[offset];
                const TrailCell initial = InitialCell(chunk.Coord, index);
                if (!SameBits(cell.Persistence, initial.Persistence))
                {
                    cell.Persistence = initial.Persistence;
                    chunk.CoefficientCount = 0;
                    bResume = true;
                }
                if (!SameBits(cell.BaseStrength, initial.BaseStrength))
                {
                    const bool bAtBase = SameBits(cell.Strength, cell.BaseStrength);
                    cell.BaseStrength = initial.BaseStrength;
                    if (bAtBase)
                    {
                        SetStrength(cell, initial.Strength);
                        bChanged = true;
                    }
                    bResume = true;
                }
            }
            if (bChanged || (base.Chunks.contains(key) && ChangesUntrackedCell(base, chunk.Coord, &chunk)))
            {
                MarkChanged(chunk.Coord);
                bResume = true;
            }
            if (bResume)
            {
                ResumeChunk(chunk);
            }
        }
    }

    template<typename Visitor>
    TrailField::VisitResult TrailField::VisitCells(DepositPoint start, DepositPoint end, float width, double amount,
                                                  bool bCheckOnly, const Visitor& visit) const noexcept
    {
        if (!std::isfinite(start.X) || !std::isfinite(start.Z) ||
            !std::isfinite(end.X) || !std::isfinite(end.Z) ||
            !std::isfinite(amount) || amount <= 0 || !(width >= 0 && width <= TrailMaxSegmentWidthMeters))
        {
            return VisitResult::Invalid;
        }

        Stroke line{start.X, start.Z, end.X, end.Z, width * 0.5};
        const bool bSwapAxes = std::abs(line.U1 - line.U0) < std::abs(line.V1 - line.V0);
        if (bSwapAxes)
        {
            std::swap(line.U0, line.V0);
            std::swap(line.U1, line.V1);
        }
        if (line.U0 > line.U1)
        {
            std::swap(line.U0, line.U1);
            std::swap(line.V0, line.V1);
        }
        const double du = line.U1 - line.U0;
        const double dv = line.V1 - line.V0;
        if (du * du + dv * dv > TrailMaxSegmentLengthMeters * TrailMaxSegmentLengthMeters)
        {
            return VisitResult::Invalid;
        }

        const double size = m_Config.CellSizeMeters;
        const double radius = line.Radius;
        const double low = (std::min)(line.U0, (std::min)(line.V0, line.V1));
        const double high = (std::max)(line.U1, (std::max)(line.V0, line.V1));
        const double lower = INT32_MIN * static_cast<double>(m_Config.ChunkSizeMeters);
        const double upper = -lower;
        if (low < lower || high >= upper || low - radius < lower - size || high + radius > upper + size)
        {
            return VisitResult::Invalid;
        }

        // 幅が世界の端に届かなければ、受付時の検査では升目をたどる必要がない。
        if (bCheckOnly && low - radius > lower && high + radius < upper)
        {
            return VisitResult::Completed;
        }

        // 世界全体で升目に番号を振る。傾きの絶対値は 1 以下なので、各列で線の近くだけ調べればよい。
        const auto cell = [size](double position)
        {
            return static_cast<int64_t>(std::floor(position / size));
        };
        const int64_t side = m_CellsPerSide;
        const int64_t first = INT32_MIN * side;
        const int64_t last = INT32_MAX * side + side - 1;
        const auto lastU = cell(line.U1 + radius);
        for (auto u = cell(line.U0 - radius); u <= lastU; ++u)
        {
            const double column = static_cast<double>(u) * size;
            const double t = du == 0 ? 0 : std::clamp((column + size * 0.5 - line.U0) / du, 0.0, 1.0);
            const double center = line.V0 + dv * t;
            // 中心から線までの距離と、中心を通らない線が升目を横切る場合の両方を含める。
            const double reach = (std::max)(size, 2 * radius);
            const auto lastV = cell(center + reach);
            for (auto v = cell(center - reach); v <= lastV; ++v)
            {
                if (!line.Covers(column, static_cast<double>(v) * size, size))
                {
                    continue;
                }
                if (u < first || u > last || v < first || v > last)
                {
                    return VisitResult::Invalid;
                }
                if (bCheckOnly)
                {
                    continue;
                }
                const auto x = bSwapAxes ? v : u;
                const auto z = bSwapAxes ? u : v;
                const VegetationChunkCoord coord
                {
                    static_cast<int32_t>(std::floor(static_cast<double>(x) / m_CellsPerSide)),
                    static_cast<int32_t>(std::floor(static_cast<double>(z) / m_CellsPerSide))
                };
                const auto index = (z - coord.Z * side) * side + x - coord.X * side;
                if (!visit(CellDeposit{coord, static_cast<uint32_t>(index), amount}))
                {
                    return VisitResult::Stopped;
                }
            }
        }
        return VisitResult::Completed;
    }

    bool TrailField::CollectCells(DepositPoint start, DepositPoint end, float width, double amount,
                                  Container::VariableArray<CellDeposit>* outCells) const noexcept
    {
        return VisitCells(start, end, width, amount, !outCells, [outCells](const CellDeposit& cell)
        {
            outCells->push_back(cell);
            return true;
        }) == VisitResult::Completed;
    }

    template<typename Source>
    bool TrailField::ApplyDeposits(TrailWalkerId walker, DepositDay day, const Source& forEachCell) noexcept
    {
        // 間の日はこの組で 1 日分がそろうため、ほかの刻みと記録を共有しない。
        auto& records = day == DepositDay::End ? m_EndDay : m_Today;
        const auto found = day == DepositDay::Intermediate ? records.end() : records.find(walker);
        WalkerAmounts pending;
        auto& today = found == records.end() ? pending : found->second;
        if (today.Total >= m_Config.DailyWalkerLimit)
        {
            return true;
        }
        PrepareStep(false);
        Container::VariableArray<uint64_t> newChunks;
        const bool bValid = forEachCell([&](const CellDeposit& cell)
        {
            CatchUpChunk(cell.Coord);
            bool inserted;
            Chunk& chunk = GetOrCreateChunk(cell.Coord, inserted);
            if (inserted)
            {
                newChunks.push_back(MakeChunkKey(cell.Coord));
            }
            Deposit(today, chunk, cell.Index, cell.Amount);
            return today.Total < m_Config.DailyWalkerLimit;
        });
        if (day != DepositDay::Intermediate && pending.Total > 0)
        {
            records.emplace(walker, std::move(pending));
        }
        // 全升目で加算を断るチャンクでも、組をたどる間は保護を一度だけ引く。
        for (uint64_t key : newChunks)
        {
            const auto it = m_Chunks.find(key);
            if (it->second.Cells.empty())
            {
                m_Chunks.erase(it);
            }
        }
        return bValid;
    }

    bool TrailField::AddSegment(TrailWalkerId walker, const TrailSegment& segment) noexcept
    {
        const DepositPoint start{segment.StartX, segment.StartZ};
        const DepositPoint end{segment.EndX, segment.EndZ};
        // 世界の端に掛かる線分も、最初の升目に足す前に全体を検査する。
        if (!CollectCells(start, end, segment.WidthMeters, segment.Strength, nullptr))
        {
            return false;
        }
        return ApplyDeposits(walker, DepositDay::Start, [&](const auto& addCell)
        {
            return VisitCells(start, end, segment.WidthMeters, segment.Strength, false, addCell) != VisitResult::Invalid;
        });
    }

    void TrailField::AddCells(TrailWalkerId walker, DepositDay day, Container::Span<const CellDeposit> cells) noexcept
    {
        ApplyDeposits(walker, day, [cells](const auto& addCell)
        {
            for (const auto& cell : cells)
            {
                if (!addCell(cell))
                {
                    break;
                }
            }
            return true;
        });
    }

    void TrailField::SetStrength(TrailCell& cell, float strength) const noexcept
    {
        cell.Strength = strength;
        cell.bVisible = strength >= m_Config.ShowThreshold || (cell.bVisible && strength > m_Config.HideThreshold);
    }

    void TrailField::Deposit(WalkerAmounts& today, Chunk& chunk, uint32_t index, double strength) noexcept
    {
        const float limit = 1.0f - chunk.Protection.NoTrail.Get(index);
        const float freeze = chunk.Protection.Freeze.Get(index);
        if (limit <= 0 || freeze >= 1)
        {
            return;
        }
        const auto coord = chunk.Coord;
        const auto entry = chunk.Offsets.find(index);
        TrailCell cell = entry == chunk.Offsets.end() ? InitialCell(coord, index) : chunk.Cells[entry->second];
        if (cell.Strength >= limit)
        {
            return;
        }
        const double walkerRemaining = m_Config.DailyWalkerLimit - today.Total;
        const double available = (std::min)(strength, walkerRemaining);
        // 升目の量に丸めると 0 になる端数には記録を作らない。
        if (static_cast<float>(available) <= 0)
        {
            return;
        }
        float& used = today.Chunks[MakeChunkKey(coord)][index];
        const float cellRemaining = m_Config.DailyCellLimit - used;
        if (cellRemaining <= 0)
        {
            return;
        }
        const double deposit = (std::min)(available, static_cast<double>(cellRemaining));
        const float amount = static_cast<float>(deposit);
        // 残りを使い切ったら、引いて足すときの丸めで端数が復活しないよう上限を直接入れる。
        used = amount == cellRemaining ? m_Config.DailyCellLimit : (std::min)(m_Config.DailyCellLimit, used + amount);
        today.Total = deposit == walkerRemaining ? m_Config.DailyWalkerLimit : today.Total + deposit;
        const float next = (std::min)(limit, cell.Strength + amount * (1 - cell.Strength / limit) * (1 - freeze));
        if (SameBits(next, cell.Strength))
        {
            return;
        }
        SetStrength(cell, next);
        if (entry == chunk.Offsets.end())
        {
            chunk.Offsets.emplace(index, chunk.Cells.size());
            chunk.Cells.push_back(cell);
        }
        else
        {
            chunk.Cells[entry->second] = cell;
        }
        ResumeChunk(chunk);
        MarkChanged(coord);
    }

    void TrailField::PrepareCoefficients(Chunk& chunk) const noexcept
    {
        size_t first = chunk.CoefficientCount;
        if (first == chunk.Cells.size())
        {
            return;
        }
        const auto coefficient = [this](float persistence)
        {
            const double time = m_Config.RecoveryDays * (1 + persistence * (m_Config.PersistenceMultiplier - 1));
            return static_cast<float>(-std::expm1(-m_StepDays / time));
        };

        // 新しく通った升目の分だけ足す。消えにくさが一様な間は最初の係数を共有する。
        auto& plane = chunk.Coefficients;
        chunk.CoefficientCount = chunk.Cells.size();
        if (first == 0)
        {
            plane = VegetationPlane{coefficient(chunk.Cells.front().Persistence), {}};
            first = 1;
        }
        if (plane.Cells.empty())
        {
            while (first < chunk.Cells.size() && SameBits(chunk.Cells[first].Persistence, chunk.Cells.front().Persistence))
            {
                ++first;
            }
            if (first == chunk.Cells.size())
            {
                return;
            }
            plane.Cells.assign(first, plane.Uniform);
        }
        for (size_t i = first; i < chunk.Cells.size(); ++i)
        {
            plane.Cells.push_back(coefficient(chunk.Cells[i].Persistence));
        }
        Compact(plane);
    }

    bool TrailField::Recover(Chunk& chunk) noexcept
    {
        bool bChanged = false;
        for (const auto& [index, offset] : chunk.Offsets)
        {
            TrailCell& cell = chunk.Cells[offset];
            const float limit = 1.0f - chunk.Protection.NoTrail.Get(index);
            const float freeze = chunk.Protection.Freeze.Get(index);
            // 完全に凍っていても上限を優先する。強さが変わらなければ印にも触れない。
            float next = (std::min)(cell.Strength, limit);
            if (freeze < 1.0f)
            {
                const float target = (std::min)(cell.BaseStrength, limit);
                const float delta = target - next;
                const float rate = 1.0f - freeze;
                next = std::abs(delta) <= m_Config.SettleThreshold * rate
                    ? target : next + delta * chunk.Coefficients.Get(offset) * rate;
            }
            if (!SameBits(next, cell.Strength))
            {
                SetStrength(cell, next);
                bChanged = true;
            }
        }
        chunk.bStopped = !bChanged;
        return bChanged;
    }

    void TrailField::OnWorldSimulationStep(WorldSimulationPhase phase, const WorldSimulationStep& step) noexcept
    {
        if (phase == WorldSimulationPhase::TrailDeposit)
        {
            CaptureProtection();
            m_bCapturedAtDeposit = true;
            return;
        }
        if (phase != WorldSimulationPhase::TrailRecovery)
        {
            return;
        }
        if (m_StepIndex == UINT64_MAX || step.StepIndex != m_StepIndex + 1)
        {
            NORVES_LOG_ERROR("TrailField", "刻みの番号が連続していないため踏み跡を初期化します。previous=%llu step=%llu",
                             static_cast<unsigned long long>(m_StepIndex),
                             static_cast<unsigned long long>(step.StepIndex));
            Reset(step.StepIndex);
            return;
        }
        if (!std::isfinite(step.StepDays) || step.StepDays <= 0)
        {
            return;
        }
        PrepareStep(m_StepDays != step.StepDays);
        m_StepDays = step.StepDays;
        for (auto it = m_Active.begin(); it != m_Active.end();)
        {
            Chunk& chunk = **it;
            PrepareCoefficients(chunk);
            if (Recover(chunk))
            {
                MarkChanged(chunk.Coord);
                ++it;
            }
            else
            {
                it = m_Active.erase(it);
                // 丸めで止まった升目や、強さだけ戻って印が残る升目は捨てない。
                if (!HasDifference(chunk.Coord))
                {
                    m_Chunks.erase(MakeChunkKey(chunk.Coord));
                }
            }
        }
        m_StepIndex = step.StepIndex;
        if (CrossesDay(m_StepIndex, step.StepDays))
        {
            m_Today.swap(m_EndDay);
            m_EndDay.clear();
        }
        if (!m_pClockAdvancing)
        {
            m_bCapturedAtDeposit = false;
        }
    }

    bool TrailField::DetachChunk(VegetationChunkCoord coord) noexcept
    {
        const auto key = MakeChunkKey(coord);
        m_Detached.try_emplace(key, DetachedChunk{coord, m_StepIndex});
        const auto it = m_Chunks.find(key);
        if (it != m_Chunks.end())
        {
            m_Active.erase(&it->second);
        }
        return true;
    }

    bool TrailField::AttachChunk(VegetationChunkCoord coord) noexcept
    {
        CatchUpChunk(coord);
        const auto key = MakeChunkKey(coord);
        m_Detached.erase(key);
        const auto it = m_Chunks.find(key);
        if (it != m_Chunks.end() && !it->second.bStopped)
        {
            m_Active.insert(&it->second);
        }
        return true;
    }

    bool TrailField::IsAttached(VegetationChunkCoord coord) const noexcept
    {
        return !m_Detached.contains(MakeChunkKey(coord));
    }

    uint64_t TrailField::GetLastStepIndex(VegetationChunkCoord coord) const noexcept
    {
        const auto it = m_Detached.find(MakeChunkKey(coord));
        return it == m_Detached.end() ? m_StepIndex : it->second.LastStep;
    }

    bool TrailField::CatchUpChunk(VegetationChunkCoord coord) noexcept
    {
        return CatchUpChunkTo(coord, m_StepIndex);
    }

    bool TrailField::CatchUpChunkTo(VegetationChunkCoord coord, uint64_t stepIndex) noexcept
    {
        const auto it = m_Detached.find(MakeChunkKey(coord));
        // 遅れを保存しなかったチャンクは、植生が追いつく間ずっと同じ値を読める。
        if (m_bRestoring && (it == m_Detached.end() || !it->second.bSavedDelay))
        {
            return stepIndex <= m_StepIndex;
        }
        if (it == m_Detached.end())
        {
            return stepIndex == m_StepIndex;
        }
        if (stepIndex > m_StepIndex || stepIndex < it->second.LastStep)
        {
            return false;
        }
        CatchUp(it->second, stepIndex);
        return true;
    }

    bool TrailField::CatchUpRange(float minX, float minZ, float maxX, float maxZ) noexcept
    {
        if (!std::isfinite(minX) || !std::isfinite(minZ) || !std::isfinite(maxX) || !std::isfinite(maxZ) ||
            minX > maxX || minZ > maxZ)
        {
            return false;
        }
        CatchUpBounds({minX, minZ, maxX, maxZ});
        return true;
    }

    void TrailField::CatchUpBounds(const ProtectionBounds& bounds) noexcept
    {
        const double size = m_Config.ChunkSizeMeters;
        const double firstX = std::floor(bounds.MinX / size);
        const double firstZ = std::floor(bounds.MinZ / size);
        const double lastX = std::floor(bounds.MaxX / size);
        const double lastZ = std::floor(bounds.MaxZ / size);
        for (auto& [key, detached] : m_Detached)
        {
            const auto coord = detached.Coord;
            if (firstX <= coord.X && coord.X <= lastX && firstZ <= coord.Z && coord.Z <= lastZ)
            {
                CatchUp(detached, m_StepIndex);
            }
        }
    }

    void TrailField::CatchUp(DetachedChunk& detached, uint64_t stepIndex, bool bMarkChanges) noexcept
    {
        if (m_pVegetationState && m_pVegetationState->GetConfig().ChunkSizeMeters == m_Config.ChunkSizeMeters)
        {
            // 踏み跡だけが先に進んでいても、値を変える前に植生がその刻みの強さを読めるようにする。
            m_pVegetationState->CatchUpChunkTo(detached.Coord, stepIndex);
        }
        // 入力元が踏み跡を読む間に、回復が進んで記録が消えることもある。
        if (detached.LastStep >= stepIndex)
        {
            return;
        }
        const auto it = m_Chunks.find(MakeChunkKey(detached.Coord));
        if (it != m_Chunks.end() && !it->second.bStopped)
        {
            Chunk& chunk = it->second;
            PrepareCoefficients(chunk);
            while (detached.LastStep < stepIndex && Recover(chunk))
            {
                if (bMarkChanges)
                {
                    MarkChanged(chunk.Coord);
                }
                ++detached.LastStep;
            }
            if (chunk.bStopped && !HasDifference(chunk.Coord))
            {
                m_Chunks.erase(it);
            }
        }
        // 保護、元の値、刻み幅が同じ間は、一度止まれば残りの刻みでも動かない。
        detached.LastStep = stepIndex;
    }

    TrailCell TrailField::ReadCell(VegetationChunkCoord coord, uint32_t index) const noexcept
    {
        const auto it = m_Chunks.find(MakeChunkKey(coord));
        if (it != m_Chunks.end())
        {
            const Chunk& chunk = it->second;
            const auto entry = chunk.Offsets.find(index);
            if (entry != chunk.Offsets.end())
            {
                return chunk.Cells[entry->second];
            }
        }
        return InitialCell(coord, index);
    }

    TrailCell TrailField::Sample(float x, float z) const noexcept
    {
        if (!std::isfinite(x) || !std::isfinite(z))
        {
            return {};
        }
        const double size = m_Config.ChunkSizeMeters;
        const double chunkX = std::floor(x / size);
        const double chunkZ = std::floor(z / size);
        if (chunkX < INT32_MIN || chunkX > INT32_MAX || chunkZ < INT32_MIN || chunkZ > INT32_MAX)
        {
            return {};
        }
        // ごく小さい負の座標では、原点を引いた値が辺の長さまで丸まることがある。
        const auto cell = [this, size](double position, double origin)
        {
            const double index = std::floor((position - origin * size) / m_Config.CellSizeMeters);
            return static_cast<uint32_t>(std::clamp(index, 0.0, static_cast<double>(m_CellsPerSide - 1)));
        };
        const VegetationChunkCoord coord{static_cast<int32_t>(chunkX), static_cast<int32_t>(chunkZ)};
        return ReadCell(coord, cell(z, chunkZ) * m_CellsPerSide + cell(x, chunkX));
    }

    bool TrailField::CopyStrengths(VegetationChunkCoord coord, Container::VariableArray<float>& outCells) const noexcept
    {
        outCells.resize(m_CellsPerSide * m_CellsPerSide);
        for (uint32_t i = 0; i < outCells.size(); ++i)
        {
            outCells[i] = ReadCell(coord, i).Strength;
        }
        return true;
    }

    bool TrailField::CopyVisible(VegetationChunkCoord coord, Container::VariableArray<uint8_t>& outCells) const noexcept
    {
        outCells.resize(m_CellsPerSide * m_CellsPerSide);
        for (uint32_t i = 0; i < outCells.size(); ++i)
        {
            outCells[i] = ReadCell(coord, i).bVisible ? 1 : 0;
        }
        return true;
    }

    bool TrailField::DiffersFromBase(const TrailCell& cell) const noexcept
    {
        return !SameBits(cell.Strength, cell.BaseStrength) ||
               cell.bVisible != (cell.BaseStrength >= m_Config.ShowThreshold);
    }

    bool TrailField::HasDifference(VegetationChunkCoord coord) const noexcept
    {
        const auto it = m_Chunks.find(MakeChunkKey(coord));
        if (it == m_Chunks.end())
        {
            return false;
        }
        const auto& cells = it->second.Cells;
        return std::any_of(cells.begin(), cells.end(), [this](const TrailCell& cell)
        {
            return DiffersFromBase(cell);
        });
    }

    void TrailField::MarkChanged(VegetationChunkCoord coord) noexcept
    {
        m_Revisions[MakeChunkKey(coord)] = {coord, ++m_Revision};
    }

    uint64_t TrailField::GetRevision(VegetationChunkCoord coord) const noexcept
    {
        const auto it = m_Revisions.find(MakeChunkKey(coord));
        return it == m_Revisions.end() ? 0 : it->second.Value;
    }

    bool TrailField::CollectChanges(TrailChangeCursor& cursor,
                                    Container::VariableArray<VegetationChunkCoord>& outChunks) const noexcept
    {
        outChunks.clear();
        if (cursor.Generation != m_Generation)
        {
            cursor = {m_Generation, m_Revision};
            return true;
        }
        if (cursor.Revision != m_Revision)
        {
            for (const auto& [key, chunk] : m_Revisions)
            {
                if (chunk.Value > cursor.Revision)
                {
                    outChunks.push_back(chunk.Coord);
                }
            }
            std::sort(outChunks.begin(), outChunks.end(), CoordLess<VegetationChunkCoord>);
            cursor.Revision = m_Revision;
        }
        return false;
    }
} // namespace NorvesLib::Core::Vegetation
