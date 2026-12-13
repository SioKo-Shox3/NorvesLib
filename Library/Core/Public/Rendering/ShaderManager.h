#pragma once

#include "RHI/IShaderCompiler.h"
#include "RHI/RHITypes.h"
#include "Container/Containers.h"
#include "Container/PointerTypes.h"
#include "Text/IdentityPool.h"
#include <cstdint>

using namespace NorvesLib::Core::Container;

namespace NorvesLib::RHI
{
    class IDevice;
    class IShader;
} // namespace NorvesLib::RHI

namespace NorvesLib::Core::Rendering
{

    class ShaderReloadSet;

    /**
     * @brief シェーダーマネージャー
     *
     * シェーダーアセットの読み込み・コンパイル・キャッシュを管理します。
     * GLSLソースファイルをランタイムでSPIR-Vにコンパイルし、
     * RHIシェーダーオブジェクトを生成して返します。
     *
     * アセットパス:
     * - ベースディレクトリからの相対パスでシェーダーを指定
     * - 例: "gbuffer.vert", "lighting.frag"
     *
     * シェーダーキャッシュ:
     * - 同一のシェーダーファイルは初回コンパイル後キャッシュされます
     * - ReloadAll() で全シェーダーを強制再コンパイルできます
     * - BuildReloadSet() で include の依存から対象を求め、ReloadShaders() で再コンパイルできます
     * - 1 回のリロードで 1 件以上を差し替えると、GetGeneration() の値が 1 増えます
     *
     * 使用例:
     * ```cpp
     * ShaderManager shaderMgr;
     * shaderMgr.Initialize(device, "Assets/Shaders");
     *
     * auto vertShader = shaderMgr.LoadShader("gbuffer.vert", ShaderStage::Vertex);
     * auto fragShader = shaderMgr.LoadShader("gbuffer.frag", ShaderStage::Pixel);
     * ```
     */
    class ShaderManager
    {
    public:
        ShaderManager() = default;
        ~ShaderManager() = default;

        /**
         * @brief 初期化
         * @param device RHIデバイス
         * @param shaderDirectory シェーダーアセットのベースディレクトリ
         * @return 初期化成功時true
         */
        bool Initialize(RHI::IDevice *device, const String &shaderDirectory);

        /**
         * @brief Slangコンパイラを設定（Neural Shaders用）
         *
         * DeviceCapabilitiesでCooperative Vectorが有効な場合にのみ呼ばれます。
         * .slang ファイルはこのコンパイラで処理されます。
         * @param slangCompiler Slangコンパイラ
         */
        void SetSlangCompiler(const RHI::ShaderCompilerPtr &slangCompiler);

        /**
         * @brief Slangコンパイラが利用可能か
         */
        bool HasSlangCompiler() const { return m_SlangCompiler != nullptr; }

        /**
         * @brief 終了処理
         */
        void Shutdown();

        /**
         * @brief シェーダーファイルからRHIシェーダーを取得（キャッシュあり）
         * @param filename エンジンのシェーダー置き場からの相対パス、または絶対パス
         * @details 絶対パスはそのまま読み、include は常にエンジンのシェーダー置き場から解決する。
         * @param stage シェーダーステージ
         * @param entryPoint エントリーポイント名
         * @return RHIシェーダー（失敗時nullptr）
         */
        TSharedPtr<RHI::IShader> LoadShader(
            const String &filename,
            RHI::ShaderStage stage,
            const String &entryPoint = "main");

        /**
         * @brief 全キャッシュシェーダーを再コンパイル
         * @return 再コンパイル成功数
         */
        uint32_t ReloadAll();

        /**
         * @brief 特定シェーダーを再コンパイル
         * @param filename シェーダーファイル名
         * @return 成功時true
         */
        bool ReloadShader(const String &filename);

        /** @brief 変更されたファイルに依存するキャッシュ内のシェーダーを集める。 */
        void BuildReloadSet(Span<const String> changedFiles, ShaderReloadSet &outSet) const;

        /** @brief 指定したシェーダーだけを再コンパイルし、差し替えた件数を返す。 */
        uint32_t ReloadShaders(const ShaderReloadSet &set);

        /** @brief 1 件以上のシェーダーを差し替えたリロードの回数を返す。 */
        uint64_t GetGeneration() const { return m_Generation; }

        /**
         * @brief シェーダーキャッシュをクリア
         */
        void ClearCache();

        /**
         * @brief シェーダーベースディレクトリを取得
         */
        const String &GetShaderDirectory() const { return m_ShaderDirectory; }

        /**
         * @brief シェーダーベースディレクトリを変更
         */
        void SetShaderDirectory(const String &directory) { m_ShaderDirectory = directory; }

    private:
        /** @brief キャッシュエントリ */
        struct CachedShader
        {
            TSharedPtr<RHI::IShader> Shader;
            RHI::ShaderStage Stage;
            String EntryPoint;
            String Filename;
            VariableArray<String> Dependencies; // 前回すべて収集できた本体と include 先のパス
        };

        /** @brief set が空ポインタなら全件を対象にする。 */
        uint32_t ReloadCachedShaders(const ShaderReloadSet *set);
        bool ReloadCachedShader(CachedShader &cached);

        /** @brief フルパスを構築 */
        String BuildFullPath(const String &filename) const;

        /** @brief ファイル拡張子がSlangかどうか判定 */
        bool IsSlangFile(const String &filename) const;

        /** @brief ファイルに対応するコンパイラを取得 */
        RHI::IShaderCompiler *GetCompilerForFile(const String &filename) const;

        RHI::IDevice *m_Device = nullptr;
        String m_ShaderDirectory;
        RHI::ShaderCompilerPtr m_Compiler;      // GLSL用（shaderc）
        RHI::ShaderCompilerPtr m_SlangCompiler; // Slang用（Neural Shaders）
        UnorderedMap<Identity, CachedShader, Identity::Hasher> m_Cache;
        uint64_t m_Generation = 0;
        bool m_bInitialized = false;
    };

} // namespace NorvesLib::Core::Rendering
