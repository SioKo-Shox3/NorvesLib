#include "Asset/PackageSource.h"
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

        bool ConvertUtf8Path(const Container::AnsiString& path, Container::VariableArray<wchar_t>& out)
        {
            if (path.empty() || path.size() > static_cast<size_t>((std::numeric_limits<int>::max)()) ||
                std::memchr(path.data(), '\0', path.size()) != nullptr)
            {
                return false;
            }

            const int inputSize = static_cast<int>(path.size());
            const int wideSize = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), inputSize, nullptr, 0);
            if (wideSize <= 0)
            {
                return false;
            }
            out.resize(static_cast<size_t>(wideSize) + 1);
            if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), inputSize, out.data(), wideSize) != wideSize)
            {
                return false;
            }
            out[wideSize] = L'\0';
            return true;
        }
    } // namespace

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
        const Container::AnsiString& resolvedPath, PackageSourceOpenStatus& outStatus)
    {
        outStatus = PackageSourceOpenStatus::OpenFailed;
        Container::VariableArray<wchar_t> widePath;
        if (!ConvertUtf8Path(resolvedPath, widePath))
        {
            return {};
        }

        ScopedHandle handle(CreateFileW(widePath.data(), GENERIC_READ,
                                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED, nullptr));
        if (handle.Get() == INVALID_HANDLE_VALUE)
        {
            const DWORD error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
            {
                outStatus = PackageSourceOpenStatus::FileNotFound;
            }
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
        Container::TSharedPtr<FilePackageSource> result(std::move(owned));
        outStatus = PackageSourceOpenStatus::Success;
        return result;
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
        const Container::AnsiString& resolvedPath, PackageSourceOpenStatus* outStatus)
    {
        Thread::ScopedLock lock(m_Mutex);
        for (size_t index = 0; index < m_Entries.size(); ++index)
        {
            if (m_Entries[index].Path == resolvedPath)
            {
                auto source = m_Entries[index].Source;
                std::rotate(m_Entries.begin() + index, m_Entries.begin() + index + 1, m_Entries.end());
                if (outStatus != nullptr)
                {
                    *outStatus = PackageSourceOpenStatus::Success;
                }
                return source;
            }
        }

        PackageSourceOpenStatus status;
        auto source = FilePackageSource::Open(resolvedPath, status);
        if (outStatus != nullptr)
        {
            *outStatus = status;
        }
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
