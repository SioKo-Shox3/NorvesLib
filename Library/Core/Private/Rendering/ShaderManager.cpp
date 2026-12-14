#include "Rendering/ShaderManager.h"
#include "Rendering/DepthConvention.h"
#include "Rendering/ShaderBinaryCache.h"
#include "Rendering/ShaderSourceExpander.h"
#include "Engine/NorvesEngine.h"
#include "Platform/PlatformFile.h"
#include "Platform/RuntimePaths.h"
#include "RHI/IDevice.h"
#include "RHI/IShader.h"
#include "RHI/IShaderCompiler.h"
#include "Logging/LogMacros.h"
#include "ShaderReloadSet.h"

#if NORVES_ENABLE_LOGGING
#include "Rendering/SequentialStatScope.h"
#include "Text/JsonWriter.h"
#endif

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#include <shellapi.h>
#include <cwchar>
#include "Platform/PlatformString.h"
#pragma comment(lib, "Shell32.lib")
#endif

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        Container::Span<const uint8_t> AsBytes(const String &text)
        {
            return {reinterpret_cast<const uint8_t *>(text.data()), text.size()};
        }

        void EnsureTrailingSeparator(String &directory)
        {
            if (!directory.empty() && directory.back() != '/' && directory.back() != '\\')
            {
                directory += '/';
            }
        }

        bool HasJsonExtension(const String &path)
        {
            constexpr char lower[] = ".json";
            constexpr char upper[] = ".JSON";
            constexpr size_t length = sizeof(lower) - 1;
            if (path.size() < length)
            {
                return false;
            }

            const size_t start = path.size() - length;
            for (size_t i = 0; i < length; ++i)
            {
                const char c = path[start + i];
                if (c != lower[i] && c != upper[i])
                {
                    return false;
                }
            }
            return true;
        }

        void UpdateShaderDependencies(const String &fullPath, const String &shaderDirectory,
                                      VariableArray<String> &cachedDependencies)
        {
            // 途中で読み込みに失敗した場合は、前回の依存を残す。
            VariableArray<String> dependencies;
            String error;
            if (CollectShaderDependencies(fullPath, shaderDirectory, dependencies, error))
            {
                cachedDependencies = std::move(dependencies);
            }
        }

#ifdef _WIN32
        String WideToString(const wchar_t *text)
        {
            String result;
            Platform::WideToUtf8(text, std::wcslen(text), result);
            return result;
        }
