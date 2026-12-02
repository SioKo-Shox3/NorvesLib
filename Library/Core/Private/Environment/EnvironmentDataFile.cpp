// 環境データのファイルサイズと完全読み込みを確認し、UTF-8 BOM を取り除く。
#include "EnvironmentDataFile.h"
#include "Platform/PlatformString.h"

#include <filesystem>
#include <fstream>

namespace NorvesLib::Core::Environment
{
    namespace
    {
        bool FileError(Container::String* pOutError, const TCHAR* message)
        {
            if (pOutError)
            {
                *pOutError = message;
            }
            return false;
        }
    } // 無名名前空間

    EnvironmentDataLocation::EnvironmentDataLocation(const Container::String& rootDirectory)
        : m_RootDirectory(rootDirectory)
    {
    }

    EnvironmentDataLocation EnvironmentDataLocation::FromRuntimePaths(const Platform::RuntimePaths& paths)
    {
        EnvironmentDataLocation location;
        location.m_RuntimePaths = paths;
        location.m_bUseRuntimePaths = true;
        return location;
    }

    Container::String EnvironmentDataLocation::Resolve(const Container::String& relativePath) const
    {
        if (m_bUseRuntimePaths)
        {
            // "Assets" で始まるパスは選んだ資産のルートの下へ置く(資産のルートが決まらなければ作業ディレクトリのまま)。
            return m_RuntimePaths.ResolveContentPath(relativePath);
        }
        if (m_RootDirectory.empty())
        {
            return relativePath;
        }
        // std::filesystem::path(根) / 相対パス と同じく、根が区切りで終わるときは区切りを重ねない。
        const char last = m_RootDirectory.back();
        return (last == '/' || last == '\\') ? m_RootDirectory + relativePath : m_RootDirectory + "/" + relativePath;
    }

    const Container::String& EnvironmentDataLocation::GetRootDirectory() const
    {
        return m_RootDirectory;
    }

    std::filesystem::path MakeEnvironmentFilePath(const EnvironmentDataLocation& location, const Container::String& relativePath)
    {
        Container::WideString widePath;
        if (!Platform::Utf8ToWide(location.Resolve(relativePath), widePath))
        {
            return {};
        }
        return std::filesystem::path(widePath.c_str());
    }

    bool ReadEnvironmentDataFile(const EnvironmentDataLocation& location, const Container::String& relativePath,
                                 Container::VariableArray<uint8_t>& outBytes, Container::String* pOutError)
    {
        if (pOutError)
        {
            pOutError->clear();
        }
        try
        {
            const std::filesystem::path filePath = MakeEnvironmentFilePath(location, relativePath);
            std::error_code error;
            if (!std::filesystem::is_regular_file(filePath, error) || error)
            {
                return FileError(pOutError, _T("環境データのファイルが見つからないか、通常のファイルではありません"));
            }
            std::ifstream file(filePath, std::ios::binary | std::ios::ate);
            if (!file)
            {
                return FileError(pOutError, _T("環境データのファイルを開けません"));
            }
            const auto length = file.tellg();
            if (length <= 0 || length > 1048576)
            {
                return FileError(pOutError, _T("環境データのファイルの大きさは 1～1048576 バイトが必要です"));
            }
            Container::VariableArray<uint8_t> bytes(static_cast<size_t>(length), 0);
            file.seekg(0);
            if (!file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())) ||
                file.peek() != std::char_traits<char>::eof())
            {
                return FileError(pOutError, _T("環境データのファイルを最後まで読めません"));
            }
            if (bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf)
            {
                bytes.erase(bytes.begin(), bytes.begin() + 3);
            }
            outBytes.swap(bytes);
            return true;
        }
        catch (...)
        {
            return FileError(pOutError, _T("環境データのファイルの読み込み中に例外が発生しました"));
        }
    }
} // 名前空間 NorvesLib::Core::Environment
