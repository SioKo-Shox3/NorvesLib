// 配布用のシェーダーをまとめ、一覧をソースファイルや読み込み記録と照合する。
#include "ShaderBakeCli.h"

#include "Container/Map.h"
#include "Container/Set.h"
#include "Container/StringView.h"
#include "Platform/PlatformFile.h"
#include "Platform/PlatformString.h"
#include "Rendering/ShaderBinaryCache.h"
#include "Rendering/ShaderSourceExpander.h"
#include "RHI/Vulkan/VulkanShaderCompiler.h"
#include "RHI/Vulkan/VulkanSlangCompiler.h"
#include "Text/JsonDocument.h"
#include "Text/JsonWriter.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <iterator>
#include <utility>
#include <vulkan/vulkan_core.h>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        namespace Platform = Core::Platform;
        namespace Rendering = Core::Rendering;
        namespace Expander = Rendering::ShaderSourceExpander;
        using Core::Container::AnsiStringView;
        using Core::Container::Map;
        using Core::Container::Set;
        using Core::Container::String;
        using Core::Container::VariableArray;
        using Rendering::DepthConventionMode;
        using ByteView = Core::Container::Span<const uint8_t>;

        // 配列の順にマスクの下位ビットを割り当てる。
        constexpr const char* DefineNames[] = {"NORVES_SPARSE_RESIDENCY_SHADING", "NORVES_VT_FEEDBACK", "NORVES_VSM_STATS"};
        constexpr size_t VariantCount = 1u << std::size(DefineNames);

        struct Variant
        {
            RHI::Vulkan::VulkanShaderCompiler Compiler;
            String Fingerprint;
            uint64_t Hash = 0;
        };

        using Variants = Variant[VariantCount];

        struct Options
        {
            String Manifest;
            String ShaderDir;
            String Output;
            String RecordedDir;
            DepthConventionMode Depth = DepthConventionMode::Reversed;
            bool CheckCoverage = false;
        };

        bool StartsWith(AnsiStringView text, AnsiStringView prefix)
        {
            return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
        }

        bool EndsWith(AnsiStringView text, AnsiStringView suffix)
        {
            return text.size() >= suffix.size() && text.substr(text.size() - suffix.size()) == suffix;
        }

        bool ParseOptions(int argc, char** argv, Options& options)
        {
            for (int i = 2; i < argc; ++i)
            {
                const AnsiStringView flag = argv[i];
                const auto isFlag = [flag](AnsiStringView name) { return flag == name; };
                if (isFlag("--check-coverage"))
                {
                    options.CheckCoverage = true;
                    continue;
                }
                if (!isFlag("--manifest") && !isFlag("--shader-dir") && !isFlag("--out") &&
                    !isFlag("--check-recorded") && !isFlag("--depth-convention"))
                {
                    std::fprintf(stderr, "不明な引数です: %s\n", argv[i]);
                    return false;
                }
                if (i + 1 >= argc || !argv[i + 1][0] || StartsWith(argv[i + 1], "--"))
                {
                    std::fprintf(stderr, "%s の値を指定してください。\n", argv[i]);
                    return false;
                }
                const char* value = argv[++i];
                if (isFlag("--manifest"))
                    options.Manifest = value;
                else if (isFlag("--shader-dir"))
                    options.ShaderDir = value;
                else if (isFlag("--out"))
                    options.Output = value;
                else if (isFlag("--check-recorded"))
                    options.RecordedDir = value;
                else if (isFlag("--depth-convention"))
                {
                    if (std::strcmp(value, "standard") == 0)
                        options.Depth = DepthConventionMode::Standard;
                    else if (std::strcmp(value, "reversed") == 0)
                        options.Depth = DepthConventionMode::Reversed;
                    else
                    {
                        std::fprintf(stderr, "深度の規約が不正です: %s\n", value);
                        return false;
                    }
                }
            }
            if (options.Manifest.empty() || options.ShaderDir.empty())
            {
                std::fputs("--manifest と --shader-dir を指定してください。\n", stderr);
                return false;
            }
            if (options.Output.empty() && !options.CheckCoverage && options.RecordedDir.empty())
            {
                std::fputs("--out、--check-coverage、--check-recorded のいずれかを指定してください。\n", stderr);
                return false;
            }
            return true;
        }

        struct Shader
        {
            String File;
            RHI::ShaderStage Stage;
            String Entry;
        };

        struct Manifest
        {
            // バンドルの項目名で重複を検出し、読み込み記録にも同じ名前を使う。
            Map<String, Shader> Shaders;
            Set<String> Excluded;
        };

        bool IsRelativeFile(const String& file)
        {
            if (file.empty() || file[0] == '/' || file.find(':') != String::npos ||
                file.find('|') != String::npos || file.find('\0') != String::npos)
            {
                return false;
            }
            const String path = Platform::NormalizePathLexically(file, '/');
            return !path.empty() && path != "." && path != ".." && path.find("../") != 0;
        }

        bool ReadManifest(const String& path, Manifest& manifest)
        {
            VariableArray<uint8_t> bytes;
            const auto read = Platform::ReadFileBytes(path, bytes);
            if (!read.bSuccess)
            {
                std::fprintf(stderr, "%s を読み込めません: %s\n", path.c_str(), read.Message.c_str());
                return false;
            }
            ByteView json(bytes);
            if (json.size() >= 3 && json[0] == 0xef && json[1] == 0xbb && json[2] == 0xbf)
            {
                json = json.subspan(3);
            }
            Core::JsonDocument document;
            String error;
            if (!Core::JsonDocument::TryParseUtf8(json, document, &error))
            {
                std::fprintf(stderr, "%s の JSON を解析できません: %s\n", path.c_str(), error.c_str());
                return false;
            }

            const auto root = document.GetRoot();
            const auto shaders = root.FindMember("shaders");
            const auto exclude = root.FindMember("exclude");
            bool valid = true;
            if (root.FindMember("version").AsNumber(-1) != 0)
            {
                std::fprintf(stderr, "%s の version には 0 を指定してください。\n", path.c_str());
                valid = false;
            }
            if (!shaders.IsArray() || (exclude.IsValid() && !exclude.IsArray()))
            {
                std::fprintf(stderr, "%s の shaders と省略可能な exclude は配列で指定してください。\n", path.c_str());
                valid = false;
            }
            for (size_t i = 0; i < shaders.GetArraySize(); ++i)
            {
                const auto item = shaders.GetArrayElement(i);
                const auto entry = item.FindMember("entry");
                Shader shader{};
                shader.File = Rendering::NormalizeShaderFileName(item.FindMember("file").AsString());
                shader.Entry = entry.IsValid() ? entry.AsString() : String("main");
                const String& stage = item.FindMember("stage").AsString();
                if (!IsRelativeFile(shader.File) || shader.Entry.empty() || shader.Entry.find('\0') != String::npos ||
                    !Rendering::TryParseShaderStageManifestName(stage, shader.Stage))
                {
                    std::fprintf(stderr, "%s の shaders[%zu] が不正です。file=%s stage=%s entry=%s\n",
                                 path.c_str(), i, shader.File.c_str(), stage.c_str(), shader.Entry.c_str());
                    valid = false;
                    continue;
                }
                const String name = Rendering::MakeShaderBundleEntryName(shader.File, shader.Stage, shader.Entry);
                if (!manifest.Shaders.emplace(name, std::move(shader)).second)
                {
                    std::fprintf(stderr, "%s の shaders[%zu] が重複しています: %s\n", path.c_str(), i, name.c_str());
                    valid = false;
                }
            }
            for (size_t i = 0; i < exclude.GetArraySize(); ++i)
            {
                const auto item = exclude.GetArrayElement(i);
                const String file = Rendering::NormalizeShaderFileName(item.FindMember("file").AsString());
                if (!IsRelativeFile(file) || item.FindMember("reason").AsString().empty())
                {
                    std::fprintf(stderr, "%s の exclude[%zu] に相対パスと除外理由を指定してください。\n", path.c_str(), i);
                    valid = false;
                    continue;
                }
                manifest.Excluded.insert(file);
            }
            return valid;
        }

        enum class ExtensionCase { Sensitive, Insensitive };

        template<typename Iterator>
        bool CollectFiles(const String& directory, const Set<String>& extensions, Set<String>& files,
                          ExtensionCase extensionCase = ExtensionCase::Sensitive)
        {
            Core::Container::WideString wideDirectory;
            if (!Platform::DirectoryExists(directory) || !Platform::Utf8ToWide(directory, wideDirectory))
            {
                std::fprintf(stderr, "ディレクトリを開けません: %s\n", directory.c_str());
                return false;
            }
            const std::filesystem::path root(wideDirectory.c_str());
            std::error_code error;
            for (Iterator it(root, error); !error && it != Iterator(); it.increment(error))
            {
                if (!it->is_regular_file(error))
                {
                    if (error)
                        break;
                    continue;
                }
                const auto relative = it->path().lexically_relative(root).wstring();
                String file;
                if (!Platform::WideToUtf8(relative.data(), relative.size(), file) || file.empty())
                {
                    std::fprintf(stderr, "%s 内の相対パスを UTF-8 に変換できません。\n", directory.c_str());
                    return false;
                }
                const size_t dot = file.FindLast('.');
                if (dot == String::npos)
                    continue;

                // 読み込みと照合結果には元のファイル名を使うため、比較用の拡張子だけを小文字にする。
                String extension = file.substr(dot);
                if (extensionCase == ExtensionCase::Insensitive)
                {
                    for (char& ch : extension)
                    {
                        if (ch >= 'A' && ch <= 'Z')
                            ch = static_cast<char>(ch - 'A' + 'a');
                    }
                }
                if (extensions.contains(extension))
                {
                    files.insert(Rendering::NormalizeShaderFileName(file));
                }
            }
            if (error)
            {
                std::fprintf(stderr, "ディレクトリを走査できません: %s (エラー %d)\n", directory.c_str(), error.value());
                return false;
            }
            return true;
        }

        bool CollectIncludes(const String& directory, const String& file, Set<String>& included)
        {
            String source;
            if (!Expander::ReadShaderText(Platform::JoinPath(directory, file), source))
            {
                std::fprintf(stderr, "シェーダーを読み込めません: %s\n", file.c_str());
                return false;
            }
            bool valid = true;
            size_t start = 0;
            while (start < source.size())
            {
                const size_t end = source.find('\n', start);
                String line = source.substr(start, end - start);
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();

                bool isInclude = false;
                String path;
                String error;
                if (!Expander::ParseShaderInclude(line, isInclude, path, error))
                {
                    std::fprintf(stderr, "%s: %s\n", file.c_str(), error.c_str());
                    valid = false;
                }
                else if (isInclude)
                {
                    path = Platform::NormalizePathLexically(path, '/');
                    if (path != file)
                        included.insert(path);
                }
                if (end == String::npos)
                    break;
                start = end + 1;
            }
            return valid;
        }

        bool CheckCoverage(const String& directory, const Manifest& manifest)
        {
            Set<String> files;
            bool valid = CollectFiles<std::filesystem::recursive_directory_iterator>(
                directory, {".vert", ".frag", ".comp", ".geom", ".tesc", ".tese", ".glsl", ".slang",
                            ".rgen", ".rmiss", ".rchit", ".rahit", ".rint", ".rcall"}, files);
            Set<String> listed;
            for (const auto& [name, shader] : manifest.Shaders)
                listed.insert(shader.File);

            Set<String> included;
            for (const auto& file : files)
            {
                if (!CollectIncludes(directory, file, included))
                    valid = false;
            }

            size_t missing = 0;
            size_t includeOnly = 0;
            for (const auto& file : files)
            {
                if (listed.contains(file) || manifest.Excluded.contains(file))
                    continue;
                if (EndsWith(file.c_str(), ".glsl") && included.contains(file))
                {
                    ++includeOnly;
                    continue;
                }
                std::printf("COVERAGE_MISSING file=%s\n", file.c_str());
                ++missing;
            }
            for (const auto& file : listed)
            {
                if (!Platform::FileExists(Platform::JoinPath(directory, file)))
                {
                    std::printf("COVERAGE_NOT_FOUND file=%s\n", file.c_str());
                    ++missing;
                }
            }
            for (const auto& file : manifest.Excluded)
            {
                if (!Platform::FileExists(Platform::JoinPath(directory, file)))
                    std::fprintf(stderr, "警告: 除外対象のファイルがありません: %s\n", file.c_str());
            }
            std::printf("SHADER_COVERAGE files=%zu listed=%zu excluded=%zu include_only=%zu missing=%zu\n",
                        files.size(), listed.size(), manifest.Excluded.size(), includeOnly, missing);
            return valid && missing == 0;
        }

        bool CheckRecorded(const String& directory, const Manifest& manifest)
        {
            Set<String> files;
            bool valid = CollectFiles<std::filesystem::directory_iterator>(
                directory, {".json"}, files, ExtensionCase::Insensitive);
            if (valid && files.empty())
            {
                std::fprintf(stderr, "%s に記録の JSON がありません。\n", directory.c_str());
                valid = false;
            }
            size_t entries = 0;
            size_t missing = 0;
            for (const auto& file : files)
            {
                Manifest recorded;
                if (!ReadManifest(Platform::JoinPath(directory, file), recorded))
                    valid = false;
                entries += recorded.Shaders.size();
                for (const auto& [name, shader] : recorded.Shaders)
                {
                    if (!manifest.Shaders.contains(name))
                    {
                        std::printf("RECORDED_MISSING file=%s stage=%s entry=%s source=%s\n", shader.File.c_str(),
                                    Rendering::GetShaderStageManifestName(shader.Stage), shader.Entry.c_str(), file.c_str());
                        ++missing;
                    }
                }
            }
            std::printf("SHADER_RECORDED files=%zu entries=%zu missing=%zu\n", files.size(), entries, missing);
            return valid && missing == 0;
        }

        ByteView AsBytes(const String& text)
        {
            return {reinterpret_cast<const uint8_t*>(text.data()), text.size()};
        }

        String GetSdkDirectoryName()
        {
            const wchar_t* wideSdk = _wgetenv(L"VULKAN_SDK");
            String sdk;
            if (!wideSdk || !Platform::WideToUtf8(wideSdk, std::wcslen(wideSdk), sdk))
                return {};
            while (!sdk.empty() && (sdk.back() == '/' || sdk.back() == '\\'))
                sdk.pop_back();
            return Expander::GetShaderSourceName(sdk);
        }

        String GetSdkVersion()
        {
            const String name = GetSdkDirectoryName();
            if (!name.empty() && AnsiStringView(name).find_first_not_of("0123456789.") == AnsiStringView::npos)
                return name;

            // SDK のディレクトリ名から版を得られない場合は、ビルドに使ったヘッダの版を記録する。
            constexpr uint32_t version = VK_HEADER_VERSION_COMPLETE;
            char text[32];
            std::snprintf(text, sizeof(text), "%u.%u.%u", VK_API_VERSION_MAJOR(version),
                          VK_API_VERSION_MINOR(version), VK_API_VERSION_PATCH(version));
            return text;
        }

        String Hex64(uint64_t value)
        {
            char hex[17];
            std::snprintf(hex, sizeof(hex), "%016llx", static_cast<unsigned long long>(value));
            return hex;
        }

        bool WriteOutput(const String& path, ByteView bytes)
        {
            const auto result = Platform::WriteFileAtomic(path, bytes, false);
            if (!result.bSuccess)
                std::fprintf(stderr, "%s に書き込めません: %s\n", path.c_str(), result.Message.c_str());
            return result.bSuccess;
        }

        bool InitializeVariants(DepthConventionMode depth, Variants& variants, String& toolchain)
        {
            for (size_t mask = 0; mask < VariantCount; ++mask)
            {
                auto& variant = variants[mask];
                variant.Compiler.SetSparseResidencyShadingEnabled((mask & 1u) != 0);
                variant.Compiler.SetVirtualTextureFeedbackEnabled((mask & 2u) != 0);
                variant.Compiler.SetVsmLightingStatsEnabled((mask & 4u) != 0);
                const auto fingerprint = variant.Compiler.GetFingerprint();
                if (mask == 0)
                    toolchain = fingerprint.Toolchain;
                else if (toolchain != fingerprint.Toolchain)
                {
                    std::fputs("変体によってコンパイラの版が異なります。\n", stderr);
                    return false;
                }
                variant.Fingerprint = Rendering::MakeShaderVariantFingerprint(fingerprint.Variant, depth);
                variant.Hash = Rendering::ComputeFnv1a64(AsBytes(variant.Fingerprint));
            }
            return true;
        }

        size_t ReferencedDefines(const String& source)
        {
            // トークンの連結で定義名が組み立てられる場合は、すべての組み合わせを変換する。
            if (source.find("##") != String::npos)
                return VariantCount - 1;

            size_t referenced = 0;
            for (size_t bit = 0; bit < std::size(DefineNames); ++bit)
            {
                if (source.find(DefineNames[bit]) != String::npos)
                    referenced |= 1u << bit;
            }
            return referenced;
        }

        bool WriteMetadata(const Options& options, const String& toolchain, const Variants& variants,
                           const Rendering::ShaderBundle& bundle, size_t shaderCount, const Set<String>& skipped)
        {
            uint64_t expected[VariantCount];
            for (size_t mask = 0; mask < VariantCount; ++mask)
                expected[mask] = variants[mask].Hash;
            std::sort(std::begin(expected), std::end(expected));
            const auto actual = bundle.GetVariantFingerprints();
            if (actual.size() != VariantCount || !std::equal(std::begin(expected), std::end(expected), actual.begin()))
            {
                std::fputs("シェーダーバンドルの変体の指紋が変換時の値と一致しません。\n", stderr);
                return false;
            }

            Core::JsonWriter writer(true);
            writer.BeginObject();
            writer.WriteUInt64("version", 0);
            writer.WriteString("format", "NVSPV");
            writer.WriteUInt64("format_version", Core::Asset::ShaderBundleFormatV0::VersionMajor);
            writer.WriteUInt64("format_version_minor", Core::Asset::ShaderBundleFormatV0::VersionMinor);
            writer.WriteString("vulkan_sdk", GetSdkVersion());
            writer.WriteString("toolchain", toolchain);
            writer.WriteString("toolchain_fnv", Hex64(bundle.GetToolchainFingerprint()));
            writer.WriteString("depth_convention", options.Depth == DepthConventionMode::Reversed ? "reversed" : "standard");
            writer.BeginArray("variants");
            for (size_t mask = 0; mask < VariantCount; ++mask)
            {
                writer.BeginObject();
                writer.WriteString("variant", variants[mask].Fingerprint);
                writer.WriteString("variant_fnv", Hex64(variants[mask].Hash));
                writer.BeginArray("defines");
                for (size_t bit = 0; bit < std::size(DefineNames); ++bit)
                {
                    if (mask & (1u << bit))
                        writer.WriteStringElement(DefineNames[bit]);
                }
                writer.EndArray();
                writer.EndObject();
            }
            writer.EndArray();
            writer.WriteUInt64("shader_count", shaderCount);
            writer.WriteUInt64("entry_count", bundle.GetEntryCount());
            writer.BeginArray("skipped");
            for (const auto& name : skipped)
                writer.WriteStringElement(name);
            writer.EndArray();
            writer.EndObject();
            if (!writer.IsComplete())
            {
                std::fputs("シェーダーバンドルの情報を JSON に変換できません。\n", stderr);
                return false;
            }
            const String json = writer.ToString() + "\n";
            return WriteOutput(options.Output + ".json", AsBytes(json));
        }

        bool BakeShaders(const Options& options, const Manifest& manifest, bool checksPassed)
        {
            Variants variants;
            String toolchain;
            if (!InitializeVariants(options.Depth, variants, toolchain))
                return false;

            RHI::Vulkan::VulkanSlangCompiler slang;
            String directory = Rendering::NormalizeShaderFileName(options.ShaderDir);
            if (directory.back() != '/')
                directory += '/';

            VariableArray<Rendering::ShaderBundleBuildEntry> entries;
            Set<String> skipped;
            size_t shaderCount = 0;
            size_t compiles = 0;
            bool success = true;
            for (const auto& [name, shader] : manifest.Shaders)
            {
                const String fullPath = Platform::JoinPath(directory, shader.File);
                const bool isSlang = EndsWith(shader.File.c_str(), ".slang");
                if (isSlang && !slang.IsAvailable())
                {
                    std::fprintf(stderr, "警告: Slang SDK が無いので飛ばす: %s\n", name.c_str());
                    skipped.insert(name);
                    continue;
                }

                String source;
                String error;
                const bool loaded = isSlang ? Expander::ReadShaderText(fullPath, source)
                                            : Expander::BuildShaderCompileSource(fullPath, directory, options.Depth, source, error);
                if (!loaded)
                {
                    if (isSlang)
                        error = "Slang のソースを読み込めません: " + fullPath;
                    std::fprintf(stderr, "%s の変換に失敗しました (全変体): %s\n", name.c_str(), error.c_str());
                    success = false;
                    continue;
                }

                // コンパイラが追加する定義はマクロだけなので、展開後のソースに名前が現れなければ
                // プリプロセスの結果も SPIR-V も変わらない。Slang にはこれらの定義を渡さない。
                const size_t referenced = isSlang ? 0 : ReferencedDefines(source);
                const String sourceName = Expander::GetShaderSourceName(shader.File);
                RHI::ShaderCompileResult results[VariantCount];
                bool compiled = true;
                for (size_t mask = 0; mask < VariantCount; ++mask)
                {
                    if ((mask & referenced) != mask)
                        continue;
                    auto& result = results[mask];
                    result = isSlang ? slang.CompileFromFile(fullPath, shader.Stage, shader.Entry)
                                     : variants[mask].Compiler.CompileFromSource(source, shader.Stage, sourceName, shader.Entry);
                    ++compiles;
                    if (!result.bSuccess || !Rendering::IsPlausibleSpirv(result.ByteCode))
                    {
                        std::fprintf(stderr, "%s の変換に失敗しました (変体 %s): %s\n", name.c_str(),
                                     isSlang ? "Slang 共通" : variants[mask].Fingerprint.c_str(),
                                     result.bSuccess ? "SPIR-V の形式が不正です。" : result.ErrorMessage.c_str());
                        compiled = false;
                    }
                }
                if (!compiled)
                {
                    success = false;
                    continue;
                }

                // 本体を共有しても鍵には実行時と同じ変体の指紋を使う。
                const String keyToolchain = isSlang ? String("slang") : toolchain;
                for (size_t mask = 0; mask < VariantCount; ++mask)
                {
                    const auto& variant = variants[mask];
                    const auto key = Rendering::ComputeShaderCacheKey(source, shader.Stage, shader.Entry,
                                                                      keyToolchain, variant.Fingerprint, String());
                    entries.push_back({name, key, results[mask & referenced].ByteCode, variant.Hash});
                }
                ++shaderCount;
            }

            // 照合に失敗しても変換エラーはすべて報告し、不完全な出力で既存のバンドルを置き換えない。
            if (!success || !checksPassed)
                return false;

            VariableArray<uint8_t> bytes;
            String error;
            if (entries.empty())
            {
                std::fputs("バンドルに収録できるシェーダーがありません。\n", stderr);
                return false;
            }
            if (!Rendering::BuildShaderBundle(entries, Rendering::ComputeFnv1a64(AsBytes(toolchain)), bytes, error))
            {
                std::fprintf(stderr, "シェーダーバンドルを作成できません: %s\n", error.c_str());
                return false;
            }
            const String parent = Platform::GetParentPath(options.Output);
            if (!parent.empty() && !Platform::CreateDirectories(parent).bSuccess)
            {
                std::fprintf(stderr, "出力先のディレクトリを作成できません: %s\n", parent.c_str());
                return false;
            }
            if (!WriteOutput(options.Output, bytes))
                return false;

            Rendering::ShaderBundle bundle;
            if (!bundle.LoadFromFile(options.Output, error))
            {
                std::fprintf(stderr, "シェーダーバンドルの検査に失敗しました: %s\n", error.c_str());
                return false;
            }
            if (!WriteMetadata(options, toolchain, variants, bundle, shaderCount, skipped))
                return false;
            std::printf("SHADER_BAKE shaders=%zu variants=%zu entries=%zu compiles=%zu skipped=%zu bytes=%zu out=%s\n",
                        shaderCount, bundle.GetVariantFingerprints().size(), entries.size(), compiles, skipped.size(),
                        bytes.size(), options.Output.c_str());
            return true;
        }
    } // namespace

    bool RunShaderBakeCommand(int argc, char** argv, int& outExitCode)
    {
        if (argc < 2 || !argv || !argv[1] || std::strcmp(argv[1], "--bake-shaders") != 0)
            return false;

        outExitCode = 1;
        try
        {
            Options options;
            if (!ParseOptions(argc, argv, options))
            {
                std::fputs("使い方: AssetCook --bake-shaders --manifest <一覧.json> --shader-dir <ディレクトリ>\n"
                           "  [--out <出力.nvspv>] [--depth-convention reversed|standard]\n"
                           "  [--check-coverage] [--check-recorded <記録ディレクトリ>]\n", stderr);
                return true;
            }
            Manifest manifest;
            if (!ReadManifest(options.Manifest, manifest))
                return true;

            bool success = true;
            if (options.CheckCoverage && !CheckCoverage(options.ShaderDir, manifest))
                success = false;
            if (!options.RecordedDir.empty() && !CheckRecorded(options.RecordedDir, manifest))
                success = false;
            if (!options.Output.empty())
                success = BakeShaders(options, manifest, success);
            outExitCode = success ? 0 : 1;
        }
        catch (...)
        {
            std::fputs("シェーダーの処理を完了できませんでした。\n", stderr);
        }
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook
