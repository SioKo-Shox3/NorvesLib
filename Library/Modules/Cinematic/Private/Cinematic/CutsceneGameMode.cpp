// 全画面のカットシーンの再生と入力をゲームモードの寿命に合わせて管理する。
#include "Cinematic/CutsceneGameMode.h"

#include "Cinematic/CutsceneInputController.h"
#include "Cinematic/ICinematicModule.h"
#include "Engine/Engine.h"
#include "Engine/SimulationPauseState.h"
#include "GameMode/IGameModeController.h"
#include "Input/InputMapper.h"
#include "Logging/LogMacros.h"

#include <utility>

namespace NorvesLib::Modules::Cinematic
{
    using Core::GameMode::GameModeContext;
    using Core::GameMode::GameModeEnterResult;
    using Core::GameMode::GameModeExitReason;
    using Core::GameMode::GameModeParams;

    namespace
    {
        CutscenePlaybackRegistry* FindPlaybackRegistry()
        {
            auto* module = FindCinematicModule(Core::Module::GetModuleRegistry());
            return module ? &module->GetCutscenePlayback() : nullptr;
        }

        // プレイヤーを作る前に Enter が失敗すると Leave は呼ばれない。
        void AbortPendingPlayback(CutscenePlaybackHandle request)
        {
            if (!request.IsValid())
            {
                return;
            }
            if (auto* registry = FindPlaybackRegistry())
            {
                registry->Cancel(request);
            }
        }

        void SetModeSuspended(CutsceneData& data, bool bSuspended)
        {
            data.bSuspendPaused = bSuspended;
            if (!data.Playback.IsValid())
            {
                return;
            }
            if (auto* registry = FindPlaybackRegistry())
            {
                registry->SetModeSuspended(data.Playback, bSuspended);
            }
        }

        void EndTrackedPlayback(CutscenePlaybackHandle& handle)
        {
            if (!handle.IsValid())
            {
                return;
            }
            if (auto* registry = FindPlaybackRegistry())
            {
                // Tick を通らずにモードを離れた場合も、プレイヤーがすでに終わっていればその理由を残す。
                CutsceneEndReason reason;
                if (!registry->TryGetEndReason(handle, reason))
                {
                    reason = CutsceneEndReason::Aborted;
                }
                registry->EndPlayback(handle, reason);
            }
            handle = {};
        }

        void ReleasePlayback(Core::Input::InputMapper& mapper, CutsceneData& data)
        {
            if (data.Input)
            {
                data.Input->Detach();
            }
            if (data.Player && data.Player->IsActive())
            {
                data.Player->Abort();
            }
            // Tick で終了を記録していない場合も、プレイヤーの破棄前に参照を外す。
            EndTrackedPlayback(data.Playback);
            if (data.bContextPushed)
            {
                mapper.RemoveContext(data.Config.InputContext);
                data.bContextPushed = false;
            }
            data.Player.reset();
            data.Input.reset();
            data.Host.reset();
        }

        void UpdateWindowPause(const GameModeContext& ctx, CutsceneData& data)
        {
            using Core::Engine::EPauseReason;
            constexpr uint32_t windowReasons = PauseReasonBit(EPauseReason::FocusLost) |
                                               PauseReasonBit(EPauseReason::Minimized);
            data.bWindowPaused = !data.Config.DrivePlayer.IsBound() &&
                                 (ctx.EngineRef.GetSimulationPauseState().GetActiveReasons() & windowReasons) != 0;
        }

        void UpdatePlaybackPause(CutsceneData& data)
        {
            if (!data.Player)
            {
                return;
            }
            const bool bPaused = data.bUserPaused || data.bSuspendPaused || data.bContextPaused || data.bWindowPaused;
            const auto state = data.Player->GetState();
            if (bPaused && state == CutscenePlayerState::Playing)
            {
                data.Player->Pause();
            }
            else if (!bPaused && state == CutscenePlayerState::Paused)
            {
                data.Player->Resume();
            }
        }

        [[maybe_unused]] const char* GetEndReasonName(CutscenePlayerState state)
        {
            switch (state)
            {
            case CutscenePlayerState::Finished: return "finished";
            case CutscenePlayerState::Skipped: return "skipped";
            case CutscenePlayerState::Aborted: return "aborted";
            default: return "unknown";
            }
        }

        [[maybe_unused]] const char* GetExitReasonName(GameModeExitReason reason)
        {
            switch (reason)
            {
            case GameModeExitReason::Change: return "change";
            case GameModeExitReason::Push: return "push";
            case GameModeExitReason::Pop: return "pop";
            case GameModeExitReason::Reset: return "reset";
            case GameModeExitReason::Shutdown: return "shutdown";
            }
            return "unknown";
        }
    } // namespace

