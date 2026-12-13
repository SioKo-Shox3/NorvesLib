// 共通処理で #include を展開したソースに深度の規約に応じた定義を挿入し、コンパイル用の GLSL を組み立てる。
#include "Rendering/ShaderSourceExpander.h"

namespace NorvesLib::Core::Rendering::ShaderSourceExpander
{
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
