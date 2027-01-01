// 固定歩ごとに接地中の移動を集め、踏み跡の線分として記録する。
#pragma once

#include "Component/Component.h"

namespace NorvesLib::Core::Vegetation
{
    class TrailDepositQueue;
    class Vegetation;
}

namespace NorvesLib::Core::Component
{
    class TrailDepositGatherer;

    // 有効・無効は基底の bEnabled で切り替える。
    class TrailDepositComponent : public Component
    {
        REFLECTION_CLASS(TrailDepositComponent, Component)

    public:
        TrailDepositComponent();
        explicit TrailDepositComponent(const FieldInitializer* initializer);
        explicit TrailDepositComponent(const IUnknown* sourceObject);
        ~TrailDepositComponent() override;

        void Finalize() override;
        void OnDisabled() override;
        void OnOwnerDeactivated() override;

        // 跳ぶ物や落ちる物、丸い底の体で斜面を進む物には、移動を制御する側の接地判定を渡す。
        // 固定歩の終わりに判定が true でも、足元と地面の高さを照合する。
        // nullptr では低い跳躍と接地を見分けにくいため、許容値を狭くする。
        // 丸い底の体は斜面で足元が少し浮くので、判定を渡さないと跡が途切れることがある。
        using GroundedCheck = bool (*)(const Entity& owner);
        void SetGroundedCheck(GroundedCheck check);

        // 歩と歩の間だけ Tick を止めて動かすと休止を検知できないため、その場合も呼ぶ。
        // 短い瞬間移動でも、直前の歩までの移動を残して次の歩との間を切る。
        void MarkTeleported();

        // 升目の一辺と幅の大きい方だけ進む間に、通る各升目へ足す強さ。凍結や飽和で減る前の値。既定は 0.02（仮）。
        PROPERTY(float, Weight)
        // 踏み跡の幅（m）。既定は 0.5（仮）。
        PROPERTY(float, Width)
        // 同じ番号で 1 日の上限を分け合う。既定の 0 も一つの通り手。作り直しても同じ通り手として扱うには、変わらない番号を入れる。
        PROPERTY(uint64_t, WalkerId)
        // 持ち主の原点から足元までの高さ（m）。既定は 0。原点が中心にある場合は足元までの高さを入れる。
        PROPERTY(float, GroundOffset)
        // 接地判定を渡したときに許す、足元と地面の高さの差（m）。既定は 0.15（仮）。
        PROPERTY(float, GroundTolerance)
        // 接地判定を渡さず、地面の照会だけで決めるときの許容値（m）。既定は 0.02（仮）。
        PROPERTY(float, GroundToleranceWithoutCheck)
        // 固定歩の間の 3 次元の移動がこの距離（m）を超えたら瞬間移動とみなす。既定は 3.0（仮）。
        // 可変更新の移動は 1 フレーム分が一つの歩にまとまるため、遅いフレームの移動距離より大きくする。
        PROPERTY(float, TeleportDistance)

    protected:
        void OnEcsRowAttached() override;
        void OnEcsRowDetaching() override;

    private:
        friend class TrailDepositGatherer;
        void SetDefaults();
        void Unregister();
        bool Validate(const Math::Vector3& position);
        bool IsGrounded(const Entity& owner, const Math::Vector3& position) const;
        void Sample();
        void EndSegment();

        TrailDepositGatherer* m_Gatherer = nullptr;
        GroundedCheck m_GroundedCheck = nullptr;
        Math::Vector3 m_PreviousPosition{};
        bool m_bContinuing = false;
        bool m_bWarnedInvalid = false;
    };

    // Vegetation が所有し、持ち主がエンジンの World にいる間だけ部品を借りる。
    class TrailDepositGatherer
    {
    public:
        explicit TrailDepositGatherer(Vegetation::TrailDepositQueue& queue) : m_Queue(queue)
        {
        }
        ~TrailDepositGatherer();
        TrailDepositGatherer(const TrailDepositGatherer&) = delete;
        TrailDepositGatherer& operator=(const TrailDepositGatherer&) = delete;

    private:
        friend class TrailDepositComponent;
        friend class Vegetation::Vegetation;
        void Register(TrailDepositComponent& component);
        void Unregister(TrailDepositComponent& component);
        void EnsureFixedEnd();
        void DiscardHistory();

        Vegetation::TrailDepositQueue& m_Queue;
        Container::VariableArray<TrailDepositComponent*> m_Components;
        size_t m_ReadyCount = 0;
        bool m_bWarnedRegistration = false;
    };
}
