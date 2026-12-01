#pragma once

// 資産・シェーダー・cook の出力・ユーザーデータの実行時の場所を、起動引数・環境変数・実行ファイルのディレクトリ・
// 開発の構成のコンパイル時の定義から決める値の型。GEngine のメンバとして持ち、シングルトンにしない。

#include "Container/String.h"
#include "Container/VariableArray.h"
#include <cstdint>

namespace NorvesLib::Core::Platform
{
    /** @brief 実行時の場所がどこから決まったか */
    enum class RuntimePathSource : uint8_t
    {
        None,               ///< 決まらなかった(空)
        Argument,           ///< 起動引数
        Environment,        ///< 環境変数
        ExecutableRelative, ///< 実行ファイルの隣
        Development,        ///< 開発の構成のコンパイル時の定義
        UserProfile,        ///< %LOCALAPPDATA%/NorvesLib/<appName>/
        Temporary,          ///< %TEMP%/NorvesLib/<appName>/
    };

    /** @brief ログに出す英語のキーを返す */
    const char* ToString(RuntimePathSource source);

    /** @brief 実行時の場所を決めるための入力。試験では値で組み立てて Resolve に渡す */
    struct RuntimePathInputs
    {
        Container::String ExecutableDirectory;             ///< 実行ファイルのディレクトリ(UTF-8)
        Container::String AssetRootArgument;               ///< --asset-root
        Container::String ShaderRootArgument;              ///< --shader-root
        Container::String CookedAssetRootArgument;         ///< --texture-asset-root
        Container::String CookedManifestArgument;          ///< --texture-asset-manifest
        Container::String UserDataDirectoryArgument;       ///< --user-data-dir
        Container::String AssetRootEnvironment;            ///< 環境変数 NORVES_ASSET_ROOT
        Container::String UserDataDirectoryEnvironment;    ///< 環境変数 NORVES_USER_DATA_DIR
        Container::String DevelopmentAssetDirectory;       ///< 開発の NORVES_ASSET_DIR(無ければ空)
        Container::String DevelopmentShaderDirectory;      ///< 開発の NORVES_SHADER_DIR(無ければ空)
        Container::String DevelopmentCookedAssetDirectory; ///< 開発の NORVES_COOKED_ASSET_DIR(無ければ空)
        Container::String ProfileUserDataDirectory;        ///< GetUserDataDirectory(appName) の結果(空可)
        Container::String TemporaryUserDataDirectory;      ///< GetUserDataDirectoryUnder(%TEMP%, appName) の結果(空可)
        bool (*DirectoryExists)(const Container::String&) = nullptr; ///< null なら Platform::DirectoryExists
        bool (*FileExists)(const Container::String&) = nullptr;      ///< null なら Platform::FileExists
    };

    /**
     * @brief 資産・シェーダー・cook の出力とマニフェスト・ユーザーデータの場所。
     *
     * 資産・シェーダー・cook のルートとマニフェストは '/' 区切りで末尾の区切りを持たない(ドライブの根だけは残す)。
     * ユーザーデータのディレクトリは逆斜線区切りで末尾に '\' を持つ(使う側がファイル名を足すため)。
     */
    class RuntimePaths
    {
    public:
        RuntimePaths() = default;

        /** @brief 引数 > 環境変数 > 実行ファイルの隣 > 開発の定義 の順で場所を決める */
        static RuntimePaths Resolve(const RuntimePathInputs& inputs);
        /** @brief 開発の定義だけで作る(ファイルシステムに触れない)。AppLauncher を通らない道具・試験の既定 */
        static RuntimePaths CreateDevelopmentDefaults();
        /** @brief 起動引数・環境変数・実行ファイルのディレクトリ・開発の定義を集める */
        static RuntimePathInputs CollectProcessInputs(const Container::VariableArray<Container::String>& arguments,
                                                      const Container::String& appName);

        /** @brief 開発の構成の資産のディレクトリ(NORVES_ASSET_DIR)。配布の構成では空 */
        static Container::String GetDevelopmentAssetDirectory();
        /** @brief 開発の構成のシェーダーのディレクトリ(NORVES_SHADER_DIR)。配布の構成では空 */
        static Container::String GetDevelopmentShaderDirectory();
        /** @brief 開発の構成の cook の出力のディレクトリ(NORVES_COOKED_ASSET_DIR)。配布の構成では空 */
        static Container::String GetDevelopmentCookedAssetDirectory();

        const Container::String& GetExecutableDirectory() const;
        const Container::String& GetAssetRoot() const;
        /** @brief 資産のルートの親(開発ではリポジトリの根、配布では実行ファイルのディレクトリ)。資産のルートが空なら空 */
        Container::String GetContentRoot() const;
        const Container::String& GetShaderRoot() const;
        const Container::String& GetCookedAssetRoot() const;
        const Container::String& GetCookedManifestPath() const;
        const Container::String& GetUserDataDirectory() const;
        RuntimePathSource GetAssetRootSource() const;
        RuntimePathSource GetShaderRootSource() const;
        RuntimePathSource GetCookedAssetRootSource() const;
        RuntimePathSource GetUserDataDirectorySource() const;

        /**
         * @brief 資産のルートからの相対パスを解決する。
         * 絶対パス・空・資産のルートが空のときはそのまま返す。先頭の "Assets/" か "Assets\" は除いて資産のルートの下に置く。
         * 資産のルートが区切りで終わる(ドライブの根 "D:/")ときは区切りを重ねない。
         */
        Container::String ResolveAssetPath(const Container::String& path) const;
        /**
         * @brief 内容のパス(リポジトリの根や配布物の根からの相対パス)を解決する。絶対パス・空はそのまま返す。
         * "Assets" で始まるパスは資産のルートの下(ResolveAssetPath)、それ以外("Scripts/…" など資産の隣のファイル)は
         * 内容のルート(GetContentRoot)の下に置く。
         */
        Container::String ResolveContentPath(const Container::String& path) const;
        /** @brief 相対パスを実行ファイルのディレクトリから解決し、'/' 区切りで末尾の区切りなしに整える */
        Container::String ResolveExecutableRelativePath(const Container::String& path) const;

    private:
        Container::String m_ExecutableDirectory;
        Container::String m_AssetRoot;
        Container::String m_ShaderRoot;
        Container::String m_CookedAssetRoot;
        Container::String m_CookedManifestPath;
        Container::String m_UserDataDirectory;
        RuntimePathSource m_AssetRootSource = RuntimePathSource::None;
        RuntimePathSource m_ShaderRootSource = RuntimePathSource::None;
        RuntimePathSource m_CookedAssetRootSource = RuntimePathSource::None;
        RuntimePathSource m_UserDataDirectorySource = RuntimePathSource::None;
    };
} // namespace NorvesLib::Core::Platform
