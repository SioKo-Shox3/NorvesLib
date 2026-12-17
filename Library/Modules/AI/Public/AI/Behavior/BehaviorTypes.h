// 動物の行動に渡す判断材料と、行動が返す移動・姿勢・視線の要求を定義する。
#pragma once

#include "AI/Behavior/Blackboard.h"
#include "Container/Span.h"
#include "Container/StringView.h"
#include "Math/Vector3.h"
#include "Object/EntityHandle.h"
#include "Random/RandomStream.h"
#include "Text/IdentityPool.h"
#include <cstdint>

namespace NorvesLib::Modules::AI
{
    enum class EAnimalStance : uint8_t
    {
        Stand, ///< 立つ。
        Alert, ///< 警戒する。
        Sit,   ///< 座る。
        Lie,   ///< 伏せる。
        Cower  ///< 身をすくめる。
    };
    inline constexpr uint32_t kAnimalStanceCount = 5;

    /// 姿勢の設定名を返す。範囲外の値には空文字列を返す。
    inline const char* GetAnimalStanceName(EAnimalStance stance)
    {
        static constexpr const char* names[] = {"stand", "alert", "sit", "lie", "cower"};
        static_assert(sizeof(names) / sizeof(names[0]) == kAnimalStanceCount);
        const auto index = static_cast<uint32_t>(stance);
        return index < kAnimalStanceCount ? names[index] : "";
    }

    /// 姿勢の設定名を小文字で照合する。未知の名前なら出力を変更しない。
    inline bool TryParseAnimalStance(Core::Container::AnsiStringView name, EAnimalStance& out)
    {
        if (name.empty())
        {
            return false;
        }
        for (uint32_t i = 0; i < kAnimalStanceCount; ++i)
        {
            const auto stance = static_cast<EAnimalStance>(i);
            if (name == Core::Container::AnsiStringView(GetAnimalStanceName(stance)))
            {
                out = stance;
                return true;
            }
        }
        return false;
    }

    enum class EBehaviorGoalKind : uint8_t
    {
        Idle,         ///< 待機する。
        MoveTo,       ///< 指定位置へ移動する。
        KeepDistance, ///< 対象との距離を指定範囲に保つ。
        Flee,         ///< 対象から逃げる。
        Wander        ///< 目的地を決めずに歩き回る。
    };

    struct BehaviorLookTarget
    {
        bool bValid = false; ///< 視線の向け先があるか。
        Math::Vector3 Position; ///< 視線を向けるワールド位置（m）。
        uint64_t EntityObjectId = 0; ///< 見る対象の ObjectId。0 なら Position を見る。
    };

    struct BehaviorOutput
    {
        Math::Vector3 Goal; ///< MoveTo の目的地（ワールド座標、m）。
        Core::EntityHandle GoalEntity; ///< 距離を保つ相手、または逃げる相手。未指定なら無効。
        EBehaviorGoalKind GoalKind = EBehaviorGoalKind::Idle; ///< 操舵に要求する移動の種類。
        float MinDistance = 0.0f; ///< 対象との距離の下限（m、0 以上）。
        float MaxDistance = 0.0f; ///< 対象との距離の上限（m、MinDistance 以上）。
        float StopRadius = 0.3f; ///< 目的地の周囲で停止する半径（m、0 以上）。
        float SpeedScale = 1.0f; ///< 最大速度の倍率。1 が等速で、適用時に 0.1〜2 に収める。
        EAnimalStance StanceRequest = EAnimalStance::Stand; ///< 行動が求める姿勢。
        BehaviorLookTarget LookTarget; ///< 行動が指定する視線の向け先。
        float Urgency = 0.0f; ///< 行動の緊急度（0〜1）。
    };

    struct AffinityValues
    {
        float Trust = 0.0f; ///< 信頼の度合い（0〜1）。
        float Fear = 0.0f; ///< 恐れの度合い（0〜1）。
        float Curiosity = 0.0f; ///< 好奇心の強さ（0〜1）。
        float Familiarity = 0.0f; ///< 慣れの度合い（0〜1）。
    };

    /// 好感の値から決めた、対象との距離や表情の目標値。
    struct AffinityMapOutput
    {
        float DistanceMin = 2.0f; ///< 好む距離の下限（m、0 以上）。
        float DistanceMax = 4.0f; ///< 好む距離の上限（m、DistanceMin より大きい）。
        float ApproachSpeedScale = 1.0f; ///< 接近時の速度の倍率（0 より大きく 4 以下）。
        float GazeWeight = 0.5f; ///< 対象に視線を向ける重み（0〜1）。
        float GazeHoldMin = 1.2f; ///< 見つめる時間の下限（秒、0 より大きい）。
        float GazeHoldMax = 2.5f; ///< 見つめる時間の上限（秒、GazeHoldMin 以上 30 以下）。
        float GazeAvertMin = 1.0f; ///< 視線をそらす時間の下限（秒、0 より大きい）。
        float GazeAvertMax = 2.0f; ///< 視線をそらす時間の上限（秒、GazeAvertMin 以上 30 以下）。
        float BodyAngle = 0.0f; ///< 対象に対する体の向き（0〜π rad）。0 は正対、π/2 は横向き。
        float TailPose = 0.0f; ///< 尾の姿勢（−1〜1）。
        float EarPose = 0.0f; ///< 耳の姿勢（−1〜1）。
        float HeadLowering = 0.0f; ///< 頭を下げる度合い（0〜1）。
    };

