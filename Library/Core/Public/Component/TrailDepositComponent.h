// 固定歩ごとに接地中の移動を集め、踏み跡の線分として記録する。
#pragma once

#include "Component/Component.h"
#include "Vegetation/TrailDepositQueue.h"

namespace NorvesLib::Core::Vegetation
{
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

        // 跳ぶ・落ちる物では、移動を制御する側の接地判定を渡す。固定歩の終わりに毎回呼ぶ。
        // true でも地面の高さを確かめる。既定の nullptr に戻すと地面の照会だけで決める。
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
        // 足元と地面の高さの差の許容値（m）。既定は 0.15（仮）。
        // 照会だけでは低い跳躍と接地を見分けられないので狭くする。丸い底の体は斜面で足元が少し浮くので 0 にはしない。
        PROPERTY(float, GroundTolerance)
        // 固定歩の間の 3 次元の移動がこの距離（m）を超えたら瞬間移動とみなす。既定は 3.0（仮）。
        // 可変更新の移動は 1 フレーム分が一つの歩にまとまるため、遅いフレームの移動距離より大きくする。
        PROPERTY(float, TeleportDistance)
        // 静止中の揺れを拾わないよう、水平にこの距離（m）進むまで線分をまとめる。既定は 0.05（仮）。
        PROPERTY(float, MinDistance)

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
        void FlushRemainder();
        void ClearRemainder();
        void EndSegment();

        TrailDepositGatherer* m_Gatherer = nullptr;
        GroundedCheck m_GroundedCheck = nullptr;
        Vegetation::TrailDepositQueue::PendingSegment m_Pending{};
        float m_PreviousY = 0.0f;
        bool m_bContinuing = false;
        bool m_bWarnedInvalid = false;
    };

    // Vegetation が所有し、持ち主がエンジンの World にいる間だけ部品を借りる。
    class TrailDepositGatherer
    {
    public:
        explicit TrailDepositGatherer(Vegetation::TrailDepositQueue& queue) : m_Queue(queue)
        {
            m_Queue.m_Gatherer = this;
        }
        ~TrailDepositGatherer();
        TrailDepositGatherer(const TrailDepositGatherer&) = delete;
        TrailDepositGatherer& operator=(const TrailDepositGatherer&) = delete;

    private:
        friend class TrailDepositComponent;
        friend class Vegetation::Vegetation;
        friend class Vegetation::TrailDepositQueue;
        void AppendRemainders(Container::VariableArray<Vegetation::TrailDepositQueue::PendingSegment>& segments, bool consume);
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
