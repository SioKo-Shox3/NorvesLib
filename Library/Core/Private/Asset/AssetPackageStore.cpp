#include "AssetPackageStore.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>
#include <Windows.h>

namespace NorvesLib::Core::Asset
{
    namespace
    {
        AssetReadStatus QueryFile(const Container::AnsiString& path, uint64_t& size, uint64_t& lastWriteTime)
        {
            if (path.empty() || path.size() > static_cast<size_t>((std::numeric_limits<int>::max)()) ||
                std::memchr(path.data(), '\0', path.size()) != nullptr)
            {
                return AssetReadStatus::OpenFailed;
            }
            const int inputSize = static_cast<int>(path.size());
            const int wideSize = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), inputSize, nullptr, 0);
            if (wideSize <= 0)
            {
                return AssetReadStatus::OpenFailed;
            }
            Container::VariableArray<wchar_t> widePath;
            widePath.resize(static_cast<size_t>(wideSize) + 1);
            if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), inputSize, widePath.data(), wideSize) != wideSize)
            {
                return AssetReadStatus::OpenFailed;
            }
            widePath[wideSize] = L'\0';
            WIN32_FILE_ATTRIBUTE_DATA attributes{};
            if (!GetFileAttributesExW(widePath.data(), GetFileExInfoStandard, &attributes))
            {
                const DWORD error = GetLastError();
                return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND
                           ? AssetReadStatus::FileNotFound : AssetReadStatus::OpenFailed;
            }
            if ((attributes.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
            {
                return AssetReadStatus::OpenFailed;
            }
            size = (static_cast<uint64_t>(attributes.nFileSizeHigh) << 32) | attributes.nFileSizeLow;
            lastWriteTime = (static_cast<uint64_t>(attributes.ftLastWriteTime.dwHighDateTime) << 32) |
                            attributes.ftLastWriteTime.dwLowDateTime;
            return AssetReadStatus::Success;
        }

        size_t GetVerificationBucket(const PackageIndexEntry& entry, size_t bucketCount)
        {
            const uint64_t hash = ComputeAssetPackagePayloadHash(
                reinterpret_cast<const uint8_t*>(entry.Name.data()), entry.Name.size());
            return static_cast<size_t>((hash ^ entry.Type) % bucketCount);
        }

        void SetReadFailure(AssetPackageOpenResult& result, AssetReadStatus status)
        {
            result.ReadStatus = status;
            result.Failure = status == AssetReadStatus::FileNotFound
                                 ? AssetPackageOpenFailure::FileNotFound : AssetPackageOpenFailure::ReadFailed;
        }
    } // namespace

    size_t AssetPackageStore::PathHasher::operator()(const Container::AnsiString& path) const noexcept
    {
        return static_cast<size_t>(ComputeAssetPackagePayloadHash(
            reinterpret_cast<const uint8_t*>(path.data()), path.size()));
    }

    void AssetPackageStore::Invalidate(const Container::AnsiString& path,
                                      const Container::TSharedPtr<CachedPackage>& package)
    {
        Thread::ScopedLock lock(m_Mutex);
        const auto it = m_Packages.find(path);
        // 並行して新しい索引に切り替わった場合、その索引は捨てない。
        if (it != m_Packages.end() && it->second->Package == package)
        {
            m_Packages.erase(it);
        }
        m_Sources.Invalidate(path);
    }

    Container::TSharedPtr<AssetPackageStore::CachedPackage> AssetPackageStore::Acquire(
        const Container::AnsiString& path, uint64_t maxPackageBytes, AssetPackageOpenResult& result)
    {
        uint64_t size = 0;
        uint64_t lastWriteTime = 0;
        const AssetReadStatus queryStatus = QueryFile(path, size, lastWriteTime);
        Container::TSharedPtr<CacheRecord> record;
        {
            Thread::ScopedLock lock(m_Mutex);
            const auto it = m_Packages.find(path);
            if (it != m_Packages.end())
            {
                const auto& cached = it->second;
                if (queryStatus == AssetReadStatus::Success && cached->Size == size &&
                    cached->LastWriteTime == lastWriteTime)
                {
                    if (size > maxPackageBytes || size > (std::numeric_limits<size_t>::max)())
                    {
                        SetReadFailure(result, AssetReadStatus::SizeTooLarge);
                        return {};
                    }
                    record = cached;
                    if (record->Package)
                    {
                        return record->Package;
                    }
                }
                else
                {
                    m_Packages.erase(it);
                    // ソースキャッシュはファイルを読まない操作だけをこのロック内で行う。
                    m_Sources.Invalidate(path);
                }
            }
            if (!record && queryStatus == AssetReadStatus::Success)
            {
                record = Container::MakeShared<CacheRecord>();
                record->Path = path;
                record->Size = size;
                record->LastWriteTime = lastWriteTime;
                m_Packages.emplace(path, record);
            }
        }
        if (queryStatus != AssetReadStatus::Success)
        {
            m_Sources.Invalidate(path);
            SetReadFailure(result, queryStatus);
            return {};
        }
        if (size > maxPackageBytes || size > (std::numeric_limits<size_t>::max)())
        {
            SetReadFailure(result, AssetReadStatus::SizeTooLarge);
            return {};
        }

        PackageSourceOpenStatus openStatus;
        auto source = m_Sources.Acquire(path, &openStatus);
        if (!source)
        {
            SetReadFailure(result, openStatus == PackageSourceOpenStatus::FileNotFound
                                       ? AssetReadStatus::FileNotFound : AssetReadStatus::OpenFailed);
            return {};
        }
        // 属性の取得からハンドルの取得までに更新された場合、古いハンドルを使わない。
        if (source->GetSize() != size || source->GetLastWriteTime() != lastWriteTime)
        {
            m_Sources.Invalidate(path);
            source = m_Sources.Acquire(path, &openStatus);
            if (!source)
            {
                SetReadFailure(result, openStatus == PackageSourceOpenStatus::FileNotFound
                                           ? AssetReadStatus::FileNotFound : AssetReadStatus::OpenFailed);
                return {};
            }
            size = source->GetSize();
            lastWriteTime = source->GetLastWriteTime();
            if (size > maxPackageBytes || size > (std::numeric_limits<size_t>::max)())
            {
                SetReadFailure(result, AssetReadStatus::SizeTooLarge);
                return {};
            }
        }

        uint8_t header[AssetPackageFormatV1::HeaderSize];
        const size_t headerSize = static_cast<size_t>((std::min)(size, static_cast<uint64_t>(sizeof(header))));
        if (!source->ReadRange(0, headerSize, header))
        {
            SetReadFailure(result, AssetReadStatus::ReadFailed);
            return {};
        }
        result.BytesRead += headerSize;
        if (headerSize < AssetPackageFormatV1::MagicSize ||
            std::memcmp(header, AssetPackageFormatV1::Magic, AssetPackageFormatV1::MagicSize) != 0)
        {
            result.Failure = AssetPackageOpenFailure::NotIndexed;
            return {};
        }
        const uint64_t prefixSize = PackageIndex::GetRequiredPrefixSize({header, headerSize});
        if (prefixSize == 0 || prefixSize > size || prefixSize > (std::numeric_limits<size_t>::max)())
        {
            result.Failure = AssetPackageOpenFailure::ParseFailed;
            return {};
        }
        uint8_t* prefixData = nullptr;
        const AssetBlob prefix = AssetBlob::AllocateUninitialized(static_cast<size_t>(prefixSize), prefixData);
        if (!prefix.IsValid())
        {
            SetReadFailure(result, AssetReadStatus::ReadFailed);
            return {};
        }
        std::memcpy(prefixData, header, headerSize);
        const size_t remaining = static_cast<size_t>(prefixSize) - headerSize;
        if (!source->ReadRange(headerSize, remaining, prefixData + headerSize))
        {
            SetReadFailure(result, AssetReadStatus::ReadFailed);
            return {};
        }
        result.BytesRead += remaining;
        source.reset();
        auto candidate = Container::MakeShared<CachedPackage>();
        if (PackageIndex::Build(prefix.GetSpan(), size, candidate->Index) != PackageIndexBuildStatus::Success)
        {
            result.Failure = AssetPackageOpenFailure::ParseFailed;
            return {};
        }
        candidate->Path = path;
        candidate->Size = size;
        candidate->LastWriteTime = lastWriteTime;
        candidate->Verifications = Container::MakeUnique<EntryVerification[]>(candidate->Index.GetEntryCount());
        // 索引のエントリ番号を返す API はないので、検証の印にも名前と種別の索引を持つ。
        candidate->VerificationBuckets.resize(candidate->Index.GetEntryCount() * 2 + 1, 0);
        for (size_t index = 0; index < candidate->Index.GetEntryCount(); ++index)
        {
            size_t bucket = GetVerificationBucket(*candidate->Index.GetEntry(index), candidate->VerificationBuckets.size());
            while (candidate->VerificationBuckets[bucket] != 0)
            {
                bucket = (bucket + 1) % candidate->VerificationBuckets.size();
            }
            candidate->VerificationBuckets[bucket] = index + 1;
        }
        {
            Thread::ScopedLock lock(m_Mutex);
            // 作成中に無効化されたレコードには、完成した索引を戻さない。
            // 同じレコードの並行作成は、先に公開された索引と検証の印へ合流する。
            const auto it = m_Packages.find(path);
            if (it != m_Packages.end() && it->second == record &&
                record->Size == size && record->LastWriteTime == lastWriteTime)
            {
                if (!record->Package)
                {
                    record->Package = candidate;
                }
                return record->Package;
            }
        }
        return candidate;
    }

    AssetPackageOpenResult AssetPackageStore::OpenInternal(const Container::AnsiString& resolvedPath,
        Container::AnsiStringView entryName, AssetPackageFourCC entryType, uint64_t expectedCookedHash,
        AssetVerifyMode verifyMode, uint64_t maxPackageBytes, bool bReadPayload)
    {
        AssetPackageOpenResult result;
        for (uint32_t attempt = 0; attempt < 2; ++attempt)
        {
            const uint64_t bytesRead = result.BytesRead;
            result = AssetPackageOpenResult();
            result.BytesRead = bytesRead;
            const auto package = Acquire(resolvedPath, maxPackageBytes, result);
            if (!package)
            {
                return result;
            }
            if (!package->Index.Find(entryName, entryType, result.Entry))
            {
                result.Failure = AssetPackageOpenFailure::EntryMissing;
                return result;
            }
            if (result.Entry.PayloadHash != expectedCookedHash)
            {
                result.Failure = AssetPackageOpenFailure::HashMismatch;
                return result;
            }
            if (!bReadPayload)
            {
                return result;
            }
            uint8_t* data = nullptr;
            {
                PackageSourceOpenStatus openStatus;
                const auto source = m_Sources.Acquire(resolvedPath, &openStatus);
                if (!source)
                {
                    SetReadFailure(result, openStatus == PackageSourceOpenStatus::FileNotFound
                                               ? AssetReadStatus::FileNotFound : AssetReadStatus::OpenFailed);
                    return result;
                }
                if (source->GetSize() != package->Size || source->GetLastWriteTime() != package->LastWriteTime)
                {
                    Invalidate(resolvedPath, package);
                    if (attempt == 0)
                    {
                        continue;
                    }
                    SetReadFailure(result, AssetReadStatus::ReadFailed);
                    return result;
                }
                result.Blob = AssetBlob::AllocateUninitialized(static_cast<size_t>(result.Entry.StoredSize), data);
                if (!result.Blob.IsValid() || !source->ReadRange(result.Entry.DataOffset, result.Blob.GetSize(), data))
                {
                    result.Blob = AssetBlob::Invalid();
                    SetReadFailure(result, AssetReadStatus::ReadFailed);
                    return result;
                }
            }
            result.BytesRead += result.Entry.StoredSize;
            if (verifyMode != AssetVerifyMode::None)
            {
                size_t bucket = GetVerificationBucket(result.Entry, package->VerificationBuckets.size());
                size_t entryIndex = 0;
                for (;;)
                {
                    entryIndex = package->VerificationBuckets[bucket] - 1;
                    const auto* entry = package->Index.GetEntry(entryIndex);
                    if (entry->Type == result.Entry.Type && entry->Name == result.Entry.Name)
                    {
                        break;
                    }
                    bucket = (bucket + 1) % package->VerificationBuckets.size();
                }
                // 読み込みはロック外で終える。同じエントリの検証と印だけを排他にする。
                auto& verification = package->Verifications[entryIndex];
                Thread::ScopedLock lock(verification.Mutex);
                if (verifyMode == AssetVerifyMode::Full || !verification.bVerified)
                {
                    if (HashAssetPayloadForVerify(data, result.Blob.GetSize()) != result.Entry.PayloadHash)
                    {
                        verification.bVerified = false;
                        result.Blob = AssetBlob::Invalid();
                        result.Failure = AssetPackageOpenFailure::ParseFailed;
                        return result;
                    }
                    verification.bVerified = true;
                    result.bPayloadHashVerified = true;
                }
            }
            return result;
        }
        return result;
    }

    AssetPackageOpenResult AssetPackageStore::OpenEntry(const Container::AnsiString& resolvedPath,
        Container::AnsiStringView entryName, AssetPackageFourCC entryType, uint64_t expectedCookedHash,
        AssetVerifyMode verifyMode, uint64_t maxPackageBytes)
    {
        return OpenInternal(resolvedPath, entryName, entryType, expectedCookedHash, verifyMode, maxPackageBytes, true);
    }

    AssetPackageOpenResult AssetPackageStore::FindEntry(const Container::AnsiString& resolvedPath,
        Container::AnsiStringView entryName, AssetPackageFourCC entryType, uint64_t expectedCookedHash,
        uint64_t maxPackageBytes)
    {
        return OpenInternal(resolvedPath, entryName, entryType, expectedCookedHash, AssetVerifyMode::None, maxPackageBytes, false);
    }

    void AssetPackageStore::Clear()
    {
        Thread::ScopedLock lock(m_Mutex);
        m_Packages.clear();
        m_Sources.Clear();
    }
} // namespace NorvesLib::Core::Asset
