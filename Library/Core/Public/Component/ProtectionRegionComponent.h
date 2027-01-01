// シーンに置いた領域で植生と踏み跡だけを保護する。プレイヤーや敵の行動は制限しない。
#pragma once

#include "Component/Component.h"
#include "Container/String.h"
#include "Vegetation/ProtectionRegionSet.h"

namespace NorvesLib::Core::Engine
{
    class Engine;
}

namespace NorvesLib::Core::Component
{
    // 持ち主から見た局所 XZ の頂点列を、シーンの一つのプロパティとして保存する。
    struct ProtectionRegionPoints
    {
        static constexpr const char* SchemaTypeName = "ProtectionRegionPoints";

        Container::VariableArray<Math::Vector2> Values;

        bool SerializeToString(Container::String& out) const;
        bool DeserializeFromString(const Container::String& source);
    };

    class ProtectionRegionComponent : public Component
    {
        REFLECTION_CLASS(ProtectionRegionComponent, Component)

    public:
        ProtectionRegionComponent();
        explicit ProtectionRegionComponent(const FieldInitializer* initializer);
        explicit ProtectionRegionComponent(const IUnknown* sourceObject);

        void BeginPlay() override;
        void EndPlay() override;
        void OnDisabled() override;
        void OnOwnerDeactivated() override;

        void SetShape(Vegetation::ProtectionShape shape)
        {
            getShape() = shape;
        }
        Vegetation::ProtectionShape GetShape() const
        {
            return Shape;
        }

        void SetStage(Vegetation::ProtectionStage stage)
        {
            getStage() = stage;
        }
        Vegetation::ProtectionStage GetStage() const
        {
            return Stage;
        }

        void SetPriority(int32_t priority)
        {
            getPriority() = priority;
        }
        int32_t GetPriority() const
        {
            return Priority;
        }

        void SetFalloff(float falloff)
        {
            getFalloff() = falloff;
        }
        float GetFalloff() const
        {
            return Falloff;
        }

        void SetRadius(float radius)
        {
            getRadius() = radius;
        }
        float GetRadius() const
        {
            return Radius;
        }

        void SetHalfExtentX(float extent)
        {
            getHalfExtentX() = extent;
        }
        float GetHalfExtentX() const
        {
            return HalfExtentX;
        }

        void SetHalfExtentZ(float extent)
        {
            getHalfExtentZ() = extent;
        }
        float GetHalfExtentZ() const
        {
            return HalfExtentZ;
        }

        void SetPoints(const Container::VariableArray<Math::Vector2>& points)
        {
            Points.Get().Values = points;
        }
        const Container::VariableArray<Math::Vector2>& GetPoints() const
        {
            return Points.Get().Values;
        }

        // 寸法と頂点はメートル単位で、持ち主の拡大率は使わない。
        // 持ち主がいないか、部品か持ち主が破棄予約中のときだけ false を返す。
        // 位置か回転が不正なときは Yaw を NaN にする。配置と形の誤りは ValidateProtectionRegion で調べる。
        bool BuildRegion(Vegetation::ProtectionRegion& out) const;

        Vegetation::ProtectionRegionId GetRegionId() const
        {
            return m_RegionId;
        }

        PROPERTY(Vegetation::ProtectionShape, Shape)
        PROPERTY(Vegetation::ProtectionStage, Stage)
        PROPERTY(int32_t, Priority)
        PROPERTY(float, Falloff)
        PROPERTY(float, Radius)
        PROPERTY(float, HalfExtentX)
        PROPERTY(float, HalfExtentZ)
        PROPERTY(ProtectionRegionPoints, Points)

    protected:
        void OnEcsRowAttached() override;
        void OnEcsRowDetaching() override;

    private:
        void SetDefaults();
        bool ReadRegion(Vegetation::ProtectionRegion& out, bool& changed) const;
        void RefreshRegion();
        void RemoveRegion();

        Engine::Engine* m_RegisteredEngine = nullptr;
        Vegetation::ProtectionRegionId m_RegionId = Vegetation::InvalidProtectionRegionId;
        Vegetation::ProtectionRegion m_LastRegion;
        Vegetation::ProtectionRegionValidation m_LastValidation;
        bool m_bAddFailed = false;
    };
} // namespace NorvesLib::Core::Component
