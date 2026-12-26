// 派生データの鍵と内容を検査し、種別ごとにディスク上の世代数を管理する。
#include "Asset/DerivedDataCache.h"
#include "Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT
#include "Debug/Stats.h"
#include "Logging/LogMacros.h"
#include "Platform/PlatformFile.h"
#include "Platform/PlatformProcess.h"
#include "Platform/PlatformString.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <exception>
#include <Windows.h>
#endif

namespace NorvesLib::Core::Asset
{
    using Container::Span;
    using Container::String;
    using Container::VariableArray;

#if NORVES_BUILD_DEVELOPMENT
    namespace
    {
        // マジック、鍵の長さ、鍵の全文、データの長さ、データのハッシュ、データの順。
        // 鍵の前後にある数値はすべてリトルエンディアンの 64 ビット整数。
        constexpr uint8_t Magic[] = {'N', 'V', 'D', 'D', 'C', '0', '0', '1'};
        constexpr size_t KeyOffset = sizeof(Magic) + sizeof(uint64_t);
        constexpr size_t FixedHeaderSize = KeyOffset + 2 * sizeof(uint64_t);

        // 壊れて巨大になったファイルをメモリ確保前に見分けるため、見出しと鍵を含む全体を 2 GiB に制限する。
        constexpr size_t MaxFileBytes = size_t{2} * 1024 * 1024 * 1024;
        constexpr size_t SuffixSize = sizeof("-0000000000000000.ddc") - 1;

        String DefaultDirectory()
        {
            String directory;
            const DWORD required = GetEnvironmentVariableW(L"NORVES_DDC_DIR", nullptr, 0);
            if (required != 0)
            {
                VariableArray<wchar_t> buffer(required);
                const DWORD length = GetEnvironmentVariableW(L"NORVES_DDC_DIR", buffer.data(), required);
                if (length > 0 && length < required)
                {
                    Platform::WideToUtf8(buffer.data(), length, directory);
                }
            }
            if (Platform::IsAbsolutePath(directory))
            {
                return directory;
            }
            const String base = Platform::GetExecutableDirectory();
            if (base.empty())
            {
                return {};
            }
            return Platform::JoinPath(base, directory.empty() ? String("DerivedData") : directory);
        }

