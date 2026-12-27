#include "AI/Flight/FlightPerchComponent.h"

#include "Object/Entity.h"

namespace NorvesLib::Modules::AI
{
    IMPLEMENT_CLASS(FlightPerchComponent, Core::Component::Component)

    FlightPerchComponent::FlightPerchComponent()
    {
        LocalOffset = Math::Vector3::Zero;
    }

    Math::Vector3 FlightPerchComponent::GetPerchWorldPosition() const
    {
        const auto* owner = GetOwner();
        return owner ? owner->GetWorldTransform().TransformPoint(LocalOffset.Get()) : LocalOffset.Get();
    }
}
