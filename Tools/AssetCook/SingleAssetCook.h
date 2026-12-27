#pragma once
#include "Container/String.h"
#include "VideoCooker.h"
#include "SkeletalRoleFileRequest.h"
#include "SkeletalImportReport.h"
#include "ClipOptimizeCliOptions.h"
#include "Resource/SkeletalImportOptions.h"
#include "Resource/MaterialImportPolicy.h"
#include "Container/VariableArray.h"
#include <filesystem>

namespace NorvesLib::Tools::AssetCook
{
    // 同じ asset-set と variant に属する、材質が参照するテクスチャの入力。
    struct MaterialTextureInput
    {
        Core::Container::AnsiString LogicalPath, Format;
        std::filesystem::path SourcePath;
    };

    // argvに依存しない単体cook要求。CLIの明示指定有無はCLI解析側で検査する。
    struct SingleAssetCookRequest
    {
        Core::Container::AnsiString Usage, Quality, Generate;
        std::filesystem::path OrmAoPath, OrmRoughnessPath, OrmMetallicPath;
        // ORM の A に詰める遮蔽(省略可。無ければ A=255)。
        std::filesystem::path OrmOcclusionPath;
        bool bFlipNormalY = false;
        // Height16 の浮動小数の入力を 0..65535 へ正規化する範囲。
        bool bHasHeightRange = false;
        float HeightRangeMin = 0.0f;
        float HeightRangeMax = 0.0f;
        // Height16・Rg16 で 8bit の入力を拒む。
        bool bRequire16Bit = false;
        uint32_t FallbackMinTriangles = 0;
        uint32_t DagRootMaxClusters = 0;
        std::filesystem::path InputPath, PackagePath, ManifestPath;
        Core::Container::VariableArray<std::filesystem::path> ReferenceManifestPaths;
        Core::Container::VariableArray<MaterialTextureInput> MaterialTextures;
        Core::Container::AnsiString LogicalPath, Kind, EntryName, EntryTypeText, Format, Variant;
        std::filesystem::path ImportSettingsOverridePath;
        bool bNoSidecar = false;
        bool bRequireSidecar = false;
        bool bSkipIfUnchanged = false;
        Core::Skeletal::SkeletalGltfDecodeOptions SkeletalDecode;
        ClipOptimizeCookOptions ClipOptimize;
        VideoCookSettings Video;
        SkeletalRoleFileRequest RoleProfile;
        Core::AssetImport::EmissiveScale AssetSetEmission;
        Core::Container::VariableArray<uint32_t> ClipJointNodes;
        std::filesystem::path RetargetSkeletonPath, RetargetProfilePath;
        // リターゲットの測定値と上限判定を保存する任意の JSON 出力先。
        std::filesystem::path RetargetReportPath;
        Core::Container::AnsiString RetargetSourceClip, RetargetClipName;
    };
    // 従来の単体cook・manifest・出力検証を再利用する。batch集約や新しい増分判定は追加しない。
    // errorは呼出結果で置換する。診断streamの出力規則は従来通り。
    // outSkeletal は骨格モデルをデコードして cook に成功したときだけ診断を返す。
    [[nodiscard]] bool CookSingleAsset(const SingleAssetCookRequest& request, Core::Container::AnsiString& error,
                                       SkeletalCookDiagnostics* outSkeletal = nullptr);
}
