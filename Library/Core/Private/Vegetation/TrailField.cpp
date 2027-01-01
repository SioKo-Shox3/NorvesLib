#include "Vegetation/TrailField.h"

#include "SimulationChunk.h"
#include "Logging/LogMacros.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace NorvesLib::Core::Vegetation
{
    using Simulation::Compact;
    using Simulation::CoordLess;
    using Simulation::MakeChunkKey;
    using Simulation::SameBits;

    namespace
    {
        constexpr float StrengthLimit = 1.0f;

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
        if (!m_Chunks.empty() || !std::isfinite(config.ChunkSizeMeters) || config.ChunkSizeMeters <= 0 ||
            !std::isfinite(config.CellSizeMeters) || config.CellSizeMeters <= 0 ||
            !std::isfinite(config.RecoveryDays) || config.RecoveryDays <= 0 ||
            !std::isfinite(config.PersistenceMultiplier) || config.PersistenceMultiplier < 1 ||
            !(config.DailyLimit > 0 && config.DailyLimit <= 1) ||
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
            for (Base& base : m_Bases)
            {
                BuildCoverage(base);
            }
        }
        m_Revisions.clear();
        ++m_Generation;
        return true;
    }

    bool TrailField::Reset(uint64_t stepIndex) noexcept
    {
        m_Active.clear();
        m_Chunks.clear();
        m_Revisions.clear();
        m_Today.clear();
        m_StepIndex = stepIndex;
        m_StepDays = 0;
        ++m_Generation;
        return true;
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
        Base removed = std::move(*it);
        m_Bases.erase(it);
        RefreshBase(removed);
        return true;
    }

    void TrailField::BuildCoverage(Base& base) const noexcept
    {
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
                    if (SameBits(cell.Strength, cell.BaseStrength))
                    {
                        cell = initial;
                        bChanged = true;
                    }
                    else
                    {
                        cell.BaseStrength = initial.BaseStrength;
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
                m_Active.insert(&chunk);
            }
        }
    }

    bool TrailField::AddSegment(TrailWalkerId walker, const TrailSegment& segment) noexcept
    {
        if (!std::isfinite(segment.StartX) || !std::isfinite(segment.StartZ) ||
            !std::isfinite(segment.EndX) || !std::isfinite(segment.EndZ) ||
            !std::isfinite(segment.Strength) || segment.Strength <= 0 ||
            !(segment.WidthMeters >= 0 && segment.WidthMeters <= TrailMaxSegmentWidthMeters))
        {
            return false;
        }

        Stroke line{segment.StartX, segment.StartZ, segment.EndX, segment.EndZ, segment.WidthMeters * 0.5};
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
            return false;
        }

        const double size = m_Config.CellSizeMeters;
        const double radius = line.Radius;
        const double low = (std::min)(line.U0, (std::min)(line.V0, line.V1));
        const double high = (std::max)(line.U1, (std::max)(line.V0, line.V1));
        const double lower = INT32_MIN * static_cast<double>(m_Config.ChunkSizeMeters);
        const double upper = -lower;
        if (low < lower || high >= upper || low - radius < lower - size || high + radius > upper + size)
        {
            return false;
        }

        // 世界全体で升目に番号を振る。傾きの絶対値は 1 以下なので、各列で線の近くだけ調べればよい。
        const auto cell = [size](double position)
        {
            return static_cast<int64_t>(std::floor(position / size));
        };
        const auto visit = [&](bool bCheckOnly)
        {
            const int64_t side = m_CellsPerSide;
            const int64_t first = INT32_MIN * side;
            const int64_t last = INT32_MAX * side + side - 1;
            const auto end = cell(line.U1 + radius);
            for (auto u = cell(line.U0 - radius); u <= end; ++u)
            {
                const double start = static_cast<double>(u) * size;
                const double t = du == 0 ? 0 : std::clamp((start + size * 0.5 - line.U0) / du, 0.0, 1.0);
                const double center = line.V0 + dv * t;
                // 中心から線までの距離と、中心を通らない線が升目を横切る場合の両方を含める。
                const double reach = (std::max)(size, 2 * radius);
                const auto lastV = cell(center + reach);
                for (auto v = cell(center - reach); v <= lastV; ++v)
                {
                    if (!line.Covers(start, static_cast<double>(v) * size, size))
                    {
                        continue;
                    }
                    if (bCheckOnly)
                    {
                        if (u < first || u > last || v < first || v > last)
                        {
                            return false;
                        }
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
                    Deposit(walker, coord, static_cast<uint32_t>(index), segment.Strength);
                }
            }
            return true;
        };
        // 幅が世界の端に届くときだけ、範囲外の升目がないことを足す前に確かめる。
        if ((low - radius <= lower || high + radius >= upper) && !visit(true))
        {
            return false;
        }
        return visit(false);
    }

    void TrailField::SetStrength(TrailCell& cell, float strength) const noexcept
    {
        cell.Strength = strength;
        cell.bVisible = strength >= m_Config.ShowThreshold || (cell.bVisible && strength > m_Config.HideThreshold);
    }

    void TrailField::Deposit(TrailWalkerId walker, VegetationChunkCoord coord, uint32_t index, float strength) noexcept
    {
        TrailCell cell = ReadCell(coord, index);
        if (cell.Strength >= StrengthLimit)
        {
            return;
        }
        const auto key = MakeChunkKey(coord);
        float& used = m_Today[walker][key][index];
        const float remaining = m_Config.DailyLimit - used;
        if (remaining <= 0)
        {
            return;
        }
        const float amount = (std::min)(strength, remaining);
        // 残りを使い切ったら、引いて足すときの丸めで端数が復活しないよう上限を直接入れる。
        used = amount == remaining ? m_Config.DailyLimit : (std::min)(m_Config.DailyLimit, used + amount);
        const float next = (std::min)(StrengthLimit, cell.Strength + amount * (1 - cell.Strength / StrengthLimit));
        if (SameBits(next, cell.Strength))
        {
            return;
        }
        SetStrength(cell, next);
        Chunk& chunk = m_Chunks[key];
        chunk.Coord = coord;
        const auto [it, inserted] = chunk.Offsets.try_emplace(index, chunk.Cells.size());
        if (inserted)
        {
            chunk.Cells.push_back(cell);
        }
        else
        {
            chunk.Cells[it->second] = cell;
        }
        m_Active.insert(&chunk);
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
        for (size_t i = 0; i < chunk.Cells.size(); ++i)
        {
            TrailCell& cell = chunk.Cells[i];
            const float target = (std::min)(cell.BaseStrength, StrengthLimit);
            const float delta = target - cell.Strength;
            const float next = std::abs(delta) <= m_Config.SettleThreshold
                ? target : cell.Strength + delta * chunk.Coefficients.Get(i);
            if (!SameBits(next, cell.Strength))
            {
                SetStrength(cell, next);
                bChanged = true;
            }
        }
        return bChanged;
    }

    void TrailField::OnWorldSimulationStep(WorldSimulationPhase phase, const WorldSimulationStep& step) noexcept
    {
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
        if (m_StepDays != step.StepDays)
        {
            m_StepDays = step.StepDays;
            for (auto& [key, chunk] : m_Chunks)
            {
                chunk.CoefficientCount = 0;
                m_Active.insert(&chunk);
            }
        }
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
            m_Today.clear();
        }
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
            return !SameBits(cell.Strength, cell.BaseStrength) ||
                   cell.bVisible != (cell.BaseStrength >= m_Config.ShowThreshold);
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
