// カットシーンの再生とゲームカメラへの復帰を確かめるモードを宣言する。
#pragma once

#include "Cinematic/ICutsceneHost.h"
#include "Core/Public/Container/String.h"
#include "Core/Public/Container/VariableArray.h"
#include "Core/Public/GameMode/TGameMode.h"
#include "Core/Public/Rendering/SceneProxy.h"
#include "GameModes/CinematicShowcase/CinematicShowcaseScenes.h"

#include <cstdint>

namespace Game::GameModes
{
    struct CinematicShowcaseData
    {
        /// Handler が所有する通知窓口を借りる。
        Cutscene::GameCutsceneBridge* m_pBridge = nullptr;
        NorvesLib::Core::Container::String m_SceneName = TEXT("basic");
        /// 編集するカットシーンの JSON のパス。空なら通常どおり再生する。
        NorvesLib::Core::Container::String m_CutsceneEditPath;
        NorvesLib::Core::Container::String m_VideoId;
        const CinematicShowcaseSceneEntry* m_pScene = nullptr;
        NorvesLib::Core::Container::VariableArray<uint64_t> m_ActorIds;
        NorvesLib::Core::Rendering::CameraProxy m_GameCamera;
        double m_ElapsedSeconds = 0.0;
        bool m_bReady = false;
        bool m_bPushRequested = false;
        bool m_bEndReceived = false;
        bool m_bResumed = false;
        bool m_bCameraReturned = false;
        bool m_bFailed = false;
        NorvesLib::Modules::Cinematic::CutsceneEndReason m_EndReason =
            NorvesLib::Modules::Cinematic::CutsceneEndReason::Aborted;
    };

    class CinematicShowcaseRoutine
    {
    public:
        NorvesLib::Core::GameMode::GameModeEnterResult Enter(
            NorvesLib::Core::GameMode::GameModeContext& ctx, CinematicShowcaseData& data);
        void Tick(NorvesLib::Core::GameMode::GameModeContext& ctx, CinematicShowcaseData& data, float deltaTime);
        void Leave(NorvesLib::Core::GameMode::GameModeContext& ctx, CinematicShowcaseData& data,
                   NorvesLib::Core::GameMode::GameModeExitReason reason);
        void Suspend(NorvesLib::Core::GameMode::GameModeContext& ctx, CinematicShowcaseData& data);
        void Resume(NorvesLib::Core::GameMode::GameModeContext& ctx, CinematicShowcaseData& data);

        static constexpr const char* DebugName = "CinematicShowcase";
    };

    class CinematicShowcaseMode final
        : public NorvesLib::Core::GameMode::TGameMode<CinematicShowcaseRoutine, CinematicShowcaseData>
    {
    public:
        CinematicShowcaseMode(Cutscene::GameCutsceneBridge& bridge,
                              const NorvesLib::Core::Container::String& sceneName,
                              const NorvesLib::Core::Container::String& cutsceneEditPath = {},
                              const NorvesLib::Core::Container::String& videoId = {});
        void Suspend(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
        void Resume(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
    };
} // namespace Game::GameModes
