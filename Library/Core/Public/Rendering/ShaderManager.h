#pragma once

#include "RHI/IShaderCompiler.h"
#include "RHI/RHITypes.h"
#include "Container/Containers.h"
#include "Container/PointerTypes.h"
#include "Debug/DebugConfig.h"
#include "Text/IdentityPool.h"
#include <cstdint>

using namespace NorvesLib::Core::Container;

namespace NorvesLib::RHI
{
    class IDevice;
    class IShader;
    struct ShaderDesc;
} // namespace NorvesLib::RHI

namespace NorvesLib::Core::Rendering
{

    class ShaderBundle;
    class ShaderDiskCache;

    /** @brief シェーダーの読み込み先と開発用の記録先。 */
    struct ShaderLoadOptions
    {
        /** @brief バンドルにないシェーダーの読み込みを失敗にする。 */
        bool bBundleRequired = false;
        /** @brief 開発ビルドで要求されたシェーダーの一覧を書き出す .json ファイルのパス。空なら記録しない。 */
        String RecordManifestPath;
        /** @brief 空ならシェーダーディレクトリの shaders.nvspv を使う。 */
        String BundlePath;
        /** @brief 空なら実行ファイルの隣の ShaderCache を使い、その場所が不明なら無効にする。 */
        String DiskCacheDirectory;
    };

    /**
     * @brief シェーダーをバンドル、ディスクキャッシュ、ソースの順に読み込む。
     *
     * ファイル、ステージ、エントリーポイントごとに RHI シェーダーを保持する。
     * 再読み込み時はバンドルを使わず、ソースの内容に応じてコンパイルする。
     */
    class ShaderManager
    {
    public:
        ShaderManager();
        ~ShaderManager();
        ShaderManager(const ShaderManager &) = delete;
        ShaderManager &operator=(const ShaderManager &) = delete;

        /** @brief Initialize の前に読み込み設定を渡す。 */
        void SetLoadOptions(const ShaderLoadOptions &options);

        /** @brief Windows の起動引数からバンドルの必須指定と開発用の記録先を読む。 */
        static ShaderLoadOptions ReadLoadOptionsFromProcessCommandLine();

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
         * @brief キャッシュ内の全シェーダーを再読み込み
         * @return 再読み込み成功数
         */
        uint32_t ReloadAll();

        /**
         * @brief 指定したファイルの全ステージとエントリーポイントを再読み込み
         * @param filename シェーダーファイル名
         * @return 成功時true
         */
        bool ReloadShader(const String &filename);

        /**
         * @brief シェーダーキャッシュをクリア
         */
        void ClearCache();

        /**
         * @brief シェーダーベースディレクトリを取得
         */
        const String &GetShaderDirectory() const { return m_ShaderDirectory; }

        /**
         * @brief シェーダーの読み込み先を変更し、空でないパスの末尾に区切りがなければ / を補う。
         *
         * 初期化前はパスだけを設定する。初期化後はメモリ上のキャッシュを消し、
         * 新しいディレクトリで shaders.nvspv を探し直す。BundlePath で指定したバンドルは保持する。
         */
        void SetShaderDirectory(const String &directory);

    private:
        /** @brief キャッシュエントリ */
        struct CachedShader
        {
            TSharedPtr<RHI::IShader> Shader;
            RHI::ShaderStage Stage;
            String EntryPoint;
            String Filename;
        };

        enum class LoadResult
        {
            Failed,
            BundleHit,
            CacheHit,
            Compiled
        };

        void InitializeDiskCache();
        void LoadBundle();
        void TryLoadBundle();
        LoadResult LoadFromSource(const String &filename, RHI::ShaderDesc &desc, bool bReload) const;
        bool ReloadCachedShader(CachedShader &cached);

#if NORVES_ENABLE_LOGGING
        struct RecordedShader
        {
            String Filename;
            String Stage;
            String EntryPoint;

            bool operator<(const RecordedShader &other) const;
        };

        void WriteRecordedManifest() const;
        Set<RecordedShader> m_RecordedShaders;
#endif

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
        ShaderLoadOptions m_LoadOptions;
        String m_Toolchain;
        String m_VariantFingerprint;
        uint64_t m_ToolchainHash = 0;
        uint64_t m_VariantHash = 0;
        TUniquePtr<ShaderBundle> m_Bundle; // 読み込みと変体の照合に成功した場合だけ保持する。
        TUniquePtr<ShaderDiskCache> m_DiskCache;
        UnorderedMap<Identity, CachedShader, Identity::Hasher> m_Cache;
        bool m_bInitialized = false;
    };

} // namespace NorvesLib::Core::Rendering
