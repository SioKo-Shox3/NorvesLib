// 全画面のカットシーンを再生するゲームモードと登録用の設定を定義する。
#pragma once

#include "Cinematic/CutscenePlaybackRegistry.h"
#include "Cinematic/CutscenePlayer.h"
#include "Container/PointerTypes.h"
#include "Delegate/Delegate.h"
#include "GameMode/GameModeRegistry.h"
#include "GameMode/TGameMode.h"

namespace NorvesLib::Modules::Cinematic
{
    /// CutsceneMode の Enter でホストを作る。nullptr なら Enter は失敗する。
    using CutsceneHostFactory = Core::Delegate<Core::Container::TUniquePtr<ICutsceneHost>, Core::GameMode::GameModeContext&>;
    /// CutsceneId からタイムラインを読み、成功で true を返す。
    using CutsceneTimelineLoader = Core::Delegate<bool, const Core::Identity&, Timeline&>;
    /// CutsceneMode の Enter からの経過秒（倍率を掛ける前）を受け、true でスキップを要求する。
    using CutsceneExternalSkip = Core::Delegate<bool, double>;
    /// 活動中のプレイヤーとゲームの時間倍率を掛ける前の経過秒数を受け取る。
    using CutscenePlayerDriver = Core::Delegate<void, CutscenePlayer&, float>;

    struct CutsceneGameModeConfig
    {
        CutsceneHostFactory CreateHost;      // 必須
        CutsceneTimelineLoader LoadTimeline; // 必須
        CutscenePlayerSettings PlayerSettings;
        Core::Identity InputContext;         // 再生中に積む入力の文脈
        Core::Identity SkipAction;           // 長押しが成立したフレームでスキップ
        Core::Identity PauseAction;          // 押したフレームで一時停止と再開を切り替える
        CutsceneExternalSkip ExternalSkip;   // 任意
        /// 設定すると Tick の代わりに呼ばれる。準備中（Preparing）もこの関数からプレイヤーの Tick を呼んで進める。
        /// 再生時刻はこの関数が管理する。
        /// 一時停止の理由として FocusLost または Minimized が有効な間も、モード側では再生を止めない。
        CutscenePlayerDriver DrivePlayer;
    };

    class CutsceneInputController;

    /// CutsceneMode の状態。ホストはプレイヤーの破棄後に解放する。
    struct CutsceneData
    {
        CutsceneData();
        ~CutsceneData();
        CutsceneData(const CutsceneData&) = delete;
        CutsceneData& operator=(const CutsceneData&) = delete;

        CutsceneGameModeConfig Config;
        Core::GameMode::GameModeParams Params;
        Core::Container::TUniquePtr<ICutsceneHost> Host;
        Core::Container::TUniquePtr<CutscenePlayer> Player;
        CutscenePlaybackHandle Playback;
        Core::Container::TUniquePtr<CutsceneInputController> Input;
        double ElapsedSeconds = 0.0;
        bool bContextPushed = false;
        bool bPopRequested = false;
        bool bUserPaused = false;    // 一時停止の入力で止めた
        bool bSuspendPaused = false; // 上に別のモードが積まれた
        bool bContextPaused = false; // カットシーンの入力の文脈が最上段にない
        // SimulationPauseState で一時停止の理由として FocusLost または Minimized が有効な間は true。
        // DrivePlayer を設定した場合は常に false。
        // 表示設定の bPauseOnFocusLoss が false なら、フォーカスを失っただけでは再生は止まらない。
        bool bWindowPaused = false;
        bool bExternalSkipSent = false;
    };

    class CutsceneRoutine
    {
    public:
        static constexpr const char* DebugName = "CutsceneMode";
        Core::GameMode::GameModeEnterResult Enter(Core::GameMode::GameModeContext& ctx, CutsceneData& data);
        void Tick(Core::GameMode::GameModeContext& ctx, CutsceneData& data, float deltaTime);
        void Leave(Core::GameMode::GameModeContext& ctx, CutsceneData& data, Core::GameMode::GameModeExitReason reason);
        void Suspend(Core::GameMode::GameModeContext& ctx, CutsceneData& data);
        void Resume(Core::GameMode::GameModeContext& ctx, CutsceneData& data);
    };

    /// 全画面のカットシーンを再生する。RequestPush で積み、終了時に RequestPop を要求する。GameThread 専用。
    class CutsceneGameMode final : public Core::GameMode::TGameMode<CutsceneRoutine, CutsceneData>
    {
    public:
        CutsceneGameMode(const CutsceneGameModeConfig& config, const Core::GameMode::GameModeParams& params);
        void Suspend(Core::GameMode::GameModeContext& ctx) override;
        void Resume(Core::GameMode::GameModeContext& ctx) override;
    };

    /// カットシーンの生成関数を作る。必須のデリゲートが未束縛ならエラーを記録して空の生成関数を返す。
    [[nodiscard]] Core::GameMode::GameModeRegistry::Creator MakeCutsceneGameModeCreator(
        Core::GameMode::GameModeId id, const CutsceneGameModeConfig& config);

    /// id に CutsceneGameMode を登録する。必須のデリゲートが未束縛ならエラーを記録して false を返す。
    bool RegisterCutsceneGameMode(Core::GameMode::GameModeRegistry& registry, Core::GameMode::GameModeId id,
                                  const CutsceneGameModeConfig& config);
} // namespace NorvesLib::Modules::Cinematic
