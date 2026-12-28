#include "Asset/AssetSystem.h"

#include "AssetPackageStore.h"
#include "Asset/AssetPackageFormat.h"
#include "Asset/AssetPath.h"
#include "Engine/NorvesEngine.h"
#include "FileStream/Package.h"

#include <chrono>
#include <utility>

namespace NorvesLib::Core::Asset
{
    namespace
    {
        constexpr char CookedEntryUnavailableReason[] = "クック済みのエントリが使えない";

        using LoadProfileClock = std::chrono::steady_clock;

        LoadProfileClock::time_point LoadProfileNow()
        {
#if defined(NORVES_BUILD_DEVELOPMENT) && NORVES_BUILD_DEVELOPMENT
            return LoadProfileClock::now();
#else
            return {};
#endif
        }

        double LoadProfileElapsedMs(LoadProfileClock::time_point startTime)
        {
            return std::chrono::duration<double, std::milli>(LoadProfileNow() - startTime).count();
        }

        Container::AnsiString ToAnsiString(Container::AnsiStringView view)
        {
            return Container::AnsiString(view);
        }

        const char *GetReadStatusName(AssetReadStatus status)
        {
            switch (status)
            {
            case AssetReadStatus::Success:
                return "Success";
            case AssetReadStatus::InvalidRequest:
                return "InvalidRequest";
            case AssetReadStatus::InvalidAssetRoot:
                return "InvalidAssetRoot";
            case AssetReadStatus::InvalidPath:
                return "InvalidPath";
            case AssetReadStatus::FileNotFound:
                return "FileNotFound";
            case AssetReadStatus::OpenFailed:
                return "OpenFailed";
            case AssetReadStatus::SizeQueryFailed:
                return "SizeQueryFailed";
            case AssetReadStatus::SizeTooLarge:
                return "SizeTooLarge";
            case AssetReadStatus::ReadFailed:
                return "ReadFailed";
            default:
                return "Unknown";
            }
        }

        Container::AnsiString MakeReadFailureReason(const char *prefix,
                                                    Container::AnsiStringView path,
                                                    AssetReadStatus status)
        {
            Container::AnsiString reason(prefix);
            reason += " path=\"";
            reason += ToAnsiString(path);
            reason += "\" status=";
            reason += GetReadStatusName(status);
            return reason;
        }

        bool TryNormalizeRequest(const AssetResolveRequest &request, Container::AnsiString &outLogicalPath)
        {
            if (request.Kind == AssetKind::Unknown ||
                request.LogicalPath.empty() ||
                request.Variant.empty())
            {
                return false;
            }

            const AssetPath path = AssetPath::Normalize(request.LogicalPath);
            if (!path.IsValid() || path.IsAbsolute() || !path.HasLogicalPath())
            {
                return false;
            }

            outLogicalPath = path.GetLogicalPath();
            return !outLogicalPath.empty();
        }

        AssetManifestResolveResult MakeInvalidManifestResolveResult()
        {
            AssetManifestResolveResult result;
            result.Status = AssetManifestResolveStatus::InvalidRequest;
            return result;
        }

        AssetReadResult ReadLooseAsset(const AssetFileReader &reader, Container::AnsiStringView logicalPath)
        {
            AssetReadRequest readRequest;
            readRequest.InputPath = ToAnsiString(logicalPath);
            readRequest.AssetRoot = {};
            readRequest.bAllowAbsolutePath = false;
            return reader.Read(readRequest);
        }

        AssetResolveResult ResolveLooseInto(AssetResolveResult result,
                                            const AssetFileReader &reader,
                                            Container::AnsiStringView normalizedLogicalPath,
                                            AssetResolveSource source)
        {
            const AssetReadResult looseRead = ReadLooseAsset(reader, normalizedLogicalPath);
            result.Source = source;
            result.LoosePath = looseRead.Path;
            result.LooseReadStatus = looseRead.Status;

            if (looseRead.Succeeded())
            {
                result.Status = AssetResolveStatus::SuccessLoose;
                result.Blob = looseRead.Blob;
                result.Reason = {};
                return result;
            }

            result.Status = AssetResolveStatus::LooseReadFailed;
            result.Blob = AssetBlob::Invalid();
            result.Reason = MakeReadFailureReason("loose asset read failed", normalizedLogicalPath, looseRead.Status);
            return result;
        }

