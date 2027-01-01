// レベルのマーカーを近い順に、形状単位で頂点予算へ収める。
#include "Gameplay/Level/LevelMarkerDebugDraw.h"

#include "Component/ProtectionRegionComponent.h"
#include "Container/Span.h"
#include "Container/VariableArray.h"
#include "Gameplay/Level/AnimalSpawnPointComponent.h"
#include "Gameplay/Level/PoiMarkerComponent.h"
#include "Gameplay/Level/RestPointComponent.h"
#include "Gameplay/Level/ScentTrailComponent.h"
#include "Gameplay/Level/TerritoryMarkerComponent.h"
#include "Gameplay/World/EncounterZoneComponent.h"
#include "Math/GeometryTypes.h"
#include "Math/Vector4.h"
#include "Object/Entity.h"
#include "Object/ObjectCast.h"
#include "Object/World.h"
#include "Rendering/DebugDrawQueue.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace Game::LevelEdit
{
    namespace
    {
        namespace Core = NorvesLib::Core;
        namespace Vegetation = Core::Vegetation;
        namespace Math = NorvesLib::Math;
        namespace Level = NorvesLib::Modules::Gameplay::Level;
        namespace GameplayWorld = NorvesLib::Modules::Gameplay::World;
        using Core::Container::VariableArray;
        using Core::Rendering::DebugDrawQueue;
        using Math::Vector3;
        using Math::Vector4;

        constexpr uint32_t kCircleSegments = 16;
        constexpr uint32_t kCircleVertices = kCircleSegments * 2;
        constexpr uint32_t kCrossVertices = 6;
        constexpr uint32_t kSphereVertices = kCircleVertices * 3 + kCrossVertices;
        constexpr uint32_t kBoxVertices = 24 + kCrossVertices;
        constexpr uint32_t kCylinderVertices = kCircleVertices * 2 + 8 + kCrossVertices;
        constexpr uint32_t kRestVertices = 16;
        constexpr uint32_t kPoiVertices = 2 + kCrossVertices + kCircleVertices;
        constexpr uint32_t kSpawnVertices = kCircleVertices + 2;
        constexpr uint32_t kTrailSegmentsPerSpan = 8;
        constexpr uint32_t kTrailSpanVertices = kTrailSegmentsPerSpan * 2;

        enum class EMarkerKind : uint8_t
        {
            Territory,
            Rest,
            Poi,
            AnimalSpawn,
            Trail,
            ProtectionRegion
        };

        struct DrawCandidate
        {
            EMarkerKind Kind = EMarkerKind::Territory;
            GameplayWorld::EEncounterZoneShape Shape = GameplayWorld::EEncounterZoneShape::Sphere;
            Vector3 Position;
            Vector3 HalfExtents;
            float Radius = 0.0f;
            float HalfHeight = 0.0f;
            float ArrivalYaw = 0.0f;
            bool bFastTravel = false;
            uint64_t ObjectId = 0;
            double DistanceSquared = 0.0;
            uint32_t VertexCount = 0;
            VariableArray<Vector3> TrailPoints;
            Vegetation::ProtectionRegion Region;
        };

        float NonNegativeFinite(float value)
        {
            return std::isfinite(value) ? std::max(value, 0.0f) : 0.0f;
        }

        struct PointXZ
        {
            double X, Z;
        };

        // 局所 +Z が正の回転でワールド +X へ向く。距離の判定と描画で同じ変換を使う。
        struct RegionTransform
        {
            double X, Z, Cos, Sin;

            explicit RegionTransform(const Vegetation::ProtectionRegion& region)
                : X(region.CenterX), Z(region.CenterZ),
                  Cos(std::cos(double(region.Yaw))), Sin(std::sin(double(region.Yaw)))
            {
            }

            PointXZ ToWorld(double x, double z) const
            {
                return {X + (x * Cos + z * Sin), Z + (z * Cos - x * Sin)};
            }
        };

        Vegetation::ProtectionBounds GetDrawBounds(const Vegetation::ProtectionRegion& region)
        {
            const double x = region.CenterX;
            const double z = region.CenterZ;
            if (region.Shape != Vegetation::ProtectionShape::Polygon)
            {
                // 段階やぼかし幅に誤りがあっても、描ける輪郭の広さで距離を測る。
                Vegetation::ProtectionRegion outline;
                outline.Shape = region.Shape;
                outline.CenterX = region.CenterX;
                outline.CenterZ = region.CenterZ;
                outline.Yaw = region.Yaw;
                outline.Radius = region.Radius;
                outline.HalfExtentX = std::abs(region.HalfExtentX);
                outline.HalfExtentZ = std::abs(region.HalfExtentZ);
                outline.Falloff = NonNegativeFinite(region.Falloff);
                if (Vegetation::ValidateProtectionRegion(outline).Succeeded())
                {
                    return Vegetation::GetProtectionBounds(outline);
                }
                return {x, z, x, z};
            }

            // 描画のたびに全辺の交差を調べず、編集中でも有限な頂点だけで矩形を求める。
            const RegionTransform transform(region);
            const double limit = std::numeric_limits<double>::max();
            Vegetation::ProtectionBounds bounds{limit, limit, -limit, -limit};
            for (const auto& point : region.Points)
            {
                const auto p = transform.ToWorld(point.x, point.y);
                if (std::isfinite(p.X) && std::isfinite(p.Z))
                {
                    bounds.MinX = std::min(bounds.MinX, p.X);
                    bounds.MinZ = std::min(bounds.MinZ, p.Z);
                    bounds.MaxX = std::max(bounds.MaxX, p.X);
                    bounds.MaxZ = std::max(bounds.MaxZ, p.Z);
                }
            }
            if (bounds.MinX > bounds.MaxX)
            {
                return {x, z, x, z};
            }
            const double width = NonNegativeFinite(region.Falloff);
            return {bounds.MinX - width, bounds.MinZ - width, bounds.MaxX + width, bounds.MaxZ + width};
        }

        double RegionDistanceSquared(const Vegetation::ProtectionRegion& region, float height, const Vector3& camera)
        {
            const auto bounds = GetDrawBounds(region);
            const double dx = double(camera.x) - std::clamp(double(camera.x), bounds.MinX, bounds.MaxX);
            const double dz = double(camera.z) - std::clamp(double(camera.z), bounds.MinZ, bounds.MaxZ);
            const double dy = double(camera.y) - height;
            return dx * dx + dy * dy + dz * dz;
        }

        using RegionPoints = Core::Container::Span<const Math::Vector2>;

        double SignedAreaTwice(RegionPoints points)
        {
            double area = 0;
            for (size_t i = 1; i + 1 < points.size(); ++i)
            {
                const double ax = double(points[i].x) - points[0].x;
                const double az = double(points[i].y) - points[0].y;
                const double bx = double(points[i + 1].x) - points[0].x;
                const double bz = double(points[i + 1].y) - points[0].y;
                area += ax * bz - az * bx;
            }
            return area;
        }

        PointXZ OutwardNormal(const Math::Vector2& a, const Math::Vector2& b, double winding)
        {
            const double dx = double(b.x) - a.x;
            const double dz = double(b.y) - a.y;
            const double length = std::hypot(dx, dz);
            if (!(length > 0))
            {
                return {};
            }
            return {winding * dz / length, -winding * dx / length};
        }

        // 端点を対でため、形全体が予算に収まったときだけ同じ対をキューへ渡す。
        struct ProtectionLines
        {
            VariableArray<Vector3>& Vertices;
            float Height;
            size_t Budget;

            void Add(PointXZ a, PointXZ b) const
            {
                // 予算を超えた最初の線で追加を止める。辺数と分割数を掛けないのであふれない。
                constexpr double limit = std::numeric_limits<float>::max();
                if (Vertices.size() <= Budget && std::abs(a.X) <= limit && std::abs(a.Z) <= limit &&
                    std::abs(b.X) <= limit && std::abs(b.Z) <= limit)
                {
                    Vertices.emplace_back(float(a.X), Height, float(a.Z));
                    Vertices.emplace_back(float(b.X), Height, float(b.Z));
                }
            }

            // 円弧の両端には隣の線と同じ座標を使う。
            template<class Emit>
            static void ForEachArcSegment(PointXZ center, double radius, double angle, double sweep,
                                          uint32_t segments, PointXZ start, PointXZ end, Emit emit)
            {
                PointXZ previous = start;
                for (uint32_t i = 1; i < segments; ++i)
                {
                    const double t = angle + sweep * i / segments;
                    const PointXZ next{center.X + radius * std::cos(t), center.Z + radius * std::sin(t)};
                    emit(previous, next);
                    previous = next;
                }
                emit(previous, end);
            }

            void AddArc(PointXZ center, double radius, double angle, double sweep, uint32_t segments,
                        PointXZ start, PointXZ end) const
            {
                ForEachArcSegment(center, radius, angle, sweep, segments, start, end, [this](PointXZ a, PointXZ b)
                {
                    Add(a, b);
                });
            }

            void AddCircle(PointXZ center, double radius) const
            {
                const PointXZ start{center.X + radius, center.Z};
                AddArc(center, radius, 0, Math::Constants::TWO_PI, kCircleSegments, start, start);
            }
        };

        bool HasConcaveCorner(RegionPoints points, double winding)
        {
            for (size_t i = 0; i < points.size(); ++i)
            {
                const auto& a = points[i];
                const auto& b = points[(i + 1) % points.size()];
                const auto& c = points[(i + 2) % points.size()];
                const double cross = (double(b.x) - a.x) * (double(c.y) - b.y) -
                                     (double(b.y) - a.y) * (double(c.x) - b.x);
                if (winding * cross < 0)
                {
                    return true;
                }
            }
            return false;
        }

        // 外の縁の候補を始点から終点まで t = 0～1 で表す。
        struct LineInterval
        {
            double Begin = 0;
            double End = 1;

            // 座標が low から high の間にある部分だけを残す。
            bool ClipAxis(double origin, double delta, double low, double high)
            {
                if (delta == 0)
                {
                    return low <= origin && origin <= high;
                }
                const double a = (low - origin) / delta;
                const double b = (high - origin) / delta;
                Begin = std::max(Begin, std::min(a, b));
                End = std::min(End, std::max(a, b));
                return Begin < End;
            }
        };

        // 辺の近くにある範囲は、辺に沿った長方形と両端の円を合わせた凸の形になる。
        // どの部分と重なっても、最初に入る点から最後に出る点までが一つの区間になる。
        LineInterval CoveredInterval(PointXZ start, PointXZ delta, double lengthSquared,
                                     PointXZ a, PointXZ b, double radius)
        {
            const double dx = b.X - a.X;
            const double dz = b.Z - a.Z;
            const double edgeSquared = dx * dx + dz * dz;
            const double x = start.X - a.X;
            const double z = start.Z - a.Z;
            // 内積と外積で辺に沿う座標と垂直な座標を求める。どちらも辺の長さを掛けた値になる。
            const double limit = radius * std::sqrt(edgeSquared);
            LineInterval covered;
            if (edgeSquared == 0 ||
                !covered.ClipAxis(x * dx + z * dz, delta.X * dx + delta.Z * dz, 0, edgeSquared) ||
                !covered.ClipAxis(x * dz - z * dx, delta.X * dz - delta.Z * dx, -limit, limit))
            {
                covered = {1, 0};
            }

            // 円の中心から直線へ下ろした垂線の足を中心に、円内にある区間を求める。
            for (const PointXZ center : {a, b})
            {
                const double cx = center.X - start.X;
                const double cz = center.Z - start.Z;
                const double cross = cx * delta.Z - cz * delta.X;
                const double remaining = radius * radius * lengthSquared - cross * cross;
                if (remaining > 0)
                {
                    const double dot = cx * delta.X + cz * delta.Z;
                    const double half = std::sqrt(remaining);
                    const double begin = std::max(0.0, (dot - half) / lengthSquared);
                    const double end = std::min(1.0, (dot + half) / lengthSquared);
                    if (begin < end)
                    {
                        covered.Begin = std::min(covered.Begin, begin);
                        covered.End = std::max(covered.End, end);
                    }
                }
            }
            return covered;
        }

        struct FalloffScratch
        {
            VariableArray<Vegetation::ProtectionBounds> Bounds;
            VariableArray<LineInterval> Intervals;
        };

        struct FalloffClipper
        {
            RegionPoints Points;
            const RegionTransform& Transform;
            const ProtectionLines& Lines;
            FalloffScratch& Scratch;

            // 連続する辺を一つの矩形で囲み、候補から離れた辺をまとめて飛ばす。
            static constexpr size_t kGroupSize = 16;

            void BuildBounds() const
            {
                Scratch.Bounds.clear();
                for (size_t first = 0; first < Points.size(); first += kGroupSize)
                {
                    const auto& p = Points[first];
                    Vegetation::ProtectionBounds bounds{p.x, p.y, p.x, p.y};
                    const size_t end = std::min(first + kGroupSize, Points.size());
                    for (size_t i = first + 1; i <= end; ++i)
                    {
                        const auto& q = Points[i % Points.size()];
                        bounds.MinX = std::min(bounds.MinX, double(q.x));
                        bounds.MinZ = std::min(bounds.MinZ, double(q.y));
                        bounds.MaxX = std::max(bounds.MaxX, double(q.x));
                        bounds.MaxZ = std::max(bounds.MaxZ, double(q.y));
                    }
                    Scratch.Bounds.push_back(bounds);
                }
            }

            void Add(PointXZ a, PointXZ b, double radius, size_t source, size_t adjacent) const
            {
                const PointXZ delta{b.X - a.X, b.Z - a.Z};
                const double lengthSquared = delta.X * delta.X + delta.Z * delta.Z;
                if (Lines.Vertices.size() > Lines.Budget || !(lengthSquared > 0))
                {
                    return;
                }

                // 丸めで、ちょうどぼかし幅だけ離れた線まで消さないようにする。
                radius *= 1.0 - 1e-7;
                const double minX = std::min(a.X, b.X) - radius;
                const double minZ = std::min(a.Z, b.Z) - radius;
                const double maxX = std::max(a.X, b.X) + radius;
                const double maxZ = std::max(a.Z, b.Z) + radius;
                auto& intervals = Scratch.Intervals;
                intervals.clear();
                for (size_t group = 0; group < Scratch.Bounds.size(); ++group)
                {
                    const auto& bounds = Scratch.Bounds[group];
                    if (bounds.MaxX < minX || bounds.MinX > maxX || bounds.MaxZ < minZ || bounds.MinZ > maxZ)
                    {
                        continue;
                    }
                    const size_t first = group * kGroupSize;
                    const size_t end = std::min(first + kGroupSize, Points.size());
                    for (size_t i = first; i < end; ++i)
                    {
                        if (i == source || i == adjacent)
                        {
                            continue;
                        }
                        const auto& p = Points[i];
                        const auto& q = Points[(i + 1) % Points.size()];
                        if (std::max(p.x, q.x) < minX || std::min(p.x, q.x) > maxX ||
                            std::max(p.y, q.y) < minZ || std::min(p.y, q.y) > maxZ)
                        {
                            continue;
                        }
                        const auto interval = CoveredInterval(a, delta, lengthSquared,
                                                              {p.x, p.y}, {q.x, q.y}, radius);
                        if (interval.Begin == 0 && interval.End == 1)
                        {
                            return;
                        }
                        if (interval.Begin < interval.End)
                        {
                            intervals.push_back(interval);
                        }
                    }
                }

                // 辺に近い区間を始点順にたどり、どの区間にも含まれない部分だけを描く。
                std::sort(intervals.begin(), intervals.end(), [](LineInterval left, LineInterval right)
                {
                    return left.Begin < right.Begin;
                });
                const auto world = [&](double t)
                {
                    return Transform.ToWorld(a.X + delta.X * t, a.Z + delta.Z * t);
                };
                double cursor = 0;
                for (const auto& interval : intervals)
                {
                    if (cursor < interval.Begin)
                    {
                        Lines.Add(world(cursor), world(interval.Begin));
                        if (Lines.Vertices.size() > Lines.Budget)
                        {
                            return;
                        }
                    }
                    cursor = std::max(cursor, interval.End);
                }
                if (cursor < 1)
                {
                    Lines.Add(world(cursor), Transform.ToWorld(b.X, b.Z));
                }
            }
        };

        void BuildProtectionLines(const Vegetation::ProtectionRegion& region, float height, size_t budget,
                                  VariableArray<Vector3>& vertices, FalloffScratch& scratch)
        {
            vertices.clear();
            const ProtectionLines lines{vertices, height, budget};
            const double x = region.CenterX;
            const double z = region.CenterZ;
            constexpr double size = 0.4;
            if (region.Stage == Vegetation::ProtectionStage::NoTrail)
            {
                lines.Add({x - size, z - size}, {x + size, z + size});
                lines.Add({x - size, z + size}, {x + size, z - size});
            }
            else
            {
                lines.Add({x - size, z}, {x + size, z});
                lines.Add({x, z - size}, {x, z + size});
            }

            if (vertices.size() > budget)
            {
                return;
            }

            const double width = NonNegativeFinite(region.Falloff);
            if (region.Shape == Vegetation::ProtectionShape::Circle)
            {
                const double radius = NonNegativeFinite(region.Radius);
                if (radius > 0)
                {
                    lines.AddCircle({x, z}, radius);
                    if (width > 0)
                    {
                        lines.AddCircle({x, z}, radius + width);
                    }
                }
                return;
            }

            // 箱は四隅を頂点とする多角形として扱う。
            const float ex = region.HalfExtentX;
            const float ez = region.HalfExtentZ;
            const Math::Vector2 corners[] = {{-ex, -ez}, {ex, -ez}, {ex, ez}, {-ex, ez}};
            RegionPoints points;
            if (region.Shape == Vegetation::ProtectionShape::Box)
            {
                points = RegionPoints(corners);
            }
            else if (region.Shape == Vegetation::ProtectionShape::Polygon)
            {
                points = RegionPoints(region.Points);
            }
            if (points.size() < 2)
            {
                return;
            }

            const RegionTransform transform(region);
            const double area = width > 0 ? SignedAreaTwice(points) : 0;
            const double winding = area > 0 ? 1.0 : -1.0;
            const size_t count = points.size();
            const size_t edgeCount = count == 2 ? 1 : count;
            const bool bClip = region.Shape == Vegetation::ProtectionShape::Polygon &&
                std::isfinite(area) && area != 0 && std::isfinite(region.Yaw) && HasConcaveCorner(points, winding);
            const FalloffClipper clipper{points, transform, lines, scratch};
            if (bClip)
            {
                clipper.BuildBounds();
            }
            PointXZ previousNormal = OutwardNormal(points[count - 1], points[0], winding);
            for (size_t i = 0; i < edgeCount && vertices.size() <= budget; ++i)
            {
                const auto& a = points[i];
                const auto& b = points[(i + 1) % count];
                lines.Add(transform.ToWorld(a.x, a.y), transform.ToWorld(b.x, b.y));
                if (vertices.size() > budget || !std::isfinite(area) || area == 0)
                {
                    continue;
                }

                const PointXZ normal = OutwardNormal(a, b, winding);
                const auto offset = [&](const Math::Vector2& point, PointXZ direction)
                {
                    const double px = point.x + width * direction.X;
                    const double pz = point.y + width * direction.Z;
                    return bClip ? PointXZ{px, pz} : transform.ToWorld(px, pz);
                };
                const auto start = offset(a, normal);
                const auto end = offset(b, normal);
                if (bClip)
                {
                    // ずらした線は元の辺からちょうどぼかし幅だけ離れている。
                    clipper.Add(start, end, width, i, i);
                }
                else
                {
                    lines.Add(start, end);
                }

                // 出っ張った角だけ、前の辺からの回転角に沿って両端をつなぐ。
                const double cross = previousNormal.X * normal.Z - previousNormal.Z * normal.X;
                if (winding * cross > 0 && vertices.size() <= budget)
                {
                    constexpr uint32_t segments = kCircleSegments / 4;
                    const double dot = previousNormal.X * normal.X + previousNormal.Z * normal.Z;
                    const double sweep = std::atan2(cross, dot);
                    const double angle = std::atan2(previousNormal.Z, previousNormal.X);
                    const auto arcStart = offset(a, previousNormal);
                    if (bClip)
                    {
                        // 弦の中点は円弧より角に近い。そこまでの距離を使い、角を作る二辺は除く。
                        const double radius = width * std::cos(sweep / (2 * segments));
                        const size_t previous = i == 0 ? count - 1 : i - 1;
                        lines.ForEachArcSegment({a.x, a.y}, width, angle, sweep, segments, arcStart, start,
                            [&](PointXZ from, PointXZ to)
                            {
                                clipper.Add(from, to, radius, i, previous);
                            });
                    }
                    else
                    {
                        lines.AddArc(transform.ToWorld(a.x, a.y), width, angle - region.Yaw, sweep, segments,
                                     arcStart, start);
                    }
                }
                previousNormal = normal;
            }
        }

        double DistanceSquared(const Vector3& a, const Vector3& b)
        {
            const double x = double(a.x) - double(b.x);
            const double y = double(a.y) - double(b.y);
            const double z = double(a.z) - double(b.z);
            return x * x + y * y + z * z;
        }

        DrawCandidate MakeCandidate(EMarkerKind kind, const Core::Entity& entity,
                                    const Vector3& position, const Vector3& cameraPosition,
                                    uint32_t vertexCount)
        {
            DrawCandidate candidate;
            candidate.Kind = kind;
            candidate.Position = position;
            candidate.ObjectId = entity.GetObjectId();
            candidate.DistanceSquared = DistanceSquared(position, cameraPosition);
            candidate.VertexCount = vertexCount;
            return candidate;
        }

        void AddCandidate(DrawCandidate&& candidate, const LevelMarkerDebugDrawSettings& settings,
                          VariableArray<DrawCandidate>& candidates, LevelMarkerDebugDrawStats& stats)
        {
            const double maxDistance = double(settings.MaxDistance);
            if (std::isnan(maxDistance) || maxDistance < 0.0 || !std::isfinite(candidate.DistanceSquared) ||
                candidate.DistanceSquared > maxDistance * maxDistance)
            {
                ++stats.CulledByDistance;
                return;
            }
            candidates.push_back(std::move(candidate));
        }

        uint32_t TrailVertexCount(size_t pointCount)
        {
            // キュー全体にも入らない点数なら、乗算のあふれを避けて上限超過を表す。
            constexpr size_t maxFittingPoints =
                (DebugDrawQueue::kMaxDebugLineVertices + kTrailSpanVertices) /
                (kCrossVertices + kTrailSpanVertices);
            if (pointCount > maxFittingPoints)
            {
                return DebugDrawQueue::kMaxDebugLineVertices + 1;
            }
            return static_cast<uint32_t>(pointCount) * kCrossVertices +
                static_cast<uint32_t>(pointCount - 1) * kTrailSpanVertices;
        }

        void GatherLiveTrailPoints(const Level::ScentTrailComponent& trail,
                                   const VariableArray<Core::Entity*>& children,
                                   VariableArray<Vector3>& points)
        {
            VariableArray<float> intensities;
            trail.GatherPoints(points, intensities);

            // GatherPoints は破棄予約を見ないため、同じ子順で対応する点だけを詰め直す。
            size_t readIndex = 0;
            size_t writeIndex = 0;
            for (const Core::Entity* child : children)
            {
                if (child->GetComponent<Level::ScentTrailPointComponent>() == nullptr)
                {
                    continue;
                }
                if (!child->IsPendingDestroy())
                {
                    points[writeIndex++] = points[readIndex];
                }
                ++readIndex;
            }
            points.resize(writeIndex);
        }

        void CollectEntity(const Core::Entity& entity, const Vector3& cameraPosition,
                           const LevelMarkerDebugDrawSettings& settings,
                           VariableArray<DrawCandidate>& candidates, LevelMarkerDebugDrawStats& stats)
        {
            if (entity.IsPendingDestroy())
            {
                return;
            }

            const Vector3 position = entity.GetWorldTransform().position;
            const auto children = entity.GetChildEntities();
            if (settings.bDrawTerritories)
            {
                if (const auto* territory = entity.GetComponent<Level::TerritoryMarkerComponent>())
                {
                    DrawCandidate candidate = MakeCandidate(
                        EMarkerKind::Territory, entity, position, cameraPosition, kSphereVertices);
                    candidate.Radius = NonNegativeFinite(territory->getEngageRadius());
                    if (const auto* zone = entity.GetComponent<GameplayWorld::EncounterZoneComponent>())
                    {
                        candidate.Shape = zone->getShape();
                        switch (candidate.Shape)
                        {
                        case GameplayWorld::EEncounterZoneShape::Sphere:
                            candidate.Radius = NonNegativeFinite(zone->getRadius());
                            break;
                        case GameplayWorld::EEncounterZoneShape::Box:
                        {
                            const Vector3 extents = zone->getHalfExtents();
                            candidate.HalfExtents = Vector3(NonNegativeFinite(extents.x),
                                                            NonNegativeFinite(extents.y),
                                                            NonNegativeFinite(extents.z));
                            candidate.VertexCount = kBoxVertices;
                            break;
                        }
                        case GameplayWorld::EEncounterZoneShape::CylinderY:
                            candidate.Radius = NonNegativeFinite(zone->getRadius());
                            candidate.HalfHeight = NonNegativeFinite(zone->getHalfHeight());
                            candidate.VertexCount = kCylinderVertices;
                            break;
                        default:
                            candidate.Shape = GameplayWorld::EEncounterZoneShape::Sphere;
                            break;
                        }
                    }
                    AddCandidate(std::move(candidate), settings, candidates, stats);
                }
            }

            if (settings.bDrawPoints)
            {
                if (const auto* rest = entity.GetComponent<Level::RestPointComponent>())
                {
                    DrawCandidate candidate = MakeCandidate(
                        EMarkerKind::Rest, entity, position, cameraPosition, kRestVertices);
                    candidate.bFastTravel = rest->getbFastTravel();
                    const float yaw = rest->getArrivalYaw();
                    candidate.ArrivalYaw = std::isfinite(yaw) ? yaw : 0.0f;
                    AddCandidate(std::move(candidate), settings, candidates, stats);
                }
                if (const auto* poi = entity.GetComponent<Level::PoiMarkerComponent>())
                {
                    DrawCandidate candidate = MakeCandidate(
                        EMarkerKind::Poi, entity, position, cameraPosition, kPoiVertices);
                    candidate.Radius = NonNegativeFinite(poi->getDiscoverRadius());
                    AddCandidate(std::move(candidate), settings, candidates, stats);
                }
                if (const auto* spawn = entity.GetComponent<Level::AnimalSpawnPointComponent>())
                {
                    DrawCandidate candidate = MakeCandidate(
                        EMarkerKind::AnimalSpawn, entity, position, cameraPosition, kSpawnVertices);
                    candidate.Radius = NonNegativeFinite(spawn->getRadius());
                    AddCandidate(std::move(candidate), settings, candidates, stats);
                }
            }

            if (settings.bDrawTrails)
            {
                if (const auto* trail = entity.GetComponent<Level::ScentTrailComponent>())
                {
                    DrawCandidate candidate = MakeCandidate(EMarkerKind::Trail, entity, position, cameraPosition, 0);
                    GatherLiveTrailPoints(*trail, children, candidate.TrailPoints);
                    if (!candidate.TrailPoints.empty())
                    {
                        candidate.VertexCount = TrailVertexCount(candidate.TrailPoints.size());
                        candidate.DistanceSquared = std::numeric_limits<double>::infinity();
                        for (const Vector3& point : candidate.TrailPoints)
                        {
                            const double distanceSquared = DistanceSquared(point, cameraPosition);
                            if (!std::isfinite(distanceSquared))
                            {
                                candidate.DistanceSquared = std::numeric_limits<double>::infinity();
                                break;
                            }
                            candidate.DistanceSquared = std::min(candidate.DistanceSquared, distanceSquared);
                        }
                        AddCandidate(std::move(candidate), settings, candidates, stats);
                    }
                }
            }

            if (settings.bDrawProtectionRegions)
            {
                for (const auto* inner : entity.GetInners())
                {
                    const auto* protection = Core::CastTo<Core::Component::ProtectionRegionComponent>(inner);
                    if (protection == nullptr)
                    {
                        continue;
                    }
                    auto candidate = MakeCandidate(EMarkerKind::ProtectionRegion, entity, position, cameraPosition, 0);
                    if (protection->BuildRegion(candidate.Region))
                    {
                        candidate.DistanceSquared = RegionDistanceSquared(candidate.Region, position.y, cameraPosition);
                        AddCandidate(std::move(candidate), settings, candidates, stats);
                    }
                }
            }

            for (const Core::Entity* child : children)
            {
                CollectEntity(*child, cameraPosition, settings, candidates, stats);
            }
        }

        void DrawCircle(DebugDrawQueue& queue, const Vector3& center, float radius,
                        const Vector3& axisU, const Vector3& axisV, const Vector4& color)
        {
            for (uint32_t i = 0; i < kCircleSegments; ++i)
            {
                const float angle0 = Math::Constants::TWO_PI * float(i) / float(kCircleSegments);
                const float angle1 = Math::Constants::TWO_PI * float(i + 1) / float(kCircleSegments);
                const Vector3 p0 = center + (axisU * std::cos(angle0) + axisV * std::sin(angle0)) * radius;
                const Vector3 p1 = center + (axisU * std::cos(angle1) + axisV * std::sin(angle1)) * radius;
                queue.AddLine(p0, p1, color);
            }
        }

        void DrawCross(DebugDrawQueue& queue, const Vector3& center, float size, const Vector4& color)
        {
            const Vector3 x = Vector3::UnitX * size;
            const Vector3 y = Vector3::UnitY * size;
            const Vector3 z = Vector3::UnitZ * size;
            queue.AddLine(center - x, center + x, color);
            queue.AddLine(center - y, center + y, color);
            queue.AddLine(center - z, center + z, color);
        }

        void DrawTerritory(const DrawCandidate& candidate, DebugDrawQueue& queue, const Vector4& color)
        {
            const Vector3& center = candidate.Position;
            switch (candidate.Shape)
            {
            case GameplayWorld::EEncounterZoneShape::Sphere:
                DrawCircle(queue, center, candidate.Radius, Vector3::UnitX, Vector3::UnitY, color);
                DrawCircle(queue, center, candidate.Radius, Vector3::UnitY, Vector3::UnitZ, color);
                DrawCircle(queue, center, candidate.Radius, Vector3::UnitZ, Vector3::UnitX, color);
                break;
            case GameplayWorld::EEncounterZoneShape::Box:
                queue.AddAABB(Math::AABB::FromCenterExtents(center, candidate.HalfExtents), color);
                break;
            case GameplayWorld::EEncounterZoneShape::CylinderY:
            {
                const Vector3 vertical = Vector3::UnitY * candidate.HalfHeight;
                const Vector3 bottom = center - vertical;
                const Vector3 top = center + vertical;
                DrawCircle(queue, bottom, candidate.Radius, Vector3::UnitX, Vector3::UnitZ, color);
                DrawCircle(queue, top, candidate.Radius, Vector3::UnitX, Vector3::UnitZ, color);
                const Vector3 x = Vector3::UnitX * candidate.Radius;
                const Vector3 z = Vector3::UnitZ * candidate.Radius;
                queue.AddLine(bottom + x, top + x, color);
                queue.AddLine(bottom - x, top - x, color);
                queue.AddLine(bottom + z, top + z, color);
                queue.AddLine(bottom - z, top - z, color);
                break;
            }
            }
            DrawCross(queue, center, 0.2f, color);
        }

        void DrawRest(const DrawCandidate& candidate, DebugDrawQueue& queue, const Vector4& color)
        {
            const Vector3& position = candidate.Position;
            const Vector3 top = position + Vector3(0.0f, 1.6f, 0.0f);
            const Vector3 right = position + Vector3(0.3f, 1.3f, 0.0f);
            const Vector3 bottom = position + Vector3(0.0f, 1.0f, 0.0f);
            const Vector3 left = position + Vector3(-0.3f, 1.3f, 0.0f);
            queue.AddLine(position, top, color);
            queue.AddLine(top, right, color);
            queue.AddLine(right, bottom, color);
            queue.AddLine(bottom, left, color);
            queue.AddLine(left, top, color);

            const float yaw = candidate.ArrivalYaw * (Math::Constants::PI / 180.0f);
            const Vector3 forward(std::sin(yaw), 0.0f, std::cos(yaw));
            const Vector3 side(forward.z, 0.0f, -forward.x);
            const Vector3 start = position + Vector3(0.0f, 0.1f, 0.0f);
            const Vector3 end = start + forward;
            queue.AddLine(start, end, color);
            queue.AddLine(end, end - forward * 0.25f + side * 0.15f, color);
            queue.AddLine(end, end - forward * 0.25f - side * 0.15f, color);
        }

        void DrawTrail(const DrawCandidate& candidate, DebugDrawQueue& queue, const Vector4& color)
        {
            const Core::Container::Span<const Vector3> points(candidate.TrailPoints);
            for (const Vector3& point : points)
            {
                DrawCross(queue, point, 0.15f, color);
            }
            for (size_t span = 0; span + 1 < points.size(); ++span)
            {
                Vector3 previous = Level::EvaluateCatmullRom(points, float(span));
                for (uint32_t segment = 1; segment <= kTrailSegmentsPerSpan; ++segment)
                {
                    const float t = float(span) + float(segment) / float(kTrailSegmentsPerSpan);
                    const Vector3 next = Level::EvaluateCatmullRom(points, t);
                    queue.AddLine(previous, next, color);
                    previous = next;
                }
            }
        }

        void DrawMarker(const DrawCandidate& candidate, const LevelMarkerDebugDrawSettings& settings,
                        const VariableArray<Vector3>& protectionLines, DebugDrawQueue& queue)
        {
            Vector4 color;
            switch (candidate.Kind)
            {
            case EMarkerKind::Territory:
                color = Vector4(1.0f, 0.35f, 0.08f, 1.0f);
                break;
            case EMarkerKind::Rest:
                color = candidate.bFastTravel ? Vector4(0.2f, 0.9f, 1.0f, 1.0f)
                                              : Vector4(0.3f, 0.45f, 1.0f, 1.0f);
                break;
            case EMarkerKind::Poi:
                color = Vector4(1.0f, 0.85f, 0.1f, 1.0f);
                break;
            case EMarkerKind::AnimalSpawn:
                color = Vector4(0.2f, 0.9f, 0.25f, 1.0f);
                break;
            case EMarkerKind::Trail:
                color = Vector4(0.85f, 0.25f, 0.9f, 1.0f);
                break;
            case EMarkerKind::ProtectionRegion:
                color = candidate.Region.Stage == Vegetation::ProtectionStage::NoTrail
                    ? Vector4(1.0f, 0.02f, 0.18f, 1.0f) : Vector4(0.05f, 0.65f, 0.5f, 1.0f);
                break;
            }
            if (settings.SelectedObjectId != 0 && settings.SelectedObjectId == candidate.ObjectId)
            {
                color = Vector4(1.0f, 1.0f, 1.0f, 1.0f);
            }

            switch (candidate.Kind)
            {
            case EMarkerKind::Territory:
                DrawTerritory(candidate, queue, color);
                break;
            case EMarkerKind::Rest:
                DrawRest(candidate, queue, color);
                break;
            case EMarkerKind::Poi:
                queue.AddLine(candidate.Position, candidate.Position + Vector3::UnitY * 1.5f, color);
                DrawCross(queue, candidate.Position + Vector3::UnitY * 1.5f, 0.25f, color);
                DrawCircle(queue, candidate.Position, candidate.Radius, Vector3::UnitX, Vector3::UnitZ, color);
                break;
            case EMarkerKind::AnimalSpawn:
                DrawCircle(queue, candidate.Position, candidate.Radius, Vector3::UnitX, Vector3::UnitZ, color);
                queue.AddLine(candidate.Position, candidate.Position + Vector3::UnitY * 0.6f, color);
                break;
            case EMarkerKind::Trail:
                DrawTrail(candidate, queue, color);
                break;
            case EMarkerKind::ProtectionRegion:
                for (size_t i = 0; i < protectionLines.size(); i += 2)
                {
                    queue.AddLine(protectionLines[i], protectionLines[i + 1], color);
                }
                break;
            }
        }
    } // namespace

    LevelMarkerDebugDrawStats DrawLevelMarkers(const Core::World& world, const Vector3& cameraPosition,
                                               const LevelMarkerDebugDrawSettings& settings,
                                               DebugDrawQueue& queue)
    {
        LevelMarkerDebugDrawStats stats;
        VariableArray<DrawCandidate> candidates;
        for (const Core::Entity* root : world.GetRootEntities())
        {
            CollectEntity(*root, cameraPosition, settings, candidates, stats);
        }

        std::sort(candidates.begin(), candidates.end(), [](const DrawCandidate& a, const DrawCandidate& b)
        {
            if (a.DistanceSquared != b.DistanceSquared)
            {
                return a.DistanceSquared < b.DistanceSquared;
            }
            if (a.ObjectId != b.ObjectId)
            {
                return a.ObjectId < b.ObjectId;
            }
            return a.Kind < b.Kind;
        });

        const size_t initialCount = queue.GetVertexCount();
        const size_t available = initialCount < DebugDrawQueue::kMaxDebugLineVertices
            ? DebugDrawQueue::kMaxDebugLineVertices - initialCount : 0;
        const size_t budget = std::min(size_t(settings.MaxVertices), available);
        VariableArray<Vector3> protectionLines;
        FalloffScratch scratch;
        size_t used = 0;
        for (const DrawCandidate& candidate : candidates)
        {
            size_t vertexCount = candidate.VertexCount;
            if (candidate.Kind == EMarkerKind::ProtectionRegion)
            {
                BuildProtectionLines(candidate.Region, candidate.Position.y, budget - used, protectionLines, scratch);
                vertexCount = protectionLines.size();
            }
            if (vertexCount > budget - used)
            {
                ++stats.CulledByBudget;
                continue;
            }
            DrawMarker(candidate, settings, protectionLines, queue);
            used += vertexCount;
            ++stats.Drawn;
        }
        stats.VerticesAdded = static_cast<uint32_t>(queue.GetVertexCount() - initialCount);
        return stats;
    }
} // namespace Game::LevelEdit
