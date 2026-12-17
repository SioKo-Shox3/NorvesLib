// 行動の定義の JSON を検査し、不正な値のキーと配列の添字を知らせる。
#include "AI/Behavior/BehaviorJson.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <limits>

namespace NorvesLib::Modules::AI::BehaviorJson
{
    using Core::Container::AnsiStringView;
    using Core::Container::Span;
    using Core::Container::String;
    using Core::JsonDocument;
    using Core::JsonValue;

    bool Fail(String& error, const String& path, const char* reason)
    {
        error = path.empty() ? String(reason) : path + " " + reason;
        return false;
    }

    String Join(const String& path, const char* key)
    {
        return path.empty() ? String(key) : path + "." + key;
    }

    String Index(const String& path, size_t index)
    {
        char suffix[32];
        std::snprintf(suffix, sizeof(suffix), "[%zu]", index);
        return path + suffix;
    }

    namespace
    {
        constexpr const char* SyntaxError = "の JSON の構文または文字コードが不正です";

        struct JsonScope
        {
            bool IsArray;
            size_t Index;
            Span<const uint8_t> QuotedKey;
        };

        /// 拒否した値のパスを組み立てるときだけ、引用符で囲まれたキーのエスケープを解く。
        String ScopePath(Span<const JsonScope> scopes)
        {
            String path;
            for (const auto& scope : scopes)
            {
                if (scope.IsArray)
                {
                    path = Index(path, scope.Index);
                }
                else if (!scope.QuotedKey.empty())
                {
                    JsonDocument key;
                    if (JsonDocument::TryParseUtf8(scope.QuotedKey, key))
                    {
                        path = Join(path, key.GetRoot().AsString().c_str());
                    }
                }
            }
            return path.empty() ? String("$") : path;
        }

        /// 共通の解析器が文書を破棄する前に、深すぎる入れ子と double に収まらない数をパス付きで拒否する。
        bool CheckJsonTokens(Span<const uint8_t> json, String& error)
        {
            // 論理演算 1 段につきオブジェクトと配列を 1 つずつ使う。述語 16 段とその外側の定義を収める。
            JsonScope scopes[64]{};
            size_t depth = 0;
            for (size_t i = 0; i < json.size();)
            {
                const size_t start = i;
                const auto ch = json[i++];
                if (ch == '"')
                {
                    while (i < json.size())
                    {
                        const auto unit = json[i++];
                        if (unit == '"')
                        {
                            break;
                        }
                        if (unit == '\\' && i < json.size())
                        {
                            ++i;
                        }
                    }
                    if (depth && !scopes[depth - 1].IsArray)
                    {
                        scopes[depth - 1].QuotedKey = {json.data() + start, i - start};
                    }
                }
                else if (ch == '{' || ch == '[')
                {
                    if (depth == std::size(scopes))
                    {
                        return Fail(error, ScopePath({scopes, depth}), "の入れ子が深すぎます");
                    }
                    scopes[depth++] = {ch == '[', 0, {}};
                }
                else if (ch == '}' || ch == ']')
                {
                    if (!depth || scopes[depth - 1].IsArray != (ch == ']'))
                    {
                        return Fail(error, "$", SyntaxError);
                    }
                    --depth;
                }
                else if (ch == ',' && depth && scopes[depth - 1].IsArray)
                {
                    ++scopes[depth - 1].Index;
                }
                else if ((ch >= '0' && ch <= '9') || ch == '-' || ch == '+' ||
                         ch == 'I' || ch == 'i' || ch == 'N' || ch == 'n')
                {
                    const char* begin = reinterpret_cast<const char*>(json.data() + start);
                    const char* end = begin + (json.size() - start);
                    double number = 0;
                    const auto parsed = std::from_chars(begin + (ch == '+'), end, number);
                    if (parsed.ec == std::errc::result_out_of_range || !std::isfinite(number))
                    {
                        return Fail(error, ScopePath({scopes, depth}), "には表現可能な有限の数値が必要です");
                    }
                    if (parsed.ec == std::errc{})
                    {
                        i = start + static_cast<size_t>(parsed.ptr - begin);
                    }
                }
            }
            return true;
        }

