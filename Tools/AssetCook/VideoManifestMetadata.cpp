#include "VideoManifestMetadata.h"
#include "Asset/AssetPackageFormat.h"
#include "Text/JsonDocument.h"
#include <algorithm>
#include <charconv>

namespace NorvesLib::Tools::AssetCook::Detail
{
    using Core::Asset::AssetCookedReference;
    using Core::Asset::AssetKind;
    using Core::Container::AnsiString;
    using Core::Container::Span;

    AnsiString BuildVideoMetadataJson(const Core::Asset::AssetVideoMetadata& video, Span<const VideoFrameHash> frames)
    {
        AnsiString json;
        const auto number = [&](auto value)
        {
            char digits[64];
            const auto end = std::to_chars(digits, digits + sizeof(digits), value);
            json.append(digits, static_cast<size_t>(end.ptr - digits));
        };
        json += "{\n        \"frame_count\":";
        number(video.FrameCount);
        json += ",\n        \"fps_numerator\":";
        number(video.FpsNumerator);
        json += ",\n        \"fps_denominator\":";
        number(video.FpsDenominator);
        json += ",\n        \"fps\":";
        number(video.GetFramesPerSecond());
        json += ",\n        \"duration\":";
        number(video.GetDurationSeconds());
        if (!frames.empty())
        {
            json += ",\n        \"frame_hashes\":[";
            for (size_t i = 0; i < frames.size(); ++i)
            {
                json += i ? ",\"" : "\"";
                json += Core::Asset::FormatAssetHashHex(frames[i].Y);
                json += ':';
                json += Core::Asset::FormatAssetHashHex(frames[i].U);
                json += ':';
                json += Core::Asset::FormatAssetHashHex(frames[i].V);
                json += '"';
            }
            json += ']';
        }
        json += "\n      }";
        return json;
    }

    namespace
    {
        uint64_t ComputeFrameHashesDigest(Span<const VideoFrameHash> frames)
        {
            uint64_t digest = Core::Asset::AssetPackageFormatV1::Fnv1a64OffsetBasis;
            for (const auto& frame : frames)
            {
                // 表示順に各面のハッシュを下位バイトから取り込む。
                for (uint64_t plane : {frame.Y, frame.U, frame.V})
                {
                    for (size_t i = 0; i < sizeof(plane); ++i)
                    {
                        digest ^= static_cast<uint8_t>(plane);
                        digest *= Core::Asset::AssetPackageFormatV1::Fnv1a64Prime;
                        plane >>= 8;
                    }
                }
            }
            return digest;
        }

        bool ReadFrame(const Core::JsonValue& value, VideoFrameHash& frame)
        {
            const auto& text = value.AsString();
            if (!value.IsString() || text.size() != 50 || text[16] != ':' || text[33] != ':')
            {
                return false;
            }
            const auto plane = [&](size_t offset, uint64_t& hash)
            {
                char digits[16];
                for (size_t i = 0; i < sizeof(digits); ++i)
                {
                    const auto ch = text[offset + i];
                    if (static_cast<uint32_t>(ch) > 127)
                    {
                        return false;
                    }
                    digits[i] = static_cast<char>(ch);
                }
                return Core::Asset::TryParseAssetHashHex({digits, sizeof(digits)}, hash);
            };
            return plane(0, frame.Y) && plane(17, frame.U) && plane(34, frame.V);
        }

        FrameHashStatus ReadFrames(const Core::JsonValue& metadata, uint32_t count,
                                   Core::Container::VariableArray<VideoFrameHash>& frames)
        {
            const auto values = metadata.FindMember("frame_hashes");
            if (!values.IsValid())
            {
                return FrameHashStatus::Missing;
            }
            size_t fields = 0;
            for (size_t i = 0; i < metadata.GetObjectSize(); ++i)
            {
                fields += metadata.GetMemberName(i) == TEXT("frame_hashes");
            }
            if (fields != 1 || !values.IsArray() || values.GetArraySize() != count)
            {
                return FrameHashStatus::Invalid;
            }
            frames.reserve(count);
            for (size_t i = 0; i < count; ++i)
            {
                if (!ReadFrame(values.GetArrayElement(i), frames.emplace_back()))
                {
                    return FrameHashStatus::Invalid;
                }
            }
            return FrameHashStatus::Valid;
        }

        // JsonDocument は数値を double に変換する。未知の欄も精度と書式を保てるように、
        // 解析済みのキーと同じ位置にある metadata の範囲だけを原文から切り出す。
        void LocateMetadata(Span<const uint8_t> bytes, const Core::JsonValue& root, Span<Span<const uint8_t>> objects)
        {
            const auto assets = root.FindMember("assets");
            size_t depth = 0, rootMember = 0, member = 0, index = 0, start = 0;
            bool inAssets = false, inString = false, metadata = false;
            for (size_t i = 0; i < bytes.size() && index < assets.GetArraySize(); ++i)
            {
                const auto ch = bytes[i];
                if (inString && ch == '\\')
                {
                    ++i;
                }
                else if (ch == '"')
                {
                    inString = !inString;
                }
                else if (!inString)
                {
                    if (ch == ':' && depth == 1)
                    {
                        inAssets = root.GetMemberName(rootMember++) == TEXT("assets");
                    }
                    else if (ch == ':' && inAssets && depth == 3)
                    {
                        metadata = assets.GetArrayElement(index).GetMemberName(member++) == TEXT("metadata");
                    }
                    else if (ch == '{' || ch == '[')
                    {
                        if (metadata && depth == 3)
                        {
                            start = i;
                        }
                        ++depth;
                    }
                    else if (ch == '}' || ch == ']')
                    {
                        --depth;
                        if (inAssets && depth == 3 && metadata)
                        {
                            objects[index] = {bytes.data() + start, i - start + 1};
                            metadata = false;
                        }
                        if (inAssets && depth == 2)
                        {
                            ++index;
                            member = 0;
                            metadata = false;
                        }
                    }
                }
            }
        }

