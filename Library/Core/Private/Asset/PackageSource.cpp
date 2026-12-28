#include "Asset/PackageSource.h"
#include "PackageChunks.h"
#include "Platform/PlatformFile.h"
#include <algorithm>
#include <cstring>
#include <limits>
#include <utility>
#include <Windows.h>

namespace NorvesLib::Core::Asset
{
    namespace
    {
        class ScopedHandle
        {
        public:
            explicit ScopedHandle(HANDLE handle) noexcept : m_Handle(handle) {}
            ~ScopedHandle()
            {
                if (m_Handle != nullptr && m_Handle != INVALID_HANDLE_VALUE)
                {
                    CloseHandle(m_Handle);
                }
            }
            ScopedHandle(const ScopedHandle&) = delete;
            ScopedHandle& operator=(const ScopedHandle&) = delete;
            [[nodiscard]] HANDLE Get() const noexcept { return m_Handle; }
            void Release() noexcept { m_Handle = nullptr; }

        private:
            HANDLE m_Handle;
        };
    } // namespace

    PackageEntrySource::PackageEntrySource(Container::TSharedPtr<const IPackageSource> package,
                                            const AssetPackageEntryLocation& location,
                                            Container::TUniquePtr<const PackageChunkTable> chunks) noexcept
        : m_Package(std::move(package)), m_DataOffset(location.DataOffset), m_Size(location.UncompressedSize),
          m_Chunks(std::move(chunks)) {}

    PackageEntrySource::~PackageEntrySource() = default;

    Container::TSharedPtr<PackageEntrySource> PackageEntrySource::Open(
        Container::TSharedPtr<const IPackageSource> package, const AssetPackageEntryLocation& location)
    {
        if (!package || !IsValidPackageEntrySize(AssetPackageFormatV1::VersionMinorCompressed, location.Compression,
                                                 location.StoredSize, location.UncompressedSize))
        {
            return {};
        }
        const uint64_t packageSize = package->GetSize();
        if (location.DataOffset > packageSize || location.StoredSize > packageSize - location.DataOffset)
        {
            return {};
        }

        try
        {
            Container::TUniquePtr<PackageChunkTable> chunks;
            if (location.Compression == AssetPackageCompression::Zstd)
            {
                using AssetPackageZstdFormat::TableHeaderSize;
                uint8_t header[TableHeaderSize];
                if (!package->ReadRange(location.DataOffset, TableHeaderSize, header))
                {
                    return {};
                }
                const size_t tableSize = PackageChunkTable::GetRequiredSize(header, location);
                if (tableSize == 0)
                {
                    return {};
                }

                Container::TUniquePtr<uint8_t[]> table(new uint8_t[tableSize]);
                std::memcpy(table.get(), header, TableHeaderSize);
                if (tableSize > TableHeaderSize &&
                    !package->ReadRange(location.DataOffset + TableHeaderSize, tableSize - TableHeaderSize,
                                        table.get() + TableHeaderSize))
                {
                    return {};
                }
                chunks = PackageChunkTable::Parse({table.get(), tableSize}, location);
                if (!chunks)
                {
                    return {};
                }
            }

            Container::TUniquePtr<PackageEntrySource> owned(
                new PackageEntrySource(std::move(package), location, std::move(chunks)));
            return Container::TSharedPtr<PackageEntrySource>(std::move(owned));
        }
        catch (...)
        {
            return {};
        }
    }

    uint64_t PackageEntrySource::GetSize() const noexcept
    {
        return m_Size;
    }

    bool PackageEntrySource::ReadRange(uint64_t offset, size_t size, uint8_t* dst) const
    {
        if (offset > m_Size || size > m_Size - offset || (size != 0 && dst == nullptr))
        {
            return false;
        }
        if (size == 0)
        {
            return true;
        }

        try
        {
            if (!m_Chunks)
            {
                return m_Package->ReadRange(m_DataOffset + offset, size, dst);
            }

            PackageChunkTable::Range range;
            if (!m_Chunks->GetRange(offset, size, range))
            {
                return false;
            }
            Container::TUniquePtr<uint8_t[]> frames(new uint8_t[range.StoredSize]);
            return m_Package->ReadRange(m_DataOffset + range.StoredOffset, range.StoredSize, frames.get()) &&
                   m_Chunks->Decompress(offset, size, {frames.get(), range.StoredSize}, dst);
        }
        catch (...)
        {
            return false;
        }
    }

    MemoryPackageSource::MemoryPackageSource(AssetBlob blob) : m_Blob(std::move(blob)) {}

    uint64_t MemoryPackageSource::GetSize() const noexcept
    {
        return static_cast<uint64_t>(m_Blob.GetSize());
    }

    bool MemoryPackageSource::ReadRange(uint64_t offset, size_t size, uint8_t* dst) const
    {
        const uint64_t sourceSize = GetSize();
        if (!m_Blob.IsValid() || offset > sourceSize || static_cast<uint64_t>(size) > sourceSize - offset ||
            (size != 0 && dst == nullptr))
        {
            return false;
        }
        if (size != 0)
        {
            std::memcpy(dst, m_Blob.GetData() + static_cast<size_t>(offset), size);
        }
        return true;
    }

