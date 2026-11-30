#include "Platform/PlatformProcess.h"
#include "Platform/PlatformString.h"
#include "Container/VariableArray.h"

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
        if (!SetCurrentDirectoryW(widePath.c_str()))
        {
            outError = GetLastError();
            return false;
        }

        outError = 0;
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