        // マニフェストで検査済みの論理パスとバリアントは ASCII に限られる。
        AnsiString ReadKey(const Core::JsonValue& value)
        {
            AnsiString key;
            for (const auto ch : value.AsString())
            {
                key += static_cast<char>(ch);
            }
            return key;
        }
    }

    bool VideoManifestMetadata::Load(Span<const uint8_t> bytes, const Core::Asset::AssetManifest& manifest,
                                     AnsiString& error)
    {
        m_Videos.clear();
        size_t videoCount = 0;
        for (size_t i = 0; i < manifest.GetReferenceCount(); ++i)
        {
            videoCount += manifest.GetReference(i).Kind == AssetKind::Video;
        }
        if (!videoCount)
        {
            return true;
        }

        Core::JsonDocument document;
        if (!Core::JsonDocument::TryParseUtf8(bytes, document))
        {
            error = "動画のマニフェストを解析できませんでした。";
            return false;
        }
        const auto root = document.GetRoot();
        const auto assets = root.FindMember("assets");
        Core::Container::VariableArray<Span<const uint8_t>> objects(assets.GetArraySize());
        LocateMetadata(bytes, root, objects);
        for (size_t i = 0; i < assets.GetArraySize(); ++i)
        {
            const auto asset = assets.GetArrayElement(i);
            if (asset.FindMember("kind").AsString() != TEXT("video"))
            {
                continue;
            }
            const auto found = manifest.Resolve(ReadKey(asset.FindMember("logical_path")), AssetKind::Video,
                                                ReadKey(asset.FindMember("variant")));
            if (!found.ShouldUseCooked() || objects[i].empty())
            {
                error = "マニフェストの動画に対応する metadata が見つかりません。";
                return false;
            }
            const auto& row = found.Reference;
            auto& entry = m_Videos[{row.LogicalPath, row.Variant}];
            entry.Video = row.VideoMetadata;
            entry.CookedHash = row.CookedHash;
            size_t fields = 0;
            for (size_t j = 0; j < asset.GetObjectSize(); ++j)
            {
                fields += asset.GetMemberName(j) == TEXT("metadata");
            }
            entry.Status = fields == 1 ? ReadFrames(asset.FindMember("metadata"), row.VideoMetadata.FrameCount, entry.Frames)
                                       : FrameHashStatus::Invalid;
            if (entry.Status == FrameHashStatus::Valid)
            {
                entry.FrameHashesDigest = ComputeFrameHashesDigest(entry.Frames);
            }
            entry.Json.append(reinterpret_cast<const char*>(objects[i].data()), objects[i].size());
        }
        if (m_Videos.size() != videoCount)
        {
            error = "マニフェストの動画と metadata を対応付けられませんでした。";
            return false;
        }
        return true;
    }

    const VideoManifestMetadata::Entry* VideoManifestMetadata::Find(const AssetCookedReference& row) const
    {
        if (row.Kind != AssetKind::Video)
        {
            return nullptr;
        }
        const auto it = m_Videos.find({row.LogicalPath, row.Variant});
        return it == m_Videos.end() ? nullptr : &it->second;
    }

    bool VideoManifestMetadata::TryGetFrameHashesDigest(const AssetCookedReference& row, uint64_t& digest) const
    {
        const auto* entry = Find(row);
        if (!entry || entry->Status != FrameHashStatus::Valid)
        {
            return false;
        }
        digest = entry->FrameHashesDigest;
        return true;
    }

    bool VideoManifestMetadata::FailInvalidFrameHashes(const AssetCookedReference& row, AnsiString& error)
    {
        error = "動画「";
        error += row.LogicalPath;
        error += "」の frame_hashes が不正です。この動画を cook し直してください。";
        return false;
    }

    bool VideoManifestMetadata::Preserve(AssetCookedReference& row, AnsiString& error, bool requireHashes) const
    {
        if (row.Kind != AssetKind::Video)
        {
            return true;
        }
        const auto* entry = Find(row);
        const auto status = entry ? entry->Status : FrameHashStatus::Missing;
        const bool sameVideo = entry && entry->Video == row.VideoMetadata && entry->CookedHash == row.CookedHash;
        if (status == FrameHashStatus::Invalid || (requireHashes && status == FrameHashStatus::Missing) ||
            (status == FrameHashStatus::Valid && !sameVideo))
        {
            return FailInvalidFrameHashes(row, error);
        }
        if (sameVideo)
        {
            row.PreservedMetadataJson = entry->Json;
        }
        return true;
    }

    bool VideoManifestMetadata::Matches(const AssetCookedReference& row, Span<const VideoFrameHash> expected) const
    {
        const auto* entry = Find(row);
        return entry && entry->Status == FrameHashStatus::Valid &&
               std::equal(entry->Frames.begin(), entry->Frames.end(), expected.begin(), expected.end());
    }
}
