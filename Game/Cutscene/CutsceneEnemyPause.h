// カットシーンの開始と終了に合わせて Gameplay に敵の停止と解除を要求する。
#pragma once

namespace NorvesLib::Modules::Gameplay
{
    class IGameplayModule;
}

namespace Game::Cutscene
{
    /// GameThread 専用。Gameplay は同じ停止の印で敵の思考と攻撃判定の両方を止める。
    /// 停止中も、開いていた攻撃の区間と命中履歴は保たれる。
    /// ただし、停止中に Animator から区間の終わりが届いた区間は、その場で閉じる。
    class CutsceneEnemyPause final
    {
    public:
        CutsceneEnemyPause() = default;
        CutsceneEnemyPause(const CutsceneEnemyPause&) = delete;
        CutsceneEnemyPause& operator=(const CutsceneEnemyPause&) = delete;

        /// 敵の停止を一度だけ要求する。End までは再度呼んでも何もしない。
        void Begin();

        /// 要求を受け付けたモジュールが変わっていなければ、今回の停止だけを解除する。
        /// 最後の停止要求が解除されると、Gameplay は停止中に閉じなかった区間の続きから当たりを評価する。
        void End();

    private:
        // 停止要求を受け付けたモジュールとの照合にだけ使う。
        NorvesLib::Modules::Gameplay::IGameplayModule* m_PausedModule = nullptr;
        // 要求が通らなかった場合も End までは再要求しない。
        bool m_bActive = false;
    };
} // namespace Game::Cutscene
