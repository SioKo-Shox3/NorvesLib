// 実行時の場所(資産・シェーダー・cook の出力・ユーザーデータ)の解決。
// コンパイル時のソースの絶対パス(NORVES_ASSET_DIR・NORVES_SHADER_DIR・NORVES_COOKED_ASSET_DIR)を読むのはこのファイルだけにする。

#include "Platform/RuntimePaths.h"
#include "Platform/PlatformFile.h"
#include "Platform/PlatformPaths.h"
#include "Platform/PlatformProcess.h"
#include "Platform/PlatformString.h"

#if defined(_WIN32)
#include <Windows.h>
#endif

namespace NorvesLib::Core::Platform
{
    namespace
    {
        bool StartsWith(const Container::String& value, const char* prefix, size_t prefixLength)
        {
            if (value.size() < prefixLength)
            {
                return false;
            }
            for (size_t index = 0; index < prefixLength; ++index)
            {
                if (value[index] != prefix[index])
                {
                    return false;
                }
            }
            return true;
        }

        /** @brief 先頭が区切りか、2 文字目が ':' なら絶対パスとみなす(旧い各箇所の結合と同じ判定) */
        bool IsRootedForJoin(const Container::String& path)
        {
            return path[0] == '/' || path[0] == '\\' || (path.size() >= 2 && path[1] == ':');
        }

        /** @brief ルートの下に相対パスを '/' でつなぐ。ルートが区切りで終わる(ドライブの根 "D:/" など)ときは区切りを重ねない */
        Container::String JoinUnderRoot(const Container::String& root, const Container::String& relativePath)
        {
            const char last = root.back();
            if (last == '/' || last == '\\')
            {
                return root + relativePath;
            }
            return root + "/" + relativePath;
        }

        /** @brief パスが "Assets" という要素で始まるか("Assets"・"Assets/…"・"Assets\…") */
        bool StartsWithAssetsElement(const Container::String& path)
        {
            return StartsWith(path, "Assets", 6) && (path.size() == 6 || path[6] == '/' || path[6] == '\\');
        }

        /** @brief '/' 区切りに整え、末尾の区切りを除く(ドライブの根 "C:/" だけは残す) */
        Container::String NormalizeRoot(const Container::String& path)
        {
            if (path.empty())
            {
                return {};
            }
            Container::String normalized = NormalizePathLexically(path, '/');
            while (normalized.size() > 1 && normalized.back() == '/' &&
                   !(normalized.size() == 3 && normalized[1] == ':'))
            {
                normalized.pop_back();
            }
            return normalized;
        }

        /** @brief 逆斜線区切りに整え、末尾に '\' を付ける(GetUserDataDirectory と同じ形) */
        Container::String NormalizeUserDataDirectory(const Container::String& path)
        {
            if (path.empty())
            {
                return {};
            }
            Container::String normalized = NormalizePathLexically(path, '\\');
            if (!normalized.empty() && normalized.back() != '\\')
            {
                normalized.push_back('\\');
            }
            return normalized;
        }

        /** @brief "--name=<v>" と "--name <v>" の両形から最初の空でない値を取る */
        Container::String FindArgumentValue(const Container::VariableArray<Container::String>& arguments, const char* name)
        {
            size_t nameLength = 0;
            while (name[nameLength] != '\0')
            {
                ++nameLength;
            }
            for (size_t index = 0; index < arguments.size(); ++index)
            {
                const Container::String& argument = arguments[index];
                if (!StartsWith(argument, name, nameLength))
                {
                    continue;
                }
                if (argument.size() == nameLength)
                {
                    if (index + 1 < arguments.size())
                    {
                        const Container::String& next = arguments[index + 1];
                        if (!next.empty() && !StartsWith(next, "--", 2))
                        {
                            return next;
                        }
                    }
                    continue;
                }
                if (argument[nameLength] == '=' && argument.size() > nameLength + 1)
                {
                    return argument.Substring(nameLength + 1);
                }
            }
            return {};
        }

#if defined(_WIN32)
        /** @brief 環境変数を wide の API で読み、UTF-8 にする。無ければ空 */
        Container::String ReadEnvironmentVariable(const wchar_t* name)
        {
            const DWORD required = GetEnvironmentVariableW(name, nullptr, 0);
            if (required == 0)
            {
                return {};
            }
            Container::VariableArray<wchar_t> buffer(required);
            const DWORD length = GetEnvironmentVariableW(name, buffer.data(), required);
            if (length == 0 || length >= required)
            {
                return {};
            }
            Container::String value;
            if (!WideToUtf8(buffer.data(), static_cast<size_t>(length), value))
            {
                return {};
            }
            return value;
        }
#endif
    } // 無名の名前空間

