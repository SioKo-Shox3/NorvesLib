#pragma once

#include "Resource/ImportSettingsFile.h"
#include <cstring>

namespace NorvesLib::Tools::AssetCook
{
    enum class ImportArgumentResult { Unhandled, Accepted, Rejected };

    struct ProvenanceCliOptions
    {
        std::filesystem::path FilePath;
        bool bRequired = false;
        bool bStrict = false;
    };

    inline ImportArgumentResult ParseProvenanceArgument(int argc, const char* const* argv, int& index,
        ProvenanceCliOptions& options, const char*& error)
    {
        const char* argument = argv[index];
        const char* equals = std::strchr(argument, '=');
        const size_t length = equals ? static_cast<size_t>(equals - argument) : std::strlen(argument);
        const auto matches = [&](const char* name)
        {
            return length == std::strlen(name) && std::strncmp(argument, name, length) == 0;
        };
        const auto reject = [&](const char* reason)
        {
            error = reason;
            return ImportArgumentResult::Rejected;
        };
        if (matches("--provenance"))
        {
            if (!options.FilePath.empty())
            {
                return reject("--provenance が重複しています");
            }
            const char* value = equals ? equals + 1 : (index + 1 < argc ? argv[index + 1] : nullptr);
            if (!value || !*value || std::strncmp(value, "--", 2) == 0)
            {
                return reject("--provenance には生成元の記録ファイルのパスを指定してください");
            }
            options.FilePath = value;
            if (!equals)
            {
                ++index;
            }
            return ImportArgumentResult::Accepted;
        }
        const bool bRequired = matches("--require-provenance");
        if (!bRequired && !matches("--strict-provenance"))
        {
            return ImportArgumentResult::Unhandled;
        }
        if (equals)
        {
            return reject(bRequired ? "--require-provenance に値は指定できません"
                                    : "--strict-provenance に値は指定できません");
        }
        bool& flag = bRequired ? options.bRequired : options.bStrict;
        if (flag)
        {
            return reject(bRequired ? "--require-provenance が重複しています"
                                    : "--strict-provenance が重複しています");
        }
        flag = true;
        return ImportArgumentResult::Accepted;
    }

    // 成功した引数だけ設定へ反映する。ファイル読込はcookの共有loaderへ委ねる。
    inline ImportArgumentResult ParseImportArgument(int argc, const char* const* argv, int& index,
        Core::AssetImport::ImportSettingsFileOptions& options, const char*& error)
    {
        const char* argument = argv[index];
        const char* equals = std::strchr(argument,'=');
        const size_t length = equals ? static_cast<size_t>(equals-argument) : std::strlen(argument);
        const auto matches = [&](const char* name)
        {
            return length == std::strlen(name) && std::strncmp(argument,name,length)==0;
        };
        const bool bOverride = matches("--import-settings");
        const bool bDisabled = matches("--no-sidecar");
        const bool bRequired = matches("--require-sidecar");
        const bool bModelTextures = matches("--model-textures");
        const bool bExternalImages = matches("--model-external-images");
        if (!bOverride && !bDisabled && !bRequired && !bModelTextures && !bExternalImages)
        {
            return ImportArgumentResult::Unhandled;
        }
        const auto reject = [&](const char* reason)
        {
            error = reason;
            return ImportArgumentResult::Rejected;
        };
        if (bModelTextures || bExternalImages)
        {
            bool& option = bModelTextures ? options.bUncompressedModelTextures : options.bReferenceExternalModelImages;
            if (option)
            {
                return reject(bModelTextures ? "--model-textures が重複しています"
                                             : "--model-external-images が重複しています");
            }
            const char* value = equals ? equals+1 : (index+1<argc ? argv[index+1] : nullptr);
            if (!value || std::strcmp(value, bModelTextures ? "rgba8" : "reference") != 0)
            {
                return reject(bModelTextures ? "--model-textures には rgba8 を指定してください"
                                             : "--model-external-images には reference を指定してください");
            }
            option = true;
            if (!equals)
            {
                ++index;
            }
            return ImportArgumentResult::Accepted;
        }
        if ((!bOverride && equals) || (bOverride && !options.OverridePath.empty()) ||
            (bDisabled && options.bDisabled) || (bRequired && options.bRequired))
        {
            return reject("duplicate import option or value supplied to sidecar flag");
        }
        if ((bDisabled && (options.bRequired || !options.OverridePath.empty())) ||
            (!bDisabled && options.bDisabled))
        {
            return reject("--no-sidecar conflicts with --import-settings and --require-sidecar");
        }
        if (bOverride)
        {
            const char* value = equals ? equals+1 : (index+1<argc ? argv[index+1] : nullptr);
            if (!value || !*value || std::strncmp(value,"--",2)==0)
            {
                return reject("--import-settings requires a nonempty file path");
            }
            options.OverridePath = value;
            if (!equals)
            {
                ++index;
            }
        }
        else if (bDisabled)
        {
            options.bDisabled = true;
        }
        else
        {
            options.bRequired = true;
        }
        return ImportArgumentResult::Accepted;
    }

    inline ImportArgumentResult ParseSkipArgument(const char* argument, bool& bSkip, const char*& error)
    {
        constexpr char option[]="--skip-if-unchanged";
        if (std::strcmp(argument,option)==0)
        {
            if (bSkip)
            {
                error="duplicate --skip-if-unchanged";
                return ImportArgumentResult::Rejected;
            }
            bSkip=true;
            return ImportArgumentResult::Accepted;
        }
        if (std::strncmp(argument,option,sizeof(option)-1)==0 && argument[sizeof(option)-1]=='=')
        {
            error="--skip-if-unchanged does not accept a value";
            return ImportArgumentResult::Rejected;
        }
        return ImportArgumentResult::Unhandled;
    }

    // --inspectは独立modeで、cook出力先や設定変更フラグを混在させない。
    inline ImportArgumentResult ParseInspectCommandLine(int argc,const char* const* argv,
        std::filesystem::path& outPath,const char*& error)
    {
        if (argc<2)
        {
            return ImportArgumentResult::Unhandled;
        }
        const bool bSeparate=std::strcmp(argv[1],"--inspect")==0;
        const bool bEquals=std::strncmp(argv[1],"--inspect=",10)==0;
        if (!bSeparate && !bEquals)
        {
            return ImportArgumentResult::Unhandled;
        }
        const char* value=bSeparate ? (argc==3 ? argv[2] : nullptr) : (argc==2 ? argv[1]+10 : nullptr);
        if (!value || !*value || std::strncmp(value,"--",2)==0)
        {
            error="--inspect requires one file path and no cook options";
            return ImportArgumentResult::Rejected;
        }
        outPath=value;
        return ImportArgumentResult::Accepted;
    }

    inline bool HasImportArguments(const Core::AssetImport::ImportSettingsFileOptions& options)
    {
        return options.bDisabled || options.bRequired || options.bUncompressedModelTextures ||
            options.bReferenceExternalModelImages || !options.OverridePath.empty();
    }
} // namespace NorvesLib::Tools::AssetCook
