#include "VulkanShaderCompiler.h"
#include "Logging/LogMacros.h"
#include "Platform/PlatformFile.h"

#include <cstdio>
#include <cstring>
#include <string>

#include <shaderc/shaderc.hpp>
#include <vulkan/vulkan_core.h>

namespace NorvesLib::RHI::Vulkan
{
    namespace
    {
        constexpr auto TargetEnvironment = shaderc_target_env_vulkan;
        constexpr auto TargetVersion = shaderc_env_version_vulkan_1_2;
        constexpr auto OptimizationLevel = shaderc_optimization_level_performance;

        constexpr const char* GetEnvironmentName(shaderc_target_env environment, shaderc_env_version version)
        {
            if (environment != shaderc_target_env_vulkan)
            {
                return nullptr;
            }

            switch (version)
            {
            case shaderc_env_version_vulkan_1_0:
                return "vulkan1.0";
            case shaderc_env_version_vulkan_1_1:
                return "vulkan1.1";
            case shaderc_env_version_vulkan_1_2:
                return "vulkan1.2";
#if defined(VK_VERSION_1_3)
            case shaderc_env_version_vulkan_1_3:
                return "vulkan1.3";
#endif
#if defined(VK_VERSION_1_4)
            case shaderc_env_version_vulkan_1_4:
                return "vulkan1.4";
#endif
            default:
                return nullptr;
            }
        }

        constexpr const char* GetOptimizationName(shaderc_optimization_level level)
        {
            switch (level)
            {
            case shaderc_optimization_level_zero:
                return "zero";
            case shaderc_optimization_level_size:
                return "size";
            case shaderc_optimization_level_performance:
                return "performance";
            default:
                return nullptr;
            }
        }
    }

    // ========================================
    // ヘルパー: ShaderStage → shaderc_shader_kind 変換
    // ========================================
    static shaderc_shader_kind ToShadercKind(ShaderStage stage)
    {
        switch (stage)
        {
        case ShaderStage::Vertex:
            return shaderc_vertex_shader;
        case ShaderStage::Pixel:
            return shaderc_fragment_shader;
        case ShaderStage::Geometry:
            return shaderc_geometry_shader;
        case ShaderStage::Hull:
            return shaderc_tess_control_shader;
        case ShaderStage::Domain:
            return shaderc_tess_evaluation_shader;
        case ShaderStage::Compute:
            return shaderc_compute_shader;
        case ShaderStage::RayGen:
            return shaderc_raygen_shader;
        case ShaderStage::Miss:
            return shaderc_miss_shader;
        case ShaderStage::ClosestHit:
            return shaderc_closesthit_shader;
        case ShaderStage::AnyHit:
            return shaderc_anyhit_shader;
        case ShaderStage::Intersection:
            return shaderc_intersection_shader;
        case ShaderStage::Callable:
            return shaderc_callable_shader;
        default:
            return shaderc_glsl_infer_from_source;
        }
    }

    // ========================================
    // VulkanShaderCompiler
    // ========================================

    VulkanShaderCompiler::VulkanShaderCompiler()
    {
        m_Compiler = new shaderc::Compiler();
    }

    VulkanShaderCompiler::~VulkanShaderCompiler()
    {
        if (m_Compiler)
        {
            delete static_cast<shaderc::Compiler *>(m_Compiler);
            m_Compiler = nullptr;
        }
    }

    VariableArray<VulkanShaderCompiler::MacroDefinition> VulkanShaderCompiler::GetMacroDefinitions() const
    {
        VariableArray<MacroDefinition> definitions;
        definitions.reserve(3);
        if (m_bSparseResidencyShading)
        {
            definitions.push_back({"NORVES_SPARSE_RESIDENCY_SHADING", "1"});
        }
        if (m_bVirtualTextureFeedback)
        {
            definitions.push_back({"NORVES_VT_FEEDBACK", "1"});
        }
        if (m_bVsmLightingStats)
        {
            definitions.push_back({"NORVES_VSM_STATS", "1"});
        }
        return definitions;
    }

    ShaderCompilerFingerprint VulkanShaderCompiler::GetFingerprint() const
    {
        unsigned int version = 0;
        unsigned int revision = 0;
        shaderc_get_spv_version(&version, &revision);

        char toolchain[128];
        std::snprintf(toolchain, sizeof(toolchain), "shaderc;spv=%u.%u;vk_header=%u;options_rev=%u",
                      version, revision, static_cast<unsigned int>(VK_HEADER_VERSION), ShaderCompileOptionsRevision);

        // 新しい設定に名前がなければ、同じ指紋を使い回さずビルド時に検出する。
        constexpr auto environment = GetEnvironmentName(TargetEnvironment, TargetVersion);
        constexpr auto optimization = GetOptimizationName(OptimizationLevel);
        static_assert(environment != nullptr && optimization != nullptr);

        ShaderCompilerFingerprint fingerprint;
        fingerprint.Toolchain = toolchain;
        fingerprint.Variant = "glsl;env=";
        fingerprint.Variant += environment;
        fingerprint.Variant += ";opt=";
        fingerprint.Variant += optimization;
        fingerprint.Variant += ";defines=";

        const auto definitions = GetMacroDefinitions();
        for (size_t i = 0; i < definitions.size(); ++i)
        {
            if (i != 0)
            {
                fingerprint.Variant += ',';
            }
            fingerprint.Variant += definitions[i].Name;
            fingerprint.Variant += '=';
            fingerprint.Variant += definitions[i].Value;
        }
        return fingerprint;
    }

