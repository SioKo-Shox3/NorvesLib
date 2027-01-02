#include "AI/Navigation/NavPathSmoothing.h"

#include "AI/Navigation/NavDynamicOverlay.h"
#include "AI/Navigation/NavGridQueries.h"

#include <numbers>

namespace NorvesLib::Modules::AI
{
    bool SmoothNavPath(const NavGrid& grid, Core::Container::Span<const NavCellCoord> cells, const NavAgentProfile& profile,
                       Core::Container::VariableArray<Math::Vector3>& outPoints, const NavDynamicOverlay* overlay)
    {
        outPoints.clear();
        if (cells.empty())
        {
            return false;
        }

        const double cellSize = grid.GetDesc().CellSize;
        const NavTraversal traversal(profile, grid.GetDesc().CellSize);
        const uint16_t layer = cells[0].Layer;
        const bool bCheckCost = overlay && !overlay->IsEmpty();
        size_t anchor = 0;
        outPoints.push_back(grid.GetCellCenter(cells[anchor]));
        while (anchor < cells.size() - 1)
        {
            const Math::Vector3 start = outPoints.back();
            size_t next = anchor + 1;
            Math::Vector3 lastVisible = grid.GetCellCenter(cells[next]);
            // 隣接する中心間も、短絡や端点の差し替えと同じ条件で確かめる。
            if (NavGridQueries::Raycast(grid, start, lastVisible, profile, overlay, layer).bHit)
            {
                outPoints.clear();
                return false;
            }

            uint64_t pathExtra = bCheckCost ? overlay->GetCostExtraPer128(cells[next]) : 0;
            uint64_t pathCost = 0;
            size_t costEnd = anchor;
            for (size_t j = anchor + 2; j < cells.size(); ++j)
            {
                const Math::Vector3 end = grid.GetCellCenter(cells[j]);
                if (bCheckCost)
                {
                    pathExtra += overlay->GetCostExtraPer128(cells[j]);
                }
                uint64_t shortcutExtra = 0;
                uint64_t shortcutCost = 0;
                const auto ray = bCheckCost
                    ? NavGridQueries::Raycast(grid, start, end, profile, *overlay, shortcutExtra, layer, &shortcutCost)
                    : NavGridQueries::Raycast(grid, start, end, profile, overlay, layer, &shortcutCost);
                if (ray.bHit || shortcutExtra > pathExtra)
                {
                    break;
                }
                if (traversal.bNeedsHeight)
                {
                    // 飛ばす区間が延びた分だけ元の列のコストを足す。両方から折り返しの割増だけを除く。
                    while (costEnd < j)
                    {
                        const auto a = cells[costEnd];
                        const auto b = cells[++costEnd];
                        const auto from = grid.FindCell(a);
                        const auto to = grid.FindCell(b);
                        if (!from || !to)
                        {
                            outPoints.clear();
                            return false;
                        }
                        const bool bDiagonal = a.X != b.X && a.Z != b.Z;
                        const uint64_t terrain = NavCellExtraPer128(profile, to.Tile->Flags[to.Index], to.Tile->GrassQ[to.Index]);
                        const uint32_t dynamic = bCheckCost ? overlay->GetCostExtraPer128(b) : 0;
                        const auto step = EvaluateNavStep(traversal, from.Tile->Height[from.Index], to.Tile->Height[to.Index],
                                                          bDiagonal ? cellSize * std::numbers::sqrt2 : cellSize,
                                                          bDiagonal ? kNavCostDiagonal : kNavCostOrthogonal, terrain + dynamic);
                        pathCost += step.Cost;
                    }
                    if (shortcutCost > pathCost)
                    {
                        break;
                    }
                }
                lastVisible = end;
                next = j;
            }
            outPoints.push_back(lastVisible);
            anchor = next;
        }
        return true;
    }
} // namespace NorvesLib::Modules::AI
