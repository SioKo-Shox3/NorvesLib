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

        CellRange GetCells(const ProtectionBounds& bounds, double size)
        {
            return {size, CellCoordinate(bounds.MinX, size), CellCoordinate(bounds.MinZ, size),
                    CellCoordinate(bounds.MaxX, size), CellCoordinate(bounds.MaxZ, size)};
        }

        CellRange GetCells(const ProtectionBounds& bounds)
        {
            const double length = std::max(bounds.MaxX - bounds.MinX, bounds.MaxZ - bounds.MinZ);
            double size = MinCellSize;
            while (size < length)
            {
                size *= 2;
            }
            for (;;)
            {
                const CellRange cells = GetCells(bounds, size);
                // 長さの引き算で端数が消えた場合も、両端を含めて各軸 2 升以内に収める。
                if (static_cast<int64_t>(cells.MaxX) - cells.MinX <= 1 &&
                    static_cast<int64_t>(cells.MaxZ) - cells.MinZ <= 1)
                {
                    return cells;
                }
                size *= 2;
            }
        }

        // 優先度の高い組から順に調べ、どちらかの段階が効いた最初の組で止める。
        struct PriorityGroup
        {
            ProtectionSample Sample;

            void Include(const ProtectionRegion& region, float x, float z)
            {
                float& strongest = region.Stage == ProtectionStage::Freeze ? Sample.Freeze : Sample.NoTrail;
                strongest = std::max(strongest, EvaluateProtectionCoverage(region, x, z));
            }

            bool HasCoverage() const
            {
                return Sample.Freeze > 0 || Sample.NoTrail > 0;
            }
        };
    } // namespace

    void ProtectionRegionSet::IndexRegion(ProtectionRegionId id, const ProtectionRegion& region)
    {
        const auto cells = GetCells(GetProtectionBounds(region));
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
        const auto cells = GetCells(GetProtectionBounds(region));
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
        return CanAdd(region) ? AddValidated(region) : InvalidProtectionRegionId;
    }

    bool ProtectionRegionSet::CanAdd(const ProtectionRegion& region) const
    {
        return m_NextId != InvalidProtectionRegionId && ValidateProtectionRegion(region).Succeeded();
    }

    ProtectionRegionId ProtectionRegionSet::AddValidated(const ProtectionRegion& region)
    {
        const ProtectionRegionId id = m_NextId++;
        m_Regions.emplace(id, region);
        IndexRegion(id, region);
        return id;
    }

    bool ProtectionRegionSet::Update(ProtectionRegionId id, const ProtectionRegion& region)
    {
        if (!Find(id) || !ValidateProtectionRegion(region).Succeeded())
        {
            return false;
        }
        UpdateValidated(id, region);
        return true;
    }

    void ProtectionRegionSet::UpdateValidated(ProtectionRegionId id, const ProtectionRegion& region)
    {
        auto& current = m_Regions.at(id);
        UnindexRegion(id, current);
        current = region;
        IndexRegion(id, current);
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

        while (count != 0)
        {
            int32_t priority = INT32_MIN;
            for (size_t i = 0; i < count; ++i)
            {
                priority = std::max(priority, m_Regions.at(*cursors[i].Current).Priority);
            }

            // 同じ優先度の領域が別の段にもあるので、すべての段を調べてから値を返す。
            PriorityGroup group;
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
                    group.Include(region, x, z);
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

            if (group.HasCoverage())
            {
                return group.Sample;
            }
        }
        return {};
    }

    ProtectionBounds ProtectionRegionSet::GetSampleBounds(const ProtectionRegion& region)
    {
        const auto box = GetProtectionBounds(region);
        // 端が原点に近いと、端のすぐ外の float でも中心を引くと境界と同じ値に丸まる。
        // 中心からの距離を基準に、回転と距離計算の丸めが及ぶ範囲に外側の float がある端だけ広げる。
        const double scale = std::max({std::abs(box.MinX - region.CenterX), std::abs(box.MaxX - region.CenterX),
                                       std::abs(box.MinZ - region.CenterZ), std::abs(box.MaxZ - region.CenterZ)});
        const double margin = scale * 32 * std::numeric_limits<double>::epsilon();
        const auto expandUpper = [margin](double edge)
        {
            constexpr double limit = std::numeric_limits<float>::max();
            const float rounded = static_cast<float>(std::clamp(edge, -limit, limit));
            const float outside = rounded > edge ? rounded : std::nextafter(rounded, std::numeric_limits<float>::infinity());
            return outside <= edge + margin ? edge + margin : edge;
        };
        ProtectionBounds result{-expandUpper(-box.MinX), -expandUpper(-box.MinZ), expandUpper(box.MaxX), expandUpper(box.MaxZ)};
        if (result.MinX != box.MinX || result.MinZ != box.MinZ || result.MaxX != box.MaxX || result.MaxZ != box.MaxZ)
        {
            // Sample が領域を見つけるのは登録先の升目だけ。上端は次の升目に属する。
            const auto cells = GetCells(box);
            const auto clip = [size = cells.Size](double& low, double& high, int32_t first, int32_t last)
            {
                if (first != INT32_MIN)
                {
                    low = std::max(low, first * size);
                }
                if (last != INT32_MAX)
                {
                    const double end = (last + 1) * size;
                    high = std::min(high, std::nextafter(end, -std::numeric_limits<double>::infinity()));
                }
            };
            clip(result.MinX, result.MaxX, cells.MinX, cells.MaxX);
            clip(result.MinZ, result.MaxZ, cells.MinZ, cells.MaxZ);
        }
        return result;
    }

    ProtectionRegionSet::Candidates ProtectionRegionSet::CollectCandidates(const ProtectionBounds& bounds) const
    {
        Container::VariableArray<ProtectionRegionId> ids;
        for (const auto& [size, level] : m_Levels)
        {
            const auto cells = GetCells(bounds, size);
            const auto width = static_cast<uint64_t>(static_cast<int64_t>(cells.MaxX) - cells.MinX + 1);
            const auto height = static_cast<uint64_t>(static_cast<int64_t>(cells.MaxZ) - cells.MinZ + 1);
            // 両軸が 2 の 32 乗に達しても積があふれないように、割り算で升目の数を比べる。
            if (width <= level.Cells.size() / height)
            {
                cells.ForEach([&](uint64_t key)
                {
                    const auto it = level.Cells.find(key);
                    if (it != level.Cells.end())
                    {
                        ids.insert(ids.end(), it->second.begin(), it->second.end());
                    }
                });
            }
            else
            {
                for (const auto& [key, entries] : level.Cells)
                {
                    const auto x = static_cast<int32_t>(key >> 32);
                    const auto z = static_cast<int32_t>(key);
                    if (cells.MinX <= x && x <= cells.MaxX && cells.MinZ <= z && z <= cells.MaxZ)
                    {
                        ids.insert(ids.end(), entries.begin(), entries.end());
                    }
                }
            }
        }

        // 同じ領域が複数の升目にあるので、外接矩形を計算する前に重複を除く。
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        Candidates candidates;
        for (const auto id : ids)
        {
            const auto& region = m_Regions.at(id);
            const auto box = GetSampleBounds(region);
            if (box.MinX <= bounds.MaxX && box.MaxX >= bounds.MinX &&
                box.MinZ <= bounds.MaxZ && box.MaxZ >= bounds.MinZ)
            {
                candidates.push_back({&region, box});
            }
        }
        std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b)
        {
            return a.Region->Priority > b.Region->Priority;
        });
        return candidates;
    }

    ProtectionSample ProtectionRegionSet::SampleCandidates(const Candidates& candidates, float x, float z)
    {
        PriorityGroup group;
        int32_t priority = 0;
        for (const auto& candidate : candidates)
        {
            const auto& region = *candidate.Region;
            if (group.HasCoverage() && region.Priority != priority)
            {
                break;
            }
            const auto& box = candidate.Bounds;
            if (x < box.MinX || x > box.MaxX || z < box.MinZ || z > box.MaxZ)
            {
                continue;
            }
            priority = region.Priority;
            group.Include(region, x, z);
        }
        return group.Sample;
    }
} // namespace NorvesLib::Core::Vegetation
