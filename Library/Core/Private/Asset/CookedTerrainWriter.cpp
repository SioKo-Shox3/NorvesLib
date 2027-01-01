#include "Asset/CookedTerrainFormat.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>

namespace NorvesLib::Core::Asset
{
    namespace TerrainOuterRingDetail
    {
        bool IsHole(const CookedTerrainOuterRing& ring, uint32_t x, uint32_t z) noexcept;
        uint32_t TileFlags(const CookedTerrainOuterRing& ring, uint32_t x, uint32_t z) noexcept;
        bool IsValid(const CookedTerrainOuterRing& ring, const CookedTerrainData& nearTerrain) noexcept;
    }

    namespace TerrainSurfaceHoleDetail
    {
        bool ValidateAndSetBounds(Container::VariableArray<CookedTerrainSurfaceHole>& holes,
                                  uint32_t width, uint32_t height, bool bCheckStoredBounds);
    }

    namespace
    {
        using namespace CookedTerrainFormatV0;

        bool CheckedAdd(uint64_t a, uint64_t b, uint64_t& result) noexcept
        {
            if (b > std::numeric_limits<uint64_t>::max() - a)
            {
                return false;
            }
            result = a + b;
            return true;
        }

        bool CheckedMultiply(uint64_t a, uint64_t b, uint64_t& result) noexcept
        {
            if (a != 0 && b > std::numeric_limits<uint64_t>::max() / a)
            {
                return false;
            }
            result = a * b;
            return true;
        }

        bool AlignPayload(uint64_t value, uint64_t& result) noexcept
        {
            uint64_t rounded = 0;
            if (!CheckedAdd(value, PayloadAlignment - 1, rounded))
            {
                return false;
            }
            result = rounded & ~uint64_t(PayloadAlignment - 1);
            return true;
        }

        void WriteLe(uint8_t* bytes, size_t offset, uint64_t value, size_t width) noexcept
        {
            for (size_t i = 0; i < width; ++i)
            {
                bytes[offset + i] = static_cast<uint8_t>(value >> (i * 8));
            }
        }

        void WriteLe16(uint8_t* bytes, size_t offset, uint16_t value) noexcept
        {
            WriteLe(bytes, offset, value, 2);
        }

        void WriteLe32(uint8_t* bytes, size_t offset, uint32_t value) noexcept
        {
            WriteLe(bytes, offset, value, 4);
        }

        void WriteLe64(uint8_t* bytes, size_t offset, uint64_t value) noexcept
        {
            WriteLe(bytes, offset, value, 8);
        }

        void WriteFloat(uint8_t* bytes, size_t offset, float value) noexcept
        {
            WriteLe32(bytes, offset, std::bit_cast<uint32_t>(value));
        }

        void WriteDouble(uint8_t* bytes, size_t offset, double value) noexcept
        {
            WriteLe64(bytes, offset, std::bit_cast<uint64_t>(value));
        }

        void WriteSurfaceHoleTable(uint8_t* table, const Container::VariableArray<CookedTerrainSurfaceHole>& holes,
                                   uint32_t spanCount, uint32_t stringBytes)
        {
            namespace Header = SurfaceHoleTableOffset;
            namespace Record = SurfaceHoleRecordOffset;
            namespace Span = SurfaceHoleSpanOffset;
            WriteLe32(table, Header::HoleCount, static_cast<uint32_t>(holes.size()));
            WriteLe32(table, Header::SpanCount, spanCount);
            WriteLe32(table, Header::StringBytes, stringBytes);

            uint8_t* record = table + SurfaceHoleTableHeaderSize;
            uint8_t* spans = record + holes.size() * SurfaceHoleRecordSize;
            uint8_t* strings = spans + spanCount * SurfaceHoleSpanSize;
            uint32_t nextString = 0;
            uint32_t nextSpan = 0;
            for (const auto& hole : holes)
            {
                WriteLe32(record, Record::Id, hole.Id);
                WriteLe32(record, Record::NameOffset, nextString);
                WriteLe32(record, Record::NameSize, static_cast<uint32_t>(hole.Name.size()));
                std::memcpy(strings + nextString, hole.Name.data(), hole.Name.size());
                nextString += static_cast<uint32_t>(hole.Name.size());
                WriteLe32(record, Record::LidPathOffset, nextString);
                WriteLe32(record, Record::LidPathSize, static_cast<uint32_t>(hole.LidLogicalPath.size()));
                std::memcpy(strings + nextString, hole.LidLogicalPath.data(), hole.LidLogicalPath.size());
                nextString += static_cast<uint32_t>(hole.LidLogicalPath.size());
                WriteLe32(record, Record::FirstSpan, nextSpan);
                WriteLe32(record, Record::SpanCount, static_cast<uint32_t>(hole.Spans.size()));
                WriteLe32(record, Record::CellMinX, hole.CellMinX);
                WriteLe32(record, Record::CellMinZ, hole.CellMinZ);
                WriteLe32(record, Record::CellCountX, hole.CellCountX);
                WriteLe32(record, Record::CellCountZ, hole.CellCountZ);
                for (const auto& span : hole.Spans)
                {
                    WriteLe32(spans, Span::CellX, span.CellX);
                    WriteLe32(spans, Span::CellZ, span.CellZ);
                    WriteLe32(spans, Span::CellCount, span.CellCount);
                    spans += SurfaceHoleSpanSize;
                }
                nextSpan += static_cast<uint32_t>(hole.Spans.size());
                record += SurfaceHoleRecordSize;
            }
        }

