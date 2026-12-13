#include "Rendering/ShaderManager.h"
#include "Rendering/DepthConvention.h"
#include "RHI/IDevice.h"
#include "RHI/IShader.h"
#include "RHI/IShaderCompiler.h"
#include "Logging/LogMacros.h"
#include "ShaderReloadSet.h"

namespace NorvesLib::Core::Rendering
{
    namespace
    {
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
        auto it = m_Cache.find(cacheKey);
        if (it != m_Cache.end())
        {
            return it->second.Shader;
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
        UpdateShaderDependencies(fullPath, m_ShaderDirectory, cached.Dependencies);
        m_Cache[cacheKey] = std::move(cached);

        NORVES_LOG_INFO("ShaderManager", ("Loaded and compiled shader: " + filename).c_str());
        return shader;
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

        Identity cacheKey(filename.c_str());
        auto it = m_Cache.find(cacheKey);
        if (it == m_Cache.end())
        {
            NORVES_LOG_WARNING("ShaderManager", ("キャッシュにシェーダーがありません: " + filename).c_str());
            return false;
        }

        if (!ReloadCachedShader(it->second))
        {
            return false;
        }
        ++m_Generation;
        return true;
    }

    bool ShaderManager::ReloadCachedShader(CachedShader &cached)
    {
        String fullPath = BuildFullPath(cached.Filename);
        auto *compiler = GetCompilerForFile(cached.Filename);
        if (!compiler)
        {
            NORVES_LOG_ERROR("ShaderManager", ("シェーダーに対応するコンパイラがありません: " + cached.Filename).c_str());
            return false;
        }

        UpdateShaderDependencies(fullPath, m_ShaderDirectory, cached.Dependencies);
        RHI::ShaderCompileResult compileResult = CompileShaderFile(
            compiler, fullPath, cached.Filename, m_ShaderDirectory,
            cached.Stage, cached.EntryPoint, !IsSlangFile(cached.Filename));

        if (!compileResult.bSuccess)
        {
            String errorLog = "シェーダーの再コンパイルに失敗しました [" + cached.Filename + "]: " + compileResult.ErrorMessage;
            NORVES_LOG_ERROR("ShaderManager", errorLog.c_str());
            return false;
        }

        RHI::ShaderDesc shaderDesc;
        shaderDesc.stage = cached.Stage;
        shaderDesc.entryPoint = cached.EntryPoint;
        shaderDesc.byteCode = std::move(compileResult.ByteCode);

        auto newShader = m_Device->CreateShader(shaderDesc);
        if (!newShader)
        {
            NORVES_LOG_ERROR("ShaderManager", ("リロード時に RHI シェーダーを作成できません: " + cached.Filename).c_str());
            return false;
        }

        cached.Shader = newShader;
        NORVES_LOG_INFO("ShaderManager", ("シェーダーを差し替えました: " + cached.Filename).c_str());
        return true;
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