        AssetResolveResult ResolveCookedFailure(AssetResolveResult result,
                                                const AssetFileReader &reader,
                                                AssetFallbackMode fallbackMode,
                                                AssetCookedFailureKind failureKind,
                                                AssetResolveStatus failureStatus,
                                                Container::AnsiStringView failureReason)
        {
            result.Status = failureStatus;
            result.Source = AssetResolveSource::None;
            result.Blob = AssetBlob::Invalid();
            result.Reason = ToAnsiString(failureReason);
            result.FallbackDecision = AssetManifest::DecideCookedFailureFallback(
                result.CookedReference,
                failureKind,
                fallbackMode,
                failureReason);

            if (!result.FallbackDecision.ShouldUseLoose())
            {
                return result;
            }

            const Container::AnsiString normalizedLogicalPath = result.NormalizedLogicalPath;
            return ResolveLooseInto(std::move(result),
                                    reader,
                                    normalizedLogicalPath,
                                    AssetResolveSource::DebugLooseFallback);
        }

        AssetCookedRange MakeCookedRange(const AssetCookedReference& reference,
                                         const NorvesLib::FileStream::PackageEntry& entry)
        {
            AssetCookedRange range;
            range.Request.InputPath = reference.CookedPackage;
            range.Request.bAllowAbsolutePath = false;
            if (entry.Compression == AssetPackageCompression::None)
            {
                range.BaseOffset = entry.DataOffset;
            }
            else
            {
                range.Request.CompressedEntry = {entry.Compression, entry.DataOffset, entry.StoredSize, entry.UncompressedSize};
            }
            range.Size = entry.UncompressedSize;
            range.Reference = reference;
            return range;
        }

        AssetCookedFailureKind GetPackageReadFailureKind(AssetReadStatus status)
        {
            return status == AssetReadStatus::FileNotFound
                       ? AssetCookedFailureKind::PackageMissing
                       : AssetCookedFailureKind::PackageReadFailed;
        }
    }

    AssetSystem::AssetSystem()
        : m_PackageStore(Container::MakeShared<AssetPackageStore>())
        , m_FileReader()
        , m_LooseFileReader()
    {
    }

    AssetSystem::AssetSystem(const Container::AnsiString &assetRoot)
        : m_PackageStore(Container::MakeShared<AssetPackageStore>())
        , m_FileReader(assetRoot)
        , m_LooseFileReader(assetRoot)
        , m_AssetRoot(assetRoot)
    {
    }

    void AssetSystem::SetLooseAssetRoot(const Container::AnsiString &looseAssetRoot)
    {
        m_LooseAssetRoot = looseAssetRoot;
        const Container::AnsiString &readerRoot = looseAssetRoot.empty() ? m_AssetRoot : looseAssetRoot;
        m_LooseFileReader = readerRoot.empty() ? AssetFileReader() : AssetFileReader(readerRoot);
    }

    const Container::AnsiString &AssetSystem::GetLooseAssetRoot() const noexcept
    {
        return m_LooseAssetRoot.empty() ? m_AssetRoot : m_LooseAssetRoot;
    }

    void AssetSystem::ResetManifest()
    {
        m_PackageStore->Clear();
        m_Manifest.Reset();
    }

    void AssetSystem::SetManifest(const AssetManifest &manifest)
    {
        m_PackageStore->Clear();
        m_Manifest = manifest;
    }

    bool AssetSystem::LoadManifestFromJsonText(const Container::String &jsonText, Container::AnsiStringView sourceName)
    {
        m_PackageStore->Clear();
        return m_Manifest.LoadFromJsonText(jsonText, sourceName);
    }

