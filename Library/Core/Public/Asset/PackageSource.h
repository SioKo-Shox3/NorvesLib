#pragma once

#include "Asset/AssetBlob.h"
#include "Asset/AssetPackageFormat.h"
#include "Container/PointerTypes.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Thread/Mutex.h"
#include <cstddef>
#include <cstdint>

namespace NorvesLib::Core::Asset
{
    /** @brief パッケージ内の指定範囲を読み込む。 */
    class IPackageSource
    {
    public:
        virtual ~IPackageSource() = default;
        [[nodiscard]] virtual uint64_t GetSize() const noexcept = 0;

        /**
         * @brief 全バイトを読み込めた場合だけ true を返す。
         * 複数のスレッドから同時に呼び出せる。範囲外や読み込み失敗時は false を返す。
         * size が 0 の場合、ソース内または末尾の offset なら dst が nullptr でも成功する。
         */
        [[nodiscard]] virtual bool ReadRange(uint64_t offset, size_t size, uint8_t* dst) const = 0;
    };

    class PackageChunkTable;

    /** @brief エントリの展開後の先頭を基準に、指定範囲を読み込む。 */
    class PackageEntrySource final : public IPackageSource
    {
    public:
        /** @brief 圧縮されている場合は表だけを読み込む。位置や表が不正な場合、読み込めない場合は空のポインタを返す。 */
        [[nodiscard]] static Container::TSharedPtr<PackageEntrySource> Open(
            Container::TSharedPtr<const IPackageSource> package, const AssetPackageEntryLocation& location);

        ~PackageEntrySource() override;
        PackageEntrySource(const PackageEntrySource&) = delete;
        PackageEntrySource& operator=(const PackageEntrySource&) = delete;

        [[nodiscard]] uint64_t GetSize() const noexcept override;
        [[nodiscard]] bool ReadRange(uint64_t offset, size_t size, uint8_t* dst) const override;

    private:
        PackageEntrySource(Container::TSharedPtr<const IPackageSource> package, const AssetPackageEntryLocation& location,
                           Container::TUniquePtr<const PackageChunkTable> chunks) noexcept;

        Container::TSharedPtr<const IPackageSource> m_Package;
        uint64_t m_DataOffset;
        uint64_t m_Size;
        Container::TUniquePtr<const PackageChunkTable> m_Chunks;
    };

    /** @brief 所有する Blob からパッケージの範囲を読み込む。 */
    class MemoryPackageSource final : public IPackageSource
    {
    public:
        explicit MemoryPackageSource(AssetBlob blob);
        [[nodiscard]] uint64_t GetSize() const noexcept override;
        [[nodiscard]] bool ReadRange(uint64_t offset, size_t size, uint8_t* dst) const override;

    private:
        AssetBlob m_Blob;
    };

    /** @brief 開いたファイルから位置を共有せずに範囲を読み込む。 */
    class FilePackageSource final : public IPackageSource
    {
    public:
        /** @brief 開けないときは空のポインタを返す。理由は AssetFileReader::DiagnoseOpenFailure で調べる。 */
        [[nodiscard]] static Container::TSharedPtr<FilePackageSource> Open(const Container::AnsiString& resolvedPath);

        ~FilePackageSource() override;
        FilePackageSource(const FilePackageSource&) = delete;
        FilePackageSource& operator=(const FilePackageSource&) = delete;

        [[nodiscard]] uint64_t GetSize() const noexcept override;
        /** @brief 開いた時点の最終更新時刻を Windows FILETIME の 100 ナノ秒単位で返す。 */
        [[nodiscard]] uint64_t GetLastWriteTime() const noexcept;
        [[nodiscard]] bool ReadRange(uint64_t offset, size_t size, uint8_t* dst) const override;

    private:
        FilePackageSource(void* handle, uint64_t size, uint64_t lastWriteTime) noexcept;

        void* m_Handle;
        uint64_t m_Size;
        uint64_t m_LastWriteTime;
    };

    /**
     * @brief 開いたファイルを最近使った順に保持するスレッド安全なキャッシュ。
     * ファイルの更新を検出した呼び出し側は Invalidate を呼ぶ。容量 0 では保持しない。
     */
    class FilePackageSourceCache
    {
    public:
        explicit FilePackageSourceCache(size_t capacity = 16);
        /** @brief 取得できないときは空のポインタを返す。理由は AssetFileReader::DiagnoseOpenFailure で調べる。 */
        [[nodiscard]] Container::TSharedPtr<FilePackageSource> Acquire(const Container::AnsiString& resolvedPath);
        void Invalidate(const Container::AnsiString& resolvedPath);
        void Clear();

    private:
        struct Entry
        {
            Container::AnsiString Path;
            Container::TSharedPtr<FilePackageSource> Source;
        };

        size_t m_Capacity;
        Thread::Mutex m_Mutex;
        Container::VariableArray<Entry> m_Entries;
    };
} // namespace NorvesLib::Core::Asset
