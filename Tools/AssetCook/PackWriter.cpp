#include "PackWriter.h"

#include "Container/PointerTypes.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <numeric>
#include <utility>

#include <zstd.h>

namespace NorvesLib::Tools::AssetCook
{
    using Core::Asset::AssetPackageCompression;
    using Core::Container::AnsiString;
    using Core::Container::Span;
    using Core::Container::VariableArray;
    using namespace Core::Asset::AssetPackageFormatV1;

    namespace
    {
        bool EntryError(AnsiString& error, size_t index, const char* reason)
        {
            char number[32];
            std::snprintf(number, sizeof(number), "%zu", index + 1);
            error = number;
            error += "件目の";
            error += reason;
            return false;
        }

        bool AlignOffset(uint64_t value, uint32_t alignment, uint64_t& out)
        {
            const uint64_t mask = alignment - 1;
            if (value > UINT64_MAX - mask)
            {
                return false;
            }
            out = (value + mask) & ~mask;
            return true;
        }

        bool CheckEntries(Span<const PackWriterEntry> entries, uint64_t& nameSize, AnsiString& error)
        {
            if (entries.empty() || !entries.data())
            {
                error = "エントリを1件以上指定してください。";
                return false;
            }
            if (entries.size() > UINT32_MAX)
            {
                error = "エントリの件数が32ビットの上限を超えています。";
                return false;
            }

            nameSize = 0;
            for (size_t i = 0; i < entries.size(); ++i)
            {
                const auto& entry = entries[i];
                if (entry.Name.empty() || !entry.Name.data())
                {
                    return EntryError(error, i, "名前がありません。");
                }
                if (entry.Name.size() > UINT32_MAX)
                {
                    return EntryError(error, i, "名前が長すぎます。");
                }
                if (std::memchr(entry.Name.data(), 0, entry.Name.size()))
                {
                    return EntryError(error, i, "名前に NUL が含まれています。");
                }
                if (!entry.Payload.empty() && !entry.Payload.data())
                {
                    return EntryError(error, i, "中身を参照できません。");
                }

                // 件数と各名前の長さはともに32ビット以内なので、合計は64ビットに収まる。
                nameSize += entry.Name.size();
            }
            if (entries.size() == 1)
            {
                return true;
            }

            // 入力順を保ち、重複の判定に使う番号だけを並べ替える。
            VariableArray<uint32_t> order(entries.size());
            std::iota(order.begin(), order.end(), 0u);
            std::sort(order.begin(), order.end(), [entries](uint32_t left, uint32_t right)
            {
                const auto& a = entries[left];
                const auto& b = entries[right];
                return a.Type == b.Type ? a.Name < b.Name : a.Type < b.Type;
            });
            for (size_t i = 1; i < order.size(); ++i)
            {
                const auto& a = entries[order[i - 1]];
                const auto& b = entries[order[i]];
                if (a.Type == b.Type && a.Name == b.Name)
                {
                    return EntryError(error, std::max(order[i - 1], order[i]), "名前と種別の組が重複しています。");
                }
            }
            return true;
        }

        template<typename T>
        void WriteLe(uint8_t* dest, T value)
        {
            for (size_t i = 0; i < sizeof(T); ++i)
            {
                dest[i] = static_cast<uint8_t>(value >> (8 * i));
            }
        }

        // パッケージ内の全チャンクで圧縮設定とフレーム用の作業領域を共有する。
        struct ZstdEncoder
        {
            Core::Container::TUniquePtr<ZSTD_CCtx, decltype(&ZSTD_freeCCtx)> Context{nullptr, &ZSTD_freeCCtx};
            VariableArray<uint8_t> Frame;