    AssetManifestResolveResult AssetSystem::FindCookedVariant(Container::AnsiStringView logicalPath,
                                                              AssetKind kind,
                                                              Container::AnsiStringView variant) const
    {
        AssetResolveRequest request;
        request.LogicalPath = ToAnsiString(logicalPath);
        request.Kind = kind;
        request.Variant = ToAnsiString(variant);

        Container::AnsiString normalizedLogicalPath;
        if (!TryNormalizeRequest(request, normalizedLogicalPath))
        {
            return MakeInvalidManifestResolveResult();
        }

        return m_Manifest.Resolve(normalizedLogicalPath, kind, variant);
    }

    AssetResolveResult AssetSystem::ResolveAsset(const AssetResolveRequest &request) const
    {
        AssetResolveResult result;
        result.ManifestStatus = AssetManifestResolveStatus::InvalidRequest;
        result.LooseReadStatus = AssetReadStatus::InvalidRequest;
        result.PackageReadStatus = AssetReadStatus::InvalidRequest;

        Container::AnsiString normalizedLogicalPath;
        if (!TryNormalizeRequest(request, normalizedLogicalPath))
        {
            result.Status = AssetResolveStatus::InvalidRequest;
            result.Reason = "asset resolve request is invalid";
            return result;
        }

        result.NormalizedLogicalPath = normalizedLogicalPath;
        const AssetFallbackMode fallbackMode = SelectAssetFallbackMode(
            GEngine.GetAssetFallbackPolicy(), request.Kind, request.FallbackMode);

        const AssetManifestResolveResult manifestResult = m_Manifest.Resolve(normalizedLogicalPath,
                                                                             request.Kind,
                                                                             request.Variant);
        result.ManifestStatus = manifestResult.Status;
        if (manifestResult.Status == AssetManifestResolveStatus::InvalidRequest)
        {
            result.Status = AssetResolveStatus::InvalidRequest;
            result.Reason = "asset manifest resolve request is invalid";
            return result;
        }

        if (manifestResult.Status == AssetManifestResolveStatus::InvalidManifest)
        {
            result.Status = AssetResolveStatus::InvalidManifest;
            result.Reason = "asset manifest is invalid";
            return result;
        }

        if (manifestResult.ShouldUseLooseFallback())
        {
            if (fallbackMode == AssetFallbackMode::CookedOnly)
            {
                const bool bManifestMissing = manifestResult.Status == AssetManifestResolveStatus::LooseFallbackManifestMissing;
                result.Status = bManifestMissing ? AssetResolveStatus::InvalidManifest : AssetResolveStatus::CookedEntryMissing;
                result.Reason = bManifestMissing ? "マニフェストが読み込まれていません。" : "指定のバリアントが登録されていません。";
                result.Reason += "クック済みだけを読む設定なので、元のファイルでは代用しません。論理パス「";
                result.Reason += normalizedLogicalPath;
                result.Reason += "」、バリアント「";
                result.Reason += request.Variant;
                result.Reason += "」";
                result.FallbackDecision.Action = AssetFallbackAction::Fail;
                result.FallbackDecision.LogicalPath = normalizedLogicalPath;
                result.FallbackDecision.Reason = result.Reason;
                return result;
            }
            return ResolveLooseInto(std::move(result), m_LooseFileReader, normalizedLogicalPath, AssetResolveSource::Loose);
        }

        if (!manifestResult.ShouldUseCooked())
        {
            result.Status = AssetResolveStatus::InvalidManifest;
            result.Reason = "asset manifest resolve returned an unsupported status";
            return result;
        }

        result.CookedReference = manifestResult.Reference;

        const AssetCookedOpenResult opened = OpenCookedEntry(result.CookedReference, request.MaxCookedPackageBytes);
        result.PackageReadStatus = opened.PackageReadStatus;
        result.PackageBytesRead = opened.PackageBytesRead;
        result.Entry = opened.Entry;
        if (!opened.Succeeded())
        {
            return ResolveCookedFailure(std::move(result), m_LooseFileReader, fallbackMode,
                                        opened.FailureKind, opened.Status, opened.Reason);
        }
        result.Status = opened.Status;
        result.Source = AssetResolveSource::Cooked;
        result.Blob = opened.Blob;
        result.Reason = opened.Reason;
        return result;
    }

