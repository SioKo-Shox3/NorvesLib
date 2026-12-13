#include "Rendering/ShaderManager.h"
#include "Rendering/DepthConvention.h"
#include "Asset/FileChangeWatcher.h"
#include "RHI/FrameResourceWriteTracker.h"
#include "RHI/IDevice.h"
#include "RHI/IShader.h"
#include "RHI/IShaderCompiler.h"
#include "Logging/LogMacros.h"
#include "ShaderReloadSet.h"
#include <algorithm>
#include <cstring>

namespace NorvesLib::Core::Rendering
{
    namespace
    {
        thread_local const char* t_ShaderLoadOwner = nullptr;

        void RecordShaderOwner(VariableArray<String>& owners)
        {
            const char* name = t_ShaderLoadOwner;
            if (!name)
            {
                name = RHI::GetFrameResourceWriteScopeName();
                if (!*name || std::strcmp(name, "Unscoped") == 0)
                {
                    return;
                }
            }

            if (std::find(owners.begin(), owners.end(), name) == owners.end())
            {
                owners.emplace_back(name);
            }
        }

        // Common/DepthConvention.glsl と同じ定義名を使う。
        constexpr char DepthStandardMacroName[] = "NORVES_DEPTH_STANDARD";

        // 起動時に選んだ深度の規約（DepthConvention）を GLSL へ渡す。
        // モードは起動時に 1 回決まり途中で変わらないので、m_Cache・ReloadAll・ReloadShader はそのままでよい。
        void ApplyDepthConvention(String &source)
        {
            if (DepthConvention::GetMode() != DepthConventionMode::Standard)
            {
                return;
            }

            const String definition = String("#define ") + DepthStandardMacroName + " 1\n";
            constexpr char VersionToken[] = "#version";
            size_t lineStart = 0;
            while (lineStart < source.size())
            {
                const size_t lineEnd = source.find('\n', lineStart);
                const size_t contentEnd = lineEnd == String::npos ? source.size() : lineEnd;
                size_t cursor = lineStart;
                while (cursor < contentEnd &&
                       (source[cursor] == ' ' || source[cursor] == '\t' ||
                        source[cursor] == '\r' || source[cursor] == '\v' || source[cursor] == '\f'))
                {
                    ++cursor;
                }

                const size_t tokenEnd = cursor + sizeof(VersionToken) - 1;
                if (source.find(VersionToken, cursor, sizeof(VersionToken) - 1) == cursor &&
                    (tokenEnd == contentEnd || source[tokenEnd] == ' ' || source[tokenEnd] == '\t'))
                {
                    if (lineEnd == String::npos)
                    {
                        source += "\n";
                        source += definition;
                    }
                    else
                    {
                        const size_t insertionPoint = lineEnd + 1;
                        source = source.substr(0, insertionPoint) + definition + source.substr(insertionPoint);
                    }
                    return;
                }

                if (lineEnd == String::npos)
                {
                    break;
                }
                lineStart = lineEnd + 1;
            }
            source = definition + source;
        }

        // ロックを解放してから依存先のファイルを読めるよう、名前と依存の写しを同じ順で持つ。
        struct ShaderReloadInputs
        {
            VariableArray<String> Filenames;
            VariableArray<VariableArray<String>> Dependencies;

            void Add(const String& filename, const VariableArray<String>& dependencies)
            {
                Filenames.push_back(filename);
                Dependencies.push_back(dependencies);
            }

            ShaderReloadSet Build(Span<const String> changedFiles, const String& shaderDirectory) const
            {
                VariableArray<Span<const String>> knownDependencies;
                knownDependencies.reserve(Dependencies.size());
                for (const auto& dependencies : Dependencies)
                {
                    knownDependencies.emplace_back(dependencies);
                }
                return ShaderReloadSet::Build(changedFiles, Filenames, knownDependencies, shaderDirectory);
            }
        };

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

