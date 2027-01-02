#include "AI/Navigation/NavRegionLabeling.h"

#include "AI/Navigation/NavTile.h"

#include <algorithm>
#include <limits>

namespace NorvesLib::Modules::AI
{
    namespace
    {
        using Core::Container::VariableArray;

        // 行優先で起点を選び、上下左右にたどれるセルに同じ番号を振る。
        bool LabelRegions(const NavTile& tile, bool bDirectionalSlope,
                          VariableArray<uint16_t>& regions, uint16_t& regionCount)
        {
            regions.assign(tile.GetCellCount(), 0);
            regionCount = 0;
            VariableArray<uint32_t> stack;
            const auto enqueue = [&](uint32_t i)
            {
                if (regions[i] == 0 && !IsNavCellBlocked(tile.Flags[i], bDirectionalSlope))
                {
                    regions[i] = regionCount;
                    stack.push_back(i);
                }
            };
            const uint32_t width = tile.TileCells;
            const uint32_t count = tile.GetCellCount();
            for (uint32_t seed = 0; seed < count; ++seed)
            {
                if (regions[seed] != 0 || IsNavCellBlocked(tile.Flags[seed], bDirectionalSlope))
                {
                    continue;
                }
                if (regionCount == (std::numeric_limits<uint16_t>::max)())
                {
                    return false;
                }
                ++regionCount;
                enqueue(seed);
                while (!stack.empty())
                {
                    const uint32_t i = stack.back();
                    stack.pop_back();
                    const uint32_t x = i % width;
                    if (x > 0)
                    {
                        enqueue(i - 1);
                    }
                    if (x + 1 < width)
                    {
                        enqueue(i + 1);
                    }
                    if (i >= width)
                    {
                        enqueue(i - width);
                    }
                    if (i + width < count)
                    {
                        enqueue(i + width);
                    }
                }
            }
            return true;
        }
    } // namespace

    bool LabelNavRegions(NavTile& tile)
    {
        return LabelRegions(tile, false, tile.Region, tile.RegionCount);
    }

    bool LabelDirectionalRegions(NavTile& tile)
    {
        if (std::none_of(tile.Flags.begin(), tile.Flags.end(), [](uint8_t flags)
        {
            return HasNavFlag(flags, ENavCellFlags::DirectionalSlope);
        }))
        {
            tile.DirectionalRegion.clear();
            tile.DirectionalRegionCount = 0;
            return true;
        }
        return LabelRegions(tile, true, tile.DirectionalRegion, tile.DirectionalRegionCount);
    }
} // namespace NorvesLib::Modules::AI
