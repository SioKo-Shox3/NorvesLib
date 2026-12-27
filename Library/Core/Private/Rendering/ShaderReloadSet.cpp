// シェーダーの include をたどり、ソースの展開と再コンパイル対象の抽出を行う。
#include "ShaderReloadSet.h"
#include "Container/Set.h"
#include "FileStream/FileStream.h"

#include <algorithm>
#include <filesystem>
#ifdef _WIN32
#include "Platform/PlatformString.h"
#include <exception>
#include <Windows.h>
#endif

namespace NorvesLib::Core::Rendering
{
    String ResolveShaderPath(const String &filename, const String &shaderDirectory)
    {
        if (!filename.empty() &&
            (filename[0] == '/' || filename[0] == '\\' || (filename.size() >= 2 && filename[1] == ':')))
        {
            return filename;
        }
        return shaderDirectory + filename;
    }

    bool IsSlangShaderFile(const String &filename)
    {
        // .slang 拡張子を判定
        const String slangExt = ".slang";
        if (filename.size() >= slangExt.size())
        {
            return filename.substr(filename.size() - slangExt.size()) == slangExt;
        }
        return false;
    }

    bool ReadShaderText(const String &path, String &source)
    {
        auto file = NorvesLib::FileStream::FileStream::CreateUnique(
            path,
            NorvesLib::FileStream::FileMode::Read,
            NorvesLib::FileStream::FileAccess::Read);
        if (!file)
        {
            return false;
        }

        source = file->ReadString();
        if (source.size() >= 3 &&
            static_cast<unsigned char>(source[0]) == 0xEF &&
            static_cast<unsigned char>(source[1]) == 0xBB &&
            static_cast<unsigned char>(source[2]) == 0xBF)
        {
            source = source.substr(3);
        }
        return true;
    }

    bool ParseShaderInclude(const String &line,
                            bool &bIsInclude,
                            String &includePath,
                            String &error)
    {
        bIsInclude = false;
        size_t cursor = 0;
        while (cursor < line.size() && (line[cursor] == ' ' || line[cursor] == '\t'))
        {
            ++cursor;
        }

        static constexpr char IncludeToken[] = "#include";
        if (line.find(IncludeToken, cursor, sizeof(IncludeToken) - 1) != cursor)
        {
            return true;
        }
        const size_t tokenEnd = cursor + sizeof(IncludeToken) - 1;
        if (tokenEnd < line.size() && line[tokenEnd] != ' ' && line[tokenEnd] != '\t')
        {
            return true;
        }

        bIsInclude = true;
        cursor = tokenEnd;
        while (cursor < line.size() && (line[cursor] == ' ' || line[cursor] == '\t'))
        {
            ++cursor;
        }
        if (cursor >= line.size() || line[cursor] != '"')
        {
            error = "シェーダーincludeは引用符付きの相対パスで指定してください";
            return false;
        }

        const size_t pathStart = ++cursor;
        const size_t pathEnd = line.find('"', pathStart);
        if (pathEnd == String::npos || pathEnd == pathStart)
        {
            error = "シェーダーincludeのパスが不正です";
            return false;
        }

        includePath = line.substr(pathStart, pathEnd - pathStart);
        cursor = pathEnd + 1;
        while (cursor < line.size() && (line[cursor] == ' ' || line[cursor] == '\t'))
        {
            ++cursor;
        }
        if (cursor < line.size() && line.find("//", cursor, 2) != cursor)
        {
            error = "シェーダーincludeの後ろに不正な文字があります";
            return false;
        }

        if (includePath[0] == '/' || includePath[0] == '\\' ||
            includePath.find("..") != String::npos ||
            includePath.find(':') != String::npos ||
            includePath.find('\\') != String::npos)
        {
            error = "シェーダーincludeはshaderDirectory内の相対パスに限定されます";
            return false;
        }
        return true;
    }

    namespace
    {
        // 削除されたファイルも比較できるように、実在を確認せずに正規化する。
        std::filesystem::path NormalizePath(const std::filesystem::path &path)
        {
            std::error_code error;
            const auto absolute = std::filesystem::absolute(path, error);
            return (error ? path : absolute).lexically_normal();
        }

        String NormalizeShaderPath(const String &path)
        {
#ifdef _WIN32
            String key;
            Container::WideString wide;
            if (Platform::Utf8ToWide(path, wide))
            {
                const auto normalized = NormalizePath(std::filesystem::path(wide.c_str()));
                Container::WideString wideKey(normalized.native().c_str());
                if (!wideKey.empty())
                {
                    std::replace(wideKey.begin(), wideKey.end(), L'\\', L'/');
                    CharUpperBuffW(wideKey.begin(), static_cast<DWORD>(wideKey.size()));
                }
                if (Platform::WideToUtf8(wideKey, key))
                {
                    return key;
                }
            }

            // UTF 変換に失敗した場合は従来の方法で照合する。
            try
            {
                key = NormalizePath(std::filesystem::path(path.c_str())).generic_string().c_str();
            }
            catch (const std::exception &)
            {
                // コードページでも変換できない場合は元のバイト列を使う。
                key = path;
                std::replace(key.begin(), key.end(), '\\', '/');
            }
            for (char &ch : key)
            {
                if (ch >= 'A' && ch <= 'Z')
                {
                    ch = static_cast<char>(ch - 'A' + 'a');
                }
            }
            return key;
#else
            return String(NormalizePath(std::filesystem::path(path.c_str())).generic_string().c_str());
#endif
        }

        struct DependencyList
        {
            VariableArray<String> &Files;
            Container::Set<String> Keys;