            bool Encode(Span<const uint8_t> payload, VariableArray<uint8_t>& stored, size_t index, AnsiString& error)
            {
                using namespace Core::Asset::AssetPackageZstdFormat;
                const size_t count = payload.empty() ? 0 : 1 + (payload.size() - 1) / DefaultChunkSize;
                if (count > UINT32_MAX || count > (stored.max_size() - TableHeaderSize) / ChunkRecordSize)
                {
                    return EntryError(error, index, "チャンク表が大きすぎます。");
                }

                stored.resize(TableHeaderSize + count * ChunkRecordSize, 0);
                WriteLe(stored.data() + TableHeaderOffset::ChunkSize, DefaultChunkSize);
                WriteLe(stored.data() + TableHeaderOffset::ChunkCount, static_cast<uint32_t>(count));
                if (count == 0)
                {
                    return true;
                }

                if (!Context)
                {
                    Context.reset(ZSTD_createCCtx());
                    if (!Context)
                    {
                        return EntryError(error, index, "zstd 圧縮用のメモリを確保できません。");
                    }
                    if (ZSTD_isError(ZSTD_CCtx_setParameter(Context.get(), ZSTD_c_compressionLevel, 9)) ||
                        ZSTD_isError(ZSTD_CCtx_setParameter(Context.get(), ZSTD_c_contentSizeFlag, 1)) ||
                        ZSTD_isError(ZSTD_CCtx_setParameter(Context.get(), ZSTD_c_checksumFlag, 1)))
                    {
                        return EntryError(error, index, "zstd 圧縮の設定に失敗しました。");
                    }
                    const size_t bound = ZSTD_compressBound(DefaultChunkSize);
                    if (ZSTD_isError(bound) || bound > UINT32_MAX)
                    {
                        return EntryError(error, index, "zstd フレームの最大サイズを取得できません。");
                    }
                    Frame.resize(bound);
                }

                for (size_t i = 0; i < count; ++i)
                {
                    const size_t start = i * DefaultChunkSize;
                    const size_t size = std::min<size_t>(DefaultChunkSize, payload.size() - start);
                    const size_t written = ZSTD_compress2(Context.get(), Frame.data(), Frame.size(), payload.data() + start, size);
                    if (ZSTD_isError(written))
                    {
                        return EntryError(error, index, "チャンクの zstd 圧縮に失敗しました。");
                    }
                    if (written > stored.max_size() - stored.size())
                    {
                        return EntryError(error, index, "圧縮後の中身が大きすぎます。");
                    }

                    uint8_t* record = stored.data() + TableHeaderSize + i * ChunkRecordSize;
                    WriteLe(record + ChunkRecordOffset::CompressedOffset, static_cast<uint64_t>(stored.size()));
                    WriteLe(record + ChunkRecordOffset::CompressedSize, static_cast<uint32_t>(written));
                    stored.insert(stored.end(), Frame.data(), Frame.data() + written);
                }
                return true;
            }
        };

        bool CheckWriteRanges(Span<const PackWriterEntry> entries, const PackLayout& layout, AnsiString& error)
        {
            if (entries.empty() || !entries.data() || entries.size() != layout.DataOffsets.size() ||
                entries.size() != layout.PayloadHashes.size() || entries.size() != layout.Locations.size() ||
                entries.size() != layout.Storage.size() || layout.Prefix.size() < HeaderSize)
            {
                error = "エントリの一覧とパッケージの配置が一致しません。";
                return false;
            }

            uint64_t end = layout.Prefix.size();
            for (size_t i = 0; i < entries.size(); ++i)
            {
                const auto& entry = entries[i];
                const auto& storage = layout.Storage[i];
                const auto& source = storage.Source;
                const auto& location = layout.Locations[i];
                const uint64_t offset = layout.DataOffsets[i];
                const auto payload = storage.StoredBytes();
                if (!entry.Name.data() || entry.Name != source.Name || entry.Type != source.Type ||
                    entry.Compression != source.Compression || storage.ResolvedCompression != location.Compression ||
                    entry.Payload.data() != source.Payload.data() || entry.Payload.size() != location.UncompressedSize ||
                    offset != location.DataOffset || payload.size() != location.StoredSize)
                {
                    return EntryError(error, i, "入力とパッケージの配置が一致しません。");
                }
                if (offset < end || offset > layout.PackageSize || payload.size() > layout.PackageSize - offset ||
                    (!payload.empty() && !payload.data()))
                {
                    return EntryError(error, i, "書き込み範囲が不正です。");
                }
                end = offset + payload.size();
            }
            if (end != layout.PackageSize)
            {
                error = "最後のエントリの終端とパッケージの大きさが一致しません。";
                return false;
            }
            return true;
        }
    } // namespace