        /// 親がオブジェクトでない場合と必須キーの欠落を拒否し、任意のキーがなければ読み取りを省く。
        template<typename Reader>
        bool ReadMember(const JsonValue& object, const char* key, const String& path, bool required,
                        String& error, Reader read)
        {
            if (!object.IsObject())
            {
                return Fail(error, path.empty() ? String("$") : path, "はオブジェクトにしてください");
            }
            const auto value = object.FindMember(key);
            if (!value.IsValid())
            {
                return !required || Fail(error, Join(path, key), "がありません");
            }
            return read(value, Join(path, key));
        }

        /// 数値以外と非有限値を拒否し、float への丸めで範囲外の値が紛れ込む前に上下限を調べる。
        bool CheckFloat(JsonValue value, const String& path, float minValue, float maxValue, String& error)
        {
            const double number = value.AsNumber();
            if (!value.IsNumber() || !std::isfinite(number))
            {
                return Fail(error, path, "は有限の数値にしてください");
            }
            if (number < minValue || number > maxValue)
            {
                char reason[128];
                std::snprintf(reason, sizeof(reason), "は %.9g 以上 %.9g 以下にしてください", minValue, maxValue);
                return Fail(error, path, reason);
            }
            if (std::abs(number) > std::numeric_limits<float>::max() ||
                (number != 0 && static_cast<float>(number) == 0))
            {
                return Fail(error, path, "は float で表現できる数値にしてください");
            }
            return true;
        }

        /// 配列以外と要素数の違いを拒否し、値が不正なときは添字を付けて知らせる。
        bool CheckFloatArray(JsonValue value, const String& path, size_t count, float minValue,
                             float maxValue, String& error)
        {
            if (!value.IsArray() || value.GetArraySize() != count)
            {
                char reason[96];
                std::snprintf(reason, sizeof(reason), "は数値 %zu 個の配列にしてください", count);
                return Fail(error, path, reason);
            }
            for (size_t i = 0; i < count; ++i)
            {
                if (!CheckFloat(value.GetArrayElement(i), Index(path, i), minValue, maxValue, error))
                {
                    return false;
                }
            }
            return true;
        }
    } // namespace

    bool ParseDocument(Span<const uint8_t> bytes, JsonDocument& out, String& error)
    {
        error.clear();
        out.Reset();
        if (!bytes.data())
        {
            return Fail(error, "$", SyntaxError);
        }
        if (bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf)
        {
            bytes = {bytes.data() + 3, bytes.size() - 3};
        }
        if (!CheckJsonTokens(bytes, error))
        {
            return false;
        }
        return JsonDocument::TryParseUtf8(bytes, out) || Fail(error, "$", SyntaxError);
    }

    bool CheckKeys(const JsonValue& object, const String& path, Span<const char* const> allowed, String& error)
    {
        if (!object.IsObject())
        {
            return Fail(error, path.empty() ? String("$") : path, "はオブジェクトにしてください");
        }
        for (size_t i = 0; i < object.GetObjectSize(); ++i)
        {
            const auto& name = object.GetMemberName(i);
            if (std::find(allowed.begin(), allowed.end(), name) == allowed.end())
            {
                return Fail(error, Join(path, name.c_str()), "は未知のキーです");
            }
            for (size_t j = 0; j < i; ++j)
            {
                if (object.GetMemberName(j) == name)
                {
                    return Fail(error, Join(path, name.c_str()), "が重複しています");
                }
            }
        }
        return true;
    }

    bool CheckKeys(const JsonValue& object, const String& path, std::initializer_list<const char*> allowed,
                   String& error)
    {
        return CheckKeys(object, path, Span<const char* const>(allowed.begin(), allowed.size()), error);
    }

