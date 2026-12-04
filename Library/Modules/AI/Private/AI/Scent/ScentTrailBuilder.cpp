#include "AI/Scent/ScentTrailBuilder.h"
#include "Container/VariableArray.h"
#include "Math/Curves.h"
#include <algorithm>
#include <cmath>

namespace NorvesLib::Modules::AI
{
    using Core::Container::Span;
    using Core::Container::VariableArray;

    bool BuildScentTrailFromControlPoints(Span<const ScentControlPoint> points,
        const INavTerrainSource* terrain, const ScentTrailBuildSettings& settings, ScentTrail& outTrail)
    {
        if (points.size() < 2 || !points.data() ||
            !std::isfinite(settings.SampleSpacing) || settings.SampleSpacing <= 0.0f ||
            !std::isfinite(settings.MaxChordError) || settings.MaxChordError <= 0.0f)
        {
            return false;
        }

        VariableArray<Math::Vector3> positions;
        positions.reserve(points.size());
        for (const ScentControlPoint& point : points)
        {
            const auto& p = point.Position;
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) || !std::isfinite(point.Intensity))
            {
                return false;
            }
            positions.emplace_back(p.x, 0.0f, p.z);
        }

        VariableArray<Math::CatmullRomSample> samples;
        if (!Math::DensifyCentripetalCatmullRom({positions.data(), positions.size()},
                settings.SampleSpacing, settings.MaxChordError, samples))
        {
            return false;
        }

        positions.clear();
        positions.reserve(samples.size());
        VariableArray<float> strengths;
        strengths.reserve(samples.size());
        const size_t last = points.size() - 1;
        for (const auto& sample : samples)
        {
            const size_t i = (std::min)(static_cast<size_t>(sample.SegmentT), last);
            const auto& start = points[i];
            const auto& end = points[(std::min)(i + 1, last)];
            const float t = sample.SegmentT - static_cast<float>(i);
            const float y = std::lerp(start.Position.y, end.Position.y, t);
            positions.emplace_back(sample.Position.x, y, sample.Position.z);
            strengths.push_back((std::max)(0.0f, std::lerp(start.Intensity, end.Intensity, t)));
        }

        outTrail.Path.Assign({positions.data(), positions.size()});
        outTrail.Strengths.swap(strengths);
        outTrail.bSnapped = false;
        if (terrain)
        {
            SnapScentTrailToTerrain(outTrail, *terrain);
        }
        return true;
    }

    bool BuildScentTrailFromNavPath(Span<const Math::Vector3> pathPoints, float intensity,
        const INavTerrainSource* terrain, const ScentTrailBuildSettings& settings, ScentTrail& outTrail)
    {
        if (pathPoints.size() < 2 || !pathPoints.data() || !std::isfinite(intensity) || intensity < 0.0f)
        {
            return false;
        }
        VariableArray<ScentControlPoint> points;
        points.reserve(pathPoints.size());
        for (const auto& position : pathPoints)
        {
            points.push_back({position, intensity});
        }
        return BuildScentTrailFromControlPoints({points.data(), points.size()}, terrain, settings, outTrail);
    }
}