    AssetCookedOpenResult AssetSystem::OpenCookedEntry(const AssetCookedReference &reference,
                                                      uint64_t maxPackageBytes) const
    {
        return OpenCookedEntryInternal(reference, maxPackageBytes, true);
    }

    AssetCookedOpenResult AssetSystem::OpenCookedEntryInternal(const AssetCookedReference &reference,
                                                              uint64_t maxPackageBytes,
                                                              bool bReadPayload) const
    {
        if (m_PackageReadMode == AssetPackageReadMode::WholeFile)
        {
            return OpenCookedEntryWholeFile(reference, maxPackageBytes, bReadPayload);
        }
        AssetReadRequest request;
        request.InputPath = reference.CookedPackage;
        request.bAllowAbsolutePath = false;
        request.MaxReadBytes = maxPackageBytes;
        const AssetReadResult path = m_FileReader.ResolvePath(request);
        AssetCookedOpenResult result;
        result.PackageReadStatus = path.Status;
        if (path.Status != AssetReadStatus::Success)
        {
            result.Status = AssetResolveStatus::CookedPackageReadFailed;
            result.FailureKind = GetPackageReadFailureKind(path.Status);
            result.Reason = MakeReadFailureReason("cooked package read failed", reference.CookedPackage, path.Status);
            return result;
        }
        const AssetPackageOpenResult opened = bReadPayload
            ? m_PackageStore->OpenEntry(path.Path.GetResolvedPath(), reference.EntryName, reference.EntryType,
                                        reference.CookedHash, m_VerifyMode, maxPackageBytes)
            : m_PackageStore->FindEntry(path.Path.GetResolvedPath(), reference.EntryName, reference.EntryType,
                                        reference.CookedHash, m_VerifyMode, maxPackageBytes);
        if (opened.Failure == AssetPackageOpenFailure::NotIndexed)
        {
            result = OpenCookedEntryWholeFile(reference, maxPackageBytes, bReadPayload);
            result.PackageBytesRead += opened.BytesRead;
            result.PackageParseMs += opened.IndexMs;
            return result;
        }
        result.PackageReadStatus = opened.ReadStatus;
        result.PackageBytesRead = opened.BytesRead;
        result.PackageParseMs = opened.IndexMs;
        switch (opened.Failure)
        {
        case AssetPackageOpenFailure::ReadFailed:
        case AssetPackageOpenFailure::FileNotFound:
            result.Status = AssetResolveStatus::CookedPackageReadFailed;
            result.FailureKind = GetPackageReadFailureKind(opened.ReadStatus);
            result.Reason = MakeReadFailureReason("cooked package read failed", reference.CookedPackage, opened.ReadStatus);
            return result;
        case AssetPackageOpenFailure::ParseFailed:
            result.Status = AssetResolveStatus::CookedPackageParseFailed;
            result.FailureKind = AssetCookedFailureKind::PackageParseFailed;
            result.Reason = "cooked package parse failed path=\"";
            result.Reason += reference.CookedPackage;
            result.Reason += "\"";
            return result;
        case AssetPackageOpenFailure::EntryMissing:
            result.Status = AssetResolveStatus::CookedEntryMissing;
            result.FailureKind = AssetCookedFailureKind::EntryMissing;
            result.Reason = "cooked package entry missing package=\"";
            break;
        case AssetPackageOpenFailure::HashMismatch:
            result.Status = AssetResolveStatus::CookedEntryHashMismatch;
            result.FailureKind = AssetCookedFailureKind::EntryHashMismatch;
            result.Reason = "cooked entry hash mismatch package=\"";
            break;
        case AssetPackageOpenFailure::None:
            result.Status = AssetResolveStatus::SuccessCooked;
            result.Entry.Name = opened.Entry.Name;
            result.Entry.Type = opened.Entry.Type;
            result.Entry.Compression = opened.Entry.Compression;
            result.Entry.DataOffset = static_cast<size_t>(opened.Entry.DataOffset);
            result.Entry.StoredSize = static_cast<size_t>(opened.Entry.StoredSize);
            result.Entry.UncompressedSize = static_cast<size_t>(opened.Entry.UncompressedSize);
            result.Entry.PayloadHash = opened.Entry.PayloadHash;
            result.Blob = opened.Blob;
            if (bReadPayload)
            {
                result.Blob.MarkPackageVerified();
            }
            return result;
        default:
            return result;
        }
        result.Reason += reference.CookedPackage;
        result.Reason += "\" entry=\"";
        result.Reason += reference.EntryName;
        result.Reason += "\"";
        return result;
    }

