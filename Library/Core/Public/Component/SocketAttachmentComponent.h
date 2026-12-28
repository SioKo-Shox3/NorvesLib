#pragma once
#include "Animation/AnimationEvents.h"
#include "Animation/SocketTypes.h"
#include "Component/Component.h"
#include "Container/PointerTypes.h"
#include "Delegate/Delegate.h"
#include "Delegate/MulticastDelegate.h"
namespace NorvesLib::Core::Component
{
    enum class AttachState : uint8_t
    {
        Detached,
        Blending,
        Attached
    };
    struct AttachmentVelocity
    {
        Math::Vector3 Linear = Math::Vector3::Zero, Angular = Math::Vector3::Zero;
    };
    /// 成立した装着または解除の付け先、ソケット、スロットを表す。
    struct SocketAttachmentEvent
    {
        uint64_t TargetId = 0;
        Identity Socket;
        Identity Slot;
    };
    class SocketAttachmentComponent : public Component
    {
        REFLECTION_CLASS(SocketAttachmentComponent, Component)
      public:
        SocketAttachmentComponent();
        explicit SocketAttachmentComponent(const FieldInitializer*);
        explicit SocketAttachmentComponent(const IUnknown*);
        ~SocketAttachmentComponent() override;
        void EndPlay() override;
        void Finalize() override;
        /// 毎フレームの本体。付け先のソケットへ追従する（World の順序付きの系が PostPhysics の群で呼ぶ）
        void TickAttachment(float deltaTime);
        [[nodiscard]] bool Attach(uint64_t target, Identity socket, Identity slot = {}, float blendSeconds = .1f,
                                  Container::Span<const Identity> tags = {}, float massMultiplier = 1);
        void Detach();
        /// OnAttached は Attach が成立した直後、OnDetached は Detach が状態を片付けた直後に旧装着先の情報で通知する。
        /// GameThread で同期に呼び、受け手の中で同じ部品の Attach・Detach を呼んでよい。
        /// 持ち主か World から外れるときは、持ち主とのつながりが残っている間に OnDetached が届く。
        /// このとき、解除中の部品と、同じ操作で先に World から外れた部品の Attach は false を返す。
        /// 受け手は別の Entity の取り付けを解除してよい。その保持も解除時にその場で返る。
        /// OnDetached と HoldSlotComponent の OnAcquired・OnReleased の受け手は、次の操作をしてはいけない。
        /// - 解除中の部品やその持ち主を外す、または破棄する
        /// - 同じ操作で World から外れるほかの Entity や部品を外す、または破棄する
        /// - 付け先の Entity を外す、または破棄する
        /// - 通知を配っている HoldSlotComponent を外す、または破棄する
        /// - 同じ操作で World から外れる Entity を別の親へ付け替える
        /// - 同じ操作で World から外れる Entity に部品や子を足す
        MulticastDelegate<const SocketAttachmentEvent&> OnAttached, OnDetached;
        /// 最後の追従更新が成功した付け先を返す。
        [[nodiscard]] Entity* GetRenderTarget() const;
        /// 付け先の描画変換から、現在の追従状態を使って描画変換を求める。
        [[nodiscard]] bool TryBuildRenderWorldTransform(const Math::Transform& targetRender, Math::Transform& out) const;
        [[nodiscard]] bool SetProfiles(Container::Span<const Animation::AttachProfile>);
        [[nodiscard]] bool ApplySettingsFile(const Container::String&, Animation::SocketReport&);
        [[nodiscard]] bool ApplySettingsJson(const Container::String&, Animation::SocketReport&);
        Container::Span<const Animation::AttachProfile> GetProfiles() const
        {
            return m_Profiles;
        }
        [[nodiscard]] bool SetProfileOffset(uint32_t, const Math::Transform&, float blendSeconds = .1f);
        [[nodiscard]] bool SetGrip(const Math::Transform&);
        [[nodiscard]] bool SetProfile(Identity, float blendSeconds = .1f);
        [[nodiscard]] bool SetProfileByIndex(uint32_t, float blendSeconds = .1f);
        Identity GetProfileParameter() const
        {
            return m_ProfileParameter;
        }
        void BindProfileParameter(Identity name)
        {
            m_ProfileParameter = name;
        }
        [[nodiscard]] bool SetVelocitySampling(float maximumDt, float smoothingSeconds);
        AttachState GetAttachState() const noexcept
        {
            return m_State;
        }
        uint64_t GetTargetId() const noexcept
        {
            return m_Target;
        }
        Identity GetSocketName() const
        {
            return m_Socket;
        }
        uint32_t GetProfileIndex() const noexcept
        {
            return m_ProfileIndex;
        }
        const AttachmentVelocity& GetReleaseVelocity() const
        {
            return m_ReleaseVelocity;
        }
        const Math::Transform& GetProfileOffset() const
        {
            return m_ProfileCurrent;
        }

      private:
        struct AnimatorSubscription
        {
            SocketAttachmentComponent* Target = nullptr;
        };
        Container::TSharedPtr<AnimatorSubscription> m_AnimatorSubscription;
        Core::Delegate<void, const Animation::AnimEventInfo&> m_AnimatorCallback;
        Container::VariableArray<Animation::AttachProfile> m_Profiles;
        Math::Transform m_Grip, m_ProfileCurrent, m_ProfileFrom, m_ProfileTarget, m_AttachFrom, m_LastWorld;
        // 取り付け時と現在の World が同じかを比べるためだけに保持する。
        // この部品より先に World が破棄されることがあるため、参照外しはしない。
        World* m_BoundWorld = nullptr;
        uint64_t m_BoundOwner = 0;
        uint64_t m_Target = 0, m_BoundAnimator = 0, m_LastFrame = UINT64_MAX;
        Identity m_Socket, m_Slot, m_ProfileParameter;
        uint32_t m_ProfileIndex = UINT32_MAX;
        float m_ProfileElapsed = 0, m_ProfileDuration = 0, m_AttachElapsed = 0, m_AttachDuration = 0;
        float m_MaximumSampleDt = .1f, m_SmoothingSeconds = .05f;
        AttachState m_State = AttachState::Detached;
        AttachmentVelocity m_Velocity, m_ReleaseVelocity;
        bool m_bVisiting = false, m_bHaveSample = false, m_bLastSuccess = false;
        // 同一フレーム用の成功値を変えず、早期失敗だけを描画用に記録する。
        bool m_bRenderUpdateRejected = false;
        bool m_bRemoving = false;
        bool m_bAcquiring = false, m_bReleasing = false;
        // 保持の通知中にこの部品が破棄されたら、呼び出し元の印に書き込む。
        bool* m_SlotCallbackDestroyed = nullptr;
        void OnEcsRowDetaching() override;
        void OnRemovingFromOwnerOutsideWorld() override;
        bool HasEcsRowOrReservation() const;
        bool UpdateAttachment(float, uint64_t, uint32_t depth);
        Entity* FindBoundTarget() const;
        Entity* ResolveTarget() const;
        // 保持の返却にも使えるよう、購読を外すときに見つけた付け先を返す。
        Entity* UnbindEvents();
        void BindEvents();
        void OnAnimationEvent(const Animation::AnimEventInfo&);
        void MarkSlotTransition(bool);
    };
} // namespace NorvesLib::Core::Component