    bool ResolvePackCompression(PackCompression compression, Core::Asset::AssetPackageFourCC type, AssetPackageCompression& out)
    {
        using Core::Asset::MakeAssetPackageFourCC;
        switch (compression)
        {
        case PackCompression::Default:
            // テクスチャ、音声、AV1 動画は既定でそのまま格納する。
            out = type == MakeAssetPackageFourCC('T', 'e', 'x', '0') ||
                  type == MakeAssetPackageFourCC('A', 'u', 'd', '0') ||
                  type == MakeAssetPackageFourCC('A', 'u', 'd', '1') ||
                  type == MakeAssetPackageFourCC('V', 'i', 'd', '0')
                      ? AssetPackageCompression::None : AssetPackageCompression::Zstd;
            return true;
        case PackCompression::None:
            out = AssetPackageCompression::None;
            return true;
        case PackCompression::Zstd:
            out = AssetPackageCompression::Zstd;
            return true;
        default:
            return false;
        }
    }

    bool BuildPackLayout(Span<const PackWriterEntry> entries, uint32_t alignment, PackLayout& out, AnsiString& error)
    {
        if (alignment < MinimumAlignment || (alignment & (alignment - 1)) != 0)
        {
            error = "整列の大きさには8以上の2の累乗を指定してください。";
            return false;
        }

        uint64_t nameSize = 0;
        if (!CheckEntries(entries, nameSize, error))
        {
            return false;
        }

        PackLayout layout;
        const uint64_t tableSize = static_cast<uint64_t>(entries.size()) * EntryRecordSize;
        uint64_t tableOffset = 0;
        uint64_t nameOffset = 0;
        uint64_t blobOffset = 0;
        if (!AlignOffset(HeaderSize, alignment, tableOffset) ||
            !AlignOffset(tableOffset + tableSize, alignment, nameOffset) ||
            nameSize > UINT64_MAX - nameOffset ||
            !AlignOffset(nameOffset + nameSize, alignment, blobOffset) || blobOffset > layout.Prefix.max_size())
        {
            error = "パッケージの索引が大きすぎます。";
            return false;
        }

        ZstdEncoder encoder;
        uint16_t versionMinor = VersionMinor;
        layout.Locations.reserve(entries.size());
        layout.Storage.resize(entries.size());
        layout.DataOffsets.reserve(entries.size());
        layout.PackageSize = blobOffset;
        for (size_t i = 0; i < entries.size(); ++i)
        {
            const auto& entry = entries[i];
            auto& storage = layout.Storage[i];
            storage.Source = entry;
            if (!ResolvePackCompression(entry.Compression, entry.Type, storage.ResolvedCompression))
            {
                return EntryError(error, i, "圧縮方式に対応していません。");
            }
            if (storage.ResolvedCompression == AssetPackageCompression::Zstd)
            {
                versionMinor = VersionMinorCompressed;
                if (!encoder.Encode(entry.Payload, storage.Compressed, i, error))
                {
                    return false;
                }
            }

            const uint64_t storedSize = storage.StoredBytes().size();
            uint64_t offset = 0;
            if (!AlignOffset(layout.PackageSize, alignment, offset) || storedSize > UINT64_MAX - offset)
            {
                return EntryError(error, i, "中身を配置するとパッケージの大きさが上限を超えます。");
            }
            layout.DataOffsets.push_back(offset);
            layout.Locations.push_back({storage.ResolvedCompression, offset, storedSize, entry.Payload.size()});
            layout.PackageSize = offset + storedSize;
        }

        // 予約欄と表の間の埋め草はゼロのまま残す。
        layout.Prefix.resize(static_cast<size_t>(blobOffset), 0);
        uint8_t* header = layout.Prefix.data();
        std::memcpy(header + HeaderOffset::Magic, Magic, MagicSize);
        WriteLe(header + HeaderOffset::HeaderSize, static_cast<uint32_t>(HeaderSize));
        WriteLe(header + HeaderOffset::VersionMajor, VersionMajor);
        WriteLe(header + HeaderOffset::VersionMinor, versionMinor);
        WriteLe(header + HeaderOffset::EndianMarker, EndianMarker);
        WriteLe(header + HeaderOffset::EntryRecordSize, static_cast<uint32_t>(EntryRecordSize));
        WriteLe(header + HeaderOffset::PackageSize, layout.PackageSize);
        WriteLe(header + HeaderOffset::EntryCount, static_cast<uint32_t>(entries.size()));
        WriteLe(header + HeaderOffset::EntryTableOffset, tableOffset);
        WriteLe(header + HeaderOffset::EntryTableSize, tableSize);
        WriteLe(header + HeaderOffset::NameTableOffset, nameOffset);
        WriteLe(header + HeaderOffset::NameTableSize, nameSize);
        WriteLe(header + HeaderOffset::BlobDataOffset, blobOffset);
        WriteLe(header + HeaderOffset::Alignment, alignment);

        layout.PayloadHashes.reserve(entries.size());
        for (size_t i = 0; i < entries.size(); ++i)
        {
            const auto& entry = entries[i];
            const auto& location = layout.Locations[i];
            const auto payload = layout.Storage[i].StoredBytes();
            const uint64_t hash = Core::Asset::ComputeAssetPackagePayloadHash(payload.data(), payload.size());
            layout.PayloadHashes.push_back(hash);

            uint8_t* record = header + tableOffset + i * EntryRecordSize;
            WriteLe(record + EntryOffset::NameOffset, nameOffset);
            WriteLe(record + EntryOffset::NameSize, static_cast<uint32_t>(entry.Name.size()));
            WriteLe(record + EntryOffset::Type, entry.Type);
            WriteLe(record + EntryOffset::Compression, static_cast<uint32_t>(location.Compression));
            WriteLe(record + EntryOffset::DataOffset, location.DataOffset);
            WriteLe(record + EntryOffset::StoredSize, location.StoredSize);
            WriteLe(record + EntryOffset::UncompressedSize, location.UncompressedSize);
            WriteLe(record + EntryOffset::PayloadHash, hash);

            std::memcpy(header + nameOffset, entry.Name.data(), entry.Name.size());
            nameOffset += entry.Name.size();
        }

        out = std::move(layout);
        return true;
    }

