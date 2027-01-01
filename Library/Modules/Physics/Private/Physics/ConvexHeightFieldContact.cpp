#include "Physics/ConvexHeightFieldContact.h"

#include "Rendering/Terrain/TerrainHeightField.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace NorvesLib::Modules::Physics
{
    namespace
    {
        namespace Terrain = Core::Rendering::Terrain;

        struct Double3
        {
            double x, y, z;
        };

        struct DeepestContact
        {
            Double3 Point = {};
            Double3 FaceNormal = {};
            double Depth = -1.0;
            bool bOnBoundary = false;
        };

        struct CellRange
        {
            uint32_t Begin;
            uint32_t End;
        };

        // 升目の両端を頂点と同じ式で比較し、境界に触れる両側の升目を含める。
        template<typename Coordinate>
        CellRange FindCells(uint32_t count, const Coordinate& coordinate, double minimum, double maximum)
        {
            const auto firstCell = [count](const auto& skip)
            {
                uint32_t begin = 0;
                uint32_t end = count;
                while (begin < end)
                {
                    const uint32_t mid = begin + (end - begin) / 2u;
                    if (skip(mid))
                    {
                        begin = mid + 1u;
                    }
                    else
                    {
                        end = mid;
                    }
                }
                return begin;
            };
            const uint32_t begin = firstCell([&](uint32_t i)
            {
                return coordinate(i + 1u) < minimum;
            });
            const uint32_t end = firstCell([&](uint32_t i)
            {
                return coordinate(i) <= maximum;
            });
            return {begin, end};
        }

        double CrossXZ(const Double3& a, const Double3& b, const Double3& point)
        {
            return (b.x - a.x) * (point.z - a.z) - (b.z - a.z) * (point.x - a.x);
        }

        bool ClipVerticalLine(const Math::ConvexHull& hull, const Double3& vertex, double& outBottom)
        {
            double bottom = -std::numeric_limits<double>::infinity();
            double top = std::numeric_limits<double>::infinity();
            for (uint32_t i = 0; i < hull.GetPlaneCount(); ++i)
            {
                const Math::Plane& plane = hull.GetPlane(i);
                const Math::Vector3& normal = plane.Normal;
                // 内側は normal.y * y <= offset。下向きの面が下限、上向きの面が上限を決める。
                const double offset = plane.Distance - (normal.x * vertex.x + normal.z * vertex.z);
                if (normal.y < 0.0f)
                {
                    bottom = std::max(bottom, offset / normal.y);
                }
                else if (normal.y > 0.0f)
                {
                    top = std::min(top, offset / normal.y);
                }
                else if (offset < 0.0)
                {
                    return false;
                }
                if (bottom > top)
                {
                    return false;
                }
            }
            outBottom = bottom;
            return std::isfinite(bottom);
        }

        void ConsiderTriangle(const Math::ConvexHull& hull, const Double3* points,
            const Double3 (&vertices)[3], DeepestContact& best)
        {
            const Double3& a = vertices[0];
            const Double3 u = {vertices[1].x - a.x, vertices[1].y - a.y, vertices[1].z - a.z};
            const Double3 v = {vertices[2].x - a.x, vertices[2].y - a.y, vertices[2].z - a.z};
            const Double3 cross = {u.y * v.z - u.z * v.y, u.z * v.x - u.x * v.z, u.x * v.y - u.y * v.x};
            const double length = std::hypot(cross.x, cross.y, cross.z);
            if (!(cross.y > 0.0) || !std::isfinite(length))
            {
                return;
            }
            const Double3 normal = {cross.x / length, cross.y / length, cross.z / length};
            const auto depth = [&](const Double3& p)
            {
                return (a.x - p.x) * normal.x + (a.y - p.y) * normal.y + (a.z - p.z) * normal.z;
            };

            // 深さは座標の一次式なので、柱で切っても凸包の頂点での最大値を越えない。
            const uint32_t count = hull.GetVertexCount();
            double upperBound = depth(points[0]);
            for (uint32_t i = 1; i < count; ++i)
            {
                upperBound = std::max(upperBound, depth(points[i]));
            }
            if (upperBound < 0.0 || upperBound <= best.Depth)
            {
                return;
            }

            const double edgeScale = std::max({std::abs(u.x), std::abs(u.z), std::abs(v.x), std::abs(v.z)});
            const double vertexScale = std::max({1.0, std::abs(a.x), std::abs(a.z), std::abs(vertices[1].x),
                std::abs(vertices[1].z), std::abs(vertices[2].x), std::abs(vertices[2].z)});
            const auto consider = [&](const Double3& p)
            {
                const double penetration = depth(p);
                if (penetration < 0.0 || penetration <= best.Depth)
                {
                    return;
                }

                // 上向きの巻き順では XZ の外積は -cross.y で、各辺の内側は負になる。
                const double coordinateScale = std::max({vertexScale, std::abs(p.x), std::abs(p.z)});
                const double tolerance = cross.y * 1e-10
                    + 32.0 * std::numeric_limits<double>::epsilon() * coordinateScale * edgeScale;
                bool bOnBoundary = false;
                for (int edge = 0; edge < 3; ++edge)
                {
                    const double side = CrossXZ(vertices[edge], vertices[(edge + 1) % 3], p);
                    if (side > tolerance)
                    {
                        return;
                    }
                    bOnBoundary = bOnBoundary || std::abs(side) <= tolerance;
                }
                best = {p, normal, penetration, bOnBoundary};
            };

            for (uint32_t i = 0; i < count; ++i)
            {
                consider(points[i]);
            }
            if (best.Depth >= upperBound)
            {
                return;
            }

            // 頂点同士を結ぶ線分はすべて凸包の中にあり、全組に稜線も含まれる。
            // 側面の内外に分かれた組を調べれば、稜線の表がなくても最深点を取りこぼさない。
            for (int edge = 0; edge < 3; ++edge)
            {
                double sides[Math::ConvexHull::MaxVertexCount];
                uint32_t inside[Math::ConvexHull::MaxVertexCount];
                uint32_t outside[Math::ConvexHull::MaxVertexCount];
                uint32_t insideCount = 0;
                uint32_t outsideCount = 0;
                for (uint32_t i = 0; i < count; ++i)
                {
                    sides[i] = CrossXZ(vertices[edge], vertices[(edge + 1) % 3], points[i]);
                    if (sides[i] < 0.0)
                    {
                        inside[insideCount++] = i;
                    }
                    else if (sides[i] > 0.0)
                    {
                        outside[outsideCount++] = i;
                    }
                }
                for (uint32_t i = 0; i < insideCount; ++i)
                {
                    const uint32_t start = inside[i];
                    const Double3& p = points[start];
                    for (uint32_t j = 0; j < outsideCount; ++j)
                    {
                        const uint32_t end = outside[j];
                        const Double3& q = points[end];
                        const double t = sides[start] / (sides[start] - sides[end]);
                        consider({p.x + (q.x - p.x) * t, p.y + (q.y - p.y) * t, p.z + (q.z - p.z) * t});
                    }
                }
            }

            // 柱の側面が交わる鉛直線上では、凸包に含まれる最下点が最も深い。
            for (const Double3& vertex : vertices)
            {
                double bottom;
                if (ClipVerticalLine(hull, vertex, bottom))
                {
                    consider({vertex.x, bottom, vertex.z});
                }
            }
        }
    } // namespace

    bool ComputeConvexHeightFieldContact(const Terrain::TerrainHeightField& heightField,
        const Math::Vector3& fieldOrigin, const Terrain::TerrainTileResidency* residency,
        const Terrain::TerrainHoleStates* holes, const Math::ConvexHull& hull, Math::GeometryContact& outContact)
    {
        if (!heightField.IsGrid() || !hull.IsValid())
        {
            return false;
        }

        if (holes && (holes->IsAllClosed() || !heightField.HasSurfaceHoles()))
        {
            holes = nullptr;
        }

        const Math::Vector3& center = hull.GetCenter();
        const Double3 offset = {static_cast<double>(fieldOrigin.x) - center.x,
            static_cast<double>(fieldOrigin.y) - center.y, static_cast<double>(fieldOrigin.z) - center.z};
        const Terrain::TerrainGridLayout grid = heightField.GetGridLayout();
        const auto xAt = [&](uint32_t column)
        {
            return grid.FirstX + column * grid.Spacing + offset.x;
        };
        const auto zAt = [&](uint32_t row)
        {
            return grid.FirstZ + row * grid.Spacing + offset.z;
        };

        Double3 points[Math::ConvexHull::MaxVertexCount];
        const Math::Vector3& first = hull.GetVertex(0);
        points[0] = {first.x, first.y, first.z};
        Double3 minimum = points[0];
        double maxX = minimum.x;
        double maxZ = minimum.z;
        for (uint32_t i = 1; i < hull.GetVertexCount(); ++i)
        {
            const Math::Vector3& p = hull.GetVertex(i);
            points[i] = {p.x, p.y, p.z};
            minimum.x = std::min(minimum.x, points[i].x);
            minimum.y = std::min(minimum.y, points[i].y);
            minimum.z = std::min(minimum.z, points[i].z);
            maxX = std::max(maxX, points[i].x);
            maxZ = std::max(maxZ, points[i].z);
        }

        Math::AABB bounds;
        if (!heightField.GetBounds(bounds) || bounds.Max.y + offset.y < minimum.y)
        {
            return false;
        }
        const CellRange columns = FindCells(grid.Columns - 1u, xAt, minimum.x, maxX);
        const CellRange rows = FindCells(grid.Rows - 1u, zAt, minimum.z, maxZ);
        if (columns.Begin == columns.End || rows.Begin == rows.End)
        {
            return false;
        }

        DeepestContact best;
        for (uint32_t row = rows.Begin; row < rows.End; ++row)
        {
            const double z0 = zAt(row);
            const double z1 = zAt(row + 1u);
            for (uint32_t column = columns.Begin; column < columns.End; ++column)
            {
                if ((residency && !residency->IsResident(heightField.GetCellTileId(column, row))) ||
                    (holes && heightField.IsOpenHoleCell(column, row, holes)))
                {
                    continue;
                }

                const double y00 = heightField.GetGridVertexHeight(column, row) + offset.y;
                const double y10 = heightField.GetGridVertexHeight(column + 1u, row) + offset.y;
                const double y01 = heightField.GetGridVertexHeight(column, row + 1u) + offset.y;
                const double y11 = heightField.GetGridVertexHeight(column + 1u, row + 1u) + offset.y;
                if (std::max({y00, y10, y01, y11}) < minimum.y)
                {
                    continue;
                }

                const double x0 = xAt(column);
                const double x1 = xAt(column + 1u);
                const Double3 v00 = {x0, y00, z0};
                const Double3 v10 = {x1, y10, z0};
                const Double3 v01 = {x0, y01, z1};
                const Double3 v11 = {x1, y11, z1};
                if (Terrain::UsesMainDiagonal(column, row))
                {
                    ConsiderTriangle(hull, points, {v00, v11, v10}, best);
                    ConsiderTriangle(hull, points, {v00, v01, v11}, best);
                }
                else
                {
                    ConsiderTriangle(hull, points, {v00, v01, v10}, best);
                    ConsiderTriangle(hull, points, {v10, v01, v11}, best);
                }
            }
        }
        if (best.Depth < 0.0)
        {
            return false;
        }

        // 接触点は面法線に沿って射影し、境界で返す法線だけを滑らかにする。
        const Double3& p = best.Point;
        const Double3& n = best.FaceNormal;
        outContact.Depth = static_cast<float>(best.Depth);
        outContact.Point = Math::Vector3(static_cast<float>(p.x + n.x * best.Depth + center.x),
            static_cast<float>(p.y + n.y * best.Depth + center.y),
            static_cast<float>(p.z + n.z * best.Depth + center.z));
        outContact.Normal = Math::Vector3(static_cast<float>(n.x),
            std::max(static_cast<float>(n.y), std::numeric_limits<float>::denorm_min()), static_cast<float>(n.z));
        if (best.bOnBoundary)
        {
            const Terrain::TerrainNormal smooth = heightField.SampleGroundNormal(static_cast<float>(p.x - offset.x),
                static_cast<float>(p.z - offset.z), Terrain::TerrainNormalKind::Smooth, holes);
            if (std::isfinite(smooth.X) && std::isfinite(smooth.Y) && std::isfinite(smooth.Z) && smooth.Y > 0.0f)
            {
                outContact.Normal = Math::Vector3(smooth.X, smooth.Y, smooth.Z);
            }
        }
        return true;
    }
} // namespace NorvesLib::Modules::Physics
