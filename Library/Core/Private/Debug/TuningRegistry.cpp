// 調整値の登録、グループ単位の JSON 保存と変更の反映。
#include "Debug/TuningRegistry.h"

#include "Asset/FileChangeWatcher.h"
#include "Logging/LogMacros.h"
#include "Platform/PlatformFile.h"
#include "Text/JsonDocument.h"
#include "Text/JsonWriter.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <utility>

namespace NorvesLib::Debug
{
    using Core::Container::MakeUnique;
    using Core::Container::Span;
    using Core::Container::String;
    using Core::Container::TUniquePtr;
    using Core::Container::VariableArray;
    using Core::JsonDocument;
    using Core::JsonValue;
    using Core::JsonWriter;
    namespace Asset = Core::Asset;
    namespace Platform = Core::Platform;

    namespace
    {
        // 変更を最初に見た時点で 1 回と数え、次も同じなら確定する。最長 0.1 秒 × 2 にフレームの遅れが加わる。
        constexpr double PollInterval = 0.1;
        constexpr double MaxExactInteger = 9007199254740992.0;

        bool ValidName(const String& name)
        {
            return !name.empty() && name.size() <= 64 && std::all_of(name.begin(), name.end(), [](char ch)
            {
                return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                       (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
            });
        }

        double Clamp(const String& group, const TuningItem& item, double value)
        {
            const double result = std::isnan(value) ? item.Min : std::clamp(value, item.Min, item.Max);
            if (value != result)
            {
                NORVES_LOG_WARNING("Tuning", "%s.%s の値 %.17g を範囲内の %.17g に丸めました。",
                                   group.c_str(), item.Name.c_str(), value, result);
            }
            return result;
        }

        Math::Vector3 ClampVector(const String& group, const TuningItem& item, double x, double y, double z)
        {
            return {static_cast<float>(Clamp(group, item, x)), static_cast<float>(Clamp(group, item, y)),
                    static_cast<float>(Clamp(group, item, z))};
        }

        bool IsFiniteNumber(const JsonValue& value)
        {
            return value.IsNumber() && std::isfinite(value.AsNumber());
        }

        // 未登録の値は入れ子も元の順で写す。キーの切り詰めや整数の精度落ちが起こり得る場合は保存を中止する。
        bool WriteValue(JsonWriter& writer, const char* key, const JsonValue& value)
        {
            if (value.IsObject())
            {
                if (key)
                {
                    writer.BeginObject(key);
                }
                else
                {
                    writer.BeginObject();
                }
                for (size_t index = 0; index < value.GetObjectSize(); ++index)
                {
                    const String& name = value.GetMemberName(index);
                    if (name.find('\0') != String::npos ||
                        !WriteValue(writer, name.c_str(), value.GetMemberValue(index)))
                    {
                        return false;
                    }
                }
                writer.EndObject();
            }
            else if (value.IsArray())
            {
                if (key)
                {
                    writer.BeginArray(key);
                }
                else
                {
                    writer.BeginArray();
                }
                for (size_t index = 0; index < value.GetArraySize(); ++index)
                {
                    if (!WriteValue(writer, nullptr, value.GetArrayElement(index)))
                    {
                        return false;
                    }
                }
                writer.EndArray();
            }
            else if (value.IsString())
            {
                if (key)
                {
                    writer.WriteString(key, value.AsString());
                }
                else
                {
                    writer.WriteStringElement(value.AsString());
                }
            }
            else if (value.IsNumber())
            {
                const double number = value.AsNumber();
                if (value.IsIntegerLiteral() && (number <= -MaxExactInteger || number >= MaxExactInteger))
                {
                    return false;
                }
                if (key && value.IsIntegerLiteral())
                {
                    writer.WriteInt64(key, static_cast<int64_t>(number));
                }
                else if (key)
                {
                    writer.WriteNumber(key, number);
                }
                else
                {
                    // 配列には整数専用 API がないが、この範囲の整数は double で正確に書ける。
                    writer.WriteNumberElement(number);
                }
            }
            else if (value.IsBoolean())
            {
                if (key)
                {
                    writer.WriteBool(key, value.AsBool());
                }
                else
                {
                    writer.WriteBoolElement(value.AsBool());
                }
            }
            else if (value.IsNull())
            {
                if (key)
                {
                    writer.WriteNull(key);
                }
                else
                {
                    writer.WriteNullElement();
                }
            }
            else
            {
                return false;
            }
            return !writer.HasError();
        }

#if NORVES_ENABLE_LOGGING
        String Describe(const JsonValue& value)
        {
            if (!value.IsValid())
            {
                return "指定なし";
            }
            JsonWriter writer;
            if (value.IsNumber())
            {
                writer.WriteNumberElement(value.AsNumber());
            }
            else if (!WriteValue(writer, nullptr, value))
            {
                return "表現できない値";
            }
            return writer.ToString();
        }
#endif

        Span<const uint8_t> WithoutBom(Span<const uint8_t> text)
        {
            if (text.size() >= 3 && text[0] == 0xef && text[1] == 0xbb && text[2] == 0xbf)
            {
                return text.subspan(3);
            }
            return text;
        }

        // キーの比較は復号済みの木で行い、原文をたどるためにメンバーと要素の順番を控える。
        struct SourceField
        {
            JsonValue Value;
            VariableArray<size_t> Indices;
            bool bMissingKey = false;
        };

        const char* FindUniqueMember(JsonValue object, const String& key, size_t& index)
        {
            index = String::npos;
            for (size_t i = 0; i < object.GetObjectSize(); ++i)
            {
                if (object.GetMemberName(i) == key)
                {
                    if (index != String::npos)
                    {
                        return "同じキーが複数あります。";
                    }
                    index = i;
                }
            }
            return nullptr;
        }

        const char* SelectElement(SourceField& field, const String& selector, size_t& index)
        {
            // 途中のキーがなくても、残りの添字と検索条件の書式は検査する。
            const auto array = field.Value;
            if (!field.bMissingKey && !array.IsArray())
            {
                return "配列ではありません。";
            }
            const size_t equal = selector.find('=');
            if (equal == String::npos)
            {
                if (selector.empty())
                {
                    return "配列の添字がありません。";
                }
                const char* end = selector.data() + selector.size();
                const auto result = std::from_chars(selector.data(), end, index);
                if (result.ec != std::errc{} || result.ptr != end ||
                    (!field.bMissingKey && index >= array.GetArraySize()))
                {
                    return "配列の添字が不正か、範囲外です。";
                }
                return nullptr;
            }

            if (equal == 0 || equal + 1 == selector.size())
            {
                return "配列の検索条件が不正です。";
            }
            if (field.bMissingKey)
            {
                return nullptr;
            }
            const String key = selector.substr(0, equal);
            const String expected = selector.substr(equal + 1);
            index = String::npos;
            for (size_t i = 0; i < array.GetArraySize(); ++i)
            {
                const auto element = array.GetArrayElement(i);
                size_t member;
                if (const char* error = FindUniqueMember(element, key, member))
                {
                    return error;
                }
                const auto value = element.GetMemberValue(member);
                if (value.IsString() && value.AsString() == expected)
                {
                    if (index != String::npos)
                    {
                        return "検索条件に一致する要素が複数あります。";
                    }
                    index = i;
                }
            }
            field.bMissingKey = index == String::npos;
            return nullptr;
        }

        const char* ResolveField(JsonValue root, const TuningItem& item, SourceField& field)
        {
            field.Value = root;
            const auto member = [&](const String& key) -> const char*
            {
                if (field.bMissingKey)
                {
                    return nullptr;
                }
                if (!field.Value.IsObject())
                {
                    return "オブジェクトではありません。";
                }
                size_t index;
                if (const char* error = FindUniqueMember(field.Value, key, index))
                {
                    return error;
                }
                if (index == String::npos)
                {
                    field.bMissingKey = true;
                    return nullptr;
                }
                field.Indices.push_back(index);
                field.Value = field.Value.GetMemberValue(index);
                return nullptr;
            };
            if (!item.bHasKey)
            {
                return member(item.Name);
            }

            const String& path = item.SourceKey;
            constexpr const char* InvalidPath = "JSON の場所の指定が不正です。";
            if (path.find('\0') != String::npos)
            {
                return InvalidPath;
            }
            size_t pos = 0;
            for (;;)
            {
                const size_t start = pos;
                while (pos < path.size() && path[pos] != '.' && path[pos] != '[' && path[pos] != ']')
                {
                    ++pos;
                }
                if (pos == start)
                {
                    return InvalidPath;
                }
                if (const char* error = member(path.substr(start, pos - start)))
                {
                    return error;
                }
                while (pos < path.size() && path[pos] == '[')
                {
                    ++pos;
                    String selector;
                    bool bInValue = false;
                    while (pos < path.size() && path[pos] != ']')
                    {
                        char ch = path[pos++];
                        if (!bInValue)
                        {
                            if (ch == '[')
                            {
                                return InvalidPath;
                            }
                            bInValue = ch == '=';
                        }
                        else if (ch == '\\')
                        {
                            // 値の中では \\ と \] だけを認め、ほかの文字が続く場合や末尾の \ は不正とする。
                            if (pos == path.size() || (path[pos] != '\\' && path[pos] != ']'))
                            {
                                return InvalidPath;
                            }
                            ch = path[pos++];
                        }
                        selector.push_back(ch);
                    }
                    if (pos == path.size())
                    {
                        return InvalidPath;
                    }
                    ++pos;
                    size_t index;
                    if (const char* error = SelectElement(field, selector, index))
                    {
                        return error;
                    }
                    if (!field.bMissingKey)
                    {
                        field.Indices.push_back(index);
                        field.Value = field.Value.GetArrayElement(index);
                    }
                }
                if (pos == path.size())
                {
                    return nullptr;
                }
                if (path[pos++] != '.')
                {
                    return InvalidPath;
                }
            }
        }

        bool IsSpace(uint8_t ch)
        {
            return ch == ' ' || ch == '\r' || ch == '\n' || ch == '\t';
        }

        // 解析済みの原文で一つの値またはキーを飛ばす。文字列内の区切り記号は数えない。
        size_t SkipValue(Span<const uint8_t> bytes, size_t pos)
        {
            size_t depth = 0;
            while (pos < bytes.size())
            {
                const uint8_t ch = bytes[pos];
                if (depth == 0 && (ch == ',' || ch == ':' || ch == ']' || ch == '}' || IsSpace(ch)))
                {
                    break;
                }
                ++pos;
                if (ch == '"')
                {
                    while (pos < bytes.size())
                    {
                        const uint8_t unit = bytes[pos++];
                        if (unit == '"')
                        {
                            break;
                        }
                        if (unit == '\\' && pos < bytes.size())
                        {
                            ++pos;
                        }
                    }
                }
                else if (ch == '[' || ch == '{')
                {
                    ++depth;
                }
                else if (ch == ']' || ch == '}')
                {
                    --depth;
                }
            }
            return pos;
        }

        struct SourceEdit
        {
            size_t Begin;
            size_t End;
            String Text;
        };

        bool LocateValue(Span<const uint8_t> bytes, const VariableArray<size_t>& indices, SourceEdit& edit)
        {
            // オフセットは BOM を含む原文の先頭から数える。
            size_t pos = bytes.size() - WithoutBom(bytes).size();
            const auto skipSpace = [&]()
            {
                while (pos < bytes.size() && IsSpace(bytes[pos]))
                {
                    ++pos;
                }
            };
            skipSpace();
            for (const size_t index : indices)
            {
                if (pos >= bytes.size() || (bytes[pos] != '{' && bytes[pos] != '['))
                {
                    return false;
                }
                const bool bObject = bytes[pos++] == '{';
                for (size_t i = 0; i <= index; ++i)
                {
                    skipSpace();
                    if (bObject)
                    {
                        pos = SkipValue(bytes, pos);
                        skipSpace();
                        if (pos >= bytes.size() || bytes[pos++] != ':')
                        {
                            return false;
                        }
                        skipSpace();
                    }
                    if (i < index)
                    {
                        pos = SkipValue(bytes, pos);
                        skipSpace();
                        if (pos >= bytes.size() || bytes[pos++] != ',')
                        {
                            return false;
                        }
                    }
                }
            }
            edit.Begin = pos;
            edit.End = SkipValue(bytes, pos);
            return edit.End > edit.Begin;
        }

        using SourceValues = TuningItem::SourceValues;

        bool IsVector(const TuningItem& item)
        {
            return item.Type == TuningType::Vector3 || item.Type == TuningType::Color;
        }

        const char* ReadSourceFloat(JsonValue number, double& value)
        {
            if (!IsFiniteNumber(number) || !std::isfinite(static_cast<float>(number.AsNumber())))
            {
                return "float で読める数値ではありません。";
            }
            value = static_cast<float>(number.AsNumber());
            return nullptr;
        }

        const char* ReadSourceValues(JsonValue value, const TuningItem& item, SourceValues& values)
        {
            if (item.Type == TuningType::Bool)
            {
                if (!value.IsBoolean())
                {
                    return "真偽値ではありません。";
                }
                values.Components[0] = value.AsBool();
            }
            else if (item.Type == TuningType::Int)
            {
                if (!value.IsIntegerLiteral() || value.AsNumber() < INT32_MIN || value.AsNumber() > INT32_MAX)
                {
                    return "32 ビットの整数ではありません。";
                }
                values.Components[0] = static_cast<int32_t>(value.AsNumber());
            }
            else
            {
                const bool bVector = IsVector(item);
                if (bVector && value.GetArraySize() != 3)
                {
                    return "要素が 3 つの配列ではありません。";
                }
                for (size_t i = 0; i < (bVector ? 3 : 1); ++i)
                {
                    const auto number = bVector ? value.GetArrayElement(i) : value;
                    if (const char* error = ReadSourceFloat(number, values.Components[i]))
                    {
                        return error;
                    }
                }
            }
            return nullptr;
        }

        SourceValues CurrentValues(const TuningItem& item)
        {
            switch (item.Type)
            {
            case TuningType::Float:
                return {{*item.Float.Value}};
            case TuningType::Int:
                return {{static_cast<double>(*item.Int.Value)}};
            case TuningType::Bool:
                return {{*item.Bool.Value ? 1.0 : 0.0}};
            case TuningType::Vector3:
            case TuningType::Color:
            {
                const auto& v = *item.Vector.Value;
                return {{v.x, v.y, v.z}};
            }
            }
            return {};
        }

        bool FormatValue(TuningType type, double value, String& text)
        {
            if (type == TuningType::Bool)
            {
                text = value != 0 ? "true" : "false";
                return true;
            }
            char buffer[64];
            const auto result = type == TuningType::Int
                ? std::to_chars(buffer, buffer + sizeof(buffer), static_cast<int32_t>(value))
                : std::to_chars(buffer, buffer + sizeof(buffer), static_cast<float>(value));
            if (result.ec != std::errc{})
            {
                return false;
            }
            text.append(buffer, result.ptr - buffer);
            return true;
        }

        void RestoreDefault(const TuningItem& item)
        {
            switch (item.Type)
            {
            case TuningType::Float:
                *item.Float.Value = item.Float.DefaultValue;
                break;
            case TuningType::Int:
                *item.Int.Value = item.Int.DefaultValue;
                break;
            case TuningType::Bool:
                *item.Bool.Value = item.Bool.DefaultValue;
                break;
            case TuningType::Vector3:
            case TuningType::Color:
                *item.Vector.Value = item.Vector.DefaultValue;
                break;
            }
        }

        // 借用先は変更せず、保存時に一つでも値を丸めたら true を返す。
        bool WriteItem(JsonWriter& writer, const String& group, const TuningItem& item)
        {
            bool bClamped = false;
            const auto clamp = [&](double value)
            {
                const double result = Clamp(group, item, value);
                bClamped |= result != value;
                return result;
            };

            const char* key = item.Name.c_str();
            switch (item.Type)
            {
            case TuningType::Float:
                writer.WriteNumber(key, clamp(*item.Float.Value));
                break;
            case TuningType::Int:
                writer.WriteInt64(key, static_cast<int64_t>(clamp(*item.Int.Value)));
                break;
            case TuningType::Bool:
                writer.WriteBool(key, *item.Bool.Value);
                break;
            case TuningType::Vector3:
            case TuningType::Color:
            {
                const auto& v = *item.Vector.Value;
                writer.BeginArray(key);
                writer.WriteNumberElement(clamp(v.x));
                writer.WriteNumberElement(clamp(v.y));
                writer.WriteNumberElement(clamp(v.z));
                writer.EndArray();
                break;
            }
            }
            return bClamped;
        }
    } // 無名名前空間