    const char* ToString(RuntimePathSource source)
    {
        switch (source)
        {
        case RuntimePathSource::None:
            return "none";
        case RuntimePathSource::Argument:
            return "argument";
        case RuntimePathSource::Environment:
            return "environment";
        case RuntimePathSource::ExecutableRelative:
            return "executable";
        case RuntimePathSource::Development:
            return "development";
        case RuntimePathSource::UserProfile:
            return "user_profile";
        case RuntimePathSource::Temporary:
            return "temporary";
        }
        return "none";
    }

    RuntimePaths RuntimePaths::Resolve(const RuntimePathInputs& inputs)
    {
        bool (*directoryExists)(const Container::String&) = inputs.DirectoryExists ? inputs.DirectoryExists : &Platform::DirectoryExists;
        bool (*fileExists)(const Container::String&) = inputs.FileExists ? inputs.FileExists : &Platform::FileExists;

        RuntimePaths paths;
        paths.m_ExecutableDirectory = inputs.ExecutableDirectory;
        const bool bHasExecutableDirectory = !inputs.ExecutableDirectory.empty();

        // 資産のルート: 引数 > 環境変数 > 実行ファイルの隣の Assets > 開発の定義
        if (!inputs.AssetRootArgument.empty())
        {
            paths.m_AssetRoot = paths.ResolveExecutableRelativePath(inputs.AssetRootArgument);
            paths.m_AssetRootSource = RuntimePathSource::Argument;
        }
        else if (!inputs.AssetRootEnvironment.empty())
        {
            paths.m_AssetRoot = paths.ResolveExecutableRelativePath(inputs.AssetRootEnvironment);
            paths.m_AssetRootSource = RuntimePathSource::Environment;
        }
        else if (bHasExecutableDirectory && directoryExists(paths.ResolveExecutableRelativePath("Assets")))
        {
            paths.m_AssetRoot = paths.ResolveExecutableRelativePath("Assets");
            paths.m_AssetRootSource = RuntimePathSource::ExecutableRelative;
        }
        else if (!inputs.DevelopmentAssetDirectory.empty())
        {
            paths.m_AssetRoot = inputs.DevelopmentAssetDirectory;
            paths.m_AssetRootSource = RuntimePathSource::Development;
        }

        // シェーダー: 引数 > 実行ファイルの隣の Shaders > 開発の定義
        if (!inputs.ShaderRootArgument.empty())
        {
            paths.m_ShaderRoot = paths.ResolveExecutableRelativePath(inputs.ShaderRootArgument);
            paths.m_ShaderRootSource = RuntimePathSource::Argument;
        }
        else if (bHasExecutableDirectory && directoryExists(paths.ResolveExecutableRelativePath("Shaders")))
        {
            paths.m_ShaderRoot = paths.ResolveExecutableRelativePath("Shaders");
            paths.m_ShaderRootSource = RuntimePathSource::ExecutableRelative;
        }
        else if (!inputs.DevelopmentShaderDirectory.empty())
        {
            paths.m_ShaderRoot = inputs.DevelopmentShaderDirectory;
            paths.m_ShaderRootSource = RuntimePathSource::Development;
        }

        // cook のルート: 引数 > 実行ファイルの隣の Assets(マニフェストがあるとき) > 開発の定義。
        // マニフェストを引数で指定したときは、Assets のディレクトリと指定したマニフェストの存在で実行ファイルの隣を選ぶ。
        const bool bHasManifestArgument = !inputs.CookedManifestArgument.empty();
        const Container::String executableManifestPath = bHasManifestArgument
            ? paths.ResolveExecutableRelativePath(inputs.CookedManifestArgument)
            : paths.ResolveExecutableRelativePath("Assets/manifest.json");
        const bool bHasExecutableCookedRoot = bHasExecutableDirectory &&
            (!bHasManifestArgument || directoryExists(paths.ResolveExecutableRelativePath("Assets"))) &&
            fileExists(executableManifestPath);
        if (!inputs.CookedAssetRootArgument.empty())
        {
            paths.m_CookedAssetRoot = paths.ResolveExecutableRelativePath(inputs.CookedAssetRootArgument);
            paths.m_CookedAssetRootSource = RuntimePathSource::Argument;
        }
        else if (bHasExecutableCookedRoot)
        {
            paths.m_CookedAssetRoot = paths.ResolveExecutableRelativePath("Assets");
            paths.m_CookedAssetRootSource = RuntimePathSource::ExecutableRelative;
        }
        else if (!inputs.DevelopmentCookedAssetDirectory.empty())
        {
            paths.m_CookedAssetRoot = inputs.DevelopmentCookedAssetDirectory;
            paths.m_CookedAssetRootSource = RuntimePathSource::Development;
        }

        // マニフェスト: 引数 > cook のルートの manifest.json
        if (!inputs.CookedManifestArgument.empty())
        {
            paths.m_CookedManifestPath = paths.ResolveExecutableRelativePath(inputs.CookedManifestArgument);
        }
        else if (!paths.m_CookedAssetRoot.empty())
        {
            paths.m_CookedManifestPath = JoinUnderRoot(paths.m_CookedAssetRoot, "manifest.json");
        }

        // ユーザーデータ: 引数 > 環境変数 > %LOCALAPPDATA% > %TEMP%
        if (!inputs.UserDataDirectoryArgument.empty())
        {
            paths.m_UserDataDirectory =
                NormalizeUserDataDirectory(paths.ResolveExecutableRelativePath(inputs.UserDataDirectoryArgument));
            paths.m_UserDataDirectorySource = RuntimePathSource::Argument;
        }
        else if (!inputs.UserDataDirectoryEnvironment.empty())
        {
            paths.m_UserDataDirectory =
                NormalizeUserDataDirectory(paths.ResolveExecutableRelativePath(inputs.UserDataDirectoryEnvironment));
            paths.m_UserDataDirectorySource = RuntimePathSource::Environment;
        }
        else if (!inputs.ProfileUserDataDirectory.empty())
        {
            paths.m_UserDataDirectory = NormalizeUserDataDirectory(inputs.ProfileUserDataDirectory);
            paths.m_UserDataDirectorySource = RuntimePathSource::UserProfile;
        }
        else if (!inputs.TemporaryUserDataDirectory.empty())
        {
            paths.m_UserDataDirectory = NormalizeUserDataDirectory(inputs.TemporaryUserDataDirectory);
            paths.m_UserDataDirectorySource = RuntimePathSource::Temporary;
        }

        return paths;
    }

