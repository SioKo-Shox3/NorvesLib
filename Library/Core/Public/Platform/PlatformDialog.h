#pragma once

#include "Container/String.h"

namespace NorvesLib::Core::Platform
{

    /**
     * @brief 致命的なエラーのダイアログに使うプラットフォーム関数群
     *
     * 宣言は共通。実装はプラットフォーム別翻訳単位（Windows は
     * Private/Platform/Windows/WindowsPlatformDialog.cpp）で行う。
     */

    /**
     * @brief 致命的なエラーのダイアログを表示し、閉じられるまで待つ。
     * @param titleUtf8 UTF-8 のタイトル。null は空文字列として扱う。
     * @param messageUtf8 UTF-8 の本文。null は空文字列として扱う。
     * @param reportDirectoryUtf8 報告を保存したフォルダのパス（UTF-8）。省略、nullptr、空文字列の場合は OK のみを表示する。
     *        パスを指定すると本文の末尾に保存先を表示し、「はい」を選んだときだけフォルダを開く。
     */
    void ShowFatalErrorDialog(const char* titleUtf8, const char* messageUtf8, const char* reportDirectoryUtf8 = nullptr);

    /**
     * @brief 環境変数でダイアログの抑止が指定されているかを返す。
     * @return NORVES_NO_DIALOG の値がちょうど 1 の場合に true。
     */
    bool IsDialogSuppressedByEnvironment();

    /**
     * @brief 表示用の絶対パスを現在の作業ディレクトリを基準に求める。
     * @param path UTF-8 のパス。
     * @return UTF-8 の絶対パス。解決に失敗した場合は入力をそのまま返す。
     */
    Container::String ResolveFullPathForDisplay(const Container::String& path);

} // namespace NorvesLib::Core::Platform
