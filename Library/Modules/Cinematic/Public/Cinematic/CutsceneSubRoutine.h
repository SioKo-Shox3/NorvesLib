// 最上段の GameMode に並走する短いカットシーンを定義する。
#pragma once

#include "Cinematic/CutscenePlayer.h"
#include "Container/PointerTypes.h"
#include "GameMode/ISubRoutine.h"

namespace NorvesLib::Modules::Cinematic
{
    /// 最上段の GameMode を止めずに並走するカットシーン。GameThread 専用。
    /// ホストを所有し、プレイヤーの破棄後に解放する。
    /// RequestPopSubRoutine は末尾を外すため、積んだ側が IsFinished とこのサブルーチンの位置を確認して外す。
    /// 所属する GameMode の Suspend 中は Tick が呼ばれず、再生時刻は止まる。Suspend だけでは音声は止まらない。
    /// SimulationPauseState で一時停止の理由として FocusLost または Minimized が有効な間は、
    /// 音声や動画とともに再生時刻も止まる。
    /// 表示設定の bPauseOnFocusLoss が false なら、フォーカスを失っただけでは再生は止まらない。
    class CutsceneSubRoutine final : public Core::GameMode::ISubRoutine
    {
    public:
        CutsceneSubRoutine(Timeline timeline, Core::Container::TUniquePtr<ICutsceneHost> host,
                           const CutscenePlayerSettings& settings = {});
        ~CutsceneSubRoutine() override;

        void Enter(Core::GameMode::GameModeContext& ctx) override;
        /// 通常は GameMode から受け取った経過秒数（時間倍率を掛ける前）で再生を進める。
        /// 一時停止の理由として FocusLost または Minimized が有効な間は、経過時間を 0 秒として再生の準備を進める。
        /// 呼び出し側が設定した一時停止は解除しない。
        void Tick(Core::GameMode::GameModeContext& ctx, float deltaTime) override;
        void Leave(Core::GameMode::GameModeContext& ctx) override;
        const char* DebugName() const override { return "CutsceneSubRoutine"; }

        /// 完了・スキップ・中断で終了したか、開始できなかったら true を返す。
        [[nodiscard]] bool IsFinished() const;
        [[nodiscard]] CutscenePlayer& GetPlayer();
        [[nodiscard]] const CutscenePlayer& GetPlayer() const;

    private:
        Core::Container::TUniquePtr<ICutsceneHost> m_Host;
        CutscenePlayer m_Player;
        Timeline m_Timeline;
        bool m_bStarted = false;
        bool m_bStartFailed = false;
    };
} // namespace NorvesLib::Modules::Cinematic
