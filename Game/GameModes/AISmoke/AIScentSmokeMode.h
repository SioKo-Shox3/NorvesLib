#pragma once

#include "AI/Scent/ScentTrail.h"
#include "Container/String.h"
#include "Debug/DebugConfig.h"
#include "GameMode/TGameMode.h"
#include "Math/Vector2.h"
#include "Rendering/SceneProxy.h"
#include "Rendering/ScentTrailRenderData.h"
#include "Rendering/VolumetricFog.h"

namespace Game::GameModes
{
    struct AIScentSmokeData
    {
        NorvesLib::Modules::AI::ScentTrailId TrailId = NorvesLib::Modules::AI::kInvalidScentTrailId;
        uint64_t TrackerId = 0;
        NorvesLib::Core::Container::String CapturePath;
        float FogDensity = 0.0f;
        NorvesLib::Core::Rendering::VolumetricFogParameters PreviousFog{};
        NorvesLib::Core::Rendering::CameraProxy Camera{};
        NorvesLib::Core::Rendering::ScentTrailRenderData CaptureDisplay{};
        float CaptureTargetS = 0.0f;
        NorvesLib::Math::Vector3 BandPoint{};
        NorvesLib::Math::Vector3 ReferencePoint{};
        uint64_t CaptureRequestId = 0;
        double CaptureRequestTime = 0;
        bool CaptureSaved = false;
        struct SmokeResult
        {
            bool Complete = false;
            const char* Failure = nullptr;
        };
        SmokeResult Result{};
        double Elapsed = 0;
        double SniffStartTime = -1;
#if NORVES_BUILD_DEVELOPMENT
        uint64_t DrawsAtSniffStart = 0;
        uint64_t DrawsDuringSniff = 0;
#endif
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
