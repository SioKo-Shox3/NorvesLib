#include "AI/Scent/ScentTrailService.h"
#include "AI/Ports/INavTerrainSource.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace NorvesLib::Modules::AI
{
    namespace
    {
        using Core::Container::VariableArray;
        using Math::Vector3;

        bool IsValidQuery(const Vector3& position, float maxLateral)
        {
            return std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z)
                && std::isfinite(maxLateral) && maxLateral >= 0.0f;
        }

        struct Projection
        {
            const ScentTrail* Trail = nullptr;
            uint32_t Segment = 0;
            double T = 0.0;
            double S = 0.0;
            double DistanceSquared = std::numeric_limits<double>::infinity();
        };

        Projection ProjectTrail(const ScentTrail& trail, const Vector3& position, float hintS)
        {
            const auto points = trail.Path.GetPoints();
            const bool hasHint = std::isfinite(hintS);
            const double lower = hasHint ? static_cast<double>(hintS) - kScentQueryMaxJump : 0.0;
            const double upper = hasHint ? static_cast<double>(hintS) + kScentQueryMaxJump : trail.Path.GetLength();
            Projection best;
            double bestTieDistance = std::numeric_limits<double>::infinity();

            for (uint32_t i = 0; i < trail.Path.GetPointCount() - 1; ++i)
            {
                const double start = trail.Path.GetCumulativeLength(i);
                const double end = trail.Path.GetCumulativeLength(i + 1);
                if (end < lower || start > upper)
                {
                    continue;
                }
                const Vector3& a = points[i];
                const Vector3& b = points[i + 1];
                const double dx = static_cast<double>(b.x) - a.x;
                const double dz = static_cast<double>(b.z) - a.z;
                const double horizontalSquared = dx * dx + dz * dz;
                double t = 0.0;
                if (horizontalSquared > 0.0)
                {
                    t = ((static_cast<double>(position.x) - a.x) * dx
                       + (static_cast<double>(position.z) - a.z) * dz) / horizontalSquared;
                }
                else if (hasHint && end > start)
                {
                    // 垂直な区間は全点が XZ で等距離なので、ヒントに最も近い高さを選ぶ。
                    t = (hintS - start) / (end - start);
                }
                const double minT = end > start ? (std::max)(0.0, (lower - start) / (end - start)) : 0.0;
                const double maxT = end > start ? (std::min)(1.0, (upper - start) / (end - start)) : 1.0;
                t = std::clamp(t, minT, maxT);
                const double x = std::lerp(static_cast<double>(a.x), static_cast<double>(b.x), t) - position.x;
                const double z = std::lerp(static_cast<double>(a.z), static_cast<double>(b.z), t) - position.z;
                const double distanceSquared = x * x + z * z;
                const double s = std::lerp(start, end, t);
                const double tieDistance = hasHint ? std::abs(s - hintS) : s;
                if (distanceSquared < best.DistanceSquared
                    || (distanceSquared == best.DistanceSquared && tieDistance < bestTieDistance))
                {
                    best = {&trail, i, t, s, distanceSquared};
                    bestTieDistance = tieDistance;
                }
            }
            return best;
        }

        ScentQueryResult MakeQueryResult(const Projection& best, float maxLateral)
        {
            ScentQueryResult result;
            if (!best.Trail || best.DistanceSquared > static_cast<double>(maxLateral) * maxLateral)
            {
                return result;
            }
            const ScentTrail& trail = *best.Trail;
            const auto points = trail.Path.GetPoints();
            const Vector3& a = points[best.Segment];
            const Vector3& b = points[best.Segment + 1];
            result.bValid = true;
            result.TrailId = trail.Id;
            result.S = static_cast<float>(best.S);
            result.NearestPoint = Vector3(
                static_cast<float>(std::lerp(static_cast<double>(a.x), static_cast<double>(b.x), best.T)),
                static_cast<float>(std::lerp(static_cast<double>(a.y), static_cast<double>(b.y), best.T)),
                static_cast<float>(std::lerp(static_cast<double>(a.z), static_cast<double>(b.z), best.T)));
            result.Tangent = trail.Path.GetTangent(result.S);
            result.RemainingLength = trail.Path.GetRemainingLength(result.S);
            result.LateralDistance = static_cast<float>(std::sqrt(best.DistanceSquared));

            const double strength = std::lerp(static_cast<double>(trail.Strengths[best.Segment]),
                                              static_cast<double>(trail.Strengths[best.Segment + 1]), best.T);
            double factor = 1.0;
            if (trail.Path.GetLength() > 0.0f)
            {
                const double fraction = best.S / trail.Path.GetLength();
                factor = std::lerp(static_cast<double>(trail.StrengthFalloff.StartFactor), 1.0,
                                   std::pow(fraction, trail.StrengthFalloff.Exponent));
            }
            result.Strength = static_cast<float>(strength * factor);
            return result;
        }

        double ChordDistanceSquared(const Vector3& point, const Vector3& a, const Vector3& b)
        {
            const double dx = static_cast<double>(b.x) - a.x;
            const double dy = static_cast<double>(b.y) - a.y;
            const double dz = static_cast<double>(b.z) - a.z;
            const double px = static_cast<double>(point.x) - a.x;
            const double py = static_cast<double>(point.y) - a.y;
            const double pz = static_cast<double>(point.z) - a.z;
            const double lengthSquared = dx * dx + dy * dy + dz * dz;
            const double t = lengthSquared > 0.0
                ? std::clamp((px * dx + py * dy + pz * dz) / lengthSquared, 0.0, 1.0) : 0.0;
            const double x = std::lerp(static_cast<double>(a.x), static_cast<double>(b.x), t) - point.x;
            const double y = std::lerp(static_cast<double>(a.y), static_cast<double>(b.y), t) - point.y;
            const double z = std::lerp(static_cast<double>(a.z), static_cast<double>(b.z), t) - point.z;
            return x * x + y * y + z * z;
        }

        void SimplifyWindow(const VariableArray<Vector3>& points, const VariableArray<float>& arcLengths,
                            const ScentWindowSettings& settings, VariableArray<Vector3>& outPoints,
                            VariableArray<float>* outArcLengths)
        {
            struct Range
            {
                size_t First;
                size_t Last;
                double ParentErrorSquared;
            };
            double tolerance = settings.MaxChordError;
            const double initialSquared = tolerance * tolerance;
            VariableArray<Range> pending{{0, points.size() - 1, std::numeric_limits<double>::infinity()}};
            VariableArray<double> errorsSquared(points.size(), 0.0);
            size_t segmentCount = 1;
            double smallestSplit = std::numeric_limits<double>::infinity();
            while (!pending.empty())
            {
                const Range range = pending.back();
                pending.pop_back();
                double largestSquared = initialSquared;
                size_t split = range.First;
                for (size_t i = range.First + 1; i < range.Last; ++i)
                {
                    const double squared = ChordDistanceSquared(points[i], points[range.First], points[range.Last]);
                    if (squared > largestSquared)
                    {
                        largestSquared = squared;
                        split = i;
                    }
                }
                if (split != range.First)
                {
                    // 親区間が分割されなくなる許容値に達すると、子の分割点も同時に消える。
                    const double error = (std::min)(range.ParentErrorSquared, largestSquared);
                    errorsSquared[split] = error;
                    smallestSplit = (std::min)(smallestSplit, error);
                    ++segmentCount;
                    pending.push_back({range.First, split, error});
                    pending.push_back({split, range.Last, error});
                }
            }
            while (segmentCount > settings.MaxSegments)
            {
                // 許容値 0 の場合は、最初に削れる分割点の誤差を起点にする。
                tolerance = tolerance > 0.0 ? tolerance * 1.5 : std::sqrt(smallestSplit);
                segmentCount = 1 + std::count_if(errorsSquared.begin(), errorsSquared.end(),
                    [tolerance](double squared) { return squared > tolerance * tolerance; });
            }
            outPoints.reserve(segmentCount + 1);
            if (outArcLengths)
            {
                outArcLengths->reserve(segmentCount + 1);
            }
            for (size_t i = 0; i < points.size(); ++i)
            {
                if (i == 0 || i == points.size() - 1 || errorsSquared[i] > tolerance * tolerance)
                {
                    outPoints.push_back(points[i]);
                    if (outArcLengths)
                    {
                        outArcLengths->push_back(arcLengths[i]);
                    }
                }
            }
        }
    }

    bool SnapScentTrailToTerrain(ScentTrail& trail, const INavTerrainSource& terrain)
    {
        const auto original = trail.Path.GetPoints();
        bool complete = !original.empty();
        VariableArray<Vector3> points;
        points.reserve(original.size());
        for (Vector3 point : original)
        {
            if (terrain.IsHeightAvailable(point.x, point.z))
            {
                const float height = terrain.SampleHeight(point.x, point.z);
                if (std::isfinite(height))
                {
                    point.y = height;
                }
                else
                {
                    complete = false;
                }
            }
            else
            {
                complete = false;
            }
            points.push_back(point);
        }
        Math::PolylinePath snapped({points.data(), points.size()});
        if (std::isfinite(snapped.GetLength()))
        {
            trail.Path = std::move(snapped);
        }
        else
        {
            complete = false;
        }
        trail.bSnapped = complete;
        return complete;
    }

    ScentTrailId ScentTrailService::AddTrail(ScentTrail&& trail)
    {
        const auto points = trail.Path.GetPoints();
        if (m_NextId == kInvalidScentTrailId || points.size() < 2 || points.size() != trail.Strengths.size()
            || points.size() != trail.Path.GetPointCount() || !std::isfinite(trail.Path.GetLength())
            || !std::isfinite(trail.Width) || trail.Width <= 0.0f || !std::isfinite(trail.StrengthFalloff.StartFactor)
            || !std::isfinite(trail.StrengthFalloff.Exponent) || trail.StrengthFalloff.Exponent < 0.0f
            || !std::all_of(trail.Strengths.begin(), trail.Strengths.end(), [](float value) { return std::isfinite(value); }))
        {
            return kInvalidScentTrailId;
        }
        trail.Id = m_NextId;
        m_Trails.push_back(std::move(trail));
        return m_NextId++;
    }

    uint32_t ScentTrailService::FindTrailIndex(ScentTrailId trailId) const
    {
        const auto it = std::find_if(m_Trails.begin(), m_Trails.end(),
            [trailId](const ScentTrail& trail) { return trail.Id == trailId; });
        return static_cast<uint32_t>(it - m_Trails.begin());
    }

    bool ScentTrailService::RemoveTrail(ScentTrailId trailId)
    {
        const uint32_t index = FindTrailIndex(trailId);
        if (index == GetTrailCount())
        {
            return false;
        }
        m_Trails.erase(m_Trails.begin() + index);
        return true;
    }

    void ScentTrailService::Clear()
    {
        m_Trails.clear();
    }

    const ScentTrail* ScentTrailService::FindTrail(ScentTrailId trailId) const
    {
        return GetTrailAt(FindTrailIndex(trailId));
    }

    ScentTrailId ScentTrailService::FindTrailBySource(uint64_t sourceObjectId) const
    {
        if (sourceObjectId != 0)
        {
            for (const ScentTrail& trail : m_Trails)
            {
                if (trail.SourceObjectId == sourceObjectId)
                {
                    return trail.Id;
                }
            }
        }
        return kInvalidScentTrailId;
    }

    bool ScentTrailService::SetTrailActive(ScentTrailId trailId, bool active)
    {
        const uint32_t index = FindTrailIndex(trailId);
        if (index == GetTrailCount())
        {
            return false;
        }
        m_Trails[index].bActive = active;
        return true;
    }

    uint32_t ScentTrailService::GetTrailCount() const
    {
        return static_cast<uint32_t>(m_Trails.size());
    }

    const ScentTrail* ScentTrailService::GetTrailAt(uint32_t index) const
    {
        return index < m_Trails.size() ? &m_Trails[index] : nullptr;
    }

    ScentQueryResult ScentTrailService::Query(ScentTrailId trailId, const Vector3& position, float hintS, float maxLateral) const
    {
        const ScentTrail* trail = FindTrail(trailId);
        if (!trail || !trail->bActive || !IsValidQuery(position, maxLateral))
        {
            return {};
        }
        return MakeQueryResult(ProjectTrail(*trail, position, hintS), maxLateral);
    }

    ScentQueryResult ScentTrailService::QueryNearestAny(const Vector3& position, float maxLateral) const
    {
        if (!IsValidQuery(position, maxLateral))
        {
            return {};
        }
        Projection best;
        for (const ScentTrail& trail : m_Trails)
        {
            if (trail.bActive)
            {
                const Projection candidate = ProjectTrail(trail, position, std::numeric_limits<float>::quiet_NaN());
                // 登録順は ID の昇順なので、等距離なら先に見つけた痕跡を残す。
                if (candidate.DistanceSquared < best.DistanceSquared)
                {
                    best = candidate;
                }
            }
        }
        return MakeQueryResult(best, maxLateral);
    }

    bool ScentTrailService::ExtractDisplayWindow(ScentTrailId trailId, float s, const ScentWindowSettings& settings,
                                                 VariableArray<Vector3>& outPoints, VariableArray<float>* outArcLengths) const
    {
        outPoints.clear();
        if (outArcLengths)
        {
            outArcLengths->clear();
        }
        const ScentTrail* trail = FindTrail(trailId);
        if (!trail || !std::isfinite(s) || settings.MaxSegments == 0
            || !std::isfinite(settings.Behind) || settings.Behind < 0.0f
            || !std::isfinite(settings.Ahead) || settings.Ahead < 0.0f
            || !std::isfinite(settings.MaxChordError) || settings.MaxChordError < 0.0f)
        {
            return false;
        }
        const auto& path = trail->Path;
        const double length = path.GetLength();
        const double center = std::clamp(static_cast<double>(s), 0.0, length);
        const float start = static_cast<float>((std::max)(0.0, center - settings.Behind));
        const float end = static_cast<float>((std::min)(length, center + settings.Ahead));
        if (start == end)
        {
            outPoints.push_back(path.Evaluate(start));
            if (outArcLengths)
            {
                outArcLengths->push_back(start);
            }
            return false;
        }
        VariableArray<Vector3> points;
        VariableArray<float> arcLengths;
        points.push_back(path.Evaluate(start));
        arcLengths.push_back(start);
        const auto vertices = path.GetPoints();
        for (uint32_t i = 1; i < path.GetPointCount() - 1; ++i)
        {
            const float vertexS = path.GetCumulativeLength(i);
            if (vertexS > start && vertexS < end)
            {
                points.push_back(vertices[i]);
                arcLengths.push_back(vertexS);
            }
        }
        points.push_back(path.Evaluate(end));
        arcLengths.push_back(end);
        SimplifyWindow(points, arcLengths, settings, outPoints, outArcLengths);
        return true;
    }

    uint32_t ScentTrailService::ResnapUnsnapped(const INavTerrainSource& terrain)
    {
        uint32_t snapped = 0;
        for (ScentTrail& trail : m_Trails)
        {
            if (!trail.bSnapped && SnapScentTrailToTerrain(trail, terrain))
            {
                ++snapped;
            }
        }
        return snapped;
    }

    bool ScentTrailService::HasUnsnappedTrails() const
    {
        return std::any_of(m_Trails.begin(), m_Trails.end(), [](const ScentTrail& trail) { return !trail.bSnapped; });
    }
}