    AssetCookedOpenResult AssetSystem::OpenCookedEntryWholeFile(const AssetCookedReference &reference,
                                                               uint64_t maxPackageBytes,
                                                               bool bReadPayload) const
    {
        AssetCookedOpenResult result;
        AssetReadRequest packageReadRequest;
        packageReadRequest.InputPath = reference.CookedPackage;
        packageReadRequest.AssetRoot = {};
        packageReadRequest.bAllowAbsolutePath = false;
        packageReadRequest.MaxReadBytes = maxPackageBytes;
        const AssetReadResult packageRead = m_FileReader.Read(packageReadRequest);
        result.PackageReadStatus = packageRead.Status;
        result.PackageBytesRead = packageRead.BytesRead;
        if (!packageRead.Succeeded())
        {
            const Container::AnsiString reason = MakeReadFailureReason(
                "cooked package read failed",
                reference.CookedPackage,
                packageRead.Status);
            result.FailureKind = GetPackageReadFailureKind(packageRead.Status);
            result.Status = AssetResolveStatus::CookedPackageReadFailed;
            result.Reason = reason;
            return result;
        }

        NorvesLib::FileStream::Package package;
        const auto parseStartTime = LoadProfileNow();
        const bool bParsed = package.LoadFromMemory(packageRead.Blob.GetSpan());
        result.PackageParseMs = LoadProfileElapsedMs(parseStartTime);
        if (!bParsed)
        {
            Container::AnsiString reason("cooked package parse failed path=\"");
            reason += reference.CookedPackage;
            reason += "\"";
            result.FailureKind = AssetCookedFailureKind::PackageParseFailed;
            result.Status = AssetResolveStatus::CookedPackageParseFailed;
            result.Reason = reason;
            return result;
        }

        NorvesLib::FileStream::PackageEntry entry;
        if (!package.FindEntry(reference.EntryName, reference.EntryType, entry))
        {
            Container::AnsiString reason("cooked package entry missing package=\"");
            reason += reference.CookedPackage;
            reason += "\" entry=\"";
            reason += reference.EntryName;
            reason += "\"";
            result.FailureKind = AssetCookedFailureKind::EntryMissing;
            result.Status = AssetResolveStatus::CookedEntryMissing;
            result.Reason = reason;
            return result;
        }

        if (entry.PayloadHash != reference.CookedHash)
        {
            Container::AnsiString reason("cooked entry hash mismatch package=\"");
            reason += reference.CookedPackage;
            reason += "\" entry=\"";
            reason += reference.EntryName;
            reason += "\"";
            result.FailureKind = AssetCookedFailureKind::EntryHashMismatch;
            result.Status = AssetResolveStatus::CookedEntryHashMismatch;
            result.Reason = reason;
            return result;
        }

        if (bReadPayload)
        {
            if (entry.UncompressedSize > maxPackageBytes)
            {
                result.PackageReadStatus = AssetReadStatus::SizeTooLarge;
                result.FailureKind = AssetCookedFailureKind::PackageReadFailed;
                result.Status = AssetResolveStatus::CookedPackageReadFailed;
                result.Reason = MakeReadFailureReason("展開後のエントリが上限を超えている", reference.CookedPackage,
                                                      result.PackageReadStatus);
                return result;
            }

            result.Blob = package.OpenEntry(entry);
            if (!result.Blob.IsValid())
            {
                const bool bCompressed = entry.Compression != AssetPackageCompression::None;
                result.FailureKind = bCompressed ? AssetCookedFailureKind::PackageParseFailed
                                                 : AssetCookedFailureKind::EntryMissing;
                result.Status = bCompressed ? AssetResolveStatus::CookedPackageParseFailed
                                            : AssetResolveStatus::CookedEntryMissing;
                result.Reason = "クック済みのエントリを開けない package=\"";
                result.Reason += reference.CookedPackage;
                result.Reason += "\" entry=\"";
                result.Reason += reference.EntryName;
                result.Reason += "\"";
                return result;
            }
            result.Blob.MarkPackageVerified();
        }
        result.Status = AssetResolveStatus::SuccessCooked;
        result.Entry = entry;
        result.Reason = {};
        return result;
    }

