#pragma once
#include "Animation/RootMotionTimeQueue.h"
#include "Asset/TextAssetReloadTracker.h"
#include "Component/Component.h"
#include "Debug/DebugConfig.h"
#include "Delegate/Delegate.h"
#include "Input/InputMapper.h"
#include "Locomotion/QuadrupedLocomotionModel.h"
#include "Physics/CharacterBodyComponent.h"
namespace NorvesLib::Core
{
    class World;
}
#if NORVES_BUILD_DEVELOPMENT
namespace NorvesLib::Debug
{
    class TuningGroup;
}
#endif
namespace Game::Gameplay
{
    enum class LocomotionMotionSource
    {
        Procedural,
        Animation
    };
    // 同じEntityのCharacterBodyを駆動するGame側の接着層。入力・設定・見た目を物理moduleへ持ち込まない。
    class QuadrupedLocomotionComponent : public NorvesLib::Core::Component::Component
    {
        REFLECTION_CLASS(QuadrupedLocomotionComponent, NorvesLib::Core::Component::Component)
      public:
        ~QuadrupedLocomotionComponent() override;
        void Initialize() override;
        void EndPlay() override;
        void Finalize() override;
        void Enable() override;
        void Disable() override;
        // Input・PoseFinalize・PostPhysics群の本体をWorldの順序付きの系へ登録する（Gameが起動時に呼ぶ）。
        static void RegisterTick(NorvesLib::Core::World& world);
        // Input群の本体。入力と設定を取り込み、CharacterBodyへの接続を保つ。
        void TickInputGroup(float dt);
        // PoseFinalize群の本体。確定したルート移動を取り込む。
        void TickPoseFinalizeGroup();
        // PostPhysics群の本体。ルート移動の端数を締め、見た目を公開する。
        void TickPostPhysicsGroup(float dt);
        // MapperのJumpイベントを単独で消費する。Mapperはこのcomponentより長生きすること。
        void BindInput(NorvesLib::Core::Input::InputMapper* mapper);
        bool SetProfilePath(NorvesLib::Core::Container::AnsiStringView path);
        // 資産の根と相対パスを差し替え、次のInput群で即時に再読込する。不正なパスでは変更しない。
        bool SetProfileSource(const NorvesLib::Core::Container::AnsiString& assetRoot,
                              NorvesLib::Core::Container::AnsiStringView path);
        bool SetDriveMode(NorvesLib::Modules::Physics::CharacterDriveMode mode);
        bool SetMotionSource(LocomotionMotionSource source);
        // VisualRootはownerの子、VisualPoseはその子孫。可変の傾きはPose側へ置き補間履歴を切らない。
        bool SetVisualRoots(NorvesLib::Core::Entity* visualRoot, NorvesLib::Core::Entity* visualPose);
        // VisualPoseの剛体の傾きだけを調整する。背骨へ傾きを任せるときは0にする。
        // BankAngle・PitchAngleには掛けない。有限値は[0, 1]に制限し、非有限値は無視する。
        void SetVisualTiltScale(float scale);
        float GetVisualTiltScale() const
        {
            return m_VisualTiltScale;
        }
        bool SetViewSource(NorvesLib::Core::Entity* view);
        const NorvesLib::Core::Locomotion::LocomotionOutput& GetOutput() const
        {
            return m_Output;
        }
        // 現在の移動に使っている設定を返す。
        const NorvesLib::Core::Locomotion::QuadrupedLocomotionParams& GetParams() const
        {
            return m_Params;
        }
        const NorvesLib::Core::Container::String& GetProfileError() const
        {
            return m_ProfileError;
        }
        uint64_t GetConsumedJumpEventCount() const
        {
            return m_ConsumedJumpEvents;
        }

      private:
        NorvesLib::Modules::Physics::CharacterBodyComponent* Body() const;
        NorvesLib::Core::Entity* Resolve(uint64_t id) const;
        bool EnsureBinding();
        void Detach();
        void CollectInput(float dt);
        void OnProfileSourceChanged();
        bool PollProfile(float dt);
#if NORVES_BUILD_DEVELOPMENT
        void TryRegisterTuning();
        void UnregisterTuning();
#endif
        void CaptureRootMotion();
        void FinishRootMotionFrame();
        void ResetRootMotion();
        void Simulate(float dt);
        void PublishVisual(float dt);
        void ClearIntent();
        bool ValidateInput();
        NorvesLib::Core::Input::InputMapper* m_Input = nullptr;
        uint64_t m_BoundOwnerId = 0, m_BoundBodyId = 0, m_BindingGeneration = 0;
        NorvesLib::Core::Delegate<void, float> m_Before;
        NorvesLib::Core::Asset::TextAssetReloadTracker m_Profile;
        NorvesLib::Core::Container::String m_ProfileError;
        NorvesLib::Core::Locomotion::QuadrupedLocomotionParams m_Params;
#if NORVES_BUILD_DEVELOPMENT
        NorvesLib::Core::Container::String m_LoadedProfilePath;
        NorvesLib::Core::Locomotion::QuadrupedLocomotionParams m_TuningParams;
        NorvesLib::Debug::TuningGroup* m_pTuningGroup = nullptr;
#endif
        NorvesLib::Core::Locomotion::LocomotionState m_State;
        NorvesLib::Core::Locomotion::LocomotionIntent m_Intent;
        NorvesLib::Core::Locomotion::LocomotionOutput m_Output;
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Input::InputButtonEvent> m_JumpEvents;
        uint64_t m_InputGeneration = 0, m_JumpGeneration = 0;
        uint64_t m_ConsumedJumpEvents = 0, m_VisualRootId = 0, m_VisualPoseId = 0, m_ViewId = 0;
        NorvesLib::Modules::Physics::CharacterDriveMode m_LastDrive =
            NorvesLib::Modules::Physics::CharacterDriveMode::Fixed;
        NorvesLib::Math::Quaternion m_VisualBaseRotation;
        float m_VisualTiltScale = 1.0f;
        LocomotionMotionSource m_MotionSource = LocomotionMotionSource::Procedural;
        NorvesLib::Core::Animation::RootMotionTimeQueue m_RootMotion;
        uint64_t m_AnimationSerialAtInput = 0, m_RootAnimatorId = 0, m_RootSourceGeneration = 0;
        uint64_t m_RootBodyGeneration = 0, m_RootCaptureTick = 0, m_RootFinishedTick = 0;
        bool m_bProfileReadFailed = false;
    };
} // namespace Game::Gameplay