    TuningGroup::TuningGroup(TuningRegistry* pRegistry, const String& name, const String& directory)
        : m_pRegistry(pRegistry), m_Name(name), m_Directory(directory), m_Path(directory + name + ".tuning.json")
    {
    }

    TuningGroup::~TuningGroup() = default;

    const TuningItem* TuningGroup::FindItem(const String& name) const
    {
        for (const auto& item : m_Items)
        {
            if (item.Name == name)
            {
                return &item;
            }
        }
        return nullptr;
    }

    TuningGroup& TuningGroup::Float(const String& name, float* value, float min, float max,
                                    const String& unit, const String& label)
    {
        return Add({.Name = name, .Label = label, .Type = TuningType::Float, .Min = min, .Max = max,
                    .Unit = unit, .Float = {value}});
    }

    TuningGroup& TuningGroup::Int(const String& name, int32_t* value, int32_t min, int32_t max,
                                  const String& unit, const String& label)
    {
        return Add({.Name = name, .Label = label, .Type = TuningType::Int, .Min = static_cast<double>(min),
                    .Max = static_cast<double>(max), .Unit = unit, .Int = {value}});
    }

    TuningGroup& TuningGroup::Bool(const String& name, bool* value, const String& label)
    {
        return Add({.Name = name, .Label = label, .Type = TuningType::Bool, .Min = 0, .Max = 1, .Bool = {value}});
    }

