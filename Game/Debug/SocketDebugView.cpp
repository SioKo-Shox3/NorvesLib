#if defined(NORVES_ENABLE_IMGUI)
#include "SocketDebugView.h"
#include "Core/Public/Animation/SkeletonResource.h"
#include "Core/Public/Component/SkinnedMeshComponent.h"
#include "Core/Public/Component/SocketAttachmentComponent.h"
#include "Core/Public/Engine/NorvesEngine.h"
#if NORVES_BUILD_DEVELOPMENT
#include "Core/Public/Component/HoldSlotComponent.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Platform/PlatformFile.h"
#include <algorithm>
#endif
#include "Core/Public/Math/MatrixUtils.h"
#include "Core/Public/Math/QuaternionUtils.h"
#include "Core/Public/Object/World.h"
#include "imgui.h"
namespace Game::Debug
{
    using namespace NorvesLib::Core;
    namespace C = NorvesLib::Core::Container;
    namespace M = NorvesLib::Math;
    SocketDebugView::~SocketDebugView()
    {
        Detach();
    }
    void SocketDebugView::Attach(World& world, uint64_t owner, uint64_t item, const C::String& path)
    {
        Detach();
        m_World = &world;
        m_Owner = owner;
        m_Item = item;
#if NORVES_BUILD_DEVELOPMENT
        RegisterTuning(path);
#endif
        NorvesLib::Modules::Gui::RegisterImGuiView(this);
    }
    void SocketDebugView::Detach()
    {
        NorvesLib::Modules::Gui::UnregisterImGuiView(this);
#if NORVES_BUILD_DEVELOPMENT
        if (m_Group)
        {
            if (auto* engine = Engine::GEngine)
            {
                engine->GetTuningRegistry().UnregisterGroup(m_Group);
            }
            m_Group = nullptr;
            m_Edits.clear();
        }
#endif
        m_World = nullptr;
        m_Owner = 0;
        m_Item = 0;
    }
    Component::SocketAttachmentComponent* SocketDebugView::FindAttachment() const
    {
        auto* item = m_World ? m_World->FindEntityByObjectId(m_Item) : nullptr;
        auto* attachment = item && !item->IsPendingDestroy() ? item->GetComponent<Component::SocketAttachmentComponent>() : nullptr;
        return attachment && !attachment->IsPendingDestroy() ? attachment : nullptr;
    }
#if NORVES_BUILD_DEVELOPMENT
    void SocketDebugView::RegisterTuning(const C::String& path)
    {
        auto* attachment = FindAttachment();
        if (path.empty() || !Engine::GEngine || !attachment)
            return;

        constexpr size_t MaximumBytes = 1024 * 1024;
        NorvesLib::Debug::TuningSource source;
        source.Path = path;
        source.MaximumBytes = MaximumBytes;
        source.Validate = [this](C::Span<const uint8_t> bytes)
        {
            auto* owner = m_World ? m_World->FindEntityByObjectId(m_Owner) : nullptr;
            auto* mesh = owner && !owner->IsPendingDestroy()
                             ? owner->GetComponent<Component::SkinnedMeshComponent>()
                             : nullptr;
            const auto asset = mesh && !mesh->IsPendingDestroy() ? mesh->GetSkeletalAsset() : nullptr;
            const auto skeleton = asset ? asset->GetSkeleton() : nullptr;
            if (!skeleton)
            {
                return false;
            }

            C::VariableArray<Animation::SocketDefinition> sockets;
            C::VariableArray<Component::HoldSlotDefinition> slots;
            C::VariableArray<Animation::AttachProfile> profiles;
            M::Transform grip;
            Animation::SocketReport report;
            const C::String json(C::StringView(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
            return Animation::ParseSockets(json, *skeleton, sockets, report) &&
                   Component::HoldSlotComponent::ParseSlotsJson(json, slots, report) &&
                   Animation::ParseAttachProfiles(json, profiles, grip, report);
        };
        source.Reload = [this]()
        {
            auto* target = FindAttachment();
            C::VariableArray<uint8_t> bytes;
            if (!target || !Platform::ReadFileBytes(m_Group->GetPath(), bytes, MaximumBytes).bSuccess || bytes.empty())
                return false;
            const size_t skip = bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf ? 3 : 0;
            const C::String json(C::StringView(reinterpret_cast<const char*>(bytes.data() + skip), bytes.size() - skip));
            Animation::SocketReport report;
            // 登録中の名前がすべて残っていることを、保持の設定を置き換える前に確かめる。
            C::VariableArray<Animation::AttachProfile> profiles;
            M::Transform grip;
            if (!Animation::ParseAttachProfiles(json, profiles, grip, report))
                return false;
            for (const auto& edit : m_Edits)
            {
                if (std::none_of(profiles.begin(), profiles.end(), [&](const auto& profile) { return profile.Name == edit.Name; }))
                    return false;
            }
            if (!target->ApplySettingsJson(json, report))
                return false;
            SyncProfiles(*target);
            return true;
        };
        m_Group = Engine::GEngine->GetTuningRegistry().RegisterGroup("hold_profiles", std::move(source));
        if (!m_Group)
            return;
        m_Group->SetLabel("保持の位置と回転");
        // 全件をそろえてから登録し、再読込でも借用先を動かさない。
        for (const auto& profile : attachment->GetProfiles())
            m_Edits.push_back({profile.Name, profile.Offset, profile.Offset});
        for (auto& edit : m_Edits)
        {
            const auto name = edit.Name.ToString();
            const auto prefix = "attachProfiles" + NorvesLib::Debug::TuningGroup::MakeSelector("name", name) + ".";
            const auto position = prefix + "position";
            m_Group->Vector3(position, &edit.Value.position, -2, 2, "m", name + " の位置").Key(position);
            auto& q = edit.Value.rotation;
            float* components[] = {&q.x, &q.y, &q.z, &q.w};
            for (size_t i = 0; i < 4; ++i)
            {
                const auto key = prefix + "rotation[" + "0123"[i] + "]";
                m_Group->Float(key, components[i], -1, 1, {}, name + " の回転 " + "xyzw"[i]).Key(key);
            }
        }
        m_Group->SetChangedHandler([this]() { return ApplyTuning(); });
    }

    void SocketDebugView::SyncProfiles(Component::SocketAttachmentComponent& attachment)
    {
        const auto profiles = attachment.GetProfiles();
        for (auto& edit : m_Edits)
        {
            for (const auto& profile : profiles)
            {
                if (profile.Name == edit.Name)
                {
                    edit.Applied = profile.Offset;
                    break;
                }
            }
            edit.Value = edit.Applied;
        }
    }

    bool SocketDebugView::ApplyTuning()
    {
        auto* attachment = FindAttachment();
        if (!attachment)
        {
            for (auto& edit : m_Edits)
                edit.Value = edit.Applied;
            return false;
        }
        const auto profiles = attachment->GetProfiles();
        for (auto& edit : m_Edits)
        {
            auto& value = edit.Value;
            const bool bRotationChanged = value.rotation != edit.Applied.rotation;
            if (value.position == edit.Applied.position && !bRotationChanged)
                continue;
            uint32_t index = 0;
            while (index < profiles.size() && profiles[index].Name != edit.Name)
                ++index;
            if (bRotationChanged)
                value.rotation = M::QuaternionUtils::Normalize(value.rotation);
            if (index == profiles.size() || !attachment->SetProfileOffset(index, value))
            {
                SyncProfiles(*attachment);
                return false;
            }
        }
        SyncProfiles(*attachment);
        return true;
    }
#endif
    void SocketDebugView::SubmitDebugDraw()
    {
        if (!m_bAxes || !m_World)
            return;
        auto* owner = m_World->FindEntityByObjectId(m_Owner);
        auto* mesh = owner ? owner->GetComponent<Component::SkinnedMeshComponent>() : nullptr;
        if (!mesh || mesh->IsPendingDestroy() || !mesh->GetSkeletalAsset() || !mesh->GetSkeletalAsset()->GetSkeleton())
            return;
        const M::Vector4 colors[] = {{1, 0, 0, 1}, {0, 1, 0, 1}, {0, 0, 1, 1}};
        for (const auto& socket : mesh->GetSkeletalAsset()->GetSkeleton()->GetSockets())
        {
            M::Transform world;
            if (!mesh->GetSocketWorldTransform(socket.Name, world))
                continue;
            const auto matrix = M::MatrixUtils::CreateWorldRowVector(world.position, world.rotation, M::Vector3::One);
            for (size_t axis = 0; axis < 3; ++axis)
            {
                const M::Vector3 direction(matrix.m[axis][0], matrix.m[axis][1], matrix.m[axis][2]);
                GEngine.GetDebugDraw().AddLine(world.position, world.position + direction * .2f, colors[axis]);
            }
        }
    }
    void SocketDebugView::OnImGui()
    {
        const bool visible = ImGui::Begin("ソケットと保持");
        auto* attachment = FindAttachment();
        if (visible && attachment)
        {
            ImGui::Checkbox("ソケット軸", &m_bAxes);
            const char* states[] = {"未保持", "補間中", "保持中"};
            ImGui::Text("状態: %s", states[unsigned(attachment->GetAttachState())]);
            const auto& velocity = attachment->GetReleaseVelocity();
            ImGui::Text("離した速度: %.3f %.3f %.3f", velocity.Linear.x, velocity.Linear.y, velocity.Linear.z);
            const auto profiles = attachment->GetProfiles();
            for (uint32_t i = 0; i < profiles.size(); ++i)
            {
                ImGui::PushID(int(i));
                const auto name = profiles[i].Name.ToString();
                if (ImGui::Button(name.c_str()))
                    (void)attachment->SetProfileByIndex(i);
                auto value = profiles[i].Offset;
                float position[] = {value.position.x, value.position.y, value.position.z};
                float rotation[] = {value.rotation.x, value.rotation.y, value.rotation.z, value.rotation.w};
                const bool bPositionChanged = ImGui::DragFloat3("位置", position, .005f);
                const bool bRotationChanged = ImGui::DragFloat4("回転 xyzw", rotation, .005f);
                if (bPositionChanged || bRotationChanged)
                {
                    if (bPositionChanged)
                        value.position = {position[0], position[1], position[2]};
                    if (bRotationChanged)
                    {
                        value.rotation = M::QuaternionUtils::Normalize(
                            M::Quaternion(rotation[0], rotation[1], rotation[2], rotation[3]));
                    }
                    m_bInvalid = !attachment->SetProfileOffset(i, value);
                }
                ImGui::PopID();
            }
            if (m_bInvalid)
                ImGui::TextUnformatted("値が不正なため変更を適用できません");
        }
        else if (visible)
            ImGui::TextUnformatted("保持コンポーネントがありません");
#if NORVES_BUILD_DEVELOPMENT
        if (attachment && m_Group)
            SyncProfiles(*attachment);
#endif
        ImGui::End();
        SubmitDebugDraw();
    }
} // namespace Game::Debug
#endif
