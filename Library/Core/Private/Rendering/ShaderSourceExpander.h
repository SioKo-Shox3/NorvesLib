// ランタイムと AssetCook で共通の手順を使い、コンパイル用の GLSL ソースを組み立てる。
#pragma once

#include "Container/Containers.h"
#include "Rendering/DepthConvention.h"

namespace NorvesLib::Core::Rendering::ShaderSourceExpander
{
    using Container::String;
    using Container::VariableArray;

    /** @brief シェーダーを読み込み、先頭に UTF-8 の BOM があれば取り除く。 */
    bool ReadShaderText(const String &path, String &outSource);

    /** @brief 行が #include かどうかを判定し、引用符で囲まれた相対パスを取り出す。 */
    bool ParseShaderInclude(const String &line, bool &bIsInclude, String &outIncludePath, String &outError);

    /** @brief shaderDirectory を基準に #include を再帰的に展開し、結果を expandedSource に追記する。 */
    bool ExpandShaderIncludes(const String &source, const String &shaderDirectory, VariableArray<String> &activeFiles,
                              String &expandedSource, String &outError);

    /** @brief 標準 Z のときだけ #version 行の直後に定義を挿入する。#version がなければ先頭に挿入する。 */
    void ApplyDepthConvention(String &source, DepthConventionMode mode);

    /** @brief コンパイラに渡すファイル名からディレクトリ部分を取り除く。 */
    String GetShaderSourceName(const String &filename);

    /** @brief ランタイムと AssetCook が同じ結果を得るための唯一の入口。shaderDirectory は末尾に区切りを含む。 */
    bool BuildShaderCompileSource(const String &fullPath, const String &shaderDirectory, DepthConventionMode depthMode,
                                  String &outSource, String &outError);
} // namespace NorvesLib::Core::Rendering::ShaderSourceExpander
