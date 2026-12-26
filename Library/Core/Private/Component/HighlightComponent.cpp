// 輪郭のタグや有効状態が変わったときに、同じ Entity のメッシュの描画を更新する。
#include "Component/HighlightComponent.h"

#include "Component/MeshComponent.h"
#include "Component/SkinnedMeshComponent.h"
#include "Object/Entity.h"

namespace NorvesLib::Core::Component
{
    IMPLEMENT_CLASS(HighlightComponent, Component)

    HighlightComponent::HighlightComponent()
        : Component()
    {
        Tag = Rendering::HighlightTag::None;
    }

    HighlightComponent::HighlightComponent(const FieldInitializer* initializer)
        : Component(initializer)
    {
        Tag = Rendering::HighlightTag::None;
    }

    HighlightComponent::HighlightComponent(const IUnknown* sourceObject)
        : Component(sourceObject)
    {
        Tag = Rendering::HighlightTag::None;
    }

    void HighlightComponent::SetHighlightTag(Rendering::HighlightTag tag)
    {
        tag = Rendering::SanitizeHighlightTag(tag);
        if (Tag.Get() != tag)
        {
            Tag = tag;
            MarkOwnerMeshesDirty();
        }
    }

    Rendering::HighlightTag HighlightComponent::GetHighlightTag() const
    {
        return Rendering::SanitizeHighlightTag(Tag.Get());
    }

    Rendering::HighlightTag HighlightComponent::ResolveOwnerHighlightTag(const Entity* owner)
    {
        if (!owner || owner->IsPendingDestroy())
        {
            return Rendering::HighlightTag::None;
        }

        const auto* highlight = owner->GetComponent<HighlightComponent>();
        if (!highlight || highlight->IsPendingDestroy() || !highlight->IsActive())
        {
            return Rendering::HighlightTag::None;
        }
        return highlight->GetHighlightTag();
    }

    void HighlightComponent::MarkOwnerMeshesDirty()
    {
        const Entity* owner = GetOwner();
        if (!owner)
        {
            return;
        }

        for (auto* inner : owner->GetInners())
        {
            if (auto* mesh = CastTo<MeshComponent>(inner))
            {
                mesh->MarkRenderStateDirty();
            }
            else if (auto* skinned = CastTo<SkinnedMeshComponent>(inner))
            {
                skinned->MarkRenderStateDirty();
            }
        }
    }

    void HighlightComponent::BeginPlay()
    {
        Component::BeginPlay();
        MarkOwnerMeshesDirty();
    }

    void HighlightComponent::EndPlay()
    {
        MarkOwnerMeshesDirty();
        Component::EndPlay();
    }

    // RemoveComponent では EndPlay より先に持ち主から外れるので、外れる直前にも通知する。
    void HighlightComponent::OnEcsRowDetaching()
    {
        MarkOwnerMeshesDirty();
        Component::OnEcsRowDetaching();
    }

    void HighlightComponent::OnRemovingFromOwnerOutsideWorld()
    {
        MarkOwnerMeshesDirty();
        Component::OnRemovingFromOwnerOutsideWorld();
    }

    void HighlightComponent::Enable()
    {
        if (!IsEnabled())
        {
            Component::Enable();
            MarkOwnerMeshesDirty();
        }
    }

    void HighlightComponent::OnDisabled()
    {
        Component::OnDisabled();
        MarkOwnerMeshesDirty();
    }

    void HighlightComponent::OnPropertyApplied(const ClassProperty& property)
    {
        Component::OnPropertyApplied(property);
        Tag = GetHighlightTag();
        MarkOwnerMeshesDirty();
    }
}
