#include "Resource/ImportSettingsFile.h"
#include "Resource/GltfNativePath.h"
#include "FileStream/FileStream.h"
#include "Text/JsonDocument.h"
#include <utility>

namespace NorvesLib::Core::AssetImport
{
    template<typename Loaded, typename Parser>
    static SettingsFileOutcome LoadSettingsFileInternal(const std::filesystem::path& source,
        const ImportSettingsFileOptions& options, Loaded& outSettings, Parser parse)
    {
        const auto fail = [](SettingsFileResult result)
        {
            return SettingsFileOutcome{result, SettingsResult::Success};
        };
        if (options.bDisabled && (options.bRequired || !options.OverridePath.empty()))
        {
            return fail(SettingsFileResult::InvalidOptions);
        }
        Loaded candidate;
        if (options.bDisabled)
        {
            outSettings = std::move(candidate);
            return {};
        }
        if (source.empty() && options.OverridePath.empty())
        {
            return fail(SettingsFileResult::InvalidOptions);
        }
        candidate.Path = options.OverridePath;
        if (candidate.Path.empty())
        {
            candidate.Path = source;
            candidate.Path += ".import.json";
        }

        std::error_code error;
        const auto linkStatus = std::filesystem::symlink_status(candidate.Path, error);
#if defined(_WIN32)
        const bool bMissingError = error.category() == std::system_category() &&
            IsMissingWindowsSettingsFileError(static_cast<uint32_t>(error.value()));
#else
        const bool bMissingError = !error || error == std::errc::no_such_file_or_directory;
#endif
        if (linkStatus.type() == std::filesystem::file_type::not_found && bMissingError)
        {
            if (options.bRequired || !options.OverridePath.empty())
            {
                return fail(SettingsFileResult::Missing);
            }
            outSettings = std::move(candidate);
            return {};
        }
        if (error)
        {
            return fail(SettingsFileResult::StatusFailed);
        }
        const auto status = std::filesystem::status(candidate.Path, error);
        if (error || !std::filesystem::is_regular_file(status))
        {
            // 存在するlinkのtarget不在もauto不在とは区別する。
            return fail(SettingsFileResult::NotRegularFile);
        }
        const auto size = std::filesystem::file_size(candidate.Path, error);
        if (error || size > MaximumImportSettingsFileSize)
        {
            return fail(SettingsFileResult::InvalidSize);
        }
        Container::String utf8Path;
        if (!Gltf::NativeSourcePathToUtf8(candidate.Path, utf8Path))
        {
            return fail(SettingsFileResult::OpenFailed);
        }
        auto file = NorvesLib::FileStream::FileStream::CreateUnique(utf8Path,
            FileStream::FileMode::Read, FileStream::FileAccess::Read, FileStream::FileShare::ReadWrite);
        if (!file)
        {
            return fail(SettingsFileResult::OpenFailed);
        }
        Container::VariableArray<uint8_t> bytes(static_cast<size_t>(size));
        if (!bytes.empty() && file->Read(bytes.data(), bytes.size()) != bytes.size())
        {
            return fail(SettingsFileResult::ReadFailed);
        }
        uint8_t trailingByte = 0;
        if (file->Read(&trailingByte, 1) != 0 || !file->IsEOF())
        {
            return fail(SettingsFileResult::ReadFailed);
        }
        size_t start = 0;
        if (bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf)
        {
            start = 3;
        }
        JsonDocument document;
        if (!JsonDocument::TryParseUtf8({bytes.data() ? bytes.data() + start : nullptr, bytes.size() - start}, document))
        {
            return fail(SettingsFileResult::InvalidJson);
        }
        const auto validation = parse(document.GetRoot(), candidate.Settings);
        if (validation != SettingsResult::Success)
        {
            return {SettingsFileResult::InvalidSettings, validation};
        }
        candidate.bPresent = true;
        candidate.RawSourceBytes = std::move(bytes);
        outSettings = std::move(candidate);
        return {};
    }
    SettingsFileOutcome LoadImportSettingsFile(const std::filesystem::path& source,
        const ImportSettingsFileOptions& options, LoadedImportSettings& outSettings)
    {
        return LoadSettingsFileInternal(source, options, outSettings, ParseSettings);
    }
    SettingsFileOutcome LoadImportSettingsDocument(const std::filesystem::path& source,
        const ImportSettingsFileOptions& options, LoadedImportSettingsDocument& outSettings)
    {
        return LoadSettingsFileInternal(source, options, outSettings, ParseImportSettingsDocument);
    }
    SettingsFileOutcome LoadAudioImportSettings(const std::filesystem::path& source,
        const ImportSettingsFileOptions& options, LoadedAudioImportSettings& outSettings)
    {
        return LoadSettingsFileInternal(source, options, outSettings, ParseAudioImportDocument);
    }

    Container::AnsiString DescribeSettingsFileOutcome(const SettingsFileOutcome& outcome)
    {
        switch (outcome.Result)
        {
        case SettingsFileResult::Success: return "Success";
        case SettingsFileResult::InvalidOptions: return "InvalidOptions";
        case SettingsFileResult::Missing: return "Missing";
        case SettingsFileResult::StatusFailed: return "StatusFailed";
        case SettingsFileResult::NotRegularFile: return "NotRegularFile";
        case SettingsFileResult::InvalidSize: return "InvalidSize";
        case SettingsFileResult::OpenFailed: return "OpenFailed";
        case SettingsFileResult::ReadFailed: return "ReadFailed";
        case SettingsFileResult::InvalidJson: return "InvalidJson";
        case SettingsFileResult::InvalidSettings: break;
        default: return "Unknown";
        }
        switch (outcome.Validation)
        {
        case SettingsResult::Success: return "InvalidSettings:Success";
        case SettingsResult::InvalidRoot: return "InvalidSettings:InvalidRoot";
        case SettingsResult::InvalidVersion: return "InvalidSettings:InvalidVersion";
        case SettingsResult::UnknownField: return "InvalidSettings:UnknownField";
        case SettingsResult::DuplicateField: return "InvalidSettings:DuplicateField";
        case SettingsResult::InvalidType: return "InvalidSettings:InvalidType";
        case SettingsResult::InvalidValue: return "InvalidSettings:InvalidValue";
        case SettingsResult::UnsupportedFeature: return "InvalidSettings:UnsupportedFeature";
        default: return "InvalidSettings:Unknown";
        }
    }
} // namespace NorvesLib::Core::AssetImport
