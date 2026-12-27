// JSON の遷移条件を読み込み、黒板の値を使って評価する。
#include "AI/Behavior/BehaviorPredicate.h"

#include "AI/Behavior/BehaviorJson.h"
#include "AI/Behavior/Blackboard.h"
#include "Logging/LogMacros.h"
#include <cmath>
#include <utility>

namespace NorvesLib::Modules::AI
{
    using Core::Container::String;
    using Core::JsonValue;
    using BehaviorJson::Fail;
    using BehaviorJson::Join;

    bool BehaviorPredicate::Parse(const JsonValue& value, const String& path, BehaviorPredicate& out, String& error)
    {
        BehaviorPredicate parsed;
        parsed.m_Nodes.emplace_back();
        if (!parsed.ParseNode(value, path, 0, 0, error))
        {
            return false;
        }
        out = std::move(parsed);
        error.clear();
        return true;
    }

    bool BehaviorPredicate::ParseNode(const JsonValue& value, const String& path, size_t index,
                                      uint32_t depth, String& error)
    {
        if (!BehaviorJson::CheckKeys(value, path, {"key", "op", "value", "and", "or"}, error))
        {
            return false;
        }

        const bool bIsAnd = value.HasMember("and");
        if (!bIsAnd && !value.HasMember("or"))
        {
            return ParseLeaf(value, path, m_Nodes[index], error);
        }

        const char* key = bIsAnd ? "and" : "or";
        const String childrenPath = Join(path, key);
        if (value.GetObjectSize() != 1)
        {
            return Fail(error, childrenPath, "と同じオブジェクトに他のキーは指定できません");
        }
        if (depth >= 16)
        {
            return Fail(error, childrenPath, "の入れ子が深すぎます。and と or は合わせて 16 段までです");
        }
        const auto children = value.FindMember(key);
        if (!children.IsArray() || children.GetArraySize() == 0)
        {
            return Fail(error, childrenPath, "には条件を 1 つ以上含む配列を指定してください");
        }

        // 直接の子を連続して確保する。再帰中に配列が再配置されるので、添字だけを引き継ぐ。
        const size_t first = m_Nodes.size();
        const size_t count = children.GetArraySize();
        m_Nodes[index].Kind = bIsAnd ? EKind::And : EKind::Or;
        m_Nodes[index].FirstChild = first;
        m_Nodes[index].ChildCount = count;
        m_Nodes.resize(first + count);
        for (size_t i = 0; i < count; ++i)
        {
            if (!ParseNode(children.GetArrayElement(i), BehaviorJson::Index(childrenPath, i),
                           first + i, depth + 1, error))
            {
                return false;
            }
        }
        return true;
    }

    bool BehaviorPredicate::ParseLeaf(const JsonValue& value, const String& path, Node& node, String& error)
    {
        String key;
        String op;
        if (!BehaviorJson::ReadString(value, "key", path, key, true, false, error) ||
            !BehaviorJson::ReadString(value, "op", path, op, true, false, error))
        {
            return false;
        }
        if (op == "<")
        {
            node.Op = EComparison::Less;
        }
        else if (op == "<=")
        {
            node.Op = EComparison::LessEqual;
        }
        else if (op == "==")
        {
            node.Op = EComparison::Equal;
        }
        else if (op == ">=")
        {
            node.Op = EComparison::GreaterEqual;
        }
        else if (op == ">")
        {
            node.Op = EComparison::Greater;
        }
        else if (op == "!=")
        {
            node.Op = EComparison::NotEqual;
        }
        else
        {
            return Fail(error, Join(path, "op"), "は < <= == >= > != のどれかにしてください");
        }

        const auto expected = value.FindMember("value");
        if (expected.IsBoolean())
        {
            if (node.Op != EComparison::Equal && node.Op != EComparison::NotEqual)
            {
                return Fail(error, Join(path, "op"), "には真偽値の比較に使える == または != を指定してください");
            }
            node.Kind = EKind::Boolean;
            node.bBoolean = expected.AsBool();
        }
        else if (expected.IsNumber() && std::isfinite(expected.AsNumber()))
        {
            node.Kind = EKind::Number;
            node.Number = expected.AsNumber();
        }
        else
        {
            return Fail(error, Join(path, "value"), "には有限の数値または真偽値を指定してください");
        }
        node.Key = Core::Identity(key);
        return true;
    }

    bool BehaviorPredicate::Evaluate(const Blackboard& board) const
    {
        return !m_Nodes.empty() && EvaluateNode(m_Nodes.front(), board);
    }

    bool BehaviorPredicate::EvaluateNode(const Node& node, const Blackboard& board) const
    {
        if (node.Kind == EKind::And || node.Kind == EKind::Or)
        {
            const bool bIsAnd = node.Kind == EKind::And;
            for (size_t i = 0; i < node.ChildCount; ++i)
            {
                const bool bResult = EvaluateNode(m_Nodes[node.FirstChild + i], board);
                if ((bIsAnd && !bResult) || (!bIsAnd && bResult))
                {
                    return bResult;
                }
            }
            return bIsAnd;
        }

        const BBValue* value = board.Find(node.Key);
        if (!value)
        {
            return false;
        }
        if (node.Kind == EKind::Boolean)
        {
            bool bActual;
            if (value->TryGetBool(bActual))
            {
                return node.Op == EComparison::Equal ? bActual == node.bBoolean : bActual != node.bBoolean;
            }
        }
        else
        {
            double actual;
            if (value->TryGetNumber(actual))
            {
                switch (node.Op)
                {
                case EComparison::Less:         return actual < node.Number;
                case EComparison::LessEqual:    return actual <= node.Number;
                case EComparison::Equal:        return actual == node.Number;
                case EComparison::GreaterEqual: return actual >= node.Number;
                case EComparison::Greater:      return actual > node.Number;
                case EComparison::NotEqual:     return actual != node.Number;
                }
            }
        }

        ++m_TypeMismatchCount;
        if (!node.bWarned)
        {
            node.bWarned = true;
            NORVES_LOG_WARNING("AI", "黒板のキー「%s」の値が遷移条件の型と一致しません。%sが必要です。",
                               node.Key.ToString().c_str(), node.Kind == EKind::Boolean ? "真偽値" : "数値");
        }
        return false;
    }
} // namespace NorvesLib::Modules::AI
