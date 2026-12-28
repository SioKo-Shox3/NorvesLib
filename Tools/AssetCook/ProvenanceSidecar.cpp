#include "ProvenanceSidecar.h"
#include "AssetCookOutput.h"
#include "ImportCliOptions.h"
#include "NativeCookPath.h"
#include "FileStream/FileStream.h"
#include "Text/JsonDocument.h"
#include <algorithm>
#include <cstdio>
#include <utility>
#if defined(_WIN32)
#include <share.h>
#endif

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::Container::AnsiString;
        using Core::Container::AnsiStringView;
        using Core::Container::VariableArray;
        constexpr uint64_t MaximumProvenanceFileSize = 4 * 1024 * 1024;

        bool FileError(const std::filesystem::path& path, AnsiStringView reason, AnsiString& error)
        {
            if (!Detail::EncodeCookPathUtf8(path, error))
            {
                error = "パスを UTF-8 に変換できません";
            }
            error += ": ";
            error.append(reason.data(), reason.size());
            return false;
        }

        bool InputSize(const std::filesystem::path& path, uint64_t& size, AnsiString& error)
        {
            std::error_code ec;
            if (!std::filesystem::is_regular_file(path, ec))
            {
                return FileError(path, "通常のファイルとして参照できません。", error);
            }
            size = std::filesystem::file_size(path, ec);
            if (ec)
            {
                return FileError(path, "ファイルの大きさを取得できません。", error);
            }
            return true;
        }

        bool OpenInput(const std::filesystem::path& path, FileStream::FileStream& file, uint64_t& size, AnsiString& error)
        {
            if (!InputSize(path, size, error))
            {
                return false;
            }
            Core::Container::String utf8Path;
            if (!Core::Gltf::NativeSourcePathToUtf8(path, utf8Path) ||
                !file.Open(utf8Path, FileStream::FileMode::Read, FileStream::FileAccess::Read, FileStream::FileShare::ReadWrite))
            {
                return FileError(path, "ファイルを開けません。", error);
            }
            return true;
        }

        bool AtEnd(FileStream::FileStream& file)
        {
            uint8_t trailingByte = 0;
            return file.Read(&trailingByte, 1) == 0 && file.IsEOF();
        }

        bool ReadProvenanceFile(const std::filesystem::path& path, bool& present, VariableArray<uint8_t>& bytes,
                                AnsiString& error)
        {
            std::error_code ec;
            const auto link = std::filesystem::symlink_status(path, ec);
            if (link.type() == std::filesystem::file_type::not_found && ec.category() == std::system_category() &&
                Core::AssetImport::IsMissingWindowsSettingsFileError(static_cast<uint32_t>(ec.value())))
            {
                present = false;
                return true;
            }
            if (ec)
            {
                return FileError(path, "生成元の記録ファイルの状態を確認できません。", error);
            }

            FileStream::FileStream file;
            uint64_t size = 0;
            if (!OpenInput(path, file, size, error))
            {
                return false;
            }
            if (size > MaximumProvenanceFileSize)
            {
                return FileError(path, "生成元の記録ファイルが上限の 4 MiB を超えています。", error);
            }
            bytes.resize(static_cast<size_t>(size));
            if ((!bytes.empty() && file.Read(bytes.data(), bytes.size()) != bytes.size()) || !AtEnd(file))
            {
                return FileError(path, "生成元の記録ファイルを最後まで読めないか、読み取り中に大きさが変わりました。", error);
            }
            present = true;
            return true;
        }

        bool ReadSourceHash(const std::filesystem::path& source, std::ifstream& file, bool denyWrite,
                            uint64_t& hash, AnsiString& error)
        {
            uint64_t remaining = 0;
            if (!InputSize(source, remaining, error))
            {
                return false;
            }
#if defined(_WIN32)
            file.open(source.c_str(), std::ios::binary, denyWrite ? _SH_DENYWR : _SH_DENYNO);
#else
            (void)denyWrite;
            file.open(source, std::ios::binary);
#endif
            if (!file.is_open())
            {
                return FileError(source, "主ファイルを読み取り用に開けません。ほかの処理が書き込み中でないか確認してください。", error);
            }
            VariableArray<uint8_t> buffer(64 * 1024);
            hash = Core::Asset::AssetPackageFormatV1::Fnv1a64OffsetBasis;
            while (remaining != 0)
            {
                const size_t count = static_cast<size_t>(std::min<uint64_t>(remaining, buffer.size()));
                if (!file.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(count)))
                {
                    return FileError(source, "入力の主ファイルを最後まで読み取れません。", error);
                }
                for (size_t i = 0; i < count; ++i)
                {
                    hash ^= buffer[i];
                    hash *= Core::Asset::AssetPackageFormatV1::Fnv1a64Prime;
                }
                remaining -= count;
            }
            if (file.peek() != std::char_traits<char>::eof() || file.bad())
            {
                return FileError(source, "入力の主ファイルの末尾を確認できません。", error);
            }
            return true;
        }
    }

    bool LoadCookProvenance(const std::filesystem::path& source, const std::filesystem::path& explicitPath,
                            CookProvenance& out, AnsiString& error)
    {
        error.clear();
        CookProvenance candidate;
        if (source.empty() && explicitPath.empty())
        {
            out = std::move(candidate);
            return true;
        }

        auto path = explicitPath;
        if (path.empty())
        {
            path = source;
            path += ".prov.json";
        }
        std::error_code ec;
        candidate.FilePath = std::filesystem::absolute(path, ec).lexically_normal();
        if (ec || candidate.FilePath.empty())
        {
            return FileError(path, "生成元の記録ファイルの絶対パスを取得できません。", error);
        }
        VariableArray<uint8_t> bytes;
        if (!ReadProvenanceFile(candidate.FilePath, candidate.bFilePresent, bytes, error))
        {
            return false;
        }
        if (!candidate.bFilePresent && !explicitPath.empty())
        {
            return FileError(candidate.FilePath, "指定した生成元の記録ファイルが見つかりません。", error);
        }
        if (candidate.bFilePresent)
        {
            // ファイルの照合には BOM を含め、JSON の解析時だけ読み飛ばす。
            candidate.FileSize = bytes.size();
            candidate.FileHash = Core::Asset::ComputeAssetPackagePayloadHash(bytes.data(), bytes.size());
            const size_t start = bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf ? 3 : 0;
            Core::JsonDocument document;
            if (bytes.size() == start ||
                !Core::JsonDocument::TryParseUtf8({bytes.data() + start, bytes.size() - start}, document))
            {
                return FileError(candidate.FilePath, "生成元の記録の JSON が壊れています。", error);
            }
            AnsiString reason;
            if (!Core::Asset::TryParseAssetProvenance(document.GetRoot(), candidate.Value, reason))
            {
                return FileError(candidate.FilePath, reason, error);
            }
            candidate.bPresent = true;
        }
        out = std::move(candidate);
        return true;
    }

    bool VerifyCookProvenanceFile(const CookProvenance& provenance, AnsiString& error)
    {
        error.clear();
        if (provenance.FilePath.empty())
        {
            return true;
        }
        bool present = false;
        VariableArray<uint8_t> bytes;
        if (!ReadProvenanceFile(provenance.FilePath, present, bytes, error))
        {
            return false;
        }
        if (present != provenance.bFilePresent || bytes.size() != provenance.FileSize ||
            (present && Core::Asset::ComputeAssetPackagePayloadHash(bytes.data(), bytes.size()) != provenance.FileHash))
        {
            return FileError(provenance.FilePath, "読み込み後に生成元の記録ファイルの有無または内容が変わりました。", error);
        }
        return true;
    }

    void CompareCookProvenanceSource(CookProvenance& provenance, uint64_t sourceHash)
    {
        if (!provenance.bPresent || provenance.Value.OutputHash.empty())
        {
            provenance.bStale = false;
            provenance.SourceHashHex.clear();
            return;
        }
        provenance.SourceHashHex = Core::Asset::FormatAssetHashHex(sourceHash);
        provenance.bStale = provenance.Value.OutputHash != provenance.SourceHashHex;
    }

    bool VerifyCookProvenanceSource(const CookProvenance& provenance, const std::filesystem::path& source,
                                    uint64_t sourceHash, AnsiString& error)
    {
        if (!provenance.SourceHashHex.empty() && Core::Asset::FormatAssetHashHex(sourceHash) != provenance.SourceHashHex)
        {
            return FileError(source, "生成元の記録と照合した後に主ファイルの中身が変わりました。", error);
        }
        return true;
    }

    bool VerifyCookProvenanceSource(const CookProvenance& provenance, const std::filesystem::path& source,
                                    Core::Container::Span<const uint8_t> bytes, AnsiString& error)
    {
        return provenance.SourceHashHex.empty() ||
               VerifyCookProvenanceSource(provenance, source,
                                          Core::Asset::ComputeAssetPackagePayloadHash(bytes.data(), bytes.size()), error);
    }

    bool CookProvenanceSourceGuard::Open(const CookProvenance& provenance, const std::filesystem::path& source,
                                         AnsiString& error)
    {
        if (provenance.SourceHashHex.empty())
        {
            return true;
        }
        uint64_t hash = 0;
        return ReadSourceHash(source, m_file, true, hash, error) &&
               VerifyCookProvenanceSource(provenance, source, hash, error);
    }

    void CookProvenanceSourceGuard::Close()
    {
        if (m_file.is_open())
        {
            m_file.close();
        }
    }

    void WarnCookProvenance(AnsiStringView logicalPath, const CookProvenance& provenance)
    {
        const int length = static_cast<int>(logicalPath.size());
        const char* path = logicalPath.empty() ? "" : logicalPath.data();
        if (!provenance.bPresent)
        {
            std::fprintf(stderr, "PROVENANCE_MISSING logical=%.*s\n", length, path);
        }
        else if (provenance.bStale)
        {
            std::fprintf(stderr, "PROVENANCE_STALE logical=%.*s expected=%s actual=%s\n",
                         length, path, provenance.Value.OutputHash.c_str(), provenance.SourceHashHex.c_str());
        }
    }

    void ApplyCookProvenance(const CookProvenance& provenance, Core::Asset::AssetCookedReference& reference)
    {
        if (provenance.bPresent)
        {
            reference.Provenance = provenance.Value;
            reference.bHasProvenance = true;
        }
    }

    bool PrepareSingleCookProvenance(const std::filesystem::path& source, AnsiStringView logicalPath,
                                     const ProvenanceCliOptions& options, CookProvenance& out, AnsiString& error)
    {
        auto normalized = Detail::ToStdString(logicalPath);
        std::string reason;
        if (!Detail::NormalizeManifestPathField("logical_path", normalized, normalized, reason))
        {
            error = reason;
            return false;
        }
        CookProvenance candidate;
        if (!LoadCookProvenance(source, options.FilePath, candidate, error))
        {
            return false;
        }
        if (candidate.bPresent && !candidate.Value.OutputHash.empty() && !source.empty())
        {
            uint64_t hash = 0;
            std::ifstream file;
            if (!ReadSourceHash(source, file, false, hash, error))
            {
                return false;
            }
            CompareCookProvenanceSource(candidate, hash);
        }
        WarnCookProvenance(normalized, candidate);
        if (options.bRequired && !candidate.bPresent)
        {
            error = "--require-provenance が指定されていますが、生成元の記録がありません。";
            return false;
        }
        if (options.bStrict && candidate.bStale)
        {
            error = "--strict-provenance が指定されていますが、生成元の記録の output_hash が主ファイルと一致しません。";
            return false;
        }
        out = std::move(candidate);
        return true;
    }
}
