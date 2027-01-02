#pragma once
#include "Asset/AssetManifest.h"
#include "Container/String.h"
#include "VideoCooker.h"
#include "ProvenanceSidecar.h"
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
        std::filesystem::path InputPath, PackagePath, ManifestPath;
        Core::Container::VariableArray<std::filesystem::path> ReferenceManifestPaths;
        Core::Container::VariableArray<MaterialTextureInput> MaterialTextures;
        Core::Container::AnsiString LogicalPath, Kind, EntryName, EntryTypeText, Format, Variant;
        std::filesystem::path ImportSettingsOverridePath;
        bool bNoSidecar = false;
        bool bRequireSidecar = false;
        // モデルの材質画像を無圧縮の RGBA8 で焼く。
        bool bUncompressedModelTextures = false;
        // lodgraph で外部画像を別に焼く場合は、元の論理パスを材質に残す。
        bool bReferenceExternalModelImages = false;
        bool bSkipIfUnchanged = false;
        bool bStrictScatterEdits = false;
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
        CookProvenance Provenance;
        uint32_t FluidLiquidThreads = 0; // 省略時は機械の並列数を使う。
    };
    // 焼いた資産 1 件。Reference の CookedPackage・CookedHash・CookedHashHex はパッケージへ書くときに決まる。
    struct CookedAssetPayload
    {
        Core::Asset::AssetCookedReference Reference;
        Core::Container::VariableArray<uint8_t> Bytes;
    };

    struct AssetPayloadCookResult
    {
        // 先頭が要求した資産。静的モデルはその後に材質画像を並べ、指定があれば最後に衝突形状を入れる。
        Core::Container::VariableArray<CookedAssetPayload> Payloads;
        // 出力先との重複を確認できるよう、入力本体、glTF の外部ファイル、取り込み設定、地形の設定が指すファイルの絶対パスを返す。
        Core::Container::VariableArray<std::filesystem::path> InputFiles;
    };

    // raw・texture・audio・静的モデル・骨格モデル（nvskel.v0）をファイルに書かずに焼く。
    // PackagePath・ManifestPath は使わず、成功したときだけ out を置き換える。
    [[nodiscard]] bool CookAssetPayloads(const SingleAssetCookRequest& request, AssetPayloadCookResult& out,
                                         Core::Container::AnsiString& error);

    struct AudioCookDiagnostics
    {
        bool bAvailable = false;
        uint64_t ClippedSamples = 0, TrimmedFrames = 0;
    };
    struct SingleAssetCookDiagnostics
    {
        SkeletalCookDiagnostics Skeletal;
        AudioCookDiagnostics Audio;
    };
    // 単体の cook と出力の検証を行う。診断は呼び出しごとに初期化する。
    [[nodiscard]] bool CookSingleAsset(const SingleAssetCookRequest& request, Core::Container::AnsiString& error,
                                       SingleAssetCookDiagnostics* outDiagnostics = nullptr);
}
