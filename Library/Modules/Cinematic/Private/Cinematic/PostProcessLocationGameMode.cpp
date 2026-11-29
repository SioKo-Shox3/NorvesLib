// 場所の表を読み込み、登録されたゲームモードの入退場に合わせて基盤プロファイルを適用する。
#include "Cinematic/PostProcessLocationGameMode.h"

#include "Asset/TextAssetReloadTracker.h"
#include "Cinematic/ICinematicModule.h"
#include "Logging/LogMacros.h"
#include "Text/JsonDocument.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <utility>

namespace NorvesLib::Modules::Cinematic
{
    using Core::Container::AnsiString;
    using Core::Container::String;
    using namespace Core::GameMode;

    namespace
    {
        bool CheckFields(Core::JsonValue object, const String& path, std::initializer_list<const char*> allowed, String& error)
        {
            if (!object.IsObject())
            {
                error = path + TEXT(": オブジェクトが必要です");
                return false;
            }
            for (size_t index = 0; index < object.GetObjectSize(); ++index)
            {
                const auto& key = object.GetMemberName(index);
                if (std::find(allowed.begin(), allowed.end(), key) == allowed.end())
                {
                    error = path + TEXT(".") + key + TEXT(": 未知の欄です");
                    return false;
                }
                for (size_t earlier = 0; earlier < index; ++earlier)
                {
                    if (key == object.GetMemberName(earlier))
                    {
                        error = path + TEXT(".") + key + TEXT(": 欄が重複しています");
                        return false;
                    }
                }
            }
            return true;
        }

        bool ReadLocation(Core::JsonValue row, const String& path, PostProcessLocationEntry& entry, String& error)
        {
            if (!CheckFields(row, path, {"mode", "profile", "blendSeconds"}, error))
            {
                return false;
            }
            const auto& mode = row.FindMember("mode").AsString();
            const auto& profile = row.FindMember("profile").AsString();
            if (mode.empty() || profile.empty())
            {
                error = path + (mode.empty() ? TEXT(".mode") : TEXT(".profile")) + TEXT(": 空でない文字列が必要です");
                return false;
            }
            entry.Mode = mode;
            entry.Profile = profile;
            const auto blend = row.FindMember("blendSeconds");
            if (blend.IsValid())
            {
                const double seconds = blend.AsNumber();
                if (!blend.IsNumber() || !std::isfinite(seconds) || seconds < 0.0 || seconds > std::numeric_limits<float>::max())
                {
                    error = path + TEXT(".blendSeconds: float で表せる有限の 0 以上の秒数が必要です");
                    return false;
                }
                entry.BlendSeconds = static_cast<float>(seconds);
            }
            return true;
        }
    }

    bool ParsePostProcessLocationTableJson(Core::Container::Span<const uint8_t> bytes,
        PostProcessLocationTable& outTable, String& outError)
    {
        outError.clear();
        if (bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf)
        {
            bytes = {bytes.data() + 3, bytes.size() - 3};
        }
        Core::JsonDocument document;
        String parseError;
        if (!Core::JsonDocument::TryParseUtf8(bytes, document, &parseError))
        {
            outError = String(TEXT("場所の表の JSON を解析できません: ")) + parseError;
            return false;
        }
        const auto root = document.GetRoot();
        if (!CheckFields(root, "$", {"schema", "locations"}, outError))
        {
            return false;
        }
        if (root.FindMember("schema").AsString() != "postprocess-locations.v1")
        {
            outError = TEXT("$.schema: 文字列 postprocess-locations.v1 が必要です");
            return false;
        }
        const auto locations = root.FindMember("locations");
        if (!locations.IsArray())
        {
            outError = TEXT("$.locations: 配列が必要です");
            return false;
        }
        PostProcessLocationTable table;
        table.Entries.reserve(locations.GetArraySize());
        for (size_t index = 0; index < locations.GetArraySize(); ++index)
        {
            char path[40];
            std::snprintf(path, sizeof(path), "$.locations[%zu]", index);
            PostProcessLocationEntry entry;
            if (!ReadLocation(locations.GetArrayElement(index), path, entry, outError))
            {
                return false;
            }
            for (const auto& previous : table.Entries)
            {
                if (previous.Mode == entry.Mode)
                {
                    outError = String(path) + TEXT(".mode: モード名が重複しています");
                    return false;
                }
            }
            table.Entries.push_back(std::move(entry));
        }
        outTable = std::move(table);
        return true;
    }

