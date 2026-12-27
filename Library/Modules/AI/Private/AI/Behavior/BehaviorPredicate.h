// 状態遷移の条件を、黒板の値と比較する述語として定義する。
#pragma once

#include "Container/VariableArray.h"
#include "Text/IdentityPool.h"
#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core
{
    class JsonValue;
} // namespace NorvesLib::Core

namespace NorvesLib::Modules::AI
{
    class Blackboard;

    /// 黒板の値を比較する条件を and と or で組み合わせた木。
    class BehaviorPredicate
    {
    public:
        /// and と or は合わせて 16 段まで入れ子にできる。失敗時は out を変えず、項目のパスと理由を error に返す。
        static bool Parse(const Core::JsonValue& value, const Core::Container::String& path,
                          BehaviorPredicate& out, Core::Container::String& error);

        /// 数値は double で比較し、== と != にも許容誤差を設けない。黒板にキーがない場合、その葉は偽になる。
        bool Evaluate(const Blackboard& board) const;

        /// 型が合わずに偽と判定した葉の延べ数を返す。警告は葉ごとに初回だけ出す。
        uint32_t GetTypeMismatchCount() const { return m_TypeMismatchCount; }

    private:
        enum class EKind : uint8_t { Number, Boolean, And, Or };
        enum class EComparison : uint8_t { Less, LessEqual, Equal, GreaterEqual, Greater, NotEqual };

        struct Node
        {
            Core::Identity Key;
            double Number = 0;
            size_t FirstChild = 0;
            size_t ChildCount = 0;
            EKind Kind = EKind::Number;
            EComparison Op = EComparison::Equal;
            bool bBoolean = false;
            mutable bool bWarned = false;
        };

        bool ParseNode(const Core::JsonValue& value, const Core::Container::String& path,
                       size_t index, uint32_t depth, Core::Container::String& error);
        static bool ParseLeaf(const Core::JsonValue& value, const Core::Container::String& path,
                              Node& node, Core::Container::String& error);
        bool EvaluateNode(const Node& node, const Blackboard& board) const;

        Core::Container::VariableArray<Node> m_Nodes;
        mutable uint32_t m_TypeMismatchCount = 0;
    };
} // namespace NorvesLib::Modules::AI
