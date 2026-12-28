#include "Asset/AssetFileReader.h"
#include "Asset/PackageSource.h"
#include "Engine/NorvesEngine.h"
#include "FileStream/FileStream.h"
#include "Platform/PlatformFile.h"
#include "Platform/RuntimePaths.h"
#include "Platform/PlatformString.h"
#include <algorithm>
#include <limits>
#include <string>
#include <Windows.h>

namespace NorvesLib::Core::Asset
{
    namespace
    {
        std::string ToStdString(Container::AnsiStringView value)
        {
            if (value.data() == nullptr || value.size() == 0)
            {
                return {};
            }

            return std::string(value.data(), value.size());
        }

        std::string ToStdString(const Container::AnsiString &value)
        {
            return ToStdString(Container::AnsiStringView(value));
        }

        Container::AnsiString ToAnsiString(const std::string &value)
        {
            return Container::AnsiString(value);
        }

        std::string ReplaceSeparators(std::string value)
        {
            std::replace(value.begin(), value.end(), '\\', '/');
            return value;
        }

        bool IsDriveLetter(char value)
        {
            return (value >= 'A' && value <= 'Z') || (value >= 'a' && value <= 'z');
        }

        bool IsDriveAbsolute(const std::string &path)
        {
            return path.size() >= 3 && IsDriveLetter(path[0]) && path[1] == ':' && path[2] == '/';
        }

        bool IsDriveRelative(const std::string &path)
        {
            return path.size() >= 2 && IsDriveLetter(path[0]) && path[1] == ':' && (path.size() == 2 || path[2] != '/');
        }

        bool IsUncPath(const std::string &path)
        {
            return path.size() >= 2 && path[0] == '/' && path[1] == '/';
        }

        bool IsRootAbsolute(const std::string &path)
        {
            return !path.empty() && path[0] == '/' && !IsUncPath(path);
        }

        bool IsAbsolutePath(const std::string &path)
        {
            return IsDriveAbsolute(path) || IsRootAbsolute(path);
        }

        bool HasParentSegment(const std::string &path)
        {
            size_t start = 0;
            while (start <= path.size())
            {
                const size_t end = path.find('/', start);
                const size_t count = (end == std::string::npos) ? std::string::npos : end - start;
                if (path.substr(start, count) == "..")
                {
                    return true;
                }

                if (end == std::string::npos)
                {
                    break;
                }

                start = end + 1;
            }

            return false;
        }

        bool IsDriveRoot(const std::string &path)
        {
            return path.size() == 3 && IsDriveAbsolute(path);
        }

        bool NormalizeAssetRoot(const Container::AnsiString &assetRoot, std::string &outRoot)
        {
            std::string root = ReplaceSeparators(ToStdString(assetRoot));
            // ドライブの根("D:/")は区切りを残す(除くと "D:" のドライブ相対になる)。
            while (!root.empty() && root.back() == '/' && !IsDriveRoot(root))
            {
                root.pop_back();
            }

            if (IsDriveRoot(root))
            {
                // AssetPath::Normalize は根の後ろが空の絶対パスを受けないので、ドライブの根はそのままルートにする。
                outRoot = root;
                return true;
            }

            if (root.empty() || IsDriveRelative(root) || IsUncPath(root) || !IsAbsolutePath(root) || HasParentSegment(root))
            {
                return false;
            }

            const AssetPath normalized = AssetPath::Normalize(ToAnsiString(root));
            if (!normalized.IsValid() || !normalized.IsAbsolute() || !normalized.HasResolvedPath())
            {
                return false;
            }

            outRoot = ToStdString(normalized.GetResolvedPath());
            return !outRoot.empty();
        }

        AssetReadResult MakeFailure(AssetReadStatus status,
                                    const AssetPath &path,
                                    const Container::AnsiString &reason,
                                    int64_t fileSize = -1)
        {
            AssetReadResult result;
            result.Status = status;
            result.Path = path;
            result.Blob = AssetBlob::Invalid();
            result.Reason = reason;
            result.BytesRead = 0;
            result.FileSize = fileSize;
            return result;
        }

        bool IsValidFileStreamPath(const Container::AnsiString &path)
        {
            Container::WideString wide;
            return !path.empty() && Platform::Utf8ToWide(path.data(), path.size(), wide);
        }

