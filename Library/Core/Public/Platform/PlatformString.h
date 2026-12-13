// エンジンの UTF-8 文字列と Win32 の UTF-16 文字列を相互に変換する。
#pragma once

#include "Container/String.h"
#include <cstddef>

namespace NorvesLib::Core::Platform
{
    /** @brief UTF-8 を UTF-16 へ変える。不正な UTF-8 は false を返し、出力を空にする。空の入力は成功で、出力は空。 */
    bool Utf8ToWide(const char* text, size_t length, Container::WideString& outText);
    bool Utf8ToWide(const Container::String& text, Container::WideString& outText);

    /** @brief UTF-16 を UTF-8 へ変える。対にならないサロゲートは false を返し、出力を空にする。空の入力は成功で、出力は空。 */
    bool WideToUtf8(const wchar_t* text, size_t length, Container::String& outText);
    bool WideToUtf8(const Container::WideString& text, Container::String& outText);
} // namespace NorvesLib::Core::Platform
