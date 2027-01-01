// 置いた領域と地形を管理し、位置ごとの保護の強さと地図の版を返す。
#include "Vegetation/ProtectionMap.h"

#include "Logging/LogMacros.h"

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
    } // namespace

    bool ProtectionMap::RegisterObserver(IProtectionMapObserver* observer)
    {
        if (!observer || std::find(m_Observers.begin(), m_Observers.end(), observer) != m_Observers.end())
        {
            return false;
        }
        m_Observers.push_back(observer);
        return true;
    }

    bool ProtectionMap::UnregisterObserver(IProtectionMapObserver* observer)
    {
        const auto it = std::find(m_Observers.begin(), m_Observers.end(), observer);
        if (it == m_Observers.end())
        {
            return false;
        }
        m_Observers.erase(it);
        return true;
    }

    bool ProtectionMap::NotifyBeforeChange(const ProtectionBounds& bounds)
    {
        for (auto* observer : m_Observers)
        {
            if (!observer->OnBeforeProtectionChange(bounds))
            {
                NORVES_LOG_ERROR("ProtectionMap", "PROTECTION_CHANGE_REJECTED 通知先が変更を断ったため保護を変更しません。");
                return false;
            }
        }
        return true;
    }

    bool ProtectionMap::NotifyRegionChange(const ProtectionRegion& region)
    {
        return m_Observers.empty() || NotifyBeforeChange(ProtectionRegionSet::GetSampleBounds(region));
    }

    ProtectionRegionId ProtectionMap::AddRegion(const ProtectionRegion& region)
    {
        if (!m_Regions.CanAdd(region) || !NotifyRegionChange(region))
        {
            return InvalidProtectionRegionId;
        }
        const auto id = m_Regions.AddValidated(region);
        AdvanceRevision();
        return id;
    }

    bool ProtectionMap::UpdateRegion(ProtectionRegionId id, const ProtectionRegion& region)
    {
        const auto* current = m_Regions.Find(id);
        if (!current)
        {
            return false;
        }
        if (*current == region)
        {
            return true;
        }
        if (!ValidateProtectionRegion(region).Succeeded())
        {
            return false;
        }
        if (!NotifyRegionChange(*current) || !NotifyRegionChange(region))
        {
            return false;
        }
        m_Regions.UpdateValidated(id, region);
        AdvanceRevision();
        return true;
    }

    bool ProtectionMap::RemoveRegion(ProtectionRegionId id)
    {
        if (!m_Observers.empty())
        {
            const auto* current = m_Regions.Find(id);
            if (!current || !NotifyRegionChange(*current))
            {
                return false;
            }
        }
        if (!m_Regions.Remove(id))
        {
            return false;
        }
        AdvanceRevision();
        return true;
    }

    bool ProtectionMap::ClearRegions()
    {
        if (m_Regions.GetCount() == 0)
        {
            return true;
        }
        if (!NotifyBeforeChange(EntireMap))
        {
            return false;
        }
        m_Regions.Clear();
        AdvanceRevision();
        return true;
    }

    const ProtectionRegion* ProtectionMap::FindRegion(ProtectionRegionId id) const
    {
        return m_Regions.Find(id);
    }

    size_t ProtectionMap::GetRegionCount() const
    {
        return m_Regions.GetCount();
    }

    ProtectionTerrainId ProtectionMap::AttachTerrain(Container::TSharedPtr<const ProtectionTerrainData> terrain)
    {
        if (Container::IsNull(terrain) || m_NextTerrainId == InvalidProtectionTerrainId ||
            !NotifyBeforeChange(EntireMap))
        {
            return InvalidProtectionTerrainId;
        }
        const ProtectionTerrainId id = m_NextTerrainId++;
        m_Terrains.emplace(id, std::move(terrain));
        AdvanceRevision();
        return id;
    }

    bool ProtectionMap::DetachTerrain(ProtectionTerrainId id)
    {
        const auto it = m_Terrains.find(id);
        if (it == m_Terrains.end() || !NotifyBeforeChange(EntireMap))
        {
            return false;
        }
        m_Terrains.erase(it);
        AdvanceRevision();
        return true;
    }

    ProtectionSample ProtectionMap::Sample(float x, float z) const
    {
        if (!std::isfinite(x) || !std::isfinite(z))
        {
            return {};
        }
        ProtectionSample result = m_Regions.Sample(x, z);
        for (const auto& entry : m_Terrains)
        {
            const auto& terrain = *entry.second;
            const ProtectionSample sample = terrain.Regions.Sample(x, z);
            Merge(result, sample, terrain.FreezeGrid.Sample(x, z));
        }
        return result;
    }

    bool ProtectionMap::SampleGrid(double originX, double originZ, double cellSize, uint32_t columns, uint32_t rows,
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
        const auto placed = m_Regions.CollectCandidates(bounds);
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
