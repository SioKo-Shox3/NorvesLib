#include "AI/Navigation/NavGridQueries.h"

#include "AI/Navigation/NavDynamicOverlay.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace NorvesLib::Modules::AI::NavGridQueries
{
    namespace
    {
        constexpr int64_t kMinCell = INT32_MIN;
        constexpr int64_t kMaxCell = INT32_MAX;
        constexpr uint32_t kMaxVisited = 1u << 20;
        // セル中心でない端点の丸めで線が角から僅かに外れる分。費用を数えるときだけ、この長さ（セル幅単位）以下を角とみなす。
        constexpr double kCornerCostToleranceCells = 0.01;
        constexpr double kInfinity = std::numeric_limits<double>::infinity();

        bool IsPassable(NavCellRef ref, NavCellCoord cell, const NavTraversal& traversal, const NavDynamicOverlay* overlay)
        {
            return traversal.IsCellPassable(ref) && !(overlay && overlay->IsBlocked(cell));
        }

        // 次の輪も含めた外側のセル中心までの、一軸方向の距離の下限。中心は GetCellCenter と同じ精度に丸める。
        double OuterAxisDistance(int64_t center, int64_t ring, double position, double origin, double cellSize)
        {
            double distance = kInfinity;
            if (center - ring >= kMinCell)
            {
                const float left = static_cast<float>(origin + (static_cast<double>(center - ring) + 0.5) * cellSize);
                distance = position - left;
            }
            if (center + ring <= kMaxCell)
            {
                const float right = static_cast<float>(origin + (static_cast<double>(center + ring) + 0.5) * cellSize);
                distance = (std::min)(distance, right - position);
            }
            return (std::max)(distance, 0.0);
        }

        // 指定した矩形と輪の四辺が重なるセルだけを列挙する。角は上下の辺に含める。
        template <typename Visitor>
        void VisitRing(NavCellCoord center, int64_t ring, int64_t minX, int64_t maxX,
                       int64_t minZ, int64_t maxZ, const Visitor& visit)
        {
            const int64_t left = center.X - ring;
            const int64_t right = center.X + ring;
            const int64_t top = center.Z - ring;
            const int64_t bottom = center.Z + ring;
            for (int64_t x = (std::max)(left, minX); x <= (std::min)(right, maxX); ++x)
            {
                if (top >= minZ && top <= maxZ)
                {
                    visit(x, top);
                }
                if (bottom >= minZ && bottom <= maxZ)
                {
                    visit(x, bottom);
                }
            }
            for (int64_t z = (std::max)(top + 1, minZ); z <= (std::min)(bottom - 1, maxZ); ++z)
            {
                if (left >= minX && left <= maxX)
                {
                    visit(left, z);
                }
                if (right >= minX && right <= maxX)
                {
                    visit(right, z);
                }
            }
        }

        bool IsFinite(const Math::Vector3& point)
        {
            return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
        }

        Math::Vector3 PointAt(const Math::Vector3& from, const Math::Vector3& to, double t)
        {
            return {static_cast<float>(std::lerp(static_cast<double>(from.x), static_cast<double>(to.x), t)),
                    static_cast<float>(std::lerp(static_cast<double>(from.y), static_cast<double>(to.y), t)),
                    static_cast<float>(std::lerp(static_cast<double>(from.z), static_cast<double>(to.z), t))};
        }

        // 属するセルの中心をセル幅単位で outCenter に求め、位置がそれを float に丸めた値と一致するかを返す。
        bool FindCellCenter(float position, double origin, double cellSize, double& outCenter)
        {
            outCenter = std::floor((static_cast<double>(position) - origin) / cellSize) + 0.5;
            return static_cast<float>(origin + outCenter * cellSize) == position;
        }

        // セル幅単位の位置。セル中心をワールド座標の float に丸めたときのずれを戻す。
        double CellPosition(float position, double origin, double cellSize)
        {
            double center;
            return FindCellCenter(position, origin, cellSize, center) ? center
                                                                     : (static_cast<double>(position) - origin) / cellSize;
        }

        // 原点からの差。セル中心は丸めのずれを戻し、それ以外は格子線上かどうかの判定が変わらないよう、割らずに返す。
        double OffsetFromOrigin(float position, double origin, double cellSize)
        {
            double center;
            return FindCellCenter(position, origin, cellSize, center) ? center * cellSize
                                                                     : static_cast<double>(position) - origin;
        }

        float CellHeight(NavCellRef ref)
        {
            return ref ? ref.Tile->Height[ref.Index] : std::numeric_limits<float>::quiet_NaN();
        }

        struct RayCells
        {
            const NavGrid& Grid;
            const NavTraversal& Traversal;
            const NavDynamicOverlay* Overlay;
            Core::Container::VariableArray<NavTileCoord>* TestedTiles;

            // 読み込みの有無も判定に影響するので、参照を引く前に記録する。
            void Record(NavCellCoord cell) const
            {
                if (TestedTiles)
                {
                    const auto coord = Grid.CellToTile(cell);
                    if (std::find(TestedTiles->begin(), TestedTiles->end(), coord) == TestedTiles->end())
                    {
                        TestedTiles->push_back(coord);
                    }
                }
            }

            NavCellRef Read(NavCellCoord cell) const
            {
                Record(cell);
                return Grid.FindCell(cell);
            }

            // 主軸の列内で線を挟む二つの中心を使う。動く障害物で地形の高さは変えない。
            float ColumnHeight(bool bAlongX, int32_t column, double across, uint16_t layer,
                               const NavCellCoord* fallback) const
            {
                const double first = std::floor(across - 0.5);
                const double u = across - 0.5 - first;
                double sum = 0.0;
                double weights = 0.0;
                for (int i = 0; i < 2; ++i)
                {
                    const double weight = i ? u : 1.0 - u;
                    if (weight == 0.0 || first + i < kMinCell || first + i > kMaxCell)
                    {
                        continue;
                    }
                    const auto row = static_cast<int32_t>(first + i);
                    const auto ref = Read({bAlongX ? column : row, bAlongX ? row : column, layer});
                    if (Traversal.IsCellPassable(ref) && std::isfinite(ref.Tile->Height[ref.Index]))
                    {
                        sum += weight * ref.Tile->Height[ref.Index];
                        weights += weight;
                    }
                }
                if (weights > 0.0)
                {
                    return static_cast<float>(sum / weights);
                }
                return fallback ? CellHeight(Read(*fallback)) : std::numeric_limits<float>::quiet_NaN();
            }
        };

        // 縦横の一歩は次の境界まで保留し、直角に続く二歩をまとめられるか調べる。
        struct CellSteps
        {
            const RayCells& Cells;
            const NavAgentProfile& Profile;
            uint64_t* OutStepCost;
            NavCellCoord Start;
            NavCellCoord Current;
            double LengthInCells = 0.0;
            double Exit = 0.0;
            double HitFraction = kInfinity;
            NavCellCoord HitCell{};

            uint64_t EntryExtra(NavCellCoord cell, NavCellRef ref) const
            {
                const uint64_t terrain = ref ? NavCellExtraPer128(Profile, ref.Tile->Flags[ref.Index], ref.Tile->GrassQ[ref.Index]) : 0;
                return terrain + (Cells.Overlay ? Cells.Overlay->GetCostExtraPer128(cell) : 0);
            }

            // 線が横切る途中のセルの割増や段差も、斜め一歩の長さに換算する。通行判定には使わない。
            uint64_t CostViaCurrent(float fromHeight, float toHeight, uint64_t toExtra) const
            {
                NavTraversal unlimited = Cells.Traversal;
                unlimited.MaxClimbGrade = unlimited.MaxDescentGrade = kInfinity;
                const double width = Cells.Grid.GetDesc().CellSize;
                const auto middle = Cells.Read(Current);
                const float height = CellHeight(middle);
                const auto first = EvaluateNavStep(unlimited, fromHeight, height, width, kNavCostOrthogonal,
                                                   EntryExtra(Current, middle));
                const auto second = EvaluateNavStep(unlimited, height, toHeight, width, kNavCostOrthogonal, toExtra);
                return (uint64_t{first.Cost} + second.Cost) * kNavCostDiagonal / (2 * kNavCostOrthogonal);
            }

            void Check(NavCellCoord next, double t, bool bIncludeMiddleCost = false)
            {
                const bool bDiagonal = Start.X != next.X && Start.Z != next.Z;
                const double width = Cells.Grid.GetDesc().CellSize;
                const float fromHeight = CellHeight(Cells.Read(Start));
                const auto to = Cells.Read(next);
                const float toHeight = CellHeight(to);
                const uint64_t extra = OutStepCost ? EntryExtra(next, to) : 0;
                const auto step = EvaluateNavStep(Cells.Traversal, fromHeight, toHeight,
                                                  bDiagonal ? width * std::numbers::sqrt2 : width,
                                                  bDiagonal ? kNavCostDiagonal : kNavCostOrthogonal, extra);
                if (OutStepCost && step.bPassable)
                {
                    // 角を通るときと、途中のセルをかすめる距離が許容範囲内のときは斜め一歩だけを数える。
                    uint64_t cost = step.Cost;
                    if (bIncludeMiddleCost)
                    {
                        cost = (std::max)(cost, CostViaCurrent(fromHeight, toHeight, extra));
                    }
                    *OutStepCost += cost;
                }
                if (!step.bPassable && t < HitFraction)
                {
                    HitFraction = t;
                    HitCell = Start;
                }
                Start = Current = next;
            }

            void Flush()
            {
                if (Start != Current)
                {
                    Check(Current, Exit);
                }
            }

            void Advance(NavCellCoord next, double t)
            {
                if (Current.X != next.X && Current.Z != next.Z)
                {
                    // 角を通るときは走査で両脇を確認済み。
                    Flush();
                    Check(next, t);
                    return;
                }
                if (Start.X != next.X && Start.Z != next.Z)
                {
                    // 線が通った側の脇は確認済み。反対側も動く障害物を含めて調べる。
                    const NavCellCoord other{Start.X == Current.X ? next.X : Start.X,
                                             Start.Z == Current.Z ? next.Z : Start.Z, Start.Layer};
                    if (IsPassable(Cells.Read(other), other, Cells.Traversal, Cells.Overlay))
                    {
                        const bool bIncludeMiddleCost = OutStepCost && (t - Exit) * LengthInCells > kCornerCostToleranceCells;
                        Check(next, Exit, bIncludeMiddleCost);
                        return;
                    }
                }
                // まとめられなければ一歩目だけを確定し、二歩目は保留して次の一歩とまとめられるか調べる。
                Flush();
                Current = next;
                Exit = t;
            }
        };

        // 境界までの割合を毎回整数座標から計算し、加算による角の判定誤差を避ける。
        double BoundaryFraction(int32_t cell, int step, double startOffset, double endOffset,
                                double delta, double cellSize)
        {
            if (step == 0 || (step > 0 && cell == kMaxCell) || (step < 0 && cell == kMinCell))
            {
                return kInfinity;
            }
            const double edge = static_cast<double>(cell) + (step > 0 ? 1.0 : 0.0);
            const double boundary = edge * cellSize;
            // 長い線分では終点の手前と奥で割合が同じ 1 に丸まるため、境界座標で終端を判定する。
            if ((step > 0 && boundary > endOffset) || (step < 0 && boundary < endOffset))
            {
                return kInfinity;
            }
            return std::clamp((boundary - startOffset) / delta, 0.0, 1.0);
        }
    } // namespace

    bool IsCellPassable(const NavGrid& grid, NavCellCoord cell, const NavTraversal& traversal,
                        const NavDynamicOverlay* overlay)
    {
        return IsPassable(grid.FindCell(cell), cell, traversal, overlay);
    }

    bool IsWalkable(const NavGrid& grid, const Math::Vector3& position, const NavAgentProfile& profile,
                    const NavDynamicOverlay* overlay, uint16_t layer)
    {
        return IsCellPassable(grid, grid.WorldToCell(position.x, position.z, layer),
                              NavTraversal(profile, grid.GetDesc().CellSize), overlay);
    }

    bool FindNearestWalkable(const NavGrid& grid, const Math::Vector3& position, const NavAgentProfile& profile,
                             float searchRadius, Math::Vector3& outPosition,
                             const NavDynamicOverlay* overlay, uint16_t layer)
    {
        if (grid.GetLoadedTileCount() == 0 || !std::isfinite(position.x) || !std::isfinite(position.z))
        {
            return false;
        }
        const NavGridDesc& desc = grid.GetDesc();
        const NavTraversal traversal(profile, desc.CellSize);
        if (traversal.ThresholdQ == kNavClearanceThresholdUnreachable)
        {
            return false;
        }
        const double limit = std::isfinite(searchRadius) && searchRadius > 0.0f ? searchRadius : 0.0;
        double bestSquared = limit * limit;
        const NavCellCoord center = grid.WorldToCell(position.x, position.z, layer);
        NavCellCoord bestCell;
        bool bFound = false;
        const auto visit = [&](int64_t x, int64_t z)
        {
            const NavCellCoord cell{static_cast<int32_t>(x), static_cast<int32_t>(z), layer};
            if (!IsCellPassable(grid, cell, traversal, overlay))
            {
                return;
            }
            const Math::Vector3 point = grid.GetCellCenter(cell);
            const double dx = static_cast<double>(point.x) - position.x;
            const double dz = static_cast<double>(point.z) - position.z;
            const double squared = dx * dx + dz * dz;
            if (squared < bestSquared || (squared == bestSquared && (!bFound || NavCoordLess{}(cell, bestCell))))
            {
                bFound = true;
                bestSquared = squared;
                bestCell = cell;
            }
        };

        visit(center.X, center.Z);
        for (int64_t ring = 1; ring <= kMaxCell - kMinCell;)
        {
            const double bound = (std::min)(OuterAxisDistance(center.X, ring, position.x, desc.OriginX, desc.CellSize),
                                            OuterAxisDistance(center.Z, ring, position.z, desc.OriginZ, desc.CellSize));
            if (bound * bound > bestSquared)
            {
                break;
            }
            // 近傍ではタイル一覧を走査するより、四辺を直接引く方が安い。
            constexpr int64_t kDirectRings = 8;
            if (ring <= kDirectRings)
            {
                VisitRing(center, ring, kMinCell, kMaxCell, kMinCell, kMaxCell, visit);
                ++ring;
                continue;
            }

            // 広域検索では未読み込みの区間を列挙せず、タイルに届く次の輪まで飛ばす。
            int64_t nextRing = kMaxCell - kMinCell + 1;
            const int64_t width = desc.TileCells;
            for (uint32_t i = 0; i < grid.GetLoadedTileCount(); ++i)
            {
                const NavTileCoord coord = grid.GetLoadedTile(i)->Coord;
                if (coord.Layer != layer)
                {
                    continue;
                }
                const int64_t x = coord.X * width;
                const int64_t z = coord.Z * width;
                const int64_t minX = (std::max)(x, kMinCell);
                const int64_t maxX = (std::min)(x + width - 1, kMaxCell);
                const int64_t minZ = (std::max)(z, kMinCell);
                const int64_t maxZ = (std::min)(z + width - 1, kMaxCell);
                if (minX > maxX || minZ > maxZ)
                {
                    continue;
                }
                const int64_t first = (std::max)({minX - center.X, center.X - maxX, minZ - center.Z, center.Z - maxZ});
                const int64_t last = (std::max)({center.X - minX, maxX - center.X, center.Z - minZ, maxZ - center.Z});
                if (ring >= first && ring <= last)
                {
                    VisitRing(center, ring, minX, maxX, minZ, maxZ, visit);
                }
                if (ring < last)
                {
                    nextRing = (std::min)(nextRing, (std::max)(first, ring + 1));
                }
            }
            ring = nextRing;
        }
        if (bFound)
        {
            outPosition = grid.GetCellCenter(bestCell);
        }
        return bFound;
    }

    static NavRaycastResult TraceCells(const Math::Vector3& from, const Math::Vector3& to,
                                       CellSteps& steps, NavCellCoord endCell,
                                       uint64_t* outCostExtraPer128, double& hitFraction)
    {
        const auto& ray = steps.Cells;
        const auto& traversal = ray.Traversal;
        const NavCellCoord startCell = steps.Start;
        const auto* overlay = ray.Overlay;
        const uint16_t layer = startCell.Layer;
        hitFraction = 0.0;
        NavCellCoord cell = startCell;
        const NavGridDesc& desc = ray.Grid.GetDesc();
        if (!IsFinite(from) || !IsFinite(to) || !traversal.bFiniteRadius ||
            !std::isfinite(desc.OriginX) || !std::isfinite(desc.OriginZ))
        {
            return {true, 0.0f, cell, from};
        }

        if (traversal.ThresholdQ == kNavClearanceThresholdUnreachable)
        {
            return {true, 0.0f, cell, from};
        }
        hitFraction = kInfinity;
        NavRaycastResult result{false, 1.0f, endCell, to};
        // 傾きを調べるときは、隣り合う中心を結ぶ斜めの線が探索の一歩と同じく角を通るように、中心の丸めを戻す。
        const auto offset = [&](float position, double origin)
        {
            return traversal.bNeedsHeight ? OffsetFromOrigin(position, origin, desc.CellSize)
                                          : static_cast<double>(position) - origin;
        };
        const double startX = offset(from.x, desc.OriginX);
        const double startZ = offset(from.z, desc.OriginZ);
        const double endX = offset(to.x, desc.OriginX);
        const double endZ = offset(to.z, desc.OriginZ);
        const bool bOnX = cell.X > kMinCell && startX == static_cast<double>(cell.X) * desc.CellSize;
        const bool bOnZ = cell.Z > kMinCell && startZ == static_cast<double>(cell.Z) * desc.CellSize;
        // 始点が格子線や角にある場合、最初に調べるセルはこの矩形に収まる。
        const NavCellCoord startMin{startCell.X - bOnX, startCell.Z - bOnZ, layer};
        bool bCheckingStart = true;
        uint32_t visited = 0;
        const auto hit = [&](NavCellCoord candidate, double t)
        {
            ray.Record(candidate);
            if (visited++ < kMaxVisited &&
                IsCellPassable(ray.Grid, candidate, traversal, candidate == startCell ? nullptr : overlay))
            {
                // 各軸を一方向に進むので、再訪し得るのは始点で既に調べたセルだけ。
                if (outCostExtraPer128 && candidate != startCell &&
                    (bCheckingStart || candidate.X < startMin.X || candidate.X > startCell.X ||
                     candidate.Z < startMin.Z || candidate.Z > startCell.Z))
                {
                    *outCostExtraPer128 += overlay->GetCostExtraPer128(candidate);
                }
                return false;
            }
            hitFraction = t;
            result = {true, static_cast<float>(t), candidate, PointAt(from, to, t)};
            return true;
        };

        const double dx = traversal.bNeedsHeight ? endX - startX : static_cast<double>(to.x) - from.x;
        const double dz = traversal.bNeedsHeight ? endZ - startZ : static_cast<double>(to.z) - from.z;
        if (hit(cell, 0.0))
        {
            return result;
        }
        if ((bOnX && hit({cell.X - 1, cell.Z, layer}, 0.0)) ||
            (bOnZ && hit({cell.X, cell.Z - 1, layer}, 0.0)) ||
            (bOnX && bOnZ && hit({cell.X - 1, cell.Z - 1, layer}, 0.0)))
        {
            return result;
        }

        if (dx == 0.0 && dz == 0.0)
        {
            return result;
        }

        if (steps.OutStepCost && traversal.bNeedsHeight && startCell.X != endCell.X && startCell.Z != endCell.Z)
        {
            steps.LengthInCells = std::hypot(dx, dz) / desc.CellSize;
        }
        bCheckingStart = false;
        const int stepX = (dx > 0.0) - (dx < 0.0);
        const int stepZ = (dz > 0.0) - (dz < 0.0);
        for (;;)
        {
            const double tMaxX = BoundaryFraction(cell.X, stepX, startX, endX, dx, desc.CellSize);
            const double tMaxZ = BoundaryFraction(cell.Z, stepZ, startZ, endZ, dz, desc.CellSize);
            const double t = (std::min)(tMaxX, tMaxZ);
            if (t > 1.0)
            {
                break;
            }
            if (tMaxX == tMaxZ)
            {
                if (hit({cell.X + stepX, cell.Z, layer}, t) || hit({cell.X, cell.Z + stepZ, layer}, t))
                {
                    break;
                }
            }
            if (tMaxX == t)
            {
                cell.X += stepX;
            }
            if (tMaxZ == t)
            {
                cell.Z += stepZ;
            }
            // 格子線に沿う線分は、進むたびに反対側の列または行にも触れる。
            if (hit(cell, t) || (stepX == 0 && bOnX && hit({cell.X - 1, cell.Z, layer}, t)) ||
                (stepZ == 0 && bOnZ && hit({cell.X, cell.Z - 1, layer}, t)))
            {
                break;
            }
            if (traversal.bNeedsHeight && steps.Current != endCell)
            {
                // 終点が角の場合、一方の軸だけ終点の先のセルに触れることがある。
                steps.Advance({steps.Current.X == endCell.X ? endCell.X : cell.X,
                               steps.Current.Z == endCell.Z ? endCell.Z : cell.Z, layer}, t);
            }
        }
        steps.Flush();
        return result;
    }

    static NavRaycastResult RaycastImpl(const NavGrid& grid, const Math::Vector3& from, const Math::Vector3& to,
                                        const NavAgentProfile& profile, const NavDynamicOverlay* overlay, uint16_t layer,
                                        Core::Container::VariableArray<NavTileCoord>* outTestedTiles,
                                        uint64_t* outCostExtraPer128, uint64_t* outStepCost)
    {
        const auto& desc = grid.GetDesc();
        const NavTraversal traversal(profile, desc.CellSize);
        const RayCells ray{grid, traversal, overlay, outTestedTiles};
        const auto first = grid.WorldToCell(from.x, from.z, layer);
        const auto last = grid.WorldToCell(to.x, to.z, layer);
        if (outStepCost)
        {
            *outStepCost = 0;
        }
        CellSteps steps{ray, profile, outStepCost, first, first};
        double cellHit;
        auto result = TraceCells(from, to, steps, last, outCostExtraPer128, cellHit);
        if (!traversal.bNeedsHeight || cellHit == 0.0 || first == last)
        {
            return result;
        }

        double nearest = cellHit;
        if (steps.HitFraction < nearest)
        {
            nearest = steps.HitFraction;
            result = {true, static_cast<float>(nearest), steps.HitCell, PointAt(from, to, nearest)};
        }

        // 両端を含む列の中心まで同じ直線を延ばし、主軸に沿って一列ずつ進む。
        const double x = CellPosition(from.x, desc.OriginX, desc.CellSize);
        const double z = CellPosition(from.z, desc.OriginZ, desc.CellSize);
        const double dx = CellPosition(to.x, desc.OriginX, desc.CellSize) - x;
        const double dz = CellPosition(to.z, desc.OriginZ, desc.CellSize) - z;
        const bool bAlongX = std::abs(dx) >= std::abs(dz);
        const int64_t begin = bAlongX ? first.X : first.Z;
        const int64_t end = bAlongX ? last.X : last.Z;
        if (begin == end)
        {
            return result;
        }
        const int direction = end > begin ? 1 : -1;
        const double delta = bAlongX ? dx : dz;
        const double slope = (bAlongX ? dz : dx) / delta;
        const double length = std::hypot(1.0, slope);
        const auto offset = [&](int64_t column)
        {
            return column + 0.5 - (bAlongX ? x : z);
        };
        const auto heightAt = [&](int64_t column)
        {
            const double across = (bAlongX ? z : x) + offset(column) * slope;
            return ray.ColumnHeight(bAlongX, static_cast<int32_t>(column), across, layer,
                                    column == begin ? &first : column == end ? &last : nullptr);
        };
        // タイルを記録するときは、傾きで当たった後もセルの当たりまで読み進める。
        float height = 0.0f;
        uint32_t visited = 0;
        for (int64_t column = begin; column != end; column += direction)
        {
            const double start = (std::max)(0.0, offset(column) / delta);
            if (start >= cellHit || (!outTestedTiles && start >= nearest))
            {
                break;
            }
            const auto hit = [&]()
            {
                const auto point = PointAt(from, to, start);
                result = {true, static_cast<float>(start), grid.WorldToCell(point.x, point.z, layer), point};
                nearest = start;
            };
            if (visited++ == kMaxVisited)
            {
                if (start < nearest)
                {
                    hit();
                }
                break;
            }
            const double finish = offset(column + direction) / delta;
            if (finish > cellHit)
            {
                break;
            }
            if (column == begin)
            {
                height = heightAt(begin);
            }
            const float nextHeight = heightAt(column + direction);
            if (outTestedTiles)
            {
                // 補間に使うセルに加え、区間の終わりが属するタイルも記録する。
                const auto point = PointAt(from, to, finish);
                ray.Record(grid.WorldToCell(point.x, point.z, layer));
            }
            const auto step = EvaluateNavStep(traversal, height, nextHeight, length * desc.CellSize, 0, 0);
            if (!step.bPassable && start < nearest)
            {
                hit();
            }
            height = nextHeight;
        }
        return result;
    }

    NavRaycastResult Raycast(const NavGrid& grid, const Math::Vector3& from, const Math::Vector3& to,
                             const NavAgentProfile& profile, const NavDynamicOverlay* overlay, uint16_t layer,
                             uint64_t* outStepCost)
    {
        return RaycastImpl(grid, from, to, profile, overlay, layer, nullptr, nullptr, outStepCost);
    }

    NavRaycastResult Raycast(const NavGrid& grid, const Math::Vector3& from, const Math::Vector3& to,
                             const NavAgentProfile& profile, Core::Container::VariableArray<NavTileCoord>& outTestedTiles,
                             const NavDynamicOverlay* overlay, uint16_t layer)
    {
        return RaycastImpl(grid, from, to, profile, overlay, layer, &outTestedTiles, nullptr, nullptr);
    }

    NavRaycastResult Raycast(const NavGrid& grid, const Math::Vector3& from, const Math::Vector3& to,
                             const NavAgentProfile& profile, const NavDynamicOverlay& overlay,
                             uint64_t& outCostExtraPer128, uint16_t layer, uint64_t* outStepCost)
    {
        outCostExtraPer128 = 0;
        return RaycastImpl(grid, from, to, profile, &overlay, layer, nullptr, &outCostExtraPer128, outStepCost);
    }

    uint32_t SampleCost(const NavGrid& grid, const Math::Vector3& position, const NavAgentProfile& profile,
                        const NavDynamicOverlay* overlay, uint16_t layer)
    {
        const NavCellCoord cell = grid.WorldToCell(position.x, position.z, layer);
        const NavCellRef ref = grid.FindCell(cell);
        if (!IsPassable(ref, cell, NavTraversal(profile, grid.GetDesc().CellSize), overlay))
        {
            return kNavCostImpassable;
        }
        const uint32_t terrain = NavCellExtraPer128(profile, ref.Tile->Flags[ref.Index], ref.Tile->GrassQ[ref.Index]);
        const uint32_t dynamic = overlay ? overlay->GetCostExtraPer128(cell) : 0;
        return NavStepCost(false, terrain + (std::min)(dynamic, UINT32_MAX - terrain));
    }
} // namespace NorvesLib::Modules::AI::NavGridQueries