    bool WritePackBytes(Span<const PackWriterEntry> entries, const PackLayout& layout, Span<uint8_t> out, AnsiString& error)
    {
        if (out.size() != layout.PackageSize || !out.data())
        {
            error = "パッケージと同じ大きさの出力バッファを指定してください。";
            return false;
        }
        if (!CheckWriteRanges(entries, layout, error))
        {
            return false;
        }

        std::memcpy(out.data(), layout.Prefix.data(), layout.Prefix.size());
        size_t end = layout.Prefix.size();
        for (size_t i = 0; i < entries.size(); ++i)
        {
            const size_t offset = static_cast<size_t>(layout.DataOffsets[i]);
            const auto payload = layout.Storage[i].StoredBytes();
            if (offset > end)
            {
                std::memset(out.data() + end, 0, offset - end);
            }
            if (!payload.empty())
            {
                std::memcpy(out.data() + offset, payload.data(), payload.size());
            }
            end = offset + payload.size();
        }
        return true;
    }

    bool WritePackFile(const std::filesystem::path& path, Span<const PackWriterEntry> entries,
                       const PackLayout& layout, AnsiString& error)
    {
        if (!CheckWriteRanges(entries, layout, error))
        {
            return false;
        }

        if (path.empty())
        {
            error = "パッケージの出力先を指定してください。";
            return false;
        }
        if (path.has_parent_path())
        {
            try
            {
                std::filesystem::create_directories(path.parent_path());
            }
            catch (...)
            {
                error = "パッケージの出力先フォルダを作成できません。";
                return false;
            }
        }

#if defined(_WIN32)
        FILE* file = nullptr;
        _wfopen_s(&file, path.c_str(), L"wb");
#else
        FILE* file = std::fopen(path.c_str(), "wb");
#endif
        if (!file)
        {
            error = "パッケージの出力先を開けません。";
            return false;
        }

        static constexpr uint8_t zeros[PackAlignment] = {};
        bool bWritten = std::fwrite(layout.Prefix.data(), 1, layout.Prefix.size(), file) == layout.Prefix.size();
        uint64_t end = layout.Prefix.size();
        for (size_t i = 0; bWritten && i < entries.size(); ++i)
        {
            uint64_t padding = layout.DataOffsets[i] - end;
            while (bWritten && padding > 0)
            {
                const size_t count = static_cast<size_t>(std::min<uint64_t>(padding, sizeof(zeros)));
                bWritten = std::fwrite(zeros, 1, count, file) == count;
                padding -= count;
            }
            const auto payload = layout.Storage[i].StoredBytes();
            if (bWritten && !payload.empty())
            {
                bWritten = std::fwrite(payload.data(), 1, payload.size(), file) == payload.size();
            }
            end = layout.DataOffsets[i] + payload.size();
        }

        bWritten = bWritten && std::ferror(file) == 0;
        const bool bClosed = std::fclose(file) == 0;
        if (!bWritten || !bClosed)
        {
            error = bWritten ? "パッケージを閉じられませんでした。" : "パッケージを書き込めませんでした。";
            return false;
        }
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook
