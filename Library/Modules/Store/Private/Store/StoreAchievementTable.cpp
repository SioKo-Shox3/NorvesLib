// 実績の対応表を読み込み、内部 ID と API 名の重複を検出する。
#include "Store/StoreAchievementTable.h"
#include "Logging/LogMacros.h"
#include "Text/JsonDocument.h"

namespace NorvesLib::Modules::Store
{
    using Core::Container::String;
    using Core::Container::StringView;

    bool StoreAchievementTable::LoadFromJson(const String& text, String& outError)
    {
        const auto reject = [&](const char* reason, const char* detail, size_t index = String::npos, const char* id = "")
        {
            Clear();
            outError = detail;
            if (index == String::npos)
            {
                NORVES_LOG_ERROR("Store", "STORE_ACHIEVEMENTS rejected reason=%s detail=\"%s\"", reason, outError.c_str());
            }
            else
            {
                NORVES_LOG_ERROR("Store", "STORE_ACHIEVEMENTS rejected reason=%s index=%zu id=\"%s\" detail=\"%s\"",
                                 reason, index, id, outError.c_str());
            }
            return false;
        };

        Core::JsonDocument document;
        const bool hasBom = text.size() >= 3 && StringView(text.data(), 3) == StringView("\xEF\xBB\xBF");
        const bool parsed = hasBom ? Core::JsonDocument::TryParse(text.substr(3), document)
                                   : Core::JsonDocument::TryParse(text, document);
        if (!parsed)
        {
            return reject("invalid_json", "実績の対応表を JSON として読み取れません。");
        }
        const auto root = document.GetRoot();
        if (!root.IsObject())
        {
            return reject("invalid_root", "実績の対応表のルートはオブジェクトで指定してください。");
        }
        const auto achievements = root.FindMember("achievements");
        if (!achievements.IsArray())
        {
            return reject("invalid_achievements", "achievements を配列で指定してください。");
        }

        Clear();
        m_Entries.reserve(achievements.GetArraySize());
        for (size_t i = 0; i < achievements.GetArraySize(); ++i)
        {
            const auto item = achievements.GetArrayElement(i);
            if (!item.IsObject())
            {
                return reject("invalid_entry", "実績の各項目はオブジェクトで指定してください。", i);
            }
            const auto id = item.FindMember("id");
            if (!id.IsString() || id.AsString().empty())
            {
                return reject("invalid_id", "実績の id には空でない文字列を指定してください。", i);
            }
            const auto& internalId = id.AsString();
            const auto api = item.FindMember("api");
            if (!api.IsString() || api.AsString().empty())
            {
                return reject("invalid_api", "実績の api には空でない文字列を指定してください。", i, internalId.c_str());
            }
            const auto& apiName = api.AsString();
            for (const auto& entry : m_Entries)
            {
                if (entry.InternalId == internalId)
                {
                    return reject("duplicate_id", "実績の内部 ID が重複しています。", i, internalId.c_str());
                }
                if (entry.ApiName == apiName)
                {
                    return reject("duplicate_api", "実績の API 名が重複しています。", i, internalId.c_str());
                }
            }
            m_Entries.push_back({internalId, apiName});
        }
        outError.clear();
        return true;
    }

    const String* StoreAchievementTable::FindApiName(StringView internalId) const
    {
        if (internalId.empty())
        {
            return nullptr;
        }
        for (const auto& entry : m_Entries)
        {
            if (StringView(entry.InternalId) == internalId)
            {
                return &entry.ApiName;
            }
        }
        return nullptr;
    }

    size_t StoreAchievementTable::GetCount() const
    {
        return m_Entries.size();
    }

    const Core::Container::VariableArray<StoreAchievementEntry>& StoreAchievementTable::GetEntries() const
    {
        return m_Entries;
    }

    void StoreAchievementTable::Clear()
    {
        m_Entries.clear();
    }
}
