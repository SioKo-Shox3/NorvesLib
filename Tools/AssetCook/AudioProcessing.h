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
        bool bNormalized = false; // 測定できてゲインが 0 dB の場合も含む。
        double NormalizeGainDb = 0;
    };

    /// レート変換後の波形に、指定されたモノラル化、無音のトリム、正規化を順に掛ける。
    [[nodiscard]] bool ProcessImportedAudio(ImportedAudio& audio, const Core::AssetImport::AudioImportSettings& settings,
                                            AudioProcessingReport& outReport, Core::Container::AnsiString& outError);
} // namespace NorvesLib::Tools::AssetCook
