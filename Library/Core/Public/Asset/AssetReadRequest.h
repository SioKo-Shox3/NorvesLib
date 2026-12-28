#pragma once

#include "Asset/AssetBlob.h"
#include "Asset/AssetPackageFormat.h"
#include "Asset/AssetPath.h"
#include "Container/String.h"
#include <cstdint>

namespace NorvesLib::Core::Asset
{
    enum class AssetReadStatus : uint8_t
    {
        Success,
        InvalidRequest,
        InvalidAssetRoot,
        InvalidPath,
        FileNotFound,
        OpenFailed,
        SizeQueryFailed,
        SizeTooLarge,
        ReadFailed
    };

    struct AssetReadRequest
    {
        Container::AnsiString InputPath;
        Container::AnsiString AssetRoot;
        bool bAllowAbsolutePath = true;
        // 確保する読込量（範囲読込なら指定範囲）を検査する。既定は無制限。
        uint64_t MaxReadBytes = UINT64_MAX;
        // 圧縮方式が None 以外なら、InputPath のパッケージからこのエントリを展開して読む。
        AssetPackageEntryLocation CompressedEntry;
    };

    struct AssetReadResult
    {
        AssetReadStatus Status = AssetReadStatus::InvalidRequest;
        AssetPath Path;
        AssetBlob Blob;
        Container::AnsiString Reason;
        size_t BytesRead = 0;
        int64_t FileSize = -1;

        [[nodiscard]] bool Succeeded() const noexcept
        {
            return Status == AssetReadStatus::Success && Blob.IsValid();
        }
    };
}
