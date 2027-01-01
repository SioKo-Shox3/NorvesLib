// フレームごとに本体を作り、列の長さが決まってからファイル内の位置とハッシュを表に書く。
#include "Asset/CookedMeshSequenceWriter.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <numeric>
#include <utility>

namespace NorvesLib::Core::Asset
{
    namespace
    {
        using namespace CookedMeshSequenceFormatV0;
        using Status = CookedMeshSequenceWriteStatus;

        uint64_t AlignFrame(uint64_t size) noexcept
        {
            return (size + FrameAlignment - 1) & ~uint64_t(FrameAlignment - 1);
        }

        void WriteLe(uint8_t* data, size_t offset, uint64_t value, size_t width) noexcept
        {
            for (size_t i = 0; i < width; ++i)
            {
                data[offset + i] = static_cast<uint8_t>(value >> (i * 8));
            }
        }

        void WriteFloat3(uint8_t* data, size_t offset, const float (&values)[3]) noexcept
        {
            for (size_t axis = 0; axis < 3; ++axis)
            {
                // 同じ範囲なら入力順によらず 0 の符号もそろえる。
                const float value = values[axis] == 0.0f ? 0.0f : values[axis];
                WriteLe(data, offset + axis * sizeof(float), std::bit_cast<uint32_t>(value), 4);
            }
        }

        CookedMeshSequenceWriteResult ScanRanges(Container::Span<const CookedMeshSequenceVertex> vertices,
                                                 bool bHasVelocity, CookedMeshSequenceFrame& frame) noexcept
        {
            for (uint32_t i = 0; i < vertices.size(); ++i)
            {
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    const float position = vertices[i].Position[axis];
                    const float velocity = vertices[i].Velocity[axis];
                    if (!std::isfinite(position) || std::abs(position) > MaxAbsolutePosition)
                    {
                        return {Status::InvalidPosition, i};
                    }
                    if (!std::isfinite(velocity) || std::abs(velocity) > MaxAbsoluteVelocity)
                    {
                        return {Status::InvalidVelocity, i};
                    }
                    if (!bHasVelocity && velocity != 0.0f)
                    {
                        return {Status::UnexpectedVelocity, i};
                    }

                    frame.BoundsMin[axis] = i == 0 ? position : (std::min)(frame.BoundsMin[axis], position);
                    frame.BoundsMax[axis] = i == 0 ? position : (std::max)(frame.BoundsMax[axis], position);
                    frame.VelocityMin[axis] = i == 0 ? velocity : (std::min)(frame.VelocityMin[axis], velocity);
                    frame.VelocityMax[axis] = i == 0 ? velocity : (std::max)(frame.VelocityMax[axis], velocity);
                }
            }
            return {};
        }