        bool IsValidLayer(const CookedTerrainLayerDesc& layer, size_t index) noexcept
        {
            if (GetCookedTextureBlockInfo(layer.PixelFormat).BlockBytes == 0 ||
                (layer.ColorSpace != CookedTextureColorSpace::Linear && layer.ColorSpace != CookedTextureColorSpace::SRGB) ||
                layer.Semantic.size() == 0 || layer.Semantic.size() > MaxSemanticBytes)
            {
                return false;
            }
            for (size_t i = 0; i < layer.Semantic.size(); ++i)
            {
                const auto ch = static_cast<uint8_t>(layer.Semantic[i]);
                if (ch < 0x20 || ch > 0x7e)
                {
                    return false;
                }
            }
            if (index == 0)
            {
                return layer.FourCC == HeightLayerFourCC && layer.Encoding == LayerEncodingRawHeight16 &&
                       layer.PixelFormat == CookedTexturePixelFormat::R16UNorm && layer.ColorSpace == CookedTextureColorSpace::Linear;
            }
            return layer.FourCC != HeightLayerFourCC && layer.Encoding == LayerEncodingEmbeddedNvtex;
        }

        template <typename Tile>
        bool IsValidTileBounds(const Tile& tile, uint32_t lodCount) noexcept
        {
            if (!std::isfinite(tile.HeightMinM) || !std::isfinite(tile.HeightMaxM) || tile.HeightMinM > tile.HeightMaxM)
            {
                return false;
            }
            for (size_t axis = 0; axis < 3; ++axis)
            {
                if (!std::isfinite(tile.AabbMin[axis]) || !std::isfinite(tile.AabbMax[axis]) || tile.AabbMin[axis] > tile.AabbMax[axis])
                {
                    return false;
                }
            }
            for (uint32_t lod = 0; lod < MaxLodCount; ++lod)
            {
                if (lod < lodCount)
                {
                    if (!std::isfinite(tile.LodMaxErrorM[lod]) || tile.LodMaxErrorM[lod] < 0.0f)
                    {
                        return false;
                    }
                }
                else if (tile.LodMaxErrorM[lod] != 0.0f)
                {
                    return false;
                }
            }
            return true;
        }

        // TextureCooker の BuildNextMip16 と同じ整数境界で、奇数幅でも端まで重複なく分ける。
        void WriteNextMipR16(const uint8_t* source, uint32_t sourceSide, uint8_t* target)
        {
            const uint32_t side = sourceSide / 2;
            const auto boundary = [sourceSide, side](uint32_t i)
            {
                return static_cast<uint32_t>(static_cast<uint64_t>(i) * sourceSide / side);
            };
            for (uint32_t z = 0; z < side; ++z)
            {
                const uint32_t zBegin = boundary(z);
                const uint32_t zEnd = boundary(z + 1);
                for (uint32_t x = 0; x < side; ++x)
                {
                    const uint32_t xBegin = boundary(x);
                    const uint32_t xEnd = boundary(x + 1);
                    const uint64_t count = static_cast<uint64_t>(xEnd - xBegin) * (zEnd - zBegin);
                    uint64_t sum = 0;
                    for (uint32_t sz = zBegin; sz < zEnd; ++sz)
                    {
                        for (uint32_t sx = xBegin; sx < xEnd; ++sx)
                        {
                            const size_t offset = (static_cast<size_t>(sz) * sourceSide + sx) * sizeof(uint16_t);
                            sum += source[offset] | (static_cast<uint16_t>(source[offset + 1]) << 8);
                        }
                    }
                    const size_t offset = (static_cast<size_t>(z) * side + x) * sizeof(uint16_t);
                    WriteLe16(target, offset, static_cast<uint16_t>((sum + count / 2) / count));
                }
            }
        }
    }

