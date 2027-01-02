#pragma once
// 移動した既存CLIの型を閉じ込める互換境界。新しい呼出元はSingleAssetCookRequestを使う。
#include "SingleAssetCook.h"
#include "Container/FixedArray.h"
#include "ImportCliOptions.h"
#include "SkeletalCliOptions.h"
#include <string>
#include <filesystem>

namespace NorvesLib::Tools::AssetCook::Detail
{
    struct CookOptions
    {
        Core::Container::AnsiString Usage, Quality, Generate;
        std::filesystem::path OrmAoPath, OrmRoughnessPath, OrmMetallicPath;
        // ORM の A に詰める遮蔽(省略可。無ければ A=255)。
        std::filesystem::path OrmOcclusionPath;
        bool bHasLuminanceScaleNits = false;
        float LuminanceScaleNits = 0.0f;
        bool bFlipNormalY = false;
        // Height16 の浮動小数の入力を 0..65535 へ正規化する範囲。
        bool bHasHeightRange = false;
        float HeightRangeMin = 0.0f;
        float HeightRangeMax = 0.0f;
        // Height16・Rg16 で 8bit の入力を拒む。
        bool bRequire16Bit = false;
        uint32_t FallbackMinTriangles = 0;
        uint32_t DagRootMaxClusters = 0;
        std::filesystem::path InputPath;
        std::filesystem::path PackagePath;
        std::filesystem::path ManifestPath;
        Core::Container::VariableArray<std::filesystem::path> ReferenceManifestPaths;
        Core::Container::VariableArray<MaterialTextureInput> MaterialTextures;
        NorvesLib::Core::AssetImport::ImportSettingsFileOptions ImportSettings;
        bool bSkipIfUnchanged = false;
        bool bStrictScatterEdits = false;
        NorvesLib::Tools::AssetCook::SkeletalCliOptions SkeletalImport;
        ClipOptimizeCookOptions ClipOptimize;
        VideoCookSettings Video;
        SkeletalRoleFileRequest RoleProfile;
        std::string LogicalPath;
        std::string Kind;
        std::string EntryName;
        std::string EntryTypeText;
        std::string Format;
        std::string Variant;
        CookProvenance Provenance;
        uint32_t FluidLiquidThreads = 0; // 省略時は機械の並列数を使う。

        // ORM の枠を読み込む順に並べる。同じ画像を複数の枠に指定しても、枠ごとに区別する。
        [[nodiscard]] Core::Container::FixedArray<const std::filesystem::path*, 4> OrmPaths() const
        {
            return {&OrmAoPath, &OrmRoughnessPath, &OrmMetallicPath, &OrmOcclusionPath};
        }

        [[nodiscard]] const std::filesystem::path* FirstOrmPath() const
        {
            for (const auto* path : OrmPaths())
            {
                if (!path->empty())
                {
                    return path;
                }
            }
            return nullptr;
        }

        [[nodiscard]] const std::filesystem::path& PrimaryInputPath() const
        {
            if (InputPath.empty())
            {
                if (const auto* path = FirstOrmPath())
                {
                    return *path;
                }
            }
            return InputPath;
        }
    };

    [[nodiscard]] bool MakeCachePackagePath(const std::filesystem::path& package,const std::filesystem::path& parent,
        Core::Container::AnsiString& relative,Core::Container::AnsiString& error);
    [[nodiscard]] CookOptions MakeLegacyCookOptions(const SingleAssetCookRequest& request);
    // 共有cache用に既存単体境界の検査・正規化を再利用する。旧CLIのskip制約は変更しない。
    [[nodiscard]] bool NormalizeCacheCookRequest(const SingleAssetCookRequest& request, SingleAssetCookRequest& out,
        Core::Container::AnsiString& error);

    [[nodiscard]] bool ValidateCookOptions(const CookOptions& options, std::string& error);
    [[nodiscard]] SingleAssetCookRequest MakeSingleCookRequest(const CookOptions& options);
}
