#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"

#include <cstdint>
#include <filesystem>

namespace NorvesLib::Core::AssetImport
{
    struct ImportSettingsFileOptions;
}

namespace NorvesLib::Tools::AssetCook
{
    struct MeshSequenceCookResult
    {
        Core::Container::VariableArray<uint8_t> Bytes;
        uint64_t SourceHash = 0;
        uint32_t FrameCount = 0; // 空のフレームも含む。
        uint32_t EmptyFrameCount = 0;
        uint32_t MaxVertexCount = 0;
        uint32_t MaxTriangleCount = 0;
        bool bHasVelocity = false;
        double AppliedScale = 1.0;
        bool bHasImportSettings = false;
        std::filesystem::path ImportSettingsPath;
        // 出力先と照合する記述、各フレーム、外部ファイル、読み込んだ設定のパス。
        // 空と指定した番号のパスと、設定を自動で探したパスも含む。
        Core::Container::VariableArray<std::filesystem::path> InputFiles;
        Core::Container::VariableArray<Core::Container::AnsiString> Warnings;
    };

    /// 列全体に共通の変換を適用して nvvat.v0 を作る。成功したときだけ out を置き換える。
    [[nodiscard]] bool CookMeshSequenceSpecFile(const std::filesystem::path& specPath,
        const Core::AssetImport::ImportSettingsFileOptions& importOptions, MeshSequenceCookResult& out,
        Core::Container::AnsiString& error);
} // namespace NorvesLib::Tools::AssetCook
