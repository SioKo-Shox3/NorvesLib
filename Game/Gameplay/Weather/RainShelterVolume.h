// トリガーと重なる Entity の毛に雨が当たらないようにする部品を定義する。
#pragma once

#include "Component/Component.h"
#include "Container/PointerTypes.h"
#include "Container/VariableArray.h"
#include "Object/EntityHandle.h"
#include "Scene/PhysicsHandles.h"

namespace Game::Gameplay
{
    /// 同じ Entity の ColliderComponent をトリガーにする。形は使う側で設定する。
    /// 相手のコライダーと FurCoatComponent が別々の Entity にある場合は対象外。
    /// 体積が SetRainExposure で雨の当たり方を更新するため、使う側が設定した値も上書きする。
    class RainShelterVolume : public NorvesLib::Core::Component::Component
    {
        REFLECTION_CLASS(RainShelterVolume, NorvesLib::Core::Component::Component)

    public:
        RainShelterVolume();
        explicit RainShelterVolume(const NorvesLib::Core::FieldInitializer* initializer);
        explicit RainShelterVolume(const NorvesLib::Core::IUnknown* sourceObject);
        ~RainShelterVolume() override;

        void BeginPlay() override;
        void EndPlay() override;
        // この部品だけを止めても物理の組は変わらない。停止中も出入りを記録する。
        void OnDisabled() override { RestoreAllExposures(); }
        void OnOwnerDeactivated() override;

    private:
        struct Subscription;
        struct Overlap
        {
            NorvesLib::Core::Scene::ColliderHandle Collider;
            NorvesLib::Core::EntityHandle Entity;
        };

        void OnEcsRowDetaching() override { EndPlay(); }
        void OnRemovingFromOwnerOutsideWorld() override { EndPlay(); }
        void RefreshSubscription();
        void Unbind();
        const NorvesLib::Core::World* GetActiveColliderWorld() const;
        void OnOverlapBegin(NorvesLib::Core::Scene::ColliderHandle other);
        void OnOverlapEnd(NorvesLib::Core::Scene::ColliderHandle other);
        bool Shelters(NorvesLib::Core::EntityHandle entity) const;
        void RestoreExposure(NorvesLib::Core::EntityHandle entity) const;
        void RestoreAllExposures() const;
        void ClearOverlaps();
        void Tick();

        NorvesLib::Core::Container::TSharedPtr<Subscription> m_Subscription;
        NorvesLib::Core::Container::VariableArray<Overlap> m_Overlaps;
        bool m_bWarned = false;
    };
}
