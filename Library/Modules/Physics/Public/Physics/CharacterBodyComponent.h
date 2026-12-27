#pragma once
#include "Component/Component.h"
#include "Delegate/MulticastDelegate.h"
#include "Physics/CharacterBodyTypes.h"
namespace NorvesLib::Modules::Physics
{
    class PhysicsModule;
    // 親Entityなしのroot上で、縦capsule ColliderとKinematic RigidBodyを使う。依存componentを所有しない。
    // capsuleの中心はEntityの真上に置く。形状・局所姿勢はCollider側で設定する。
    class CharacterBodyComponent : public Core::Component::Component
    {
        REFLECTION_CLASS(CharacterBodyComponent, Core::Component::Component)
      public:
        EPhysicsResult SetSettings(const CharacterBodySettings& settings);
        const CharacterBodySettings& GetSettings() const
        {
            return m_Settings;
        }
        // 指定速度は次の変更まで保持する。鉛直成分にも別途GravityScaleの重力を加える。
        EPhysicsResult SetDesiredVelocity(const Math::Vector3& worldVelocity);
        EPhysicsResult Jump(float upwardSpeed);
        // Game側でコヨーテ等の許可判定を済ませた発射口。空中でも鉛直速度を設定する。
        EPhysicsResult LaunchVertical(float upwardSpeed);
        EPhysicsResult SetDriveMode(CharacterDriveMode mode);
        CharacterDriveMode GetDriveMode() const
        {
            return m_DriveMode;
        }
        // 依存が揃うまで要求を保持し、選択した駆動方式のステップで積算した変位と回転を適用する。
        // Walking では衝突を考慮し、External では衝突を考慮せずに適用する。Teleport は最後の要求を使う。
        // モード変更・EndPlay・依存コンポーネントの破棄で保留入力を破棄し、問い合わせの失敗を状態に記録する。
        EPhysicsResult MoveDelta(const Math::Vector3& worldDisplacement, float worldYaw = 0);
        // 瞬間移動自体は速度に含めない。同stepの入力移動と重力は通常どおり適用する。
        EPhysicsResult Teleport(const Math::Vector3& worldPosition);
        // 切り替え時は保留入力を破棄する。External では要求速度・重力・足場の運搬を使わない。
        EPhysicsResult SetMovementMode(CharacterMovementMode mode);
        CharacterMovementMode GetMovementMode() const
        {
            return m_Mode;
        }
        const CharacterBodyState& GetState() const
        {
            return m_State;
        }
        // 各実行stepの直前。固定catch-upでもstepごとにmodelを進める。
        // callback後にcomponent identityを再確認し、削除・mode変更時は古い対象を使わない。
        Core::MulticastDelegate<float> BeforeSimulation;
        Core::MulticastDelegate<const CharacterBodyState&> OnLanded;
        void Initialize() override;
        // root motionだけAnimation後へ移す。切替はMovement群でそのframe分を確定する。
        void SetVariableTickAfterAnimation(bool enabled)
        {
            m_bVariableAfterAnimation = enabled;
        }
        uint64_t GetMotionGeneration() const
        {
            return m_MotionGeneration;
        }
        // 次の2つの世代は同じ要求の直後に取得した GetMotionGeneration() と比べる。記録がなければ 0。
        // 最後に瞬間移動で位置を移したステップの世代。成否は問わない。
        uint64_t GetTeleportMovedGeneration() const
        {
            return m_TeleportMovedGeneration;
        }
        // 瞬間移動を適用したステップのうち、最後に成功したステップの世代。
        uint64_t GetTeleportSucceededGeneration() const
        {
            return m_TeleportSucceededGeneration;
        }
        // 可変の更新の本体。物理モジュールが World の順序付きの系へ Movement・PoseFinalize の群として登録する。
        // Movement: root motion を Animation の後へ移さないフレームはここで要求を出す
        void TickMovementGroup(float dt);
        // PoseFinalize: Animation の後へ移したフレームだけ要求を出す
        void TickPoseFinalizeGroup(float dt);
        // 固定ステップ 1 歩の要求。物理モジュールが段 FixedTick に登録したシステムが、物理の一歩の前に呼ぶ
        void TickFixedStep(float dt);
        void EndPlay() override;
        void Finalize() override;

      private:
        friend class PhysicsModule;
        void RequestSimulation(float dt, CharacterDriveMode mode);
        void ResetMotion(bool clearIntent);
        void ResetSimulationState();
        CharacterBodySettings m_Settings;
        CharacterBodyState m_State;
        CharacterDriveMode m_DriveMode = CharacterDriveMode::Fixed;
        bool m_bBeforeSimulationActive = false;
        bool m_bVariableAfterAnimation = false, m_bFrameAfterAnimation = false;
        uint64_t m_MotionGeneration = 1;
        uint64_t m_TeleportMovedGeneration = 0;
        uint64_t m_TeleportSucceededGeneration = 0;
        bool m_bLaunch = false;
        CharacterMovementMode m_Mode = CharacterMovementMode::Walking;
        Math::Vector3 m_DesiredVelocity;
        // 足場の離脱後は水平速度を空中で保つ。
        Math::Vector3 m_InheritedVelocity = {};
        Math::Vector3 m_PendingDisplacement;
        Math::Vector3 m_PendingTeleport;
        Math::Vector3 m_AnchorLocal;
        Math::Vector3 m_PreviousAnchorWorld;
        Core::Scene::ColliderHandle m_BoundCollider;
        Core::Scene::BodyHandle m_BoundBody;
        float m_PendingYaw = 0, m_JumpSpeed = 0, m_VerticalSpeed = 0, m_PlatformYaw = 0;
        bool m_bJump = false, m_bTeleport = false, m_bFixedRequest = false;
        bool m_bAnchor = false, m_bLandedEvent = false, m_bTeleportedStep = false;
    };
} // namespace NorvesLib::Modules::Physics