    FilePackageSource::FilePackageSource(void* handle, uint64_t size, uint64_t lastWriteTime) noexcept
        : m_Handle(handle), m_Size(size), m_LastWriteTime(lastWriteTime) {}

    FilePackageSource::~FilePackageSource()
    {
        CloseHandle(m_Handle);
    }

    Container::TSharedPtr<FilePackageSource> FilePackageSource::Open(
        const Container::AnsiString& resolvedPath)
    {
        Container::WideString nativePath;
        if (Platform::ToNativePath(resolvedPath, nativePath) != ERROR_SUCCESS)
        {
            return {};
        }

        ScopedHandle handle(CreateFileW(nativePath.c_str(), GENERIC_READ,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr));
        if (handle.Get() == INVALID_HANDLE_VALUE)
        {
            return {};
        }

        BY_HANDLE_FILE_INFORMATION information{};
        if (!GetFileInformationByHandle(handle.Get(), &information))
        {
            return {};
        }
        const uint64_t size = (static_cast<uint64_t>(information.nFileSizeHigh) << 32) | information.nFileSizeLow;
        const uint64_t lastWriteTime = (static_cast<uint64_t>(information.ftLastWriteTime.dwHighDateTime) << 32) |
                                       information.ftLastWriteTime.dwLowDateTime;
        Container::TUniquePtr<FilePackageSource> owned(new FilePackageSource(handle.Get(), size, lastWriteTime));
        handle.Release();
        return Container::TSharedPtr<FilePackageSource>(std::move(owned));
    }

    uint64_t FilePackageSource::GetSize() const noexcept
    {
        return m_Size;
    }

    uint64_t FilePackageSource::GetLastWriteTime() const noexcept
    {
        return m_LastWriteTime;
    }

    bool FilePackageSource::ReadRange(uint64_t offset, size_t size, uint8_t* dst) const
    {
        if (offset > m_Size || static_cast<uint64_t>(size) > m_Size - offset || (size != 0 && dst == nullptr))
        {
            return false;
        }
        if (size == 0)
        {
            return true;
        }

        ScopedHandle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
        if (event.Get() == nullptr)
        {
            return false;
        }
        size_t totalRead = 0;
        while (totalRead < size)
        {
            if (!ResetEvent(event.Get()))
            {
                return false;
            }
            const uint64_t position = offset + static_cast<uint64_t>(totalRead);
            OVERLAPPED overlapped{};
            overlapped.Offset = static_cast<DWORD>(position);
            overlapped.OffsetHigh = static_cast<DWORD>(position >> 32);
            overlapped.hEvent = event.Get();
            const DWORD chunkSize = static_cast<DWORD>((std::min)(size - totalRead,
                                                                  static_cast<size_t>((std::numeric_limits<DWORD>::max)())));
            if (!ReadFile(m_Handle, dst + totalRead, chunkSize, nullptr, &overlapped) && GetLastError() != ERROR_IO_PENDING)
            {
                return false;
            }
            DWORD bytesRead = 0;
            if (!GetOverlappedResult(m_Handle, &overlapped, &bytesRead, TRUE) || bytesRead == 0)
            {
                return false;
            }
            totalRead += bytesRead;
        }
        return true;
    }

    FilePackageSourceCache::FilePackageSourceCache(size_t capacity) : m_Capacity(capacity) {}

    Container::TSharedPtr<FilePackageSource> FilePackageSourceCache::Acquire(
        const Container::AnsiString& resolvedPath)
    {
        Thread::ScopedLock lock(m_Mutex);
        for (size_t index = 0; index < m_Entries.size(); ++index)
        {
            if (m_Entries[index].Path == resolvedPath)
            {
                auto source = m_Entries[index].Source;
                std::rotate(m_Entries.begin() + index, m_Entries.begin() + index + 1, m_Entries.end());
                return source;
            }
        }

        auto source = FilePackageSource::Open(resolvedPath);
        if (source && m_Capacity != 0)
        {
            m_Entries.push_back({resolvedPath, source});
            if (m_Entries.size() > m_Capacity)
            {
                m_Entries.erase(m_Entries.begin());
            }
        }
        return source;
    }

    void FilePackageSourceCache::Invalidate(const Container::AnsiString& resolvedPath)
    {
        Thread::ScopedLock lock(m_Mutex);
        for (auto entry = m_Entries.begin(); entry != m_Entries.end(); ++entry)
        {
            if (entry->Path == resolvedPath)
            {
                m_Entries.erase(entry);
                return;
            }
        }
    }

    void FilePackageSourceCache::Clear()
    {
        Thread::ScopedLock lock(m_Mutex);
        m_Entries.clear();
    }
} // namespace NorvesLib::Core::Asset