        AssetReadResult ReadResolvedPath(const AssetPath &assetPath, uint64_t maxReadBytes, const uint64_t *rangeOffset,
                                         const size_t *rangeSize)
        {
            const auto &resolvedPath = assetPath.GetResolvedPath();
            if (!IsValidFileStreamPath(resolvedPath))
            {
                return MakeFailure(AssetFileReader::DiagnoseOpenFailure(resolvedPath), assetPath,
                                   resolvedPath.empty() ? "resolved path is empty" : "failed to convert path");
            }

            auto stream = NorvesLib::FileStream::FileStream::Create(
                resolvedPath,
                NorvesLib::FileStream::FileMode::Read,
                NorvesLib::FileStream::FileAccess::Read,
                NorvesLib::FileStream::FileShare::Read);

            if (!stream || !stream->IsOpen())
            {
                return MakeFailure(AssetFileReader::DiagnoseOpenFailure(resolvedPath), assetPath, "failed to open file");
            }

            const int64_t fileSize = stream->GetSize();
            if (fileSize < 0)
            {
                return MakeFailure(AssetReadStatus::SizeQueryFailed, assetPath, "failed to query file size");
            }

            if (static_cast<uint64_t>(fileSize) > static_cast<uint64_t>(std::numeric_limits<size_t>::max()))
            {
                return MakeFailure(AssetReadStatus::SizeTooLarge, assetPath, "file size is too large", fileSize);
            }

            size_t targetSize = static_cast<size_t>(fileSize);
            if (rangeOffset != nullptr && rangeSize != nullptr)
            {
                const uint64_t fileSize64 = static_cast<uint64_t>(fileSize);
                if (*rangeOffset > fileSize64 || static_cast<uint64_t>(*rangeSize) > fileSize64 - *rangeOffset)
                {
                    return MakeFailure(AssetReadStatus::ReadFailed, assetPath, "範囲がファイルの外にある", fileSize);
                }

                if (stream->Seek(static_cast<int64_t>(*rangeOffset), NorvesLib::FileStream::SeekOrigin::Begin) !=
                    static_cast<int64_t>(*rangeOffset))
                {
                    return MakeFailure(AssetReadStatus::ReadFailed, assetPath, "シークに失敗した", fileSize);
                }

                targetSize = *rangeSize;
            }

            if (static_cast<uint64_t>(targetSize) > maxReadBytes)
            {
                return MakeFailure(AssetReadStatus::SizeTooLarge, assetPath, "asset_read_byte_limit", fileSize);
            }
            auto bytes = Container::MakeShared<AssetBlob::ByteArray>();
            bytes->resize(targetSize);

            size_t bytesRead = 0;
            while (bytesRead < targetSize)
            {
                const size_t remainingBytes = targetSize - bytesRead;
                const size_t chunkSize = std::min<size_t>(
                    remainingBytes,
                    static_cast<size_t>(std::numeric_limits<std::streamsize>::max()));
                const size_t readNow = stream->Read(bytes->data() + bytesRead, chunkSize);
                if (readNow == 0)
                {
                    return MakeFailure(AssetReadStatus::ReadFailed, assetPath, "failed to read full file", fileSize);
                }

                bytesRead += readNow;
            }

            AssetReadResult result;
            result.Status = AssetReadStatus::Success;
            result.Path = assetPath;
            result.Blob = AssetBlob::FromOwnedBytes(bytes, assetPath.GetResolvedPath());
            result.Reason = {};
            result.BytesRead = bytesRead;
            result.FileSize = fileSize;

            if (!result.Blob.IsValid())
            {
                return MakeFailure(AssetReadStatus::ReadFailed, assetPath, "failed to create asset blob", fileSize);
            }

            return result;
        }
    }

    AssetReadStatus AssetFileReader::DiagnoseOpenFailure(const Container::AnsiString &resolvedPath)
    {
        if (!IsValidFileStreamPath(resolvedPath))
        {
            return AssetReadStatus::InvalidPath;
        }

        Container::WideString nativePath;
        if (Platform::ToNativePath(resolvedPath, nativePath) != ERROR_SUCCESS)
        {
            return AssetReadStatus::OpenFailed;
        }

        if (GetFileAttributesW(nativePath.c_str()) == INVALID_FILE_ATTRIBUTES)
        {
            const DWORD error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
            {
                return AssetReadStatus::FileNotFound;
            }
        }

        return AssetReadStatus::OpenFailed;
    }

    AssetFileReader::AssetFileReader()
        : m_DefaultAssetRoot(GEngine.GetRuntimePaths().GetAssetRoot().c_str())
    {
    }

    AssetFileReader::AssetFileReader(const Container::AnsiString &defaultAssetRoot)
        : m_DefaultAssetRoot(defaultAssetRoot)
    {
    }

    AssetReadResult AssetFileReader::Read(const AssetReadRequest &request) const
    {
        return ReadInternal(request, nullptr);
    }

    AssetReadResult AssetFileReader::ReadRange(const AssetReadRequest &request, uint64_t offset, size_t size) const
    {
        if (size == 0)
        {
            return MakeFailure(AssetReadStatus::InvalidRequest, AssetPath::Invalid(request.InputPath), "範囲の大きさが0である");
        }

        const RangeSpec range{offset, size};
        return ReadInternal(request, &range);
    }