#endif
    }

    ShaderManager::ShaderManager() = default;
    ShaderManager::~ShaderManager() = default;

    void ShaderManager::SetLoadOptions(const ShaderLoadOptions &options)
    {
        m_LoadOptions = options;
        String &path = m_LoadOptions.RecordManifestPath;
        if (!path.empty() && !HasJsonExtension(path))
        {
            NORVES_LOG_WARNING_F("ShaderManager", "RecordManifestPath の拡張子が .json ではないため、この指定を無視します: %s", path.c_str());
            path.clear();
        }
    }

    ShaderLoadOptions ShaderManager::ReadLoadOptionsFromProcessCommandLine()
    {
        ShaderLoadOptions options;
#ifdef _WIN32
        int argc = 0;
        LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (!argv)
        {
            return options;
        }

#if NORVES_ENABLE_LOGGING
        constexpr char recordPrefix[] = "--record-shader-manifest=";
#endif
        for (int i = 1; i < argc; ++i)
        {
            const String argument = WideToString(argv[i]);
            if (argument == "--shader-bundle-required")
            {
                options.bBundleRequired = true;
            }
#if NORVES_ENABLE_LOGGING
            else if (argument.find(recordPrefix) == 0)
            {
                const String path = argument.substr(sizeof(recordPrefix) - 1);
                if (path.empty())
                {
                    NORVES_LOG_WARNING("ShaderManager", "--record-shader-manifest の記録先が空のため、この指定を無視します");
                }
                else if (!HasJsonExtension(path))
                {
                    NORVES_LOG_WARNING_F("ShaderManager",
                                         "--record-shader-manifest の記録先の拡張子が .json ではないため、この指定を無視します: %s",
                                         path.c_str());
                }
                else
                {
                    options.RecordManifestPath = path;
                }
            }
#endif
        }
        LocalFree(argv);
#endif
        return options;
    }

    bool ShaderManager::Initialize(RHI::IDevice *device, const String &shaderDirectory)
    {
        if (m_bInitialized)
        {
            return true;
        }

        if (!device)
        {
            NORVES_LOG_ERROR("ShaderManager", "Device is null");
            return false;
        }

        m_Device = device;
        m_ShaderDirectory = shaderDirectory;

        // デバイスからシェーダーコンパイラを取得
        m_Compiler = m_Device->CreateShaderCompiler();
        if (!m_Compiler)
        {
            NORVES_LOG_ERROR("ShaderManager", "Failed to create shader compiler from device");
            return false;
        }

        EnsureTrailingSeparator(m_ShaderDirectory);

        const auto fingerprint = m_Compiler->GetFingerprint();
        m_Toolchain = fingerprint.Toolchain;
        m_VariantFingerprint = MakeShaderVariantFingerprint(fingerprint.Variant, DepthConvention::GetMode());
        m_ToolchainHash = ComputeFnv1a64(AsBytes(m_Toolchain));
        m_VariantHash = ComputeFnv1a64(AsBytes(m_VariantFingerprint));

        InitializeDiskCache();
        LoadBundle();

        m_bInitialized = true;
        NORVES_LOG_INFO("ShaderManager", "シェーダーのディレクトリを設定して初期化しました: %s", m_ShaderDirectory.c_str());
        return true;
    }

    void ShaderManager::SetShaderDirectory(const String &directory)
    {
        m_ShaderDirectory = directory;
        EnsureTrailingSeparator(m_ShaderDirectory);
        if (!m_bInitialized)
        {
            return;
        }

        ClearCache();
        if (m_LoadOptions.BundlePath.empty())
        {
            m_Bundle.reset();
            LoadBundle();
        }
    }

    void ShaderManager::InitializeDiskCache()
    {
        String directory = m_LoadOptions.DiskCacheDirectory;
        if (directory.empty())
        {
            const String &executableDirectory = GEngine.GetRuntimePaths().GetExecutableDirectory();
            if (executableDirectory.empty())
            {
                return;
            }
            directory = Platform::JoinPath(executableDirectory, "ShaderCache");
        }

        auto cache = MakeUnique<ShaderDiskCache>();
        if (!cache->Initialize(directory))
        {
            NORVES_LOG_WARNING_F("ShaderManager", "シェーダーキャッシュを初期化できません: %s", directory.c_str());
            return;
        }
        m_DiskCache = std::move(cache);
    }

    void ShaderManager::LoadBundle()
    {
        TryLoadBundle();
        if (m_LoadOptions.bBundleRequired && !m_Bundle)
        {
            NORVES_LOG_ERROR("ShaderManager", "必須のシェーダーバンドルを使用できません");
        }
    }

    void ShaderManager::TryLoadBundle()
    {
        const String path = m_LoadOptions.BundlePath.empty() ? m_ShaderDirectory + "shaders.nvspv" : m_LoadOptions.BundlePath;
        if (!Platform::FileExists(path))
        {
            return;
        }

        auto bundle = MakeUnique<ShaderBundle>();
        String error;
        if (!bundle->LoadFromFile(path, error))
        {
            NORVES_LOG_WARNING_F("ShaderManager", "シェーダーバンドルを読み込めません: %s (%s)", path.c_str(), error.c_str());
            return;
        }
        if (!bundle->HasVariant(m_VariantHash))
        {
            NORVES_LOG_WARNING_F("ShaderManager",
                                 "シェーダーの変体が異なるためバンドルを使用しません: %s (バンドルの変体の数=%u 実行時=%016llx)",
                                 path.c_str(), bundle->GetVariantCount(), m_VariantHash);
            return;
        }
        if (bundle->GetToolchainFingerprint() != m_ToolchainHash)
        {
            NORVES_LOG_WARNING_F("ShaderManager",
                                 "コンパイラの版が異なりますがバンドルを使用します: %s (バンドル=%016llx 実行時=%016llx)",
                                 path.c_str(), bundle->GetToolchainFingerprint(), m_ToolchainHash);
        }

        NORVES_LOG_INFO_F("ShaderManager", "SHADER_BUNDLE path=%s entries=%u variants=%u",
                          path.c_str(), bundle->GetEntryCount(), bundle->GetVariantCount());
        m_Bundle = std::move(bundle);
    }

    void ShaderManager::Shutdown()
    {
        if (!m_bInitialized)
        {
            return;
        }

#if NORVES_ENABLE_LOGGING
        if (!m_LoadOptions.RecordManifestPath.empty())
        {
            WriteRecordedManifest();
            m_RecordedShaders.clear();
        }
#endif
        ClearCache();
        m_Bundle.reset();
        m_DiskCache.reset();
        m_Compiler.reset();
        m_Device = nullptr;
        m_bInitialized = false;
        NORVES_LOG_INFO("ShaderManager", "終了しました");
    }

