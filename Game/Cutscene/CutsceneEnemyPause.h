// カットシーンの開始時と再生中に止めた敵の思考と攻撃判定を記録する。
#pragma once

#include "Container/VariableArray.h"
#include "Object/EntityHandle.h"

namespace NorvesLib::Core
{
    class World;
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

        /// World 内の EnemyComponent（派生を含む）の Tick を止め、同じ Entity の攻撃判定を無効にする。
        /// 開いていた攻撃判定はここで閉じる。攻撃の区間と命中履歴は End で復元しない。
        /// 停止中に再度呼んでも何もしない。
        void Begin(NorvesLib::Core::World& world);

        /// 停止中に現れた敵の Tick と攻撃判定を Begin と同じ条件で止める。停止中でなければ何もしない。
        void Refresh(NorvesLib::Core::World& world);

        /// 同じ World で Begin と Refresh が止めたものだけを再び有効にする。停止中でなければ何もしない。
        void End(NorvesLib::Core::World& world);

        [[nodiscard]] bool IsActive() const { return m_bActive; }

    private:
        void PauseEnemies(NorvesLib::Core::World& world);

        enum class EKind : uint8_t
        {
            EnemyTick,
            Hitbox
        };

        struct PausedComponent
        {
            uint64_t ObjectId;
            NorvesLib::Core::EntityHandle Handle;
            uint64_t ComponentId;
            EKind Kind;
        };

        NorvesLib::Core::Container::VariableArray<PausedComponent> m_Paused;
        bool m_bActive = false;
    };
} // namespace Game::Cutscene
