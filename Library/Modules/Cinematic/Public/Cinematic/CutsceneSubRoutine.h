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
    /// 所属段の Suspend 中は Tick が来ないため、演出の時刻は止まる。再生中の音声は流れ続ける。
    class CutsceneSubRoutine final : public Core::GameMode::ISubRoutine
    {
    public:
        CutsceneSubRoutine(Timeline timeline, Core::Container::TUniquePtr<ICutsceneHost> host,
                           const CutscenePlayerSettings& settings = {});
        ~CutsceneSubRoutine() override;

        void Enter(Core::GameMode::GameModeContext& ctx) override;
        /// GameMode から渡された時間倍率適用前の経過秒数で再生を進める。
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
