// 刺さった物をスキンメッシュ表面のアンカーへ追従させる。
#pragma once

#include "Animation/SkinnedSurfaceAnchor.h"
#include "Component/Component.h"
#include "Container/PointerTypes.h"
#include "Gameplay/Grip/SurfaceAnchorEvents.h"
#include "Object/EntityHandle.h"

namespace NorvesLib::Core
{
    class Entity;
    class SkeletalAssetResource;
    class World;
}

namespace NorvesLib::Core::Component
{
    class SkinnedMeshComponent;
}

namespace NorvesLib::Modules::Gameplay::Grip
{
    // 優先度 0 の見た目とソケットの更新後に走る。GR20 の GripConstraintComponent はこの値より大きくする。
    inline constexpr int16_t kSurfaceAttachTickPriority = 50;

    struct SurfaceAttachParams
    {
        Core::EntityHandle Target;
        Core::Animation::SurfaceAnchorDesc Desc;
        float DepthMeters = 0.10f;
        float InsertSeconds = 0.08f;
        float PullSeconds = 0.15f;
    };

    /// 操作と通知は GameThread 専用。取り付け状態は保存しない。
    class SurfaceAttachComponent : public Core::Component::Component
    {
        REFLECTION_CLASS(SurfaceAttachComponent, Core::Component::Component)

    public:
        void Initialize() override;
        void Finalize() override;

        /// 刺せる物のワールドスケールは一様に限る。
        /// Entity は回転後の軸に拡縮を適用するため、非一様だとアンカーの回転で刃先が offset × frame(t) の位置からずれる。
        /// ワールドスケールが非一様、ゼロ、または非有限なら false を返す。
        bool AttachToSurface(const SurfaceAttachParams& params);
        void Pull();
        void Detach(ESurfaceDetachReason reason);
        bool IsAttached() const { return m_Params.Target.IsValid(); }
        bool IsPulling() const { return m_bPulling; }
        Core::EntityHandle GetTarget() const { return m_Params.Target; }
        const Core::Animation::SurfaceAnchorDesc& GetDesc() const { return m_Params.Desc; }
        const Core::Animation::SurfaceAnchorFrame& GetAnchorFrame() const { return m_Frame; }
        const Core::Animation::SurfaceAnchorMotionSample& GetMotionSample() const { return m_MotionSample; }
        Math::Vector3 GetAnchorPosition() const { return m_Frame.Position; }
        /// 最後に評価したアンカー点を相手の Entity のローカル空間で返す。
        /// 相手の描画のワールド変換を当てると、描画中のスキンの上の点になる。
        Math::Vector3 GetAnchorLocalPosition() const { return m_AnchorLocalPosition; }
        Math::Vector3 GetAnchorNormal() const { return m_Frame.Normal; }
        Math::Vector3 GetTangentialVelocity() const { return m_MotionSample.TangentialVelocity; }
        Math::Vector3 GetSmoothedAcceleration() const { return m_MotionSample.Acceleration; }
        /// 物のワールド行列に初期アンカーの逆行列を右から掛けた、アンカー空間のオフセット。
        const Math::Matrix4x4& GetAttachOffset() const { return m_AttachOffset; }
        float GetCurrentDepth() const { return m_CurrentDepth; }

        static Math::Matrix4x4 BuildFrameMatrix(const Core::Animation::SurfaceAnchorFrame& frame);
        /// 変換の逆行列を、小さいスケールでも桁を落とさずに求める。特異・非有限なら false を返し、出力を変えない。
        static bool TryInvertTransform(const Math::Matrix4x4& matrix, Math::Matrix4x4& outInverse);
        /// 評価済みの姿勢を借りる。失敗時は出力を変えない。
        static bool TryMakePoseView(const Core::Component::SkinnedMeshComponent& mesh, const Core::Entity& owner,
                                    Core::Animation::SurfaceAnchorPoseView& outPose,
                                    const Core::SkinnedMeshResource*& outMesh);

        static void RegisterTick(Core::World& world);
        void TickAttach(float worldDeltaSeconds);

    private:
        void ClearAttachment(ESurfaceDetachReason reason, bool bNotify);

        SurfaceAttachParams m_Params;
        Core::Animation::SurfaceAnchorFrame m_Frame;
        Math::Vector3 m_AnchorLocalPosition;
        Core::Animation::SurfaceAnchorMotion m_Motion;
        Core::Animation::SurfaceAnchorMotionSample m_MotionSample;
        Math::Matrix4x4 m_AttachOffset = Math::Matrix4x4::Identity;
        Math::Matrix4x4 m_RotationOffset = Math::Matrix4x4::Identity;
        Math::Vector3 m_PropScale = Math::Vector3::One;
        // Finalize の前に Outer が外れるため、固定を取った World と通知用の ID を覚える。
        Core::World* m_LodLockWorld = nullptr;
        uint64_t m_PropEntityId = 0;
        uint64_t m_TargetEntityId = 0;
        uint64_t m_MeshComponentId = 0;
        // 同じコンポーネントで骨格資産が替わったことを見分けるために覚える。資産の寿命は延ばさない。
        Core::Container::TWeakPtr<Core::SkeletalAssetResource> m_SkeletalAsset;
        uint64_t m_LodLockEpoch = 0;
        float m_CurrentDepth = 0.0f;
        float m_ElapsedSeconds = 0.0f;
        float m_PullStartDepth = 0.0f;
        bool m_bPulling = false;
        bool m_bSocketHandoffInProgress = false;
    };
} // namespace NorvesLib::Modules::Gameplay::Grip
