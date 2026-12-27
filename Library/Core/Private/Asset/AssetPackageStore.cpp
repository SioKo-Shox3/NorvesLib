#include "AssetPackageStore.h"

#include "Platform/PlatformFile.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>

namespace NorvesLib::Core::Asset
{
    namespace
    {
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

        AssetReadStatus QueryFile(const Container::AnsiString& path, uint64_t& size, uint64_t& lastWriteTime)
        {
            Platform::FileInfo info;
            const auto result = Platform::GetFileInfo(path, info);
            if (!result.bSuccess)
            {
                return result.Kind == Platform::FileErrorKind::NotFound
                           ? AssetReadStatus::FileNotFound : AssetReadStatus::OpenFailed;
            }
            size = info.Size;
            lastWriteTime = info.LastWriteTime;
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

    AssetPackageStore::EntryVerification& AssetPackageStore::CachedPackage::GetVerification(
        const PackageIndexEntry& entry)
    {
        size_t bucket = GetVerificationBucket(entry, VerificationBuckets.size());
        for (;;)
        {
            const size_t entryIndex = VerificationBuckets[bucket] - 1;
            const auto* candidate = Index.GetEntry(entryIndex);
            if (candidate->Type == entry.Type && candidate->Name == entry.Name)
            {
                return Verifications[entryIndex];
            }
            bucket = (bucket + 1) % VerificationBuckets.size();
        }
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
            constexpr size_t MagicPrefixSize = 4;
            const bool bHasMagicPrefix = headerSize >= MagicPrefixSize &&
                std::memcmp(header, AssetPackageFormatV1::Magic, MagicPrefixSize) == 0;
            result.Failure = bHasMagicPrefix ? AssetPackageOpenFailure::ParseFailed
                                             : AssetPackageOpenFailure::NotIndexed;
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
        const auto indexStartTime = LoadProfileNow();
        if (PackageIndex::Build(prefix.GetSpan(), size, candidate->Index) != PackageIndexBuildStatus::Success)
        {
            result.IndexMs += LoadProfileElapsedMs(indexStartTime);
            result.Failure = AssetPackageOpenFailure::ParseFailed;
            return {};
        }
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
        result.IndexMs += LoadProfileElapsedMs(indexStartTime);
        candidate->Path = path;
        candidate->Size = size;
        candidate->LastWriteTime = lastWriteTime;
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
            const double indexMs = result.IndexMs;
            result = AssetPackageOpenResult();
            result.BytesRead = bytesRead;
            result.IndexMs = indexMs;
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
            const bool bHashMismatch = result.Entry.PayloadHash != expectedCookedHash;
            const bool bReturnPayload = bReadPayload && !bHashMismatch;
            auto* const verification = verifyMode == AssetVerifyMode::None
                                           ? nullptr : &package->GetVerification(result.Entry);
            if (!bReturnPayload)
            {
                bool bNeedsVerification = verification != nullptr;
                if (verifyMode == AssetVerifyMode::IndexOnly)
                {
                    Thread::ScopedLock lock(verification->Mutex);
                    bNeedsVerification = !verification->bVerified;
                }
                if (!bNeedsVerification)
                {
                    if (bHashMismatch)
                    {
                        result.Failure = AssetPackageOpenFailure::HashMismatch;
                    }
                    return result;
                }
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
            if (verification)
            {
                // 読み込み中に別のスレッドが検証を終えている場合があるので、印を見直す。
                Thread::ScopedLock lock(verification->Mutex);
                if (verifyMode == AssetVerifyMode::Full || !verification->bVerified)
                {
                    if (HashAssetPayloadForVerify(result.Blob.GetData(), result.Blob.GetSize()) != result.Entry.PayloadHash)
                    {
                        verification->bVerified = false;
                        result.Blob = AssetBlob::Invalid();
                        result.Failure = AssetPackageOpenFailure::ParseFailed;
                        return result;
                    }
                    verification->bVerified = true;
                }
            }
            if (!bReturnPayload)
            {
                result.Blob = AssetBlob::Invalid();
            }
            if (bHashMismatch)
            {
                result.Failure = AssetPackageOpenFailure::HashMismatch;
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
        AssetVerifyMode verifyMode, uint64_t maxPackageBytes)
    {
        return OpenInternal(resolvedPath, entryName, entryType, expectedCookedHash, verifyMode, maxPackageBytes, false);
    }

    void AssetPackageStore::Clear()
    {
        Thread::ScopedLock lock(m_Mutex);
        m_Packages.clear();
        m_Sources.Clear();
    }
} // namespace NorvesLib::Core::Asset
