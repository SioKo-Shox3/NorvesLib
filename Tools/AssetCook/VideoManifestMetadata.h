#pragma once

#include "Asset/AssetManifest.h"
#include "Container/Map.h"
#include "VideoFrameHashes.h"

namespace NorvesLib::Tools::AssetCook::Detail
{
    [[nodiscard]] Core::Container::AnsiString BuildVideoMetadataJson(
        const Core::Asset::AssetVideoMetadata& video, Core::Container::Span<const VideoFrameHash> frames);

    enum class FrameHashStatus { Missing, Valid, Invalid };

    // 再生用の参照が保持しない欄も、同じ論理パス・種別・バリアントの動画に引き継ぐ。
    class VideoManifestMetadata
    {
    public:
        [[nodiscard]] bool Load(Core::Container::Span<const uint8_t> bytes,
                                const Core::Asset::AssetManifest& manifest, Core::Container::AnsiString& error);
        [[nodiscard]] bool TryGetFrameHashesDigest(const Core::Asset::AssetCookedReference& row, uint64_t& digest) const;
        [[nodiscard]] bool Preserve(Core::Asset::AssetCookedReference& row, Core::Container::AnsiString& error,
                                    bool requireHashes = false) const;
        [[nodiscard]] static bool FailInvalidFrameHashes(const Core::Asset::AssetCookedReference& row,
                                                         Core::Container::AnsiString& error);
        [[nodiscard]] bool Matches(const Core::Asset::AssetCookedReference& row,
                                   Core::Container::Span<const VideoFrameHash> expected) const;

    private:
        struct Key
        {
            Core::Container::AnsiString Path, Variant;
            bool operator<(const Key& other) const
            {
                return Path != other.Path ? Path < other.Path : Variant < other.Variant;
            }
        };
        struct Entry
        {
            FrameHashStatus Status = FrameHashStatus::Missing;
            Core::Container::VariableArray<VideoFrameHash> Frames;
            Core::Container::AnsiString Json;
            Core::Asset::AssetVideoMetadata Video;
            uint64_t CookedHash = 0;
            uint64_t FrameHashesDigest = 0;
        };
        const Entry* Find(const Core::Asset::AssetCookedReference& row) const;
        Core::Container::Map<Key, Entry> m_Videos;
    };
}
