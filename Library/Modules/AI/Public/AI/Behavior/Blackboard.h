// 行動の判断に使う黒板と、黒板に保存できる値の型を定義する。
#pragma once

#include "Container/UnorderedMap.h"
#include "Math/Vector3.h"
#include "Object/EntityHandle.h"
#include "Text/IdentityPool.h"
#include <cstddef>
#include <cstdint>

namespace NorvesLib::Modules::AI
{
    enum class EBBType : uint8_t { None, Float, Int, Bool, Vector3, Entity };

    /// 型が一致したときだけ値を取り出す。失敗時は出力を変更しない。
    struct BBValue
    {
        BBValue() = default;
        static BBValue MakeFloat(float value);
        static BBValue MakeInt(int32_t value);
        static BBValue MakeBool(bool value);
        static BBValue MakeVector3(const Math::Vector3& value);
        static BBValue MakeEntity(Core::EntityHandle value);

        EBBType GetType() const { return m_Type; }
        bool TryGetFloat(float& out) const;
        bool TryGetInt(int32_t& out) const;
        bool TryGetBool(bool& out) const;
        bool TryGetVector3(Math::Vector3& out) const;
        bool TryGetEntity(Core::EntityHandle& out) const;

        /// 数値の比較用に Float と Int だけを double で返す。
        bool TryGetNumber(double& out) const;

    private:
        // ベクトルとハンドルは構成要素だけを保存し、取り出すときに元の型に戻す。
        union Storage
        {
            float Float;
            int32_t Int;
            bool Bool;
            struct { float X, Y, Z; } Vector;
            struct { uint32_t SlotIndex, Generation, WorldId; } Entity;
        };

        BBValue(EBBType type, Storage data) : m_Type(type), m_Data(data) {}

        EBBType m_Type = EBBType::None;
        Storage m_Data{};
    };

    static_assert(sizeof(BBValue) <= 32);

    /// 個体ごとに、知覚や行動の値を名前で共有する。
    class Blackboard
    {
    public:
        /// 同じキーの値は型ごと上書きする。空のキーは無視する。
        void Set(Core::Identity key, const BBValue& value);
        void SetFloat(Core::Identity key, float value) { Set(key, BBValue::MakeFloat(value)); }
        void SetInt(Core::Identity key, int32_t value) { Set(key, BBValue::MakeInt(value)); }
        void SetBool(Core::Identity key, bool value) { Set(key, BBValue::MakeBool(value)); }
        void SetVector3(Core::Identity key, const Math::Vector3& value) { Set(key, BBValue::MakeVector3(value)); }
        void SetEntity(Core::Identity key, Core::EntityHandle value) { Set(key, BBValue::MakeEntity(value)); }

        /// キーが無ければ nullptr。返した値は黒板が所有する。
        const BBValue* Find(Core::Identity key) const;
        bool TryGetFloat(Core::Identity key, float& out) const;
        bool TryGetInt(Core::Identity key, int32_t& out) const;
        bool TryGetBool(Core::Identity key, bool& out) const;
        bool TryGetVector3(Core::Identity key, Math::Vector3& out) const;
        bool TryGetEntity(Core::Identity key, Core::EntityHandle& out) const;
        bool TryGetNumber(Core::Identity key, double& out) const;

        /// キーが存在して削除したときだけ true を返す。
        bool Remove(Core::Identity key);
        void Clear() { m_Values.clear(); }
        size_t Size() const { return m_Values.size(); }

    private:
        Core::Container::UnorderedMap<Core::Identity, BBValue, Core::Identity::Hasher> m_Values;
    };
}