    bool BuildCookedTerrainLayerR16(Container::Span<const uint16_t> samples, uint32_t samplesPerSide,
                                    Container::VariableArray<uint8_t>& outBytes)
    {
        namespace Tex = CookedTextureFormatV0;
        namespace Header = Tex::HeaderOffset;
        namespace Record = Tex::MipRecordOffset;

        outBytes.clear();
        if (samplesPerSide == 0 || !samples.data() || samples.size() != static_cast<uint64_t>(samplesPerSide) * samplesPerSide)
        {
            return false;
        }

        // 正方形の全ミップは一辺のビット数以下。各段の位置と大きさを確かめてから一括で確保する。
        const uint32_t mipCount = ComputeCookedTextureFullMipCount(samplesPerSide, samplesPerSide);
        const size_t tableSize = mipCount * Tex::MipRecordSize;
        const size_t payloadOffset = Tex::HeaderSize + tableSize;
        CookedTextureMip mips[std::numeric_limits<uint32_t>::digits] = {};
        uint64_t fileSize = payloadOffset;
        for (uint32_t i = 0; i < mipCount; ++i)
        {
            const uint32_t side = samplesPerSide >> i;
            uint64_t rowBytes = 0;
            uint64_t rowCount = 0;
            uint64_t mipSize = 0;
            const size_t offset = static_cast<size_t>(fileSize);
            if (!ComputeCookedTextureMipLayout(CookedTexturePixelFormat::R16UNorm, side, side, rowBytes, rowCount) ||
                !CheckedMultiply(rowBytes, rowCount, mipSize) || !CheckedAdd(fileSize, mipSize, fileSize) ||
                fileSize > outBytes.max_size())
            {
                return false;
            }
            mips[i] = {offset, static_cast<size_t>(mipSize), side, side};
        }

        // ヘッダとミップ表の予約欄は 0 のままにする。
        outBytes.resize(static_cast<size_t>(fileSize), 0);
        uint8_t* data = outBytes.data();
        std::memcpy(data + Header::Magic, Tex::Magic, Tex::MagicSize);
        WriteLe32(data, Header::HeaderSize, Tex::HeaderSize);
        WriteLe16(data, Header::VersionMajor, Tex::VersionMajor);
        WriteLe16(data, Header::VersionMinor, Tex::VersionMinorBlockCompressed);
        WriteLe32(data, Header::EndianMarker, Tex::EndianMarker);
        WriteLe32(data, Header::MipRecordSize, Tex::MipRecordSize);
        WriteLe64(data, Header::FileSize, fileSize);
        WriteLe64(data, Header::MipTableOffset, Tex::HeaderSize);
        WriteLe64(data, Header::MipTableSize, tableSize);
        WriteLe64(data, Header::PayloadOffset, payloadOffset);
        WriteLe64(data, Header::PayloadSize, fileSize - payloadOffset);
        WriteLe32(data, Header::Width, samplesPerSide);
        WriteLe32(data, Header::Height, samplesPerSide);
        WriteLe32(data, Header::LayerCount, 1);
        WriteLe32(data, Header::MipCount, mipCount);
        WriteLe32(data, Header::PixelFormat, Tex::PixelFormatR16UNorm);
        WriteLe32(data, Header::ColorSpace, Tex::ColorSpaceLinear);

        for (uint32_t i = 0; i < mipCount; ++i)
        {
            const auto& mip = mips[i];
            uint8_t* record = data + Tex::HeaderSize + i * Tex::MipRecordSize;
            WriteLe64(record, Record::DataOffset, mip.DataOffset);
            WriteLe64(record, Record::DataSize, mip.DataSize);
            WriteLe32(record, Record::Width, mip.Width);
            WriteLe32(record, Record::Height, mip.Height);

            uint8_t* target = data + mip.DataOffset;
            if (i == 0)
            {
                for (size_t j = 0; j < samples.size(); ++j)
                {
                    WriteLe16(target, j * sizeof(uint16_t), samples[j]);
                }
            }
            else
            {
                const auto& previous = mips[i - 1];
                WriteNextMipR16(data + previous.DataOffset, previous.Width, target);
            }
        }
        WriteLe64(data, Header::PayloadHash, ComputeCookedTexturePayloadHash(data + payloadOffset, outBytes.size() - payloadOffset));
        return true;
    }