            void Add(const String &path)
            {
                if (Keys.insert(NormalizeShaderPath(path)).second)
                {
                    Files.push_back(path);
                }
            }
        };

        // 同じファイルでも経路ごとに深さを確認する。重複を除くのは依存の一覧だけ。
        bool WalkShaderIncludes(const String &source,
                                  const String &shaderDirectory,
                                  VariableArray<String> &activeFiles,
                                  String *expandedSource,
                                  DependencyList *dependencies,
                                  String &error)
        {
            size_t lineStart = 0;
            while (lineStart < source.size())
            {
                const size_t lineEnd = source.find('\n', lineStart);
                const size_t contentEnd = lineEnd == String::npos ? source.size() : lineEnd;
                String line = source.substr(lineStart, contentEnd - lineStart);
                if (!line.empty() && line.back() == '\r')
                {
                    line = line.substr(0, line.size() - 1);
                }

                bool bIsInclude = false;
                String includePath;
                if (!ParseShaderInclude(line, bIsInclude, includePath, error))
                {
                    return false;
                }

                if (bIsInclude)
                {
                    if (activeFiles.size() >= 16)
                    {
                        error = "シェーダーincludeの深さが上限を超えました";
                        return false;
                    }

                    const String fullIncludePath = shaderDirectory + includePath;
                    for (const String &activePath : activeFiles)
                    {
                        if (activePath == fullIncludePath)
                        {
                            error = "シェーダーincludeに循環参照があります: " + fullIncludePath;
                            return false;
                        }
                    }

                    if (dependencies)
                    {
                        dependencies->Add(fullIncludePath);
                    }

                    String includeSource;
                    if (!ReadShaderText(fullIncludePath, includeSource))
                    {
                        error = "シェーダーincludeを読み込めません: " + fullIncludePath;
                        return false;
                    }

                    activeFiles.push_back(fullIncludePath);
                    const bool bExpanded = WalkShaderIncludes(
                        includeSource, shaderDirectory, activeFiles, expandedSource, dependencies, error);
                    activeFiles.pop_back();
                    if (!bExpanded)
                    {
                        return false;
                    }

                    if (expandedSource && lineEnd != String::npos &&
                        (expandedSource->empty() || expandedSource->back() != '\n'))
                    {
                        *expandedSource += "\n";
                    }
                }
                else if (expandedSource)
                {
                    *expandedSource += line;
                    if (lineEnd != String::npos)
                    {
                        *expandedSource += "\n";
                    }
                }

                if (lineEnd == String::npos)
                {
                    break;
                }
                lineStart = lineEnd + 1;
            }
            return true;
        }

    } // 無名の名前空間

    bool ExpandShaderIncludes(const String &source, const String &shaderDirectory,
                              VariableArray<String> &activeFiles, String &expandedSource, String &error)
    {
        return WalkShaderIncludes(source, shaderDirectory, activeFiles, &expandedSource, nullptr, error);
    }

    bool CollectShaderDependencies(const String &shaderFullPath, const String &shaderDirectory,
                                   VariableArray<String> &outFiles, String &error)
    {
        outFiles.clear();
        error.clear();
        DependencyList dependencies{outFiles, {}};
        dependencies.Add(shaderFullPath);

        // 依存を集めるときは .slang も GLSL と同じ規則で #include をたどる。
        String source;
        if (!ReadShaderText(shaderFullPath, source))
        {
            error = "シェーダーファイルを読み込めません: " + shaderFullPath;
            return false;
        }

        VariableArray<String> activeFiles;
        activeFiles.push_back(shaderFullPath);
        return WalkShaderIncludes(source, shaderDirectory, activeFiles, nullptr, &dependencies, error);
    }

    ShaderReloadSet ShaderReloadSet::Build(Span<const String> changedFiles, Span<const String> shaderFilenames,
                                           Span<const Span<const String>> knownDependencies,
                                           const String &shaderDirectory)
    {
        ShaderReloadSet result;
        result.m_ChangedFileCount = changedFiles.size();
        Container::Set<String> changedPaths;
        for (const String &path : changedFiles)
        {
            changedPaths.insert(NormalizeShaderPath(path));
        }

        const auto isChanged = [&changedPaths](const String &path)
        {
            return changedPaths.contains(NormalizeShaderPath(path));
        };
        const bool bHasKnownDependencies = knownDependencies.size() == shaderFilenames.size();
        Container::Set<String> selectedFilenames;
        VariableArray<String> dependencies;
        String error;
        for (size_t i = 0; i < shaderFilenames.size(); ++i)
        {
            const String &filename = shaderFilenames[i];
            const String fullPath = ResolveShaderPath(filename, shaderDirectory);
            if (!CollectShaderDependencies(fullPath, shaderDirectory, dependencies, error))
            {
                result.m_DependencyErrors.push_back(filename + ": " + error);
            }

            const bool bAffected = std::any_of(dependencies.begin(), dependencies.end(), isChanged) ||
                (bHasKnownDependencies && std::any_of(knownDependencies[i].begin(), knownDependencies[i].end(), isChanged));
            if (bAffected && selectedFilenames.insert(filename).second)
            {
                result.m_ShaderFilenames.push_back(filename);
            }
        }
        return result;
    }

    bool ShaderReloadSet::Contains(const String &shaderFilename) const
    {
        return std::find(m_ShaderFilenames.begin(), m_ShaderFilenames.end(), shaderFilename) != m_ShaderFilenames.end();
    }
} // 名前空間 NorvesLib::Core::Rendering