    CutsceneData::CutsceneData() = default;
    CutsceneData::~CutsceneData()
    {
        EndTrackedPlayback(Playback);
    }

    GameModeEnterResult CutsceneRoutine::Enter(GameModeContext& ctx, CutsceneData& data)
    {
        const auto& id = data.Params.CutsceneId;
        const CutscenePlaybackHandle request{data.Params.CutscenePlaybackSlot, data.Params.CutscenePlaybackGeneration};
        const auto& config = data.Config;
        if (!id.IsValid())
        {
            AbortPendingPlayback(request);
            NORVES_LOG_ERROR("Cinematic", "CUTSCENE_MODE stage=enter_failed reason=invalid_id カットシーンの ID が無効です。");
            return GameModeEnterResult::Failed;
        }

        Timeline timeline;
        if (!config.LoadTimeline.InvokeIfBound(id, timeline))
        {
            AbortPendingPlayback(request);
            NORVES_LOG_ERROR("Cinematic", "CUTSCENE_MODE stage=enter_failed reason=load_failed id=%s タイムラインを読み込めませんでした。",
                             id.ToString().c_str());
            return GameModeEnterResult::Failed;
        }
        data.Host = config.CreateHost.InvokeIfBound(ctx);
        if (!data.Host)
        {
            AbortPendingPlayback(request);
            NORVES_LOG_ERROR("Cinematic", "CUTSCENE_MODE stage=enter_failed reason=missing_host id=%s ホストを作成できませんでした。",
                             id.ToString().c_str());
            return GameModeEnterResult::Failed;
        }

        auto& mapper = ctx.EngineRef.GetInputMapper();
        if (config.InputContext.IsValid())
        {
            data.bContextPushed = mapper.PushContext(config.InputContext);
            if (!data.bContextPushed)
            {
                NORVES_LOG_WARNING("Cinematic", "CUTSCENE_MODE stage=input_context_failed context=%s スキップと一時停止の入力は無効です。",
                                   config.InputContext.ToString().c_str());
            }
        }
        data.Input = Core::Container::MakeUnique<CutsceneInputController>(mapper);
        data.Input->Attach(ctx.EngineRef.GetInputRouter());

        data.Player = Core::Container::MakeUnique<CutscenePlayer>(config.PlayerSettings);
        if (request.IsValid())
        {
            if (auto* registry = FindPlaybackRegistry())
            {
                data.Playback = registry->BeginPlayback(request, id, data.Player.get());
            }
            if (!data.Playback.IsValid())
            {
                NORVES_LOG_WARNING("Cinematic", "CUTSCENE_MODE stage=bind_failed id=%s slot=%u generation=%u 再生要求をプレイヤーに結び付けられませんでした。",
                                   id.ToString().c_str(), request.Slot, request.Generation);
            }
        }
        if (!data.Player->Play(std::move(timeline), *data.Host))
        {
            // 入場に失敗したモードには Leave が呼ばれないため、ここで取り付けを戻す。
            ReleasePlayback(mapper, data);
            NORVES_LOG_ERROR("Cinematic", "CUTSCENE_MODE stage=enter_failed reason=play_failed id=%s 再生を始められませんでした。",
                             id.ToString().c_str());
            return GameModeEnterResult::Failed;
        }

        NORVES_LOG_INFO("Cinematic", "CUTSCENE_MODE stage=enter id=%s duration_ticks=%lld", id.ToString().c_str(),
                        static_cast<long long>(data.Player->GetTimeline().Duration));
        return GameModeEnterResult::Succeeded;
    }