    TuningGroup& TuningGroup::Vector3(const String& name, Math::Vector3* value, float min, float max,
                                      const String& unit, const String& label)
    {
        return Add({.Name = name, .Label = label, .Type = TuningType::Vector3, .Min = min, .Max = max,
                    .Unit = unit, .Vector = {value}});
    }

    TuningGroup& TuningGroup::Color(const String& name, Math::Vector3* value, const String& label)
    {
        return Add({.Name = name, .Label = label, .Type = TuningType::Color, .Min = 0, .Max = 1, .Vector = {value}});
    }

    TuningGroup& TuningGroup::Add(TuningItem item)
    {
        m_bCanSetKey = false;
        if (FindItem(item.Name))
        {
            NORVES_LOG_WARNING("Tuning", "%s.%s は登録済みです。", m_Name.c_str(), item.Name.c_str());
            return *this;
        }
        if (item.Name.find('\0') != String::npos || !std::isfinite(item.Min) || !std::isfinite(item.Max) ||
            item.Min > item.Max || (!item.Float.Value && !item.Int.Value && !item.Bool.Value && !item.Vector.Value))
        {
            NORVES_LOG_WARNING("Tuning", "%s.%s のキー、借用先または範囲 [%.17g, %.17g] が不正です。",
                               m_Name.c_str(), item.Name.c_str(), item.Min, item.Max);
            return *this;
        }

        // 機能が読み込んだ値はそのまま既定値にし、必要なら入力範囲を広げる。
        const auto initial = [&](double value)
        {
            if (!HasSource())
            {
                return Clamp(m_Name, item, value);
            }
            if (std::isfinite(value))
            {
                item.Min = std::min(item.Min, value);
                item.Max = std::max(item.Max, value);
            }
            return value;
        };
        switch (item.Type)
        {
        case TuningType::Float:
            item.Float.DefaultValue = static_cast<float>(initial(*item.Float.Value));
            break;
        case TuningType::Int:
            item.Int.DefaultValue = static_cast<int32_t>(initial(*item.Int.Value));
            break;
        case TuningType::Bool:
            item.Bool.DefaultValue = *item.Bool.Value;
            break;
        case TuningType::Vector3:
        case TuningType::Color:
        {
            const auto& v = *item.Vector.Value;
            item.Vector.DefaultValue = {static_cast<float>(initial(v.x)), static_cast<float>(initial(v.y)),
                                        static_cast<float>(initial(v.z))};
            break;
        }
        }
        m_Items.push_back(std::move(item));
        m_bCanSetKey = true;
        if (HasSource())
        {
            m_Items.back().SourceBaseline = CurrentValues(m_Items.back());
        }
        else
        {
            RestoreDefault(m_Items.back());
            m_bPendingChange |= Apply(m_Items.back());
        }
        return *this;
    }

