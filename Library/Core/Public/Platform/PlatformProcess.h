#pragma once

#include "Container/String.h"
#include <cstdint>

namespace NorvesLib::Core::Platform
{

    /**
     * @brief プロセス関連のプラットフォーム関数群
     *
     * 宣言は共通。実装はプラットフォーム別翻訳単位（Windows は
     * Private/Platform/Windows/WindowsPlatformProcess.cpp）で行う。
     */

    /**
     * @brief 実行ファイルのフルパスを取得する
     *
     * Windows では GetModuleFileNameW を使用する。終端を除いて 32767 UTF-16 コード単位までのパスを UTF-8 に変換する。
     * 取得に失敗した場合は空文字列を返す。
     *
     * @return UTF-8 の実行ファイルのフルパス。失敗時は空文字列。
     */
    Container::String GetExecutablePath();

    /**
     * @brief カレント作業ディレクトリを設定する
     *
     * Windows では UTF-8 のパスを UTF-16 に変換し、SetCurrentDirectoryW を使用する。
     * マニフェストに longPathAware の指定がない環境では、Windows の制限によりパスは MAX_PATH 未満に限られる。
     *
     * @param path 設定するディレクトリの UTF-8 パス
     * @return 成功した場合 true
     */
    bool SetWorkingDirectory(const Container::String& path);

    /**
     * @brief UTF-8 のパスでカレント作業ディレクトリを設定する。
     * @param path 設定するディレクトリの UTF-8 パス
     * @param outError 失敗時は Win32 のエラーコード、成功時は 0
     * @return 成功した場合 true
     */
    bool SetWorkingDirectory(const Container::String& path, uint32_t& outError);

    /**
     * @brief 実行ファイルが存在するディレクトリを取得する
     *
     * Windows では GetModuleFileNameW で取得したパスを GetExecutablePath() 経由で受け取り、
     * 最後のパス区切り文字より前の部分を切り出す。
     * 失敗した場合は空文字列を返す。
     *
     * @return 実行ファイルが存在するディレクトリの UTF-8 パス。失敗時は空文字列。
     */
    Container::String GetExecutableDirectory();

} // namespace NorvesLib::Core::Platform