    bool ReadFloat(const JsonValue& object, const char* key, const String& path, float& out, bool required,
                   float minValue, float maxValue, String& error)
    {
        return ReadMember(object, key, path, required, error, [&](JsonValue value, const String& field)
        {
            if (!CheckFloat(value, field, minValue, maxValue, error))
            {
                return false;
            }
            out = static_cast<float>(value.AsNumber());
            return true;
        });
    }

    bool ReadInt(const JsonValue& object, const char* key, const String& path, int32_t& out, bool required,
                 int32_t minValue, int32_t maxValue, String& error)
    {
        return ReadMember(object, key, path, required, error, [&](JsonValue value, const String& field)
        {
            if (!value.IsIntegerLiteral())
            {
                return Fail(error, field, "は小数点や指数を使わずに整数で指定してください");
            }
            const double number = value.AsNumber();
            if (number < minValue || number > maxValue)
            {
                char reason[128];
                std::snprintf(reason, sizeof(reason), "は %d 以上 %d 以下にしてください", minValue, maxValue);
                return Fail(error, field, reason);
            }
            out = static_cast<int32_t>(number);
            return true;
        });
    }

    bool ReadBool(const JsonValue& object, const char* key, const String& path, bool& out, bool required, String& error)
    {
        return ReadMember(object, key, path, required, error, [&](JsonValue value, const String& field)
        {
            if (!value.IsBoolean())
            {
                return Fail(error, field, "は true または false にしてください");
            }
            out = value.AsBool();
            return true;
        });
    }

    bool ReadString(const JsonValue& object, const char* key, const String& path, String& out, bool required,
                    bool allowEmpty, String& error)
    {
        return ReadMember(object, key, path, required, error, [&](JsonValue value, const String& field)
        {
            if (!value.IsString())
            {
                return Fail(error, field, "は文字列にしてください");
            }
            if (!allowEmpty && value.AsString().empty())
            {
                return Fail(error, field, "は空でない文字列にしてください");
            }
            out = value.AsString();
            return true;
        });
    }

    bool ReadFloatPair(const JsonValue& object, const char* key, const String& path, float& outMin, float& outMax,
                       bool required, float minValue, float maxValue, String& error)
    {
        return ReadMember(object, key, path, required, error, [&](JsonValue value, const String& field)
        {
            if (!CheckFloatArray(value, field, 2, minValue, maxValue, error))
            {
                return false;
            }
            const double first = value.GetArrayElement(0).AsNumber();
            const double second = value.GetArrayElement(1).AsNumber();
            if (first > second)
            {
                return Fail(error, field, "の最小が最大より大きいです");
            }
            outMin = static_cast<float>(first);
            outMax = static_cast<float>(second);
            return true;
        });
    }

    bool ReadFloatArray(const JsonValue& object, const char* key, const String& path, float* out, size_t count,
                        bool required, float minValue, float maxValue, String& error)
    {
        return ReadMember(object, key, path, required, error, [&](JsonValue value, const String& field)
        {
            if (!CheckFloatArray(value, field, count, minValue, maxValue, error))
            {
                return false;
            }
            for (size_t i = 0; i < count; ++i)
            {
                out[i] = static_cast<float>(value.GetArrayElement(i).AsNumber());
            }
            return true;
        });
    }

    bool IsValidName(AnsiStringView name)
    {
        if (name.empty() || name.size() > 64)
        {
            return false;
        }
        for (const char ch : name)
        {
            if (!(ch >= 'A' && ch <= 'Z') && !(ch >= 'a' && ch <= 'z') &&
                !(ch >= '0' && ch <= '9') && ch != '_')
            {
                return false;
            }
        }
        return true;
    }

    bool ReadName(const JsonValue& object, const char* key, const String& path, String& out, bool required, String& error)
    {
        return ReadMember(object, key, path, required, error, [&](JsonValue value, const String& field)
        {
            if (!value.IsString() || !IsValidName(value.AsString()))
            {
                return Fail(error, field, "は半角英数字とアンダースコアだけで 1～64 文字にしてください");
            }
            out = value.AsString();
            return true;
        });
    }
} // namespace NorvesLib::Modules::AI::BehaviorJson
