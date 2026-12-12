// NVCOL v0 の配置と衝突形状を検査し、同じ規則で書き出す。
#include "Asset/CookedCollisionFormat.h"

#include "CookedSkeletalNameCodec.h"
#include "Container/StringView.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace NorvesLib::Core::Asset
{
    namespace
    {
        using namespace CookedCollisionFormatV0;
        namespace H = CookedCollisionFormatV0::HeaderOffset;
        namespace R = CookedCollisionFormatV0::ShapeRecordOffset;
        using ShapeKind = CookedCollisionShapeKind;
        using ParseStatus = CookedCollisionParseStatus;
        using WriteStatus = CookedCollisionWriteStatus;
        using NameChar = Container::String::value_type;

        static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
        constexpr size_t VertexSize = 3 * sizeof(float);
        constexpr size_t PlaneSize = 4 * sizeof(float);
        constexpr double UnitLengthTolerance = 1e-3;
        // 既存の名前コーデックで厳密な UTF-8 を選ぶための版。
        constexpr uint16_t Utf8NameCodecVersion = 2;

        template<class T>
        T ReadLe(const uint8_t* bytes) noexcept
        {
            T value;
            std::memcpy(&value, bytes, sizeof(T));
            if constexpr (std::endian::native == std::endian::big)
            {
                auto* first = reinterpret_cast<unsigned char*>(&value);
                std::reverse(first, first + sizeof(T));
            }
            return value;
        }

        template<class T>
        void WriteLe(uint8_t* bytes, T value) noexcept
        {
            std::memcpy(bytes, &value, sizeof(T));
            if constexpr (std::endian::native == std::endian::big)
            {
                std::reverse(bytes, bytes + sizeof(T));
            }
        }

        Math::Vector3 ReadVector3(const uint8_t* bytes) noexcept
        {
            return {ReadLe<float>(bytes), ReadLe<float>(bytes + 4), ReadLe<float>(bytes + 8)};
        }

        template<class T>
        T ReadFourComponents(const uint8_t* bytes) noexcept
        {
            return {ReadLe<float>(bytes), ReadLe<float>(bytes + 4), ReadLe<float>(bytes + 8), ReadLe<float>(bytes + 12)};
        }

        void WriteVector3(uint8_t* bytes, const Math::Vector3& value) noexcept
        {
            WriteLe(bytes, value.x);
            WriteLe(bytes + 4, value.y);
            WriteLe(bytes + 8, value.z);
        }

        template<class T>
        void WriteFourComponents(uint8_t* bytes, const T& value) noexcept
        {
            WriteLe(bytes, value.x);
            WriteLe(bytes + 4, value.y);
            WriteLe(bytes + 8, value.z);
            WriteLe(bytes + 12, value.w);
        }

        uint64_t AlignSection(uint64_t offset) noexcept
        {
            constexpr uint64_t mask = SectionAlignment - 1;
            return (offset + mask) & ~mask;
        }

        struct SectionLayout
        {
            uint64_t ShapeEnd;
            uint64_t VertexOffset;
            uint64_t VertexEnd;
            uint64_t PlaneOffset;
            uint64_t PlaneEnd;
            uint64_t StringOffset;
            uint64_t FileSize;

            // 各件数と文字列表のサイズは u32 なので、区画の終端は u64 に収まる。
            SectionLayout(uint32_t shapes, uint32_t vertices, uint32_t planes, uint32_t stringBytes) noexcept
                : ShapeEnd(HeaderSize + uint64_t(shapes) * ShapeRecordSize),
                  VertexOffset(AlignSection(ShapeEnd)),
                  VertexEnd(VertexOffset + uint64_t(vertices) * VertexSize),
                  PlaneOffset(AlignSection(VertexEnd)),
                  PlaneEnd(PlaneOffset + uint64_t(planes) * PlaneSize),
                  StringOffset(AlignSection(PlaneEnd)),
                  FileSize(StringOffset + stringBytes)
            {
            }
        };

        bool HasValidCounts(uint64_t shapes, uint64_t vertices, uint64_t planes) noexcept
        {
            return shapes > 0 && shapes <= MaxShapeCount &&
                   vertices <= shapes * MaxConvexVerticesPerShape &&
                   planes <= shapes * MaxConvexPlanesPerShape;
        }

        bool IsZeroFilled(const uint8_t* first, const uint8_t* last) noexcept
        {
            return std::all_of(first, last, [](uint8_t value) { return value == 0; });
        }

        bool IsFinite(const Math::Vector3& value) noexcept
        {
            return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
        }

        bool HasUnitLength(double x, double y, double z, double w = 0) noexcept
        {
            return std::abs(std::sqrt(x * x + y * y + z * z + w * w) - 1.0) <= UnitLengthTolerance;
        }

        bool HasValidDimensions(ShapeKind kind, const Math::Vector3& dimensions) noexcept
        {
            switch (kind)
            {
            case ShapeKind::Sphere:
                return dimensions.x > 0 && dimensions.y == 0 && dimensions.z == 0;
            case ShapeKind::Box:
                return dimensions.x > 0 && dimensions.y > 0 && dimensions.z > 0;
            case ShapeKind::Capsule:
                return dimensions.x > 0 && dimensions.y >= 0 && dimensions.z == 0;
            case ShapeKind::Convex:
                return dimensions.x == 0 && dimensions.y == 0 && dimensions.z == 0;
            }
            return false;
        }

        ParseStatus ValidateHull(Container::Span<const Math::Vector3> vertices,
                                 Container::Span<const Math::Vector4> planes) noexcept
        {
            double maxCoordinate = 0;
            for (const auto& vertex : vertices)
            {
                if (!IsFinite(vertex))
                {
                    return ParseStatus::NonFiniteValue;
                }
                maxCoordinate = std::max({maxCoordinate, std::abs(double(vertex.x)),
                                          std::abs(double(vertex.y)), std::abs(double(vertex.z))});
            }

            const double tolerance = maxCoordinate * 1e-4 + 1e-6;
            for (const auto& plane : planes)
            {
                if (!std::isfinite(plane.x) || !std::isfinite(plane.y) ||
                    !std::isfinite(plane.z) || !std::isfinite(plane.w))
                {
                    return ParseStatus::NonFiniteValue;
                }
                if (!HasUnitLength(plane.x, plane.y, plane.z))
                {
                    return ParseStatus::InvalidConvexHull;
                }
                // 座標が f32 の上限に近くても、面までの符号付き距離は f64 で計算する。
                for (const auto& vertex : vertices)
                {
                    const double distance = double(plane.x) * vertex.x + double(plane.y) * vertex.y +
                                            double(plane.z) * vertex.z + plane.w;
                    if (distance > tolerance)
                    {
                        return ParseStatus::InvalidConvexHull;
                    }
                }
            }
            return ParseStatus::Success;
        }

        ParseStatus ValidateGeometry(const CookedCollisionData& data) noexcept
        {
            // 読み書きで同じ判定を使い、配列を参照する前に各範囲を確かめる。
            uint32_t nextVertex = 0;
            uint32_t nextPlane = 0;
            for (const auto& shape : data.Shapes)
            {
                if (shape.Kind > ShapeKind::Convex)
                {
                    return ParseStatus::UnknownShapeKind;
                }
                const auto& rotation = shape.Rotation;
                if (!IsFinite(shape.Position) || !IsFinite(shape.Dimensions) ||
                    !std::isfinite(rotation.x) || !std::isfinite(rotation.y) ||
                    !std::isfinite(rotation.z) || !std::isfinite(rotation.w))
                {
                    return ParseStatus::NonFiniteValue;
                }
                if (!HasUnitLength(rotation.x, rotation.y, rotation.z, rotation.w))
                {
                    return ParseStatus::InvalidRotation;
                }
                if (!HasValidDimensions(shape.Kind, shape.Dimensions))
                {
                    return ParseStatus::InvalidDimensions;
                }
                if (shape.Kind != ShapeKind::Convex)
                {
                    if (shape.ConvexVertexFirst != 0 || shape.ConvexVertexCount != 0 ||
                        shape.ConvexPlaneFirst != 0 || shape.ConvexPlaneCount != 0)
                    {
                        return ParseStatus::ConvexRangeMismatch;
                    }
                    continue;
                }

                if (shape.ConvexVertexFirst != nextVertex || shape.ConvexPlaneFirst != nextPlane ||
                    shape.ConvexVertexCount < 4 || shape.ConvexVertexCount > MaxConvexVerticesPerShape ||
                    shape.ConvexPlaneCount < 4 || shape.ConvexPlaneCount > MaxConvexPlanesPerShape ||
                    uint64_t(nextVertex) + shape.ConvexVertexCount > data.ConvexVertices.size() ||
                    uint64_t(nextPlane) + shape.ConvexPlaneCount > data.ConvexPlanes.size())
                {
                    return ParseStatus::ConvexRangeMismatch;
                }
                const auto status = ValidateHull({data.ConvexVertices.data() + nextVertex, shape.ConvexVertexCount},
                                                 {data.ConvexPlanes.data() + nextPlane, shape.ConvexPlaneCount});
                if (status != ParseStatus::Success)
                {
                    return status;
                }
                nextVertex += shape.ConvexVertexCount;
                nextPlane += shape.ConvexPlaneCount;
            }
            if (nextVertex != data.ConvexVertices.size() || nextPlane != data.ConvexPlanes.size())
            {
                return ParseStatus::ConvexRangeMismatch;
            }
            return ParseStatus::Success;
        }

        ParseStatus ReadJointName(Container::Span<const uint8_t> table, uint32_t offset, uint32_t length,
                                  Container::String& name)
        {
            if (length > MaxJointNameBytes || (length == 0 && offset != 0) ||
                offset > table.size() || length > table.size() - offset)
            {
                return ParseStatus::StringOutOfRange;
            }
            if (length != 0)
            {
                NameChar decoded[MaxJointNameBytes];
                const auto result = DecodeSkeletalWireName<NameChar>(
                    Utf8NameCodecVersion, {table.data() + offset, length}, decoded);
                if (!result.Succeeded())
                {
                    return ParseStatus::InvalidString;
                }
                name = Container::String(Container::StringView(decoded, result.CodeUnitCount));
            }
            return ParseStatus::Success;
        }

        WriteStatus GeometryWriteStatus(ParseStatus status) noexcept
        {
            switch (status)
            {
            case ParseStatus::Success: return WriteStatus::Success;
            case ParseStatus::UnknownShapeKind: return WriteStatus::UnknownShapeKind;
            case ParseStatus::NonFiniteValue: return WriteStatus::NonFiniteValue;
            case ParseStatus::InvalidRotation: return WriteStatus::InvalidRotation;
            case ParseStatus::InvalidDimensions: return WriteStatus::InvalidDimensions;
            case ParseStatus::ConvexRangeMismatch: return WriteStatus::ConvexRangeMismatch;
            case ParseStatus::InvalidConvexHull: return WriteStatus::InvalidConvexHull;
            default: return WriteStatus::IntegerOverflow;
            }
        }
    } // 無名の名前空間

    CookedCollisionParseResult ParseCookedCollision(Container::Span<const uint8_t> bytes)
    {
        if (bytes.size() < HeaderSize)
        {
            return {ParseStatus::HeaderTooSmall};
        }
        const uint8_t* file = bytes.data();
        if (!file)
        {
            return {ParseStatus::InvalidBlob};
        }
        if (std::memcmp(file + H::Magic, Magic, MagicSize) != 0)
        {
            return {ParseStatus::BadMagic};
        }
        if (ReadLe<uint16_t>(file + H::VersionMajor) != VersionMajor ||
            ReadLe<uint16_t>(file + H::VersionMinor) != VersionMinor)
        {
            return {ParseStatus::UnsupportedVersion};
        }
        if (ReadLe<uint32_t>(file + H::EndianMarker) != EndianMarker)
        {
            return {ParseStatus::EndianMismatch};
        }
        if (ReadLe<uint32_t>(file + H::HeaderSize) != HeaderSize)
        {
            return {ParseStatus::HeaderSizeMismatch};
        }
        if (ReadLe<uint32_t>(file + H::Flags) != 0)
        {
            return {ParseStatus::UnknownFlags};
        }
        if (ReadLe<uint64_t>(file + H::FileSize) != bytes.size())
        {
            return {ParseStatus::FileSizeMismatch};
        }
        if (ReadLe<uint32_t>(file + H::ShapeRecordSize) != ShapeRecordSize)
        {
            return {ParseStatus::RecordSizeMismatch};
        }

        const auto shapeCount = ReadLe<uint32_t>(file + H::ShapeCount);
        const auto vertexCount = ReadLe<uint32_t>(file + H::ConvexVertexCount);
        const auto planeCount = ReadLe<uint32_t>(file + H::ConvexPlaneCount);
        const auto stringSize = ReadLe<uint32_t>(file + H::StringTableSize);
        if (!HasValidCounts(shapeCount, vertexCount, planeCount))
        {
            return {ParseStatus::CountOutOfRange};
        }
        const SectionLayout layout(shapeCount, vertexCount, planeCount, stringSize);
        if (ReadLe<uint64_t>(file + H::ShapeTableOffset) != HeaderSize ||
            ReadLe<uint64_t>(file + H::ConvexVertexOffset) != layout.VertexOffset ||
            ReadLe<uint64_t>(file + H::ConvexPlaneOffset) != layout.PlaneOffset ||
            ReadLe<uint64_t>(file + H::StringTableOffset) != layout.StringOffset ||
            layout.FileSize != bytes.size())
        {
            return {ParseStatus::TableLayoutMismatch};
        }
        if (ReadLe<uint32_t>(file + H::Reserved0) != 0 ||
            !IsZeroFilled(file + layout.ShapeEnd, file + layout.VertexOffset) ||
            !IsZeroFilled(file + layout.VertexEnd, file + layout.PlaneOffset) ||
            !IsZeroFilled(file + layout.PlaneEnd, file + layout.StringOffset))
        {
            return {ParseStatus::ReservedFieldNonZero};
        }
        const auto payloadHash = ReadLe<uint64_t>(file + H::PayloadHash);
        if (ComputeCookedCollisionPayloadHash(bytes.subspan(HeaderSize)) != payloadHash)
        {
            return {ParseStatus::PayloadHashMismatch};
        }

        CookedCollisionData collision;
        collision.Shapes.resize(shapeCount);
        const uint8_t* record = file + HeaderSize;
        for (auto& shape : collision.Shapes)
        {
            if (!IsZeroFilled(record + R::Reserved0, record + R::JointNameOffset) ||
                ReadLe<uint32_t>(record + R::Reserved1) != 0)
            {
                return {ParseStatus::ReservedFieldNonZero};
            }
            shape.Kind = static_cast<ShapeKind>(record[R::Kind]);
            shape.Position = ReadVector3(record + R::Position);
            shape.Rotation = ReadFourComponents<Math::Quaternion>(record + R::Rotation);
            shape.Dimensions = ReadVector3(record + R::Dimensions);
            shape.ConvexVertexFirst = ReadLe<uint32_t>(record + R::ConvexVertexFirst);
            shape.ConvexVertexCount = ReadLe<uint32_t>(record + R::ConvexVertexCount);
            shape.ConvexPlaneFirst = ReadLe<uint32_t>(record + R::ConvexPlaneFirst);
            shape.ConvexPlaneCount = ReadLe<uint32_t>(record + R::ConvexPlaneCount);
            record += ShapeRecordSize;
        }

        collision.ConvexVertices.reserve(vertexCount);
        const uint8_t* vertexBytes = file + layout.VertexOffset;
        for (uint32_t i = 0; i < vertexCount; ++i)
        {
            collision.ConvexVertices.push_back(ReadVector3(vertexBytes + i * VertexSize));
        }
        collision.ConvexPlanes.reserve(planeCount);
        const uint8_t* planeBytes = file + layout.PlaneOffset;
        for (uint32_t i = 0; i < planeCount; ++i)
        {
            collision.ConvexPlanes.push_back(ReadFourComponents<Math::Vector4>(planeBytes + i * PlaneSize));
        }
        const auto geometryStatus = ValidateGeometry(collision);
        if (geometryStatus != ParseStatus::Success)
        {
            return {geometryStatus};
        }

        const Container::Span<const uint8_t> stringTable(file + layout.StringOffset, stringSize);
        record = file + HeaderSize;
        for (auto& shape : collision.Shapes)
        {
            const auto status = ReadJointName(stringTable, ReadLe<uint32_t>(record + R::JointNameOffset),
                                              ReadLe<uint32_t>(record + R::JointNameLength), shape.JointName);
            if (status != ParseStatus::Success)
            {
                return {status};
            }
            record += ShapeRecordSize;
        }
        return {ParseStatus::Success, std::move(collision), payloadHash};
    }

    CookedCollisionWriteStatus SerializeCookedCollision(const CookedCollisionData& data,
                                                        Container::VariableArray<uint8_t>& outBytes)
    {
        outBytes.clear();
        if (!HasValidCounts(data.Shapes.size(), data.ConvexVertices.size(), data.ConvexPlanes.size()))
        {
            return WriteStatus::CountOutOfRange;
        }
        const auto geometryStatus = ValidateGeometry(data);
        if (geometryStatus != ParseStatus::Success)
        {
            return GeometryWriteStatus(geometryStatus);
        }

        uint64_t stringSize = 0;
        for (const auto& shape : data.Shapes)
        {
            if (shape.JointName.size() > MaxJointNameBytes)
            {
                return WriteStatus::InvalidString;
            }
            const auto name = MeasureSkeletalNameEncoding<NameChar>(
                Utf8NameCodecVersion, {shape.JointName.data(), shape.JointName.size()});
            if (!name.Succeeded() || name.ByteCount > MaxJointNameBytes)
            {
                return WriteStatus::InvalidString;
            }
            stringSize += name.ByteCount;
        }

        const auto shapeCount = static_cast<uint32_t>(data.Shapes.size());
        const auto vertexCount = static_cast<uint32_t>(data.ConvexVertices.size());
        const auto planeCount = static_cast<uint32_t>(data.ConvexPlanes.size());
        if (stringSize > UINT32_MAX)
        {
            return WriteStatus::IntegerOverflow;
        }
        const SectionLayout layout(shapeCount, vertexCount, planeCount, static_cast<uint32_t>(stringSize));
        if (layout.FileSize > outBytes.max_size())
        {
            return WriteStatus::IntegerOverflow;
        }

        // 予約欄と区画の間の詰め物は初期値のゼロを使う。
        Container::VariableArray<uint8_t> serialized(static_cast<size_t>(layout.FileSize), uint8_t{0});
        uint8_t* file = serialized.data();
        std::memcpy(file + H::Magic, Magic, MagicSize);
        WriteLe(file + H::HeaderSize, HeaderSize);
        WriteLe(file + H::VersionMajor, VersionMajor);
        WriteLe(file + H::VersionMinor, VersionMinor);
        WriteLe(file + H::EndianMarker, EndianMarker);
        WriteLe(file + H::FileSize, layout.FileSize);
        WriteLe(file + H::ShapeCount, shapeCount);
        WriteLe(file + H::ShapeRecordSize, ShapeRecordSize);
        WriteLe(file + H::ConvexVertexCount, vertexCount);
        WriteLe(file + H::ConvexPlaneCount, planeCount);
        WriteLe(file + H::StringTableSize, static_cast<uint32_t>(stringSize));
        WriteLe(file + H::ShapeTableOffset, uint64_t(HeaderSize));
        WriteLe(file + H::ConvexVertexOffset, layout.VertexOffset);
        WriteLe(file + H::ConvexPlaneOffset, layout.PlaneOffset);
        WriteLe(file + H::StringTableOffset, layout.StringOffset);

        uint8_t* record = file + HeaderSize;
        uint8_t* stringTable = file + layout.StringOffset;
        size_t stringCursor = 0;
        for (const auto& shape : data.Shapes)
        {
            record[R::Kind] = static_cast<uint8_t>(shape.Kind);
            WriteVector3(record + R::Position, shape.Position);
            WriteFourComponents(record + R::Rotation, shape.Rotation);
            WriteVector3(record + R::Dimensions, shape.Dimensions);
            WriteLe(record + R::ConvexVertexFirst, shape.ConvexVertexFirst);
            WriteLe(record + R::ConvexVertexCount, shape.ConvexVertexCount);
            WriteLe(record + R::ConvexPlaneFirst, shape.ConvexPlaneFirst);
            WriteLe(record + R::ConvexPlaneCount, shape.ConvexPlaneCount);

            if (!shape.JointName.empty())
            {
                const auto written = EncodeSkeletalWireName<NameChar>(
                    Utf8NameCodecVersion, {shape.JointName.data(), shape.JointName.size()},
                    {stringTable + stringCursor, static_cast<size_t>(stringSize) - stringCursor});
                if (!written.Succeeded())
                {
                    return WriteStatus::InvalidString;
                }
                WriteLe(record + R::JointNameOffset, static_cast<uint32_t>(stringCursor));
                WriteLe(record + R::JointNameLength, static_cast<uint32_t>(written.ByteCount));
                stringCursor += written.ByteCount;
            }
            record += ShapeRecordSize;
        }

        uint8_t* vertexBytes = file + layout.VertexOffset;
        for (const auto& vertex : data.ConvexVertices)
        {
            WriteVector3(vertexBytes, vertex);
            vertexBytes += VertexSize;
        }
        uint8_t* planeBytes = file + layout.PlaneOffset;
        for (const auto& plane : data.ConvexPlanes)
        {
            WriteFourComponents(planeBytes, plane);
            planeBytes += PlaneSize;
        }

        const auto payload = Container::Span<const uint8_t>(serialized).subspan(HeaderSize);
        WriteLe(file + H::PayloadHash, ComputeCookedCollisionPayloadHash(payload));
        outBytes = std::move(serialized);
        return WriteStatus::Success;
    }

    const char* GetCookedCollisionParseStatusName(CookedCollisionParseStatus status) noexcept
    {
        switch (status)
        {
        case ParseStatus::Success: return "Success";
        case ParseStatus::InvalidBlob: return "InvalidBlob";
        case ParseStatus::HeaderTooSmall: return "HeaderTooSmall";
        case ParseStatus::BadMagic: return "BadMagic";
        case ParseStatus::UnsupportedVersion: return "UnsupportedVersion";
        case ParseStatus::EndianMismatch: return "EndianMismatch";
        case ParseStatus::HeaderSizeMismatch: return "HeaderSizeMismatch";
        case ParseStatus::UnknownFlags: return "UnknownFlags";
        case ParseStatus::FileSizeMismatch: return "FileSizeMismatch";
        case ParseStatus::ReservedFieldNonZero: return "ReservedFieldNonZero";
        case ParseStatus::RecordSizeMismatch: return "RecordSizeMismatch";
        case ParseStatus::CountOutOfRange: return "CountOutOfRange";
        case ParseStatus::TableLayoutMismatch: return "TableLayoutMismatch";
        case ParseStatus::PayloadHashMismatch: return "PayloadHashMismatch";
        case ParseStatus::UnknownShapeKind: return "UnknownShapeKind";
        case ParseStatus::NonFiniteValue: return "NonFiniteValue";
        case ParseStatus::InvalidRotation: return "InvalidRotation";
        case ParseStatus::InvalidDimensions: return "InvalidDimensions";
        case ParseStatus::ConvexRangeMismatch: return "ConvexRangeMismatch";
        case ParseStatus::InvalidConvexHull: return "InvalidConvexHull";
        case ParseStatus::StringOutOfRange: return "StringOutOfRange";
        case ParseStatus::InvalidString: return "InvalidString";
        }
        return "Unknown";
    }

    const char* GetCookedCollisionWriteStatusName(CookedCollisionWriteStatus status) noexcept
    {
        switch (status)
        {
        case WriteStatus::Success: return "Success";
        case WriteStatus::CountOutOfRange: return "CountOutOfRange";
        case WriteStatus::UnknownShapeKind: return "UnknownShapeKind";
        case WriteStatus::NonFiniteValue: return "NonFiniteValue";
        case WriteStatus::InvalidRotation: return "InvalidRotation";
        case WriteStatus::InvalidDimensions: return "InvalidDimensions";
        case WriteStatus::ConvexRangeMismatch: return "ConvexRangeMismatch";
        case WriteStatus::InvalidConvexHull: return "InvalidConvexHull";
        case WriteStatus::InvalidString: return "InvalidString";
        case WriteStatus::IntegerOverflow: return "IntegerOverflow";
        }
        return "Unknown";
    }
} // NorvesLib::Core::Asset
