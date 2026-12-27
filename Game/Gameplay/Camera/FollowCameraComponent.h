// カメラは目標を弱参照し、毎フレーム解決する。参照が切れたらロックを外す。
// アンカーの持ち主はカメラより先に破棄してよい。組み込みの目標もEntityは所有しない。
#pragma once
#include "Asset/TextAssetReloadTracker.h"
#include "Camera/CameraCollisionSolver.h"
#include "Camera/LockOnTarget.h"
#include "Container/PointerTypes.h"
#include "Component/SpringArmComponent.h"
#include "Gameplay/Camera/FollowCameraProfile.h"
#include "Input/InputMapper.h"
#include "Math/Transform.h"
#include "Scene/PhysicsQueryTypes.h"
namespace NorvesLib::Core
{
    class World;
}
namespace NorvesLib::Core::Scene
{
    class SceneQuery;
}
namespace Game::Gameplay
{
    // LookはInput群、補間済対象への追従はCamera群で行う。固定更新では駆動しない。
    class FollowCameraComponent : public NorvesLib::Core::Component::SpringArmComponent
    {
        REFLECTION_CLASS(FollowCameraComponent, NorvesLib::Core::Component::SpringArmComponent)
      public:
        void Initialize() override;
        void Finalize() override;
        // Input群とCamera群の本体をWorldの順序付きの系へ登録する（Gameが起動時に呼ぶ）。
        static void RegisterTick(NorvesLib::Core::World& world);
        // Input群の本体。視線の入力を読み、移動処理へ渡す視線を更新する。
        void TickInputGroup(float dt);
        // Camera群の本体。補間済の対象へ追従し、衝突を解いて姿勢を確定する。
        void TickCameraGroup(float dt);
        // Mapperとqueryはcomponentより長生きするか、破棄前にnullptrへ解除すること。
        void BindInput(NorvesLib::Core::Input::InputMapper* mapper)
        {
            m_Input = mapper;
        }
        void BindSceneQuery(const NorvesLib::Core::Scene::SceneQuery* query)
        {
            m_Query = query;
        }
        // カメラownerは独立root Entityに置く。
        bool SetSubject(NorvesLib::Core::Entity* visualRoot, NorvesLib::Core::Entity* physicsRoot);
        /// GameThread 専用。対象の移動後、OnLateUpdate で Camera 群の更新が済んでから呼ぶ。
        /// 補間の履歴、衝突によるアームの縮み、揺れ、注視の固定を捨て、指定した向きを基準に対象の背後へ移る。
        /// 向きは世界の +Y 軸まわりの角度（0 度が +Z、90 度が +X）。非有限なら何もせず false を返す。
        /// 始点が障害物と重なるときは、対象の位置から指定した向きを見る姿勢でカットし、true を返す。
        /// ほかの理由で姿勢を求められないときは false を返すので、呼び出し側は次のフレームで再試行できる。
        /// true のときだけ、呼び出し側が描画に使うカメラにカットの印を付ける。
        bool CutToHeading(float headingDegrees, float dt);
        // 同じInput群の移動処理に最新視線を渡す専用root Entity。実カメラとは別にする。
        bool SetViewSource(NorvesLib::Core::Entity* view);
        bool SetFollowSmoothing(float horizontalHalfLife, float verticalHalfLife);
        bool SetProfilePath(NorvesLib::Core::Container::AnsiStringView path);
        /// GameThread から呼ぶ。カメラを作る側が利用者の設定の値を渡す。
        void SetAccessibility(const FollowCameraAccessibility& value)
        {
            m_Accessibility = SanitizeFollowCameraAccessibility(value);
        }
        /// GameThread から呼ぶ。現在カメラに適用している倍率を返す。
        const FollowCameraAccessibility& GetAccessibility() const
        {
            return m_Accessibility;
        }
        bool SetLockOnTarget(NorvesLib::Core::Entity* target, float radius = 0);
        bool SetLockOnJoint(NorvesLib::Core::Entity* target, uint32_t jointIndex, float radius = 0);
        bool SetLockOn(NorvesLib::Core::Container::TWeakPtr<const NorvesLib::Core::Camera::ILockOnTarget> target);
        bool IsLockedOn() const;
        void SetClinging(bool clinging);
        bool IsClinging() const;
        void ClearLockOn()
        {
            m_LockOn.reset();
            m_OwnedLockOn.reset();
        }
        void AddTrauma(float amount);
        float GetSubjectFade() const
        {
            return m_SubjectFade;
        }
        bool SetCollisionSettings(const NorvesLib::Core::Camera::CameraCollisionSettings& settings);
        // Camera群での更新試行数。late snapshotの姿勢再適用では増やさない。
        uint64_t GetCameraTickCount() const
        {
            return m_CameraTickCount;
        }
        const NorvesLib::Core::Camera::CameraCollisionOutput& GetCollisionOutput() const
        {
            return m_Output;
        }
        NorvesLib::Core::Camera::CameraCollisionResult GetLastCollisionResult() const
        {
            return m_LastResult;
        }

