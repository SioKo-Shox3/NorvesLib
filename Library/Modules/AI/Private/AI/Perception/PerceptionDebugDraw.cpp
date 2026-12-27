// 視線の履歴と知覚サービスの現在値をデバッグ描画キューに積む。
#include "PerceptionDebugDraw.h"

#if NORVES_ENABLE_DEBUG_OUTPUT
#include "Rendering/DebugDrawQueue.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Modules::AI
{
    namespace
    {
        using Core::Rendering::DebugDrawQueue;
        using Math::Vector3;
        using Math::Vector4;

        constexpr size_t kMaxSightLines = 4096;

        size_t RemainingLines(const DebugDrawQueue& queue)
        {
            return (DebugDrawQueue::kMaxDebugLineVertices - queue.GetVertexCount()) / 2;
        }

        bool InRadius(const Vector3& position, const Vector3& center, double radiusSquared)
        {
            const double dx = static_cast<double>(position.x) - center.x;
            const double dz = static_cast<double>(position.z) - center.z;
            return dx * dx + dz * dz <= radiusSquared;
        }

        Vector4 SightColor(const Perception::PerceptionSightLine& line)
        {
            if (line.Result == Perception::ELineOfSightResult::Blocked)
            {
                return {1.0f, 0.0f, 0.0f, 1.0f};
            }
            if (line.Result == Perception::ELineOfSightResult::AssumedVisible)
            {
                return {1.0f, 1.0f, 0.0f, 1.0f};
            }
            return line.Strength > 0.0f ? Vector4(0.0f, 1.0f, 0.0f, 1.0f) : Vector4(0.5f, 0.5f, 0.5f, 1.0f);
        }

        void DrawAudibleCircle(const Perception::PerceptionDebugNoise& noise, uint32_t segments, DebugDrawQueue& queue)
        {
            const Vector4 cyan(0.0f, 1.0f, 1.0f, 1.0f);
            const auto& center = noise.Position;
            const float radius = noise.Loudness;
            const Vector3 first(center.x + radius, center.y, center.z);
            Vector3 previous = first;
            for (uint32_t i = 1; i < segments; ++i)
            {
                const float angle = Math::Constants::TWO_PI * static_cast<float>(i) / static_cast<float>(segments);
                const Vector3 next(center.x + radius * std::cos(angle), center.y, center.z + radius * std::sin(angle));
                queue.AddLine(previous, next, cyan);
                previous = next;
            }
            queue.AddLine(previous, first, cyan);
        }

        void DrawFovEdges(const Perception::PerceptionDebugPerceiver& perceiver, float length, DebugDrawQueue& queue)
        {
            const auto& forward = perceiver.Forward;
            const float horizontalLength = std::hypot(forward.x, forward.z);
            if (perceiver.FieldOfViewDegrees >= 360.0f || !(horizontalLength > 0.0f) || RemainingLines(queue) < 2)
            {
                return;
            }
            const float halfAngle = perceiver.FieldOfViewDegrees * (Math::Constants::PI / 360.0f);
            const Vector3 heading(forward.x / horizontalLength, 0.0f, forward.z / horizontalLength);
            const Vector3 side(heading.z, 0.0f, -heading.x);
            const Vector3 middle = perceiver.Eye + heading * (length * std::cos(halfAngle));
            const Vector3 spread = side * (length * std::sin(halfAngle));
            const Vector4 white(1.0f, 1.0f, 1.0f, 1.0f);
            queue.AddLine(perceiver.Eye, middle + spread, white);
            queue.AddLine(perceiver.Eye, middle - spread, white);
        }

        void DrawWind(const Perception::PerceptionDebugPerceiver& perceiver, const PerceptionDebugDrawSettings& settings,
                      DebugDrawQueue& queue)
        {
            const auto& wind = perceiver.FilteredWind;
            const float speed = std::hypot(wind.x, wind.y, wind.z);
            if (!(speed > 0.0f) || RemainingLines(queue) < 4)
            {
                return;
            }
            const float scale = (std::min)(settings.WindMetersPerSpeed, settings.WindMaxLengthMeters / speed);
            const Vector3 tip = perceiver.Eye + wind * scale;
            const Vector4 blue(0.0f, 0.0f, 1.0f, 1.0f);
            queue.AddLine(perceiver.Eye, tip, blue);
            // どの方向から見ても先端が分かるよう、三軸に小さな十字を描く。
            const float markRadius = 0.1f;
            queue.AddLine(tip - Vector3::UnitX * markRadius, tip + Vector3::UnitX * markRadius, blue);
            queue.AddLine(tip - Vector3::UnitY * markRadius, tip + Vector3::UnitY * markRadius, blue);
            queue.AddLine(tip - Vector3::UnitZ * markRadius, tip + Vector3::UnitZ * markRadius, blue);
        }
    } // namespace

    void PerceptionSightLineHistory::Capture(Core::Container::Span<const Perception::PerceptionSightLine> lines,
                                             float dt, float holdSeconds)
    {
        // 知覚サービスが更新を見送った歩では、前の視線を再記録しない。
        if (!std::isfinite(dt) || dt <= 0.0f)
        {
            return;
        }
        m_ElapsedSeconds += dt;
        const size_t incoming = (std::min)(lines.size(), kMaxSightLines);
        // 古い順に並ぶため、容量を超える分と期限切れの分を一度に先頭から取り除ける。
        const size_t available = kMaxSightLines - incoming;
        size_t discard = m_Lines.size() > available ? m_Lines.size() - available : 0;
        while (discard < m_Lines.size() && m_ElapsedSeconds - m_Lines[discard].CapturedAt > holdSeconds)
        {
            ++discard;
        }
        m_Lines.erase(m_Lines.begin(), m_Lines.begin() + discard);
        for (size_t i = lines.size() - incoming; i < lines.size(); ++i)
        {
            m_Lines.push_back({lines[i], m_ElapsedSeconds});
        }
    }

    void PerceptionSightLineHistory::Clear()
    {
        m_Lines.clear();
        m_ElapsedSeconds = 0.0;
        m_Noises.clear();
        m_Perceivers.clear();
    }

    void SubmitPerceptionDebug(const Perception::PerceptionService& service, const PerceptionSightLineHistory& history,
                               const Vector3& cameraCenter, const PerceptionDebugDrawSettings& settings, DebugDrawQueue& queue)
    {
        if (settings.Radius < 0.0f || !std::isfinite(settings.Radius) || RemainingLines(queue) == 0)
        {
            return;
        }
        const double radiusSquared = static_cast<double>(settings.Radius) * settings.Radius;
        for (const auto& captured : history.m_Lines)
        {
            const auto& line = captured.Line;
            if (InRadius(line.From, cameraCenter, radiusSquared))
            {
                queue.AddLine(line.From, line.To, SightColor(line));
                if (RemainingLines(queue) == 0)
                {
                    return;
                }
            }
        }

        if (settings.CircleSegments >= 3 && settings.CircleSegments <= RemainingLines(queue))
        {
            service.GetDebugAudibleNoises(history.m_Noises);
            for (const auto& noise : history.m_Noises)
            {
                if (InRadius(noise.Position, cameraCenter, radiusSquared))
                {
                    DrawAudibleCircle(noise, settings.CircleSegments, queue);
                    if (settings.CircleSegments > RemainingLines(queue))
                    {
                        break;
                    }
                }
            }
        }

        if (RemainingLines(queue) < 2)
        {
            return;
        }
        service.GetDebugPerceivers(history.m_Perceivers);
        for (const auto& perceiver : history.m_Perceivers)
        {
            if (InRadius(perceiver.Eye, cameraCenter, radiusSquared))
            {
                DrawFovEdges(perceiver, settings.FovEdgeLengthMeters, queue);
                DrawWind(perceiver, settings, queue);
                if (RemainingLines(queue) < 2)
                {
                    return;
                }
            }
        }
    }
} // namespace NorvesLib::Modules::AI
#endif
