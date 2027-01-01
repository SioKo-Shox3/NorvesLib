// NVCOL v0 の配置と衝突形状を検査し、同じ規則で書き出す。
#include "Asset/CookedCollisionFormat.h"

#include "CookedSkeletalNameCodec.h"
#include "Container/FixedArray.h"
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
            uint64_t StringEnd;

            // 各件数と文字列表のサイズは u32 なので、区画の終端は u64 に収まる。
            SectionLayout(uint32_t shapes, uint32_t vertices, uint32_t planes, uint32_t stringBytes) noexcept
                : ShapeEnd(HeaderSize + uint64_t(shapes) * ShapeRecordSize),
                  VertexOffset(AlignSection(ShapeEnd)),
                  VertexEnd(VertexOffset + uint64_t(vertices) * VertexSize),
                  PlaneOffset(AlignSection(VertexEnd)),
                  PlaneEnd(PlaneOffset + uint64_t(planes) * PlaneSize),
                  StringOffset(AlignSection(PlaneEnd)),
                  StringEnd(StringOffset + stringBytes)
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

        // 見出しの総数とレコードサイズは同じ表の順で並ぶ。
        enum MeshTable : size_t
        {
            Meshes, Chunks, Surfaces, Vertices, Triangles, Nodes, TableCount
        };
        constexpr uint32_t RecordSizes[TableCount] = {48, 48, 8, 6, 20, 16};

        struct MeshLayout
        {
            uint64_t Counts[TableCount] = {};
            uint64_t Offsets[TableCount] = {};
            uint64_t HeaderOffset = 0;
            uint64_t FileSize = 0;

            // 各総数が u32 に収まることを確認してから呼ぶ。全表を合わせても u64 に収まる。
            void PlaceTables(uint64_t stringEnd) noexcept
            {
                HeaderOffset = AlignSection(stringEnd);
                FileSize = HeaderOffset + TriangleMeshHeaderSize;
                for (size_t i = 0; i < TableCount; ++i)
                {
                    Offsets[i] = AlignSection(FileSize);
                    FileSize = Offsets[i] + Counts[i] * RecordSizes[i];
                }
            }
        };

        bool ReadMeshLayout(Container::Span<const uint8_t> bytes, uint64_t stringEnd, MeshLayout& layout) noexcept
        {
            const uint64_t start = AlignSection(stringEnd);
            if (start + TriangleMeshHeaderSize > bytes.size())
            {
                return false;
            }
            const uint8_t* header = bytes.data() + start;
            if (ReadLe<uint32_t>(header) != TriangleMeshHeaderSize)
            {
                return false;
            }
            for (size_t i = 0; i < TableCount; ++i)
            {
                layout.Counts[i] = ReadLe<uint32_t>(header + 4 + 4 * i);
                if (ReadLe<uint32_t>(header + 28 + 4 * i) != RecordSizes[i])
                {
                    return false;
                }
            }
            layout.PlaceTables(stringEnd);
            if (layout.Counts[Meshes] == 0 || layout.FileSize != bytes.size())
            {
                return false;
            }

            // 全表がファイルに収まってからメッシュごとの件数を読む。u32 同士の積は u64 に収まる。
            uint64_t sums[TableCount] = {};
            const uint8_t* record = bytes.data() + layout.Offsets[Meshes];
            for (uint64_t i = 0; i < layout.Counts[Meshes]; ++i)
            {
                for (size_t table = Chunks; table < TableCount; ++table)
                {
                    sums[table] += ReadLe<uint32_t>(record + 16 + 4 * (table - Chunks));
                }
                record += RecordSizes[Meshes];
            }
            for (size_t table = Chunks; table < TableCount; ++table)
            {
                if (sums[table] != layout.Counts[table])
                {
                    return false;
                }
            }
            return true;
        }

        bool HasZeroMeshPadding(const uint8_t* file, uint64_t stringEnd, const MeshLayout& layout) noexcept
        {
            if (!IsZeroFilled(file + stringEnd, file + layout.HeaderOffset) ||
                !IsZeroFilled(file + layout.HeaderOffset + 52, file + layout.Offsets[Meshes]))
            {
                return false;
            }
            for (size_t table = Meshes; table < Nodes; ++table)
            {
                const uint64_t end = layout.Offsets[table] + layout.Counts[table] * RecordSizes[table];
                if (!IsZeroFilled(file + end, file + layout.Offsets[table + 1]))
                {
                    return false;
                }
            }
            for (size_t table = Meshes; table <= Chunks; ++table)
            {
                const uint8_t* record = file + layout.Offsets[table];
                for (uint64_t i = 0; i < layout.Counts[table]; ++i)
                {
                    if (!IsZeroFilled(record + 36, record + RecordSizes[table]))
                    {
                        return false;
                    }
                    record += RecordSizes[table];
                }
            }
            return true;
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
            case ShapeKind::TriangleMesh:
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

        ParseStatus ValidateGeometry(const CookedCollisionData& data, uint64_t meshCount,
                                     const uint8_t* shapeRecords = nullptr) noexcept
        {
            // 読み書きで同じ判定を使い、配列を参照する前に各範囲を確かめる。
            uint32_t nextVertex = 0;
            uint32_t nextPlane = 0;
            uint64_t nextMesh = 0;
            // 読み込みで区画がない場合は、種類 4 も未知の種類として扱う。
            const auto lastKind = shapeRecords && meshCount == 0 ? ShapeKind::Convex : ShapeKind::TriangleMesh;
            for (size_t i = 0; i < data.Shapes.size(); ++i)
            {
                const auto& shape = data.Shapes[i];
                if (shape.Kind > lastKind)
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
                if (shape.Kind == ShapeKind::TriangleMesh)
                {
                    if (shape.TriangleMeshIndex != nextMesh || nextMesh >= meshCount)
                    {
                        return ParseStatus::TriangleMeshReferenceMismatch;
                    }
                    // 読み込み時は名前の復号前なので、レコードの長さで関節名の有無を判定する。
                    if (!shape.JointName.empty() || (shapeRecords &&
                        ReadLe<uint32_t>(shapeRecords + i * ShapeRecordSize + R::JointNameLength) != 0))
                    {
                        return ParseStatus::TriangleMeshJointNotAllowed;
                    }
                    ++nextMesh;
                }
                else if (shape.TriangleMeshIndex != 0)
                {
                    return ParseStatus::TriangleMeshReferenceMismatch;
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
            if (nextMesh != meshCount)
            {
                return ParseStatus::TriangleMeshReferenceMismatch;
            }
            return ParseStatus::Success;
        }

        ParseStatus MeshParseStatus(Math::TriangleMeshStatus status) noexcept
        {
            using Status = Math::TriangleMeshStatus;
            switch (status)
            {
            case Status::Success: return ParseStatus::Success;
            case Status::CountOutOfRange: return ParseStatus::TriangleMeshCountOutOfRange;
            case Status::ChunkRangeMismatch: return ParseStatus::TriangleMeshChunkRangeMismatch;
            case Status::InvalidQuantization: return ParseStatus::TriangleMeshInvalidQuantization;
            case Status::VertexIndexOutOfRange: return ParseStatus::TriangleMeshVertexIndexOutOfRange;
            case Status::SurfaceIndexOutOfRange: return ParseStatus::TriangleMeshSurfaceIndexOutOfRange;
            case Status::NeighborIndexOutOfRange: return ParseStatus::TriangleMeshNeighborIndexOutOfRange;
            case Status::DegenerateTriangle: return ParseStatus::TriangleMeshDegenerateTriangle;
            case Status::NeighborMismatch: return ParseStatus::TriangleMeshNeighborMismatch;
            case Status::InvalidNodeData: return ParseStatus::TriangleMeshInvalidNodeData;
            case Status::NodeIndexOutOfRange: return ParseStatus::TriangleMeshNodeIndexOutOfRange;
            case Status::TreeCycle: return ParseStatus::TriangleMeshTreeCycle;
            case Status::TreeTooDeep: return ParseStatus::TriangleMeshTreeTooDeep;
            case Status::TreeCoverageMismatch: return ParseStatus::TriangleMeshTreeCoverageMismatch;
            case Status::TreeBoundsMismatch: return ParseStatus::TriangleMeshTreeBoundsMismatch;
            }
            return ParseStatus::InvalidBlob;
        }

        ParseStatus ReadMeshes(const uint8_t* file, const MeshLayout& layout, CookedCollisionData& data)
        {
            // 件数の合計と形からの参照は検査済み。各表をメッシュの順に読み進める。
            const uint8_t* record = file + layout.Offsets[Meshes];
            const uint8_t* chunkBytes = file + layout.Offsets[Chunks];
            const uint8_t* vertexBytes = file + layout.Offsets[Vertices];
            const uint8_t* triangleBytes = file + layout.Offsets[Triangles];
            const uint8_t* nodeBytes = file + layout.Offsets[Nodes];
            data.TriangleMeshes.resize(static_cast<size_t>(layout.Counts[Meshes]));
            for (auto& mesh : data.TriangleMeshes)
            {
                mesh.Origin = ReadVector3(record);
                mesh.Step = ReadLe<float>(record + 12);
                const auto chunkCount = ReadLe<uint32_t>(record + 16);
                const auto surfaceCount = ReadLe<uint32_t>(record + 20);
                // 文字列の配列を確保する前に、表面数の上限も調べる。
                if (chunkCount == 0 || surfaceCount == 0 || surfaceCount > Math::TriangleMeshMaxSurfaces)
                {
                    return ParseStatus::TriangleMeshCountOutOfRange;
                }
                mesh.Chunks.resize(chunkCount);
                mesh.SurfaceNames.resize(surfaceCount);
                mesh.Vertices.resize(ReadLe<uint32_t>(record + 24));
                mesh.Triangles.resize(ReadLe<uint32_t>(record + 28));
                mesh.Nodes.resize(ReadLe<uint32_t>(record + 32));
                record += RecordSizes[Meshes];

                for (auto& chunk : mesh.Chunks)
                {
                    for (size_t axis = 0; axis < 3; ++axis)
                    {
                        chunk.GridMin[axis] = ReadLe<uint32_t>(chunkBytes + 4 * axis);
                    }
                    chunk.VertexFirst = ReadLe<uint32_t>(chunkBytes + 12);
                    chunk.VertexCount = ReadLe<uint32_t>(chunkBytes + 16);
                    chunk.TriangleFirst = ReadLe<uint32_t>(chunkBytes + 20);
                    chunk.TriangleCount = ReadLe<uint32_t>(chunkBytes + 24);
                    chunk.NodeFirst = ReadLe<uint32_t>(chunkBytes + 28);
                    chunk.NodeCount = ReadLe<uint32_t>(chunkBytes + 32);
                    chunkBytes += RecordSizes[Chunks];
                }
                for (auto& vertex : mesh.Vertices)
                {
                    vertex.X = ReadLe<uint16_t>(vertexBytes);
                    vertex.Y = ReadLe<uint16_t>(vertexBytes + 2);
                    vertex.Z = ReadLe<uint16_t>(vertexBytes + 4);
                    vertexBytes += RecordSizes[Vertices];
                }
                for (auto& triangle : mesh.Triangles)
                {
                    for (size_t edge = 0; edge < 3; ++edge)
                    {
                        triangle.Vertices[edge] = ReadLe<uint16_t>(triangleBytes + 2 * edge);
                        triangle.Neighbors[edge] = ReadLe<uint32_t>(triangleBytes + 8 + 4 * edge);
                    }
                    triangle.Surface = ReadLe<uint16_t>(triangleBytes + 6);
                    triangleBytes += RecordSizes[Triangles];
                }
                for (auto& node : mesh.Nodes)
                {
                    for (size_t axis = 0; axis < 3; ++axis)
                    {
                        node.Min[axis] = ReadLe<uint16_t>(nodeBytes + 2 * axis);
                        node.Max[axis] = ReadLe<uint16_t>(nodeBytes + 6 + 2 * axis);
                    }
                    node.Data = ReadLe<uint32_t>(nodeBytes + 12);
                    nodeBytes += RecordSizes[Nodes];
                }
                const auto status = Math::ValidateTriangleMesh(mesh);
                if (status != Math::TriangleMeshStatus::Success)
                {
                    return MeshParseStatus(status);
                }
            }
            return ParseStatus::Success;
        }

        ParseStatus ReadName(Container::Span<const uint8_t> table, const uint8_t* reference,
                             Container::String& name, uint64_t* nextOffset)
        {
            const auto offset = ReadLe<uint32_t>(reference);
            const auto length = ReadLe<uint32_t>(reference + 4);
            if (length > MaxJointNameBytes || (length == 0 && offset != 0) ||
                offset > table.size() || length > table.size() - offset)
            {
                return ParseStatus::StringOutOfRange;
            }
            if (length != 0)
            {
                if (nextOffset)
                {
                    if (offset != *nextOffset)
                    {
                        return ParseStatus::StringOutOfRange;
                    }
                    *nextOffset += length;
                }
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

        bool MeasureName(const Container::String& name, uint64_t& stringSize) noexcept
        {
            if (name.size() > MaxJointNameBytes)
            {
                return false;
            }
            const auto measured = MeasureSkeletalNameEncoding<NameChar>(
                Utf8NameCodecVersion, {name.data(), name.size()});
            if (!measured.Succeeded() || measured.ByteCount > MaxJointNameBytes)
            {
                return false;
            }
            stringSize += measured.ByteCount;
            return true;
        }

        bool WriteName(const Container::String& name, uint8_t* reference, Container::Span<uint8_t> table, size_t& cursor)
        {
            if (name.empty())
            {
                return true;
            }
            const auto written = EncodeSkeletalWireName<NameChar>(
                Utf8NameCodecVersion, {name.data(), name.size()}, table.subspan(cursor));
            if (!written.Succeeded())
            {
                return false;
            }
            WriteLe(reference, static_cast<uint32_t>(cursor));
            WriteLe(reference + 4, static_cast<uint32_t>(written.ByteCount));
            cursor += written.ByteCount;
            return true;
        }

        Container::FixedArray<uint64_t, TableCount> MeshRecordCounts(const Math::TriangleMesh& mesh)
        {
            return {1, mesh.Chunks.size(), mesh.SurfaceNames.size(), mesh.Vertices.size(),
                    mesh.Triangles.size(), mesh.Nodes.size()};
        }

        bool CountMeshTables(const CookedCollisionData& data, MeshLayout& layout)
        {
            for (const auto& mesh : data.TriangleMeshes)
            {
                const auto counts = MeshRecordCounts(mesh);
                for (size_t i = 0; i < TableCount; ++i)
                {
                    if (counts[i] > UINT32_MAX - layout.Counts[i])
                    {
                        return false;
                    }
                    layout.Counts[i] += counts[i];
                }
            }
            return true;
        }

        void WriteMeshes(uint8_t* file, const MeshLayout& layout, const CookedCollisionData& data)
        {
            uint8_t* header = file + layout.HeaderOffset;
            WriteLe(header, TriangleMeshHeaderSize);
            for (size_t i = 0; i < TableCount; ++i)
            {
                WriteLe(header + 4 + 4 * i, static_cast<uint32_t>(layout.Counts[i]));
                WriteLe(header + 28 + 4 * i, RecordSizes[i]);
            }

            uint8_t* record = file + layout.Offsets[Meshes];
            uint8_t* chunkBytes = file + layout.Offsets[Chunks];
            uint8_t* vertexBytes = file + layout.Offsets[Vertices];
            uint8_t* triangleBytes = file + layout.Offsets[Triangles];
            uint8_t* nodeBytes = file + layout.Offsets[Nodes];
            for (const auto& mesh : data.TriangleMeshes)
            {
                WriteVector3(record, mesh.Origin);
                WriteLe(record + 12, mesh.Step);
                const auto counts = MeshRecordCounts(mesh);
                for (size_t i = Chunks; i < TableCount; ++i)
                {
                    WriteLe(record + 16 + 4 * (i - Chunks), static_cast<uint32_t>(counts[i]));
                }
                record += RecordSizes[Meshes];
                for (const auto& chunk : mesh.Chunks)
                {
                    for (size_t axis = 0; axis < 3; ++axis)
                    {
                        WriteLe(chunkBytes + 4 * axis, chunk.GridMin[axis]);
                    }
                    WriteLe(chunkBytes + 12, chunk.VertexFirst);
                    WriteLe(chunkBytes + 16, chunk.VertexCount);
                    WriteLe(chunkBytes + 20, chunk.TriangleFirst);
                    WriteLe(chunkBytes + 24, chunk.TriangleCount);
                    WriteLe(chunkBytes + 28, chunk.NodeFirst);
                    WriteLe(chunkBytes + 32, chunk.NodeCount);
                    chunkBytes += RecordSizes[Chunks];
                }
                for (const auto& vertex : mesh.Vertices)
                {
                    WriteLe(vertexBytes, vertex.X);
                    WriteLe(vertexBytes + 2, vertex.Y);
                    WriteLe(vertexBytes + 4, vertex.Z);
                    vertexBytes += RecordSizes[Vertices];
                }
                for (const auto& triangle : mesh.Triangles)
                {
                    for (size_t edge = 0; edge < 3; ++edge)
                    {
                        WriteLe(triangleBytes + 2 * edge, triangle.Vertices[edge]);
                        WriteLe(triangleBytes + 8 + 4 * edge, triangle.Neighbors[edge]);
                    }
                    WriteLe(triangleBytes + 6, triangle.Surface);
                    triangleBytes += RecordSizes[Triangles];
                }
                for (const auto& node : mesh.Nodes)
                {
                    for (size_t axis = 0; axis < 3; ++axis)
                    {
                        WriteLe(nodeBytes + 2 * axis, node.Min[axis]);
                        WriteLe(nodeBytes + 6 + 2 * axis, node.Max[axis]);
                    }
                    WriteLe(nodeBytes + 12, node.Data);
                    nodeBytes += RecordSizes[Nodes];
                }
            }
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
            case ParseStatus::TriangleMeshJointNotAllowed:
            case ParseStatus::TriangleMeshReferenceMismatch: return WriteStatus::InvalidTriangleMesh;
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
        const auto flags = ReadLe<uint32_t>(file + H::Flags);
        if ((flags & ~TriangleMeshFlag) != 0)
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
        const bool bHasMeshes = (flags & TriangleMeshFlag) != 0;
        const SectionLayout layout(shapeCount, vertexCount, planeCount, stringSize);
        if (ReadLe<uint64_t>(file + H::ShapeTableOffset) != HeaderSize ||
            ReadLe<uint64_t>(file + H::ConvexVertexOffset) != layout.VertexOffset ||
            ReadLe<uint64_t>(file + H::ConvexPlaneOffset) != layout.PlaneOffset ||
            ReadLe<uint64_t>(file + H::StringTableOffset) != layout.StringOffset ||
            (!bHasMeshes && layout.StringEnd != bytes.size()))
        {
            return {ParseStatus::TableLayoutMismatch};
        }
        MeshLayout meshes;
        if (bHasMeshes && !ReadMeshLayout(bytes, layout.StringEnd, meshes))
        {
            return {ParseStatus::TriangleMeshSizeMismatch};
        }
        if (ReadLe<uint32_t>(file + H::Reserved0) != 0 ||
            !IsZeroFilled(file + layout.ShapeEnd, file + layout.VertexOffset) ||
            !IsZeroFilled(file + layout.VertexEnd, file + layout.PlaneOffset) ||
            !IsZeroFilled(file + layout.PlaneEnd, file + layout.StringOffset) ||
            (bHasMeshes && !HasZeroMeshPadding(file, layout.StringEnd, meshes)))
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
            shape.Kind = static_cast<ShapeKind>(record[R::Kind]);
            const bool bMeshShape = bHasMeshes && shape.Kind == ShapeKind::TriangleMesh;
            if (!IsZeroFilled(record + R::Reserved0, record + R::JointNameOffset) ||
                (!bMeshShape && ReadLe<uint32_t>(record + R::Reserved1) != 0))
            {
                return {ParseStatus::ReservedFieldNonZero};
            }
            if (bMeshShape)
            {
                shape.TriangleMeshIndex = ReadLe<uint32_t>(record + R::TriangleMeshIndex);
            }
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
        const auto geometryStatus = ValidateGeometry(collision, meshes.Counts[Meshes], file + HeaderSize);
        if (geometryStatus != ParseStatus::Success)
        {
            return {geometryStatus};
        }

        if (bHasMeshes)
        {
            const auto status = ReadMeshes(file, meshes, collision);
            if (status != ParseStatus::Success)
            {
                return {status};
            }
        }

        // 区画がなければ、関節名の重なりや未使用の文字を許す従来の規則を使う。
        const Container::Span<const uint8_t> stringTable(file + layout.StringOffset, stringSize);
        uint64_t nextOffset = 0;
        record = file + HeaderSize;
        for (auto& shape : collision.Shapes)
        {
            const auto status = ReadName(stringTable, record + R::JointNameOffset, shape.JointName,
                                         bHasMeshes ? &nextOffset : nullptr);
            if (status != ParseStatus::Success)
            {
                return {status};
            }
            record += ShapeRecordSize;
        }
        if (bHasMeshes)
        {
            const uint8_t* surface = file + meshes.Offsets[Surfaces];
            for (auto& mesh : collision.TriangleMeshes)
            {
                for (auto& name : mesh.SurfaceNames)
                {
                    const auto status = ReadName(stringTable, surface, name, &nextOffset);
                    if (status != ParseStatus::Success)
                    {
                        return {status};
                    }
                    surface += RecordSizes[Surfaces];
                }
            }
            if (nextOffset != stringSize)
            {
                return {ParseStatus::StringOutOfRange};
            }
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
        MeshLayout meshes;
        if (data.TriangleMeshes.size() > UINT32_MAX || !CountMeshTables(data, meshes))
        {
            return WriteStatus::IntegerOverflow;
        }
        const auto geometryStatus = ValidateGeometry(data, meshes.Counts[Meshes]);
        if (geometryStatus != ParseStatus::Success)
        {
            return GeometryWriteStatus(geometryStatus);
        }

        for (const auto& mesh : data.TriangleMeshes)
        {
            if (Math::ValidateTriangleMesh(mesh) != Math::TriangleMeshStatus::Success)
            {
                return WriteStatus::InvalidTriangleMesh;
            }
        }

        uint64_t stringSize = 0;
        for (const auto& shape : data.Shapes)
        {
            if (!MeasureName(shape.JointName, stringSize))
            {
                return WriteStatus::InvalidString;
            }
        }
        for (const auto& mesh : data.TriangleMeshes)
        {
            for (const auto& name : mesh.SurfaceNames)
            {
                if (!MeasureName(name, stringSize))
                {
                    return WriteStatus::InvalidString;
                }
            }
        }

        const auto shapeCount = static_cast<uint32_t>(data.Shapes.size());
        const auto vertexCount = static_cast<uint32_t>(data.ConvexVertices.size());
        const auto planeCount = static_cast<uint32_t>(data.ConvexPlanes.size());
        if (stringSize > UINT32_MAX)
        {
            return WriteStatus::IntegerOverflow;
        }
        const SectionLayout layout(shapeCount, vertexCount, planeCount, static_cast<uint32_t>(stringSize));
        const bool bHasMeshes = !data.TriangleMeshes.empty();
        uint64_t fileSize = layout.StringEnd;
        if (bHasMeshes)
        {
            meshes.PlaceTables(layout.StringEnd);
            fileSize = meshes.FileSize;
        }
        if (fileSize > outBytes.max_size())
        {
            return WriteStatus::IntegerOverflow;
        }

        // 予約欄と区画の間の詰め物は初期値のゼロを使う。
        Container::VariableArray<uint8_t> serialized(static_cast<size_t>(fileSize), uint8_t{0});
        uint8_t* file = serialized.data();
        std::memcpy(file + H::Magic, Magic, MagicSize);
        WriteLe(file + H::HeaderSize, HeaderSize);
        WriteLe(file + H::VersionMajor, VersionMajor);
        WriteLe(file + H::VersionMinor, VersionMinor);
        WriteLe(file + H::EndianMarker, EndianMarker);
        if (bHasMeshes)
        {
            WriteLe(file + H::Flags, TriangleMeshFlag);
        }
        WriteLe(file + H::FileSize, fileSize);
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
        const Container::Span<uint8_t> stringTable(file + layout.StringOffset, static_cast<size_t>(stringSize));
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

            if (shape.Kind == ShapeKind::TriangleMesh)
            {
                WriteLe(record + R::TriangleMeshIndex, shape.TriangleMeshIndex);
            }
            if (!WriteName(shape.JointName, record + R::JointNameOffset, stringTable, stringCursor))
            {
                return WriteStatus::InvalidString;
            }
            record += ShapeRecordSize;
        }

        if (bHasMeshes)
        {
            WriteMeshes(file, meshes, data);
            uint8_t* surface = file + meshes.Offsets[Surfaces];
            for (const auto& mesh : data.TriangleMeshes)
            {
                for (const auto& name : mesh.SurfaceNames)
                {
                    if (!WriteName(name, surface, stringTable, stringCursor))
                    {
                        return WriteStatus::InvalidString;
                    }
                    surface += RecordSizes[Surfaces];
                }
            }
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
        case ParseStatus::TriangleMeshSizeMismatch: return "TriangleMeshSizeMismatch";
        case ParseStatus::TriangleMeshReferenceMismatch: return "TriangleMeshReferenceMismatch";
        case ParseStatus::TriangleMeshJointNotAllowed: return "TriangleMeshJointNotAllowed";
        case ParseStatus::TriangleMeshCountOutOfRange: return "TriangleMeshCountOutOfRange";
        case ParseStatus::TriangleMeshChunkRangeMismatch: return "TriangleMeshChunkRangeMismatch";
        case ParseStatus::TriangleMeshInvalidQuantization: return "TriangleMeshInvalidQuantization";
        case ParseStatus::TriangleMeshVertexIndexOutOfRange: return "TriangleMeshVertexIndexOutOfRange";
        case ParseStatus::TriangleMeshSurfaceIndexOutOfRange: return "TriangleMeshSurfaceIndexOutOfRange";
        case ParseStatus::TriangleMeshNeighborIndexOutOfRange: return "TriangleMeshNeighborIndexOutOfRange";
        case ParseStatus::TriangleMeshDegenerateTriangle: return "TriangleMeshDegenerateTriangle";
        case ParseStatus::TriangleMeshNeighborMismatch: return "TriangleMeshNeighborMismatch";
        case ParseStatus::TriangleMeshInvalidNodeData: return "TriangleMeshInvalidNodeData";
        case ParseStatus::TriangleMeshNodeIndexOutOfRange: return "TriangleMeshNodeIndexOutOfRange";
        case ParseStatus::TriangleMeshTreeCycle: return "TriangleMeshTreeCycle";
        case ParseStatus::TriangleMeshTreeTooDeep: return "TriangleMeshTreeTooDeep";
        case ParseStatus::TriangleMeshTreeCoverageMismatch: return "TriangleMeshTreeCoverageMismatch";
        case ParseStatus::TriangleMeshTreeBoundsMismatch: return "TriangleMeshTreeBoundsMismatch";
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
        case WriteStatus::InvalidTriangleMesh: return "InvalidTriangleMesh";
        }
        return "Unknown";
    }
} // NorvesLib::Core::Asset
