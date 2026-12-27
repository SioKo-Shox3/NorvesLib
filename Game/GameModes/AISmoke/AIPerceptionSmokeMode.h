// 草による視認と風による匂いの検知を確かめる場面と、その観測状態を定義する。
#pragma once

#include "GameMode/GameModeId.h"
#include "GameMode/TGameMode.h"

namespace Game::GameModes
{
    using NorvesLib::Core::literals::operator""_id;
    inline constexpr NorvesLib::Core::GameMode::GameModeId AIPerceptionSmoke = "AIPerceptionSmoke"_id;

    enum class PerceptionSmokeStage
    {
        Preparing,
        Prone,
        Standing,
        Finished
    };

    struct AIPerceptionSmokeData
    {
        uint64_t ViewerId = 0;
        uint64_t DownwindId = 0;
        uint64_t UpwindId = 0;
        uint64_t VisibleSubjectId = 0;
        uint64_t ScentSubjectId = 0;
        PerceptionSmokeStage Stage = PerceptionSmokeStage::Preparing;
        double Elapsed = 0.0;
        double ReadyAt = 0.0;
        double StandingAt = 0.0;
        double StandingDetectionSeconds = -1.0;
        double DownwindDetectionSeconds = -1.0;
        float ProneMax = 0.0f;
        float UpwindMax = 0.0f;
    };

    class AIPerceptionSmokeRoutine
    {
    public:
        NorvesLib::Core::GameMode::GameModeEnterResult Enter(NorvesLib::Core::GameMode::GameModeContext& ctx,
                                                             AIPerceptionSmokeData& data);
        void Tick(NorvesLib::Core::GameMode::GameModeContext& ctx, AIPerceptionSmokeData& data, float dt);
        void Leave(NorvesLib::Core::GameMode::GameModeContext& ctx, AIPerceptionSmokeData& data,
                   NorvesLib::Core::GameMode::GameModeExitReason reason);
        static constexpr const char* DebugName = "AIPerceptionSmoke";
    };

    using AIPerceptionSmokeMode = NorvesLib::Core::GameMode::TGameMode<AIPerceptionSmokeRoutine, AIPerceptionSmokeData>;
} // namespace Game::GameModes
