#pragma once

#include "Delegate/MulticastDelegate.h"
#include "Gameplay/Combat/CombatHitEvent.h"
#include "Gameplay/Combat/CombatResponseSettings.h"
#include "Gameplay/Grip/SurfaceAnchorEvents.h"
#include "Module/IModule.h"
#include "Module/ModuleRegistry.h"

#include <cstdint>

namespace NorvesLib::Modules::Gameplay
{
    class ProgressionState;
    class DefeatGate;

    namespace World
    {
        class EncounterService;
        class InteractionService;
    }

    /**
     * @brief 攻撃判定・遭遇領域・体力などのゲームプレイの汎用部分を扱うモジュール。
     * Physics へのリンクは持たない。
     */
    class IGameplayModule : public Core::Module::IModule
    {
    public:
        virtual ~IGameplayModule() = default;

        /// 敵のパターン選択などの再現用の値を取得する。既定値は 0。
        virtual uint64_t GetRunSeed() const = 0;
        /// 敵のパターン選択などの再現用の値を、run の開始時に呼び手が設定する。
        virtual void SetRunSeed(uint64_t seed) = 0;

        /// 敵の思考と攻撃の停止を要求する。所有スレッド以外からの要求と上限を超える要求は拒否する。
        /// 敵の Entity に付いた攻撃判定と、ActorId で敵の Entity を指す攻撃判定が対象になる。
        /// 停止中は対象の区間を新たに開かず、当たりも評価せず、区間の寿命と再ヒットまでの時間も進めない。
        /// 開いていた区間と命中履歴は保ち、成功した回数だけ PopEnemyPause を呼ぶと続きから評価する。
        /// ただし、停止中に Animator から区間の終わりが届いたら、停止していないときと同じくその場で区間を閉じ、
        /// 解除の後に続きを評価しない。
        virtual bool PushEnemyPause() = 0;
        /// 所有スレッドで停止要求を 1 件解除する。要求がなければ何もしない。
        virtual void PopEnemyPause() = 0;
        /// 停止要求が残っていれば true を返す。所有スレッド以外では常に false を返す。
        virtual bool IsEnemyPaused() const = 0;

        /// 所有スレッド以外の設定を無視し、不正な数値は各項目の既定値へ戻す。
        virtual void SetCombatResponseSettings(const Combat::CombatResponseSettings& settings) = 0;
        virtual const Combat::CombatResponseSettings& GetCombatResponseSettings() const = 0;

        virtual ProgressionState& GetProgressionState() = 0;
        virtual DefeatGate& GetDefeatGate() = 0;
        virtual Core::MulticastDelegate<const Combat::CombatHitEvent&>& GetOnAnyHit() = 0;
        virtual Core::MulticastDelegate<const Grip::SurfaceAnchorEvent&>& GetOnSurfaceStuck() = 0;
        virtual Core::MulticastDelegate<const Grip::SurfaceAnchorEvent&>& GetOnSurfacePulled() = 0;
        virtual Core::MulticastDelegate<const Grip::SurfaceStabRejectedEvent&>& GetOnSurfaceStabRejected() = 0;
        virtual World::EncounterService& GetEncounterService() = 0;
        virtual World::InteractionService& GetInteractionService() = 0;
    };

    /**
     * @brief Gameplay モジュールを生成して registry へ登録する。
     * @return 登録された借用ポインタ。重複時は既存モジュールの借用を返す。
     */
    IGameplayModule* RegisterGameplayModule(Core::Module::ModuleRegistry& registry);

    /**
     * @brief registry から登録済み Gameplay モジュールの借用を検索する。
     */
    IGameplayModule* FindGameplayModule(Core::Module::ModuleRegistry& registry);
}
