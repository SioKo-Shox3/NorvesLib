#pragma once
#include "Animation/SocketTypes.h"
#include "Component/Component.h"
#include "Delegate/MulticastDelegate.h"
namespace NorvesLib::Core::Component
{
    struct HoldSlotDefinition
    {
        Identity Name;
        uint32_t Capacity = 1;
        Container::VariableArray<Identity> AcceptTags;
    };
    enum class HoldAcquireResult : uint8_t
    {
        Granted,
        AlreadyHeld,
        DeniedOccupied,
        DeniedTags,
        DeniedTransition,
        InvalidRequest
    };
    struct HoldSlotEvent
    {
        Identity Slot;
        uint64_t Item = 0;
        float MassMultiplier = 1;
    };
    class HoldSlotComponent : public Component
    {
        REFLECTION_CLASS(HoldSlotComponent, Component)
      public:
        HoldSlotComponent();
        explicit HoldSlotComponent(const FieldInitializer*);
        explicit HoldSlotComponent(const IUnknown*);
        ~HoldSlotComponent() override;
        void EndPlay() override;
        void Finalize() override;
        /// 毎フレームの本体。無効になった保持を外す（World の順序付きの系が PostPhysics の群で呼ぶ）
        void TickHolds(float deltaTime);
        /// 保持状態に関係なく定義を検査する。失敗した場合は out を変更しない。
        [[nodiscard]] static bool ParseSlotsJson(const Container::String& json,
                                                 Container::VariableArray<HoldSlotDefinition>& out,
                                                 Animation::SocketReport& report);
        [[nodiscard]] bool ApplySlotsJson(const Container::String&, Animation::SocketReport&);
        [[nodiscard]] bool ApplySlotsFile(const Container::String&, Animation::SocketReport&);
        [[nodiscard]] bool SetSlots(Container::Span<const HoldSlotDefinition>);
        [[nodiscard]] HoldAcquireResult TryAcquire(Identity slot, uint64_t item, Container::Span<const Identity> tags,
                                                   float massMultiplier = 1, bool transitioning = false);
        [[nodiscard]] bool Release(Identity slot, uint64_t item);
        [[nodiscard]] bool SetTransitioning(Identity slot, uint64_t item, bool);
        uint32_t GetOccupancy(Identity slot) const;
        const HoldSlotDefinition* FindSlot(Identity) const;
        /// OnAcquired と OnReleased は GameThread で同期的に届く。
        /// 通知中は公開の Release・SetTransitioning・SetSlots は false、TryAcquire は DeniedTransition を返す。
        /// SocketAttachmentComponent の取り付け解除による返却だけは通知中も受け付け、その場で OnReleased が入れ子で届く。
        /// OnAcquired・OnReleased・SocketAttachmentComponent::OnDetached の受け手は、次の操作をしてはいけない。
        /// - 解除中の部品やその持ち主を外す、または破棄する
        /// - 同じ操作で World から外れるほかの Entity や部品を外す、または破棄する
        /// - 付け先の Entity を外す、または破棄する
        /// - 通知を配っている HoldSlotComponent を外す、または破棄する
        /// - 同じ操作で World から外れる Entity を別の親へ付け替える
        /// - 同じ操作で World から外れる Entity に部品や子を足す
        MulticastDelegate<const HoldSlotEvent&> OnAcquired, OnReleased;

      private:
        friend class SocketAttachmentComponent;
        bool CanSetSlots() const;
        void SetValidatedSlots(Container::VariableArray<HoldSlotDefinition>&& slots);
        bool ReleaseInternal(Identity, uint64_t, bool force);
        struct Hold
        {
            HoldSlotEvent Info;
            bool bTransitioning = false;
        };
        Container::VariableArray<HoldSlotDefinition> m_Slots;
        Container::VariableArray<Hold> m_Holds;
        bool m_bNotifying = false;
        void Notify(const HoldSlotEvent&, bool acquired);
        void Prune();
        void ReleaseAll();
    };
} // namespace NorvesLib::Core::Component
