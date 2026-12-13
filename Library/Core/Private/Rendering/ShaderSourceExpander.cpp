// シェーダーの読み込み、#include の展開、深度の規約に応じた定義の挿入を行う。
#include "Rendering/ShaderSourceExpander.h"
#include "FileStream/FileStream.h"

namespace NorvesLib::Core::Rendering::ShaderSourceExpander
{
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

    bool ExpandShaderIncludes(const String &source,
                              const String &shaderDirectory,
                              VariableArray<String> &activeFiles,
                              String &expandedSource,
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

                String includeSource;
                if (!ReadShaderText(fullIncludePath, includeSource))
                {
                    error = "シェーダーincludeを読み込めません: " + fullIncludePath;
                    return false;
                }

                activeFiles.push_back(fullIncludePath);
                const bool bExpanded = ExpandShaderIncludes(
                    includeSource, shaderDirectory, activeFiles, expandedSource, error);
                activeFiles.pop_back();
                if (!bExpanded)
                {
                    return false;
                }

                if (lineEnd != String::npos &&
                    (expandedSource.empty() || expandedSource.back() != '\n'))
                {
                    expandedSource += "\n";
                }
            }
            else
            {
                expandedSource += line;
                if (lineEnd != String::npos)
                {
                    expandedSource += "\n";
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

    // Common/DepthConvention.glsl と同じ定義名を使う。
    constexpr char DepthStandardMacroName[] = "NORVES_DEPTH_STANDARD";

    void ApplyDepthConvention(String &source, DepthConventionMode mode)
    {
        if (mode != DepthConventionMode::Standard)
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

    String GetShaderSourceName(const String &filename)
    {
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
        return sourceName;
    }

    bool BuildShaderCompileSource(const String &fullPath, const String &shaderDirectory, DepthConventionMode depthMode,
                                  String &outSource, String &outError)
    {
        String source;
        if (!ReadShaderText(fullPath, source))
        {
            outError = "シェーダーファイルを読み込めません: " + fullPath;
            return false;
        }

        VariableArray<String> activeFiles;
        activeFiles.push_back(fullPath);
        outSource.clear();
        if (!ExpandShaderIncludes(source, shaderDirectory, activeFiles, outSource, outError))
        {
            return false;
        }

        ApplyDepthConvention(outSource, depthMode);
        return true;
    }
} // namespace NorvesLib::Core::Rendering::ShaderSourceExpander
