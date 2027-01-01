// 置いた領域と地形を管理し、位置ごとの保護の強さと地図の版を返す。
#include "Vegetation/ProtectionMap.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace NorvesLib::Core::Vegetation
{
    ProtectionRegionId ProtectionMap::AddRegion(const ProtectionRegion& region)
    {
        const ProtectionRegionId id = m_Regions.Add(region);
        if (id != InvalidProtectionRegionId)
        {
            AdvanceRevision();
        }
        return id;
    }

    bool ProtectionMap::UpdateRegion(ProtectionRegionId id, const ProtectionRegion& region)
    {
        const auto* current = m_Regions.Find(id);
        if (current == nullptr)
        {
            return false;
        }
        if (*current == region)
        {
            return true;
        }
        if (!m_Regions.Update(id, region))
        {
            return false;
        }
        AdvanceRevision();
        return true;
    }

    bool ProtectionMap::RemoveRegion(ProtectionRegionId id)
    {
        if (!m_Regions.Remove(id))
        {
            return false;
        }
        AdvanceRevision();
        return true;
    }

    void ProtectionMap::ClearRegions()
    {
        if (m_Regions.GetCount() != 0)
        {
            m_Regions.Clear();
            AdvanceRevision();
        }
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
        if (Container::IsNull(terrain) || m_NextTerrainId == InvalidProtectionTerrainId)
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
        if (m_Terrains.erase(id) == 0)
        {
            return false;
        }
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
            result.Freeze = std::max({result.Freeze, sample.Freeze, terrain.FreezeGrid.Sample(x, z)});
            result.NoTrail = std::max(result.NoTrail, sample.NoTrail);
        }
        return result;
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