    String TuningGroup::MakeSelector(const String& key, const String& name)
    {
        String selector = "[" + key + "=";
        for (char ch : name)
        {
            if (ch == '\\' || ch == ']')
            {
                selector.push_back('\\');
            }
            selector.push_back(ch);
        }
        selector.push_back(']');
        return selector;
    }

    TuningGroup& TuningGroup::Key(const String& path)
    {
        // 直前の登録が失敗した場合は、その前の項目を変更しない。
        if (m_bCanSetKey && HasSource())
        {
            m_Items.back().SourceKey = path;
            m_Items.back().bHasKey = true;
        }
        return *this;
    }

    void TuningGroup::SetChangedHandler(Core::Delegate<bool> handler)
    {
        m_ChangedHandler = std::move(handler);
        if (m_bPendingChange && m_ChangedHandler.IsBound())
        {
            m_bPendingChange = false;
            NotifyChanged();
        }
    }

    void TuningGroup::NotifyChanged()
    {
        if (m_ChangedHandler.IsBound() && !m_ChangedHandler())
        {
            m_LastResult = "この組み合わせは反映できないため、直前の値に戻しました。";
        }
    }

    bool TuningGroup::Apply(const TuningItem& item)
    {
        if (Core::Container::IsNull(m_Document))
        {
            return false;
        }
        const auto value = m_Document->GetRoot().FindMember("values").FindMember(item.Name.c_str());
        if (!value.IsValid())
        {
            return false;
        }
        switch (item.Type)
        {
        case TuningType::Float:
            if (IsFiniteNumber(value))
            {
                *item.Float.Value = static_cast<float>(Clamp(m_Name, item, value.AsNumber()));
                return true;
            }
            break;
        case TuningType::Int:
            if (IsFiniteNumber(value) && std::trunc(value.AsNumber()) == value.AsNumber())
            {
                *item.Int.Value = static_cast<int32_t>(Clamp(m_Name, item, value.AsNumber()));
                return true;
            }
            break;
        case TuningType::Bool:
            if (value.IsBoolean())
            {
                *item.Bool.Value = value.AsBool();
                return true;
            }
            break;
        case TuningType::Vector3:
        case TuningType::Color:
            if (value.GetArraySize() == 3)
            {
                const auto x = value.GetArrayElement(0);
                const auto y = value.GetArrayElement(1);
                const auto z = value.GetArrayElement(2);
                if (IsFiniteNumber(x) && IsFiniteNumber(y) && IsFiniteNumber(z))
                {
                    *item.Vector.Value = ClampVector(m_Name, item, x.AsNumber(), y.AsNumber(), z.AsNumber());
                    return true;
                }
            }
            break;
        }
        NORVES_LOG_WARNING("Tuning", "%s.%s の値 %s を適用できません。現在の値を保ちます。",
                           m_Name.c_str(), item.Name.c_str(), Describe(value).c_str());
        m_LastResult = "一部の値を読み込めませんでした。";
        return false;
    }

