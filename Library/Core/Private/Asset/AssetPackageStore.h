#pragma once

#include "Asset/AssetReadRequest.h"
#include "Asset/PackageIndex.h"
#include "Asset/PackageSource.h"
#include "Container/UnorderedMap.h"
#include "Thread/Mutex.h"

namespace NorvesLib::Core::Asset
{
    enum class AssetPackageOpenFailure : uint8_t
    {
        None,
        ReadFailed,
        FileNotFound,
        ParseFailed,
        EntryMissing,
        HashMismatch,
        NotIndexed
    };

    struct AssetPackageOpenResult
    {
        AssetReadStatus ReadStatus = AssetReadStatus::Success;
        AssetPackageOpenFailure Failure = AssetPackageOpenFailure::None;
        PackageIndexEntry Entry;
        AssetBlob Blob;
        uint64_t BytesRead = 0;
        // パッケージの索引と検証用の表を作る時間（ミリ秒）。キャッシュの索引を使うときは 0。
        double IndexMs = 0.0;
    };

    /**
     * @brief 索引はスナップショットの間キャッシュし、ハンドルは LRU の容量までしか開かない。
     * 読み込み中に LRU から外れたソースは、その読み込みが終わるまで呼び出し側が保持する。
     * OpenEntry と FindEntry で中身を検証するときは、中身と索引の不一致（ParseFailed）を
     * 索引とマニフェストの不一致（HashMismatch）より先に返す。
     * IndexOnly では、同じパッケージの索引をキャッシュしている間、中身が索引と一致しなかった
     * エントリは読み直さずに ParseFailed を返す。
     * Full の検証の成否はその回に計算したハッシュで決まり、成功しても記録済みの不一致は消えない。
     */
    class AssetPackageStore
    {
    public:
        // 保存したバイト列を検証方針に従って照合し、圧縮エントリは展開して返す。
        // maxPackageBytes はパッケージ全体と展開後のエントリの両方に適用する。
        [[nodiscard]] AssetPackageOpenResult OpenEntry(const Container::AnsiString& resolvedPath,
                                                       Container::AnsiStringView entryName,
                                                       AssetPackageFourCC entryType,
                                                       uint64_t expectedCookedHash,
                                                       AssetVerifyMode verifyMode,
                                                       uint64_t maxPackageBytes);
        // 索引とマニフェストのハッシュを照合し、エントリを展開せずに位置だけを返す。
        // None は中身を読まない。IndexOnly は未検証のときだけ、
        // Full は毎回、エントリの保存バイト列を読んで検証する。
        // IndexOnly で中身と索引の不一致が分かったエントリは、同じパッケージの索引が
        // キャッシュにある間、読み直さずに ParseFailed を返す。
        [[nodiscard]] AssetPackageOpenResult FindEntry(const Container::AnsiString& resolvedPath,
                                                       Container::AnsiStringView entryName,
                                                       AssetPackageFourCC entryType,
                                                       uint64_t expectedCookedHash,
                                                       AssetVerifyMode verifyMode,
                                                       uint64_t maxPackageBytes = UINT64_MAX);
        void Clear();

    private:
        enum class EntryVerificationState : uint8_t
        {
            Unverified,
            Matched,
            Mismatched
        };

        struct EntryVerification
        {
            Thread::Mutex Mutex;
            EntryVerificationState State = EntryVerificationState::Unverified;
        };

        struct CachedPackage
        {
            Container::AnsiString Path;
            uint64_t Size = 0;
            uint64_t LastWriteTime = 0;
            PackageIndex Index;
            Container::TUniquePtr<EntryVerification[]> Verifications;
            Container::VariableArray<size_t> VerificationBuckets;

            [[nodiscard]] EntryVerification& GetVerification(const PackageIndexEntry& entry);
        };

        struct CacheRecord
        {
            Container::AnsiString Path;
            uint64_t Size = 0;
            uint64_t LastWriteTime = 0;
            Container::TSharedPtr<CachedPackage> Package;
        };

        struct PathHasher
        {
            [[nodiscard]] size_t operator()(const Container::AnsiString& path) const noexcept;
        };

        void Invalidate(const Container::AnsiString& path, const Container::TSharedPtr<CachedPackage>& package);
        [[nodiscard]] Container::TSharedPtr<CachedPackage> Acquire(
            const Container::AnsiString& path, uint64_t maxPackageBytes, AssetPackageOpenResult& result);
        [[nodiscard]] AssetPackageOpenResult OpenInternal(const Container::AnsiString& resolvedPath,
                                                          Container::AnsiStringView entryName,
                                                          AssetPackageFourCC entryType,
                                                          uint64_t expectedCookedHash,
                                                          AssetVerifyMode verifyMode,
                                                          uint64_t maxPackageBytes,
                                                          bool bReadPayload);

        Thread::Mutex m_Mutex;
        FilePackageSourceCache m_Sources;
        Container::UnorderedMap<Container::AnsiString, Container::TSharedPtr<CacheRecord>, PathHasher> m_Packages{0};
    };
} // namespace NorvesLib::Core::Asset