    RuntimePaths RuntimePaths::CreateDevelopmentDefaults()
    {
        RuntimePaths paths;
        paths.m_AssetRoot = GetDevelopmentAssetDirectory();
        paths.m_AssetRootSource = paths.m_AssetRoot.empty() ? RuntimePathSource::None : RuntimePathSource::Development;
        paths.m_ShaderRoot = GetDevelopmentShaderDirectory();
        paths.m_ShaderRootSource = paths.m_ShaderRoot.empty() ? RuntimePathSource::None : RuntimePathSource::Development;
        paths.m_CookedAssetRoot = GetDevelopmentCookedAssetDirectory();
        paths.m_CookedAssetRootSource =
            paths.m_CookedAssetRoot.empty() ? RuntimePathSource::None : RuntimePathSource::Development;
        if (!paths.m_CookedAssetRoot.empty())
        {
            paths.m_CookedManifestPath = JoinUnderRoot(paths.m_CookedAssetRoot, "manifest.json");
        }
        return paths;
    }

    RuntimePathInputs RuntimePaths::CollectProcessInputs(const Container::VariableArray<Container::String>& arguments,
                                                         const Container::String& appName)
    {
        RuntimePathInputs inputs;
        inputs.ExecutableDirectory = Platform::GetExecutableDirectory();
        inputs.AssetRootArgument = FindArgumentValue(arguments, "--asset-root");
        inputs.ShaderRootArgument = FindArgumentValue(arguments, "--shader-root");
        inputs.CookedAssetRootArgument = FindArgumentValue(arguments, "--texture-asset-root");
        inputs.CookedManifestArgument = FindArgumentValue(arguments, "--texture-asset-manifest");
        inputs.UserDataDirectoryArgument = FindArgumentValue(arguments, "--user-data-dir");
#if defined(_WIN32)
        inputs.AssetRootEnvironment = ReadEnvironmentVariable(L"NORVES_ASSET_ROOT");
        inputs.UserDataDirectoryEnvironment = ReadEnvironmentVariable(L"NORVES_USER_DATA_DIR");
#endif
        inputs.DevelopmentAssetDirectory = GetDevelopmentAssetDirectory();
        inputs.DevelopmentShaderDirectory = GetDevelopmentShaderDirectory();
        inputs.DevelopmentCookedAssetDirectory = GetDevelopmentCookedAssetDirectory();

        // 引数も環境変数も無いときだけ利用者の保存先を作る(要らない場所にディレクトリを作らない)。
        if (inputs.UserDataDirectoryArgument.empty() && inputs.UserDataDirectoryEnvironment.empty())
        {
            inputs.ProfileUserDataDirectory = Platform::GetUserDataDirectory(appName);
#if defined(_WIN32)
            if (inputs.ProfileUserDataDirectory.empty())
            {
                Container::String temporaryRoot = ReadEnvironmentVariable(L"TEMP");
                if (temporaryRoot.empty())
                {
                    temporaryRoot = ReadEnvironmentVariable(L"TMP");
                }
                if (!temporaryRoot.empty())
                {
                    inputs.TemporaryUserDataDirectory = Platform::GetUserDataDirectoryUnder(temporaryRoot, appName);
                }
            }
#endif
        }
        return inputs;
    }

