// 環境データ(気象のプリセット・太陽の軌道・月明かり・天候の予定)のファイルを読む置き場。
#pragma once

#include "Container/String.h"
#include "Platform/RuntimePaths.h"

namespace NorvesLib::Core::Environment
{
    /**
     * @brief 環境データの置き場。根のディレクトリか、選んだ資産のルート(RuntimePaths)のどちらかで決める値の型。
     *
     * 環境データの相対パスはリポジトリの根からの形("Assets/Data/Environment/…")で持つ。
     * - 根のディレクトリ: その下へ相対パスをそのままつなぐ(根が空なら作業ディレクトリからの相対パスのまま)。
     * - RuntimePaths: "Assets" で始まるパスを選んだ資産のルートの下へ置く(RuntimePaths::ResolveContentPath)。
     */
    class EnvironmentDataLocation
    {
    public:
        /** @brief 作業ディレクトリを置き場にする */
        EnvironmentDataLocation() = default;

        /** @brief 根のディレクトリを置き場にする */
        explicit EnvironmentDataLocation(const Container::String& rootDirectory);

        /** @brief 選んだ資産のルートを置き場にする */
        static EnvironmentDataLocation FromRuntimePaths(const Platform::RuntimePaths& paths);

        /** @brief リポジトリの根からの相対パスを、この置き場で開く UTF-8 のパスにする */
        Container::String Resolve(const Container::String& relativePath) const;

        /** @brief 根のディレクトリを返す。作業ディレクトリと、選んだ資産のルートを置き場にしたときは空 */
        const Container::String& GetRootDirectory() const;

    private:
        Container::String m_RootDirectory;
        Platform::RuntimePaths m_RuntimePaths;
        bool m_bUseRuntimePaths = false;
    };
} // 名前空間 NorvesLib::Core::Environment