        void WriteRecord(uint8_t* data, const CookedMeshSequenceFrame& frame, uint64_t offset) noexcept
        {
            WriteLe(data, FrameRecordOffset::Offset, offset, 8);
            WriteLe(data, FrameRecordOffset::Size, frame.Size, 8);
            WriteLe(data, FrameRecordOffset::Hash, frame.Hash, 8);
            WriteLe(data, FrameRecordOffset::VertexCount, frame.VertexCount, 4);
            WriteLe(data, FrameRecordOffset::TriangleCount, frame.TriangleCount, 4);
            WriteFloat3(data, FrameRecordOffset::BoundsMin, frame.BoundsMin);
            WriteFloat3(data, FrameRecordOffset::BoundsMax, frame.BoundsMax);
            WriteFloat3(data, FrameRecordOffset::VelocityMin, frame.VelocityMin);
            WriteFloat3(data, FrameRecordOffset::VelocityMax, frame.VelocityMax);
        }
    } // namespace

    CookedMeshSequenceWriter::CookedMeshSequenceWriter(const CookedMeshSequenceWriteDesc& desc)
        : m_Desc(desc)
    {
        if (desc.FpsNumerator == 0 || desc.FpsDenominator == 0)
        {
            m_DescStatus = Status::InvalidFrameRate;
            return;
        }
        if (desc.Material != CookedMeshSequenceMaterial::Opaque &&
            desc.Material != CookedMeshSequenceMaterial::Translucent &&
            desc.Material != CookedMeshSequenceMaterial::Refraction)
        {
            m_DescStatus = Status::UnknownMaterial;
            return;
        }

        const uint32_t divisor = std::gcd(desc.FpsNumerator, desc.FpsDenominator);
        m_Desc.FpsNumerator /= divisor;
        m_Desc.FpsDenominator /= divisor;
    }

    CookedMeshSequenceWriteResult CookedMeshSequenceWriter::AddFrame(
        Container::Span<const CookedMeshSequenceVertex> vertices, Container::Span<const uint32_t> indices)
    {
        using namespace CookedMeshSequenceFormatV0;
        if (m_DescStatus != Status::Success)
        {
            return {m_DescStatus};
        }
        if (m_Frames.size() >= MaxFrameCount)
        {
            return {Status::TooManyFrames};
        }
        if (vertices.empty() && indices.empty())
        {
            m_Frames.emplace_back().Record.Hash = AssetPackageFormatV1::ZeroSizePayloadHash;
            return {};
        }
        if (vertices.size() < 3 || vertices.size() > MaxFrameVertexCount || vertices.data() == nullptr)
        {
            return {Status::InvalidVertexCount};
        }
        if (indices.empty() || indices.size() % 3 != 0 || indices.size() / 3 > MaxFrameTriangleCount ||
            indices.data() == nullptr)
        {
            return {Status::InvalidIndexCount};
        }

        // 途中で失敗しても、追加済みのフレームに影響しないようにする。
        EncodedFrame encoded;
        auto& frame = encoded.Record;
        const auto result = ScanRanges(vertices, m_Desc.bHasVelocity, frame);
        if (!result.Succeeded())
        {
            return result;
        }

        frame.VertexCount = static_cast<uint32_t>(vertices.size());
        frame.TriangleCount = static_cast<uint32_t>(indices.size() / 3);
        const size_t vertexBytes = vertices.size() * VertexStride;
        frame.Size = vertexBytes + frame.TriangleCount * TriangleStride;
        encoded.Bytes.resize(static_cast<size_t>(frame.Size));
        for (uint32_t i = 0; i < frame.VertexCount; ++i)
        {
            const auto& vertex = vertices[i];
            int16_t normal[2];
            if (!EncodeCookedMeshSequenceNormal(vertex.Normal, normal))
            {
                return {Status::InvalidNormal, i};
            }

            uint8_t* data = encoded.Bytes.data() + i * VertexStride;
            for (size_t axis = 0; axis < 3; ++axis)
            {
                const uint16_t position = QuantizeCookedMeshSequenceValue(
                    vertex.Position[axis], frame.BoundsMin[axis], frame.BoundsMax[axis]);
                WriteLe(data, VertexOffset::Position + axis * 2, position, 2);
                if (m_Desc.bHasVelocity)
                {
                    const uint16_t velocity = QuantizeCookedMeshSequenceValue(
                        vertex.Velocity[axis], frame.VelocityMin[axis], frame.VelocityMax[axis]);
                    WriteLe(data, VertexOffset::Velocity + axis * 2, velocity, 2);
                }
            }
            WriteLe(data, VertexOffset::Normal, static_cast<uint16_t>(normal[0]), 2);
            WriteLe(data, VertexOffset::Normal + 2, static_cast<uint16_t>(normal[1]), 2);
        }
        for (uint32_t i = 0; i < indices.size(); ++i)
        {
            if (indices[i] >= frame.VertexCount)
            {
                return {Status::IndexOutOfRange, i};
            }
            WriteLe(encoded.Bytes.data(), vertexBytes + i * sizeof(uint32_t), indices[i], 4);
        }
        frame.Hash = ComputeAssetPackagePayloadHash(encoded.Bytes.data(), encoded.Bytes.size());
        m_Frames.push_back(std::move(encoded));
        return {};
    }

    uint32_t CookedMeshSequenceWriter::GetFrameCount() const noexcept
    {
        return static_cast<uint32_t>(m_Frames.size());
    }

    CookedMeshSequenceWriteStatus CookedMeshSequenceWriter::Finish(Container::VariableArray<uint8_t>& outBytes) const
    {
        using namespace CookedMeshSequenceFormatV0;
        outBytes.clear();
        if (m_DescStatus != Status::Success)
        {
            return m_DescStatus;
        }

        CookedMeshSequenceInfo info;
        info.PayloadOffset = AlignFrame(HeaderSize + GetFrameCount() * FrameRecordSize);
        for (const auto& encoded : m_Frames)
        {
            const auto& frame = encoded.Record;
            if (frame.IsEmpty())
            {
                continue;
            }
            const bool bFirst = info.MaxVertexCount == 0;
            for (size_t axis = 0; axis < 3; ++axis)
            {
                info.BoundsMin[axis] = bFirst ? frame.BoundsMin[axis] :
                    (std::min)(info.BoundsMin[axis], frame.BoundsMin[axis]);
                info.BoundsMax[axis] = bFirst ? frame.BoundsMax[axis] :
                    (std::max)(info.BoundsMax[axis], frame.BoundsMax[axis]);
            }
            info.MaxVertexCount = (std::max)(info.MaxVertexCount, frame.VertexCount);
            info.MaxTriangleCount = (std::max)(info.MaxTriangleCount, frame.TriangleCount);
            info.PayloadSize += AlignFrame(frame.Size);
        }
        if (info.MaxVertexCount == 0)
        {
            return Status::EmptySequence;
        }
        info.FileSize = info.PayloadOffset + info.PayloadSize;
        if (info.FileSize > outBytes.max_size())
        {
            return Status::TooManyFrames;
        }

        // 予約欄、ハッシュの計算前の IndexHash 欄、フレーム間と末尾の隙間を 0 にする。
        outBytes.resize(static_cast<size_t>(info.FileSize), 0);
        uint8_t* data = outBytes.data();
        std::memcpy(data + HeaderOffset::Magic, Magic, sizeof(Magic));
        WriteLe(data, HeaderOffset::HeaderSize, HeaderSize, 4);
        WriteLe(data, HeaderOffset::Version, Version, 4);
        WriteLe(data, HeaderOffset::EndianMarker, EndianMarker, 4);
        WriteLe(data, HeaderOffset::Flags, m_Desc.bHasVelocity ? FlagHasVelocity : 0, 4);
        WriteLe(data, HeaderOffset::FileSize, info.FileSize, 8);
        WriteLe(data, HeaderOffset::FrameTableOffset, HeaderSize, 8);
        WriteLe(data, HeaderOffset::PayloadOffset, info.PayloadOffset, 8);
        WriteLe(data, HeaderOffset::PayloadSize, info.PayloadSize, 8);
        WriteLe(data, HeaderOffset::FrameCount, GetFrameCount(), 4);
        WriteLe(data, HeaderOffset::FrameRecordSize, FrameRecordSize, 4);
        WriteLe(data, HeaderOffset::FpsNumerator, m_Desc.FpsNumerator, 4);
        WriteLe(data, HeaderOffset::FpsDenominator, m_Desc.FpsDenominator, 4);
        WriteLe(data, HeaderOffset::Material, static_cast<uint32_t>(m_Desc.Material), 4);
        WriteLe(data, HeaderOffset::MaxVertexCount, info.MaxVertexCount, 4);
        WriteLe(data, HeaderOffset::MaxTriangleCount, info.MaxTriangleCount, 4);
        WriteFloat3(data, HeaderOffset::BoundsMin, info.BoundsMin);
        WriteFloat3(data, HeaderOffset::BoundsMax, info.BoundsMax);

        size_t offset = static_cast<size_t>(info.PayloadOffset);
        for (size_t i = 0; i < m_Frames.size(); ++i)
        {
            const auto& encoded = m_Frames[i];
            WriteRecord(data + HeaderSize + i * FrameRecordSize, encoded.Record, offset);
            if (!encoded.Bytes.empty())
            {
                std::memcpy(data + offset, encoded.Bytes.data(), encoded.Bytes.size());
                offset += static_cast<size_t>(AlignFrame(encoded.Record.Size));
            }
        }
        const uint64_t indexHash = ComputeAssetPackagePayloadHash(data, static_cast<size_t>(info.PayloadOffset));
        WriteLe(data, HeaderOffset::IndexHash, indexHash, 8);
        return Status::Success;
    }

    const char* GetCookedMeshSequenceWriteStatusName(CookedMeshSequenceWriteStatus status) noexcept
    {
        switch (status)
        {
        case Status::Success: return "Success";
        case Status::InvalidFrameRate: return "InvalidFrameRate";
        case Status::UnknownMaterial: return "UnknownMaterial";
        case Status::TooManyFrames: return "TooManyFrames";
        case Status::InvalidVertexCount: return "InvalidVertexCount";
        case Status::InvalidIndexCount: return "InvalidIndexCount";
        case Status::InvalidPosition: return "InvalidPosition";
        case Status::InvalidVelocity: return "InvalidVelocity";
        case Status::UnexpectedVelocity: return "UnexpectedVelocity";
        case Status::InvalidNormal: return "InvalidNormal";
        case Status::IndexOutOfRange: return "IndexOutOfRange";
        case Status::EmptySequence: return "EmptySequence";
        }
        return "Unknown";
    }
} // namespace NorvesLib::Core::Asset
