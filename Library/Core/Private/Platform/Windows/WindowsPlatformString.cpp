// Win32 の厳密な変換を使い、UTF-8 と UTF-16 を明示された長さで相互に変換する。
#include "Platform/PlatformString.h"
#include "Container/VariableArray.h"
#include <algorithm>
#include <climits>
#include <Windows.h>

namespace NorvesLib::Core::Platform
{
    namespace
    {
        template <typename CharT>
        void AppendConvertedText(const Container::VariableArray<CharT>& buffer, Container::TString<CharT>& outText)
        {
            outText.append(buffer.data(), buffer.size());
            // TString::append のコピーは途中の NUL で止まるため、NUL 以降を補う。
            const auto nul = std::find(buffer.begin(), buffer.end(), CharT{});
            std::copy(nul, buffer.end(), outText.begin() + (nul - buffer.begin()));
        }
    }

    bool Utf8ToWide(const char* text, size_t length, Container::WideString& outText)
    {
        outText.clear();
        if (length == 0)
        {
            return true;
        }
        if (!text || length > INT_MAX)
        {
            return false;
        }

        const int inputLength = static_cast<int>(length);
        const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, inputLength, nullptr, 0);
        if (count == 0)
        {
            return false;
        }
        Container::VariableArray<wchar_t> buffer(static_cast<size_t>(count));
        if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, inputLength, buffer.data(), count) != count)
        {
            return false;
        }
        AppendConvertedText(buffer, outText);
        return true;
    }

    bool Utf8ToWide(const Container::String& text, Container::WideString& outText)
    {
        return Utf8ToWide(text.data(), text.size(), outText);
    }

    bool WideToUtf8(const wchar_t* text, size_t length, Container::String& outText)
    {
        outText.clear();
        if (length == 0)
        {
            return true;
        }
        if (!text || length > INT_MAX)
        {
            return false;
        }

        const int inputLength = static_cast<int>(length);
        const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, inputLength, nullptr, 0, nullptr, nullptr);
        if (count == 0)
        {
            return false;
        }
        Container::VariableArray<char> buffer(static_cast<size_t>(count));
        if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, inputLength, buffer.data(), count, nullptr, nullptr) != count)
        {
            return false;
        }
        AppendConvertedText(buffer, outText);
        return true;
    }

    bool WideToUtf8(const Container::WideString& text, Container::String& outText)
    {
        return WideToUtf8(text.data(), text.size(), outText);
    }
} // namespace NorvesLib::Core::Platform
