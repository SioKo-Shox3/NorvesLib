#pragma once
#if defined(NORVES_ENABLE_IMGUI)
#include "ImGuiModule/IImGuiView.h"
#include "Core/Public/Container/String.h"
#include "Core/Public/Debug/DebugConfig.h"
#if NORVES_BUILD_DEVELOPMENT
#include "Core/Public/Animation/SocketTypes.h"
namespace NorvesLib::Debug
{
    class TuningGroup;
}
#endif
#include <cstdint>
namespace NorvesLib::Core
{
    class World;
    namespace Component
    {
        class SocketAttachmentComponent;
    }
}
namespace Game::Debug
{
    // 明示検証sceneが所有し、World破棄前にDetachする。
    class SocketDebugView final : public NorvesLib::Modules::Gui::IImGuiView
    {
      public:
        ~SocketDebugView() override;
        void Attach(NorvesLib::Core::World&, uint64_t socketOwner, uint64_t heldItem,
                    const NorvesLib::Core::Container::String& path);
        void Detach();
        void OnImGui() override;
        const char* GetViewName() const override
        {
            return "Sockets";
        }

      private:
        NorvesLib::Core::Component::SocketAttachmentComponent* FindAttachment() const;
#if NORVES_BUILD_DEVELOPMENT
        struct ProfileEdit
        {
            NorvesLib::Core::Identity Name;
            NorvesLib::Math::Transform Value, Applied;
        };
        void RegisterTuning(const NorvesLib::Core::Container::String& path);
        void SyncProfiles(NorvesLib::Core::Component::SocketAttachmentComponent& attachment);
        bool ApplyTuning();
        NorvesLib::Debug::TuningGroup* m_Group = nullptr;
        NorvesLib::Core::Container::VariableArray<ProfileEdit> m_Edits;
#endif
        void SubmitDebugDraw();
        NorvesLib::Core::World* m_World = nullptr;
        uint64_t m_Owner = 0, m_Item = 0;
        bool m_bAxes = true, m_bInvalid = false;
    };
} // namespace Game::Debug
#endif
