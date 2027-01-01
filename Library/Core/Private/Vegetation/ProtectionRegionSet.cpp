// 領域の追加・更新・削除に合わせて升目を更新し、読み取り時には該当する升目だけを優先度順にたどる。
#include "Vegetation/ProtectionRegionSet.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace NorvesLib::Core::Vegetation
{
    namespace
    {
        constexpr double MinCellSize = 4.0;

        int32_t CellCoordinate(double value, double size)
        {
            const double cell = std::floor(value / size);
            return static_cast<int32_t>(std::clamp(cell, static_cast<double>(INT32_MIN), static_cast<double>(INT32_MAX)));
        }

        uint64_t CellKey(int32_t x, int32_t z)
        {
            return (static_cast<uint64_t>(static_cast<uint32_t>(x)) << 32) | static_cast<uint32_t>(z);
        }

        struct CellRange
        {
            double Size;
            int32_t MinX, MinZ, MaxX, MaxZ;

            template<typename Visitor>
            void ForEach(Visitor visit) const
            {
                // 最大の升目を通過した直後もカウンタがあふれないようにする。
                for (int64_t z = MinZ; z <= MaxZ; ++z)
                {
                    for (int64_t x = MinX; x <= MaxX; ++x)
                    {
                        visit(CellKey(static_cast<int32_t>(x), static_cast<int32_t>(z)));
                    }
                }
            }
        };

        CellRange GetCells(const ProtectionRegion& region)
        {
            const auto bounds = GetProtectionBounds(region);
            const double length = std::max(bounds.MaxX - bounds.MinX, bounds.MaxZ - bounds.MinZ);
            double size = MinCellSize;
            while (size < length)
            {
                size *= 2;
            }
            for (;;)
            {
                const CellRange cells{size, CellCoordinate(bounds.MinX, size), CellCoordinate(bounds.MinZ, size),
                                      CellCoordinate(bounds.MaxX, size), CellCoordinate(bounds.MaxZ, size)};
                // 長さの引き算で端数が消えた場合も、両端を含めて各軸 2 升以内に収める。
                if (static_cast<int64_t>(cells.MaxX) - cells.MinX <= 1 &&
                    static_cast<int64_t>(cells.MaxZ) - cells.MinZ <= 1)
                {
                    return cells;
                }
                size *= 2;
            }
        }
    } // namespace

    void ProtectionRegionSet::IndexRegion(ProtectionRegionId id, const ProtectionRegion& region)
    {
        const auto cells = GetCells(region);
        auto& level = m_Levels[cells.Size];
        ++level.RegionCount;
        cells.ForEach([&](uint64_t key)
        {
            // 升目の中を優先度の高い順に保つと、問い合わせのたびに領域を並べ直さずに済む。
            auto& ids = level.Cells[key];
            const auto position = std::upper_bound(ids.begin(), ids.end(), region.Priority,
                [this](int32_t priority, ProtectionRegionId other)
                {
                    return priority > m_Regions.at(other).Priority;
                });
            ids.insert(position, id);
        });
    }

    void ProtectionRegionSet::UnindexRegion(ProtectionRegionId id, const ProtectionRegion& region)
    {
        const auto cells = GetCells(region);
        auto& level = m_Levels.at(cells.Size);
        if (--level.RegionCount == 0)
        {
            m_Levels.erase(cells.Size);
            return;
        }
        cells.ForEach([&](uint64_t key)
        {
            auto& ids = level.Cells.at(key);
            ids.erase(std::find(ids.begin(), ids.end(), id));
            if (ids.empty())
            {
                level.Cells.erase(key);
            }
        });
    }

    ProtectionRegionId ProtectionRegionSet::Add(const ProtectionRegion& region)
    {
        if (m_NextId == InvalidProtectionRegionId || !ValidateProtectionRegion(region).Succeeded())
        {
            return InvalidProtectionRegionId;
        }
        const ProtectionRegionId id = m_NextId++;
        m_Regions.emplace(id, region);
        IndexRegion(id, region);
        return id;
    }

    bool ProtectionRegionSet::Update(ProtectionRegionId id, const ProtectionRegion& region)
    {
        const auto it = m_Regions.find(id);
        if (it == m_Regions.end() || !ValidateProtectionRegion(region).Succeeded())
        {
            return false;
        }
        UnindexRegion(id, it->second);
        it->second = region;
        IndexRegion(id, it->second);
        return true;
    }

    bool ProtectionRegionSet::Remove(ProtectionRegionId id)
    {
        const auto it = m_Regions.find(id);
        if (it == m_Regions.end())
        {
            return false;
        }
        UnindexRegion(id, it->second);
        m_Regions.erase(it);
        return true;
    }

    void ProtectionRegionSet::Clear()
    {
        m_Levels.clear();
        m_Regions.clear();
    }

    const ProtectionRegion* ProtectionRegionSet::Find(ProtectionRegionId id) const
    {
        const auto it = m_Regions.find(id);
        return it == m_Regions.end() ? nullptr : &it->second;
    }

    size_t ProtectionRegionSet::GetCount() const
    {
        return m_Regions.size();
    }

    ProtectionSample ProtectionRegionSet::Sample(float x, float z) const
    {
        if (!std::isfinite(x) || !std::isfinite(z))
        {
            return {};
        }

        // 各段で点を含む升目の読み取り位置だけを持つ。回転とぼかしを含む幅も float の最大値の
        // 8 倍未満なので、4 m から 2 倍ずつ広げても段数はこの範囲に収まる。
        struct Cursor
        {
            const ProtectionRegionId* Current;
            const ProtectionRegionId* End;
        };
        Cursor cursors[std::numeric_limits<float>::max_exponent + 3];
        size_t count = 0;
        for (const auto& [size, level] : m_Levels)
        {
            const auto key = CellKey(CellCoordinate(x, size), CellCoordinate(z, size));
            const auto it = level.Cells.find(key);
            if (it != level.Cells.end())
            {
                const auto& ids = it->second;
                cursors[count++] = {ids.data(), ids.data() + ids.size()};
            }
        }

        double freeze = 0;
        double noTrail = 0;
        double remaining = 1;
        bool bFullyFrozen = true;
        while (count != 0 && remaining > 0)
        {
            int32_t priority = INT32_MIN;
            for (size_t i = 0; i < count; ++i)
            {
                priority = std::max(priority, m_Regions.at(*cursors[i].Current).Priority);
            }

            double f = 0;
            double n = 0;
            for (size_t i = 0; i < count;)
            {
                auto& cursor = cursors[i];
                while (cursor.Current != cursor.End)
                {
                    const auto& region = m_Regions.at(*cursor.Current);
                    if (region.Priority != priority)
                    {
                        break;
                    }
                    double& strongest = region.Stage == ProtectionStage::Freeze ? f : n;
                    strongest = std::max(strongest, static_cast<double>(EvaluateProtectionCoverage(region, x, z)));
                    ++cursor.Current;
                }
                if (cursor.Current == cursor.End)
                {
                    cursor = cursors[--count];
                }
                else
                {
                    ++i;
                }
            }

            freeze += remaining * f;
            noTrail += remaining * n;
            remaining *= 1 - std::max(f, n);
            bFullyFrozen = bFullyFrozen && f >= n;
        }
        // どの組でも配分をすべて凍結に使い切った場合は、積み重ねた丸め誤差を残さない。
        if (bFullyFrozen && remaining == 0)
        {
            freeze = 1;
        }
        return {static_cast<float>(std::clamp(freeze, 0.0, 1.0)),
                static_cast<float>(std::clamp(noTrail, 0.0, 1.0))};
    }
} // namespace NorvesLib::Core::Vegetation