    const PostProcessLocationEntry* FindPostProcessLocation(const PostProcessLocationTable& table, GameModeId id)
    {
        for (const auto& entry : table.Entries)
        {
            if (Core::IdentityHash(entry.Mode.data(), entry.Mode.size()) == id.GetHash())
            {
                return &entry;
            }
        }
        return nullptr;
    }

    bool LoadPostProcessLocationTable(const AnsiString& assetRoot, PostProcessLocationTable& outTable)
    {
        constexpr char path[] = "PostProcess/locations.pplocations.json";
        Core::Asset::TextAssetReloadTracker tracker(assetRoot);
        Core::Asset::AssetBlob blob;
        String error;
        if (!tracker.SetPath(path) || tracker.Poll(0.0, blob) != Core::Asset::TextAssetPollResult::Changed)
        {
            error = TEXT("場所の表を読み込めません");
        }
        else if (ParsePostProcessLocationTableJson(blob.GetSpan(), outTable, error))
        {
            return true;
        }
        outTable = {};
        NORVES_LOG_WARNING_F("PostProcess", "POSTPROCESS_LOCATION load_failed=1 path=%s %s", path, error.c_str());
        return false;
    }

    PostProcessLocationGameMode::PostProcessLocationGameMode(Core::Container::TUniquePtr<IGameMode> mode,
        const PostProcessLocationEntry& location)
        : m_Mode(std::move(mode)), m_Location(location)
    {
    }

    void PostProcessLocationGameMode::ApplyBaseProfile()
    {
        auto* cinematic = FindCinematicModule(Core::Module::GetModuleRegistry());
        m_bApplied = cinematic && cinematic->GetPostProcessLayers().SetBaseProfile(m_Location.Profile, m_Location.BlendSeconds);
        if (!m_bApplied)
        {
            NORVES_LOG_WARNING_F("PostProcess", "POSTPROCESS_LOCATION apply_failed=1 mode=%s profile=%s 場所の基盤を適用できません",
                m_Location.Mode.c_str(), m_Location.Profile.c_str());
        }
    }

    GameModeEnterResult PostProcessLocationGameMode::Enter(GameModeContext& ctx)
    {
        const auto result = m_Mode->Enter(ctx);
        if (result == GameModeEnterResult::Succeeded)
        {
            ApplyBaseProfile();
        }
        return result;
    }

    void PostProcessLocationGameMode::Tick(GameModeContext& ctx, float deltaTime)
    {
        m_Mode->Tick(ctx, deltaTime);
    }

    void PostProcessLocationGameMode::Leave(GameModeContext& ctx, GameModeExitReason reason)
    {
        m_Mode->Leave(ctx, reason);
        if (m_bApplied)
        {
            if (auto* cinematic = FindCinematicModule(Core::Module::GetModuleRegistry()))
            {
                cinematic->GetPostProcessLayers().ClearBaseProfile(m_Location.BlendSeconds);
            }
            m_bApplied = false;
        }
    }

    void PostProcessLocationGameMode::Suspend(GameModeContext& ctx)
    {
        m_Mode->Suspend(ctx);
    }

    void PostProcessLocationGameMode::Resume(GameModeContext& ctx)
    {
        m_Mode->Resume(ctx);
        ApplyBaseProfile();
    }

    const char* PostProcessLocationGameMode::GetDebugName() const
    {
        return m_Mode->GetDebugName();
    }

    GameModeRegistry::Creator WrapGameModeCreatorWithPostProcessLocation(GameModeId id,
        GameModeRegistry::Creator creator, const PostProcessLocationTable& table)
    {
        const auto* entry = FindPostProcessLocation(table, id);
        if (!entry)
        {
            return creator;
        }
        return [location = *entry, creator = std::move(creator)](const GameModeParams& params)
            -> Core::Container::TUniquePtr<IGameMode>
        {
            auto mode = creator(params);
            if (!mode)
            {
                return {};
            }
            return Core::Container::MakeUnique<PostProcessLocationGameMode>(std::move(mode), location);
        };
    }
}
