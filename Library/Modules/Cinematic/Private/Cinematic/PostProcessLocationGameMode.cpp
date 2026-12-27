// 場所の表を解析し、ゲームモードの入退場と再開を PostProcessLayers に伝える。
#include "Cinematic/PostProcessLocationGameMode.h"

#include "Cinematic/ICinematicModule.h"
#include "Text/JsonDocument.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <utility>

namespace NorvesLib::Modules::Cinematic
{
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

    PostProcessLocationGameMode::PostProcessLocationGameMode(Core::Container::TUniquePtr<IGameMode> mode, GameModeId id)
        : m_Mode(std::move(mode)), m_Id(id)
    {
    }

    GameModeEnterResult PostProcessLocationGameMode::Enter(GameModeContext& ctx)
    {
        const auto result = m_Mode->Enter(ctx);
        if (result == GameModeEnterResult::Succeeded)
        {
            if (auto* cinematic = FindCinematicModule(Core::Module::GetModuleRegistry()))
            {
                cinematic->GetPostProcessLayers().EnterLocation(m_Id);
                m_bEnteredLocation = true;
            }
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
        if (m_bEnteredLocation)
        {
            if (auto* cinematic = FindCinematicModule(Core::Module::GetModuleRegistry()))
            {
                cinematic->GetPostProcessLayers().LeaveLocation(m_Id);
            }
            m_bEnteredLocation = false;
        }
    }

    void PostProcessLocationGameMode::Suspend(GameModeContext& ctx)
    {
        m_Mode->Suspend(ctx);
    }

    void PostProcessLocationGameMode::Resume(GameModeContext& ctx)
    {
        m_Mode->Resume(ctx);
        if (m_bEnteredLocation)
        {
            if (auto* cinematic = FindCinematicModule(Core::Module::GetModuleRegistry()))
            {
                cinematic->GetPostProcessLayers().ResumeLocation(m_Id);
            }
        }
    }

    const char* PostProcessLocationGameMode::GetDebugName() const
    {
        return m_Mode->GetDebugName();
    }

    GameModeRegistry::Creator WrapGameModeCreatorWithPostProcessLocation(GameModeId id,
        GameModeRegistry::Creator creator)
    {
        if (!creator)
        {
            return {};
        }
        return [id, creator = std::move(creator)](const GameModeParams& params)
            -> Core::Container::TUniquePtr<IGameMode>
        {
            auto mode = creator(params);
            if (!mode)
            {
                return {};
            }
            return Core::Container::MakeUnique<PostProcessLocationGameMode>(std::move(mode), id);
        };
    }
}
