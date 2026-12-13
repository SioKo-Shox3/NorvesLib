// シェーダーの読み込みと依存関係の調査で同じ include 規則を使う。
#pragma once

#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"

namespace NorvesLib::Core::Rendering
{
    using Container::Span;
    using Container::String;
    using Container::VariableArray;

    String ResolveShaderPath(const String &filename, const String &shaderDirectory);
    bool IsSlangShaderFile(const String &filename);
    bool ReadShaderText(const String &path, String &source);
    bool ParseShaderInclude(const String &line, bool &bIsInclude, String &includePath, String &error);
    bool ExpandShaderIncludes(const String &source, const String &shaderDirectory,
                              VariableArray<String> &activeFiles, String &expandedSource, String &error);

    /** @brief 本体と include 先を集める。失敗しても判明したパスは outFiles に残す。 */
    bool CollectShaderDependencies(const String &shaderFullPath, const String &shaderDirectory,
                                   VariableArray<String> &outFiles, String &error);

    /** @brief 変更の影響を受けるシェーダーをキャッシュのファイル名で保持する。 */
    class ShaderReloadSet
    {
    public:
        /**
         * @param changedFiles 絶対パスまたは作業ディレクトリからの相対パス
         * @param shaderFilenames LoadShader に渡したファイル名。結果もこの順序を保つ。
         * @param shaderDirectory 末尾に区切り文字を含むシェーダーのディレクトリ
         */
        static ShaderReloadSet Build(Span<const String> changedFiles, Span<const String> shaderFilenames,
                                     const String &shaderDirectory);

        bool Contains(const String &shaderFilename) const;
        const VariableArray<String> &GetShaderFilenames() const { return m_ShaderFilenames; }
        bool IsEmpty() const { return m_ShaderFilenames.empty(); }
        size_t GetChangedFileCount() const { return m_ChangedFileCount; }

        /** @brief 依存を調べ切れず対象に含めたシェーダーの名前とエラー内容を返す。 */
        const VariableArray<String> &GetDependencyErrors() const { return m_DependencyErrors; }

    private:
        VariableArray<String> m_ShaderFilenames;
        VariableArray<String> m_DependencyErrors;
        size_t m_ChangedFileCount = 0;
    };
} // namespace NorvesLib::Core::Rendering
