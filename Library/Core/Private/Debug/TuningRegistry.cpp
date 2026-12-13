// 調整値の登録、グループ単位の JSON 保存と変更の反映。
#include "Debug/TuningRegistry.h"

#include "Asset/FileChangeWatcher.h"
#include "Logging/LogMacros.h"
#include "Platform/PlatformFile.h"
#include "Text/JsonDocument.h"
#include "Text/JsonWriter.h"
#include <algorithm>
#include <cmath>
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

        void WriteItem(JsonWriter& writer, const String& group, const TuningItem& item)
        {
            const char* key = item.Name.c_str();
            switch (item.Type)
            {
            case TuningType::Float:
                writer.WriteNumber(key, *item.Float.Value);
                if (writer.HasError())
                {
                    NORVES_LOG_WARNING("Tuning", "%s.%s の値 %g が有限ではありません。", group.c_str(), key, *item.Float.Value);
                }
                break;
            case TuningType::Int:
                writer.WriteInt64(key, *item.Int.Value);
                break;
            case TuningType::Bool:
                writer.WriteBool(key, *item.Bool.Value);
                break;
            case TuningType::Vector3:
            case TuningType::Color:
            {
                const auto& v = *item.Vector.Value;
                writer.BeginArray(key);
                writer.WriteNumberElement(v.x);
                writer.WriteNumberElement(v.y);
                writer.WriteNumberElement(v.z);
                writer.EndArray();
                if (writer.HasError())
                {
                    NORVES_LOG_WARNING("Tuning", "%s.%s の値 [%g, %g, %g] に有限でない成分があります。",
                                       group.c_str(), key, v.x, v.y, v.z);
                }
                break;
            }
            }
        }
    } // 無名名前空間

    TuningGroup::TuningGroup(const String& name, const String& directory)
        : m_Name(name), m_Directory(directory), m_Path(directory + name + ".tuning.json")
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

    TuningGroup& TuningGroup::Float(const String& name, float* value, float min, float max, const String& unit)
    {
        return Add({.Name = name, .Type = TuningType::Float, .Min = min, .Max = max, .Unit = unit, .Float = {value}});
    }

    TuningGroup& TuningGroup::Int(const String& name, int32_t* value, int32_t min, int32_t max, const String& unit)
    {
        return Add({.Name = name, .Type = TuningType::Int, .Min = static_cast<double>(min),
                    .Max = static_cast<double>(max), .Unit = unit, .Int = {value}});
    }

    TuningGroup& TuningGroup::Bool(const String& name, bool* value)
    {
        return Add({.Name = name, .Type = TuningType::Bool, .Min = 0, .Max = 1, .Bool = {value}});
    }

    TuningGroup& TuningGroup::Vector3(const String& name, Math::Vector3* value, float min, float max, const String& unit)
    {
        return Add({.Name = name, .Type = TuningType::Vector3, .Min = min, .Max = max, .Unit = unit, .Vector = {value}});
    }

    TuningGroup& TuningGroup::Color(const String& name, Math::Vector3* value)
    {
        return Add({.Name = name, .Type = TuningType::Color, .Min = 0, .Max = 1, .Vector = {value}});
    }

    TuningGroup& TuningGroup::Add(TuningItem item)
    {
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

        // ファイルの値を適用する前に、範囲に収めた登録時の値を控える。
        switch (item.Type)
        {
        case TuningType::Float:
            item.Float.DefaultValue = static_cast<float>(Clamp(m_Name, item, *item.Float.Value));
            *item.Float.Value = item.Float.DefaultValue;
            break;
        case TuningType::Int:
            item.Int.DefaultValue = static_cast<int32_t>(Clamp(m_Name, item, *item.Int.Value));
            *item.Int.Value = item.Int.DefaultValue;
            break;
        case TuningType::Bool:
            item.Bool.DefaultValue = *item.Bool.Value;
            break;
        case TuningType::Vector3:
        case TuningType::Color:
        {
            const auto& v = *item.Vector.Value;
            item.Vector.DefaultValue = ClampVector(m_Name, item, v.x, v.y, v.z);
            *item.Vector.Value = item.Vector.DefaultValue;
            break;
        }
        }
        m_Items.push_back(std::move(item));
        Apply(m_Items.back());
        return *this;
    }

    void TuningGroup::Apply(const TuningItem& item)
    {
        if (Core::Container::IsNull(m_Document))
        {
            return;
        }
        const auto value = m_Document->GetRoot().FindMember("values").FindMember(item.Name.c_str());
        if (!value.IsValid())
        {
            return;
        }
        switch (item.Type)
        {
        case TuningType::Float:
            if (IsFiniteNumber(value))
            {
                *item.Float.Value = static_cast<float>(Clamp(m_Name, item, value.AsNumber()));
                return;
            }
            break;
        case TuningType::Int:
            if (IsFiniteNumber(value) && std::trunc(value.AsNumber()) == value.AsNumber())
            {
                *item.Int.Value = static_cast<int32_t>(Clamp(m_Name, item, value.AsNumber()));
                return;
            }
            break;
        case TuningType::Bool:
            if (value.IsBoolean())
            {
                *item.Bool.Value = value.AsBool();
                return;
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
                    return;
                }
            }
            break;
        }
        NORVES_LOG_WARNING("Tuning", "%s.%s の値 %s を適用できません。現在の値を保ちます。",
                           m_Name.c_str(), item.Name.c_str(), Describe(value).c_str());
        m_LastResult = "一部の値を読み込めませんでした。";
    }

    void TuningGroup::ResetToDefaults()
    {
        for (const auto& item : m_Items)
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
        m_LastResult = "既定値に戻しました。";
    }

    bool TuningGroup::Fail(const char* message)
    {
        m_LastResult = message;
        NORVES_LOG_WARNING("Tuning", "%s (%s) %s", m_Name.c_str(), m_Path.c_str(), message);
        return false;
    }

    bool TuningGroup::Reload()
    {
        return Load(false, false);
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

        Span<const uint8_t> text(bytes);
        if (text.size() >= 3 && text[0] == 0xef && text[1] == 0xbb && text[2] == 0xbf)
        {
            text = text.subspan(3);
        }
        auto document = MakeUnique<JsonDocument>();
        String error;
        if (!JsonDocument::TryParseUtf8(text, *document, &error))
        {
            NORVES_LOG_WARNING("Tuning", "%s の JSON 解析エラー %s", m_Name.c_str(), error.c_str());
            return Fail("JSON を解析できませんでした。");
        }
        const auto root = document->GetRoot();
        if (!root.IsObject())
        {
            return Fail("JSON のルートがオブジェクトではありません。");
        }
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
        for (const auto& item : m_Items)
        {
            Apply(item);
        }
        return true;
    }

    bool TuningGroup::Save()
    {
        JsonWriter writer(true);
        const auto root = Core::Container::IsValid(m_Document) ? m_Document->GetRoot() : JsonValue{};
        writer.BeginObject();
        writer.WriteInt64("version", 1);
        writer.BeginObject("values");
        for (const auto& item : m_Items)
        {
            WriteItem(writer, m_Name, item);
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
        m_LastResult = "保存しました。";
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
        if (m_Watcher->IsEnabled() && !m_Watcher->AddFile(group.m_Path))
        {
            NORVES_LOG_WARNING("Tuning", "%s のファイル %s を監視できません。", group.GetName().c_str(), group.m_Path.c_str());
        }
    }

    TuningGroup* TuningRegistry::RegisterGroup(const String& name)
    {
        if (!ValidName(name))
        {
            NORVES_LOG_WARNING("Tuning", "グループ名「%s」は英数字と _、- の 1～64 文字で指定してください。", name.c_str());
            return nullptr;
        }
        for (const auto& group : m_Groups)
        {
            // Windows で同じファイルを指す名前は重ねて登録しない。
            if (_stricmp(group->GetName().c_str(), name.c_str()) == 0)
            {
                NORVES_LOG_WARNING("Tuning", "グループ %s は登録済みです。", name.c_str());
                return nullptr;
            }
        }

        auto group = TUniquePtr<TuningGroup>(new TuningGroup(name, m_Directory));
        Watch(*group);
        // 初回の観測は通知されないので、読み込み後の編集が比較の基準にならないよう先に観測する。
        Poll(PollInterval);
        group->Load(false, true);
        m_Groups.push_back(std::move(group));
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
        m_Groups.erase(it);
        m_Watcher->Clear();
        for (const auto& remaining : m_Groups)
        {
            Watch(*remaining);
        }
        if (m_Watcher->IsEnabled())
        {
            Poll(0);
            // Clear で通知待ちだった変更も消えるので、残ったファイルは比較の基準を作った直後に照合する。
            for (const auto& remaining : m_Groups)
            {
                remaining->Load(true, true);
            }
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
                if (group->m_Path == event.Path)
                {
                    group->Load(true, true);
                    break;
                }
            }
        }
    }
} // 名前空間 NorvesLib::Debug