        bool IsValidKind(const String& kind)
        {
            for (const char c : kind)
            {
                if (!(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9') && c != '_')
                {
                    return false;
                }
            }
            return !kind.empty();
        }

        VariableArray<uint8_t> EncodeKey(const DerivedDataKey& key)
        {
            // 種別と版に区切り文字は入らない。指紋だけはバイト数を先に記し、構成は末尾まで使う。
            char length[32];
            char version[16];
            const int lengthSize = std::snprintf(length, sizeof(length), ":%zu:", key.Fingerprint.size());
            const int versionSize = std::snprintf(version, sizeof(version), ":%u:", key.AlgorithmVersion);
            VariableArray<uint8_t> text;
            text.insert(text.end(), key.Kind.begin(), key.Kind.end());
            text.insert(text.end(), length, length + lengthSize);
            text.insert(text.end(), key.Fingerprint.data(), key.Fingerprint.data() + key.Fingerprint.size());
            text.insert(text.end(), version, version + versionSize);
            text.insert(text.end(), key.BuildConfiguration.data(), key.BuildConfiguration.data() + key.BuildConfiguration.size());
            return text;
        }

        uint64_t Fnv1a64(Span<const uint8_t> bytes)
        {
            uint64_t hash = 14695981039346656037ull;
            for (const uint8_t byte : bytes)
            {
                hash = (hash ^ byte) * 1099511628211ull;
            }
            return hash;
        }

        String EntryName(const String& kind, Span<const uint8_t> text)
        {
            char suffix[SuffixSize + 1];
            std::snprintf(suffix, sizeof(suffix), "-%016llx.ddc", static_cast<unsigned long long>(Fnv1a64(text)));
            return kind + suffix;
        }

        void AppendLe64(VariableArray<uint8_t>& file, uint64_t value)
        {
            for (unsigned shift = 0; shift < 64; shift += 8)
            {
                file.push_back(static_cast<uint8_t>(value >> shift));
            }
        }

        uint64_t ReadLe64(const uint8_t* bytes)
        {
            uint64_t value = 0;
            for (unsigned i = 0; i < sizeof(value); ++i)
            {
                value |= static_cast<uint64_t>(bytes[i]) << (8 * i);
            }
            return value;
        }

        void WarnCacheException(const char* operation, const String& kind)
        try
        {
            NORVES_LOG_WARNING("DerivedDataCache", "派生データの%s中に例外が発生しました kind=%s", operation, kind.c_str());
        }
        catch (const std::exception&)
        {
            // 警告の出力にもメモリが必要なため、ここでの例外も呼び出し元に渡さない。
        }

        bool CheckOperation(const Platform::FileOperationResult& result, const String& path)
        {
            if (!result.bSuccess)
            {
                NORVES_LOG_WARNING("DerivedDataCache", "「%s」%s error=%u",
                    path.c_str(), result.Message.c_str(), result.NativeError);
            }
            return result.bSuccess;
        }

        bool IsGeneration(const String& name, const String& kind)
        {
            // 同じディレクトリにある利用者のファイルを消さないよう、名前全体を照合する。
            if (name.size() != kind.size() + SuffixSize || std::memcmp(name.data(), kind.data(), kind.size()) != 0 ||
                name[kind.size()] != '-' || std::memcmp(name.data() + name.size() - 4, ".ddc", 4) != 0)
            {
                return false;
            }
            for (size_t i = kind.size() + 1; i < name.size() - 4; ++i)
            {
                const char c = name[i];
                if (!(c >= '0' && c <= '9') && !(c >= 'a' && c <= 'f'))
                {
                    return false;
                }
            }
            return true;
        }

        bool PruneGenerations(const DerivedDataCacheSettings& settings, const String& kind, const String& current)
        {
            VariableArray<Platform::DirectoryFile> files;
            if (!CheckOperation(Platform::EnumerateFiles(settings.Directory, files), settings.Directory))
            {
                return false;
            }
            files.erase(std::remove_if(files.begin(), files.end(), [&](const auto& file)
            {
                return file.Name == current || !IsGeneration(file.Name, kind);
            }), files.end());

            // 今回の保存分を先に 1 件確保し、時刻が同じでも削除の候補に入れない。
            const size_t keep = settings.MaxGenerationsPerKind - 1;
            if (files.size() <= keep)
            {
                return true;
            }
            std::sort(files.begin(), files.end(), [](const auto& a, const auto& b)
            {
                return a.Info.LastWriteTime < b.Info.LastWriteTime;
            });
            for (size_t i = 0; i < files.size() - keep; ++i)
            {
                const String path = Platform::JoinPath(settings.Directory, files[i].Name);
                if (!CheckOperation(Platform::DeleteFileIfExists(path), path))
                {
                    return false;
                }
            }
            return true;
        }
    } // namespace
#endif

    DerivedDataCache::DerivedDataCache()
    {
#if NORVES_BUILD_DEVELOPMENT
        m_Settings.Directory = DefaultDirectory();
#endif
    }

    void DerivedDataCache::ApplySettings(const DerivedDataCacheSettings& settings)
    {
        Thread::ScopedLock lock(m_Mutex);
        m_Settings = settings;
        if (m_Settings.MaxGenerationsPerKind == 0)
        {
            m_Settings.MaxGenerationsPerKind = 1;
        }
#if NORVES_BUILD_DEVELOPMENT
        if (m_Settings.Directory.empty())
        {
            m_Settings.Directory = DefaultDirectory();
        }
#endif
    }

    DerivedDataCacheSettings DerivedDataCache::GetSettings() const
    {
        Thread::ScopedLock lock(m_Mutex);
        return m_Settings;
    }

#if NORVES_BUILD_DEVELOPMENT
    bool DerivedDataCache::IsEnabled() const
    {
        Thread::ScopedLock lock(m_Mutex);
        return !m_Settings.Directory.empty();
    }

    bool DerivedDataCache::TryRead(const DerivedDataKey& key, VariableArray<uint8_t>& outBytes)
    try
    {
        Thread::ScopedLock lock(m_Mutex);
        if (m_Settings.Directory.empty() || !IsValidKind(key.Kind))
        {
            return false;
        }
        const auto text = EncodeKey(key);
        const String path = Platform::JoinPath(m_Settings.Directory, EntryName(key.Kind, text));
        const auto discard = [&](const char* reason)
        {
            NORVES_LOG_WARNING("DerivedDataCache", "派生データ「%s」を破棄します。%s", path.c_str(), reason);
            CheckOperation(Platform::DeleteFileIfExists(path), path);
            return false;
        };

        VariableArray<uint8_t> file;
        const auto result = Platform::ReadFileBytes(path, file, MaxFileBytes);
        if (result.Kind == Platform::FileErrorKind::TooLarge)
        {
            return discard("ファイルの大きさが上限の 2 GiB を超えています");
        }
        if (result.Kind == Platform::FileErrorKind::NotFound || !CheckOperation(result, path))
        {
            return false;
        }
        if (file.size() < FixedHeaderSize)
        {
            return discard("見出しが途中で切れています");
        }
        if (std::memcmp(file.data(), Magic, sizeof(Magic)) != 0)
        {
            return discard("マジックが一致しません");
        }
        // ファイルに書かれた長さ同士を足さず、実際に読めた残りのバイト数と照合する。
        if (ReadLe64(file.data() + sizeof(Magic)) != text.size() || text.size() > file.size() - FixedHeaderSize)
        {
            return discard("鍵の長さが一致しません");
        }
        if (std::memcmp(file.data() + KeyOffset, text.data(), text.size()) != 0)
        {
            return discard("鍵の内容が一致しません");
        }
        const uint8_t* metadata = file.data() + KeyOffset + text.size();
        const size_t size = file.size() - FixedHeaderSize - text.size();
        if (ReadLe64(metadata) != size)
        {
            return discard("データの長さとファイルの大きさが一致しません");
        }
        const uint8_t* payload = metadata + 2 * sizeof(uint64_t);
        if (ReadLe64(metadata + sizeof(uint64_t)) != Fnv1a64({payload, size}))
        {
            return discard("データのハッシュが一致しません");
        }
        // 大きなデータ用の配列をもう一つ確保せず、見出しだけを取り除く。
        std::memmove(file.data(), payload, size);
        file.resize(size);
        outBytes.swap(file);
        return true;
    }
    catch (const std::exception&)
    {
        WarnCacheException("読み込み", key.Kind);
        return false;
    }

    bool DerivedDataCache::Store(const DerivedDataKey& key, Span<const uint8_t> bytes)
    try
    {
        Thread::ScopedLock lock(m_Mutex);
        if (m_Settings.Directory.empty() || !IsValidKind(key.Kind))
        {
            NORVES_LOG_WARNING("DerivedDataCache", "派生データの保存先または種別が無効です");
            return false;
        }
        const int64_t start = Debug::FrameTimeline::NowTicks();
        const String& directory = m_Settings.Directory;
        const auto text = EncodeKey(key);
        if (text.size() > MaxFileBytes - FixedHeaderSize || bytes.size() > MaxFileBytes - FixedHeaderSize - text.size())
        {
            NORVES_LOG_WARNING("DerivedDataCache", "ファイルの大きさが上限の 2 GiB を超えるため、派生データを保存できません");
            return false;
        }
        if (!CheckOperation(Platform::CreateDirectories(directory), directory))
        {
            return false;
        }

        VariableArray<uint8_t> file;
        file.reserve(FixedHeaderSize + text.size() + bytes.size());
        file.insert(file.end(), Magic, Magic + sizeof(Magic));
        AppendLe64(file, text.size());
        file.insert(file.end(), text.begin(), text.end());
        AppendLe64(file, bytes.size());
        AppendLe64(file, Fnv1a64(bytes));
        if (!bytes.empty())
        {
            file.insert(file.end(), bytes.begin(), bytes.end());
        }

        const String name = EntryName(key.Kind, text);
        const String path = Platform::JoinPath(directory, name);
        if (!CheckOperation(Platform::WriteFileAtomic(path, file, false), path))
        {
            return false;
        }
        const double elapsedMs = 1000.0 * (Debug::FrameTimeline::NowTicks() - start) / Debug::FrameTimeline::TicksPerSecond();
        NORVES_LOG_INFO("DerivedDataCache", "派生データを保存しました kind=%s bytes=%zu ms=%.3f",
            key.Kind.c_str(), file.size(), elapsedMs);
        return PruneGenerations(m_Settings, key.Kind, name);
    }
    catch (const std::exception&)
    {
        WarnCacheException("保存", key.Kind);
        return false;
    }
#else
    bool DerivedDataCache::IsEnabled() const
    {
        return false;
    }

    bool DerivedDataCache::TryRead(const DerivedDataKey&, VariableArray<uint8_t>&)
    {
        return false;
    }

    bool DerivedDataCache::Store(const DerivedDataKey&, Span<const uint8_t>)
    {
        return false;
    }
#endif
} // namespace NorvesLib::Core::Asset