    CookedTerrainWriteStatus WriteCookedTerrain(const CookedTerrainWriteDesc& desc,
                                               Container::VariableArray<uint8_t>& outBytes)
    {
        using namespace CookedTerrainFormatV0;
        const auto fail = [&outBytes](CookedTerrainWriteStatus status)
        {
            outBytes.clear();
            return status;
        };

        if (desc.CellCountX == 0 || desc.CellCountZ == 0 || desc.TileCells == 0 ||
            desc.CellCountX % desc.TileCells != 0 || desc.CellCountZ % desc.TileCells != 0 ||
            !std::isfinite(desc.CellSizeM) || desc.CellSizeM <= 0.0f ||
            !std::isfinite(desc.OriginX) || !std::isfinite(desc.OriginY) || !std::isfinite(desc.OriginZ) ||
            !std::isfinite(desc.HeightMinM) || !std::isfinite(desc.HeightMaxM) || desc.HeightMinM > desc.HeightMaxM)
        {
            return fail(CookedTerrainWriteStatus::InvalidDimensions);
        }
        if (desc.LodCount == 0 || desc.LodCount > MaxLodCount)
        {
            return fail(CookedTerrainWriteStatus::InvalidLodCount);
        }
        if (desc.Layers.empty() || desc.Layers.size() > MaxLayerCount)
        {
            return fail(CookedTerrainWriteStatus::InvalidLayerCount);
        }

        const uint32_t tileCountX = desc.CellCountX / desc.TileCells;
        const uint32_t tileCountZ = desc.CellCountZ / desc.TileCells;
        const uint32_t layerCount = static_cast<uint32_t>(desc.Layers.size());
        uint64_t tileCount = 0;
        uint64_t samplesPerSide = 0;
        uint64_t heightSize = 0;
        uint64_t tileRecordSize = 0;
        uint64_t layerTableSize = 0;
        const uint64_t layerTableOffset = HeaderSize + (desc.bHasOuterRing ? OuterRingBlockSize : 0);
        uint64_t tileTableOffset = 0;
        uint64_t tileTableSize = 0;
        uint64_t stringTableOffset = 0;
        uint64_t rangeCount = 0;
        if (!CheckedMultiply(tileCountX, tileCountZ, tileCount) ||
            !CheckedAdd(desc.TileCells, 1, samplesPerSide) ||
            !CheckedMultiply(samplesPerSide, samplesPerSide, heightSize) ||
            !CheckedMultiply(heightSize, 2, heightSize) ||
            !CheckedMultiply(layerCount, TileLayerRangeSize, tileRecordSize) ||
            !CheckedAdd(TileRecordHeadSize, tileRecordSize, tileRecordSize) ||
            tileRecordSize > std::numeric_limits<uint32_t>::max() ||
            !CheckedMultiply(layerCount, LayerRecordSize, layerTableSize) ||
            !CheckedAdd(layerTableOffset, layerTableSize, tileTableOffset) ||
            !CheckedMultiply(tileCount, tileRecordSize, tileTableSize) ||
            !CheckedAdd(tileTableOffset, tileTableSize, stringTableOffset) ||
            !CheckedMultiply(tileCount, layerCount, rangeCount))
        {
            return fail(CookedTerrainWriteStatus::IntegerOverflow);
        }

        const bool bHasSurfaceHoles = !desc.SurfaceHoles.empty();
        bool bHasHoleLayer = false;
        uint64_t stringTableSize = 0;
        for (size_t layerIndex = 0; layerIndex < desc.Layers.size(); ++layerIndex)
        {
            const auto& layer = desc.Layers[layerIndex];
            if (layer.FourCC == HoleLayerFourCC)
            {
                bHasHoleLayer = true;
            }
            if (!IsValidLayer(layer, layerIndex))
            {
                return fail(CookedTerrainWriteStatus::InvalidLayer);
            }
            for (size_t previous = 0; previous < layerIndex; ++previous)
            {
                if (desc.Layers[previous].FourCC == layer.FourCC)
                {
                    return fail(CookedTerrainWriteStatus::DuplicateLayerFourCC);
                }
            }
            if (!CheckedAdd(stringTableSize, layer.Semantic.size(), stringTableSize) ||
                stringTableSize > std::numeric_limits<uint32_t>::max())
            {
                return fail(CookedTerrainWriteStatus::IntegerOverflow);
            }
        }

        uint64_t outerGridCount = 0;
        uint64_t outerTileCount = 0;
        uint64_t outerTableOffset = 0;
        uint64_t outerTableSize = 0;
        uint64_t outerHeightSize = 0;
        if (desc.bHasOuterRing)
        {
            CookedTerrainData nearTerrain;
            nearTerrain.CellCountX = desc.CellCountX;
            nearTerrain.CellCountZ = desc.CellCountZ;
            nearTerrain.CellSizeM = desc.CellSizeM;
            nearTerrain.OriginX = desc.OriginX;
            nearTerrain.OriginZ = desc.OriginZ;
            const auto& ring = desc.OuterRing;
            if (!TerrainOuterRingDetail::IsValid(ring, nearTerrain))
            {
                return fail(CookedTerrainWriteStatus::InvalidOuterRing);
            }
            outerGridCount = static_cast<uint64_t>(ring.TileCountX) * ring.TileCountZ;
            outerTileCount = outerGridCount - static_cast<uint64_t>(ring.HoleTileCountX) * ring.HoleTileCountZ;
            outerHeightSize = static_cast<uint64_t>(ring.TileCells + 1) * (ring.TileCells + 1) * 2;
            outerTableOffset = stringTableOffset;
            if (outerTileCount == 0 || !CheckedMultiply(outerTileCount, OuterTileRecordSize, outerTableSize) ||
                !CheckedAdd(outerTableOffset, outerTableSize, stringTableOffset))
            {
                return fail(CookedTerrainWriteStatus::InvalidOuterRing);
            }
        }

        if (bHasSurfaceHoles != bHasHoleLayer)
        {
            return fail(CookedTerrainWriteStatus::InvalidSurfaceHoles);
        }
        Container::VariableArray<CookedTerrainSurfaceHole> holes;
        uint32_t spanCount = 0;
        uint32_t stringBytes = 0;
        uint64_t surfaceHoleTableSize = 0;
        if (bHasSurfaceHoles)
        {
            constexpr uint32_t limit = std::numeric_limits<uint32_t>::max();
            if (desc.SurfaceHoles.size() > limit)
            {
                return fail(CookedTerrainWriteStatus::IntegerOverflow);
            }
            holes = desc.SurfaceHoles;
            std::sort(holes.begin(), holes.end(), [](const auto& a, const auto& b)
            {
                return a.Id < b.Id;
            });
            if (!TerrainSurfaceHoleDetail::ValidateAndSetBounds(holes, desc.CellCountX, desc.CellCountZ, false))
            {
                return fail(CookedTerrainWriteStatus::InvalidSurfaceHoles);
            }
            for (const auto& hole : holes)
            {
                // 名前と論理パスはそれぞれ 255 バイト以下。
                const size_t length = hole.Name.size() + hole.LidLogicalPath.size();
                if (hole.Spans.size() > limit - spanCount || length > limit - stringBytes)
                {
                    return fail(CookedTerrainWriteStatus::IntegerOverflow);
                }
                spanCount += static_cast<uint32_t>(hole.Spans.size());
                stringBytes += static_cast<uint32_t>(length);
            }
            surfaceHoleTableSize = ComputeSurfaceHoleTableSize(static_cast<uint32_t>(holes.size()), spanCount, stringBytes);
        }

        uint64_t surfaceHoleTableOffset = 0;
        uint64_t payloadOffset = 0;
        if (!CheckedAdd(stringTableOffset, stringTableSize, surfaceHoleTableOffset) ||
            !CheckedAdd(surfaceHoleTableOffset, surfaceHoleTableSize, payloadOffset) || !AlignPayload(payloadOffset, payloadOffset))
        {
            return fail(CookedTerrainWriteStatus::IntegerOverflow);
        }
        if (tileCount != desc.Tiles.size())
        {
            return fail(CookedTerrainWriteStatus::TileCountMismatch);
        }

        Container::VariableArray<const CookedTerrainTileDesc*> orderedTiles;
        Container::VariableArray<CookedTerrainLayerRange> ranges;
        Container::VariableArray<const CookedTerrainOuterTileDesc*> orderedOuterTiles;
        Container::VariableArray<CookedTerrainLayerRange> outerRanges;
        Container::VariableArray<uint8_t> bytes;
        if (tileCount > orderedTiles.max_size() || rangeCount > ranges.max_size() || payloadOffset > bytes.max_size() ||
            outerGridCount > orderedOuterTiles.max_size() || outerTileCount > outerRanges.max_size() ||
            outerTileCount > std::numeric_limits<uint32_t>::max())
        {
            return fail(CookedTerrainWriteStatus::IntegerOverflow);
        }
        orderedTiles.resize(static_cast<size_t>(tileCount), nullptr);
        for (const auto& tile : desc.Tiles)
        {
            if (tile.TileX >= tileCountX || tile.TileZ >= tileCountZ)
            {
                return fail(CookedTerrainWriteStatus::TileIndexOutOfRange);
            }
            // 座標を制限済みなので、この添字は検査済みの tileCount より小さい。
            const size_t coordinate = static_cast<size_t>(tile.TileZ) * tileCountX + tile.TileX;
            if (orderedTiles[coordinate] != nullptr)
            {
                return fail(CookedTerrainWriteStatus::DuplicateTile);
            }
            orderedTiles[coordinate] = &tile;
            if (!IsValidTileBounds(tile, desc.LodCount))
            {
                return fail(CookedTerrainWriteStatus::InvalidTileBounds);
            }
            if (tile.LayerBytes.size() != layerCount)
            {
                return fail(CookedTerrainWriteStatus::LayerBytesCountMismatch);
            }
            for (size_t layerIndex = 0; layerIndex < layerCount; ++layerIndex)
            {
                const auto span = tile.LayerBytes[layerIndex];
                if (span.size() > bytes.max_size())
                {
                    return fail(CookedTerrainWriteStatus::IntegerOverflow);
                }
                if (layerIndex == 0)
                {
                    if (span.data() == nullptr || span.size() != heightSize)
                    {
                        return fail(CookedTerrainWriteStatus::HeightSizeMismatch);
                    }
                }
                else
                {
                    if (span.data() == nullptr || span.empty())
                    {
                        return fail(CookedTerrainWriteStatus::EmbeddedTextureInvalid);
                    }
                    const auto parsed = ParseCookedTexture(AssetBlob::CopyBytes(span), false);
                    if (!parsed.Succeeded() || parsed.Texture.PixelFormat != desc.Layers[layerIndex].PixelFormat ||
                        parsed.Texture.ColorSpace != desc.Layers[layerIndex].ColorSpace)
                    {
                        return fail(CookedTerrainWriteStatus::EmbeddedTextureInvalid);
                    }
                }
            }
        }

        orderedOuterTiles.resize(static_cast<size_t>(outerGridCount), nullptr);
        for (const auto& tile : desc.OuterTiles)
        {
            if (!desc.bHasOuterRing)
            {
                break;
            }
            if (tile.TileX >= desc.OuterRing.TileCountX || tile.TileZ >= desc.OuterRing.TileCountZ ||
                TerrainOuterRingDetail::IsHole(desc.OuterRing, tile.TileX, tile.TileZ))
            {
                return fail(CookedTerrainWriteStatus::TileIndexOutOfRange);
            }
            const size_t coordinate = static_cast<size_t>(static_cast<uint64_t>(tile.TileZ) * desc.OuterRing.TileCountX + tile.TileX);
            if (orderedOuterTiles[coordinate] != nullptr)
            {
                return fail(CookedTerrainWriteStatus::DuplicateTile);
            }
            orderedOuterTiles[coordinate] = &tile;
            if (!IsValidTileBounds(tile, desc.LodCount))
            {
                return fail(CookedTerrainWriteStatus::InvalidTileBounds);
            }
            if (tile.HeightBytes.data() == nullptr || tile.HeightBytes.size() != outerHeightSize)
            {
                return fail(CookedTerrainWriteStatus::HeightSizeMismatch);
            }
        }
        if (desc.bHasOuterRing && desc.OuterTiles.size() != outerTileCount)
        {
            return fail(CookedTerrainWriteStatus::InvalidOuterRing);
        }

        // 全タイルが一度ずつ現れるため、座標の添字順が z 昇順、次に x 昇順になる。
        ranges.resize(static_cast<size_t>(rangeCount));
        uint64_t fileSize = payloadOffset;
        size_t rangeIndex = 0;
        for (const auto* tile : orderedTiles)
        {
            for (const auto span : tile->LayerBytes)
            {
                auto& range = ranges[rangeIndex++];
                if (!AlignPayload(fileSize, range.DataOffset) || !CheckedAdd(range.DataOffset, span.size(), fileSize) ||
                    fileSize > bytes.max_size())
                {
                    return fail(CookedTerrainWriteStatus::IntegerOverflow);
                }
                range.DataSize = span.size();
            }
        }

        outerRanges.resize(static_cast<size_t>(outerTileCount));
        size_t outerRangeIndex = 0;
        for (const auto* tile : orderedOuterTiles)
        {
            if (tile == nullptr)
            {
                continue;
            }
            auto& range = outerRanges[outerRangeIndex++];
            if (!AlignPayload(fileSize, range.DataOffset) || !CheckedAdd(range.DataOffset, tile->HeightBytes.size(), fileSize) ||
                fileSize > bytes.max_size())
            {
                return fail(CookedTerrainWriteStatus::IntegerOverflow);
            }
            range.DataSize = tile->HeightBytes.size();
        }

        // 予約欄とアラインメントの隙間は 0 のまま保つ。
        // 別の配列へ書くことで、入力ビューが outBytes を参照していても読み終わるまで有効にする。
        bytes.resize(static_cast<size_t>(fileSize), 0);
        uint8_t* data = bytes.data();
        std::memcpy(data, Magic, MagicSize);
        WriteLe32(data, HeaderOffset::HeaderSize, static_cast<uint32_t>(HeaderSize));
        WriteLe16(data, HeaderOffset::VersionMajor, VersionMajor);
        const uint16_t minor = bHasSurfaceHoles ? VersionMinorSurfaceHoles : (desc.bHasOuterRing ? VersionMinorOuterRing : VersionMinor);
        WriteLe16(data, HeaderOffset::VersionMinor, minor);
        WriteLe32(data, HeaderOffset::EndianMarker, EndianMarker);
        WriteLe32(data, HeaderOffset::Flags, (desc.bHasOuterRing ? HeaderFlagOuterRing : 0u) |
                                           (bHasSurfaceHoles ? HeaderFlagSurfaceHoles : 0u));
        WriteLe64(data, HeaderOffset::FileSize, fileSize);
        WriteLe32(data, HeaderOffset::CellCountX, desc.CellCountX);
        WriteLe32(data, HeaderOffset::CellCountZ, desc.CellCountZ);
        WriteLe32(data, HeaderOffset::TileCells, desc.TileCells);
        WriteLe32(data, HeaderOffset::TileCountX, tileCountX);
        WriteLe32(data, HeaderOffset::TileCountZ, tileCountZ);
        WriteLe32(data, HeaderOffset::LodCount, desc.LodCount);
        WriteFloat(data, HeaderOffset::CellSizeM, desc.CellSizeM);
        WriteDouble(data, HeaderOffset::OriginX, desc.OriginX);
        WriteDouble(data, HeaderOffset::OriginY, desc.OriginY);
        WriteDouble(data, HeaderOffset::OriginZ, desc.OriginZ);
        WriteFloat(data, HeaderOffset::HeightMinM, desc.HeightMinM);
        WriteFloat(data, HeaderOffset::HeightMaxM, desc.HeightMaxM);
        WriteLe32(data, HeaderOffset::LayerCount, layerCount);
        WriteLe32(data, HeaderOffset::LayerRecordSize, static_cast<uint32_t>(LayerRecordSize));
        WriteLe32(data, HeaderOffset::TileRecordSize, static_cast<uint32_t>(tileRecordSize));
        WriteLe64(data, HeaderOffset::LayerTableOffset, layerTableOffset);
        WriteLe64(data, HeaderOffset::LayerTableSize, layerTableSize);
        WriteLe64(data, HeaderOffset::TileTableOffset, tileTableOffset);
        WriteLe64(data, HeaderOffset::TileTableSize, tileTableSize);
        WriteLe64(data, HeaderOffset::StringTableOffset, stringTableOffset);
        WriteLe64(data, HeaderOffset::StringTableSize, stringTableSize);
        WriteLe64(data, HeaderOffset::PayloadOffset, payloadOffset);
        WriteLe64(data, HeaderOffset::PayloadSize, fileSize - payloadOffset);

        if (desc.bHasOuterRing)
        {
            const size_t block = HeaderSize;
            const auto& ring = desc.OuterRing;
            WriteLe32(data, block + OuterRingOffset::CellCountX, ring.CellCountX);
            WriteLe32(data, block + OuterRingOffset::CellCountZ, ring.CellCountZ);
            WriteLe32(data, block + OuterRingOffset::TileCells, ring.TileCells);
            WriteLe32(data, block + OuterRingOffset::TileCountX, ring.TileCountX);
            WriteLe32(data, block + OuterRingOffset::TileCountZ, ring.TileCountZ);
            WriteLe32(data, block + OuterRingOffset::HoleTileMinX, ring.HoleTileMinX);
            WriteLe32(data, block + OuterRingOffset::HoleTileMinZ, ring.HoleTileMinZ);
            WriteLe32(data, block + OuterRingOffset::HoleTileCountX, ring.HoleTileCountX);
            WriteLe32(data, block + OuterRingOffset::HoleTileCountZ, ring.HoleTileCountZ);
            WriteFloat(data, block + OuterRingOffset::CellSizeM, ring.CellSizeM);
            WriteDouble(data, block + OuterRingOffset::OriginX, ring.OriginX);
            WriteDouble(data, block + OuterRingOffset::OriginZ, ring.OriginZ);
            WriteLe64(data, block + OuterRingOffset::TileTableOffset, outerTableOffset);
            WriteLe64(data, block + OuterRingOffset::TileTableSize, outerTableSize);
        }
        uint32_t semanticOffset = 0;
        for (size_t layerIndex = 0; layerIndex < layerCount; ++layerIndex)
        {
            const auto& layer = desc.Layers[layerIndex];
            const size_t recordOffset = static_cast<size_t>(layerTableOffset + layerIndex * LayerRecordSize);
            WriteLe32(data, recordOffset + LayerRecordOffset::FourCC, layer.FourCC);
            WriteLe32(data, recordOffset + LayerRecordOffset::Encoding, layer.Encoding);
            WriteLe32(data, recordOffset + LayerRecordOffset::PixelFormat, static_cast<uint32_t>(layer.PixelFormat));
            WriteLe32(data, recordOffset + LayerRecordOffset::ColorSpace, static_cast<uint32_t>(layer.ColorSpace));
            WriteLe32(data, recordOffset + LayerRecordOffset::SemanticOffset, semanticOffset);
            WriteLe32(data, recordOffset + LayerRecordOffset::SemanticSize, static_cast<uint32_t>(layer.Semantic.size()));
            std::memcpy(data + static_cast<size_t>(stringTableOffset) + semanticOffset, layer.Semantic.data(), layer.Semantic.size());
            semanticOffset += static_cast<uint32_t>(layer.Semantic.size());
        }

        if (bHasSurfaceHoles)
        {
            WriteLe64(data, HeaderOffset::SurfaceHoleTableSize, surfaceHoleTableSize);
            WriteSurfaceHoleTable(data + static_cast<size_t>(surfaceHoleTableOffset), holes, spanCount, stringBytes);
        }

        rangeIndex = 0;
        for (size_t tileIndex = 0; tileIndex < orderedTiles.size(); ++tileIndex)
        {
            const auto& tile = *orderedTiles[tileIndex];
            // 表全体の積と終端を検査済みなので、各レコードと欄の添字も出力の範囲内に収まる。
            const size_t recordOffset = static_cast<size_t>(tileTableOffset + tileIndex * tileRecordSize);
            WriteLe32(data, recordOffset + TileRecordOffset::TileX, tile.TileX);
            WriteLe32(data, recordOffset + TileRecordOffset::TileZ, tile.TileZ);
            WriteFloat(data, recordOffset + TileRecordOffset::HeightMinM, tile.HeightMinM);
            WriteFloat(data, recordOffset + TileRecordOffset::HeightMaxM, tile.HeightMaxM);
            for (size_t axis = 0; axis < 3; ++axis)
            {
                WriteFloat(data, recordOffset + TileRecordOffset::AabbMin + axis * 4, tile.AabbMin[axis]);
                WriteFloat(data, recordOffset + TileRecordOffset::AabbMax + axis * 4, tile.AabbMax[axis]);
            }
            for (uint32_t lod = 0; lod < desc.LodCount; ++lod)
            {
                WriteFloat(data, recordOffset + TileRecordOffset::LodMaxErrorM + lod * 4, tile.LodMaxErrorM[lod]);
            }
            for (size_t layerIndex = 0; layerIndex < layerCount; ++layerIndex)
            {
                const auto span = tile.LayerBytes[layerIndex];
                auto& range = ranges[rangeIndex++];
                std::memcpy(data + static_cast<size_t>(range.DataOffset), span.data(), span.size());
                range.DataHash = ComputeCookedTexturePayloadHash(span);
                const size_t offset = recordOffset + TileRecordHeadSize + layerIndex * TileLayerRangeSize;
                WriteLe64(data, offset + TileLayerRangeOffset::DataOffset, range.DataOffset);
                WriteLe64(data, offset + TileLayerRangeOffset::DataSize, range.DataSize);
                WriteLe64(data, offset + TileLayerRangeOffset::DataHash, range.DataHash);
            }
        }
        outerRangeIndex = 0;
        for (const auto* tile : orderedOuterTiles)
        {
            if (tile == nullptr)
            {
                continue;
            }
            auto& range = outerRanges[outerRangeIndex];
            const size_t record = static_cast<size_t>(outerTableOffset + outerRangeIndex * OuterTileRecordSize);
            ++outerRangeIndex;
            WriteLe32(data, record + TileRecordOffset::TileX, tile->TileX);
            WriteLe32(data, record + TileRecordOffset::TileZ, tile->TileZ);
            WriteFloat(data, record + TileRecordOffset::HeightMinM, tile->HeightMinM);
            WriteFloat(data, record + TileRecordOffset::HeightMaxM, tile->HeightMaxM);
            for (size_t axis = 0; axis < 3; ++axis)
            {
                WriteFloat(data, record + TileRecordOffset::AabbMin + axis * 4, tile->AabbMin[axis]);
                WriteFloat(data, record + TileRecordOffset::AabbMax + axis * 4, tile->AabbMax[axis]);
            }
            WriteLe32(data, record + TileRecordOffset::Reserved0,
                      TerrainOuterRingDetail::TileFlags(desc.OuterRing, tile->TileX, tile->TileZ));
            for (uint32_t lod = 0; lod < desc.LodCount; ++lod)
            {
                WriteFloat(data, record + TileRecordOffset::LodMaxErrorM + lod * 4, tile->LodMaxErrorM[lod]);
            }
            std::memcpy(data + static_cast<size_t>(range.DataOffset), tile->HeightBytes.data(), tile->HeightBytes.size());
            range.DataHash = ComputeCookedTexturePayloadHash(tile->HeightBytes);
            const size_t height = record + TileRecordOffset::LayerRanges;
            WriteLe64(data, height + TileLayerRangeOffset::DataOffset, range.DataOffset);
            WriteLe64(data, height + TileLayerRangeOffset::DataSize, range.DataSize);
            WriteLe64(data, height + TileLayerRangeOffset::DataHash, range.DataHash);
        }
        WriteLe64(data, HeaderOffset::PayloadHash, ComputeCookedTerrainFileHash({data, bytes.size()}));
        if (desc.bHasOuterRing || bHasSurfaceHoles)
        {
            // 読み手で外周の縁と地表の穴の印を照合する。バイト列は所有権を移して複製を避ける。
            auto owner = Container::MakeShared<Container::VariableArray<uint8_t>>();
            owner->swap(bytes);
            const auto parsed = ParseCookedTerrain(AssetBlob::FromOwnedBytes(owner));
            if (!parsed.Succeeded())
            {
                if (parsed.Status == CookedTerrainParseStatus::InvalidSurfaceHoles)
                {
                    return fail(CookedTerrainWriteStatus::InvalidSurfaceHoles);
                }
                if (parsed.Status == CookedTerrainParseStatus::OuterEdgeMismatch)
                {
                    return fail(CookedTerrainWriteStatus::OuterEdgeMismatch);
                }
                if (parsed.Status == CookedTerrainParseStatus::IntegerOverflow)
                {
                    return fail(CookedTerrainWriteStatus::IntegerOverflow);
                }
                return fail(desc.bHasOuterRing ? CookedTerrainWriteStatus::InvalidOuterRing : CookedTerrainWriteStatus::InvalidSurfaceHoles);
            }
            outBytes.swap(*owner);
            return CookedTerrainWriteStatus::Success;
        }
        outBytes.swap(bytes);
        return CookedTerrainWriteStatus::Success;
    }
} // namespace NorvesLib::Core::Asset
