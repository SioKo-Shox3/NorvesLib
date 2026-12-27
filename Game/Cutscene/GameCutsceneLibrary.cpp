// カットシーンの JSON をアセットとして読み、診断をログに出してから検査済みのタイムラインを渡す。
#include "GameCutsceneLibrary.h"

#include "Cinematic/TimelineJson.h"
#include "Core/Public/Asset/AssetFileReader.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Platform/PlatformFile.h"
#include "Core/Public/Platform/PlatformString.h"
#include <algorithm>
#include <filesystem>
#include <utility>

namespace Game::Cutscene
{
    namespace Asset = NorvesLib::Core::Asset;
    namespace Cinematic = NorvesLib::Modules::Cinematic;
    using NorvesLib::Core::Container::String;
    using NorvesLib::Core::Identity;

    namespace
    {
        enum class NameStatus
        {
            Valid,
            Invalid,
            HasControlCharacter
        };

        NameStatus ValidateCutsceneName(const String& name)
        {
            if (std::ranges::any_of(name, [](char character) {
                    return static_cast<unsigned char>(character) < ' ';
                }))
            {
                return NameStatus::HasControlCharacter;
            }
            if (name.empty() || name.find('/') != String::npos || name.find('\\') != String::npos ||
                name.find("..") != String::npos || name.find(':') != String::npos)
            {
                return NameStatus::Invalid;
            }
            return NameStatus::Valid;
        }
    } // 無名の名前空間

    void RegisterGameCutsceneNames()
    {
        namespace fs = std::filesystem;
        namespace Platform = NorvesLib::Core::Platform;
        const String& assetRoot = NorvesLib::Core::GEngine.GetRuntimePaths().GetAssetRoot();
        NorvesLib::Core::Container::WideString directory;
        if (assetRoot.empty() || Platform::ToNativePath(Platform::JoinPath(assetRoot, "Cutscenes"), directory) != 0)
        {
            NORVES_LOG_WARNING("Cutscene", "台本フォルダのパスを取得できませんでした");
            return;
        }

        constexpr char suffix[] = ".cutscene.json";
        size_t count = 0;
        std::error_code error;
        fs::directory_iterator it(directory.c_str(), error);
        const fs::directory_iterator end;
        for (; !error && it != end; it.increment(error))
        {
            std::error_code statusError;
            if (!fs::is_regular_file(it->symlink_status(statusError)))
            {
                continue;
            }

            const auto fileName = it->path().filename();
            String name;
            if (!Platform::WideToUtf8(fileName.c_str(), fileName.native().size(), name))
            {
                continue;
            }
            const size_t suffixStart = name.FindLast(suffix);
            if (suffixStart == String::npos || suffixStart + sizeof(suffix) - 1 != name.size())
            {
                continue;
            }
            name = name.substr(0, suffixStart);
            if (ValidateCutsceneName(name) == NameStatus::Valid)
            {
                const Identity id(name);
                if (id.GetView() == NorvesLib::Core::Container::StringView(name))
                {
                    ++count;
                }
            }
        }
        if (error)
        {
            NORVES_LOG_WARNING("Cutscene", "台本フォルダを読み取れませんでした");
            return;
        }
        NORVES_LOG_INFO("Cutscene", "CUTSCENE_NAMES count=%zu", count);
    }

    bool LoadGameCutsceneTimeline(const Identity& cutsceneId, Cinematic::Timeline& outTimeline)
    {
        const String name = cutsceneId.ToString();
        const NameStatus status = ValidateCutsceneName(name);
        if (status != NameStatus::Valid)
        {
            NORVES_LOG_ERROR("Cutscene", "カットシーンの名前が無効です");
            NORVES_LOG_ERROR("Cutscene", "CUTSCENE_LOAD id=%s result=invalid errors=1 warnings=0",
                             status == NameStatus::HasControlCharacter ? "<invalid>" : name.c_str());
            return false;
        }

        Asset::AssetFileReader reader;
        const auto asset = reader.Read("Cutscenes/" + name + ".cutscene.json");
        if (!asset.Succeeded())
        {
            NORVES_LOG_ERROR("Cutscene", "カットシーンのファイルを読み込めませんでした");
            NORVES_LOG_ERROR("Cutscene", "CUTSCENE_LOAD id=%s result=%s errors=1 warnings=0", name.c_str(),
                             asset.Status == Asset::AssetReadStatus::FileNotFound ? "missing" : "invalid");
            return false;
        }

        Cinematic::Timeline timeline;
        Cinematic::TimelineDiagnostics diagnostics;
        bool bValid = Cinematic::ReadTimelineJsonUtf8(asset.Blob.GetSpan(), timeline, diagnostics);
        if (bValid)
        {
            const size_t readDiagnosticCount = diagnostics.Entries.size();
            bValid = Cinematic::LintTimeline(timeline, diagnostics);
            if (bValid)
            {
                // 読み込み時の lint には入力の行番号があるので、再検査で重複した警告を取り除く。
                diagnostics.Entries.resize(readDiagnosticCount);
            }
        }

#if NORVES_ENABLE_LOGGING
        for (size_t index = 0; index < diagnostics.Entries.size(); ++index)
        {
            const String line = diagnostics.FormatLine(index);
            if (diagnostics.Entries[index].Severity == Cinematic::TimelineDiagnosticSeverity::Error)
            {
                NORVES_LOG_ERROR("Cutscene", "%s", line.c_str());
            }
            else
            {
                NORVES_LOG_WARNING("Cutscene", "%s", line.c_str());
            }
        }
#endif

        if (!bValid)
        {
            NORVES_LOG_ERROR("Cutscene", "CUTSCENE_LOAD id=%s result=invalid errors=%zu warnings=%zu",
                             name.c_str(), diagnostics.CountErrors(), diagnostics.CountWarnings());
            return false;
        }

        outTimeline = std::move(timeline);
        NORVES_LOG_INFO("Cutscene", "CUTSCENE_LOAD id=%s result=ok errors=0 warnings=%zu",
                        name.c_str(), diagnostics.CountWarnings());
        return true;
    }
} // namespace Game::Cutscene