    ShaderCompileResult VulkanShaderCompiler::CompileFromSource(
        const String &source,
        ShaderStage stage,
        const String &filename,
        const String &entryPoint)
    {
        ShaderCompileResult result;

        if (!m_Compiler)
        {
            result.bSuccess = false;
            result.ErrorMessage = "VulkanShaderCompiler: Compiler not initialized";
            NORVES_LOG_ERROR("ShaderCompiler", "Compiler not initialized");
            return result;
        }

        auto *compiler = static_cast<shaderc::Compiler *>(m_Compiler);

        shaderc::CompileOptions options;
        options.SetTargetEnvironment(TargetEnvironment, TargetVersion);
        options.SetOptimizationLevel(OptimizationLevel);
        for (const auto& definition : GetMacroDefinitions())
        {
            options.AddMacroDefinition(definition.Name, definition.Value);
        }

        shaderc_shader_kind kind = ToShadercKind(stage);

        shaderc::SpvCompilationResult module = compiler->CompileGlslToSpv(
            source.c_str(), source.size(),
            kind,
            filename.c_str(),
            entryPoint.c_str(),
            options);

        if (module.GetCompilationStatus() != shaderc_compilation_status_success)
        {
            result.bSuccess = false;
            result.ErrorMessage = module.GetErrorMessage().c_str();
            String errorLog = "Failed to compile shader [" + filename + "]: " + result.ErrorMessage;
            NORVES_LOG_ERROR("ShaderCompiler", errorLog.c_str());
            return result;
        }

        // SPIR-Vバイトコードをコピー（uint32_t → uint8_t変換）
        const uint32_t *spirvBegin = module.cbegin();
        const uint32_t *spirvEnd = module.cend();
        size_t spirvSizeBytes = (spirvEnd - spirvBegin) * sizeof(uint32_t);

        result.ByteCode.resize(spirvSizeBytes);
        std::memcpy(result.ByteCode.data(), spirvBegin, spirvSizeBytes);
        result.bSuccess = true;

        if (module.GetNumWarnings() > 0)
        {
            String warnMsg = "Shader [" + filename + "] compiled with warnings: " + String(module.GetErrorMessage().c_str());
            NORVES_LOG_WARNING("ShaderCompiler", warnMsg.c_str());
        }

        NORVES_LOG_DEBUG("ShaderCompiler", ("Compiled shader: " + filename).c_str());

        return result;
    }

    ShaderCompileResult VulkanShaderCompiler::CompileFromFile(
        const String &filePath,
        ShaderStage stage,
        const String &entryPoint)
    {
        ShaderCompileResult result;

        // ファイル読み込み
        VariableArray<uint8_t> bytes;
        if (!Core::Platform::ReadFileBytes(filePath, bytes).bSuccess)
        {
            result.bSuccess = false;
            result.ErrorMessage = "シェーダーファイルを開けません: " + filePath;
            NORVES_LOG_ERROR("ShaderCompiler", result.ErrorMessage.c_str());
            return result;
        }

        std::string rawSource(bytes.empty() ? "" : reinterpret_cast<const char*>(bytes.data()), bytes.size());

        // UTF-8 BOM (0xEF 0xBB 0xBF) をスキップ
        if (rawSource.size() >= 3 &&
            static_cast<unsigned char>(rawSource[0]) == 0xEF &&
            static_cast<unsigned char>(rawSource[1]) == 0xBB &&
            static_cast<unsigned char>(rawSource[2]) == 0xBF)
        {
            rawSource = rawSource.substr(3);
        }

        String source = rawSource.c_str();

        // ファイル名を抽出（パスの最後の部分）
        String filename = filePath;
        auto lastSlash = filePath.FindLast('/');
        auto lastBackslash = filePath.FindLast('\\');
        size_t pos = String::npos;
        if (lastSlash != String::npos && lastBackslash != String::npos)
        {
            pos = (lastSlash > lastBackslash) ? lastSlash : lastBackslash;
        }
        else if (lastSlash != String::npos)
        {
            pos = lastSlash;
        }
        else if (lastBackslash != String::npos)
        {
            pos = lastBackslash;
        }

        if (pos != String::npos)
        {
            filename = filePath.substr(pos + 1);
        }

        return CompileFromSource(source, stage, filename, entryPoint);
    }

} // namespace NorvesLib::RHI::Vulkan
