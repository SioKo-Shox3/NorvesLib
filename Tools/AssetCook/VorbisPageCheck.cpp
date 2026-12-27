#include "VorbisPageCheck.h"

#include "Container/VariableArray.h"

#include <algorithm>
#include <bit>
#include <cstring>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::Container::AnsiString;
        using Core::Container::Span;
        using Core::Container::VariableArray;

        constexpr char StartOffset[] =
            "audio_vorbis_start_offset: 音声の開始位置が 0 からずれているため、シーク後の再生位置が合いません。";
        constexpr char PagePosition[] =
            "audio_vorbis_page_position: ページに書かれた終了位置が、そこまでの音声パケットのフレーム数と合いません。";
        constexpr char PacketInvalid[] =
            "audio_vorbis_packet_invalid: 音声パケットのブロックの種類を読み取れないか、前後のパケットと食い違います。";

        bool Fail(AnsiString& error, const char* reason)
        {
            error = reason;
            return false;
        }

        class BitReader
        {
        public:
            explicit BitReader(Span<const uint8_t> bytes) : m_Bytes(bytes)
            {
            }

            bool Skip(uint64_t count)
            {
                // CreateVorbisDecoder が受け入れる入力は INT_MAX バイト以下。
                if (count > m_Bytes.size() * 8ULL - m_Offset)
                {
                    return false;
                }
                m_Offset += count;
                return true;
            }

            bool Read(uint32_t count, uint32_t& value)
            {
                const uint64_t start = m_Offset;
                if (count > 32 || !Skip(count))
                {
                    return false;
                }
                value = 0;
                for (uint32_t i = 0; i < count; ++i)
                {
                    const uint64_t bit = start + i;
                    value |= ((m_Bytes[bit / 8] >> (bit % 8)) & 1u) << i;
                }
                return true;
            }

            bool ReadFlag(bool& flag)
            {
                uint32_t value;
                if (!Read(1, value))
                {
                    return false;
                }
                flag = value != 0;
                return true;
            }

            bool Expect(uint32_t count, uint32_t expected)
            {
                uint32_t value;
                return Read(count, value) && value == expected;
            }

        private:
            Span<const uint8_t> m_Bytes;
            uint64_t m_Offset = 0;
        };

        uint32_t Lookup1Values(uint32_t entries, uint32_t dimensions)
        {
            uint32_t low = 0;
            uint32_t high = entries;
            while (low < high)
            {
                const uint32_t candidate = low + (high - low + 1) / 2;
                // 積が entries を超えた時点で止めるので、掛けるのは最大でも 24 ビット同士。
                uint64_t power = 1;
                for (uint32_t i = 0; i < dimensions && power <= entries; ++i)
                {
                    power *= candidate;
                }
                if (power <= entries)
                {
                    low = candidate;
                }
                else
                {
                    high = candidate - 1;
                }
            }
            return low;
        }

        bool SkipCodewordLengths(BitReader& bits, uint32_t entries)
        {
            bool bOrdered;
            if (!bits.ReadFlag(bOrdered))
            {
                return false;
            }
            if (bOrdered)
            {
                if (!bits.Skip(5))
                {
                    return false;
                }
                while (entries > 0)
                {
                    uint32_t count;
                    if (!bits.Read(std::bit_width(entries), count) || count > entries)
                    {
                        return false;
                    }
                    entries -= count;
                }
                return true;
            }

            bool bSparse;
            if (!bits.ReadFlag(bSparse))
            {
                return false;
            }
            if (!bSparse)
            {
                return bits.Skip(entries * 5ULL);
            }
            for (uint32_t i = 0; i < entries; ++i)
            {
                bool bPresent;
                if (!bits.ReadFlag(bPresent) || (bPresent && !bits.Skip(5)))
                {
                    return false;
                }
            }
            return true;
        }

        bool SkipCodebook(BitReader& bits)
        {
            uint32_t dimensions, entries, lookupType;
            if (!bits.Expect(24, 0x564342) || !bits.Read(16, dimensions) || dimensions == 0 ||
                !bits.Read(24, entries) || !SkipCodewordLengths(bits, entries) ||
                !bits.Read(4, lookupType) || lookupType > 2)
            {
                return false;
            }
            if (lookupType == 0)
            {
                return true;
            }

            uint32_t valueBits;
            if (!bits.Skip(32 + 32) || !bits.Read(4, valueBits) || !bits.Skip(1))
            {
                return false;
            }
            const uint64_t values = lookupType == 1 ? Lookup1Values(entries, dimensions)
                                                   : static_cast<uint64_t>(entries) * dimensions;
            return bits.Skip(values * (valueBits + 1));
        }

        bool SkipFloor(BitReader& bits)
        {
            uint32_t partitions;
            if (!bits.Expect(16, 1) || !bits.Read(5, partitions))
            {
                return false;
            }
            uint32_t classes[31];
            uint32_t classCount = 0;
            for (uint32_t i = 0; i < partitions; ++i)
            {
                if (!bits.Read(4, classes[i]))
                {
                    return false;
                }
                classCount = std::max(classCount, classes[i] + 1);
            }

            uint32_t dimensions[16];
            for (uint32_t i = 0; i < classCount; ++i)
            {
                uint32_t subclasses;
                if (!bits.Read(3, dimensions[i]) || !bits.Read(2, subclasses) ||
                    (subclasses && !bits.Skip(8)) || !bits.Skip(8u << subclasses))
                {
                    return false;
                }
                ++dimensions[i];
            }

            uint32_t rangeBits;
            if (!bits.Skip(2) || !bits.Read(4, rangeBits))
            {
                return false;
            }
            for (uint32_t i = 0; i < partitions; ++i)
            {
                if (!bits.Skip(dimensions[classes[i]] * rangeBits))
                {
                    return false;
                }
            }
            return true;
        }

        bool SkipResidue(BitReader& bits)
        {
            uint32_t classificationsMinusOne;
            if (!bits.Skip(16 + 24 * 3) || !bits.Read(6, classificationsMinusOne) || !bits.Skip(8))
            {
                return false;
            }
            uint32_t books = 0;
            for (uint32_t i = 0; i <= classificationsMinusOne; ++i)
            {
                bool bHasHigh;
                uint32_t low;
                uint32_t high = 0;
                if (!bits.Read(3, low) || !bits.ReadFlag(bHasHigh) || (bHasHigh && !bits.Read(5, high)))
                {
                    return false;
                }
                books += std::popcount(low) + std::popcount(high);
            }
            return bits.Skip(books * 8);
        }

        bool SkipMapping(BitReader& bits, uint32_t channels)
        {
            bool bHasSubmaps, bHasCoupling;
            uint32_t submaps = 0;
            if (!bits.Expect(16, 0) || !bits.ReadFlag(bHasSubmaps) ||
                (bHasSubmaps && !bits.Read(4, submaps)) || !bits.ReadFlag(bHasCoupling))
            {
                return false;
            }
            ++submaps;
            if (bHasCoupling)
            {
                uint32_t steps;
                if (!bits.Read(8, steps) || !bits.Skip((steps + 1) * 2 * std::bit_width(channels - 1)))
                {
                    return false;
                }
            }
            return bits.Expect(2, 0) && (submaps == 1 || bits.Skip(channels * 4)) && bits.Skip(submaps * 24);
        }

        bool SkipList(BitReader& bits, uint32_t countBits, auto skipEntry)
        {
            uint32_t countMinusOne;
            if (!bits.Read(countBits, countMinusOne))
            {
                return false;
            }
            for (uint32_t i = 0; i <= countMinusOne; ++i)
            {
                if (!skipEntry(bits))
                {
                    return false;
                }
            }
            return true;
        }

        struct Modes
        {
            uint32_t Count = 0;
            bool bLongBlock[64]{};
        };

        bool ReadModes(Span<const uint8_t> setup, uint32_t channels, Modes& modes)
        {
            BitReader bits(setup);
            uint32_t timeCountMinusOne;
            const auto skipMapping = [channels](BitReader& reader)
            {
                return SkipMapping(reader, channels);
            };
            if (!bits.Skip(8 + 48) || !SkipList(bits, 8, SkipCodebook) ||
                !bits.Read(6, timeCountMinusOne) || !bits.Skip((timeCountMinusOne + 1) * 16) ||
                !SkipList(bits, 6, SkipFloor) || !SkipList(bits, 6, SkipResidue) ||
                !SkipList(bits, 6, skipMapping) || !bits.Read(6, modes.Count))
            {
                return false;
            }
            ++modes.Count;
            for (uint32_t i = 0; i < modes.Count; ++i)
            {
                if (!bits.ReadFlag(modes.bLongBlock[i]) || !bits.Expect(16, 0) ||
                    !bits.Expect(16, 0) || !bits.Skip(8))
                {
                    return false;
                }
            }
            return bits.Expect(1, 1);
        }

        struct AudioPackets
        {
            Modes ModeTable;
            uint32_t ShortSize = 0;
            uint32_t LongSize = 0;
            int64_t Position = 0;
            uint32_t PreviousSize = 0;
            bool bPreviousLong = false;
            bool bExpectedLong = false;

            bool FinishPacket(Span<const uint8_t> prefix, int64_t& lastPacketStart)
            {
                BitReader bits(prefix);
                bool bNonAudio;
                if (!bits.ReadFlag(bNonAudio))
                {
                    return false;
                }
                if (bNonAudio)
                {
                    return true;
                }

                uint32_t mode;
                if (!bits.Read(std::bit_width(ModeTable.Count - 1), mode) || mode >= ModeTable.Count)
                {
                    return false;
                }
                const bool bLong = ModeTable.bLongBlock[mode];
                if (bPreviousLong && bExpectedLong != bLong)
                {
                    return false;
                }
                if (bLong)
                {
                    bool bPreviousFlag;
                    if (!bits.ReadFlag(bPreviousFlag) || !bits.ReadFlag(bExpectedLong) ||
                        (PreviousSize != 0 && bPreviousFlag != bPreviousLong))
                    {
                        return false;
                    }
                }

                lastPacketStart = Position;
                const uint32_t size = bLong ? LongSize : ShortSize;
                // 最初のブロックには重ね合わせる相手がない。
                if (PreviousSize != 0)
                {
                    Position += PreviousSize / 4 + size / 4;
                }
                PreviousSize = size;
                bPreviousLong = bLong;
                return true;
            }
        };

        struct PacketReader
        {
            AudioPackets Audio;
            uint32_t HeaderCount = 0;
            uint32_t Channels = 0;
            VariableArray<uint8_t> Setup;
            Span<const uint8_t> Prefix;
            bool bContinued = false;

            bool ReadSegment(Span<const uint8_t> segment, int64_t& lastPacketStart, AnsiString& error)
            {
                const bool bFirstSegment = !bContinued;
                bContinued = segment.size() == 255;
                if (HeaderCount == 0)
                {
                    if (segment.size() != 30)
                    {
                        return Fail(error, VorbisOpenFailed);
                    }
                    Channels = segment[11];
                    Audio.ShortSize = 1u << (segment[28] & 15);
                    Audio.LongSize = 1u << (segment[28] >> 4);
                }
                else if (HeaderCount == 2)
                {
                    Setup.insert(Setup.end(), segment.begin(), segment.end());
                    if (!bContinued && !ReadModes(Setup, Channels, Audio.ModeTable))
                    {
                        return Fail(error, VorbisOpenFailed);
                    }
                }
                else if (HeaderCount == 3)
                {
                    // 後続のセグメントがあるときは、先頭の 255 バイトに必要なビットがすべて入る。
                    if (bFirstSegment)
                    {
                        Prefix = segment.first(std::min<size_t>(2, segment.size()));
                    }
                    if (!bContinued && !Audio.FinishPacket(Prefix, lastPacketStart))
                    {
                        return Fail(error, PacketInvalid);
                    }
                    return true;
                }

                if (!bContinued)
                {
                    ++HeaderCount;
                }
                return true;
            }
        };
    }

    bool ValidateVorbisPagePositions(Span<const uint8_t> oggBytes, AnsiString& outError)
    {
        static_assert(std::endian::native == std::endian::little);
        constexpr size_t fixedHeaderSize = 27;
        PacketReader packets;
        bool bMatchedPositivePosition = false;
        size_t offset = 0;
        while (offset < oggBytes.size())
        {
            if (oggBytes.size() - offset < fixedHeaderSize)
            {
                return Fail(outError, VorbisOpenFailed);
            }
            const uint8_t* page = oggBytes.data() + offset;
            const bool bContinued = (page[5] & 0x01) != 0;
            const bool bEos = (page[5] & 0x04) != 0;
            const size_t segmentCount = page[26];
            offset += fixedHeaderSize;
            if (segmentCount > oggBytes.size() - offset || (!bEos && segmentCount == 0) ||
                bContinued != packets.bContinued)
            {
                return Fail(outError, VorbisOpenFailed);
            }
            offset += segmentCount;

            // このページで音声パケットが完結しなければ、末尾を切り詰める余地はない。
            int64_t lastPacketStart = packets.Audio.Position;
            for (size_t i = 0; i < segmentCount; ++i)
            {
                const size_t length = page[fixedHeaderSize + i];
                if (length > oggBytes.size() - offset)
                {
                    return Fail(outError, VorbisOpenFailed);
                }
                if (!packets.ReadSegment(oggBytes.subspan(offset, length), lastPacketStart, outError))
                {
                    return false;
                }
                offset += length;
            }

            int64_t granule;
            std::memcpy(&granule, page + 6, sizeof(granule));
            const int64_t position = packets.Audio.Position;
            if (bEos)
            {
                if (packets.bContinued || packets.HeaderCount != 3)
                {
                    return Fail(outError, VorbisOpenFailed);
                }
                if (granule < lastPacketStart || granule > position)
                {
                    return Fail(outError, PagePosition);
                }
                return true;
            }
            if (granule != -1)
            {
                if (granule != position)
                {
                    return Fail(outError, bMatchedPositivePosition ? PagePosition : StartOffset);
                }
                bMatchedPositivePosition = position > 0;
            }
        }
        return Fail(outError, VorbisOpenFailed);
    }
}
