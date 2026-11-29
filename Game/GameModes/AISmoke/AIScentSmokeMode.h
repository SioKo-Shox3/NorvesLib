#pragma once

#include "AI/Scent/ScentTrail.h"
#include "GameMode/TGameMode.h"
#include "Math/Vector2.h"

namespace Game::GameModes
{
    struct AIScentSmokeData
    {
        NorvesLib::Modules::AI::ScentTrailId TrailId = NorvesLib::Modules::AI::kInvalidScentTrailId;
        uint64_t DogId = 0;
        double Elapsed = 0;
        double SniffStartTime = -1;
        uint32_t MaxSegments = 0;
        NorvesLib::Math::Vector2 FirstWindowHead{};
        float MaxWindowShift = 0;
        uint32_t CooldownFrames = 0;
        bool SawDisplay = false;
        bool Finished = false;
    };

    class AIScentSmokeRoutine
    {
    public:
        NorvesLib::Core::GameMode::GameModeEnterResult Enter(NorvesLib::Core::GameMode::GameModeContext& ctx,
                                                             AIScentSmokeData& data);
        void Tick(NorvesLib::Core::GameMode::GameModeContext& ctx, AIScentSmokeData& data, float dt);
        void Leave(NorvesLib::Core::GameMode::GameModeContext& ctx, AIScentSmokeData& data,
                   NorvesLib::Core::GameMode::GameModeExitReason reason);
        static constexpr const char* DebugName = "AIScentSmoke";
    };

    using AIScentSmokeMode = NorvesLib::Core::GameMode::TGameMode<AIScentSmokeRoutine, AIScentSmokeData>;
}