    double TuningGroup::ClampInput(const TuningItem& item, double value) const
    {
        return Clamp(m_Name, item, value);
    }

    void TuningGroup::ResetToDefaults()
    {
        for (const auto& item : m_Items)
        {
            RestoreDefault(item);
        }
        m_LastResult = "既定値に戻しました。";
        NotifyChanged();
    }

    bool TuningGroup::Fail(const char* message)
    {
        m_LastResult = message;
        NORVES_LOG_WARNING("Tuning", "%s (%s) %s", m_Name.c_str(), GetPath().c_str(), message);
        return false;
    }

    void TuningGroup::MarkLoaded()
    {
        if (HasSource())
        {
            for (auto& item : m_Items)
            {
                item.SourceBaseline = CurrentValues(item);
            }
        }
    }

    bool TuningGroup::Reload()
    {
        if (HasSource())
        {
            if (!CanReload())
            {
                return Fail("このグループは再読込できません。");
            }
            const bool bLoaded = m_Source.Reload();
            if (bLoaded)
            {
                MarkLoaded();
            }
            m_LastResult = bLoaded ? "読み込みました。" : "再読込に失敗しました。";
            return bLoaded;
        }
        // Load の通知中にこのグループが解除されることがあるので、先に登録簿を控える。
        TuningRegistry* const pRegistry = m_pRegistry;
        const uint64_t previousHash = m_ContentHash;
        const bool bLoaded = Load(false, false);
        // values の形式が不正でも、文書とハッシュを更新したら監視の基準を合わせる。
        if (bLoaded || m_ContentHash != previousHash)
        {
            pRegistry->RefreshWatchBaseline();
        }
        return bLoaded;
    }

    bool TuningGroup::ParseDocument(Span<const uint8_t> text, JsonDocument& document)
    {
        text = WithoutBom(text);
        String error;
        if (!JsonDocument::TryParseUtf8(text, document, &error))
        {
            NORVES_LOG_WARNING("Tuning", "%s の JSON 解析エラー %s", m_Name.c_str(), error.c_str());
            return Fail("JSON を解析できませんでした。");
        }
        if (!document.GetRoot().IsObject())
        {
            return Fail("JSON のルートがオブジェクトではありません。");
        }
        return true;
    }