    /// 判断時点でひとつの対象について分かっている情報。
    struct BrainTargetView
    {
        Core::Identity Slot; ///< 対象を割り当てたスロットの名前。
        Core::EntityHandle Entity; ///< 対象のハンドル。未割り当てなら無効。
        uint64_t ObjectId = 0; ///< 知覚の記憶を引く対象の番号。未割り当てなら 0。
        bool bVisible = false; ///< 直近の知覚更新で視覚の刺激があったか。
        float Strength = 0.0f; ///< 各感覚の刺激のうち最大の強さ（0〜1）。
        float Awareness = 0.0f; ///< 対象に気づいている度合い（0〜1）。
        Math::Vector3 LastKnownPos; ///< 最後に分かった対象のワールド位置（m）。
        bool bHasLastKnownPos = false; ///< LastKnownPos を使えるか。
        float SinceSeconds = 0.0f; ///< 最後に感じてからの秒数。記憶に無ければ 1e6。
        float Distance = -1.0f; ///< LastKnownPos までの水平距離（m）。不明なら −1。
        Math::Vector3 Velocity; ///< 対象の水平速度（m/s）。
        float Speed = 0.0f; ///< 対象の水平の速さ（m/s、0 以上）。
        float ApproachSpeed = 0.0f; ///< 水平距離が縮まる速さ（m/s）。近づく向きが正。
        float StillSeconds = 0.0f; ///< 速さが 0.2 m/s 未満のまま続いた秒数。
    };

    struct BrainNoiseView
    {
        bool bHeard = false; ///< 直近の判断で騒音を聞いたか。
        Math::Vector3 Position; ///< 音源の推定位置（ワールド座標、m）。
        float BearingRad = 0.0f; ///< 個体の前方を 0、上から見て右回りを正とする方位（rad、−π より大きく π 以下）。
        float Strength = 0.0f; ///< 騒音の強さ（0〜1）。
    };

    /// ひとつの行動判断に使う情報。黒板・対象の一覧・乱数は個体から借りる。
    struct BrainContext
    {
        Blackboard* Board = nullptr; ///< 個体の黒板。未設定なら nullptr。
        Core::Container::Span<const BrainTargetView> Targets; ///< 判断時点の対象の一覧。対象が無ければ空。
        Core::Identity TargetSlot; ///< 注目するスロット名。空なら先頭の対象を使う。
        AffinityValues Affinity; ///< 現在の好感の各値（0〜1）。
        AffinityMapOutput Mapped; ///< 好感から決めた距離・速度・表情の目標値。
        Math::Vector3 SelfPosition; ///< 自分のワールド位置（m）。
        Math::Vector3 SelfForward; ///< 自分の前方を示す方向ベクトル。
        Core::EntityHandle Self; ///< 自分のハンドル。未設定なら無効。
        BrainNoiseView Noise; ///< 直近の判断で最も強かった騒音。
        float DeltaSeconds = 0.0f; ///< 前回の判断からの経過時間（秒、0 以上）。
        float TimeInState = 0.0f; ///< 現在の葉の状態に入ってからの経過時間（秒、0 以上）。
        NorvesLib::Random::RandomStream* Rng = nullptr; ///< 個体ごとの乱数生成器。未設定なら nullptr。

        /// 空のスロット名なら先頭を返す。該当する対象が無ければ nullptr。
        const BrainTargetView* FindTarget(Core::Identity slot) const
        {
            if (!slot.IsValid())
            {
                return Targets.empty() ? nullptr : &Targets[0];
            }
            for (const auto& target : Targets)
            {
                if (target.Slot == slot)
                {
                    return &target;
                }
            }
            return nullptr;
        }

        /// 現在注目している対象を返す。
        const BrainTargetView* GetFocus() const { return FindTarget(TargetSlot); }

        /// 状態機械が次の判断で適用する遷移先を指定する。最後の要求だけを残す。
        void RequestState(Core::Identity stateName) { m_StateRequest = stateName; }
        bool HasStateRequest() const { return m_StateRequest.IsValid(); }
        Core::Identity GetStateRequest() const { return m_StateRequest; }
        void ClearStateRequest() { m_StateRequest = Core::Identity{}; }

    private:
        Core::Identity m_StateRequest; ///< 要求した遷移先の状態名。空なら要求なし。
    };

    /// 状態機械が行動を開始・更新・終了するときに呼ぶ。
    class IBehavior
    {
    public:
        virtual ~IBehavior() = default;
        /// 状態に入ったときに呼ぶ。
        virtual void Enter(BrainContext&) {}
        /// 判断ごとに移動・姿勢・視線の要求を返す。
        virtual BehaviorOutput Update(BrainContext&) = 0;
        /// 状態を離れるときに呼ぶ。
        virtual void Exit(BrainContext&) {}
    };
}
