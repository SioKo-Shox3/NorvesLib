#include "Platform/PlatformPaths.h"
#include "Container/VariableArray.h"
#include "Platform/PlatformString.h"
#include <climits>
#include <cwchar>
#include <Windows.h>
#include <ShlObj.h>

namespace NorvesLib::Core::Platform
{
    namespace
    {
        bool DecodePath(const Container::String& text, Container::WideString& out)
        {
            if (text.empty() || text.size() > INT_MAX)
            {
                return false;
            }
            for (const char value : text)
            {
                if (value == '\0')
                {
                    return false;
                }
            }
            return Utf8ToWide(text, out);
        }

        Container::String EncodePath(const wchar_t* path)
        {
            Container::String result;
            WideToUtf8(path, std::wcslen(path), result);
            return result;
        }

        bool EnsureDirectory(const Container::WideString& path)
        {
            if (CreateDirectoryW(path.c_str(), nullptr))
            {
                return true;
            }
            if (GetLastError() != ERROR_ALREADY_EXISTS)
            {
                return false;
            }
            const DWORD attributes = GetFileAttributesW(path.c_str());
            return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        }
    }

    bool IsAppNameValid(const wchar_t* name, size_t length) noexcept
    {
        if (!name || !length || (length == 1 && name[0] == L'.') ||
            (length == 2 && name[0] == L'.' && name[1] == L'.'))
        {
            return false;
        }
        // Win32 が末尾を除去して別名や親ディレクトリとして扱うことを防ぐ。
        if (name[length - 1] == L'.' || name[length - 1] == L' ')
        {
            return false;
        }
        for (size_t i = 0; i < length; ++i)
        {
            const wchar_t value = name[i];
            if (value < 32 || (value >= 127 && value <= 159) || value == L'\\' || value == L'/' ||
                value == L':' || value == L'*' || value == L'?' || value == L'"' || value == L'<' || value == L'>' || value == L'|')
            {
                return false;
            }
        }
        return true;
    }

    bool IsWindowsReservedDeviceName(const wchar_t* name, size_t length) noexcept
    {
        if (!name)
        {
            return false;
        }

        size_t stemLength = 0;
        while (stemLength < length && name[stemLength] != L'.')
        {
            ++stemLength;
        }
        while (stemLength && name[stemLength - 1] == L' ')
        {
            --stemLength;
        }

        // ロケールに依存せず、ASCII の小文字だけを大文字にそろえる。
        const auto matches = [name]<size_t N>(size_t count, const wchar_t (&device)[N]) noexcept
        {
            if (count != N - 1)
            {
                return false;
            }
            for (size_t i = 0; i < count; ++i)
            {
                wchar_t ch = name[i];
                if (ch >= L'a' && ch <= L'z')
                {
                    ch = static_cast<wchar_t>(ch - L'a' + L'A');
                }
                if (ch != device[i])
                {
                    return false;
                }
            }
            return true;
        };

        if (stemLength == 4)
        {
            const wchar_t digit = name[3];
            const bool bDeviceNumber = (digit >= L'0' && digit <= L'9') ||
                                       digit == L'¹' || digit == L'²' || digit == L'³';
            return bDeviceNumber && (matches(3, L"COM") || matches(3, L"LPT"));
        }
        return matches(stemLength, L"CON") || matches(stemLength, L"PRN") ||
               matches(stemLength, L"AUX") || matches(stemLength, L"NUL") ||
               matches(stemLength, L"CONIN$") || matches(stemLength, L"CONOUT$");
    }

    Container::String GetUserDataDirectoryUnder(const Container::String& rootDirectory, const Container::String& appName)
    {
        Container::WideString root;
        Container::WideString name;
        if (!DecodePath(rootDirectory, root) || !DecodePath(appName, name) ||
            !IsAppNameValid(name.data(), name.size()))
        {
            return {};
        }
        Container::VariableArray<wchar_t> buffer(32768);
        const DWORD length = GetFullPathNameW(root.c_str(), static_cast<DWORD>(buffer.size()), buffer.data(), nullptr);
        if (length == 0 || length >= buffer.size())
        {
            return {};
        }
        Container::WideString path;
        for (DWORD index = 0; index < length; ++index)
        {
            const wchar_t value = buffer[index] == L'/' ? L'\\' : buffer[index];
            path.append(&value, 1);
        }
        if (path.back() != L'\\')
        {
            path.append(L"\\");
        }
        path.append(L"NorvesLib\\");
        path.append(name);
        path.append(L"\\");

        // ドライブの根、UNC のサーバー名と共有名は作成対象にしない。
        size_t start = 3;
        if (path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\')
        {
            size_t separators = (path.size() >= 8 && path.Substring(0, 8) == L"\\\\?\\UNC\\") ? 4 : 2;
            start = 2;
            while (start < path.size() && separators > 0)
            {
                if (path[start++] == L'\\')
                {
                    --separators;
                }
            }
        }
        for (size_t index = start; index < path.size(); ++index)
        {
            if (path[index] == L'\\' && !EnsureDirectory(path.Substring(0, index)))
            {
                return {};
            }
        }
        return EncodePath(path.c_str());
    }

    Container::String GetUserDataDirectory(const Container::String& appName)
    {
        PWSTR knownPath = nullptr;
        const HRESULT status = SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &knownPath);
        if (SUCCEEDED(status))
        {
            const Container::String root = knownPath ? EncodePath(knownPath) : Container::String{};
            CoTaskMemFree(knownPath);
            return GetUserDataDirectoryUnder(root, appName);
        }
        CoTaskMemFree(knownPath);
        const DWORD required = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
        if (required == 0)
        {
            return {};
        }
        Container::VariableArray<wchar_t> buffer(required);
        const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer.data(), required);
        if (length == 0 || length >= required)
        {
            return {};
        }
        return GetUserDataDirectoryUnder(EncodePath(buffer.data()), appName);
    }
} // namespace NorvesLib::Core::Platform
