#pragma once

#include "AudioImporter.h"

namespace NorvesLib::Core::AssetImport
{
    struct AudioImportSettings;
}

namespace NorvesLib::Tools::AssetCook
{
    struct AudioProcessingReport
    {
        uint64_t TrimmedFrames = 0;
        // ラウドネスに基づく正規化（ゲイン 0 dB を含む）か、トゥルーピークの上限に合わせた減衰を行った。
        bool bNormalized = false;
        double NormalizeGainDb = 0;
    };

    /// レート変換後の波形に、指定されたモノラル化、無音のトリム、正規化を順に掛ける。
    [[nodiscard]] bool ProcessImportedAudio(ImportedAudio& audio, const Core::AssetImport::AudioImportSettings& settings,
                                            AudioProcessingReport& outReport, Core::Container::AnsiString& outError);
} // namespace NorvesLib::Tools::AssetCook
