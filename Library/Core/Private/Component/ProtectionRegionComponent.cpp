// 再生中の保護領域を持ち主の位置と向きに合わせ、設定や配置が変わったときに地図を更新する。
#include "Component/ProtectionRegionComponent.h"

#include "Engine/Engine.h"
#include "Logging/LogMacros.h"
#include "Object/World.h"
#include "Text/JsonDocument.h"
#include "Text/JsonWriter.h"
#include "Vegetation/Vegetation.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace NorvesLib::Core::Component
{
    IMPLEMENT_CLASS(ProtectionRegionComponent, Component)

    namespace
    {
        bool ReadCoordinate(JsonValue value, float& out)
        {
            if (!value.IsNumber())
            {
                return false;
            }
            const double number = value.AsNumber();
            if (!std::isfinite(number) || std::abs(number) > std::numeric_limits<float>::max())
            {
                return false;
            }
            out = static_cast<float>(number);
            return number == 0.0 || out != 0.0f;
        }

        float GetOwnerYaw(const Math::Transform& transform)
        {
            // 局所 +Z を水平面に投影する。+Z が鉛直を向くときは局所 +X から求める。
            const auto forward = transform.TransformDirection(Math::Vector3(0.0f, 0.0f, 1.0f));
            if (forward.x * forward.x + forward.z * forward.z > 1.0e-8f)
            {
                return std::atan2(forward.x, forward.z);
            }
            const auto right = transform.TransformDirection(Math::Vector3(1.0f, 0.0f, 0.0f));
            return std::atan2(-right.z, right.x);
        }

        bool SameNumber(float a, float b)
        {
            // 編集中に同じ欄に NaN が残っていても、毎フレームの変更とはみなさない。
            return a == b || (std::isnan(a) && std::isnan(b));
        }

        bool SamePoint(const Math::Vector2& a, const Math::Vector2& b)
        {
            return SameNumber(a.x, b.x) && SameNumber(a.y, b.y);
        }
    }

    bool ProtectionRegionPoints::SerializeToString(Container::String& out) const
    {
        JsonWriter writer;
        writer.BeginArray();
        for (const auto& point : Values)
        {
            writer.BeginArray();
            writer.WriteNumberElement(point.x);
            writer.WriteNumberElement(point.y);
            writer.EndArray();
        }
        writer.EndArray();
        if (!writer.IsComplete())
        {
            return false;
        }
        out = writer.ToString();
        return true;
    }

    bool ProtectionRegionPoints::DeserializeFromString(const Container::String& source)
    {
        JsonDocument document;
        if (!JsonDocument::TryParse(source, document) || !document.GetRoot().IsArray())
        {
            return false;
        }

        // 編集途中の頂点列も保存できるよう、頂点数や辺の交差は登録時に調べる。
        const auto root = document.GetRoot();
        Container::VariableArray<Math::Vector2> points;
        points.reserve(root.GetArraySize());
        for (size_t i = 0; i < root.GetArraySize(); ++i)
        {
            const auto pair = root.GetArrayElement(i);
            Math::Vector2 point;
            if (!pair.IsArray() || pair.GetArraySize() != 2 ||
                !ReadCoordinate(pair.GetArrayElement(0), point.x) ||
                !ReadCoordinate(pair.GetArrayElement(1), point.y))
            {
                return false;
            }
            points.push_back(point);
        }
        Values.swap(points);
        return true;
    }

    ProtectionRegionComponent::ProtectionRegionComponent()
        : Component()
    {
        SetDefaults();
    }

    ProtectionRegionComponent::ProtectionRegionComponent(const FieldInitializer* initializer)
        : Component(initializer)
    {
        SetDefaults();
    }

    ProtectionRegionComponent::ProtectionRegionComponent(const IUnknown* sourceObject)
        : Component(sourceObject)
    {
        SetDefaults();
    }

    void ProtectionRegionComponent::SetDefaults()
    {
        SetShape(Vegetation::ProtectionShape::Circle);
        SetStage(Vegetation::ProtectionStage::Freeze);
        SetPriority(0);
        // ぼかし幅、半径、箱の半分の寸法の既定値は仮の距離（m）。
        SetFalloff(2.0f);
        SetRadius(10.0f);
        SetHalfExtentX(10.0f);
        SetHalfExtentZ(10.0f);
        SetTickEnabled(false);
    }

    bool ProtectionRegionComponent::BuildRegion(Vegetation::ProtectionRegion& out) const
    {
        bool changed;
        return ReadRegion(out, changed);
    }

    bool ProtectionRegionComponent::ReadRegion(Vegetation::ProtectionRegion& out, bool& changed) const
    {
        const Entity* owner = GetOwner();
        if (!owner || IsPendingDestroy() || owner->IsPendingDestroy())
        {
            return false;
        }

        // 親を動かした直後でも、現在の局所変換からワールドの位置と向きを求める。
        auto transform = owner->EvaluateWorldTransform();
        const auto& position = transform.position;
        auto& rotation = transform.rotation;
        const float lengthSquared = rotation.x * rotation.x + rotation.y * rotation.y +
                                    rotation.z * rotation.z + rotation.w * rotation.w;
        // 領域には高さの欄がないため、位置の Y を含む配置の誤りを Yaw の NaN で伝える。
        float yaw = std::numeric_limits<float>::quiet_NaN();
        if (std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z) &&
            std::isfinite(lengthSquared) && lengthSquared > 0.0f)
        {
            const float length = std::sqrt(lengthSquared);
            rotation = Math::Quaternion(rotation.x / length, rotation.y / length, rotation.z / length, rotation.w / length);
            yaw = GetOwnerYaw(transform);
        }

        changed = out.Shape != GetShape() || out.Stage != GetStage() || out.Priority != GetPriority();
        out.Shape = GetShape();
        out.Stage = GetStage();
        out.Priority = GetPriority();

        const auto setFloat = [&changed](float& field, float value)
        {
            changed = changed || !SameNumber(field, value);
            field = value;
        };
        setFloat(out.CenterX, position.x);
        setFloat(out.CenterZ, position.z);
        setFloat(out.Yaw, yaw);
        setFloat(out.Falloff, GetFalloff());
        setFloat(out.Radius, GetRadius());
        setFloat(out.HalfExtentX, GetHalfExtentX());
        setFloat(out.HalfExtentZ, GetHalfExtentZ());

        // 持ち主だけが動いたときも、局所座標の頂点列はそのまま使える。
        const auto& points = GetPoints();
        if (!std::equal(points.begin(), points.end(), out.Points.begin(), out.Points.end(), SamePoint))
        {
            out.Points = points;
            changed = true;
        }
        return true;
    }

    void ProtectionRegionComponent::BeginPlay()
    {
        if (bBegunPlay)
        {
            return;
        }
        Component::BeginPlay();

        Entity* owner = GetOwner();
        World* world = owner ? owner->GetWorld() : nullptr;
        if (!Engine::GEngine || !world)
        {
            LOG_WARNING("PROTECTION_REGION_SKIPPED status=MissingEngineOrWorld エンジンまたは持ち主の World がありません");
            return;
        }
        if (!world->FindComponentTick(StaticClass()))
        {
            ComponentTickRegistration tick;
            tick.Name = "ProtectionRegion.Refresh";
            tick.Run = [](Component& component, float)
            {
                static_cast<ProtectionRegionComponent&>(component).RefreshRegion();
            };
            tick.TimeChannel = Engine::TimeChannel::Unscaled;
            world->RegisterComponentTick(StaticClass(), tick);
        }
        m_RegisteredEngine = Engine::GEngine;
        SetTickEnabled(true);
        SetTickWhenPaused(true);
        RefreshRegion();
    }

    void ProtectionRegionComponent::OnEcsRowAttached()
    {
        Component::OnEcsRowAttached();
        // 再生開始時に行の作成が予約中だった場合は、取り外しの通知を受けられるようになった時点で登録する。
        if (bBegunPlay)
        {
            RefreshRegion();
        }
    }

    void ProtectionRegionComponent::OnEcsRowDetaching()
    {
        // オブジェクトの解放が遅れる場合も、World から外れる時点で保護を解く。
        RemoveRegion();
        Component::OnEcsRowDetaching();
    }

    void ProtectionRegionComponent::RefreshRegion()
    {
        const Entity* owner = GetOwner();
        bool changed;
        if (!bBegunPlay || !m_RegisteredEngine || GetEcsEntity().IsNull() ||
            !IsEnabled() || !owner || !owner->IsActiveInHierarchy() || !ReadRegion(m_LastRegion, changed))
        {
            RemoveRegion();
            return;
        }

        auto& map = m_RegisteredEngine->GetVegetation().GetProtectionMap();
        if (!changed && (!m_LastValidation.Succeeded() || m_bAddFailed || map.FindRegion(m_RegionId)))
        {
            return;
        }

        m_bAddFailed = false;
        const auto validation = Vegetation::ValidateProtectionRegion(m_LastRegion);
        if (!validation.Succeeded())
        {
            RemoveRegion();
            if (validation.Error != m_LastValidation.Error || validation.PointIndex != m_LastValidation.PointIndex ||
                validation.OtherEdgeIndex != m_LastValidation.OtherEdgeIndex)
            {
                LOG_WARNING("PROTECTION_REGION_INVALID ownerId=%llu error=%s pointIndex=%lld otherEdgeIndex=%lld %s",
                            static_cast<unsigned long long>(GetOwnerId()),
                            Vegetation::GetProtectionRegionErrorName(validation.Error),
                            static_cast<long long>(validation.PointIndex), static_cast<long long>(validation.OtherEdgeIndex),
                            Vegetation::GetProtectionRegionErrorDescription(validation.Error));
            }
            m_LastValidation = validation;
            return;
        }
        m_LastValidation = validation;

        if (m_RegionId != Vegetation::InvalidProtectionRegionId && map.UpdateRegion(m_RegionId, m_LastRegion))
        {
            return;
        }
        m_RegionId = map.AddRegion(m_LastRegion);
        if (m_RegionId == Vegetation::InvalidProtectionRegionId)
        {
            m_bAddFailed = true;
            LOG_WARNING("PROTECTION_REGION_SKIPPED status=AddFailed ownerId=%llu 保護領域を登録できません",
                        static_cast<unsigned long long>(GetOwnerId()));
        }
    }

    void ProtectionRegionComponent::RemoveRegion()
    {
        if (m_RegisteredEngine && m_RegionId != Vegetation::InvalidProtectionRegionId)
        {
            m_RegisteredEngine->GetVegetation().GetProtectionMap().RemoveRegion(m_RegionId);
            m_RegionId = Vegetation::InvalidProtectionRegionId;
        }
    }

    void ProtectionRegionComponent::OnDisabled()
    {
        RemoveRegion();
    }

    void ProtectionRegionComponent::OnOwnerDeactivated()
    {
        RemoveRegion();
    }

    void ProtectionRegionComponent::EndPlay()
    {
        RemoveRegion();
        m_RegisteredEngine = nullptr;
        m_LastValidation = {};
        m_bAddFailed = false;
        SetTickWhenPaused(false);
        SetTickEnabled(false);
        Component::EndPlay();
    }
} // namespace NorvesLib::Core::Component
