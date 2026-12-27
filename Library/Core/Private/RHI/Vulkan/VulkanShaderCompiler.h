#pragma once

#include "RHI/IShaderCompiler.h"
#include "Container/Containers.h"

namespace NorvesLib::RHI::Vulkan
{
    // 明示的なusing宣言
    using ::NorvesLib::Core::Container::String;
    using ::NorvesLib::Core::Container::VariableArray;

    /**
     * @brief CompileFromSource の対象環境、最適化、定義など出力を変える設定を変更したら手動で 1 上げる。
     * ディスクキャッシュとバンドルの指紋が変わり、キャッシュの古い SPIR-V を使わなくなる。
     */
    inline constexpr uint32_t ShaderCompileOptionsRevision = 1;

    /**
     * @brief Vulkan向けシェーダーコンパイラ実装
     *
     * shaderc (Vulkan SDK同梱)を使用してGLSLソースコードを
     * SPIR-Vバイトコードにランタイムでコンパイルします。
     */
    class VulkanShaderCompiler : public IShaderCompiler
    {
    public:
        VulkanShaderCompiler();
        ~VulkanShaderCompiler() override;

        // コピー禁止
        VulkanShaderCompiler(const VulkanShaderCompiler &) = delete;
        VulkanShaderCompiler &operator=(const VulkanShaderCompiler &) = delete;

        // IShaderCompiler実装
        ShaderCompilerFingerprint GetFingerprint() const override;

        ShaderCompileResult CompileFromSource(
            const String &source,
            ShaderStage stage,
            const String &filename = "shader",
            const String &entryPoint = "main") override;

        ShaderCompileResult CompileFromFile(
            const String &filePath,
            ShaderStage stage,
            const String &entryPoint = "main") override;

        /**
         * @brief sparse テクスチャの常駐を問い合わせるシェーダーを有効にするか
         *
         * 有効にすると、シェーダーへ NORVES_SPARSE_RESIDENCY_SHADING を定義する。材質のシェーダーは
         * これが定義されているときだけ GL_ARB_sparse_texture2 を使う（SPIR-V の SparseResidency は
         * デバイスの shaderResourceResidency が有効なときだけ使えるため）。
         */
        void SetSparseResidencyShadingEnabled(bool bEnabled) { m_bSparseResidencyShading = bEnabled; }

        /**
         * @brief VT の要求（フィードバック）を書くシェーダーを有効にするか
         *
         * 有効にすると、シェーダーへ NORVES_VT_FEEDBACK を定義する。材質のシェーダーはこれが定義されているときだけ
         * 要求のバッファ（storage buffer）へ書く（デバイスの fragmentStoresAndAtomics が有効なときだけ使えるため）。
         */
        void SetVirtualTextureFeedbackEnabled(bool bEnabled) { m_bVirtualTextureFeedback = bEnabled; }

        /**
         * @brief 太陽の VSM の照明が読み出しの統計（逃げた標本の数）を storage buffer へ数えるシェーダーを有効にするか
         *
         * 有効にすると、シェーダーへ NORVES_VSM_STATS を定義する。VT のフィードバック（NORVES_VT_FEEDBACK。sparse が要る）とは
         * 独立で、フラグメントシェーダーの storage の書き込みとアトミックが使えるデバイス（VSM が使える条件）なら有効にできる。
         */
        void SetVsmLightingStatsEnabled(bool bEnabled) { m_bVsmLightingStats = bEnabled; }

    private:
        struct MacroDefinition
        {
            const char* Name;
            const char* Value;
        };

        VariableArray<MacroDefinition> GetMacroDefinitions() const;

        /** @brief NORVES_SPARSE_RESIDENCY_SHADING を定義するか */
        bool m_bSparseResidencyShading = false;

        /** @brief NORVES_VT_FEEDBACK を定義するか */
        bool m_bVirtualTextureFeedback = false;

        /** @brief NORVES_VSM_STATS を定義するか */
        bool m_bVsmLightingStats = false;

        /** @brief shaderc内部コンパイラハンドル（<shaderc/shaderc.hpp>への依存をヘッダーに出さない） */
        void *m_Compiler = nullptr;
    };

} // namespace NorvesLib::RHI::Vulkan