    bool TuningGroup::Load(bool bOnlyIfChanged, bool bAllowMissing)
    {
        VariableArray<uint8_t> bytes;
        const auto read = Platform::ReadFileBytes(m_Path, bytes);
        if (!read.bSuccess)
        {
            if (read.Kind == Platform::FileErrorKind::NotFound)
            {
                return bAllowMissing ? false : Fail("ファイルが見つかりません。");
            }
            return Fail("ファイルを読み込めませんでした。");
        }
        const auto hash = Asset::ComputeContentHash(bytes);
        if (bOnlyIfChanged && Core::Container::IsValid(m_Document) && hash == m_ContentHash)
        {
            return true;
        }

        auto document = MakeUnique<JsonDocument>();
        if (!ParseDocument(bytes, *document))
        {
            return false;
        }
        const auto root = document->GetRoot();
        const auto version = root.FindMember("version");
        if (!version.IsNumber() || version.AsNumber() != 1)
        {
            NORVES_LOG_WARNING("Tuning", "%s の version は %s です。読める項目だけを適用します。",
                               m_Name.c_str(), Describe(version).c_str());
        }

        m_Document = std::move(document);
        m_ContentHash = hash;
        if (!root.FindMember("values").IsObject())
        {
            return Fail("values にオブジェクトを指定してください。");
        }
        m_LastResult = "読み込みました。";
        bool bApplied = false;
        for (const auto& item : m_Items)
        {
            bApplied |= Apply(item);
        }
        if (bApplied)
        {
            NotifyChanged();
        }
        return true;
    }

    bool TuningGroup::SaveSource()
    {
        VariableArray<uint8_t> bytes;
        const auto read = Platform::ReadFileBytes(m_Source.Path, bytes);
        if (!read.bSuccess)
        {
            return Fail(read.Kind == Platform::FileErrorKind::NotFound
                ? "ファイルが見つかりません。" : "ファイルを読み込めませんでした。");
        }
        JsonDocument document;
        if (!ParseDocument(bytes, document))
        {
            return false;
        }

        const auto failItem = [&](const TuningItem& item, const char* reason)
        {
            const String& path = item.bHasKey ? item.SourceKey : item.Name;
            return Fail((item.Name + "（" + path + "）" + reason).c_str());
        };
        const auto validate = [&](Span<const uint8_t> candidate)
        {
            if (m_Source.Validate.IsBound() && !m_Source.Validate(WithoutBom(candidate)))
            {
                return Fail("機能側の検査で値を受け付けられなかったため、保存を中止しました。");
            }
            return true;
        };
        struct ExpectedField
        {
            const TuningItem* Item;
            SourceValues Values;
        };
        VariableArray<SourceEdit> edits;
        VariableArray<ExpectedField> expected;
        bool bExternalChanges = false;
        const auto finish = [&](const char* result)
        {
            MarkLoaded();
            m_LastResult = result;
            if (bExternalChanges)
            {
                m_LastResult += "未編集の項目に画面と異なる値があり、ファイルの値を残しました。画面に取り込むには「再読込」を押してください。";
            }
            return true;
        };
        for (const auto& item : m_Items)
        {
            SourceField field;
            if (const char* error = ResolveField(document.GetRoot(), item, field))
            {
                return failItem(item, error);
            }
            const auto current = CurrentValues(item);
            const bool bVector = IsVector(item);
            const size_t count = bVector ? 3 : 1;
            bool edited[3]{};
            bool bAnyEdited = false;
            for (size_t i = 0; i < count; ++i)
            {
                edited[i] = current.Components[i] != item.SourceBaseline.Components[i];
                bAnyEdited |= edited[i];
            }
            if (field.bMissingKey)
            {
                if (bAnyEdited)
                {
                    return failItem(item, "はファイルにキーがないため保存できません。先に JSON にキーを追加してください。");
                }
                continue;
            }
            for (size_t i = 0; i < count; ++i)
            {
                if (!std::isfinite(current.Components[i]))
                {
                    return failItem(item, "有限の数値ではないため保存できません。");
                }
            }

            auto values = current;
            if (!bAnyEdited)
            {
                if (const char* error = ReadSourceValues(field.Value, item, values))
                {
                    return failItem(item, error);
                }
                bExternalChanges |= values != current;
            }
            else if (bVector && field.Value.GetArraySize() != 3)
            {
                // 成分ごとに残せない値は、画面の 3 成分でまとめて置き換える。
                SourceEdit edit;
                if (!LocateValue(bytes, field.Indices, edit))
                {
                    return failItem(item, "JSON の値を置き換えられませんでした。");
                }
                edit.Text = "[";
                for (size_t i = 0; i < count; ++i)
                {
                    if (i != 0)
                    {
                        edit.Text += ", ";
                    }
                    if (!FormatValue(item.Type, current.Components[i], edit.Text))
                    {
                        return failItem(item, "JSON の値を置き換えられませんでした。");
                    }
                }
                edit.Text += "]";
                edits.push_back(std::move(edit));
            }
            else
            {
                for (size_t i = 0; i < count; ++i)
                {
                    if (!edited[i])
                    {
                        // 一部だけ編集した配列では、残す成分だけを元のファイルから読む。
                        if (const char* error = ReadSourceFloat(field.Value.GetArrayElement(i), values.Components[i]))
                        {
                            return failItem(item, error);
                        }
                        bExternalChanges |= values.Components[i] != current.Components[i];
                        continue;
                    }
                    if (bVector)
                    {
                        field.Indices.push_back(i);
                    }
                    SourceEdit edit;
                    if (!LocateValue(bytes, field.Indices, edit) ||
                        !FormatValue(item.Type, current.Components[i], edit.Text))
                    {
                        return failItem(item, "JSON の値を置き換えられませんでした。");
                    }
                    edits.push_back(std::move(edit));
                    if (bVector)
                    {
                        field.Indices.pop_back();
                    }
                }
            }
            expected.push_back({&item, values});
        }
        if (edits.empty())
        {
            return validate(bytes) && finish("書き込む変更はありません。");
        }

        // 元の位置がずれないように末尾から差し替える。
        std::sort(edits.begin(), edits.end(), [](const SourceEdit& a, const SourceEdit& b)
        {
            return a.Begin > b.Begin;
        });
        String text;
        text.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        size_t next = bytes.size();
        for (const auto& edit : edits)
        {
            if (edit.End > next)
            {
                return Fail("複数の項目が同じ場所を書き換えるため、保存を中止しました。");
            }
            text.replace(edit.Begin, edit.End - edit.Begin, edit.Text);
            next = edit.Begin;
        }

        const Span<const uint8_t> output{reinterpret_cast<const uint8_t*>(text.data()), text.size()};
        if (std::equal(output.begin(), output.end(), bytes.begin(), bytes.end()))
        {
            return validate(output) && finish("書き込む変更はありません。");
        }
        if (m_Source.MaximumBytes != 0 && output.size() > m_Source.MaximumBytes)
        {
            char message[256];
            std::snprintf(message, sizeof(message),
                "保存後のサイズが %zu バイトになり、読み込みの上限 %zu バイトを超えるため保存できません。",
                output.size(), m_Source.MaximumBytes);
            return Fail(message);
        }

        // 元のファイルにあった項目は、未編集でも保存候補から同じ型で読み直す。
        if (!ParseDocument(output, document))
        {
            return false;
        }
        for (const auto& entry : expected)
        {
            const auto& item = *entry.Item;
            SourceField field;
            SourceValues actual;
            if (ResolveField(document.GetRoot(), item, field) || field.bMissingKey ||
                ReadSourceValues(field.Value, item, actual) || actual != entry.Values)
            {
                return failItem(item, "保存する値を正しく読み直せませんでした。");
            }
        }
        if (!validate(output))
        {
            return false;
        }
        if (!Platform::WriteFileAtomic(m_Source.Path, output, false).bSuccess)
        {
            return Fail("ファイルを保存できませんでした。");
        }
        return finish("保存しました。");
    }

