// カットシーン中の敵の停止を要求し、無効にした攻撃判定を記録する。
#pragma once

#include "Container/VariableArray.h"
#include "Object/EntityHandle.h"

namespace NorvesLib::Core
{
    class World;
}

namespace NorvesLib::Modules::Gameplay
{
    class IGameplayModule;
}

namespace Game::Cutscene
{
    /// GameThread 専用。デストラクタは World に触れないため、呼び出し側で End を呼ぶ。
    class CutsceneEnemyPause final
    {
    public:
        CutsceneEnemyPause() = default;
        CutsceneEnemyPause(const CutsceneEnemyPause&) = delete;
        CutsceneEnemyPause& operator=(const CutsceneEnemyPause&) = delete;

        /// 敵の思考と攻撃の停止を要求し、敵と同じ Entity の攻撃判定を無効にする。
        /// 開いていた攻撃判定はここで閉じる。攻撃の区間と命中履歴は End で復元しない。
        /// 停止中に再度呼んでも何もしない。
        void Begin(NorvesLib::Core::World& world);

        /// 停止中に現れた敵の攻撃判定も無効にする。停止中でなければ何もしない。
        void Refresh(NorvesLib::Core::World& world);

        /// 同じ World で無効にした攻撃判定だけを戻し、今回の停止要求を解除する。
        void End(NorvesLib::Core::World& world);

        [[nodiscard]] bool IsActive() const { return m_bActive; }

    private:
        void DisableEnemyHitboxes(NorvesLib::Core::World& world);

        struct PausedHitbox
        {
            uint64_t ObjectId;
            NorvesLib::Core::EntityHandle Handle;
            uint64_t ComponentId;
        };

        NorvesLib::Core::Container::VariableArray<PausedHitbox> m_PausedHitboxes;
        // 停止要求を受け付けたモジュールとの照合にだけ使う。
        NorvesLib::Modules::Gameplay::IGameplayModule* m_PausedModule = nullptr;
        bool m_bActive = false;
    };
} // namespace Game::Cutscene