    Container::String RuntimePaths::GetDevelopmentAssetDirectory()
    {
#if defined(NORVES_ASSET_DIR)
        return Container::String(NORVES_ASSET_DIR);
#else
        return {};
#endif
    }

    Container::String RuntimePaths::GetDevelopmentShaderDirectory()
    {
#if defined(NORVES_SHADER_DIR)
        return Container::String(NORVES_SHADER_DIR);
#else
        return {};
#endif
    }

    Container::String RuntimePaths::GetDevelopmentCookedAssetDirectory()
    {
#if defined(NORVES_COOKED_ASSET_DIR)
        return Container::String(NORVES_COOKED_ASSET_DIR);
#else
        return {};
#endif
    }

    const Container::String& RuntimePaths::GetExecutableDirectory() const
    {
        return m_ExecutableDirectory;
    }

    const Container::String& RuntimePaths::GetAssetRoot() const
    {
        return m_AssetRoot;
    }

    Container::String RuntimePaths::GetContentRoot() const
    {
        if (m_AssetRoot.empty())
        {
            return {};
        }
        return Platform::GetParentPath(m_AssetRoot);
    }

    const Container::String& RuntimePaths::GetShaderRoot() const
    {
        return m_ShaderRoot;
    }

    const Container::String& RuntimePaths::GetCookedAssetRoot() const
    {
        return m_CookedAssetRoot;
    }

    const Container::String& RuntimePaths::GetCookedManifestPath() const
    {
        return m_CookedManifestPath;
    }

    const Container::String& RuntimePaths::GetUserDataDirectory() const
    {
        return m_UserDataDirectory;
    }

    RuntimePathSource RuntimePaths::GetAssetRootSource() const
    {
        return m_AssetRootSource;
    }

    RuntimePathSource RuntimePaths::GetShaderRootSource() const
    {
        return m_ShaderRootSource;
    }

    RuntimePathSource RuntimePaths::GetCookedAssetRootSource() const
    {
        return m_CookedAssetRootSource;
    }

    RuntimePathSource RuntimePaths::GetUserDataDirectorySource() const
    {
        return m_UserDataDirectorySource;
    }

    Container::String RuntimePaths::ResolveAssetPath(const Container::String& path) const
    {
        // TextureAssetResolver::ResolveLoosePath の旧い結合と同じ(区切りの置き換え・正規化はしない)。
        if (m_AssetRoot.empty() || path.empty() || IsRootedForJoin(path))
        {
            return path;
        }
        Container::String relativePath = path;
        if (relativePath.size() > 7)
        {
            const Container::String prefix = relativePath.substr(0, 7);
            if (prefix == "Assets/" || prefix == "Assets\\")
            {
                relativePath = relativePath.substr(7);
            }
        }
        return JoinUnderRoot(m_AssetRoot, relativePath);
    }

    Container::String RuntimePaths::ResolveContentPath(const Container::String& path) const
    {
        if (path.empty() || IsRootedForJoin(path))
        {
            return path;
        }
        // "Assets" で始まるパスは選んだ資産のルートの下に置く(資産のルートの名前が Assets でなくても、その親を探さない)。
        if (!m_AssetRoot.empty() && StartsWithAssetsElement(path))
        {
            return path.size() > 7 ? ResolveAssetPath(path) : m_AssetRoot;
        }
        const Container::String contentRoot = GetContentRoot();
        if (contentRoot.empty())
        {
            return path;
        }
        return JoinUnderRoot(contentRoot, path);
    }

    Container::String RuntimePaths::ResolveExecutableRelativePath(const Container::String& path) const
    {
        if (path.empty())
        {
            return {};
        }
        if (IsAbsolutePath(path))
        {
            return NormalizeRoot(path);
        }
        if (m_ExecutableDirectory.empty())
        {
            return path;
        }
        return NormalizeRoot(JoinPath(m_ExecutableDirectory, path));
    }
} // 名前空間 NorvesLib::Core::Platform
