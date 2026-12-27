// 世界座標のヒントを、現在のカメラの前方と右方向に対する方位に変換する。
#include "AI/Perception/PlayerHintSink.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace NorvesLib::Modules::AI
{
    namespace
    {
        bool ProjectCameraAxis(const Math::Vector3& axis, Math::Vector3& out)
        {
            const double length = std::hypot(static_cast<double>(axis.x), static_cast<double>(axis.z));
            if (!std::isfinite(axis.y) || !std::isfinite(length) || length < 1.0e-4f)
            {
                return false;
            }
            out = {static_cast<float>(axis.x / length), 0.0f, static_cast<float>(axis.z / length)};
            return true;
        }
    }

    void PlayerHintSink::SetListener(const PlayerHintListener& listener)
    {
        if (!m_bHasListener || listener.ObjectId != m_Listener.ObjectId || listener.Collider != m_Listener.Collider)
        {
            ++m_ListenerGeneration;
            Clear();
        }
        m_Listener = listener;
        m_bHasListener = true;
    }

    void PlayerHintSink::ClearListener()
    {
        if (m_bHasListener)
        {
            ++m_ListenerGeneration;
        }
        m_bHasListener = false;
        Clear();
    }

    const PlayerHintListener* PlayerHintSink::GetListener() const
    {
        return m_bHasListener ? &m_Listener : nullptr;
    }

    void PlayerHintSink::SetCameraBasis(const Math::Vector3& forward, const Math::Vector3& right)
    {
        Math::Vector3 horizontalForward, horizontalRight;
        if (ProjectCameraAxis(forward, horizontalForward) && ProjectCameraAxis(right, horizontalRight) &&
            (horizontalForward != m_Forward || horizontalRight != m_Right))
        {
            m_Forward = horizontalForward;
            m_Right = horizontalRight;
            UpdateBearings();
        }
    }

    void PlayerHintSink::Publish(Core::Container::Span<const PlayerHintSource> sources, uint32_t bearingSectors)
    {
        m_Count = static_cast<uint32_t>(std::min<size_t>(sources.size(), kMaxPlayerHintSamples));
        m_BearingSectors = bearingSectors;
        for (uint32_t i = 0; i < m_Count; ++i)
        {
            const auto& source = sources[i];
            m_Directions[i] = source.Direction;
            m_Samples[i] = {source.Kind, 0.0f, source.Strength, source.SourceId};
        }
        UpdateBearings();
    }

    void PlayerHintSink::UpdateBearings()
    {
        constexpr double turn = 2.0 * std::numbers::pi;
        const double width = m_BearingSectors ? turn / m_BearingSectors : 0.0;
        for (uint32_t i = 0; i < m_Count; ++i)
        {
            const auto& d = m_Directions[i];
            double angle = std::atan2(static_cast<double>(Math::Vector3::Dot(d, m_Right)),
                                      static_cast<double>(Math::Vector3::Dot(d, m_Forward)));
            if (m_BearingSectors != 0)
            {
                angle = std::remainder(std::round(angle / width) * width, turn);
            }
            const float bearing = static_cast<float>(angle);
            m_Samples[i].BearingRad = bearing <= -std::numbers::pi_v<float> ? std::numbers::pi_v<float> : bearing;
        }
    }

    Core::Container::Span<const HintSample> PlayerHintSink::GetSamples() const
    {
        return {m_Samples, m_Count};
    }

    void PlayerHintSink::Clear()
    {
        m_Count = 0;
    }
} // namespace NorvesLib::Modules::AI
