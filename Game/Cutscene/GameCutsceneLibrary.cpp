// カットシーンの JSON をアセットとして読み、診断をログに出してから検査済みのタイムラインを渡す。
#include "GameCutsceneLibrary.h"

#include "Cinematic/TimelineJson.h"
#include "Core/Public/Asset/AssetFileReader.h"
#include "Core/Public/Logging/LogMacros.h"
#include <algorithm>
#include <utility>

namespace Game::Cutscene
{
    namespace Asset = NorvesLib::Core::Asset;
    namespace Cinematic = NorvesLib::Modules::Cinematic;
    using NorvesLib::Core::Container::String;
    using NorvesLib::Core::Identity;

    bool LoadGameCutsceneTimeline(const Identity& cutsceneId, Cinematic::Timeline& outTimeline)
    {
        const String name = cutsceneId.ToString();
        const bool bHasControlCharacter = std::ranges::any_of(name, [](char character) {
            return static_cast<unsigned char>(character) < ' ';
        });
        if (name.empty() || name.find('/') != String::npos || name.find('\\') != String::npos ||
            name.find("..") != String::npos || name.find(':') != String::npos || bHasControlCharacter)
        {
            NORVES_LOG_ERROR("Cutscene", "カットシーンの名前が無効です");
            NORVES_LOG_ERROR("Cutscene", "CUTSCENE_LOAD id=%s result=invalid errors=1 warnings=0",
                             bHasControlCharacter ? "<invalid>" : name.c_str());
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
