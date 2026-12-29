// 場面を用意してカットシーンを積み、終了通知とゲームカメラへの復帰を記録する。
#include "GameModes/CinematicShowcase/CinematicShowcaseMode.h"

#include "Cinematic/ICinematicModule.h"
#include "Core/Public/Container/PointerTypes.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/GameMode/GameModeScope.h"
#include "Core/Public/GameMode/IGameModeController.h"
#include "Core/Public/GameMode/ISubRoutine.h"
#include "Core/Public/Text/IdentityPool.h"
#include "Cutscene/CutsceneEditorConfig.h"
#if NORVES_CUTSCENE_EDITOR
#include "Cutscene/CutsceneEditorSubRoutine.h"
#endif
#include "Cutscene/GameCutsceneBridge.h"
#include "GameModes/CinematicShowcase/CinematicShowcaseMarker.h"
#include "GameModes/GameModeIds.h"

#include <cstdio>

namespace Game::GameModes
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Core::GameMode;
    using namespace NorvesLib::Modules::Cinematic;

    namespace
    {
        void ApplySceneEnvironment(GameModeContext& ctx, CinematicShowcaseData& data)
        {
            if (data.m_bReady && data.m_pScene->ApplyEnvironment)
            {
                CinematicShowcaseSceneContext sceneContext{ctx, data, *data.m_pBridge};
                data.m_pScene->ApplyEnvironment(sceneContext);
            }
        }

        // 再生中は元のモードの Tick が止まるので、環境だけを CutsceneMode と並行して更新する。
        class ShowcaseEnvironmentRoutine final : public ISubRoutine
        {
        public:
            ShowcaseEnvironmentRoutine(GameModeScope& scope, CinematicShowcaseData& data)
                : m_Binding(Container::MakeShared<Binding>(&data))
            {
                // 遷移要求の処理前に場面が破棄された場合も、借りていたデータを参照しない。
                scope.AddCleanup(GameModeCleanupPhase::BeforeEntities,
                    [binding = m_Binding] { binding->Data = nullptr; });
            }

            void Tick(GameModeContext& ctx, float) override
            {
                if (auto* data = m_Binding->Data; data && !data->m_bFailed)
                {
                    ApplySceneEnvironment(ctx, *data);
                }
            }

        private:
            struct Binding
            {
                CinematicShowcaseData* Data;
            };
            Container::TSharedPtr<Binding> m_Binding;
        };

        const char* GetEndReasonValues(CutsceneEndReason reason)
        {
            switch (reason)
            {
            case CutsceneEndReason::Finished: return "reason=finished";
            case CutsceneEndReason::Skipped: return "reason=skipped";
            case CutsceneEndReason::Aborted: return "reason=aborted";
            }
            return "reason=unknown";
        }

        GameModeEnterResult FailEnter(CinematicShowcaseData& data, const char* scene, const char* reason,
                                      [[maybe_unused]] const char* message)
        {
            data.m_bFailed = true;
            LogCinematicShowcaseMarker(scene, "failed", reason);
#if NORVES_BUILD_DEVELOPMENT
            if (data.m_pBridge)
            {
                data.m_pBridge->GetSequenceDriver().Abort("showcase_failed", message);
            }
#endif
            return GameModeEnterResult::Failed;
        }
    } // namespace

    GameModeEnterResult CinematicShowcaseRoutine::Enter(GameModeContext& ctx, CinematicShowcaseData& data)
    {
        const Container::AnsiString name(data.m_SceneName.c_str());
        if (data.m_pBridge == nullptr)
        {
            return FailEnter(data, name.c_str(), "reason=missing_bridge", "カットシーンの接続先がありません。");
        }
        data.m_pScene = FindCinematicShowcaseScene(name.c_str());
        if (data.m_pScene == nullptr)
        {
            return FailEnter(data, name.c_str(), "reason=unknown_scene", "指定した場面が見つかりません。");
        }
        auto* cinematic = FindCinematicModule(Module::GetModuleRegistry());
        if (cinematic == nullptr)
        {
            return FailEnter(data, data.m_pScene->Name, "reason=missing_cinematic_module",
                             "カットシーンの再生モジュールを取得できません。");
        }

        auto& bridge = *data.m_pBridge;
        CinematicShowcaseSceneContext sceneContext{ctx, data, bridge};
        if (!data.m_pScene->Build(sceneContext))
        {
            // Enter に失敗すると Leave が呼ばれないため、途中まで登録したアクターを外す。
            bridge.ClearActors();
            return FailEnter(data, data.m_pScene->Name, "reason=assembly_failed", "場面の組み立てに失敗しました。");
        }

        bridge.SetEventHandler([scene = data.m_pScene->Name](const TimelineEvent& event,
                                                          const CutsceneDispatchContext& dispatch)
        {
            Container::AnsiString values("name=");
            values += event.Name.c_str();
            char suffix[64]{};
            std::snprintf(suffix, sizeof(suffix), " tick=%lld skipping=%d",
                          static_cast<long long>(dispatch.Tick), dispatch.bSkipping ? 1 : 0);
            values += suffix;
            LogCinematicShowcaseMarker(scene, "event", values.c_str());
        });
        bridge.SetEndHandler([&data](CutsceneEndReason reason)
        {
            data.m_EndReason = reason;
            data.m_bEndReceived = true;
            LogCinematicShowcaseMarker(data.m_pScene->Name, "cutscene_end", GetEndReasonValues(reason));
        });

        cinematic->GetCameraDirector().SubmitGameCameraImmediate(data.m_GameCamera, ctx.EngineRef.GetRenderWorld());
        data.m_bReady = true;
        char values[32]{};
        std::snprintf(values, sizeof(values), "actors=%zu", data.m_ActorIds.size());
        LogCinematicShowcaseMarker(data.m_pScene->Name, "ready", values);
        return GameModeEnterResult::Succeeded;
    }

    void CinematicShowcaseRoutine::Tick(GameModeContext& ctx, CinematicShowcaseData& data, float deltaTime)
    {
        ApplySceneEnvironment(ctx, data);
        data.m_ElapsedSeconds += deltaTime;
        auto* cinematic = FindCinematicModule(Module::GetModuleRegistry());
        if (cinematic == nullptr)
        {
            return;
        }
        auto& director = cinematic->GetCameraDirector();
        director.SubmitGameCamera(data.m_GameCamera);

        const auto& scene = *data.m_pScene;
        if (data.m_bReady && !data.m_bPushRequested)
        {
            data.m_bPushRequested = true;
#if NORVES_CUTSCENE_EDITOR
            if (!data.m_CutsceneEditPath.empty())
            {
                ctx.ControllerRef.RequestPushSubRoutine(
                    Container::MakeUnique<Cutscene::CutsceneEditorSubRoutine>(*data.m_pBridge, data.m_CutsceneEditPath));
                Container::AnsiString values("path=");
                values += data.m_CutsceneEditPath.c_str();
                LogCinematicShowcaseMarker(scene.Name, "editor_push", values.c_str());
                return;
            }
#endif
            const bool bVideo = scene.CutsceneName == nullptr;
            const char* id = bVideo ? data.m_VideoId.c_str() : scene.CutsceneName;
            GameModeParams params;
            params.CutsceneId = Identity(id);
            ctx.ControllerRef.RequestPush(bVideo ? CutsceneVideo : CutsceneMode, params);
            if (scene.ApplyEnvironment)
            {
                ctx.ControllerRef.RequestPushSubRoutine(
                    Container::MakeUnique<ShowcaseEnvironmentRoutine>(ctx.ScopeRef, data));
            }
            Container::AnsiString values(bVideo ? "video=" : "cutscene=");
            values += id;
            LogCinematicShowcaseMarker(scene.Name, "cutscene_push", values.c_str());
        }
        if (data.m_bResumed && !data.m_bCameraReturned && director.GetShotCount() == 0 && !director.IsBlending())
        {
            data.m_bCameraReturned = true;
            char values[64]{};
            std::snprintf(values, sizeof(values), "elapsed=%.3f", data.m_ElapsedSeconds);
            LogCinematicShowcaseMarker(scene.Name, "camera_returned", values);
        }
    }

    void CinematicShowcaseRoutine::Suspend(GameModeContext&, CinematicShowcaseData&)
    {
    }

    void CinematicShowcaseRoutine::Resume(GameModeContext& ctx, CinematicShowcaseData& data)
    {
        if (data.m_bEndReceived)
        {
            data.m_bResumed = true;
            LogCinematicShowcaseMarker(data.m_pScene->Name, "resumed", GetEndReasonValues(data.m_EndReason));
        }
        else
        {
            data.m_bFailed = true;
            LogCinematicShowcaseMarker(data.m_pScene->Name, "failed", "reason=cutscene_enter_failed");
#if NORVES_BUILD_DEVELOPMENT
            if (data.m_pBridge)
            {
                data.m_pBridge->GetSequenceDriver().Abort("showcase_failed", "カットシーンを開始できませんでした。");
            }
#endif
        }

        if (auto* cinematic = FindCinematicModule(Module::GetModuleRegistry()))
        {
            cinematic->GetCameraDirector().SubmitGameCameraImmediate(data.m_GameCamera, ctx.EngineRef.GetRenderWorld());
        }
    }

    void CinematicShowcaseRoutine::Leave(GameModeContext&, CinematicShowcaseData& data, GameModeExitReason)
    {
        auto& bridge = *data.m_pBridge;
        bridge.SetEventHandler({});
        bridge.SetEndHandler({});
        bridge.ClearActors();
    }

    CinematicShowcaseMode::CinematicShowcaseMode(Cutscene::GameCutsceneBridge& bridge,
                                                 const Container::String& sceneName,
                                                 const Container::String& cutsceneEditPath,
                                                 const Container::String& videoId)
    {
        m_Data.m_pBridge = &bridge;
        m_Data.m_SceneName = sceneName;
        m_Data.m_CutsceneEditPath = cutsceneEditPath;
        m_Data.m_VideoId = videoId;
    }

    void CinematicShowcaseMode::Suspend(GameModeContext& ctx)
    {
        m_Routine.Suspend(ctx, m_Data);
    }

    void CinematicShowcaseMode::Resume(GameModeContext& ctx)
    {
        m_Routine.Resume(ctx, m_Data);
    }
} // namespace Game::GameModes
