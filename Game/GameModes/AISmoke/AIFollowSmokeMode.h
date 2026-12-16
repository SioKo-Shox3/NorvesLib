// 信頼の異なる二体の追従距離と停止時間を観測するゲームモードを定義する。
#pragma once

#include "GameMode/GameModeId.h"
#include "GameMode/TGameMode.h"
#include "Math/Vector3.h"

namespace Game::GameModes
{
    using NorvesLib::Core::literals::operator""_id;
    inline constexpr NorvesLib::Core::GameMode::GameModeId AIFollowSmoke = "AIFollowSmoke"_id;

    enum class FollowSmokeStage
    {
        Preparing,
        Moving,
        Stopped,
        Finished
    };

    struct FollowSmokeObservation
    {
        uint32_t InBand = 0;
        double DistanceSum = 0;
        NorvesLib::Math::Vector3 WindowStart;
        double WindowSeconds = 0;
        double StopSeconds = -1;
    };

    struct AIFollowSmokeData
    {
        uint64_t LeaderId = 0;
        uint64_t LowId = 0;
        uint64_t HighId = 0;
        FollowSmokeStage Stage = FollowSmokeStage::Preparing;
        uint32_t Segment = 0;
        double Elapsed = 0;
        double StageSeconds = 0;
        uint32_t Samples = 0;
        FollowSmokeObservation Low;
        FollowSmokeObservation High;
        const char* FirstFailure = nullptr;
        uint32_t FailedSegment = 0;
    };

    class AIFollowSmokeRoutine
    {
    public:
        NorvesLib::Core::GameMode::GameModeEnterResult Enter(NorvesLib::Core::GameMode::GameModeContext& ctx,
                                                             AIFollowSmokeData& data);
        void Tick(NorvesLib::Core::GameMode::GameModeContext& ctx, AIFollowSmokeData& data, float dt);
        void Leave(NorvesLib::Core::GameMode::GameModeContext& ctx, AIFollowSmokeData& data,
                   NorvesLib::Core::GameMode::GameModeExitReason reason);
        static constexpr const char* DebugName = "AIFollowSmoke";
    };

    using AIFollowSmokeMode = NorvesLib::Core::GameMode::TGameMode<AIFollowSmokeRoutine, AIFollowSmokeData>;
} // namespace Game::GameModes
