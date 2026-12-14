#include "Resource/GltfBufferFile.h"
#include "Resource/GltfNativePath.h"
#include "FileStream/FileStream.h"
#include <limits>
#include <system_error>

namespace NorvesLib::Core::Gltf
{
    ExternalBufferReadResult ReadBufferFile(Container::Span<const uint8_t> uri,
        Container::VariableArray<uint8_t>& bytes, void* context)
    {
        return ReadBufferFileWithPath(uri, bytes, context, nullptr);
    }
    ExternalBufferReadResult ReadBufferFileWithPath(Container::Span<const uint8_t> uri,
        Container::VariableArray<uint8_t>& bytes, void* context, std::filesystem::path* outResolvedPath)
    {
        bytes.clear();
        if (!context || !IsValidRelativeBufferUri(uri))
        {
            return ExternalBufferReadResult::InvalidPath;
        }
        Container::String utf8Uri;
        utf8Uri.append(reinterpret_cast<const char*>(uri.data()), uri.size());
        const auto relative = Gltf::MakeNativeSourcePath(utf8Uri);
        if (relative.empty())
        {
            return ExternalBufferReadResult::InvalidPath;
        }

        auto& fileContext = *static_cast<BufferFileContext*>(context);
        const auto& source = fileContext.SourceFile;
        if (source.empty() || !source.has_filename() || source.filename() == "." || source.filename() == "..")
        {
            return ExternalBufferReadResult::SourcePathError;
        }
        std::error_code error;
        const auto absolute = std::filesystem::absolute(source,error);
        if (error)
        {
            return ExternalBufferReadResult::SourcePathError;
        }
        const auto directory = std::filesystem::weakly_canonical(absolute.parent_path(),error);
        if (error)
        {
            return ExternalBufferReadResult::SourcePathError;
        }
        const auto candidate = std::filesystem::weakly_canonical(directory/relative,error);
        if (error)
        {
            return ExternalBufferReadResult::OutsideDirectory;
        }
        auto candidatePart = candidate.begin();
        for (auto part = directory.begin(); part != directory.end(); ++part, ++candidatePart)
        {
            if (candidatePart == candidate.end() || *part != *candidatePart)
            {
                return ExternalBufferReadResult::OutsideDirectory;
            }
        }
        const auto status = std::filesystem::status(candidate,error);
        if (error || !std::filesystem::exists(status))
        {
            return ExternalBufferReadResult::OpenFailed;
        }
        if (!std::filesystem::is_regular_file(status))
        {
            return ExternalBufferReadResult::InvalidFileType;
        }
        Container::String utf8Path;
        if (!Gltf::NativeSourcePathToUtf8(candidate, utf8Path))
        {
            return ExternalBufferReadResult::OpenFailed;
        }
        auto input = NorvesLib::FileStream::FileStream::CreateUnique(utf8Path,
            FileStream::FileMode::Read, FileStream::FileAccess::Read, FileStream::FileShare::ReadWrite);
        if (!input)
        {
            return ExternalBufferReadResult::OpenFailed;
        }
        const int64_t size = input->GetSize();
        if (size < 0 || static_cast<uint64_t>(size) > std::numeric_limits<size_t>::max() ||
            static_cast<uint64_t>(size) > static_cast<uint64_t>(std::numeric_limits<std::streamsize>::max()))
        {
            return ExternalBufferReadResult::InvalidSize;
        }
        if (fileContext.MaxReadBytes != UINT64_MAX &&
            (fileContext.ReadBytes > fileContext.MaxReadBytes ||
             static_cast<uint64_t>(size) > fileContext.MaxReadBytes - fileContext.ReadBytes))
        {
            fileContext.bLimitExceeded = true;
            return ExternalBufferReadResult::InvalidSize;
        }
        bytes.resize(static_cast<size_t>(size));
        if (input->Tell() != 0)
        {
            bytes.clear();
            return ExternalBufferReadResult::ReadFailed;
        }
        if (!bytes.empty() && input->Read(bytes.data(), bytes.size()) != bytes.size())
        {
            bytes.clear();
            return ExternalBufferReadResult::ReadFailed;
        }
        if (fileContext.MaxReadBytes != UINT64_MAX)
        {
            fileContext.ReadBytes += static_cast<uint64_t>(size);
        }
        if (outResolvedPath) *outResolvedPath = candidate;
        return ExternalBufferReadResult::Success;
    }
}
