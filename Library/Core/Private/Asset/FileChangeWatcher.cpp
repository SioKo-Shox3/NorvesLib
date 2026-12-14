// ファイルの更新を検出し、書き込みが落ち着いた時点で内容の差を通知する。
#include "Asset/FileChangeWatcher.h"

#include <cmath>
#if NORVES_ENABLE_STATS && defined(_WIN32)
#include <algorithm>
#include <climits>
#include <filesystem>
#include <utility>
#include <Windows.h>
#endif

namespace NorvesLib::Core::Asset
{
    void ContentHasher::Update(const void* data, size_t size) noexcept
    {
        const auto* bytes = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; ++i)
        {
            m_Value ^= bytes[i];
            m_Value *= 1099511628211ull;
        }
    }

    uint64_t ComputeContentHash(Container::Span<const uint8_t> bytes) noexcept
    {
        ContentHasher hasher;
        hasher.Update(bytes.data(), bytes.size());
        return hasher.GetValue();
    }

    void PollIntervalTimer::Reset() noexcept
    {
        m_Elapsed = 0;
        m_bFirst = true;
    }

    bool PollIntervalTimer::IsDue(double elapsedSeconds, double interval) noexcept
    {
        const bool bDue = m_bFirst || elapsedSeconds >= interval || m_Elapsed + elapsedSeconds >= interval;
        // 初回の経過時間は捨てる。以後は大きな経過時間でも余りだけを足す。
        m_Elapsed = m_bFirst ? 0 : std::fmod(m_Elapsed + std::fmod(elapsedSeconds, interval), interval);
        m_bFirst = false;
        return bDue;
    }