        RHI::ShaderCompileResult CompileShaderFile(
            RHI::IShaderCompiler *compiler,
            const String &fullPath,
            const String &filename,
            const String &shaderDirectory,
            RHI::ShaderStage stage,
            const String &entryPoint,
            bool bExpandIncludes)
        {
            if (!bExpandIncludes)
            {
                return compiler->CompileFromFile(fullPath, stage, entryPoint);
            }

            RHI::ShaderCompileResult result;
            String source;
            if (!ReadShaderText(fullPath, source))
            {
                result.bSuccess = false;
                result.ErrorMessage = "シェーダーファイルを読み込めません: " + fullPath;
                return result;
            }

            VariableArray<String> activeFiles;
            activeFiles.push_back(fullPath);
            String expandedSource;
            if (!ExpandShaderIncludes(source, shaderDirectory, activeFiles, expandedSource,
                                      result.ErrorMessage))
            {
                result.bSuccess = false;
                return result;
            }

            ApplyDepthConvention(expandedSource);

            String sourceName = filename;
            const size_t lastSlash = sourceName.FindLast('/');
            const size_t lastBackslash = sourceName.FindLast('\\');
            size_t lastSeparator = String::npos;
            if (lastSlash != String::npos && lastBackslash != String::npos)
            {
                lastSeparator = lastSlash > lastBackslash ? lastSlash : lastBackslash;
            }
            else if (lastSlash != String::npos)
            {
                lastSeparator = lastSlash;
            }
            else if (lastBackslash != String::npos)
            {
                lastSeparator = lastBackslash;
            }
            if (lastSeparator != String::npos)
            {
                sourceName = filename.substr(lastSeparator + 1);
            }

            return compiler->CompileFromSource(expandedSource, stage, sourceName, entryPoint);
        }
    }

    ShaderLoadOwnerScope::ShaderLoadOwnerScope(const char* ownerName)
        : m_PreviousOwner(t_ShaderLoadOwner)
    {
        t_ShaderLoadOwner = ownerName && *ownerName ? ownerName : nullptr;
    }

    ShaderLoadOwnerScope::~ShaderLoadOwnerScope()
    {
        t_ShaderLoadOwner = m_PreviousOwner;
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

        // 末尾にスラッシュがなければ追加
        if (!m_ShaderDirectory.empty())
        {
            char lastChar = m_ShaderDirectory.back();
            if (lastChar != '/' && lastChar != '\\')
            {
                m_ShaderDirectory += '/';
            }
        }

        m_bInitialized = true;
        NORVES_LOG_INFO("ShaderManager", ("Initialized with shader directory: " + m_ShaderDirectory).c_str());
        return true;
    }

    void ShaderManager::Shutdown()
    {
        if (!m_bInitialized)
        {
            return;
        }

        ClearCache();
        m_Compiler.reset();
        m_Device = nullptr;
        m_bInitialized = false;
        NORVES_LOG_INFO("ShaderManager", "Shutdown");
    }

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

        // キャッシュ確認
        Identity cacheKey(filename.c_str());
        {
            Thread::ScopedLock lock(m_CacheMutex);
            auto it = m_Cache.find(cacheKey);
            if (it != m_Cache.end())
            {
                RecordShaderOwner(it->second.Owners);
                return it->second.Shader;
            }
        }

        // フルパスを構築してコンパイル
        String fullPath = BuildFullPath(filename);
        auto *compiler = GetCompilerForFile(filename);
        if (!compiler)
        {
            String errorLog = "No suitable compiler for shader: " + filename;
            NORVES_LOG_ERROR("ShaderManager", errorLog.c_str());
            return nullptr;
        }

        RHI::ShaderCompileResult compileResult = CompileShaderFile(
            compiler, fullPath, filename, m_ShaderDirectory, stage, entryPoint,
            !IsSlangFile(filename));

        if (!compileResult.bSuccess)
        {
            String errorLog = "Failed to compile shader [" + filename + "]: " + compileResult.ErrorMessage;
            NORVES_LOG_ERROR("ShaderManager", errorLog.c_str());
            return nullptr;
        }

        // RHIシェーダーオブジェクトを作成
        RHI::ShaderDesc shaderDesc;
        shaderDesc.stage = stage;
        shaderDesc.entryPoint = entryPoint;
        shaderDesc.byteCode = std::move(compileResult.ByteCode);

        auto shader = m_Device->CreateShader(shaderDesc);
        if (!shader)
        {
            NORVES_LOG_ERROR("ShaderManager", ("Failed to create RHI shader for: " + filename).c_str());
            return nullptr;
        }