    AssetResolveResult AssetSystem::ResolveAsset(Container::AnsiStringView logicalPath,
                                                 AssetKind kind,
                                                 Container::AnsiStringView variant,
                                                 AssetFallbackMode fallbackMode) const
    {
        AssetResolveRequest request;
        request.LogicalPath = ToAnsiString(logicalPath);
        request.Kind = kind;
        request.Variant = ToAnsiString(variant);
        request.FallbackMode = fallbackMode;
        return ResolveAsset(request);
    }

    bool AssetSystem::TryResolveCookedRange(Container::AnsiStringView logicalPath,
                                            AssetKind kind,
                                            AssetCookedRange &outRange,
                                            Container::AnsiString *pOutReason,
                                            Container::AnsiStringView variant) const
    {
        const AssetManifestResolveResult manifest = FindCookedVariant(logicalPath, kind, variant);
        if (manifest.ShouldUseLooseFallback())
        {
            if (pOutReason != nullptr)
            {
                *pOutReason = CookedEntryUnavailableReason;
            }
            return false;
        }
        if (!manifest.ShouldUseCooked())
        {
            // 範囲読みでは、元のファイルでの代用が許されていてもパッケージの失敗理由をそのまま返す。
            const AssetResolveResult resolved =
                ResolveAsset(logicalPath, kind, variant, AssetFallbackMode::CookedOnly);
            return TryMakeCookedRange(resolved, outRange, pOutReason);
        }
        const AssetCookedOpenResult opened = OpenCookedEntryInternal(manifest.Reference, UINT64_MAX, false);
        if (opened.Status != AssetResolveStatus::SuccessCooked)
        {
            if (pOutReason != nullptr)
            {
                *pOutReason = opened.Reason;
            }
            return false;
        }
        outRange = MakeCookedRange(manifest.Reference, opened.Entry);
        return true;
    }

    bool AssetSystem::TryMakeCookedRange(const AssetResolveResult &resolved,
                                         AssetCookedRange &outRange,
                                         Container::AnsiString *pOutReason)
    {
        if (!resolved.UsedCooked())
        {
            if (pOutReason != nullptr)
            {
                *pOutReason = resolved.Reason.empty() ? Container::AnsiString(CookedEntryUnavailableReason)
                                                      : resolved.Reason;
            }
            return false;
        }
        outRange = MakeCookedRange(resolved.CookedReference, resolved.Entry);
        return true;
    }

    size_t AssetSystem::GetAssetCount() const noexcept
    {
        return m_Manifest.GetReferenceCount();
    }

    const AssetCookedReference &AssetSystem::GetAssetReference(size_t index) const noexcept
    {
        return m_Manifest.GetReference(index);
    }
}
