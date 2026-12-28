#pragma once

#include "MeshCooker.h"
#include <filesystem>

namespace NorvesLib::Tools::AssetCook
{
    [[nodiscard]] std::filesystem::path MakeModelCollisionPackagePath(std::filesystem::path modelPackage);
    [[nodiscard]] Core::Asset::AssetCookedReference MakeModelCollisionReference(
        Core::Container::AnsiStringView logicalPath, Core::Container::AnsiStringView variant, uint64_t sourceHash);

    // 衝突が不要な場合は、同じキーの行が残っていなければ最新とする。
    // provenance が不正な場合だけ provenanceError に理由を入れ、それ以外は空にする。
    [[nodiscard]] bool IsModelCollisionCacheCurrent(const std::filesystem::path& manifestPath,
        const std::filesystem::path& modelPackage, const Core::Asset::AssetCookedReference& collision, bool bRequested,
        Core::Container::AnsiString& provenanceError);

    // 既存の出力を再利用できないときは false を返す。provenance が不正な場合だけ
    // provenanceError に理由を入れ、それ以外は空にする。書き込みや cook は行わない。
    [[nodiscard]] bool IsModelCookCacheCurrent(const std::filesystem::path& manifestPath,
        const std::filesystem::path& packagePath, Core::Container::AnsiStringView logicalPath,
        Core::Container::AnsiStringView variant, Core::Container::AnsiStringView format,
        Core::Container::AnsiStringView entryName, const ModelCookFingerprint& fingerprint,
        Core::Container::AnsiString& provenanceError);
} // namespace NorvesLib::Tools::AssetCook
