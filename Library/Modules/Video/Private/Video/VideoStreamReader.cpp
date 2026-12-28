#include "Video/VideoStreamReader.h"
#include "Asset/AssetSystem.h"
#include "Asset/PackageIndex.h"
#include "Asset/PackageSource.h"
#include "Logging/LogMacros.h"

#include <utility>

namespace NorvesLib::Modules::Video::Private
{
    namespace Asset = Core::Asset;
    namespace Container = Core::Container;

    namespace
    {
#if NORVES_ENABLE_LOGGING
        const char* DescribeHeaderError(Asset::CookedVideoParseStatus status)
        {
            using enum Asset::CookedVideoParseStatus;
            switch (status)
            {
            case BadMagic:
                return "識別子が一致しません。";
            case UnsupportedVersion:
                return "対応していないバージョンです。";
            case EndianMismatch:
                return "バイト順が一致しません。";
            case HeaderSizeMismatch:
            case RecordSizeMismatch:
                return "ヘッダまたは索引レコードの長さが規定値と異なります。";
            case UnknownFlags:
            case ReservedFieldNonZero:
                return "未定義のフラグまたは予約領域に値が設定されています。";
            case FrameCountOutOfRange:
                return "フレーム数が範囲外です。";
            case SectionOutOfRange:
                return "索引またはペイロードの範囲が不正です。";
            case UnsupportedCodec:
                return "対応していないコーデックです。";
            case UnsupportedPixelFormat:
                return "ビット深度または色差形式が規定値と異なります。";
            case UnsupportedColor:
                return "対応していない色指定です。";
            case InvalidDimensions:
                return "映像の幅または高さが範囲外です。";
            case InvalidFrameRate:
                return "フレームレートが正の既約分数ではありません。";
            case InvalidAudioReference:
                return "音声のパスまたは時間のずれが不正です。";
            default:
                return "ヘッダの内容が不正です。";
            }
        }
#endif

        Container::TSharedPtr<Asset::PackageEntrySource> OpenVideoEntry(
            const Asset::AssetFileReader& reader, const Asset::AssetCookedReference& reference)
        {
            Asset::AssetReadRequest request;
            request.InputPath = reference.CookedPackage;
            request.bAllowAbsolutePath = false;
            const auto path = reader.ResolvePath(request);
            if (path.Status != Asset::AssetReadStatus::Success)
            {
                NORVES_LOG_WARNING("Video", "動画パッケージのパスを解決できません。path=%s", request.InputPath.c_str());
                return {};
            }
            const auto package = Asset::FilePackageSource::Open(path.Path.GetResolvedPath());
            if (Container::IsNull(package))
            {
                NORVES_LOG_WARNING("Video", "動画パッケージを開けません。path=%s", request.InputPath.c_str());
                return {};
            }

            constexpr size_t headerSize = Asset::AssetPackageFormatV1::HeaderSize;
            Container::VariableArray<uint8_t> prefix(headerSize);
            if (!package->ReadRange(0, headerSize, prefix.data()))
            {
                NORVES_LOG_WARNING("Video", "動画パッケージのヘッダを読み込めません。path=%s", request.InputPath.c_str());
                return {};
            }
            const uint64_t prefixSize = Asset::PackageIndex::GetRequiredPrefixSize(prefix);
            if (prefixSize < headerSize || prefixSize > package->GetSize() || prefixSize > prefix.max_size())
            {
                NORVES_LOG_WARNING("Video", "パッケージのヘッダまたは索引の範囲が不正です。path=%s", request.InputPath.c_str());
                return {};
            }
            prefix.resize(static_cast<size_t>(prefixSize));
            if (!package->ReadRange(headerSize, prefix.size() - headerSize, prefix.data() + headerSize))
            {
                NORVES_LOG_WARNING("Video", "パッケージの索引を読み込めません。path=%s", request.InputPath.c_str());
                return {};
            }

            Asset::PackageIndex index;
            const auto status = Asset::PackageIndex::Build(prefix, package->GetSize(), index);
            if (status != Asset::PackageIndexBuildStatus::Success)
            {
                NORVES_LOG_WARNING("Video", "パッケージの索引が不正です。path=%s status=%u",
                                   request.InputPath.c_str(), static_cast<unsigned>(status));
                return {};
            }
            Asset::PackageIndexEntry entry;
            if (!index.Find(reference.EntryName, reference.EntryType, entry))
            {
                NORVES_LOG_WARNING("Video", "索引に名前と種別が一致する動画がありません。entry=%s", reference.EntryName.c_str());
                return {};
            }
            if (entry.PayloadHash != reference.CookedHash)
            {
                NORVES_LOG_WARNING("Video", "マニフェストとパッケージ索引のハッシュが一致しません。entry=%s", entry.Name.c_str());
                return {};
            }
            auto source = Asset::PackageEntrySource::Open(package, entry.GetLocation());
            if (Container::IsNull(source))
            {
                NORVES_LOG_WARNING("Video", "動画のエントリを開けません。entry=%s", entry.Name.c_str());
            }
            return source;
        }
    } // namespace

