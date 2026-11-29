#include "AI/Scent/ScentTrailDisplay.h"

#include "AI/Scent/ScentTrailService.h"
#include "Rendering/RenderWorld.h"
#include <algorithm>
#include <cmath>

namespace NorvesLib::Modules::AI
{
    using namespace Core::Rendering;

    void ScentTrailDisplay::Submit(uint64_t requesterId, const ScentDisplayRequest& request)
    {
        if (request.TrailId == kInvalidScentTrailId || !std::isfinite(request.S)
            || !std::isfinite(request.Intensity) || request.Intensity <= 0.0f || request.Intensity > 1.0f
            || !std::isfinite(request.Strength) || request.Strength < 0.0f || request.Strength > 1.0f)
        {
            Clear(requesterId);
            return;
        }
        for (Entry& entry : m_Requests)
        {
            if (entry.RequesterId == requesterId)
            {
                entry.Request = request;
                return;
            }
        }
        m_Requests.push_back({requesterId, request});
    }

    void ScentTrailDisplay::Clear(uint64_t requesterId)
    {
        const auto it = std::find_if(m_Requests.begin(), m_Requests.end(),
            [requesterId](const Entry& entry) { return entry.RequesterId == requesterId; });
        if (it != m_Requests.end())
        {
            m_Requests.erase(it);
        }
    }

    void ScentTrailDisplay::ClearAll()
    {
        m_Requests.clear();
    }

    void ScentTrailDisplay::Update(const ScentTrailService& trails, RenderWorld& world)
    {
        const ScentWindowSettings settings{};
        static_assert(ScentWindowSettings{}.MaxSegments <= kScentTrailMaxSegments);
        const ScentDisplayRequest* best = nullptr;
        double bestScore = -1.0;
        Core::Container::VariableArray<Math::Vector3> points;
        Core::Container::VariableArray<Math::Vector3> bestPoints;
        for (const Entry& entry : m_Requests)
        {
            const auto& request = entry.Request;
            const double score = static_cast<double>(request.Intensity) * request.Strength;
            // 同じ強さなら登録順を保つ。窓が取れない要求は候補に数えない。
            if (score > bestScore && trails.ExtractDisplayWindow(request.TrailId, request.S, settings, points)
                && points.size() >= 2)
            {
                best = &request;
                bestScore = score;
                bestPoints.swap(points);
            }
        }
        if (!best)
        {
            Disable(world);
            return;
        }

        const auto& path = trails.FindTrail(best->TrailId)->Path;
        const float center = std::clamp(best->S, 0.0f, path.GetLength());
        float arcLength = (std::max)(0.0f, center - settings.Behind);
        m_Data = ScentTrailRenderData{};
        m_Data.Strength = best->Strength;
        m_Data.Alpha = best->Intensity;
        m_Data.SegmentCount = static_cast<uint32_t>(bestPoints.size() - 1);
        for (uint32_t i = 0; i < m_Data.SegmentCount; ++i)
        {
            const auto& a = bestPoints[i];
            const auto& b = bestPoints[i + 1];
            auto& segment = m_Data.Segments[i];
            segment = {{a.x, a.y, a.z}, arcLength, {b.x, b.y, b.z}, arcLength + (b - a).Length()};
            arcLength = segment.S1;
        }
        world.SetExtensionArray(kScentTrailRenderDataKey, {&m_Data, 1});
        if (!m_bEnabled)
        {
            m_bEnabled = world.SetRenderExtensionEnabled(kScentTrailExtensionName, true);
            if (!m_bEnabled)
            {
                world.RemoveExtensionData(kScentTrailRenderDataKey.Name);
            }
        }
    }

    bool ScentTrailDisplay::Get(ScentTrailRenderData& outData) const
    {
        if (!m_bEnabled)
        {
            return false;
        }
        outData = m_Data;
        return true;
    }

    void ScentTrailDisplay::Disable(RenderWorld& world)
    {
        if (m_bEnabled)
        {
            world.RemoveExtensionData(kScentTrailRenderDataKey.Name);
            world.SetRenderExtensionEnabled(kScentTrailExtensionName, false);
            m_bEnabled = false;
        }
    }

    void ScentTrailDisplay::Shutdown(RenderWorld& world)
    {
        Disable(world);
        ClearAll();
    }
}
