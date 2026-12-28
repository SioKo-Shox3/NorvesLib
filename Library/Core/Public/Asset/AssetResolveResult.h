#pragma once

#include "Asset/AssetBlob.h"
#include "Asset/AssetManifest.h"
#include "Asset/AssetPath.h"
#include "Asset/AssetReadRequest.h"
#include "Container/String.h"
#include "FileStream/Package.h"

#include <cstdint>

namespace NorvesLib::Core::Asset
{
    enum class AssetResolveStatus : uint8_t
    {
        SuccessCooked,
        SuccessLoose,
        InvalidRequest,
        InvalidManifest,
        LooseReadFailed,
        CookedPackageReadFailed,
        CookedPackageParseFailed,
        CookedEntryMissing,
        CookedEntryHashMismatch
    };

    enum class AssetResolveSource : uint8_t
    {
        None,
        Cooked,
        Loose,
        DebugLooseFallback
    };

    struct AssetResolveRequest
    {
        Container::AnsiString LogicalPath;
        AssetKind Kind = AssetKind::Unknown;
        Container::AnsiString Variant = AssetManifest::DefaultVariant;
        AssetFallbackMode FallbackMode = AssetFallbackMode::FailOnCookedFailure;
        uint64_t MaxCookedPackageBytes = UINT64_MAX;
    };

    struct AssetResolveResult
    {
        AssetResolveStatus Status = AssetResolveStatus::InvalidRequest;
        AssetResolveSource Source = AssetResolveSource::None;
        Container::AnsiString NormalizedLogicalPath;
        AssetBlob Blob;
        AssetPath LoosePath;
        AssetCookedReference CookedReference;
        AssetFallbackDecision FallbackDecision;
        AssetManifestResolveStatus ManifestStatus = AssetManifestResolveStatus::InvalidRequest;
        AssetReadStatus LooseReadStatus = AssetReadStatus::InvalidRequest;
        AssetReadStatus PackageReadStatus = AssetReadStatus::InvalidRequest;
        uint64_t PackageBytesRead = 0;
        ::NorvesLib::FileStream::PackageEntry Entry;
        Container::AnsiString Reason;

        [[nodiscard]] bool Succeeded() const noexcept
        {
            return (Status == AssetResolveStatus::SuccessCooked ||
                    Status == AssetResolveStatus::SuccessLoose) &&
                   Blob.IsValid();
        }

        [[nodiscard]] bool UsedCooked() const noexcept
        {
            return Succeeded() && Source == AssetResolveSource::Cooked;
        }

        [[nodiscard]] bool UsedLoose() const noexcept
        {
            return Succeeded() &&
                   (Source == AssetResolveSource::Loose ||
                    Source == AssetResolveSource::DebugLooseFallback);
        }

        [[nodiscard]] bool RequiresExplicitLog() const noexcept
        {
            return FallbackDecision.bRequiresExplicitLog;
        }
    };

    // クック済みの参照を一つ開いた結果。失敗時は Blob と Entry を持たない。
    struct AssetCookedOpenResult
    {
        AssetResolveStatus Status = AssetResolveStatus::InvalidRequest;
        AssetCookedFailureKind FailureKind = AssetCookedFailureKind::Unknown;
        AssetReadStatus PackageReadStatus = AssetReadStatus::InvalidRequest;
        uint64_t PackageBytesRead = 0;
        ::NorvesLib::FileStream::PackageEntry Entry;
        AssetBlob Blob;
        Container::AnsiString Reason;
        // パッケージの索引を作る時間（ミリ秒）。キャッシュの索引を使うときは 0。
        // 全体を読む場合は Package::LoadFromMemory でパッケージ全体を解析する時間を含む。
        double PackageParseMs = 0.0;

        [[nodiscard]] bool Succeeded() const noexcept
        {
            return Status == AssetResolveStatus::SuccessCooked && Blob.IsValid();
        }
    };

    /**
     * @brief クック済みのエントリを範囲読みするための情報。
     *
     * ReadRange に Request をそのまま渡し、BaseOffset にエントリ内の位置を加えて読む。
     */
    struct AssetCookedRange
    {
        /** @brief パッケージのファイルを指す読み込みの要求（アセット root からの相対パス） */
        AssetReadRequest Request;
        /** @brief 無圧縮ならパッケージ内の先頭位置、圧縮時は 0 */
        uint64_t BaseOffset = 0;
        /** @brief 展開後のエントリのバイト数 */
        uint64_t Size = 0;
        AssetCookedReference Reference;
    };
}