    bool TuningGroup::Save()
    {
        if (HasSource())
        {
            return SaveSource();
        }

        // 監視の通知前に編集されたキーも残す。登録値には反映せず、未登録の値だけを写す。
        JsonDocument current;
        VariableArray<uint8_t> currentBytes;
        const auto read = Platform::ReadFileBytes(m_Path, currentBytes);
        if (read.bSuccess)
        {
            if (!ParseDocument(currentBytes, current))
            {
                return false;
            }
        }
        else if (read.Kind != Platform::FileErrorKind::NotFound)
        {
            return Fail("既存のファイルを読み込めないため、保存を中止しました。");
        }

        const auto root = current.GetRoot();
        bool bClamped = false;
        JsonWriter writer(true);
        writer.BeginObject();
        writer.WriteInt64("version", 1);
        writer.BeginObject("values");
        for (const auto& item : m_Items)
        {
            bClamped |= WriteItem(writer, m_Name, item);
            if (writer.HasError())
            {
                return Fail("調整値を JSON に書き込めませんでした。");
            }
        }

        const auto copyUnknown = [&](const JsonValue& object, bool bRoot)
        {
            for (size_t i = 0; i < object.GetObjectSize(); ++i)
            {
                const String& key = object.GetMemberName(i);
                if (bRoot ? (key == "version" || key == "values") : FindItem(key) != nullptr)
                {
                    continue;
                }
                if (key.find('\0') != String::npos || !WriteValue(writer, key.c_str(), object.GetMemberValue(i)))
                {
                    NORVES_LOG_WARNING("Tuning", "%s のキー %s を元の値で保存できません。", m_Name.c_str(), key.c_str());
                    return Fail("未登録の値を保持できないため、保存を中止しました。");
                }
            }
            return true;
        };
        // values が複数あっても、後のオブジェクトにしかない未登録のキーを落とさない。
        for (size_t i = 0; i < root.GetObjectSize(); ++i)
        {
            if (root.GetMemberName(i) == "values" && !copyUnknown(root.GetMemberValue(i), false))
            {
                return false;
            }
        }
        writer.EndObject();
        if (!copyUnknown(root, true))
        {
            return false;
        }
        writer.EndObject();

        const String text = writer.ToString();
        const Span<const uint8_t> bytes{reinterpret_cast<const uint8_t*>(text.data()), text.size()};
        auto document = MakeUnique<JsonDocument>();
        if (!writer.IsComplete() || !JsonDocument::TryParseUtf8(bytes, *document))
        {
            return Fail("保存する JSON を解析できませんでした。");
        }
        if (!Platform::CreateDirectories(m_Directory).bSuccess)
        {
            return Fail("保存先のディレクトリを作成できませんでした。");
        }
        if (!Platform::WriteFileAtomic(m_Path, bytes, false).bSuccess)
        {
            return Fail("ファイルを保存できませんでした。");
        }
        m_Document = std::move(document);
        m_ContentHash = Asset::ComputeContentHash(bytes);
        m_LastResult = bClamped ? "範囲外の値を丸めて保存しました。現在の値は変わりません。" : "保存しました。";
        m_pRegistry->RefreshWatchBaseline();
        return true;
    }