    void CutsceneRoutine::Tick(GameModeContext& ctx, CutsceneData& data, float deltaTime)
    {
        data.ElapsedSeconds += deltaTime;
        if (!data.Player)
        {
            return;
        }

        const auto& config = data.Config;
        const auto& mapper = ctx.EngineRef.GetInputMapper();
        data.bContextPaused = data.bContextPushed && mapper.GetActiveContext() != config.InputContext;
        if (data.bContextPushed && !data.bContextPaused)
        {
            const auto skip = mapper.GetAction(config.InputContext, config.SkipAction);
            if (skip.Valid && skip.Button.HoldStarted)
            {
                data.Player->Skip();
            }
            const auto pause = mapper.GetAction(config.InputContext, config.PauseAction);
            if (pause.Valid && pause.Button.Pressed)
            {
                data.bUserPaused = !data.bUserPaused;
            }
        }
        UpdateWindowPause(ctx, data);
        UpdatePlaybackPause(data);

        if (!data.bExternalSkipSent && config.ExternalSkip.InvokeIfBound(data.ElapsedSeconds))
        {
            data.bExternalSkipSent = true;
            data.Player->Skip();
        }

        if (data.Player->IsActive())
        {
            const bool bPreparing = data.Player->GetState() == CutscenePlayerState::Preparing;
            if (config.DrivePlayer.IsBound())
            {
                config.DrivePlayer(*data.Player, deltaTime);
            }
            else
            {
                data.Player->Tick(deltaTime);
            }
            if (bPreparing)
            {
                // 準備中に受けた一時停止は、再生に入った時点で適用する。
                UpdatePlaybackPause(data);
            }
        }
        if (data.Player->IsEnded() && !data.bPopRequested)
        {
            EndTrackedPlayback(data.Playback);
            data.bPopRequested = true;
            ctx.ControllerRef.RequestPop();
            NORVES_LOG_INFO("Cinematic", "CUTSCENE_MODE stage=end reason=%s tick=%lld", GetEndReasonName(data.Player->GetState()),
                            static_cast<long long>(data.Player->GetTick()));
        }
    }

    void CutsceneRoutine::Leave(GameModeContext& ctx, CutsceneData& data, [[maybe_unused]] GameModeExitReason reason)
    {
        ReleasePlayback(ctx.EngineRef.GetInputMapper(), data);
        NORVES_LOG_INFO("Cinematic", "CUTSCENE_MODE stage=leave reason=%s", GetExitReasonName(reason));
    }

    void CutsceneRoutine::Suspend(GameModeContext&, CutsceneData& data)
    {
        if (data.Input)
        {
            data.Input->Detach();
        }
        SetModeSuspended(data, true);
        UpdatePlaybackPause(data);
        if (data.Host)
        {
            data.Host->OnModeSuspendChanged(true);
        }
        NORVES_LOG_INFO("Cinematic", "CUTSCENE_MODE stage=suspend");
    }

    void CutsceneRoutine::Resume(GameModeContext& ctx, CutsceneData& data)
    {
        if (data.Input)
        {
            data.Input->Attach(ctx.EngineRef.GetInputRouter());
        }
        data.bContextPaused = data.bContextPushed && ctx.EngineRef.GetInputMapper().GetActiveContext() != data.Config.InputContext;
        if (data.Host)
        {
            data.Host->OnModeSuspendChanged(false);
        }
        SetModeSuspended(data, false);
        UpdateWindowPause(ctx, data);
        UpdatePlaybackPause(data);
        NORVES_LOG_INFO("Cinematic", "CUTSCENE_MODE stage=resume");
    }

    CutsceneGameMode::CutsceneGameMode(const CutsceneGameModeConfig& config, const GameModeParams& params)
    {
        m_Data.Config = config;
        m_Data.Params = params;
    }

    void CutsceneGameMode::Suspend(GameModeContext& ctx)
    {
        m_Routine.Suspend(ctx, m_Data);
    }

    void CutsceneGameMode::Resume(GameModeContext& ctx)
    {
        m_Routine.Resume(ctx, m_Data);
    }

    Core::GameMode::GameModeRegistry::Creator MakeCutsceneGameModeCreator(
        Core::GameMode::GameModeId id, const CutsceneGameModeConfig& config)
    {
        if (!config.CreateHost.IsBound() || !config.LoadTimeline.IsBound())
        {
            NORVES_LOG_ERROR("Cinematic", "CUTSCENE_MODE stage=register_failed id=%s ホストの生成とタイムラインの読み込みを設定してください。",
                             id.ToString().c_str());
            return {};
        }

        if (auto* registry = FindPlaybackRegistry())
        {
            registry->SetGameModeId(id);
        }
        else
        {
            NORVES_LOG_WARNING("Cinematic", "CUTSCENE_MODE stage=register reason=missing_module id=%s Cinematic モジュールが見つからないため、スクリプトから再生できません。",
                               id.ToString().c_str());
        }

        return [config](const GameModeParams& params)
        {
            return Core::Container::MakeUnique<CutsceneGameMode>(config, params);
        };
    }

    bool RegisterCutsceneGameMode(Core::GameMode::GameModeRegistry& registry, Core::GameMode::GameModeId id,
                                  const CutsceneGameModeConfig& config)
    {
        auto creator = MakeCutsceneGameModeCreator(id, config);
        if (!creator)
        {
            return false;
        }
        registry.Register(id, std::move(creator));
        return true;
    }
} // namespace NorvesLib::Modules::Cinematic
