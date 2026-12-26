#pragma once

#include "Container/String.h"
#include <cstddef>

namespace NorvesLib::Core::Platform
{
    /**
     * @brief アプリ名をフォルダ名に使えるか、ユーザーデータとクラッシュ報告に共通の規則で判定する。
     * ヒープを使わず、終端を除く length 文字を調べる。途中に NUL があれば使えない。
     * Windows の予約名かどうかは判定に含めない。クラッシュ報告ではパスの書き方を選ぶときに調べる。
     */
    bool IsAppNameValid(const wchar_t* name, size_t length) noexcept;

    /**
     * @brief 拡張パスを使うかを決めるため、Windows の予約デバイス名かどうかを調べる。
     * ヒープを使わず、終端を除く length 文字のうち最初のピリオドより前を調べる。
     * 末尾の半角空白を除き、ASCII の大文字と小文字を区別せずに比べる。
     */
    bool IsWindowsReservedDeviceName(const wchar_t* name, size_t length) noexcept;

    /** @brief 利用者のデータ保存先を作成し、末尾が逆斜線の UTF-8 パスを返す。失敗時は空。 */
    Container::String GetUserDataDirectory(const Container::String& appName);

    /** @brief 指定した根の下に NorvesLib とアプリのディレクトリを作成する。失敗時は空。 */
    Container::String GetUserDataDirectoryUnder(const Container::String& rootDirectory, const Container::String& appName);
} // namespace NorvesLib::Core::Platform
