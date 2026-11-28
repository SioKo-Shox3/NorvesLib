// チャンクに登録する静的コライダーから、ナビに必要な形状と変換を取り出す。
#include "AI/Navigation/NavPhysicsFootprints.h"

#include "Physics/PhysicsTypes.h"

namespace NorvesLib::Modules::AI
{
    bool MakeNavStaticCollider(const Physics::StaticColliderDesc& desc, NavStaticCollider& out)
    {
        if (desc.bTrigger)
        {
            return false;
        }

        ENavStaticShape shape;
        switch (desc.Shape)
        {
        case Physics::EStaticColliderShape::Sphere:
            shape = ENavStaticShape::Sphere;
            break;
        case Physics::EStaticColliderShape::Box:
            shape = ENavStaticShape::Box;
            break;
        case Physics::EStaticColliderShape::Capsule:
            shape = ENavStaticShape::Capsule;
            break;
        default:
            return false;
        }
        out = {shape, desc.Radius, desc.CapsuleHalfHeight, desc.HalfExtents, desc.WorldTransform};
        return true;
    }
} // namespace NorvesLib::Modules::AI
