// 知覚の視線を固定ステップ間で保持し、カメラ付近の知覚情報を描画する。
#pragma once

#include "Debug/DebugConfig.h"

#if NORVES_ENABLE_DEBUG_OUTPUT
#include "AI/Perception/PerceptionService.h"

namespace NorvesLib::Core::Rendering
{
    class DebugDrawQueue;
}

namespace NorvesLib::Modules::AI
{
    struct PerceptionDebugDrawSettings
    {
        float Radius = 60.0f;
        float HoldSeconds = 0.25f;
        uint32_t CircleSegments = 32;
        float FovEdgeLengthMeters = 3.0f;
        float WindMetersPerSpeed = 1.0f;
        float WindMaxLengthMeters = 5.0f;
    };

    class PerceptionSightLineHistory;

    /// カメラの XZ 半径内にある視線・可聴範囲・視野の端・風向を描く。
    void SubmitPerceptionDebug(const Perception::PerceptionService& service, const PerceptionSightLineHistory& history,
                               const Math::Vector3& cameraCenter, const PerceptionDebugDrawSettings& settings,
                               Core::Rendering::DebugDrawQueue& queue);

    class PerceptionSightLineHistory
    {
    public:
        void Capture(Core::Container::Span<const Perception::PerceptionSightLine> lines, float dt, float holdSeconds);
        void Clear();

    private:
        friend void SubmitPerceptionDebug(const Perception::PerceptionService&, const PerceptionSightLineHistory&,
                                          const Math::Vector3&, const PerceptionDebugDrawSettings&,
                                          Core::Rendering::DebugDrawQueue&);

        struct CapturedLine
        {
            Perception::PerceptionSightLine Line;
            double CapturedAt;
        };

        Core::Container::VariableArray<CapturedLine> m_Lines;
        double m_ElapsedSeconds = 0.0;
        // 描画時の読み出しに使い回す。視線の寿命とは独立している。
        mutable Core::Container::VariableArray<Perception::PerceptionDebugNoise> m_Noises;
        mutable Core::Container::VariableArray<Perception::PerceptionDebugPerceiver> m_Perceivers;
    };
} // namespace NorvesLib::Modules::AI
#endif