#if NORVES_ENABLE_STATS && defined(_WIN32)
    namespace
    {
        namespace fs = std::filesystem;

        Container::WideString ToWide(Container::AnsiStringView path)
        {
            if (path.empty() || path.size() > INT_MAX || path.find('\0') != Container::AnsiStringView::npos)
            {
                return {};
            }
            const int size = static_cast<int>(path.size());
            const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), size, nullptr, 0);
            Container::WideString wide(count, L'\0');
            if (!count || MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.data(), size, wide.begin(), count) != count)
            {
                return {};
            }
            return wide;
        }

        Container::AnsiString ToPath(const wchar_t* wide)
        {
            const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, nullptr, 0, nullptr, nullptr);
            if (count <= 1)
            {
                return {};
            }
            Container::AnsiString path(count, '\0');
            if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, path.begin(), count, nullptr, nullptr) != count)
            {
                return {};
            }
            path.pop_back();
            std::replace(path.begin(), path.end(), '\\', '/');
            return path;
        }

        // 表示用のパスは保ち、重複判定だけで相対・絶対パスや大文字小文字の違いを吸収する。
        Container::AnsiString PathKey(const fs::path& path)
        {
            std::error_code error;
            const auto absolute = fs::absolute(path, error).lexically_normal();
            if (error || absolute.empty())
            {
                return {};
            }
            Container::WideString key(absolute.c_str());
            CharUpperBuffW(key.begin(), static_cast<DWORD>(key.size()));
            return ToPath(key.c_str());
        }

        bool MatchesExtension(const fs::path& path, const Container::VariableArray<Container::AnsiString>& extensions)
        {
            if (extensions.empty())
            {
                return true;
            }
            const auto suffix = path.extension();
            for (const auto& extension : extensions)
            {
                const auto wide = ToWide(extension);
                if (CompareStringOrdinal(suffix.c_str(), -1, wide.c_str(), -1, TRUE) == CSTR_EQUAL)
                {
                    return true;
                }
            }
            return false;
        }

        bool HashContents(HANDLE handle, uint64_t size, uint64_t& outHash)
        {
            ContentHasher hasher;
            uint8_t buffer[64 * 1024];
            uint64_t remaining = size;
            while (remaining != 0)
            {
                const DWORD count = static_cast<DWORD>(std::min<uint64_t>(remaining, sizeof(buffer)));
                DWORD read = 0;
                if (!ReadFile(handle, buffer, count, &read, nullptr) || read == 0)
                {
                    return false;
                }
                hasher.Update(buffer, read);
                remaining -= read;
            }
            outHash = hasher.GetValue();
            return true;
        }
    } // 無名の名前空間

    bool FileChangeWatcher::IsEnabled() noexcept
    {
        return true;
    }

    bool FileChangeWatcher::AddFile(Container::AnsiStringView path)
    {
        const auto wide = ToWide(path);
        auto key = PathKey(wide.c_str());
        if (wide.empty() || key.empty())
        {
            return false;
        }
        const auto pos = std::lower_bound(m_Files.begin(), m_Files.end(), key,
            [](const File& file, const auto& value) { return file.Key < value; });
        if (pos != m_Files.end() && pos->Key == key)
        {
            pos->bExplicit = true;
            return true;
        }
        File file;
        file.Path = ToPath(wide.c_str());
        file.Key = std::move(key);
        file.bExplicit = true;
        m_Files.insert(pos, std::move(file));
        return true;
    }

    bool FileChangeWatcher::AddDirectory(Container::AnsiStringView directory,
                                         Container::Span<const Container::AnsiStringView> extensions,
                                         bool bRecursive)
    {
        Directory entry;
        entry.Path = ToPath(ToWide(directory).c_str());
        if (entry.Path.empty())
        {
            return false;
        }
        for (const auto extension : extensions)
        {
            if (extension.size() < 2 || extension[0] != '.' || ToWide(extension).empty())
            {
                return false;
            }
            entry.Extensions.emplace_back(extension);
        }
        entry.bRecursive = bRecursive;
        m_Directories.push_back(std::move(entry));
        return true;
    }

    void FileChangeWatcher::Clear()
    {
        m_Directories.clear();
        m_Files.clear();
        m_Timer.Reset();
    }

    void FileChangeWatcher::SetPollInterval(double seconds)
    {
        if (std::isfinite(seconds) && seconds > 0)
        {
            m_Interval = seconds;
        }
    }

    void FileChangeWatcher::DiscoverFiles()
    {
        // 既知の範囲は整列済み。新しいパスは末尾に集め、列挙後にまとめて重複を除く。
        const auto known = m_Files.size();
        for (auto& directory : m_Directories)
        {
            std::error_code error;
            const auto root = ToWide(directory.Path);
            fs::recursive_directory_iterator it(root.c_str(), fs::directory_options::skip_permission_denied, error);
            const fs::recursive_directory_iterator end;
            for (; !error && it != end; it.increment(error))
            {
                if (!directory.bRecursive)
                {
                    it.disable_recursion_pending();
                }
                std::error_code statusError;
                if (!it->is_regular_file(statusError) || !MatchesExtension(it->path(), directory.Extensions))
                {
                    continue;
                }
                auto key = PathKey(it->path());
                const auto last = m_Files.begin() + known;
                const auto pos = std::lower_bound(m_Files.begin(), last, key,
                    [](const File& file, const auto& value) { return file.Key < value; });
                if (key.empty() || (pos != last && pos->Key == key))
                {
                    continue;
                }
                File file;
                file.Path = ToPath(it->path().c_str());
                file.Key = std::move(key);
                file.bNeedsBaseline = directory.bFirst;
                m_Files.push_back(std::move(file));
            }
            directory.bFirst = false;
        }
        if (m_Files.size() == known)
        {
            return;
        }

        // 後から登録したディレクトリが重なる場合は、以前からの監視を優先する。
        std::sort(m_Files.begin(), m_Files.end(), [](const File& a, const File& b)
        {
            return a.Key == b.Key ? a.bNeedsBaseline < b.bNeedsBaseline : a.Key < b.Key;
        });
        m_Files.erase(std::unique(m_Files.begin(), m_Files.end(),
            [](const File& a, const File& b) { return a.Key == b.Key; }), m_Files.end());
    }

    bool FileChangeWatcher::ReadHandleMetadata(void* handle, Observation& out)
    {
        BY_HANDLE_FILE_INFORMATION data{};
        if (!GetFileInformationByHandle(handle, &data))
        {
            return false;
        }
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        {
            out = {};
            return true;
        }
        FILE_BASIC_INFO basic{};
        if (!GetFileInformationByHandleEx(handle, FileBasicInfo, &basic, sizeof(basic)))
        {
            return false;
        }
        out.bExists = true;
        out.Size = (static_cast<uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
        out.WriteTime = static_cast<uint64_t>(basic.LastWriteTime.QuadPart);
        out.ChangeTime = static_cast<uint64_t>(basic.ChangeTime.QuadPart);
        out.VolumeSerialNumber = data.dwVolumeSerialNumber;
        out.FileIndex = (static_cast<uint64_t>(data.nFileIndexHigh) << 32) | data.nFileIndexLow;
        return true;
    }

    bool FileChangeWatcher::ReadMetadata(const wchar_t* path, Observation& out)
    {
        const HANDLE handle = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                          nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
        {
            // アクセス拒否や共有違反を削除として数えない。
            const DWORD error = GetLastError();
            out = {};
            return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
        }
        const bool bSuccess = ReadHandleMetadata(handle, out);
        CloseHandle(handle);
        return bSuccess;
    }

    bool FileChangeWatcher::ReadHash(const wchar_t* path, Observation& out)
    {
        // 書き込みの共有を許さない間はエディタの保存が失敗しうるため、読み終えたらすぐ閉じる。
        const HANDLE handle = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                          nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
        {
            return false;
        }
        Observation snapshot;
        const bool bSuccess = ReadHandleMetadata(handle, snapshot) && snapshot.bExists &&
                              HashContents(handle, snapshot.Size, snapshot.Hash);
        CloseHandle(handle);

        // 読み取り中に同じパスのファイルが置き換わっていないか確かめる。
        Observation after;
        if (!bSuccess || !ReadMetadata(path, after) || !snapshot.SameMetadata(after))
        {
            return false;
        }
        out = snapshot;
        return true;
    }

    bool FileChangeWatcher::Observation::SameMetadata(const Observation& other) const noexcept
    {
        return bExists == other.bExists && Size == other.Size && WriteTime == other.WriteTime &&
               ChangeTime == other.ChangeTime && VolumeSerialNumber == other.VolumeSerialNumber &&
               FileIndex == other.FileIndex;
    }

    bool FileChangeWatcher::Observation::SameContent(const Observation& other) const noexcept
    {
        return bExists == other.bExists && Size == other.Size && Hash == other.Hash;
    }

    void FileChangeWatcher::Observe(File& file, Container::VariableArray<FileChangeEvent>& outEvents)
    {
        const auto path = ToWide(file.Path);
        Observation current;
        const auto& confirmed = file.Confirmed;
        if (!ReadMetadata(path.c_str(), current))
        {
            file.bWaiting = true;
            file.Consecutive = 0;
            return;
        }
        if (!file.bNeedsBaseline && !file.bWaiting && current.SameMetadata(confirmed))
        {
            return;
        }

        if (current.bExists && !ReadHash(path.c_str(), current))
        {
            // 書き込み中や読み取り中の置き換えは連続回数に含めず、次回も内容を読む。
            file.bWaiting = true;
            file.Consecutive = 0;
            return;
        }
        if (!file.bNeedsBaseline)
        {
            file.Consecutive = current.SameContent(file.Pending) ? file.Consecutive + 1 : 1;
            if (file.Consecutive < StablePollCount)
            {
                file.Pending = current;
                file.bWaiting = true;
                return;
            }
            if (!current.SameContent(confirmed))
            {
                const auto kind = !current.bExists ? FileChangeKind::Removed :
                                  !confirmed.bExists ? FileChangeKind::Added : FileChangeKind::Modified;
                outEvents.push_back({file.Path, kind});
            }
        }
        // 同じ内容への書き直しや置き換えでも、時刻とファイル ID は更新する。
        file.Confirmed = current;
        file.bNeedsBaseline = false;
        file.bWaiting = false;
        file.Consecutive = 0;
    }

    size_t FileChangeWatcher::Poll(double elapsedSeconds, Container::VariableArray<FileChangeEvent>& outEvents)
    {
        if (!std::isfinite(elapsedSeconds) || elapsedSeconds < 0 || !m_Timer.IsDue(elapsedSeconds, m_Interval))
        {
            return 0;
        }
        const size_t before = outEvents.size();
        DiscoverFiles();
        // 列挙漏れだけでは削除と判断せず、既知のパスを個別に確認する。
        for (auto& file : m_Files)
        {
            Observe(file, outEvents);
        }
        // ディレクトリ内の一時ファイルは、削除が確定したら再発見まで保持しない。
        m_Files.erase(std::remove_if(m_Files.begin(), m_Files.end(), [](const File& file)
        {
            return !file.bExplicit && !file.bWaiting && !file.Confirmed.bExists;
        }), m_Files.end());
        return outEvents.size() - before;
    }

    SettledFileContent FileChangeWatcher::QuerySettledContent(Container::AnsiStringView path) const
    {
        const auto wide = ToWide(path);
        const auto key = PathKey(wide.c_str());
        if (wide.empty() || key.empty())
        {
            return {};
        }
        const auto pos = std::lower_bound(m_Files.begin(), m_Files.end(), key,
            [](const File& file, const auto& value) { return file.Key < value; });
        if (pos == m_Files.end() || pos->Key != key)
        {
            return {};
        }
        if (pos->bWaiting)
        {
            return {FileSettleState::Waiting};
        }
        if (pos->bNeedsBaseline)
        {
            return {};
        }
        return {FileSettleState::Settled, pos->Confirmed.bExists, pos->Confirmed.Hash};
    }
#else
    bool FileChangeWatcher::IsEnabled() noexcept
    {
        return false;
    }

    bool FileChangeWatcher::AddFile(Container::AnsiStringView)
    {
        return false;
    }

    bool FileChangeWatcher::AddDirectory(Container::AnsiStringView, Container::Span<const Container::AnsiStringView>, bool)
    {
        return false;
    }

    void FileChangeWatcher::Clear() {}
    void FileChangeWatcher::SetPollInterval(double) {}

    size_t FileChangeWatcher::Poll(double, Container::VariableArray<FileChangeEvent>&)
    {
        return 0;
    }

    SettledFileContent FileChangeWatcher::QuerySettledContent(Container::AnsiStringView) const
    {
        return {};
    }
#endif
} // 名前空間 NorvesLib::Core::Asset
