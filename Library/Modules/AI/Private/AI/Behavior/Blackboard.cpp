// 黒板への値の登録と、型を確かめて値を取り出す処理を実装する。
#include "AI/Behavior/Blackboard.h"
#include "AI/Behavior/BehaviorTypes.h"
#include "AI/Behavior/AnimalExpressionState.h"

namespace NorvesLib::Modules::AI
{
    BBValue BBValue::MakeFloat(float value)
    {
        return {EBBType::Float, {.Float = value}};
    }

    BBValue BBValue::MakeInt(int32_t value)
    {
        return {EBBType::Int, {.Int = value}};
    }

    BBValue BBValue::MakeBool(bool value)
    {
        return {EBBType::Bool, {.Bool = value}};
    }

    BBValue BBValue::MakeVector3(const Math::Vector3& value)
    {
        return {EBBType::Vector3, {.Vector = {value.x, value.y, value.z}}};
    }

    BBValue BBValue::MakeEntity(Core::EntityHandle value)
    {
        return {EBBType::Entity, {.Entity = {value.SlotIndex, value.Generation, value.WorldId}}};
    }

    bool BBValue::TryGetFloat(float& out) const
    {
        if (m_Type != EBBType::Float)
        {
            return false;
        }
        out = m_Data.Float;
        return true;
    }

    bool BBValue::TryGetInt(int32_t& out) const
    {
        if (m_Type != EBBType::Int)
        {
            return false;
        }
        out = m_Data.Int;
        return true;
    }

    bool BBValue::TryGetBool(bool& out) const
    {
        if (m_Type != EBBType::Bool)
        {
            return false;
        }
        out = m_Data.Bool;
        return true;
    }

    bool BBValue::TryGetVector3(Math::Vector3& out) const
    {
        if (m_Type != EBBType::Vector3)
        {
            return false;
        }
        const auto& v = m_Data.Vector;
        out = Math::Vector3(v.X, v.Y, v.Z);
        return true;
    }

    bool BBValue::TryGetEntity(Core::EntityHandle& out) const
    {
        if (m_Type != EBBType::Entity)
        {
            return false;
        }
        const auto& entity = m_Data.Entity;
        out = Core::EntityHandle{entity.SlotIndex, entity.Generation, entity.WorldId};
        return true;
    }

    bool BBValue::TryGetNumber(double& out) const
    {
        switch (m_Type)
        {
        case EBBType::Float:
            out = m_Data.Float;
            return true;
        case EBBType::Int:
            out = m_Data.Int;
            return true;
        default:
            return false;
        }
    }

    void Blackboard::Set(Core::Identity key, const BBValue& value)
    {
        if (key.IsValid())
        {
            m_Values.insert_or_assign(key, value);
        }
    }

    const BBValue* Blackboard::Find(Core::Identity key) const
    {
        const auto it = m_Values.find(key);
        return it != m_Values.end() ? &it->second : nullptr;
    }

    bool Blackboard::TryGetFloat(Core::Identity key, float& out) const
    {
        const BBValue* value = Find(key);
        return value && value->TryGetFloat(out);
    }

    bool Blackboard::TryGetInt(Core::Identity key, int32_t& out) const
    {
        const BBValue* value = Find(key);
        return value && value->TryGetInt(out);
    }

    bool Blackboard::TryGetBool(Core::Identity key, bool& out) const
    {
        const BBValue* value = Find(key);
        return value && value->TryGetBool(out);
    }

    bool Blackboard::TryGetVector3(Core::Identity key, Math::Vector3& out) const
    {
        const BBValue* value = Find(key);
        return value && value->TryGetVector3(out);
    }

    bool Blackboard::TryGetEntity(Core::Identity key, Core::EntityHandle& out) const
    {
        const BBValue* value = Find(key);
        return value && value->TryGetEntity(out);
    }

    bool Blackboard::TryGetNumber(Core::Identity key, double& out) const
    {
        const BBValue* value = Find(key);
        return value && value->TryGetNumber(out);
    }

    bool Blackboard::Remove(Core::Identity key)
    {
        return m_Values.erase(key) != 0;
    }
}