#if NORVES_ENABLE_LOGGING
    bool ShaderManager::RecordedShader::operator<(const RecordedShader &other) const
    {
        if (Filename != other.Filename)
        {
            return Filename < other.Filename;
        }
        if (Stage != other.Stage)
        {
            return Stage < other.Stage;
        }
        return EntryPoint < other.EntryPoint;
    }

    void ShaderManager::WriteRecordedManifest() const
    {
        JsonWriter writer;
        writer.BeginObject();
        writer.WriteUInt64("version", 0);
        writer.BeginArray("shaders");
        for (const auto &item : m_RecordedShaders)
        {
            writer.BeginObject();
            writer.WriteString("file", item.Filename);
            writer.WriteString("stage", item.Stage);
            writer.WriteString("entry", item.EntryPoint);
            writer.EndObject();
        }
        writer.EndArray();
        writer.EndObject();

        const String &path = m_LoadOptions.RecordManifestPath;
        const String parent = Platform::GetParentPath(path);
        if (!writer.IsComplete() ||
            (!parent.empty() && !Platform::DirectoryExists(parent) && !Platform::CreateDirectories(parent).bSuccess) ||
            !Platform::WriteFileAtomic(path, AsBytes(writer.ToString()), false).bSuccess)
        {
            NORVES_LOG_WARNING_F("ShaderManager", "シェーダーの一覧を書き込めません: %s", path.c_str());
            return;
        }
        NORVES_LOG_INFO_F("ShaderManager", "SHADER_MANIFEST_RECORDED path=%s count=%zu", path.c_str(), m_RecordedShaders.size());
    }