      protected:
        // late snapshotのRefreshは確定済み姿勢の再適用だけ。solverの時間を二重に進めない。
        void DriveOwnerTransform(const NorvesLib::Core::Entity& pivot) override;

      private:
        friend class FollowCameraTestAccess;
        // 試験からの差し込み専用。既定では使わない。
        float m_SubjectSpeedOverride = -1;
        NorvesLib::Core::Scene::ColliderHandle m_SubjectColliderOverride;
        NorvesLib::Core::Scene::BodyHandle m_SubjectBodyOverride;
        NorvesLib::Core::Entity* Resolve(uint64_t id) const;
        void ReadLook(float dt);
        void ReloadProfile(float dt);
        float SubjectSpeed() const;
        void UpdateCamera(float dt, bool bCameraCut = false);
        void UpdateCameraBody(float dt, bool bCameraCut);
        void MeasureYawRate(float dt) noexcept;
        NorvesLib::Core::Input::InputMapper* m_Input = nullptr;
        const NorvesLib::Core::Scene::SceneQuery* m_Query = nullptr;
        uint64_t m_PhysicsRootId = 0, m_ViewSourceId = 0;
        NorvesLib::Core::Camera::CameraCollisionSettings m_Settings;
        NorvesLib::Core::Camera::CameraCollisionState m_State;
        NorvesLib::Core::Camera::CameraCollisionOutput m_Output;
        NorvesLib::Core::Camera::CameraCollisionResult m_LastResult =
            NorvesLib::Core::Camera::CameraCollisionResult::ProbeFailed;
        NorvesLib::Math::Transform m_CachedPose;
        bool m_bHasPose = false;
        uint64_t m_CameraTickCount = 0;
        FollowCameraProfile m_Profile;
        FollowCameraAccessibility m_Accessibility;
        NorvesLib::Core::Asset::TextAssetReloadTracker m_ProfileReload;
        NorvesLib::Core::Container::TWeakPtr<const NorvesLib::Core::Camera::ILockOnTarget> m_LockOn;
        NorvesLib::Core::Container::TSharedPtr<const NorvesLib::Core::Camera::ILockOnTarget> m_OwnedLockOn;
        NorvesLib::Math::Vector3 m_FollowPosition, m_FollowVelocity, m_PreviousSubject;
        float m_TimeSinceLook = 0, m_YawVelocity = 0, m_FovVelocity = 0, m_FocusVelocity = 0;
        float m_MeasuredYawRate = 0, m_PreviousTickYaw = 0, m_PreviousClingTargetYaw = 0;
        float m_Trauma = 0, m_ShakeTime = 0, m_SubjectFade = 1;
        bool m_bFollowInitialized = false, m_bPreviousSubjectValid = false, m_bProfileReadFailed = false;
        bool m_bClinging = false, m_bClingContinuing = false, m_bPreviousTickYawValid = false;
    };
} // namespace Game::Gameplay
