#pragma once

#include "RHI/IShaderCompiler.h"
#include "RHI/RHITypes.h"
#include "Container/Containers.h"
#include "Container/PointerTypes.h"
#include "Debug/DebugConfig.h"
#include "Text/IdentityPool.h"
#include "Thread/Mutex.h"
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
    class ShaderReloadSet;

    struct ShaderReloadFailure
    {
        String Filename;
        String ErrorMessage;
    };

    /**
     * @brief 再コンパイルを試みたシェーダーの結果。各一覧はファイル名順で重複しない。
     * ステージやエントリーポイントの違う同じファイルは 1 件に数える。
     */
    struct ShaderReloadOutcome
    {
        uint64_t Generation = 0;  // 処理後の世代番号
        uint32_t TargetCount = 0; // 再コンパイルを試みたファイルの数
        VariableArray<String> Rebuilt;
        VariableArray<String> Unchanged;
        VariableArray<ShaderReloadFailure> Failed;
    };

    /** @brief このスレッドでシェーダーを読むパスの名前を指定する。名前は区間の終わりまで有効な文字列を渡す。 */
    class ShaderLoadOwnerScope
    {
    public:
#if NORVES_BUILD_DEVELOPMENT
        explicit ShaderLoadOwnerScope(const char* ownerName);
        ~ShaderLoadOwnerScope();
#else
        explicit ShaderLoadOwnerScope(const char*) {}
#endif
        ShaderLoadOwnerScope(const ShaderLoadOwnerScope&) = delete;
        ShaderLoadOwnerScope& operator=(const ShaderLoadOwnerScope&) = delete;

#if NORVES_BUILD_DEVELOPMENT
    private:
        const char* m_PreviousOwner;
#endif
    };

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
     * BuildReloadSet() で include の依存から対象を求め、ReloadShaders() で再コンパイルできる。
     * 1 回のリロードで 1 件以上を差し替えると、GetGeneration() の値が 1 増える。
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

        /** @brief 変更されたファイルに依存するキャッシュ内のシェーダーを集める。 */
        void BuildReloadSet(Span<const String> changedFiles, ShaderReloadSet &outSet) const;

        /** @brief キャッシュ内の全シェーダーを対象にする。 */
        void BuildFullReloadSet(ShaderReloadSet& outSet) const;

        /** @brief 指定した名前のうち、キャッシュにあるシェーダーだけを集める。 */
        void BuildReloadSetForShaders(Span<const String> shaderFilenames, ShaderReloadSet& outSet) const;

        /** @brief 指定したシェーダーを再コンパイルし、中身が同じものも含めて成功件数を返す。 */
        uint32_t ReloadShaders(const ShaderReloadSet &set);

        /** @brief フレーム境界で再コンパイルし、差し替えたもの、中身が同じもの、失敗したものを返す。 */
        void ReloadShadersDetailed(const ShaderReloadSet& targets, ShaderReloadOutcome& outOutcome);

#if NORVES_BUILD_DEVELOPMENT
        /** @brief このファイルのシェーダーを読み込んだパスの名前を、ステージとエントリーポイントをまたいで重複なく返す。 */
        void GetShaderOwners(const String& shaderFilename, VariableArray<String>& outOwners) const;
#endif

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
            size_t ByteCodeSize = 0;
            uint64_t ByteCodeHash = 0;
#if NORVES_BUILD_DEVELOPMENT
            VariableArray<String> Owners;
#endif
            VariableArray<String> Dependencies; // 前回すべて収集できた本体と include 先のパス
        };

        enum class ReloadResult
        {
            Rebuilt,
            Unchanged,
            Failed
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
        /** @brief 失敗したとき、outErrorMessage が空ポインタでなければエラー文を入れる。 */
        LoadResult LoadFromSource(const String &filename, RHI::ShaderDesc &desc, bool bReload,
                                  String *outErrorMessage = nullptr) const;
        /** @brief set が空ポインタなら全件を対象にする。 */
        uint32_t ReloadCachedShaders(const ShaderReloadSet* set, ShaderReloadOutcome* outcome = nullptr);
        ReloadResult ReloadCachedShader(CachedShader& cached, String& errorMessage);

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
        // シェーダーキャッシュと読み込みの記録のすべての読み書きを保護する。
        mutable Thread::Mutex m_CacheMutex;
        ShaderLoadOptions m_LoadOptions;
        String m_Toolchain;
        String m_VariantFingerprint;
        uint64_t m_ToolchainHash = 0;
        uint64_t m_VariantHash = 0;
        TUniquePtr<ShaderBundle> m_Bundle; // 読み込みと変体の照合に成功した場合だけ保持する。
        TUniquePtr<ShaderDiskCache> m_DiskCache;
        UnorderedMap<Identity, CachedShader, Identity::Hasher> m_Cache;
        uint64_t m_Generation = 0;
        bool m_bInitialized = false;
    };

} // namespace NorvesLib::Core::Rendering