#endif

    TSharedPtr<RHI::IShader> ShaderManager::LoadShader(
        const String &filename,
        RHI::ShaderStage stage,
        const String &entryPoint)
    {
        if (!m_bInitialized || !m_Device)
        {
            NORVES_LOG_ERROR("ShaderManager", "Not initialized");
            return nullptr;
        }

        const String normalizedFile = MakeShaderFileNameRelativeToDirectory(filename, m_ShaderDirectory);
        const String name = MakeShaderBundleEntryName(normalizedFile, stage, entryPoint);
        const Identity cacheKey(name);
        auto it = m_Cache.find(cacheKey);
        if (it != m_Cache.end())
        {
            return it->second.Shader;
        }

#if NORVES_ENABLE_LOGGING
        if (!m_LoadOptions.RecordManifestPath.empty() && !name.empty())
        {
            m_RecordedShaders.insert({normalizedFile, GetShaderStageManifestName(stage), entryPoint});
        }
        float elapsedMs = 0.0f;
        AccumulatingStatTimer timer(elapsedMs, true);
#endif

        RHI::ShaderDesc desc;
        desc.stage = stage;
        desc.entryPoint = entryPoint;
        LoadResult result = LoadResult::Failed;
        if (m_Bundle)
        {
            Container::Span<const uint8_t> spirv;
            const auto lookup = m_Bundle->Find(m_VariantHash, name, spirv);
            if (lookup == ShaderBundleLookup::Found)
            {
                desc.byteCode.assign(spirv.begin(), spirv.end());
                result = LoadResult::BundleHit;
            }
            else if (lookup == ShaderBundleLookup::Corrupt)
            {
                NORVES_LOG_WARNING_F("ShaderManager", "シェーダーバンドルの項目が破損しています: %s", name.c_str());
            }
        }

        if (result != LoadResult::BundleHit)
        {
            if (m_LoadOptions.bBundleRequired)
            {
                NORVES_LOG_ERROR("ShaderManager", "シェーダーがバンドルにありません: %s", name.c_str());
                return nullptr;
            }
            result = LoadFromSource(normalizedFile, desc, false);
            if (result == LoadResult::Failed)
            {
                return nullptr;
            }
        }

        auto shader = m_Device->CreateShader(desc);
        if (!shader)
        {
            NORVES_LOG_ERROR("ShaderManager", "Failed to create RHI shader for: %s", filename.c_str());
            return nullptr;
        }

        // 名前のないステージは共通の空の鍵で別のシェーダーを引かないようにする。
        if (!name.empty())
        {
            CachedShader cached;
            cached.Shader = shader;
            cached.Stage = stage;
            cached.EntryPoint = entryPoint;
            cached.Filename = normalizedFile;
            // バンドルから読んだシェーダーはソースを読まない。依存は再読み込みの対象を求めるときに集める。
            if (result != LoadResult::BundleHit)
            {
                UpdateShaderDependencies(BuildFullPath(normalizedFile), m_ShaderDirectory, cached.Dependencies);
            }
            m_Cache.emplace(cacheKey, std::move(cached));
        }

#if NORVES_ENABLE_LOGGING
        timer.Stop();
        const char *method = result == LoadResult::BundleHit ? "shader_bundle_hit"
                           : result == LoadResult::CacheHit ? "shader_cache_hit" : "shader_compile";
        NORVES_LOG_INFO_F("ShaderManager", "SHADER_LOAD stage=%s file=%s ms=%.3f bytes=%llu",
                          method, normalizedFile.c_str(), elapsedMs, static_cast<unsigned long long>(desc.byteCode.size()));
#endif
        return shader;
    }

    ShaderManager::LoadResult ShaderManager::LoadFromSource(
        const String &filename, RHI::ShaderDesc &desc, [[maybe_unused]] bool bReload) const
    {
        auto *compiler = GetCompilerForFile(filename);
        if (!compiler)
        {
            NORVES_LOG_ERROR("ShaderManager", bReload ? "シェーダーに対応するコンパイラがありません: %s" : "No suitable compiler for shader: %s",
                             filename.c_str());
            return LoadResult::Failed;
        }

        const String fullPath = BuildFullPath(filename);
        RHI::ShaderCompileResult result;
        if (IsSlangFile(filename))
        {
            // Slang の include はコンパイラが解決するため、展開後のソースを使うキャッシュの対象外。
            result = compiler->CompileFromFile(fullPath, desc.stage, desc.entryPoint);
        }
        else
        {
            String source;
            if (ShaderSourceExpander::BuildShaderCompileSource(
                    fullPath, m_ShaderDirectory, DepthConvention::GetMode(), source, result.ErrorMessage))
            {
                const auto key = ComputeShaderCacheKey(source, desc.stage, desc.entryPoint, m_Toolchain, m_VariantFingerprint, String());
                const bool useDisk = m_DiskCache && key != ShaderCacheKey{};
                if (useDisk && m_DiskCache->TryRead(key, desc.byteCode))
                {
                    return LoadResult::CacheHit;
                }

                result = compiler->CompileFromSource(
                    source, desc.stage, ShaderSourceExpander::GetShaderSourceName(filename), desc.entryPoint);
                if (result.bSuccess && useDisk && !m_DiskCache->Write(key, result.ByteCode))
                {
                    NORVES_LOG_WARNING_F("ShaderManager", "シェーダーキャッシュに書き込めません: %s", filename.c_str());
                }
            }
        }

        if (!result.bSuccess)
        {
            NORVES_LOG_ERROR("ShaderManager", bReload ? "シェーダーの再コンパイルに失敗しました [%s]: %s" : "Failed to compile shader [%s]: %s",
                             filename.c_str(), result.ErrorMessage.c_str());
            return LoadResult::Failed;
        }
        desc.byteCode = std::move(result.ByteCode);
        return LoadResult::Compiled;
    }

    bool ShaderManager::ReloadCachedShader(CachedShader &cached)
    {
        UpdateShaderDependencies(BuildFullPath(cached.Filename), m_ShaderDirectory, cached.Dependencies);

        RHI::ShaderDesc desc;
        desc.stage = cached.Stage;
        desc.entryPoint = cached.EntryPoint;
        if (LoadFromSource(cached.Filename, desc, true) == LoadResult::Failed)
        {
            return false;
        }

        auto shader = m_Device->CreateShader(desc);
        if (!shader)
        {
            NORVES_LOG_ERROR("ShaderManager", "リロード時に RHI シェーダーを作成できません: %s", cached.Filename.c_str());
            return false;
        }
        cached.Shader = std::move(shader);
        NORVES_LOG_INFO("ShaderManager", "シェーダーを差し替えました: %s", cached.Filename.c_str());
        return true;
    }

    void ShaderManager::BuildReloadSet(Span<const String> changedFiles, ShaderReloadSet &outSet) const
    {
        VariableArray<String> filenames;
        VariableArray<Span<const String>> knownDependencies;
        filenames.reserve(m_Cache.size());
        knownDependencies.reserve(m_Cache.size());
        for (const auto &[key, cached] : m_Cache)
        {
            filenames.push_back(cached.Filename);
            knownDependencies.emplace_back(cached.Dependencies);
        }
        outSet = ShaderReloadSet::Build(changedFiles, filenames, knownDependencies, m_ShaderDirectory);
    }

    uint32_t ShaderManager::ReloadAll()
    {
        return ReloadCachedShaders(nullptr);
    }

    uint32_t ShaderManager::ReloadShaders(const ShaderReloadSet &set)
    {
        return ReloadCachedShaders(&set);
    }

    uint32_t ShaderManager::ReloadCachedShaders(const ShaderReloadSet *set)
    {
        if (!m_bInitialized || !m_Device)
        {
            return 0;
        }

        uint32_t successCount = 0;
        for (auto &[key, cached] : m_Cache)
        {
            if ((!set || set->Contains(cached.Filename)) && ReloadCachedShader(cached))
            {
                ++successCount;
            }
        }
        if (successCount > 0)
        {
            ++m_Generation;
        }
        return successCount;
    }

    bool ShaderManager::ReloadShader(const String &filename)
    {
        if (!m_bInitialized || !m_Device)
        {
            return false;
        }

        // ステージとエントリーポイントの違う同じファイルのシェーダーをすべて読み込み直す。
        const String normalizedFile = MakeShaderFileNameRelativeToDirectory(filename, m_ShaderDirectory);
        bool found = false;
        bool success = true;
        bool replaced = false;
        for (auto &[key, cached] : m_Cache)
        {
            if (cached.Filename == normalizedFile)
            {
                found = true;
                if (ReloadCachedShader(cached))
                {
                    replaced = true;
                }
                else
                {
                    success = false;
                }
            }
        }
        if (!found)
        {
            NORVES_LOG_WARNING("ShaderManager", "キャッシュにシェーダーがありません: %s", filename.c_str());
            return false;
        }
        if (replaced)
        {
            ++m_Generation;
        }
        return success;
    }

    void ShaderManager::ClearCache()
    {
        m_Cache.clear();
    }

    String ShaderManager::BuildFullPath(const String &filename) const
    {
        return ResolveShaderPath(filename, m_ShaderDirectory);
    }

    void ShaderManager::SetSlangCompiler(const RHI::ShaderCompilerPtr &slangCompiler)
    {
        m_SlangCompiler = slangCompiler;
        if (m_SlangCompiler)
        {
            NORVES_LOG_INFO("ShaderManager", "Slang のコンパイラを設定し、.slang のシェーダーを変換できるようにしました");
        }
    }

    bool ShaderManager::IsSlangFile(const String &filename) const
    {
        return IsSlangShaderFile(filename);
    }

    RHI::IShaderCompiler *ShaderManager::GetCompilerForFile(const String &filename) const
    {
        if (IsSlangFile(filename))
        {
            return m_SlangCompiler.get();
        }
        return m_Compiler.get();
    }

} // namespace NorvesLib::Core::Rendering
