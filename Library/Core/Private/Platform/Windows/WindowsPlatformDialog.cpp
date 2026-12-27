#include "Platform/PlatformDialog.h"

#include "Container/VariableArray.h"

#include <Windows.h>
#include <shellapi.h>
#pragma comment(lib, "Shell32.lib")

namespace NorvesLib::Core::Platform
{
    namespace
    {
        Container::WideString DecodeUtf8(const char* text, DWORD flags)
        {
            if (!text || *text == '\0')
            {
                return {};
            }

            const int count = MultiByteToWideChar(CP_UTF8, flags, text, -1, nullptr, 0);
            if (count <= 0)
            {
                return {};
            }

            Container::VariableArray<wchar_t> buffer(count);
            if (MultiByteToWideChar(CP_UTF8, flags, text, -1, buffer.data(), count) != count)
            {
                return {};
            }
            return Container::WideString(buffer.data());
        }
    }

    void ShowFatalErrorDialog(const char* titleUtf8, const char* messageUtf8, const char* reportDirectoryUtf8)
    {
        const Container::WideString title = DecodeUtf8(titleUtf8, 0);
        Container::WideString message = DecodeUtf8(messageUtf8, 0);
        const Container::WideString reportDirectory = DecodeUtf8(reportDirectoryUtf8, 0);
        if (reportDirectory.empty())
        {
            MessageBoxW(nullptr, message.c_str(), title.c_str(), MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
            return;
        }

        message += L"\n\n報告の保存先: ";
        message += reportDirectory;
        message += L"\n報告のフォルダを開きますか?";
        if (MessageBoxW(nullptr, message.c_str(), title.c_str(), MB_YESNO | MB_ICONERROR | MB_SETFOREGROUND) == IDYES)
        {
            ShellExecuteW(nullptr, L"open", reportDirectory.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    }

    bool IsDialogSuppressedByEnvironment()
    {
        wchar_t value[2] = {};
        const DWORD length = GetEnvironmentVariableW(L"NORVES_NO_DIALOG", value, 2);
        return length == 1 && value[0] == L'1';
    }

    Container::String ResolveFullPathForDisplay(const Container::String& path)
    {
        if (path.find('\0') != Container::String::npos)
        {
            return path;
        }

        const Container::WideString widePath = DecodeUtf8(path.c_str(), MB_ERR_INVALID_CHARS);
        if (widePath.empty())
        {
            return path;
        }

        const DWORD required = GetFullPathNameW(widePath.c_str(), 0, nullptr, nullptr);
        if (required == 0)
        {
            return path;
        }

        Container::VariableArray<wchar_t> fullPath(required);
        const DWORD length = GetFullPathNameW(widePath.c_str(), required, fullPath.data(), nullptr);
        if (length == 0 || length >= required)
        {
            return path;
        }

        const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, fullPath.data(), -1, nullptr, 0, nullptr, nullptr);
        if (count <= 0)
        {
            return path;
        }

        Container::VariableArray<char> utf8Path(count);
        if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, fullPath.data(), -1, utf8Path.data(), count, nullptr, nullptr) != count)
        {
            return path;
        }
        return Container::String(utf8Path.data());
    }

} // namespace NorvesLib::Core::Platform
