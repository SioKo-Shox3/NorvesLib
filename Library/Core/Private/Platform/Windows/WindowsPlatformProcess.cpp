#include "Platform/PlatformProcess.h"
#include "Platform/PlatformFile.h"
#include "Platform/PlatformString.h"
#include "Container/VariableArray.h"

#include <cwchar>
#include <Windows.h>

namespace NorvesLib::Core::Platform
{

    Container::String GetExecutablePath()
    {
        constexpr DWORD maxBufferSize = 32768;
        DWORD bufferSize = 260;
        Container::VariableArray<wchar_t> buffer(bufferSize);
        for (;;)
        {
            const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), bufferSize);
            if (length == 0)
            {
                return {};
            }
            if (length < bufferSize)
            {
                Container::String path;
                if (!WideToUtf8(buffer.data(), length, path))
                {
                    return {};
                }
                return path;
            }
            if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || bufferSize == maxBufferSize)
            {
                return {};
            }

            bufferSize = bufferSize < maxBufferSize / 2 ? bufferSize * 2 : maxBufferSize;
            buffer.resize(bufferSize);
        }
    }

    bool SetWorkingDirectory(const Container::String& path)
    {
        uint32_t error;
        return SetWorkingDirectory(path, error);
    }

    bool SetWorkingDirectory(const Container::String& path, uint32_t& outError)
    {
        if (path.empty())
        {
            outError = ERROR_INVALID_NAME;
            return false;
        }

        Container::WideString widePath;
        if (!Utf8ToWide(path, widePath))
        {
            outError = ERROR_NO_UNICODE_TRANSLATION;
            return false;
        }
        for (wchar_t& value : widePath)
        {
            if (value == L'/')
            {
                value = L'\\';
            }
        }
        if (SetCurrentDirectoryW(widePath.c_str()))
        {
            outError = ERROR_SUCCESS;
            return true;
        }

        outError = GetLastError();
        constexpr DWORD directoryLengthLimit = MAX_PATH - 1;
        if (outError != ERROR_FILENAME_EXCED_RANGE && widePath.size() < directoryLengthLimit)
        {
            return false;
        }
        Container::WideString native;
        const uint32_t pathError = ToNativePath(path, native);
        if (pathError != ERROR_SUCCESS)
        {
            if (pathError == ERROR_FILENAME_EXCED_RANGE)
            {
                outError = pathError;
            }
            return false;
        }
        Container::VariableArray<wchar_t> buffer(MAX_PATH);
        DWORD length;
        for (;;)
        {
            length = GetShortPathNameW(native.c_str(), buffer.data(), static_cast<DWORD>(buffer.size()));
            if (length == 0)
            {
                return false;
            }
            if (length < buffer.size())
            {
                break;
            }
            buffer.resize(length);
        }

        Container::WideString shortPath;
        shortPath.append(buffer.data(), length);
        if (_wcsnicmp(shortPath.c_str(), L"\\\\?\\UNC\\", 8) == 0)
        {
            shortPath.replace(0, 8, L"\\\\");
        }
        else if (shortPath.size() >= 7 && shortPath[5] == L':' && shortPath[6] == L'\\' &&
            std::wcsncmp(shortPath.c_str(), L"\\\\?\\", 4) == 0)
        {
            shortPath.replace(0, 4, {});
        }

        if (shortPath.size() >= directoryLengthLimit)
        {
            outError = ERROR_FILENAME_EXCED_RANGE;
            return false;
        }
        if (!SetCurrentDirectoryW(shortPath.c_str()))
        {
            return false;
        }
        outError = ERROR_SUCCESS;
        return true;
    }

    Container::String GetExecutableDirectory()
    {
        Container::String execPath = GetExecutablePath();
        if (execPath.empty())
        {
            return Container::String{};
        }

        // バックスラッシュを優先して検索し、なければスラッシュで試みる
        Container::String::size_type pos = execPath.FindLast('\\');
        if (pos == Container::String::npos)
        {
            pos = execPath.FindLast('/');
        }
        if (pos == Container::String::npos)
        {
            return Container::String{};
        }
        return execPath.Substring(0, pos);
    }

} // namespace NorvesLib::Core::Platform
