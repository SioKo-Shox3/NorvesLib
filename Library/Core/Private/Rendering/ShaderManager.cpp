#include "Rendering/ShaderManager.h"
#include "Rendering/DepthConvention.h"
#include "Rendering/ShaderSourceExpander.h"
#include "RHI/IDevice.h"
#include "RHI/IShader.h"
#include "RHI/IShaderCompiler.h"
#include "Logging/LogMacros.h"

namespace NorvesLib::Core::Rendering
{
    namespace
    {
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
            if (!ShaderSourceExpander::BuildShaderCompileSource(
                    fullPath, shaderDirectory, DepthConvention::GetMode(), source, result.ErrorMessage))
            {
                result.bSuccess = false;
                return result;
            }

            return compiler->CompileFromSource(
                source, stage, ShaderSourceExpander::GetShaderSourceName(filename), entryPoint);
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
        m_Cache[cacheKey] = std::move(cached);

        NORVES_LOG_INFO("ShaderManager", ("Loaded and compiled shader: " + filename).c_str());
        return shader;
    }

    uint32_t ShaderManager::ReloadAll()
    {
        if (!m_bInitialized || !m_Device)
        {
            return 0;
        }

        uint32_t successCount = 0;

        // キャッシュ内の全シェーダーを再コンパイル
        for (auto &[key, cached] : m_Cache)
        {
            String fullPath = BuildFullPath(cached.Filename);
            RHI::ShaderCompileResult compileResult = CompileShaderFile(
                m_Compiler.get(), fullPath, cached.Filename, m_ShaderDirectory,
                cached.Stage, cached.EntryPoint, !IsSlangFile(cached.Filename));

            if (!compileResult.bSuccess)
            {
                String errorLog = "Failed to reload shader [" + cached.Filename + "]: " + compileResult.ErrorMessage;
                NORVES_LOG_ERROR("ShaderManager", errorLog.c_str());
                continue;
            }

            RHI::ShaderDesc shaderDesc;
            shaderDesc.stage = cached.Stage;
            shaderDesc.entryPoint = cached.EntryPoint;
            shaderDesc.byteCode = std::move(compileResult.ByteCode);

            auto newShader = m_Device->CreateShader(shaderDesc);
            if (newShader)
            {
                cached.Shader = newShader;
                successCount++;
                NORVES_LOG_INFO("ShaderManager", ("Reloaded shader: " + cached.Filename).c_str());
            }
            else
            {
                NORVES_LOG_ERROR("ShaderManager", ("Failed to create RHI shader on reload: " + cached.Filename).c_str());
            }
        }

        NORVES_LOG_INFO("ShaderManager", "Shader reload completed");
        return successCount;
    }

    bool ShaderManager::ReloadShader(const String &filename)
    {
        Identity cacheKey(filename.c_str());
        auto it = m_Cache.find(cacheKey);
        if (it == m_Cache.end())
        {
            NORVES_LOG_WARNING("ShaderManager", ("Shader not in cache, loading fresh: " + filename).c_str());
            return false;
        }

        auto &cached = it->second;
        String fullPath = BuildFullPath(cached.Filename);
        auto *compiler = GetCompilerForFile(cached.Filename);
        if (!compiler)
        {
            NORVES_LOG_ERROR("ShaderManager", ("No suitable compiler for: " + cached.Filename).c_str());
            return false;
        }

        RHI::ShaderCompileResult compileResult = CompileShaderFile(
            compiler, fullPath, cached.Filename, m_ShaderDirectory,
            cached.Stage, cached.EntryPoint, !IsSlangFile(cached.Filename));

        if (!compileResult.bSuccess)
        {
            String errorLog = "Failed to reload shader [" + cached.Filename + "]: " + compileResult.ErrorMessage;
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
            NORVES_LOG_ERROR("ShaderManager", ("Failed to create RHI shader on reload: " + cached.Filename).c_str());
            return false;
        }

        cached.Shader = newShader;
        NORVES_LOG_INFO("ShaderManager", ("Reloaded shader: " + cached.Filename).c_str());
        return true;
    }

    void ShaderManager::ClearCache()
    {
        m_Cache.clear();
    }

    String ShaderManager::BuildFullPath(const String &filename) const
    {
        if (!filename.empty() &&
            (filename[0] == '/' || filename[0] == '\\' || (filename.size() >= 2 && filename[1] == ':')))
        {
            return filename;
        }
        return m_ShaderDirectory + filename;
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
        // .slang 拡張子を判定
        const String slangExt = ".slang";
        if (filename.size() >= slangExt.size())
        {
            return filename.substr(filename.size() - slangExt.size()) == slangExt;
        }
        return false;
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