    AssetReadResult AssetFileReader::ReadInternal(const AssetReadRequest &request, const RangeSpec *range) const
    {
        const AssetReadResult resolved = ResolvePath(request);
        if (resolved.Status != AssetReadStatus::Success)
        {
            return resolved;
        }
        if (request.CompressedEntry.Compression == AssetPackageCompression::None)
        {
            return ReadResolvedPath(resolved.Path, request.MaxReadBytes,
                                    range != nullptr ? &range->Offset : nullptr,
                                    range != nullptr ? &range->Size : nullptr);
        }

        const auto& path = resolved.Path;
        const auto& resolvedPath = path.GetResolvedPath();
        const auto package = FilePackageSource::Open(resolvedPath);
        if (!package)
        {
            return MakeFailure(DiagnoseOpenFailure(resolvedPath), path, "パッケージを開けない");
        }
        const auto entry = PackageEntrySource::Open(package, request.CompressedEntry);
        if (!entry)
        {
            return MakeFailure(AssetReadStatus::ReadFailed, path, "圧縮エントリの位置またはチャンク表を読み取れない");
        }

        const uint64_t entrySize = entry->GetSize();
        const int64_t fileSize = static_cast<int64_t>(entrySize);
        const uint64_t offset = range ? range->Offset : 0;
        const size_t size = range ? range->Size : static_cast<size_t>(entrySize);
        if (offset > entrySize || size > entrySize - offset)
        {
            return MakeFailure(AssetReadStatus::ReadFailed, path, "範囲がエントリの外にある", fileSize);
        }
        if (size > request.MaxReadBytes)
        {
            return MakeFailure(AssetReadStatus::SizeTooLarge, path, "asset_read_byte_limit", fileSize);
        }

        AssetReadResult result;
        uint8_t* data = nullptr;
        result.Blob = AssetBlob::AllocateUninitialized(size, data, resolvedPath);
        if (!result.Blob.IsValid() || !entry->ReadRange(offset, size, data))
        {
            return MakeFailure(AssetReadStatus::ReadFailed, path, "圧縮エントリを読み込めない", fileSize);
        }
        result.Status = AssetReadStatus::Success;
        result.Path = path;
        result.BytesRead = size;
        result.FileSize = fileSize;
        return result;
    }

    AssetReadResult AssetFileReader::ResolvePath(const AssetReadRequest &request) const
    {
        if (request.InputPath.empty())
        {
            return MakeFailure(AssetReadStatus::InvalidRequest, AssetPath::Invalid(request.InputPath), "input path is empty");
        }

        const std::string inputPath = ReplaceSeparators(ToStdString(request.InputPath));
        if (IsDriveRelative(inputPath) || IsUncPath(inputPath))
        {
            return MakeFailure(AssetReadStatus::InvalidPath, AssetPath::Invalid(request.InputPath), "input path is invalid");
        }

        if (IsAbsolutePath(inputPath))
        {
            if (!request.bAllowAbsolutePath)
            {
                return MakeFailure(AssetReadStatus::InvalidPath, AssetPath::Invalid(request.InputPath), "absolute path is not allowed");
            }

            const AssetPath path = AssetPath::Normalize(request.InputPath);
            if (!path.IsValid() || !path.HasResolvedPath())
            {
                return MakeFailure(AssetReadStatus::InvalidPath, path, "absolute path is invalid");
            }

            AssetReadResult result;
            result.Status = AssetReadStatus::Success;
            result.Path = path;
            return result;
        }

        const Container::AnsiString &requestedRoot = request.AssetRoot.empty() ? m_DefaultAssetRoot : request.AssetRoot;
        std::string normalizedRoot;
        if (!NormalizeAssetRoot(requestedRoot, normalizedRoot))
        {
            return MakeFailure(AssetReadStatus::InvalidAssetRoot, AssetPath::Invalid(request.InputPath), "asset root is invalid");
        }

        const AssetPath path = AssetPath::Normalize(request.InputPath, ToAnsiString(normalizedRoot));
        if (!path.IsValid() || !path.HasLogicalPath() || !path.HasResolvedPath())
        {
            return MakeFailure(AssetReadStatus::InvalidPath, path, "relative path is invalid");
        }

        AssetReadResult result;
        result.Status = AssetReadStatus::Success;
        result.Path = path;
        return result;
    }

    AssetReadResult AssetFileReader::Read(Container::AnsiStringView inputPath) const
    {
        AssetReadRequest request;
        request.InputPath = Container::AnsiString(inputPath);
        request.AssetRoot = {};
        request.bAllowAbsolutePath = true;
        return Read(request);
    }

    Container::AnsiString AssetFileReader::GetCompiledDefaultAssetRoot()
    {
        return Container::AnsiString(Platform::RuntimePaths::GetDevelopmentAssetDirectory().c_str());
    }
}
