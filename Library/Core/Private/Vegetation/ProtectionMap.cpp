// 置いた領域と地形を管理し、位置ごとの保護の強さと地図の版を返す。
#include "Vegetation/ProtectionMap.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace NorvesLib::Core::Vegetation
{
    namespace
    {
        constexpr double Limit = std::numeric_limits<float>::max();
        constexpr ProtectionBounds EntireMap{-Limit, -Limit, Limit, Limit};

        float CellCenter(double origin, double cellSize, uint32_t index)
        {
            return static_cast<float>(origin + (index + 0.5) * cellSize);
        }

        bool Overlaps(const ProtectionStrengthGrid& grid, const ProtectionBounds& bounds)
        {
            return grid.Columns != 0 && grid.Rows != 0 &&
                   grid.Samples.size() == static_cast<uint64_t>(grid.Columns) * grid.Rows &&
                   std::isfinite(grid.Spacing) && grid.Spacing > 0 &&
                   grid.OriginX <= bounds.MaxX && grid.OriginX + (grid.Columns - 1) * grid.Spacing >= bounds.MinX &&
                   grid.OriginZ <= bounds.MaxZ && grid.OriginZ + (grid.Rows - 1) * grid.Spacing >= bounds.MinZ;
        }

        void Merge(ProtectionSample& result, const ProtectionSample& sample, float freeze)
        {
            result.Freeze = std::max({result.Freeze, sample.Freeze, freeze});
            result.NoTrail = std::max(result.NoTrail, sample.NoTrail);
        }

        void WriteCell(ProtectionPlane& plane, size_t index, size_t count, float value)
        {
            if (plane.Cells.empty())
            {
                if (index == 0)
                {
                    plane.Uniform = value;
                    return;
                }
                if (plane.Uniform == value)
                {
                    return;
                }
                // 一様な間は配列を持たず、初めて値が違った時点でそれまでの升目も埋める。
                plane.Cells.resize(count, plane.Uniform);
            }
            plane.Cells[index] = value;
        }
    }

    ProtectionRegionId ProtectionMap::AddRegion(const ProtectionRegion& region)
    {
        const auto id = m_Current.m_Placed.Add(region);
        if (id != InvalidProtectionRegionId)
        {
            AdvanceRevision();
        }
        return id;
    }

    bool ProtectionMap::UpdateRegion(ProtectionRegionId id, const ProtectionRegion& region)
    {
        const auto* current = FindRegion(id);
        if (current && *current == region)
        {
            return true;
        }
        if (!m_Current.m_Placed.Update(id, region))
        {
            return false;
        }
        AdvanceRevision();
        return true;
    }

    bool ProtectionMap::RemoveRegion(ProtectionRegionId id)
    {
        if (!m_Current.m_Placed.Remove(id))
        {
            return false;
        }
        AdvanceRevision();
        return true;
    }

    void ProtectionMap::ClearRegions()
    {
        if (GetRegionCount() != 0)
        {
            m_Current.m_Placed.Clear();
            AdvanceRevision();
        }
    }

    const ProtectionRegion* ProtectionMap::FindRegion(ProtectionRegionId id) const
    {
        return m_Current.m_Placed.Find(id);
    }

    size_t ProtectionMap::GetRegionCount() const
    {
        return m_Current.m_Placed.GetCount();
    }

    ProtectionTerrainId ProtectionMap::AttachTerrain(Container::TSharedPtr<const ProtectionTerrainData> terrain)
    {
        if (Container::IsNull(terrain) || m_NextTerrainId == InvalidProtectionTerrainId)
        {
            return InvalidProtectionTerrainId;
        }
        const ProtectionTerrainId id = m_NextTerrainId++;
        m_Current.m_Terrains.emplace(id, std::move(terrain));
        AdvanceRevision();
        return id;
    }

    bool ProtectionMap::DetachTerrain(ProtectionTerrainId id)
    {
        if (m_Current.m_Terrains.erase(id) == 0)
        {
            return false;
        }
        AdvanceRevision();
        return true;
    }

    ProtectionSnapshot ProtectionMap::CaptureSnapshot() const
    {
        return m_Current;
    }

    Container::VariableArray<ProtectionBounds> ProtectionSnapshot::GetStageBounds(ProtectionStage stage) const
    {
        Container::VariableArray<ProtectionBounds> bounds;
        const auto append = [stage, &bounds](const ProtectionRegionSet& regions)
        {
            for (const auto& [id, region] : regions.m_Regions)
            {
                if (region.Stage == stage)
                {
                    bounds.push_back(ProtectionRegionSet::GetSampleBounds(region));
                }
            }
        };
        append(m_Placed);
        for (const auto& entry : m_Terrains)
        {
            append(entry.second->Regions);
        }
        return bounds;
    }

    Container::VariableArray<ProtectionBounds> ProtectionSnapshot::GetChangedBounds(const ProtectionSnapshot& next) const
    {
        if (m_Terrains != next.m_Terrains)
        {
            return {EntireMap};
        }

        Container::VariableArray<ProtectionBounds> bounds;
        for (const auto& [id, region] : m_Placed.m_Regions)
        {
            const auto* updated = next.m_Placed.Find(id);
            if (!updated || *updated != region)
            {
                bounds.push_back(ProtectionRegionSet::GetSampleBounds(region));
                if (updated)
                {
                    bounds.push_back(ProtectionRegionSet::GetSampleBounds(*updated));
                }
            }
        }
        for (const auto& [id, region] : next.m_Placed.m_Regions)
        {
            if (!m_Placed.Find(id))
            {
                bounds.push_back(ProtectionRegionSet::GetSampleBounds(region));
            }
        }
        return bounds;
    }

    ProtectionSample ProtectionMap::Sample(float x, float z) const
    {
        return m_Current.Sample(x, z);
    }

    bool ProtectionMap::SampleGrid(double originX, double originZ, double cellSize, uint32_t columns, uint32_t rows,
                                   ProtectionGrid& out) const
    {
        return m_Current.SampleGrid(originX, originZ, cellSize, columns, rows, out);
    }

    ProtectionSample ProtectionSnapshot::Sample(float x, float z) const
    {
        if (!std::isfinite(x) || !std::isfinite(z))
        {
            return {};
        }
        ProtectionSample result = m_Placed.Sample(x, z);
        for (const auto& entry : m_Terrains)
        {
            const auto& terrain = *entry.second;
            const ProtectionSample sample = terrain.Regions.Sample(x, z);
            Merge(result, sample, terrain.FreezeGrid.Sample(x, z));
        }
        return result;
    }

    bool ProtectionSnapshot::SampleGrid(double originX, double originZ, double cellSize, uint32_t columns, uint32_t rows,
                                        ProtectionGrid& out) const
    {
        out = {};
        if (!std::isfinite(originX) || !std::isfinite(originZ) || !std::isfinite(cellSize) ||
            cellSize <= 0 || columns == 0 || rows == 0)
        {
            return false;
        }

        // float への丸めで中心が外へずれることがあるので、候補を探す両端も同じ式で求める。
        const ProtectionBounds bounds{CellCenter(originX, cellSize, 0), CellCenter(originZ, cellSize, 0),
                                      CellCenter(originX, cellSize, columns - 1), CellCenter(originZ, cellSize, rows - 1)};
        const auto placed = m_Placed.CollectCandidates(bounds);
        struct TerrainCandidates
        {
            ProtectionRegionSet::Candidates Regions;
            const ProtectionStrengthGrid* Grid;
        };
        Container::VariableArray<TerrainCandidates> terrains;
        for (const auto& entry : m_Terrains)
        {
            const auto& terrain = *entry.second;
            auto regions = terrain.Regions.CollectCandidates(bounds);
            const auto* grid = Overlaps(terrain.FreezeGrid, bounds) ? &terrain.FreezeGrid : nullptr;
            if (!regions.empty() || grid)
            {
                terrains.push_back({std::move(regions), grid});
            }
        }
        if (placed.empty() && terrains.empty())
        {
            return true;
        }

        const uint64_t count = static_cast<uint64_t>(columns) * rows;
        if (count > out.Freeze.Cells.max_size())
        {
            return false;
        }
        size_t index = 0;
        for (uint32_t j = 0; j < rows; ++j)
        {
            const float z = CellCenter(originZ, cellSize, j);
            for (uint32_t i = 0; i < columns; ++i, ++index)
            {
                const float x = CellCenter(originX, cellSize, i);
                auto result = ProtectionRegionSet::SampleCandidates(placed, x, z);
                for (const auto& terrain : terrains)
                {
                    const auto sample = ProtectionRegionSet::SampleCandidates(terrain.Regions, x, z);
                    Merge(result, sample, terrain.Grid ? terrain.Grid->Sample(x, z) : 0);
                }
                WriteCell(out.Freeze, index, static_cast<size_t>(count), result.Freeze);
                WriteCell(out.NoTrail, index, static_cast<size_t>(count), result.NoTrail);
            }
        }
        return true;
    }

    void ProtectionMap::AdvanceRevision()
    {
        if (m_Revision != UINT64_MAX)
        {
            ++m_Revision;
        }
    }

    uint64_t ProtectionMap::GetRevision() const
    {
        return m_Revision;
    }
} // namespace NorvesLib::Core::Vegetation
