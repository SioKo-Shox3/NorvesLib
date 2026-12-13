#pragma once

#include "Component/Component.h"
#include "Math/Vector3.h"

namespace NorvesLib::Modules::AI
{
    /// 所有 Entity に飛行個体の止まり木を設ける。
    class FlightPerchComponent : public Core::Component::Component
    {
        REFLECTION_CLASS(FlightPerchComponent, Core::Component::Component)

    public:
        FlightPerchComponent();

        /// 止まったときの球の中心を、所有 Entity のローカル座標で指定する。
        PROPERTY(Math::Vector3, LocalOffset)

    public:
        Math::Vector3 GetPerchWorldPosition() const;
    };
}
