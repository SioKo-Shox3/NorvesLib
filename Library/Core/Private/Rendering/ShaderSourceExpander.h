// ランタイムと AssetCook で共通の手順を使い、コンパイル用の GLSL ソースを組み立てる。
#pragma once

#include "Container/Containers.h"
#include "Rendering/DepthConvention.h"
#include "Rendering/ShaderReloadSet.h"

namespace NorvesLib::Core::Rendering::ShaderSourceExpander
{
    using Container::String;
    using Container::VariableArray;

    // 読み込みと #include の解析・展開には ShaderReloadSet.cpp の共通実装を使う。
    using NorvesLib::Core::Rendering::ReadShaderText;
    using NorvesLib::Core::Rendering::ParseShaderInclude;
    using NorvesLib::Core::Rendering::ExpandShaderIncludes;

    /** @brief 標準 Z のときだけ #version 行の直後に定義を挿入する。#version がなければ先頭に挿入する。 */
    void ApplyDepthConvention(String &source, DepthConventionMode mode);

    /** @brief コンパイラに渡すファイル名からディレクトリ部分を取り除く。 */
    String GetShaderSourceName(const String &filename);

    /** @brief ランタイムと AssetCook が同じ結果を得るための唯一の入口。shaderDirectory は末尾に区切りを含む。 */
    bool BuildShaderCompileSource(const String &fullPath, const String &shaderDirectory, DepthConventionMode depthMode,
                                  String &outSource, String &outError);
} // namespace NorvesLib::Core::Rendering::ShaderSourceExpander