    TuningRegistry::TuningRegistry()
        : m_Directory("Assets/Tuning/"), m_Watcher(MakeUnique<Asset::FileChangeWatcher>())
    {
        m_Watcher->SetPollInterval(PollInterval);
    }

    TuningRegistry::~TuningRegistry() = default;

    void TuningRegistry::SetDirectory(const String& directory)
    {
        m_Directory = directory.empty() ? String("Assets/Tuning") : directory;
        std::replace(m_Directory.begin(), m_Directory.end(), '\\', '/');
        if (m_Directory.back() != '/')
        {
            m_Directory.push_back('/');
        }
    }

    void TuningRegistry::Watch(const TuningGroup& group)
    {
        if (!group.HasSource() && m_Watcher->IsEnabled() && !m_Watcher->AddFile(group.m_Path))
        {
            NORVES_LOG_WARNING("Tuning", "%s のファイル %s を監視できません。", group.GetName().c_str(), group.m_Path.c_str());
        }
    }

    TuningGroup* TuningRegistry::RegisterGroup(const String& name)
    {
        return RegisterGroupImpl(name, {});
    }

    TuningGroup* TuningRegistry::RegisterGroup(const String& name, TuningSource source)
    {
        if (source.Path.empty() || source.Path.find('\0') != String::npos)
        {
            NORVES_LOG_WARNING("Tuning", "%s の保存先が不正です。", name.c_str());
            return nullptr;
        }
        return RegisterGroupImpl(name, std::move(source));
    }

    TuningGroup* TuningRegistry::FindGroup(const String& name)
    {
        for (const auto& group : m_Groups)
        {
            if (group->GetName().size() == name.size() && _stricmp(group->GetName().c_str(), name.c_str()) == 0)
            {
                return group.get();
            }
        }
        return nullptr;
    }

    TuningGroup* TuningRegistry::RegisterGroupImpl(const String& name, TuningSource source)
    {
        if (!ValidName(name))
        {
            NORVES_LOG_WARNING("Tuning", "グループ名「%s」は英数字と _、- の 1～64 文字で指定してください。", name.c_str());
            return nullptr;
        }
        if (FindGroup(name))
        {
            NORVES_LOG_WARNING("Tuning", "グループ %s は登録済みです。", name.c_str());
            return nullptr;
        }

        auto group = TUniquePtr<TuningGroup>(new TuningGroup(this, name, m_Directory));
        group->m_Source = std::move(source);
        if (!group->HasSource())
        {
            Watch(*group);
            // 初回の観測は通知されないので、読み込み後の編集が比較の基準にならないよう先に観測する。
            Poll(PollInterval);
            group->Load(false, true);
        }
        m_Groups.push_back(std::move(group));
        ++m_GroupListRevision;
        return m_Groups.back().get();
    }

    void TuningRegistry::UnregisterGroup(TuningGroup* group)
    {
        const auto it = std::find_if(m_Groups.begin(), m_Groups.end(),
            [group](const auto& entry) { return entry.get() == group; });
        if (it == m_Groups.end())
        {
            return;
        }
        const bool bWatched = !group->HasSource();
        m_Groups.erase(it);
        ++m_GroupListRevision;
        if (bWatched)
        {
            RefreshWatchBaseline();
        }
    }

    void TuningRegistry::RefreshWatchBaseline()
    {
        if (!m_Watcher->IsEnabled())
        {
            return;
        }
        m_Watcher->Clear();
        for (const auto& group : m_Groups)
        {
            Watch(*group);
        }
        Poll(0);
        // Clear で通知待ちの変更も消えるので、基準を作った直後に全ファイルを照合する。
        for (size_t i = 0; i < m_Groups.size();)
        {
            if (!m_Groups[i]->HasSource())
            {
                const uint64_t revision = m_GroupListRevision;
                m_Groups[i]->Load(true, true);
                if (m_GroupListRevision != revision)
                {
                    // 通知中に登録や解除があると添字がずれるため、先頭から照合し直す。
                    i = 0;
                    continue;
                }
            }
            ++i;
        }
    }

    void TuningRegistry::Poll(double elapsedSeconds)
    {
        VariableArray<Asset::FileChangeEvent> events;
        m_Watcher->Poll(elapsedSeconds, events);
        for (const auto& event : events)
        {
            if (event.Kind == Asset::FileChangeKind::Removed)
            {
                continue;
            }
            for (const auto& group : m_Groups)
            {
                if (!group->HasSource() && group->m_Path == event.Path)
                {
                    group->Load(true, true);
                    break;
                }
            }
        }
    }
} // 名前空間 NorvesLib::Debug