    VideoPlaybackError VideoStreamReader::Open(const Asset::AssetSystem& assets, Container::AnsiStringView logicalPath,
                                               Container::AnsiStringView variant)
    try
    {
        const auto resolved = assets.FindCookedVariant(logicalPath, Asset::AssetKind::Video, variant);
        *this = {};
        if (!resolved.ShouldUseCooked())
        {
            NORVES_LOG_WARNING("Video", "マニフェストから指定のクック済み動画を取得できません。status=%u",
                               static_cast<unsigned>(resolved.Status));
            return VideoPlaybackError::AssetNotFound;
        }
        const auto& reference = resolved.Reference;
        if (reference.Format != Asset::CookedVideoFormatV0::ManifestFormat ||
            reference.EntryType != Asset::CookedVideoFormatV0::EntryType)
        {
            NORVES_LOG_WARNING("Video", "マニフェストの形式名または種別が NVVID v0 と一致しません。path=%s",
                               reference.LogicalPath.c_str());
            return VideoPlaybackError::InvalidVideoFormat;
        }

        auto entry = OpenVideoEntry(assets.GetCookedFileReader(), reference);
        if (Container::IsNull(entry))
        {
            return VideoPlaybackError::PackageReadFailed;
        }

        constexpr size_t headerSize = Asset::CookedVideoFormatV0::HeaderSize;
        if (entry->GetSize() < headerSize)
        {
            NORVES_LOG_WARNING("Video", "動画のエントリが NVVID のヘッダより短いため、読み込めません。path=%s",
                               reference.LogicalPath.c_str());
            return VideoPlaybackError::InvalidVideoFormat;
        }
        Container::VariableArray<uint8_t> bytes(headerSize);
        if (!entry->ReadRange(0, headerSize, bytes.data()))
        {
            NORVES_LOG_WARNING("Video", "NVVID のヘッダを読み込めません。path=%s",
                               reference.LogicalPath.c_str());
            return VideoPlaybackError::PackageReadFailed;
        }
        uint64_t indexSize = 0;
        const auto status = Asset::TryGetCookedVideoIndexSize(bytes, indexSize);
        if (status != Asset::CookedVideoParseStatus::Success)
        {
            NORVES_LOG_WARNING("Video", "NVVID のヘッダを解析できません。%s", DescribeHeaderError(status));
            return VideoPlaybackError::InvalidVideoFormat;
        }
        if (indexSize < headerSize || indexSize > entry->GetSize() || indexSize > bytes.max_size())
        {
            NORVES_LOG_WARNING("Video", "NVVID の索引がエントリまたはバッファの範囲を超えています。path=%s",
                               reference.LogicalPath.c_str());
            return VideoPlaybackError::InvalidVideoFormat;
        }
        bytes.resize(static_cast<size_t>(indexSize));
        if (!entry->ReadRange(headerSize, bytes.size() - headerSize, bytes.data() + headerSize))
        {
            NORVES_LOG_WARNING("Video", "NVVID のフレーム索引を読み込めません。path=%s",
                               reference.LogicalPath.c_str());
            return VideoPlaybackError::PackageReadFailed;
        }
        auto parsed = Asset::ParseCookedVideoIndex(bytes);
        if (!parsed.Succeeded())
        {
            if (parsed.Status == Asset::CookedVideoParseStatus::IndexHashMismatch)
            {
                NORVES_LOG_WARNING("Video", "NVVID のヘッダと索引のハッシュが記録値と一致しません。path=%s",
                                   reference.LogicalPath.c_str());
            }
            else
            {
                NORVES_LOG_WARNING("Video", "NVVID のフレームの時刻、範囲またはフラグが不正です。path=%s",
                                   reference.LogicalPath.c_str());
            }
            return VideoPlaybackError::InvalidVideoFormat;
        }
        if (parsed.Info.FileSize != entry->GetSize())
        {
            NORVES_LOG_WARNING("Video", "NVVID のファイルサイズがエントリのサイズと一致しません。path=%s",
                               reference.LogicalPath.c_str());
            return VideoPlaybackError::InvalidVideoFormat;
        }

        const auto format = MakeVideoStreamFormat(parsed.Info);
        const uint64_t lastPts = parsed.Info.Frames.back().Pts;
        int64_t duration = 0;
        if (lastPts == UINT64_MAX || !TryGetFrameTime(format, lastPts + 1, duration))
        {
            NORVES_LOG_WARNING("Video", "最後のフレームの終了時刻をナノ秒で表せません。path=%s",
                               reference.LogicalPath.c_str());
            return VideoPlaybackError::InvalidVideoFormat;
        }

        m_Entry = std::move(entry);
        m_Info = std::move(parsed.Info);
        m_Format = format;
        m_Duration = duration;
        return VideoPlaybackError::None;
    }
    catch (...)
    {
        *this = {};
        NORVES_LOG_WARNING("Video", "%s", "動画を開くためのメモリを確保できません。");
        return VideoPlaybackError::OutOfMemory;
    }

    bool VideoStreamReader::ReadFrame(size_t frame, Container::VariableArray<uint8_t>& buffer) const
    {
        uint64_t offset = 0;
        uint64_t size = 0;
        if (Container::IsNull(m_Entry))
        {
            NORVES_LOG_WARNING("Video", "動画を開いていないためフレームを読み込めません。frame=%zu", frame);
            return false;
        }
        if (!m_Info.TryGetFrameRange(frame, 1, offset, size) || size > buffer.max_size())
        {
            NORVES_LOG_WARNING("Video", "動画の索引からフレームの範囲を取得できません。frame=%zu", frame);
            return false;
        }
        try
        {
            buffer.resize(static_cast<size_t>(size));
        }
        catch (...)
        {
            NORVES_LOG_WARNING("Video", "フレームの読み込み用バッファを確保できません。frame=%zu", frame);
            return false;
        }
        if (!m_Entry->ReadRange(offset, buffer.size(), buffer.data()))
        {
            NORVES_LOG_WARNING("Video", "動画のフレームを読み込めません。frame=%zu", frame);
            return false;
        }
        return true;
    }
} // namespace NorvesLib::Modules::Video::Private