        // キャッシュに登録
        CachedShader cached;
        cached.Shader = shader;
        cached.Stage = stage;
        cached.EntryPoint = entryPoint;
        cached.Filename = filename;
        cached.ByteCodeSize = shaderDesc.byteCode.size();
        cached.ByteCodeHash = Asset::ComputeContentHash(shaderDesc.byteCode);
        UpdateShaderDependencies(fullPath, m_ShaderDirectory, cached.Dependencies);
        {
            // コンパイル中に別のワーカーが登録していれば、そのシェーダーを共有する。
            Thread::ScopedLock lock(m_CacheMutex);
            auto [it, bInserted] = m_Cache.try_emplace(cacheKey, std::move(cached));
            RecordShaderOwner(it->second.Owners);
            if (!bInserted)
            {
                return it->second.Shader;
            }
        }

        NORVES_LOG_INFO("ShaderManager", ("Loaded and compiled shader: " + filename).c_str());
        return shader;
    }

    void ShaderManager::BuildReloadSet(Span<const String> changedFiles, ShaderReloadSet &outSet) const
    {
        ShaderReloadInputs inputs;
        {
            Thread::ScopedLock lock(m_CacheMutex);
            for (const auto &[key, cached] : m_Cache)
            {
                inputs.Add(cached.Filename, cached.Dependencies);
            }
        }
        outSet = inputs.Build(changedFiles, m_ShaderDirectory);
    }

    void ShaderManager::BuildFullReloadSet(ShaderReloadSet& outSet) const
    {
        VariableArray<String> changedFiles;
        ShaderReloadInputs inputs;
        {
            Thread::ScopedLock lock(m_CacheMutex);
            changedFiles.reserve(m_Cache.size());
            for (const auto& [key, cached] : m_Cache)
            {
                changedFiles.push_back(BuildFullPath(cached.Filename));
                inputs.Add(cached.Filename, cached.Dependencies);
            }
        }
        outSet = inputs.Build(changedFiles, m_ShaderDirectory);
    }

    void ShaderManager::BuildReloadSetForShaders(Span<const String> shaderFilenames, ShaderReloadSet& outSet) const
    {
        // 依存先が共通でも、指定していないシェーダーには通知しない。
        VariableArray<String> changedFiles;
        ShaderReloadInputs inputs;
        {
            Thread::ScopedLock lock(m_CacheMutex);
            for (const String& filename : shaderFilenames)
            {
                const auto it = m_Cache.find(Identity(filename.c_str()));
                if (it == m_Cache.end())
                {
                    continue;
                }
                const CachedShader& cached = it->second;
                changedFiles.push_back(BuildFullPath(cached.Filename));
                inputs.Add(cached.Filename, cached.Dependencies);
            }
        }

        auto result = inputs.Build(changedFiles, m_ShaderDirectory);
        for (const String& filename : shaderFilenames)
        {
            if (!result.Contains(filename))
            {
                NORVES_LOG_WARNING("ShaderManager", ("リロードの通知対象に含まれていません: " + filename).c_str());
            }
        }
        outSet = std::move(result);
    }

    void ShaderManager::GetShaderOwners(const String& shaderFilename, VariableArray<String>& outOwners) const
    {
        const Identity cacheKey(shaderFilename.c_str());
        Thread::ScopedLock lock(m_CacheMutex);
        const auto it = m_Cache.find(cacheKey);
        if (it == m_Cache.end())
        {
            outOwners.clear();
            return;
        }
        outOwners = it->second.Owners;
    }

    uint32_t ShaderManager::ReloadAll()
    {
        return ReloadCachedShaders(nullptr);
    }

    uint32_t ShaderManager::ReloadShaders(const ShaderReloadSet &set)
    {
        return ReloadCachedShaders(&set);
    }

    void ShaderManager::ReloadShadersDetailed(const ShaderReloadSet& targets, ShaderReloadOutcome& outOutcome)
    {
        outOutcome = {};
        ReloadCachedShaders(&targets, &outOutcome);
        outOutcome.Generation = GetGeneration();
        std::sort(outOutcome.Rebuilt.begin(), outOutcome.Rebuilt.end());
        std::sort(outOutcome.Unchanged.begin(), outOutcome.Unchanged.end());
        std::sort(outOutcome.Failed.begin(), outOutcome.Failed.end(),
                  [](const ShaderReloadFailure& a, const ShaderReloadFailure& b)
                  {
                      return a.Filename < b.Filename;
                  });
    }

    uint32_t ShaderManager::ReloadCachedShaders(const ShaderReloadSet* set, ShaderReloadOutcome* outcome)
    {
        if (!m_bInitialized || !m_Device)
        {
            return 0;
        }

        uint32_t successCount = 0;
        bool bRebuilt = false;
        Thread::ScopedLock lock(m_CacheMutex);
        for (auto& [key, cached] : m_Cache)
        {
            if (set && !set->Contains(cached.Filename))
            {
                continue;
            }

            String errorMessage;
            const ReloadResult result = ReloadCachedShader(cached, errorMessage);
            if (result != ReloadResult::Failed)
            {
                ++successCount;
            }
            bRebuilt |= result == ReloadResult::Rebuilt;
            if (outcome)
            {
                ++outcome->TargetCount;
                switch (result)
                {
                case ReloadResult::Rebuilt:
                    outcome->Rebuilt.push_back(cached.Filename);
                    break;
                case ReloadResult::Unchanged:
                    outcome->Unchanged.push_back(cached.Filename);
                    break;
                case ReloadResult::Failed:
                    outcome->Failed.push_back({cached.Filename, std::move(errorMessage)});
                    break;
                }
            }
        }
        if (bRebuilt)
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

        Identity cacheKey(filename.c_str());
        Thread::ScopedLock lock(m_CacheMutex);
        auto it = m_Cache.find(cacheKey);
        if (it == m_Cache.end())
        {
            NORVES_LOG_WARNING("ShaderManager", ("キャッシュにシェーダーがありません: " + filename).c_str());
            return false;
        }

        String errorMessage;
        const ReloadResult result = ReloadCachedShader(it->second, errorMessage);
        if (result == ReloadResult::Rebuilt)
        {
            ++m_Generation;
        }
        return result != ReloadResult::Failed;
    }

    ShaderManager::ReloadResult ShaderManager::ReloadCachedShader(CachedShader& cached, String& errorMessage)
    {
        String fullPath = BuildFullPath(cached.Filename);
        auto *compiler = GetCompilerForFile(cached.Filename);
        if (!compiler)
        {
            errorMessage = "シェーダーに対応するコンパイラがありません: " + cached.Filename;
            NORVES_LOG_ERROR("ShaderManager", errorMessage.c_str());
            return ReloadResult::Failed;
        }

        UpdateShaderDependencies(fullPath, m_ShaderDirectory, cached.Dependencies);
        RHI::ShaderCompileResult compileResult = CompileShaderFile(
            compiler, fullPath, cached.Filename, m_ShaderDirectory,
            cached.Stage, cached.EntryPoint, !IsSlangFile(cached.Filename));

        if (!compileResult.bSuccess)
        {
            String errorLog = "シェーダーの再コンパイルに失敗しました [" + cached.Filename + "]: " + compileResult.ErrorMessage;
            NORVES_LOG_ERROR("ShaderManager", errorLog.c_str());
            errorMessage = std::move(compileResult.ErrorMessage);
            return ReloadResult::Failed;
        }

        const size_t byteCodeSize = compileResult.ByteCode.size();
        const uint64_t byteCodeHash = Asset::ComputeContentHash(compileResult.ByteCode);
        if (cached.ByteCodeSize == byteCodeSize && cached.ByteCodeHash == byteCodeHash)
        {
            NORVES_LOG_INFO("ShaderManager", ("中身が同じなので差し替えません: " + cached.Filename).c_str());
            return ReloadResult::Unchanged;
        }

        RHI::ShaderDesc shaderDesc;
        shaderDesc.stage = cached.Stage;
        shaderDesc.entryPoint = cached.EntryPoint;
        shaderDesc.byteCode = std::move(compileResult.ByteCode);

        auto newShader = m_Device->CreateShader(shaderDesc);
        if (!newShader)
        {
            errorMessage = "リロード時に RHI シェーダーを作成できません: " + cached.Filename;
            NORVES_LOG_ERROR("ShaderManager", errorMessage.c_str());
            return ReloadResult::Failed;
        }

        cached.Shader = newShader;
        cached.ByteCodeSize = byteCodeSize;
        cached.ByteCodeHash = byteCodeHash;
        NORVES_LOG_INFO("ShaderManager", ("シェーダーを差し替えました: " + cached.Filename).c_str());
        return ReloadResult::Rebuilt;
    }

    void ShaderManager::ClearCache()
    {
        Thread::ScopedLock lock(m_CacheMutex);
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
            NORVES_LOG_INFO("ShaderManager", "Slang compiler set - .slang shader compilation enabled");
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
