#include "MeshCooker.h"
#include "ClipOptimizeCliOptions.h"
#include "SkeletalBvhCook.h"
#include "MeshMaterialV1Plan.h"
#include "MaterialImport.h"
#include "TextureCooker.h"
#include "Resource/GltfNativePath.h"
#include "ModelInspection.h"

#include "Asset/AssetFileReader.h"
#include "Asset/AssetPackageFormat.h"
#include "Asset/CookedMeshFormat.h"
#include "Asset/CookedSkeletalFormat.h"
#include "Asset/CookedSkeletalNameCodec.h"
#include "Container/FixedArray.h"
#include "CookMeshDag.h"
#include "Rendering/MegaGeometry/MeshClusterizer.h"
#include "Rendering/MegaGeometry/ProceduralMegaSphere.h"
#include "Rendering/MegaGeometry/StartupBigSphereSpec.h"
#include "Rendering/Terrain/TerrainHeightField.h"
#include "Resource/GltfBufferFile.h"
#include "Resource/GltfBufferJson.h"
#include "Resource/GltfDocumentProfile.h"
#include "Resource/GltfImageSource.h"
#include "Resource/GltfNodeTransform.h"
#include "Resource/ImportSettingsFile.h"
#include "Resource/ImportSettingsHash.h"
#include "Resource/ImportTransform.h"
#include "Resource/SkeletalGltfDecode.h"
#include "Resource/SkeletalImportPolicy.h"
#include "Resource/SkeletalInfluenceAttributes.h"
#include "Resource/SkeletalLimits.h"
#include "Resource/SkeletalSubmeshBounds.h"
#include "Resource/SkeletalSubmeshLayout.h"
#include "Resource/VertexTangentGeneration.h"
#include "Text/JsonDocument.h"
#include "Sha256Digest.h"
#include "Asset/CookedTerrainFormat.h"
#include "TerrainCliffDetail.h"
#include "TerrainSpec.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <type_traits>
#include <utility>

#include "stb_image.h"

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using NorvesLib::Core::JsonDocument;
        using NorvesLib::Core::JsonValue;
        using NorvesLib::Core::Asset::AssetBlob;
        using NorvesLib::Core::Asset::ComputeCookedMeshPayloadHash;
        using NorvesLib::Core::Asset::ParseCookedMesh;
        using NorvesLib::Core::Container::AnsiString;
        using NorvesLib::Core::Container::AnsiStringView;
        using NorvesLib::Core::Container::FixedArray;
        using NorvesLib::Core::Container::String;
        using NorvesLib::Core::Container::VariableArray;
        using NorvesLib::Core::Rendering::MegaGeometry::MeshCluster;
        using NorvesLib::Core::Rendering::MegaGeometry::MeshClusterizer;
        namespace Gltf = NorvesLib::Core::Gltf;
        namespace AssetImport = NorvesLib::Core::AssetImport;
        namespace ClusterRecordOffset = NorvesLib::Core::Asset::CookedMeshFormatV0::ClusterRecordOffset;
        namespace Format = NorvesLib::Core::Asset::CookedMeshFormatV0;
        namespace HeaderOffset = NorvesLib::Core::Asset::CookedMeshFormatV0::HeaderOffset;
        namespace MaterialRecordOffset = NorvesLib::Core::Asset::CookedMeshFormatV0::MaterialRecordOffset;
        namespace StringRefRecordOffset = NorvesLib::Core::Asset::CookedMeshFormatV0::StringRefRecordOffset;
        namespace SubmeshRecordOffset = NorvesLib::Core::Asset::CookedMeshFormatV0::SubmeshRecordOffset;
        namespace VertexRecordOffset = NorvesLib::Core::Asset::CookedMeshFormatV0::VertexRecordOffset;

        constexpr auto UnsupportedFbxSourceReason =
            u8"unsupported_source_format: fbx（FBX は直接取り込まない。Blender で glTF/GLB に書き出してから渡す）";

        constexpr uint32_t GltfFloatComponent = 5126;
        constexpr uint32_t GltfUInt8Component = 5121;
        constexpr uint32_t GltfUInt16Component = 5123;
        constexpr uint32_t GltfUInt32Component = 5125;
        constexpr uint32_t GltfTrianglesMode = 4;
        constexpr uint64_t MaxExactJsonInteger = 9007199254740991ull;
        constexpr size_t GltfVertexAttributeAlignment = 4;
        constexpr size_t GltfMinimumByteStride = 4;
        constexpr size_t GltfMaximumByteStride = 252;
        constexpr AnsiStringView SupportedMeshFormat = "nvmesh.v0.mesh3d.pnt.u32.clustered";
        constexpr AnsiStringView SupportedMeshFormatV1 = "nvmesh.v1.mesh3d.pnt.u32.clustered";
        // LOD の階層(クラスタの DAG)を焼く NVMESH v1。v0
        // の形式名を指定した従来のクックは変わらない。
        constexpr AnsiStringView SupportedMeshFormatLodGraph = "nvmesh.v1.mesh3d.pnt.u32.lodgraph";
        constexpr AnsiStringView SupportedSkeletalFormat = "nvskel.v0.skinned.pnujiw.u32";
        constexpr float kTerrainNvtrnTextureTileMeters = 4.0f;
        constexpr uint32_t kTerrainNvtrnTileVersion = 1;

        using MeshByteArray = NorvesLib::Core::Container::VariableArray<uint8_t>;

        // NVMESH v0 accepts strided vertex attributes but requires tightly packed index data,
        // so the layout rules differ per accessor usage.
        enum class AccessorUsage : uint8_t
        {
            VertexAttribute,
            Index,
        };

        using MeshVertexPnt = TerrainNvtrnTileVertex;

        static_assert(sizeof(MeshVertexPnt) == Format::VertexRecordSize);

        struct AccessorInfo
        {
            uint32_t BufferView = 0;
            size_t ByteOffset = 0;
            uint32_t ComponentType = 0;
            uint32_t Count = 0;
            AnsiString Type;
            bool bNormalized = false;
        };

        struct BufferViewInfo
        {
            uint32_t Buffer = 0;
            size_t ByteOffset = 0;
            size_t ByteLength = 0;
            size_t ByteStride = 0;
            bool bHasByteStride = false;
        };

        struct PrimitiveInfo
        {
            uint32_t PositionAccessor = 0;
            uint32_t NormalAccessor = 0;
            uint32_t TexCoordAccessor = 0;
            uint32_t IndexAccessor = 0;
            uint32_t MaterialIndex = 0;
            bool bHasMaterial = false;
            uint32_t TangentAccessor = 0;
            bool bHasTangent = false;
            uint32_t ColorAccessor = 0;
            bool bHasColor = false;
            uint32_t TexCoord1Accessor = 0;
            bool bHasTexCoord1 = false;
        };

        struct AccessorLayout
        {
            const uint8_t* pData = nullptr;
            size_t Stride = 0;
        };

        struct MaterialReferences
        {
            AnsiString Albedo;
            AnsiString Normal;
            AnsiString Arm;
        };

        struct StringRefWire
        {
            uint64_t Offset = 0;
            uint32_t Length = 0;
        };

        struct BoundsSphere
        {
            float CenterX = 0.0f;
            float CenterY = 0.0f;
            float CenterZ = 0.0f;
            float Radius = 0.0f;
        };

        bool CheckedAdd(size_t lhs, size_t rhs, size_t& outValue)
        {
            if (lhs > std::numeric_limits<size_t>::max() - rhs)
            {
                return false;
            }

            outValue = lhs + rhs;
            return true;
        }

        bool CheckedMultiply(size_t lhs, size_t rhs, size_t& outValue)
        {
            if (lhs != 0 && rhs > std::numeric_limits<size_t>::max() / lhs)
            {
                return false;
            }

            outValue = lhs * rhs;
            return true;
        }

        bool AlignUp(size_t value, size_t alignment, size_t& outValue)
        {
            if (alignment == 0)
            {
                return false;
            }

            size_t withPadding = 0;
            if (!CheckedAdd(value, alignment - 1, withPadding))
            {
                return false;
            }

            outValue = withPadding & ~(alignment - 1);
            return true;
        }

        void WriteLe16(MeshByteArray& bytes, size_t offset, uint16_t value)
        {
            bytes[offset + 0] = static_cast<uint8_t>(value & 0xffu);
            bytes[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xffu);
        }

        void WriteLe32(MeshByteArray& bytes, size_t offset, uint32_t value)
        {
            bytes[offset + 0] = static_cast<uint8_t>(value & 0xffu);
            bytes[offset + 1] = static_cast<uint8_t>((value >> 8) & 0xffu);
            bytes[offset + 2] = static_cast<uint8_t>((value >> 16) & 0xffu);
            bytes[offset + 3] = static_cast<uint8_t>((value >> 24) & 0xffu);
        }

        void WriteLe64(MeshByteArray& bytes, size_t offset, uint64_t value)
        {
            WriteLe32(bytes, offset, static_cast<uint32_t>(value & 0xffffffffull));
            WriteLe32(bytes, offset + 4, static_cast<uint32_t>((value >> 32) & 0xffffffffull));
        }

        void WriteFloat32(MeshByteArray& bytes, size_t offset, float value)
        {
            WriteLe32(bytes, offset, std::bit_cast<uint32_t>(value));
        }

        uint64_t Fnv1a64Update(uint64_t hash, const uint8_t* pData, size_t size)
        {
            for (size_t index = 0; index < size; ++index)
            {
                hash ^= static_cast<uint64_t>(pData[index]);
                hash *= Format::Fnv1a64Prime;
            }
            return hash;
        }

        uint64_t Fnv1a64UpdateLe64(uint64_t hash, uint64_t value)
        {
            uint8_t bytes[sizeof(uint64_t)] = {};
            for (size_t index = 0; index < sizeof(uint64_t); ++index)
            {
                bytes[index] = static_cast<uint8_t>((value >> (index * 8)) & 0xffull);
            }
            return Fnv1a64Update(hash, bytes, sizeof(bytes));
        }

        uint64_t AppendMeshV0ImagePolicyHash(uint64_t hash, const AssetImport::ImportSettingsFileOptions* importOptions)
        {
            if (!importOptions || !importOptions->bReferenceExternalModelImages)
            {
                return hash;
            }
            constexpr char tag[] = "NorvesLib.NVMESH.v0.externalImages=reference";
            return Fnv1a64Update(hash, reinterpret_cast<const uint8_t*>(tag), sizeof(tag));
        }

        uint64_t AppendClipOptimizeHash(uint64_t hash, const ClipOptimizeCookOptions& options)
        {
            constexpr char tag[] = "norves.clip-optimize.v1";
            hash = Fnv1a64Update(hash, reinterpret_cast<const uint8_t*>(tag), sizeof(tag));
            hash = Fnv1a64UpdateLe64(hash, std::bit_cast<uint64_t>(options.Settings.MaxVertexErrorMeters));
            hash = Fnv1a64UpdateLe64(hash, std::bit_cast<uint64_t>(options.Settings.MaxJointErrorMeters));
            return Fnv1a64UpdateLe64(hash, std::bit_cast<uint64_t>(options.Settings.MaxRotationErrorDegrees));
        }

        // 埋込みbufferは元sourceに含まれる。外部bufferは余剰を含む全量をJSON順で加える。
        uint64_t ComputeGltfSourceHash(const uint8_t* sourceBytes, size_t sourceSize,
                                       const Gltf::BufferSet& buffers)
        {
            uint64_t hash = Format::Fnv1a64OffsetBasis;
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(sourceSize));
            hash = Fnv1a64Update(hash, sourceBytes, sourceSize);
            for (size_t index = 0; index < buffers.GetCount(); ++index)
            {
                if (buffers.GetSourceKind(index) == Gltf::BufferStorageKind::ExternalFile)
                {
                    const auto bytes = buffers.GetSourceBytes(index);
                    hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(bytes.size()));
                    hash = Fnv1a64Update(hash, bytes.data(), bytes.size());
                }
            }
            return hash;
        }

        float ReadFloat32(const uint8_t* pData)
        {
            const uint32_t bits = static_cast<uint32_t>(pData[0]) | (static_cast<uint32_t>(pData[1]) << 8) |
                                  (static_cast<uint32_t>(pData[2]) << 16) | (static_cast<uint32_t>(pData[3]) << 24);
            return std::bit_cast<float>(bits);
        }

        uint16_t ReadUInt16(const uint8_t* pData)
        {
            return static_cast<uint16_t>(pData[0]) | static_cast<uint16_t>(static_cast<uint16_t>(pData[1]) << 8);
        }

        uint32_t ReadUInt32(const uint8_t* pData)
        {
            return static_cast<uint32_t>(pData[0]) | (static_cast<uint32_t>(pData[1]) << 8) |
                   (static_cast<uint32_t>(pData[2]) << 16) | (static_cast<uint32_t>(pData[3]) << 24);
        }


        template <typename T>
        AnsiString FormatInteger(T value)
        {
            char text[32] = {};
            const auto conversion = std::to_chars(text, text + sizeof(text), value);
            if (conversion.ec != std::errc())
            {
                return "?";
            }
            return AnsiString(AnsiStringView(text, static_cast<size_t>(conversion.ptr - text)));
        }

        bool TryReadUnsigned(const JsonValue& value, uint64_t maximum, uint64_t& outValue)
        {
            if (!value.IsNumber())
            {
                return false;
            }

            const double number = value.AsNumber(-1.0);
            const double exactMaximum = static_cast<double>(std::min(maximum, MaxExactJsonInteger));
            if (!std::isfinite(number) || number < 0.0 || number > exactMaximum || std::floor(number) != number)
            {
                return false;
            }

            const uint64_t converted = static_cast<uint64_t>(number);
            if (static_cast<double>(converted) != number)
            {
                return false;
            }

            outValue = converted;
            return true;
        }

        bool TryReadRequiredUInt32(const JsonValue& object, const char* name, uint32_t& outValue)
        {
            uint64_t value = 0;
            if (!object.IsObject() || !TryReadUnsigned(object.FindMember(name), UINT32_MAX, value))
            {
                return false;
            }

            outValue = static_cast<uint32_t>(value);
            return true;
        }

        bool TryReadOptionalUInt32(const JsonValue& object, const char* name, uint32_t defaultValue, uint32_t& outValue,
                                   bool* pOutPresent = nullptr)
        {
            const JsonValue value = object.FindMember(name);
            if (!value.IsValid())
            {
                outValue = defaultValue;
                if (pOutPresent != nullptr)
                {
                    *pOutPresent = false;
                }
                return true;
            }

            if (pOutPresent != nullptr)
            {
                *pOutPresent = true;
            }
            return TryReadRequiredUInt32(object, name, outValue);
        }

        bool TryReadRequiredSize(const JsonValue& object, const char* name, size_t& outValue)
        {
            uint64_t value = 0;
            if (!object.IsObject() ||
                !TryReadUnsigned(object.FindMember(name), static_cast<uint64_t>(std::numeric_limits<size_t>::max()), value))
            {
                return false;
            }

            outValue = static_cast<size_t>(value);
            return true;
        }

        bool TryReadOptionalSize(const JsonValue& object, const char* name, size_t defaultValue, size_t& outValue,
                                 bool* pOutPresent = nullptr)
        {
            const JsonValue value = object.FindMember(name);
            if (!value.IsValid())
            {
                outValue = defaultValue;
                if (pOutPresent != nullptr)
                {
                    *pOutPresent = false;
                }
                return true;
            }

            if (pOutPresent != nullptr)
            {
                *pOutPresent = true;
            }
            return TryReadRequiredSize(object, name, outValue);
        }

        bool TryConvertAsciiString(const JsonValue& value, AnsiString& outValue)
        {
            if (!value.IsString())
            {
                return false;
            }

            outValue.clear();
            const auto& source = value.AsString();
            outValue.reserve(source.size());
            for (const auto character : source)
            {
                const uint32_t codePoint = static_cast<uint32_t>(character);
                if (codePoint > 0x7fu)
                {
                    return false;
                }
                outValue.push_back(static_cast<char>(codePoint));
            }
            return true;
        }

        bool IsPrintableAscii(char value)
        {
            const unsigned char byte = static_cast<unsigned char>(value);
            return byte >= 0x20u && byte <= 0x7eu;
        }

        bool StartsWithDataUri(AnsiStringView value)
        {
            if (value.size() < 5)
            {
                return false;
            }

            return (value[0] == 'd' || value[0] == 'D') && (value[1] == 'a' || value[1] == 'A') &&
                   (value[2] == 't' || value[2] == 'T') && (value[3] == 'a' || value[3] == 'A') && value[4] == ':';
        }

        bool ValidateRelativePath(AnsiStringView value, const char* label, AnsiString& error)
        {
            if (value.empty())
            {
                error = AnsiString(label) + " must not be empty";
                return false;
            }

            if (StartsWithDataUri(value))
            {
                error = AnsiString(label) + " data URI is not supported";
                return false;
            }

            if (value.front() == '/' || value.find('\\') != AnsiStringView::npos || value.find(':') != AnsiStringView::npos)
            {
                error = AnsiString(label) + " must be a normalized relative path using / separators";
                return false;
            }

            size_t segmentStart = 0;
            while (segmentStart <= value.size())
            {
                const size_t separator = value.find('/', segmentStart);
                const size_t segmentEnd = separator == AnsiStringView::npos ? value.size() : separator;
                const AnsiStringView segment = value.substr(segmentStart, segmentEnd - segmentStart);
                if (segment.empty() || segment == AnsiStringView(".") || segment == AnsiStringView(".."))
                {
                    error = AnsiString(label) + " must not contain empty, . or .. path segments";
                    return false;
                }

                for (const char character : segment)
                {
                    if (!IsPrintableAscii(character))
                    {
                        error = AnsiString(label) + " must contain printable ASCII only";
                        return false;
                    }
                }

                if (separator == AnsiStringView::npos)
                {
                    break;
                }
                segmentStart = separator + 1;
            }

            const std::filesystem::path path(value.begin(), value.end());
            const AnsiString normalizedPath(path.lexically_normal().generic_string().c_str());
            if (path.is_absolute() || path.has_root_name() || path.has_root_directory() ||
                AnsiStringView(normalizedPath) != value)
            {
                error = AnsiString(label) + " must be a normalized relative path";
                return false;
            }

            return true;
        }

        bool ParseAccessors(const JsonValue& root, VariableArray<AccessorInfo>& outAccessors, AnsiString& error)
        {
            const JsonValue accessors = root.FindMember("accessors");
            if (!accessors.IsArray())
            {
                error = "glTF accessors must be an array";
                return false;
            }

            outAccessors.clear();
            outAccessors.reserve(accessors.GetArraySize());
            for (size_t index = 0; index < accessors.GetArraySize(); ++index)
            {
                const JsonValue value = accessors.GetArrayElement(index);
                AccessorInfo accessor;
                if (!value.IsObject() || value.HasMember("sparse") ||
                    !TryReadRequiredUInt32(value, "bufferView", accessor.BufferView) ||
                    !TryReadOptionalSize(value, "byteOffset", 0, accessor.ByteOffset) ||
                    !TryReadRequiredUInt32(value, "componentType", accessor.ComponentType) ||
                    !TryReadRequiredUInt32(value, "count", accessor.Count) ||
                    !TryConvertAsciiString(value.FindMember("type"), accessor.Type))
                {
                    error = AnsiString("invalid or sparse glTF accessor at index ") + FormatInteger(index);
                    return false;
                }

                const JsonValue normalized = value.FindMember("normalized");
                if (normalized.IsValid())
                {
                    if (!normalized.IsBoolean())
                    {
                        error = AnsiString("glTF の accessor ") + FormatInteger(index) + " の normalized が真偽値ではない";
                        return false;
                    }
                    accessor.bNormalized = normalized.AsBool();
                }
                outAccessors.push_back(std::move(accessor));
            }
            return true;
        }

        bool ParseBufferViews(const JsonValue& root, VariableArray<BufferViewInfo>& outBufferViews, AnsiString& error)
        {
            const JsonValue bufferViews = root.FindMember("bufferViews");
            if (!bufferViews.IsArray())
            {
                error = "glTF bufferViews must be an array";
                return false;
            }

            outBufferViews.clear();
            outBufferViews.reserve(bufferViews.GetArraySize());
            for (size_t index = 0; index < bufferViews.GetArraySize(); ++index)
            {
                const JsonValue value = bufferViews.GetArrayElement(index);
                BufferViewInfo bufferView;
                if (!value.IsObject() || !TryReadRequiredUInt32(value, "buffer", bufferView.Buffer) ||
                    !TryReadOptionalSize(value, "byteOffset", 0, bufferView.ByteOffset) ||
                    !TryReadRequiredSize(value, "byteLength", bufferView.ByteLength) ||
                    !TryReadOptionalSize(value, "byteStride", 0, bufferView.ByteStride, &bufferView.bHasByteStride))
                {
                    error = AnsiString("invalid glTF bufferView at index ") + FormatInteger(index);
                    return false;
                }
                outBufferViews.push_back(bufferView);
            }
            return true;
        }

        bool ParsePrimitive(const JsonValue& root, PrimitiveInfo& outPrimitive, AnsiString& error,
                            size_t primitiveIndex = 0, bool bMultiple = false)
        {
            const JsonValue meshes = root.FindMember("meshes");
            if (!meshes.IsArray() || meshes.GetArraySize() != 1)
            {
                error = "NVMESH v0 requires exactly one glTF mesh";
                return false;
            }

            const JsonValue mesh = meshes.GetArrayElement(0);
            const JsonValue primitives = mesh.FindMember("primitives");
            if (!mesh.IsObject() || !primitives.IsArray() || primitives.GetArraySize() == 0 ||
                primitives.GetArraySize() > UINT32_MAX || primitiveIndex >= primitives.GetArraySize() ||
                (!bMultiple && primitives.GetArraySize() != 1))
            {
                error = "NVMESH v0 requires exactly one glTF primitive";
                if (!bMultiple && primitives.IsArray() && primitives.GetArraySize() > 1)
                {
                    error += ": materials=";
                    const JsonValue materials = root.FindMember("materials");
                    for (size_t index = 0; index < primitives.GetArraySize(); ++index)
                    {
                        if (index != 0)
                        {
                            error += ",";
                        }
                        uint32_t materialIndex = 0;
                        AnsiString materialName = "(none)";
                        if (TryReadRequiredUInt32(primitives.GetArrayElement(index), "material", materialIndex))
                        {
                            materialName = AnsiString("#") + FormatInteger(materialIndex);
                            const JsonValue name = materials.GetArrayElement(materialIndex).FindMember("name");
                            if (name.IsString() && !name.AsString().empty())
                            {
                                const String& text = name.AsString();
                                const auto measured = Core::Asset::MeasureSkeletalNameEncoding<String::value_type>(
                                    2, {text.data(), text.size()});
                                if (measured.Succeeded())
                                {
                                    VariableArray<uint8_t> encoded(measured.ByteCount);
                                    if (Core::Asset::EncodeSkeletalWireName<String::value_type>(
                                            2, {text.data(), text.size()}, {encoded.data(), encoded.size()}).Succeeded())
                                    {
                                        materialName = AnsiString(AnsiStringView(
                                            reinterpret_cast<const char*>(encoded.data()), encoded.size()));
                                    }
                                }
                            }
                        }
                        error += AnsiString("\"") + materialName + "\"";
                    }
                    error += "（材質の違う primitive は nvmesh.v1.mesh3d.pnt.u32.clustered で焼く）";
                }
                return false;
            }

            const JsonValue primitive = primitives.GetArrayElement(primitiveIndex);
            const JsonValue attributes = primitive.FindMember("attributes");
            uint32_t mode = GltfTrianglesMode;
            if (!primitive.IsObject() || !attributes.IsObject() ||
                !TryReadRequiredUInt32(attributes, "POSITION", outPrimitive.PositionAccessor) ||
                !TryReadRequiredUInt32(attributes, "NORMAL", outPrimitive.NormalAccessor) ||
                !TryReadRequiredUInt32(attributes, "TEXCOORD_0", outPrimitive.TexCoordAccessor) ||
                !TryReadRequiredUInt32(primitive, "indices", outPrimitive.IndexAccessor) ||
                !TryReadOptionalUInt32(primitive, "mode", GltfTrianglesMode, mode) || mode != GltfTrianglesMode ||
                !TryReadOptionalUInt32(primitive, "material", 0, outPrimitive.MaterialIndex, &outPrimitive.bHasMaterial))
            {
                error = "glTF primitive must be indexed TRIANGLES with POSITION, NORMAL and TEXCOORD_0";
                return false;
            }
            if (!TryReadOptionalUInt32(attributes, "TANGENT", 0, outPrimitive.TangentAccessor,
                                       &outPrimitive.bHasTangent))
            {
                error = "TANGENT の accessor 番号が不正";
                return false;
            }
            if (!TryReadOptionalUInt32(attributes, "COLOR_0", 0, outPrimitive.ColorAccessor, &outPrimitive.bHasColor))
            {
                error = "COLOR_0 の accessor 番号が不正";
                return false;
            }
            if (!TryReadOptionalUInt32(attributes, "TEXCOORD_1", 0, outPrimitive.TexCoord1Accessor,
                                       &outPrimitive.bHasTexCoord1))
            {
                error = "TEXCOORD_1 の accessor 番号が不正";
                return false;
            }
            return true;
        }

        bool ParsePrimitiveSet(const JsonValue& root, VariableArray<PrimitiveInfo>& primitives,
                               VariableArray<uint64_t>& materialKeys, AnsiString& error)
        {
            PrimitiveInfo first;
            if (!ParsePrimitive(root, first, error, 0, true))
            {
                return false;
            }
            const auto count = root.FindMember("meshes").GetArrayElement(0).FindMember("primitives").GetArraySize();
            for (size_t i = 0; i < count; ++i)
            {
                PrimitiveInfo primitive;
                if (!ParsePrimitive(root, primitive, error, i, true))
                {
                    return false;
                }
                primitives.push_back(primitive);
                materialKeys.push_back(primitive.bHasMaterial ? primitive.MaterialIndex : ImplicitMeshMaterialIndex);
            }
            std::sort(materialKeys.begin(), materialKeys.end());
            materialKeys.erase(std::unique(materialKeys.begin(), materialKeys.end()), materialKeys.end());
            return true;
        }

        bool HasMultiplePrimitives(const JsonValue& root)
        {
            const auto meshes = root.FindMember("meshes");
            return meshes.IsArray() && meshes.GetArraySize() == 1 &&
                   meshes.GetArrayElement(0).FindMember("primitives").GetArraySize() > 1;
        }

        bool ValidateRequiredExtensions(const JsonValue& root, AnsiString& error)
        {
            const auto status = Gltf::CheckRequiredExtensions(root);
            if (status != Gltf::RequiredExtensionsStatus::Success)
            {
                error = Gltf::RequiredExtensionsError(status);
                return false;
            }
            return true;
        }

        std::filesystem::path LegacyModelLocator(AnsiStringView sourcePath)
        {
            if (sourcePath.empty())
            {
                return {};
            }
            return std::filesystem::path(sourcePath.begin(), sourcePath.end());
        }

        bool ValidateNativeCookPaths(const std::filesystem::path& sourcePath,
                                     const Core::AssetImport::ImportSettingsFileOptions* importOptions,
                                     AnsiString& error)
        {
            if (!Core::Gltf::IsValidNativeSourcePath(sourcePath) ||
                (importOptions && !Core::Gltf::IsValidNativeSourcePath(importOptions->OverridePath)))
            {
                error = "model locator contains invalid Unicode or NUL";
                return false;
            }
            return true;
        }

        bool ResolveCookBuffers(const JsonValue& root, const Gltf::ContainerView& container,
                                const std::filesystem::path& sourcePath, Gltf::BufferSet& buffers, AnsiString& error,
                                uint64_t maxReadBytes = UINT64_MAX)
        {
            Gltf::BufferFileContext context{sourcePath, maxReadBytes};
            const auto outcome = Gltf::ResolveJsonBuffers(root, container, Gltf::ReadBufferFile, &context, buffers);
            if (outcome.Result == Gltf::BufferResolveResult::Success)
            {
                return true;
            }
            if (context.bLimitExceeded)
            {
                error = "外部バッファを含めた入力の合計バイト数が上限を超えます。";
                return false;
            }
            // 相対パスの診断を維持し、パーセント復号後の違反は共通処理の結果で拒否する。
            if (outcome.Result == Gltf::BufferResolveResult::InvalidUri)
            {
                AnsiString uri;
                const JsonValue descriptors = root.FindMember("buffers");
                if (outcome.BufferIndex < descriptors.GetArraySize() &&
                    TryConvertAsciiString(descriptors.GetArrayElement(outcome.BufferIndex).FindMember("uri"), uri) &&
                    !StartsWithDataUri(AnsiStringView(uri)) && !ValidateRelativePath(uri, "buffer URI", error))
                {
                    return false;
                }
                error = "invalid glTF buffer URI";
            }
            else if (outcome.Result == Gltf::BufferResolveResult::SourceTooShort)
            {
                error = "glTF buffer file is smaller than its declared byteLength";
            }
            else if (outcome.Result == Gltf::BufferResolveResult::ExternalReadFailure)
            {
                error = outcome.ReadError == Gltf::ExternalBufferReadResult::OutsideDirectory
                    ? "glTF buffer URI escapes the input directory" : "failed to read glTF buffer";
            }
            else if (outcome.Result == Gltf::BufferResolveResult::InvalidEmbeddedData ||
                     outcome.Result == Gltf::BufferResolveResult::UnsupportedDataMime)
            {
                error = "invalid glTF embedded buffer data";
            }
            else
            {
                error = "invalid glTF buffer descriptor";
            }
            return false;
        }

        bool ValidateAccessorLayout(const AccessorInfo& accessor, const VariableArray<BufferViewInfo>& bufferViews,
                                    const Gltf::BufferSet& buffers,
                                    uint32_t requiredComponentType, AnsiStringView requiredType, size_t componentCount,
                                    const char* label, AccessorUsage usage, AccessorLayout& outLayout, AnsiString& error)
        {
            if (accessor.ComponentType != requiredComponentType || AnsiStringView(accessor.Type) != requiredType)
            {
                error = AnsiString(label) + " accessor has unsupported componentType or type";
                return false;
            }

            if (accessor.BufferView >= bufferViews.size())
            {
                error = AnsiString(label) + " accessor bufferView is out of range";
                return false;
            }

            const BufferViewInfo& bufferView = bufferViews[accessor.BufferView];
            if (bufferView.Buffer >= buffers.GetCount())
            {
                error = AnsiString(label) + " bufferView buffer is out of range";
                return false;
            }

            const size_t componentSize = requiredComponentType == GltfUInt8Component
                ? 1 : (requiredComponentType == GltfUInt16Component ? 2 : 4);
            size_t elementSize = 0;
            if (!CheckedMultiply(componentSize, componentCount, elementSize))
            {
                error = AnsiString(label) + " accessor element size overflow";
                return false;
            }

            // Alignment is a property of the declared offsets alone, so it is diagnosed before any
            // range check can mask it. glTF requires accessor.byteOffset to be a multiple of the
            // component size, independently of the bufferView it is combined with.
            if (accessor.ByteOffset % componentSize != 0)
            {
                error = AnsiString(label) + " accessor byteOffset must be a multiple of the component size";
                return false;
            }

            if (usage == AccessorUsage::VertexAttribute && accessor.ByteOffset % GltfVertexAttributeAlignment != 0)
            {
                error = AnsiString(label) + " accessor byteOffset must be a multiple of 4";
                return false;
            }

            if (usage == AccessorUsage::Index && bufferView.bHasByteStride)
            {
                error = AnsiString(label) + " bufferView must not define byteStride";
                return false;
            }

            size_t stride = elementSize;
            if (bufferView.bHasByteStride)
            {
                stride = bufferView.ByteStride;
                if (stride < GltfMinimumByteStride || stride > GltfMaximumByteStride ||
                    stride % GltfVertexAttributeAlignment != 0)
                {
                    error = AnsiString(label) + " bufferView byteStride must be a multiple of 4 within 4..252";
                    return false;
                }
                if (stride < elementSize || stride % componentSize != 0)
                {
                    error = AnsiString(label) + " bufferView byteStride is invalid for the accessor element";
                    return false;
                }
            }

            size_t bufferViewEnd = 0;
            if (!CheckedAdd(bufferView.ByteOffset, bufferView.ByteLength, bufferViewEnd) ||
                bufferViewEnd > buffers.GetDeclaredByteLength(bufferView.Buffer) || bufferViewEnd > buffers.GetBytes(bufferView.Buffer).size())
            {
                error = AnsiString(label) + " bufferView range is invalid";
                return false;
            }

            size_t startOffset = 0;
            if (accessor.ByteOffset > bufferView.ByteLength ||
                !CheckedAdd(bufferView.ByteOffset, accessor.ByteOffset, startOffset))
            {
                error = AnsiString(label) + " accessor byteOffset is invalid";
                return false;
            }

            if (startOffset % componentSize != 0)
            {
                error = AnsiString(label) + " accessor absolute byteOffset must be a multiple of the component size";
                return false;
            }

            size_t requiredBytes = 0;
            if (accessor.Count > 0)
            {
                size_t stridedBytes = 0;
                if (!CheckedMultiply(static_cast<size_t>(accessor.Count) - 1, stride, stridedBytes) ||
                    !CheckedAdd(stridedBytes, elementSize, requiredBytes))
                {
                    error = AnsiString(label) + " accessor range overflow";
                    return false;
                }
            }

            if (requiredBytes > bufferView.ByteLength - accessor.ByteOffset)
            {
                error = AnsiString(label) + " accessor exceeds its bufferView";
                return false;
            }

            size_t absoluteEnd = 0;
            if (!CheckedAdd(startOffset, requiredBytes, absoluteEnd) || absoluteEnd > buffers.GetDeclaredByteLength(bufferView.Buffer) ||
                absoluteEnd > buffers.GetBytes(bufferView.Buffer).size())
            {
                error = AnsiString(label) + " accessor exceeds its buffer";
                return false;
            }

            outLayout.pData = buffers.GetBytes(bufferView.Buffer).data() + startOffset;
            outLayout.Stride = stride;
            return true;
        }

        // 各 primitive の頂点順に変換前の法線を保存し、作り直す法線だけを比較用に残す。
        struct SourceNormals
        {
            VariableArray<float> Values;
            bool bHasNonFinite = false;

            bool Prepare(VariableArray<MeshVertexPnt>& vertices, const AssetImport::MeshRepairImportSettings& repair,
                         AnsiString& error)
            {
                bool bRebuild = false;
                if (repair.bRequested && repair.RecomputeNormals == AssetImport::NormalRepairMode::Invalid)
                {
                    for (size_t i = 0; i < vertices.size(); ++i)
                    {
                        float* source = Values.data() + i * 3;
                        float normal[3];
                        std::copy_n(source, 3, normal);
                        if (IsRepairableNormal(normal))
                        {
                            std::fill_n(vertices[i].Normal, 3, 0.0f);
                            bRebuild = true;
                        }
                        else
                        {
                            std::fill_n(source, 3, 0.0f);
                        }
                    }
                }
                else if (bHasNonFinite)
                {
                    error = "NORMAL に有限でない値があります。";
                    return false;
                }
                if (!bRebuild)
                {
                    Values.clear();
                }
                return true;
            }
        };

        bool ExtractMesh(const VariableArray<AccessorInfo>& accessors, const VariableArray<BufferViewInfo>& bufferViews,
                         const Gltf::BufferSet& buffers, const PrimitiveInfo& primitive,
                         VariableArray<MeshVertexPnt>& outVertices, VariableArray<uint32_t>& outIndices,
                         AnsiString& error, SourceNormals* sourceNormals = nullptr)
        {
            if (primitive.PositionAccessor >= accessors.size() || primitive.NormalAccessor >= accessors.size() ||
                primitive.TexCoordAccessor >= accessors.size() || primitive.IndexAccessor >= accessors.size())
            {
                error = "glTF primitive accessor index is out of range";
                return false;
            }

            const AccessorInfo& positions = accessors[primitive.PositionAccessor];
            const AccessorInfo& normals = accessors[primitive.NormalAccessor];
            const AccessorInfo& texCoords = accessors[primitive.TexCoordAccessor];
            const AccessorInfo& indices = accessors[primitive.IndexAccessor];
            if (positions.bNormalized || normals.bNormalized || texCoords.bNormalized || indices.bNormalized)
            {
                error = "POSITION・NORMAL・TEXCOORD_0・indices の accessor は normalized に対応しない";
                return false;
            }
            if (positions.Count == 0 || positions.Count != normals.Count || positions.Count != texCoords.Count)
            {
                error = "glTF vertex attribute counts must match and be non-zero";
                return false;
            }
            if (indices.Count == 0 || indices.Count % 3 != 0)
            {
                error = "glTF index count must be non-zero and divisible by three";
                return false;
            }

            AccessorLayout positionLayout;
            AccessorLayout normalLayout;
            AccessorLayout texCoordLayout;
            AccessorLayout indexLayout;
            if (!ValidateAccessorLayout(positions, bufferViews, buffers, GltfFloatComponent, "VEC3", 3, "POSITION",
                                        AccessorUsage::VertexAttribute, positionLayout, error) ||
                !ValidateAccessorLayout(normals, bufferViews, buffers, GltfFloatComponent, "VEC3", 3, "NORMAL",
                                        AccessorUsage::VertexAttribute, normalLayout, error) ||
                !ValidateAccessorLayout(texCoords, bufferViews, buffers, GltfFloatComponent, "VEC2", 2,
                                        "TEXCOORD_0", AccessorUsage::VertexAttribute, texCoordLayout, error))
            {
                return false;
            }

            if (indices.ComponentType != GltfUInt16Component && indices.ComponentType != GltfUInt32Component)
            {
                error = "indices accessor componentType must be uint16 or uint32";
                return false;
            }
            if (!ValidateAccessorLayout(indices, bufferViews, buffers, indices.ComponentType, "SCALAR", 1,
                                        "indices", AccessorUsage::Index, indexLayout, error))
            {
                return false;
            }

            outVertices.resize(positions.Count);
            const size_t normalStart = sourceNormals ? sourceNormals->Values.size() : 0;
            if (sourceNormals)
            {
                sourceNormals->Values.resize(normalStart + size_t{positions.Count} * 3);
            }
            for (uint32_t vertexIndex = 0; vertexIndex < positions.Count; ++vertexIndex)
            {
                const uint8_t* pPosition = positionLayout.pData + static_cast<size_t>(vertexIndex) * positionLayout.Stride;
                const uint8_t* pNormal = normalLayout.pData + static_cast<size_t>(vertexIndex) * normalLayout.Stride;
                const uint8_t* pTexCoord = texCoordLayout.pData + static_cast<size_t>(vertexIndex) * texCoordLayout.Stride;
                MeshVertexPnt& vertex = outVertices[vertexIndex];
                for (size_t component = 0; component < 3; ++component)
                {
                    vertex.Position[component] = ReadFloat32(pPosition + component * sizeof(float));
                    vertex.Normal[component] = ReadFloat32(pNormal + component * sizeof(float));
                }
                for (size_t component = 0; component < 2; ++component)
                {
                    vertex.TexCoord[component] = ReadFloat32(pTexCoord + component * sizeof(float));
                }

                for (const float value : vertex.Position)
                {
                    if (!std::isfinite(value))
                    {
                        error = "POSITION に有限でない値があります。";
                        return false;
                    }
                }
                if (sourceNormals)
                {
                    std::copy_n(vertex.Normal, 3, sourceNormals->Values.data() + normalStart + size_t{vertexIndex} * 3);
                }
                for (const float value : vertex.Normal)
                {
                    if (!std::isfinite(value))
                    {
                        if (!sourceNormals)
                        {
                            error = "NORMAL に有限でない値があります。";
                            return false;
                        }
                        sourceNormals->bHasNonFinite = true;
                        std::fill_n(vertex.Normal, 3, 0.0f);
                        break;
                    }
                }
                for (const float value : vertex.TexCoord)
                {
                    if (!std::isfinite(value))
                    {
                        error = "TEXCOORD_0 に有限でない値があります。";
                        return false;
                    }
                }
            }

            outIndices.resize(indices.Count);
            for (uint32_t index = 0; index < indices.Count; ++index)
            {
                const uint8_t* pIndex = indexLayout.pData + static_cast<size_t>(index) * indexLayout.Stride;
                const uint32_t value = indices.ComponentType == GltfUInt16Component ? static_cast<uint32_t>(ReadUInt16(pIndex))
                                                                                    : ReadUInt32(pIndex);
                if (value >= positions.Count)
                {
                    error = "glTF index is outside the vertex range";
                    return false;
                }
                outIndices[index] = value;
            }

            for (size_t index = 0; index < outIndices.size(); index += 3)
            {
                std::swap(outIndices[index + 1], outIndices[index + 2]);
            }
            return true;
        }

        bool FindSequencePrimitive(const JsonValue& root, JsonValue& primitive, AnsiString& error)
        {
            const auto animations = root.FindMember("animations");
            const auto skins = root.FindMember("skins");
            if ((animations.IsValid() && (!animations.IsArray() || animations.GetArraySize() != 0)) ||
                (skins.IsValid() && (!skins.IsArray() || skins.GetArraySize() != 0)) || Gltf::HasMorphData(root))
            {
                error = "スキン・モーフ・アニメーションを含む場合は、各時刻の形を確定させて書き出してください。";
                return false;
            }
            const auto nodes = root.FindMember("nodes");
            for (size_t i = 0; i < nodes.GetArraySize(); ++i)
            {
                if (nodes.GetArrayElement(i).HasMember("skin"))
                {
                    error = "スキン付きのノードがあります。各時刻の形を確定させて書き出してください。";
                    return false;
                }
            }

            const auto meshes = root.FindMember("meshes");
            if (meshes.IsValid() && !meshes.IsArray())
            {
                error = "meshes は配列で指定してください。";
                return false;
            }
            if (meshes.GetArraySize() == 0)
            {
                primitive = {};
                return true;
            }
            if (meshes.GetArraySize() != 1)
            {
                error = AnsiString("メッシュが ") + FormatInteger(meshes.GetArraySize()) + " 個あります。1 個にしてください。";
                return false;
            }
            const auto primitives = meshes.GetArrayElement(0).FindMember("primitives");
            if (primitives.GetArraySize() != 1)
            {
                error = AnsiString("primitive の数は ") + FormatInteger(primitives.GetArraySize()) + " 個です。1 個にしてください。";
                return false;
            }
            primitive = primitives.GetArrayElement(0);
            uint32_t mode = GltfTrianglesMode;
            if (!primitive.IsObject() || !TryReadOptionalUInt32(primitive, "mode", GltfTrianglesMode, mode))
            {
                error = "primitive または mode の形式が不正です。";
                return false;
            }
            if (mode != GltfTrianglesMode)
            {
                error = AnsiString("primitive の mode が ") + FormatInteger(mode) + " です。TRIANGLES (4) を指定してください。";
                return false;
            }
            return true;
        }

        // ParseAccessors が作った配列から、フレームに使う項目だけを借りる。
        struct SequenceAccessors
        {
            const AccessorInfo* Position = nullptr;
            const AccessorInfo* Normal = nullptr;
            const AccessorInfo* Velocity = nullptr;
            const AccessorInfo* Indices = nullptr;

            uint32_t IndexCount() const
            {
                return Indices ? Indices->Count : Position->Count;
            }
        };

        bool SelectSequenceAccessors(const JsonValue& primitive, const VariableArray<AccessorInfo>& accessors,
                                     const GltfSequenceFrameOptions& options, SequenceAccessors& selected, AnsiString& error)
        {
            const auto attributes = primitive.FindMember("attributes");
            const auto lookup = [&](const JsonValue& value) -> const AccessorInfo*
            {
                uint64_t index = 0;
                return TryReadUnsigned(value, UINT32_MAX, index) && index < accessors.size() ? &accessors[index] : nullptr;
            };
            selected.Position = lookup(attributes.FindMember("POSITION"));
            selected.Normal = lookup(attributes.FindMember("NORMAL"));
            if (!selected.Position || !selected.Normal)
            {
                error = "POSITION と NORMAL に有効なアクセサ番号を指定してください。";
                return false;
            }
            for (size_t i = 0; i < attributes.GetObjectSize(); ++i)
            {
                const auto& name = attributes.GetMemberName(i);
                if (!options.VelocityAttribute.empty() && name.size() == options.VelocityAttribute.size() &&
                    std::equal(name.begin(), name.end(), options.VelocityAttribute.begin()))
                {
                    selected.Velocity = lookup(attributes.GetMemberValue(i));
                    if (!selected.Velocity)
                    {
                        error = "速さのアクセサ番号が不正です。";
                        return false;
                    }
                    break;
                }
            }
            const auto indices = primitive.FindMember("indices");
            if (indices.IsValid())
            {
                selected.Indices = lookup(indices);
                if (!selected.Indices)
                {
                    error = "indices のアクセサ番号が不正です。";
                    return false;
                }
            }

            const uint32_t count = selected.Position->Count;
            if (count > options.MaxVertexCount)
            {
                error = AnsiString("頂点数 ") + FormatInteger(count) + " が上限 " +
                        FormatInteger(options.MaxVertexCount) + " を超えます。";
                return false;
            }
            if (count == 0 || selected.Normal->Count != count)
            {
                error = "POSITION と NORMAL の要素数は同じ正の数にしてください。";
                return false;
            }
            if (selected.Velocity && selected.Velocity->Count != count)
            {
                error = AnsiString("速さの要素数 ") + FormatInteger(selected.Velocity->Count) +
                        " が POSITION の要素数 " + FormatInteger(count) + " と一致しません。";
                return false;
            }
            if (selected.IndexCount() == 0 || selected.IndexCount() % 3 != 0)
            {
                error = selected.Indices ? "頂点番号の数は正の 3 の倍数にしてください。"
                                         : "indices がない場合、頂点数は 3 の倍数にしてください。";
                return false;
            }
            const uint32_t triangles = selected.IndexCount() / 3;
            if (triangles > options.MaxTriangleCount)
            {
                error = AnsiString("三角形の数 ") + FormatInteger(triangles) + " が上限 " +
                        FormatInteger(options.MaxTriangleCount) + " を超えます。";
                return false;
            }
            return true;
        }

        bool ReadSequenceVector(const AccessorLayout& layout, size_t index, float (&values)[3],
                                const char* label, AnsiString& error)
        {
            const uint8_t* data = layout.pData + index * layout.Stride;
            for (size_t axis = 0; axis < 3; ++axis)
            {
                values[axis] = ReadFloat32(data + axis * sizeof(float));
                if (!std::isfinite(values[axis]))
                {
                    error = AnsiString("頂点 ") + FormatInteger(index) + " の " + label + " に有限でない値があります。";
                    return false;
                }
            }
            return true;
        }

        bool ExtractSequenceMesh(const SequenceAccessors& selected, const VariableArray<BufferViewInfo>& views,
                                 const Gltf::BufferSet& buffers, GltfSequenceFrame& frame, AnsiString& error)
        {
            const auto vectorLayout = [&](const AccessorInfo& accessor, const char* label, AccessorLayout& layout)
            {
                if (accessor.bNormalized)
                {
                    error = AnsiString(label) + " の normalized は false にしてください。";
                    return false;
                }
                return ValidateAccessorLayout(accessor, views, buffers, GltfFloatComponent, "VEC3", 3, label,
                                              AccessorUsage::VertexAttribute, layout, error);
            };
            AccessorLayout positions, normals, velocities, indices;
            if (!vectorLayout(*selected.Position, "POSITION", positions) ||
                !vectorLayout(*selected.Normal, "NORMAL", normals) ||
                (selected.Velocity && !vectorLayout(*selected.Velocity, "速さ", velocities)))
            {
                return false;
            }
            if (selected.Indices)
            {
                const auto type = selected.Indices->ComponentType;
                if (selected.Indices->bNormalized ||
                    (type != GltfUInt8Component && type != GltfUInt16Component && type != GltfUInt32Component))
                {
                    error = "indices は正規化しない符号なし 8・16・32 ビット整数で指定してください。";
                    return false;
                }
                if (!ValidateAccessorLayout(*selected.Indices, views, buffers, type, "SCALAR", 1,
                                            "indices", AccessorUsage::Index, indices, error))
                {
                    return false;
                }
            }

            frame.bHasVelocity = selected.Velocity != nullptr;
            frame.Vertices.resize(selected.Position->Count);
            for (size_t i = 0; i < frame.Vertices.size(); ++i)
            {
                auto& vertex = frame.Vertices[i];
                if (!ReadSequenceVector(positions, i, vertex.Position, "POSITION", error) ||
                    !ReadSequenceVector(normals, i, vertex.Normal, "NORMAL", error) ||
                    (frame.bHasVelocity && !ReadSequenceVector(velocities, i, vertex.Velocity, "速さ", error)))
                {
                    return false;
                }
                if (vertex.Normal[0] == 0 && vertex.Normal[1] == 0 && vertex.Normal[2] == 0)
                {
                    error = AnsiString("頂点 ") + FormatInteger(i) + " の法線の長さが 0 です。";
                    return false;
                }
            }

            frame.Indices.resize(selected.IndexCount());
            for (size_t i = 0; i < frame.Indices.size(); ++i)
            {
                uint32_t value = static_cast<uint32_t>(i);
                if (selected.Indices)
                {
                    const auto* data = indices.pData + i * indices.Stride;
                    value = indices.Stride == 1 ? *data : (indices.Stride == 2 ? ReadUInt16(data) : ReadUInt32(data));
                    if (value >= frame.Vertices.size())
                    {
                        error = AnsiString("indices[") + FormatInteger(i) + "] の値 " + FormatInteger(value) +
                                " が頂点の範囲を超えています。";
                        return false;
                    }
                }
                frame.Indices[i] = value;
            }
            // glTF の反時計回りを時計回りにする。ノードの鏡映による反転は BakeMeshNodeTransform が補う。
            for (size_t i = 0; i < frame.Indices.size(); i += 3)
            {
                std::swap(frame.Indices[i + 1], frame.Indices[i + 2]);
            }
            return true;
        }

        bool BakeSequenceTransform(const JsonValue& root, GltfSequenceFrame& frame, AnsiString& error)
        {
            const auto transform = Gltf::ResolveMeshNodeTransform(root, 0);
            const AssetImport::ImportVertexLayout layout{sizeof(GltfSequenceVertex), offsetof(GltfSequenceVertex, Position),
                offsetof(GltfSequenceVertex, Normal), offsetof(GltfSequenceVertex, TexCoord)};
            const auto result = Gltf::BakeMeshNodeTransform(transform,
                {reinterpret_cast<uint8_t*>(frame.Vertices.data()), frame.Vertices.size() * sizeof(GltfSequenceVertex)},
                frame.Vertices.size(), layout, frame.Indices);
            if (result == Gltf::NodeTransformResult::NonFiniteBakedVertex)
            {
                // 一括変換は失敗時に入力を保つ。失敗したときだけ個別に変換して頂点番号を特定する。
                for (size_t i = 0; i < frame.Vertices.size(); ++i)
                {
                    auto vertex = frame.Vertices[i];
                    if (Gltf::BakeMeshNodeTransform(transform, {reinterpret_cast<uint8_t*>(&vertex), sizeof(vertex)},
                            1, layout, {}) != Gltf::NodeTransformResult::Success)
                    {
                        error = AnsiString("頂点 ") + FormatInteger(i) + " の位置または法線を変換できません。";
                        return false;
                    }
                }
            }
            if (result != Gltf::NodeTransformResult::Success)
            {
                error = AnsiString("ノード変換に失敗しました。") + Gltf::NodeTransformResultName(result);
                return false;
            }
            if (!frame.bHasVelocity || transform.bIdentity)
            {
                return true;
            }
            // 速さには列優先の行列の左上 3×3 だけを掛ける。全成分を読み終えてから元の値を置き換える。
            const auto& matrix = transform.Matrix;
            for (size_t i = 0; i < frame.Vertices.size(); ++i)
            {
                auto& velocity = frame.Vertices[i].Velocity;
                float transformed[3];
                for (size_t row = 0; row < 3; ++row)
                {
                    const double value = matrix[row] * velocity[0] + matrix[4 + row] * velocity[1] +
                                         matrix[8 + row] * velocity[2];
                    if (!std::isfinite(value) || std::abs(value) > std::numeric_limits<float>::max())
                    {
                        error = AnsiString("頂点 ") + FormatInteger(i) + " の変換後の速さを有限の float で表せません。";
                        return false;
                    }
                    transformed[row] = static_cast<float>(value);
                }
                std::copy_n(transformed, 3, velocity);
            }
            return true;
        }

        enum class VertexExtraAttribute : uint8_t
        {
            Tangent,
            Color0,
            TexCoord1,
        };

        bool ExtractVertexExtraAttribute(const VariableArray<AccessorInfo>& accessors,
                                         const VariableArray<BufferViewInfo>& bufferViews,
                                         const Gltf::BufferSet& buffers, uint32_t accessorIndex, uint32_t vertexCount,
                                         VertexExtraAttribute attribute, bool bPresent, size_t vertexStart,
                                         VariableArray<float>& outValues, AnsiString& error)
        {
            const bool bTangent = attribute == VertexExtraAttribute::Tangent;
            const bool bColor = attribute == VertexExtraAttribute::Color0;
            const size_t outputComponentCount = bTangent || bColor ? 4 : 2;
            // 属性を持たない primitive の分は 0 で埋める。初めて属性が現れるまでは空にしておく。
            if (!bPresent)
            {
                if (!outValues.empty())
                {
                    outValues.resize((vertexStart + vertexCount) * outputComponentCount, 0.0f);
                }
                return true;
            }
            const char* label = bTangent ? "TANGENT" : (bColor ? "COLOR_0" : "TEXCOORD_1");
            if (accessorIndex >= accessors.size())
            {
                error = AnsiString(label) + " の accessor 番号が範囲外";
                return false;
            }

            const AccessorInfo& accessor = accessors[accessorIndex];
            if (accessor.Count != vertexCount)
            {
                error = AnsiString(label) + " の accessor の要素数が POSITION と一致しない";
                return false;
            }

            const AnsiStringView type(accessor.Type);
            const bool bColorVec3 = bColor && type == AnsiStringView("VEC3");
            const size_t componentCount = bColorVec3 ? 3 : outputComponentCount;
            const AnsiStringView requiredType = bColorVec3 ? "VEC3" : (outputComponentCount == 4 ? "VEC4" : "VEC2");
            const bool bFloat = accessor.ComponentType == GltfFloatComponent && !accessor.bNormalized;
            const bool bUnorm8 = !bTangent && accessor.ComponentType == GltfUInt8Component && accessor.bNormalized;
            const bool bUnorm16 = !bTangent && accessor.ComponentType == GltfUInt16Component && accessor.bNormalized;
            if (type != requiredType || (!bFloat && !bUnorm8 && !bUnorm16))
            {
                error = AnsiString(label) + " の accessor の型が対応外";
                return false;
            }

            AccessorLayout layout;
            if (!ValidateAccessorLayout(accessor, bufferViews, buffers, accessor.ComponentType, requiredType,
                                        componentCount, label, AccessorUsage::VertexAttribute, layout, error))
            {
                error = AnsiString(label) + " の accessor の配置が不正";
                return false;
            }

            size_t outputSize = 0;
            if (!CheckedMultiply(vertexStart + vertexCount, outputComponentCount * sizeof(float), outputSize))
            {
                error = AnsiString(label) + " の展開後の属性サイズが上限を超える";
                return false;
            }
            outValues.resize(outputSize / sizeof(float), 0.0f);
            static_assert(std::endian::native == std::endian::little);
            for (size_t vertexIndex = 0; vertexIndex < vertexCount; ++vertexIndex)
            {
                const uint8_t* source = layout.pData + vertexIndex * layout.Stride;
                float* destination = outValues.data() + (vertexStart + vertexIndex) * outputComponentCount;
                if (bFloat)
                {
                    std::memcpy(destination, source, componentCount * sizeof(float));
                }
                else if (bUnorm8)
                {
                    for (size_t component = 0; component < componentCount; ++component)
                    {
                        destination[component] = source[component] / 255.0f;
                    }
                }
                else
                {
                    for (size_t component = 0; component < componentCount; ++component)
                    {
                        uint16_t value;
                        std::memcpy(&value, source + component * sizeof(value), sizeof(value));
                        destination[component] = value / 65535.0f;
                    }
                }
                if (bColorVec3)
                {
                    destination[3] = 1.0f;
                }
            }
            return true;
        }

        bool ValidateImageLogicalPath(AnsiStringView logicalPath, AnsiString& error)
        {
            if (!ValidateRelativePath(logicalPath, "材質画像の論理パス", error))
            {
                error = "材質画像の論理パスが不正です。モデルの論理パスには、印字できる ASCII 文字だけを使い、"
                        "空の区間や . と .. を含まない、/ 区切りの相対パスを指定してください。";
                return false;
            }
            return true;
        }

        struct VertexExtraAttributes
        {
            VariableArray<float> Tangents, Colors, TexCoords1;
        };

        bool ExtractVertexExtraAttributes(const VariableArray<AccessorInfo>& accessors,
                                          const VariableArray<BufferViewInfo>& bufferViews,
                                          const Gltf::BufferSet& buffers, const PrimitiveInfo& primitive,
                                          size_t vertexStart, VertexExtraAttributes& out, AnsiString& error)
        {
            const uint32_t count = accessors[primitive.PositionAccessor].Count;
            return ExtractVertexExtraAttribute(accessors, bufferViews, buffers, primitive.TangentAccessor, count,
                                               VertexExtraAttribute::Tangent, primitive.bHasTangent, vertexStart,
                                               out.Tangents, error) &&
                   ExtractVertexExtraAttribute(accessors, bufferViews, buffers, primitive.ColorAccessor, count,
                                               VertexExtraAttribute::Color0, primitive.bHasColor, vertexStart,
                                               out.Colors, error) &&
                   ExtractVertexExtraAttribute(accessors, bufferViews, buffers, primitive.TexCoord1Accessor, count,
                                               VertexExtraAttribute::TexCoord1, primitive.bHasTexCoord1, vertexStart,
                                               out.TexCoords1, error);
        }

        bool BuildEmbeddedTextureReference(AnsiStringView logicalModelPath, uint32_t imageIndex,
                                           Gltf::DataUriMime mime, AnsiString& outReference, AnsiString& error)
        {
            outReference = AnsiString(logicalModelPath) + ".img" + FormatInteger(imageIndex) +
                (mime == Gltf::DataUriMime::Png ? ".png" : ".jpg");
            return ValidateImageLogicalPath(outReference, error);
        }

        bool BuildLogicalTextureReference(AnsiStringView logicalModelPath, const Gltf::ImageSource& image,
                                          uint32_t imageIndex, const char* label, AnsiString& outReference,
                                          AnsiString& error)
        {
            if (image.GetKind() != Gltf::ImageSourceKind::ExternalFile)
            {
                return BuildEmbeddedTextureReference(logicalModelPath, imageIndex, image.GetMime(), outReference, error);
            }

            const auto uri = image.GetExternalUri();
            const AnsiStringView imageUri(reinterpret_cast<const char*>(uri.data()), uri.size());
            if (!ValidateRelativePath(logicalModelPath, "model logical path", error) ||
                !ValidateRelativePath(imageUri, label, error))
            {
                return false;
            }

            const size_t separator = logicalModelPath.rfind('/');
            outReference.clear();
            if (separator != AnsiStringView::npos)
            {
                outReference = AnsiString(logicalModelPath.substr(0, separator + 1));
            }
            outReference.append(imageUri.data(), imageUri.size());
            return ValidateRelativePath(outReference, "material texture reference", error);
        }

        // cook とレポートで共通の画像番号の検査。UV や拡張の制限は nvmesh の cook 側で検査する。
        bool ResolveTextureImageIndex(const JsonValue& root, const JsonValue& textureInfo, const char* label,
                                      uint32_t& imageIndex, AnsiString& error)
        {
            uint32_t textureIndex = 0;
            const JsonValue textures = root.FindMember("textures");
            if (!TryReadRequiredUInt32(textureInfo, "index", textureIndex) || !textures.IsArray() ||
                textureIndex >= textures.GetArraySize())
            {
                error = AnsiString(label) + " のテクスチャの番号が不正です。";
                return false;
            }

            const JsonValue texture = textures.GetArrayElement(textureIndex);
            const JsonValue images = root.FindMember("images");
            if (!texture.IsObject() || !TryReadRequiredUInt32(texture, "source", imageIndex) || !images.IsArray() ||
                imageIndex >= images.GetArraySize())
            {
                error = AnsiString(label) + " のテクスチャが参照する画像の番号が不正です。";
                return false;
            }
            return true;
        }

        bool ResolveTextureImage(const JsonValue& root, uint32_t imageIndex, const char* label,
                                 const Gltf::BufferSet& buffers, Gltf::ImageSource& image, AnsiString& error)
        {
            const auto imageResult = Gltf::ImageSource::Resolve(root, imageIndex, buffers, image);
            if (imageResult != Gltf::ImageSourceResult::Success)
            {
                error = AnsiString(label) + " の画像の取得元が不正です。";
                return false;
            }
            return true;
        }

        // 計画時に全画像の範囲と形式を検査し、照合で glTF/GLB 本体が計画時と同じことを確認済み。
        // bufferView の範囲は再検査せず、画像番号と MIME 型から論理パスを作る。
        bool ResolveReportTextureReference(const JsonValue& root, uint32_t imageIndex, AnsiStringView logicalPath,
                                           AnsiString& outReference, AnsiString& error)
        {
            const auto descriptor = root.FindMember("images").GetArrayElement(imageIndex);
            if (descriptor.FindMember("uri").IsValid())
            {
                const Gltf::BufferSet emptyBuffers;
                Gltf::ImageSource image;
                if (!ResolveTextureImage(root, imageIndex, "material", emptyBuffers, image, error))
                {
                    return false;
                }
                return BuildLogicalTextureReference(logicalPath, image, imageIndex, "material", outReference, error);
            }
            if (!descriptor.FindMember("bufferView").IsValid())
            {
                error = "glTF の画像に uri も bufferView も指定されていません。";
                return false;
            }

            AnsiString mimeType;
            if (!TryConvertAsciiString(descriptor.FindMember("mimeType"), mimeType) ||
                (mimeType != "image/png" && mimeType != "image/jpeg"))
            {
                error = "bufferView を使う画像の mimeType には image/png または image/jpeg を指定してください。";
                return false;
            }
            const auto mime = mimeType == "image/png" ? Gltf::DataUriMime::Png : Gltf::DataUriMime::Jpeg;
            return BuildEmbeddedTextureReference(logicalPath, imageIndex, mime, outReference, error);
        }

        bool ResolveTextureImage(const JsonValue& root, const JsonValue& textureInfo, const char* label,
                                 const Gltf::BufferSet& buffers, uint32_t& imageIndex,
                                 Gltf::ImageSource& image, AnsiString& error)
        {
            if (!textureInfo.IsObject())
            {
                error = AnsiString(label) + " texture info must be an object";
                return false;
            }

            // NVMESH v0のUV setは1つ。texCoord省略/明示0を許可し、他のUVへの誤結合を拒否する。
            uint32_t texCoord = 0;
            if (!TryReadOptionalUInt32(textureInfo, "texCoord", 0, texCoord))
            {
                error = AnsiString(label) + " texture info texCoord must be a non-negative integer";
                return false;
            }
            if (texCoord != 0)
            {
                error = AnsiString(label) + " texture info texCoord must be 0";
                return false;
            }

            // このcookerではUV変換を焼き込めないため、KHR_texture_transform等を拒否する。
            if (textureInfo.FindMember("extensions").IsValid())
            {
                error = AnsiString(label) + " texture info extensions are not supported";
                return false;
            }

            imageIndex = 0;
            if (!ResolveTextureImageIndex(root, textureInfo, label, imageIndex, error) ||
                !ResolveTextureImage(root, imageIndex, label, buffers, image, error))
            {
                return false;
            }
            return true;
        }

        AnsiStringView ModelTextureFormat(MeshImageRole role, bool bUncompressed)
        {
            if (bUncompressed)
            {
                return role == MeshImageRole::Albedo ? "nvtex.v0.rgba8.srgb" : "nvtex.v0.rgba8.linear";
            }
            return role == MeshImageRole::Albedo ? "nvtex.v0.2.bc7.srgb" :
                role == MeshImageRole::Normal ? "nvtex.v0.2.bc5.linear" : "nvtex.v0.2.bc7.linear";
        }

        struct MaterialTextureContext
        {
            AnsiStringView LogicalPath;
            const Gltf::BufferSet& Buffers;
            const std::filesystem::path& SourcePath;
            bool bCookExternalImages;
            bool bUncompressed;
        };

        struct MaterialImageBytes
        {
            // 外部画像の読み込み先。埋め込み画像の Bytes は ImageSource または Buffers を参照する。
            VariableArray<uint8_t> External;
            Core::Container::Span<const uint8_t> Bytes;
            Gltf::DataUriMime Mime = Gltf::DataUriMime::Unknown;
        };

        bool ReadMaterialImage(const Gltf::ImageSource& image, const char* label,
                               const MaterialTextureContext& textures, MaterialImageBytes& out, AnsiString& error)
        {
            if (image.GetKind() != Gltf::ImageSourceKind::ExternalFile)
            {
                out.Bytes = image.GetBytes(textures.Buffers);
                out.Mime = image.GetMime();
                if (!Gltf::MatchesEmbeddedImageMime(out.Bytes, out.Mime))
                {
                    error = AnsiString(label) + " の埋め込み画像の MIME 型と内容が一致しません";
                    return false;
                }
                return true;
            }

            const auto uri = image.GetExternalUri();
            const auto fail = [&](const char* reason)
            {
                error = AnsiString(label) + " の外部画像「";
                error.append(reinterpret_cast<const char*>(uri.data()), uri.size());
                error += "」";
                error += reason;
                return false;
            };
            if (textures.SourcePath.empty())
            {
                return fail("を読み込むにはモデルのファイルパスが必要です");
            }
            Gltf::BufferFileContext context{textures.SourcePath};
            if (Gltf::ReadBufferFile(uri, out.External, &context) != Gltf::ExternalBufferReadResult::Success)
            {
                return fail("を読み込めません");
            }
            out.Bytes = out.External;
            out.Mime = Gltf::ProbeEmbeddedImageMime(out.Bytes);
            if (out.Mime != Gltf::DataUriMime::Png && out.Mime != Gltf::DataUriMime::Jpeg)
            {
                return fail("は PNG または JPEG である必要があります");
            }
            return true;
        }

        // ImageIndex の上位 2 ビットで出力を区別する。00 は元の画像番号。
        // 01 は別形式（役割 << 32 | 元の番号）、10 は合成（AO 番号 << 32 | MR 番号）。
        // 11 は AO のみ（粗さ << 40 | 金属度 << 32 | AO 番号）。係数は各 8 ビット。
        constexpr uint64_t AlternateFormatBit = uint64_t{1} << 62;
        constexpr uint64_t PackedOrmBit = uint64_t{1} << 63;

        void AppendCookedImageIndices(uint64_t imageIndex, VariableArray<uint32_t>& cookedImages)
        {
            cookedImages.push_back(static_cast<uint32_t>(imageIndex));
            constexpr uint64_t kindMask = PackedOrmBit | AlternateFormatBit;
            if ((imageIndex & kindMask) == PackedOrmBit)
            {
                cookedImages.push_back(static_cast<uint32_t>((imageIndex & ~kindMask) >> 32));
            }
        }

        bool ResolveTextureReference(const JsonValue& root, const JsonValue& textureInfo, const char* label,
                                     MeshImageRole role, const MaterialTextureContext& textures,
                                     VariableArray<MeshEmbeddedImage>& embeddedImages,
                                     AnsiString& outReference, AnsiString& error)
        {
            outReference.clear();
            if (!textureInfo.IsValid())
            {
                return true;
            }
            uint32_t imageIndex = 0;
            Gltf::ImageSource image;
            if (!ResolveTextureImage(root, textureInfo, label, textures.Buffers, imageIndex, image, error))
            {
                return false;
            }
            if (!textures.bCookExternalImages && image.GetKind() == Gltf::ImageSourceKind::ExternalFile)
            {
                return BuildLogicalTextureReference(textures.LogicalPath, image, imageIndex, label, outReference, error);
            }

            const AnsiStringView textureFormat = ModelTextureFormat(role, textures.bUncompressed);
            const MeshEmbeddedImage* original = nullptr;
            for (auto& existing : embeddedImages)
            {
                if (existing.Payload != MeshImagePayload::Encoded ||
                    static_cast<uint32_t>(existing.ImageIndex) != imageIndex)
                {
                    continue;
                }
                if (AnsiStringView(existing.Format) == textureFormat)
                {
                    existing.Roles |= static_cast<uint8_t>(role);
                    outReference = existing.LogicalPath;
                    return true;
                }
                original = &existing;
            }

            MaterialImageBytes source;
            MeshEmbeddedImage entry;
            entry.ImageIndex = imageIndex;
            entry.Roles = static_cast<uint8_t>(role);
            entry.Format = AnsiString(textureFormat);
            entry.LogicalPath = AnsiString(textures.LogicalPath) + ".img" + FormatInteger(imageIndex);
            if (original)
            {
                source.Bytes = original->GetBytes();
                source.Mime = Gltf::ProbeEmbeddedImageMime(source.Bytes);
                entry.ImageIndex |= AlternateFormatBit | (uint64_t{entry.Roles} << 32);
                entry.LogicalPath += role == MeshImageRole::Normal ? ".normal" :
                                     role == MeshImageRole::Albedo ? ".albedo" : ".orm";
            }
            else if (!ReadMaterialImage(image, label, textures, source, error))
            {
                return false;
            }
            entry.LogicalPath += source.Mime == Gltf::DataUriMime::Png ? ".png" : ".jpg";
            if (!ValidateImageLogicalPath(entry.LogicalPath, error))
            {
                return false;
            }
            const auto bytes = source.Bytes;
            const bool bBorrowGlb = image.GetKind() == Gltf::ImageSourceKind::BufferView &&
                textures.Buffers.GetSourceKind(image.GetBufferIndex()) == Gltf::BufferStorageKind::GlbBin;
            if (!entry.SetBytes(bytes, bBorrowGlb))
            {
                error = "材質画像のデータが空か不正です";
                return false;
            }
            entry.SourceHash = original ? original->SourceHash :
                Core::Asset::ComputeAssetPackagePayloadHash(bytes.data(), bytes.size());
            outReference = entry.LogicalPath;
            embeddedImages.push_back(std::move(entry));
            return true;
        }

        bool ReadOrmFactor(const JsonValue& pbr, const char* key, uint8_t& out, AnsiString& error)
        {
            const JsonValue value = pbr.FindMember(key);
            const double factor = value.IsValid() ? value.AsNumber(-1.0) : 1.0;
            if (!std::isfinite(factor) || factor < 0.0 || factor > 1.0)
            {
                error = AnsiString(key) + " には 0 以上 1 以下の数値を指定してください";
                return false;
            }
            out = static_cast<uint8_t>(std::round(factor * 255.0));
            return true;
        }

        bool ResolveOrmTextureReference(const JsonValue& root, const JsonValue& pbr, const JsonValue& aoInfo,
                                        const MaterialTextureContext& textures,
                                        VariableArray<MeshEmbeddedImage>& embeddedImages,
                                        AnsiString& outReference, AnsiString& error)
        {
            const JsonValue mrInfo = pbr.FindMember("metallicRoughnessTexture");
            if (!aoInfo.IsValid())
            {
                return ResolveTextureReference(root, mrInfo, "ARM", MeshImageRole::Arm, textures,
                                               embeddedImages, outReference, error);
            }
            const bool bHasMr = mrInfo.IsValid();
            uint32_t aoIndex = 0, mrIndex = 0;
            Gltf::ImageSource aoImage, mrImage;
            if (!ResolveTextureImage(root, aoInfo, "occlusion", textures.Buffers, aoIndex, aoImage, error) ||
                (bHasMr && !ResolveTextureImage(root, mrInfo, "ARM", textures.Buffers, mrIndex, mrImage, error)))
            {
                return false;
            }
            // 外部画像の参照を残す場合は MR だけを使う。AO しかなければ参照も出力しない。
            const bool bHasExternal = aoImage.GetKind() == Gltf::ImageSourceKind::ExternalFile ||
                                      (bHasMr && mrImage.GetKind() == Gltf::ImageSourceKind::ExternalFile);
            if ((bHasMr && aoIndex == mrIndex) || (!textures.bCookExternalImages && bHasExternal))
            {
                return ResolveTextureReference(root, mrInfo, "ARM", MeshImageRole::Arm, textures,
                                               embeddedImages, outReference, error);
            }
            if (bHasMr && aoIndex >= (1u << 30))
            {
                error = "ORM の画像番号が合成番号の範囲を超えています";
                return false;
            }

            uint8_t roughness = 255, metallic = 255;
            if (!bHasMr && (!ReadOrmFactor(pbr, "roughnessFactor", roughness, error) ||
                            !ReadOrmFactor(pbr, "metallicFactor", metallic, error)))
            {
                return false;
            }
            MaterialImageBytes aoSource, mrSource;
            DecodedTextureRgba8 ao, mr;
            if (!ReadMaterialImage(aoImage, "occlusion", textures, aoSource, error) ||
                !DecodeTextureRgba8(aoSource.Bytes, ao, error))
            {
                return false;
            }

            MeshEmbeddedImage entry;
            entry.Roles = static_cast<uint8_t>(MeshImageRole::Arm);
            entry.Format = AnsiString(ModelTextureFormat(MeshImageRole::Arm, textures.bUncompressed));
            entry.LogicalPath = AnsiString(textures.LogicalPath) + ".orm" + FormatInteger(aoIndex);
            entry.SourceImages.push_back({MeshImageSourceRole::Occlusion, aoSource.Mime, ao.Width, ao.Height});

            const AnsiStringView packVersion = bHasMr ? "NorvesLib.NVMESH.v0.orm.v1" : "NorvesLib.NVMESH.v0.ormFactors.v1";
            uint64_t hash = Fnv1a64Update(Format::Fnv1a64OffsetBasis,
                                          reinterpret_cast<const uint8_t*>(packVersion.data()), packVersion.size());
            hash = Fnv1a64UpdateLe64(hash,
                Core::Asset::ComputeAssetPackagePayloadHash(aoSource.Bytes.data(), aoSource.Bytes.size()));

            const uint8_t factorPixel[] = {255, roughness, metallic, 255};
            ArmImageView mrView{true, 1, 1, factorPixel};
            if (bHasMr)
            {
                if (!ReadMaterialImage(mrImage, "metallicRoughness", textures, mrSource, error) ||
                    !DecodeTextureRgba8(mrSource.Bytes, mr, error))
                {
                    return false;
                }
                mrView = {true, mr.Width, mr.Height, mr.Pixels};
                entry.SourceImages.push_back({MeshImageSourceRole::MetallicRoughness, mrSource.Mime, mr.Width, mr.Height});
                entry.ImageIndex = PackedOrmBit | (uint64_t{aoIndex} << 32) | mrIndex;
                entry.LogicalPath += "_" + FormatInteger(mrIndex);
                entry.SourceHash = Fnv1a64UpdateLe64(hash,
                    Core::Asset::ComputeAssetPackagePayloadHash(mrSource.Bytes.data(), mrSource.Bytes.size()));
            }
            else
            {
                entry.ImageIndex = PackedOrmBit | AlternateFormatBit | (uint64_t{roughness} << 40) |
                                   (uint64_t{metallic} << 32) | aoIndex;
                entry.LogicalPath += "_r" + FormatInteger(roughness) + "_m" + FormatInteger(metallic);
                entry.SourceHash = Fnv1a64UpdateLe64(Fnv1a64UpdateLe64(hash, roughness), metallic);
            }
            entry.LogicalPath += ".rgba8";
            if (!ValidateImageLogicalPath(entry.LogicalPath, error))
            {
                return false;
            }
            VariableArray<uint8_t> pixels;
            uint32_t width = 0, height = 0;
            if (!PackGltfOrmRgba8({true, ao.Width, ao.Height, ao.Pixels}, mrView, pixels, width, height, error))
            {
                return false;
            }
            if (!entry.SetRawRgba8(pixels, width, height))
            {
                error = "ORM の画素を保存できません";
                return false;
            }
            outReference = entry.LogicalPath;
            embeddedImages.push_back(std::move(entry));
            return true;
        }

        bool ResolveMaterialReferences(const JsonValue& root, const PrimitiveInfo& primitive, AnsiStringView logicalPath,
                                       const Gltf::BufferSet& buffers, const std::filesystem::path& sourcePath,
                                       const AssetImport::ImportSettingsFileOptions* importOptions, bool bCookExternalImages,
                                       VariableArray<MeshEmbeddedImage>& embeddedImages,
                                       MaterialReferences& outReferences, AnsiString& error)
        {
            outReferences = {};
            if (!primitive.bHasMaterial)
            {
                return true;
            }

            const JsonValue materials = root.FindMember("materials");
            if (!materials.IsArray() || primitive.MaterialIndex >= materials.GetArraySize())
            {
                error = "glTF primitive material index is out of range";
                return false;
            }

            const JsonValue material = materials.GetArrayElement(primitive.MaterialIndex);
            if (!material.IsObject())
            {
                error = "glTF material must be an object";
                return false;
            }

            const bool bUncompressed = importOptions && importOptions->bUncompressedModelTextures;
            const MaterialTextureContext textures{logicalPath, buffers, sourcePath, bCookExternalImages, bUncompressed};
            if (!ResolveTextureReference(root, material.FindMember("normalTexture"), "normal", MeshImageRole::Normal,
                                         textures, embeddedImages, outReferences.Normal, error))
            {
                return false;
            }

            const JsonValue pbr = material.FindMember("pbrMetallicRoughness");
            if (pbr.IsValid() && !pbr.IsObject())
            {
                error = "pbrMetallicRoughness にはオブジェクトを指定してください";
                return false;
            }

            return ResolveTextureReference(root, pbr.FindMember("baseColorTexture"), "albedo", MeshImageRole::Albedo,
                                           textures, embeddedImages, outReferences.Albedo, error) &&
                   ResolveOrmTextureReference(root, pbr, material.FindMember("occlusionTexture"),
                                              textures, embeddedImages,
                                              outReferences.Arm, error);
        }

        BoundsSphere CalculateBounds(const VariableArray<MeshVertexPnt>& vertices)
        {
            BoundsSphere bounds;
            float minimumX = std::numeric_limits<float>::max();
            float minimumY = std::numeric_limits<float>::max();
            float minimumZ = std::numeric_limits<float>::max();
            float maximumX = std::numeric_limits<float>::lowest();
            float maximumY = std::numeric_limits<float>::lowest();
            float maximumZ = std::numeric_limits<float>::lowest();
            for (const MeshVertexPnt& vertex : vertices)
            {
                minimumX = std::min(minimumX, vertex.Position[0]);
                minimumY = std::min(minimumY, vertex.Position[1]);
                minimumZ = std::min(minimumZ, vertex.Position[2]);
                maximumX = std::max(maximumX, vertex.Position[0]);
                maximumY = std::max(maximumY, vertex.Position[1]);
                maximumZ = std::max(maximumZ, vertex.Position[2]);
            }

            bounds.CenterX = (minimumX + maximumX) * 0.5f;
            bounds.CenterY = (minimumY + maximumY) * 0.5f;
            bounds.CenterZ = (minimumZ + maximumZ) * 0.5f;
            float radiusSquared = 0.0f;
            for (const MeshVertexPnt& vertex : vertices)
            {
                const float deltaX = vertex.Position[0] - bounds.CenterX;
                const float deltaY = vertex.Position[1] - bounds.CenterY;
                const float deltaZ = vertex.Position[2] - bounds.CenterZ;
                radiusSquared = std::max(radiusSquared, deltaX * deltaX + deltaY * deltaY + deltaZ * deltaZ);
            }
            bounds.Radius = std::sqrt(radiusSquared);
            return bounds;
        }

        bool AppendStringReference(const AnsiString& value, VariableArray<uint8_t>& stringTable,
                                   StringRefWire& outReference, AnsiString& error)
        {
            if (value.empty())
            {
                outReference = {};
                return true;
            }
            if (value.size() > static_cast<size_t>(UINT32_MAX))
            {
                error = "material texture reference is too long";
                return false;
            }

            outReference.Offset = static_cast<uint64_t>(stringTable.size());
            outReference.Length = static_cast<uint32_t>(value.size());
            if (value.size() > std::numeric_limits<size_t>::max() - stringTable.size())
            {
                error = "mesh string table size overflow";
                return false;
            }
            stringTable.insert(stringTable.end(), value.begin(), value.end());
            return true;
        }

        void WriteStringReference(MeshByteArray& bytes, size_t offset, const StringRefWire& reference)
        {
            WriteLe64(bytes, offset + StringRefRecordOffset::StringOffset, reference.Offset);
            WriteLe32(bytes, offset + StringRefRecordOffset::StringLength, reference.Length);
            WriteLe32(bytes, offset + StringRefRecordOffset::Reserved0, 0);
        }

        bool ValidateCoarseClusters(const VariableArray<uint32_t>& sourceIndices,
                                    const VariableArray<MeshCluster>& coarseClusters,
                                    const VariableArray<uint32_t>& coarseIndices, uint32_t vertexCount,
                                    AnsiString& error)
        {
            if (coarseClusters.empty() || coarseIndices.empty() || coarseIndices.size() % 3 != 0 ||
                coarseIndices.size() > UINT32_MAX || coarseIndices.size() != sourceIndices.size())
            {
                error = "MeshClusterizer returned invalid counts";
                return false;
            }

            size_t expectedIndexOffset = 0;
            for (const MeshCluster& cluster : coarseClusters)
            {
                if (cluster.IndexOffset != expectedIndexOffset || cluster.IndexCount == 0 || cluster.IndexCount % 3 != 0 ||
                    cluster.IndexCount / 3 > Format::ClusterMaxTriangles ||
                    cluster.VertexOffset != 0 || (cluster.VertexCount > 0 && cluster.VertexCount > vertexCount) ||
                    !std::isfinite(cluster.Bounds.CenterX) || !std::isfinite(cluster.Bounds.CenterY) ||
                    !std::isfinite(cluster.Bounds.CenterZ) || !std::isfinite(cluster.Bounds.Radius) ||
                    cluster.Bounds.Radius < 0.0f || !std::isfinite(cluster.ConeAxisX) || !std::isfinite(cluster.ConeAxisY) ||
                    !std::isfinite(cluster.ConeAxisZ) || !std::isfinite(cluster.ConeCutoff) || cluster.MaterialIndex != 0 ||
                    cluster.LODLevel != 0 || cluster.LODError != 0.0f || cluster.ParentStart != 0 || cluster.ParentCount != 0)
                {
                    error = "MeshClusterizer returned unsupported NVMESH v0 cluster data";
                    return false;
                }

                if (expectedIndexOffset > coarseIndices.size() ||
                    cluster.IndexCount > coarseIndices.size() - expectedIndexOffset)
                {
                    error = "MeshClusterizer cluster index range is invalid";
                    return false;
                }
                expectedIndexOffset += cluster.IndexCount;
            }

            if (expectedIndexOffset != coarseIndices.size())
            {
                error = "MeshClusterizer cluster ranges do not cover the index stream";
                return false;
            }
            for (const uint32_t index : coarseIndices)
            {
                if (index >= vertexCount)
                {
                    error = "MeshClusterizer returned an out-of-range index";
                    return false;
                }
            }
            using Triangle = FixedArray<uint32_t, 3>;
            VariableArray<Triangle> sourceTriangles;
            VariableArray<Triangle> clusteredTriangles;
            sourceTriangles.reserve(sourceIndices.size() / 3);
            clusteredTriangles.reserve(coarseIndices.size() / 3);
            for (size_t index = 0; index + 2 < sourceIndices.size(); index += 3)
            {
                sourceTriangles.push_back({sourceIndices[index], sourceIndices[index + 1], sourceIndices[index + 2]});
            }
            for (size_t index = 0; index + 2 < coarseIndices.size(); index += 3)
            {
                clusteredTriangles.push_back({coarseIndices[index], coarseIndices[index + 1], coarseIndices[index + 2]});
            }

            // Triangles are compared as ordered triplets so a winding flip is still a failure.
            std::sort(sourceTriangles.begin(), sourceTriangles.end());
            std::sort(clusteredTriangles.begin(), clusteredTriangles.end());
            if (sourceTriangles != clusteredTriangles)
            {
                error = "MeshClusterizer dropped, duplicated or reassigned a source triangle";
                return false;
            }

            return true;
        }

        bool RefineClusters(const VariableArray<MeshVertexPnt>& vertices,
                            const VariableArray<MeshCluster>& coarseClusters,
                            const VariableArray<uint32_t>& coarseIndices, VariableArray<MeshCluster>& finalClusters,
                            VariableArray<uint32_t>& finalIndices, AnsiString& error)
        {
            finalClusters.clear();
            finalIndices.clear();
            finalClusters.reserve(coarseClusters.size());
            finalIndices.reserve(coarseIndices.size());

            VariableArray<uint32_t> chunkVertices;
            chunkVertices.reserve(Format::ClusterMaxVertices);
            for (const MeshCluster& coarseCluster : coarseClusters)
            {
                const size_t coarseBegin = static_cast<size_t>(coarseCluster.IndexOffset);
                size_t coarseEnd = 0;
                if (!CheckedAdd(coarseBegin, static_cast<size_t>(coarseCluster.IndexCount), coarseEnd) ||
                    coarseEnd > coarseIndices.size())
                {
                    error = "MeshClusterizer coarse cluster range overflowed during refinement";
                    return false;
                }

                size_t chunkStart = finalIndices.size();
                chunkVertices.clear();
                for (size_t triangleOffset = coarseBegin; triangleOffset < coarseEnd; triangleOffset += 3)
                {
                    size_t additionalVertexCount = 0;
                    FixedArray<uint32_t, 3> triangle = {
                        coarseIndices[triangleOffset], coarseIndices[triangleOffset + 1], coarseIndices[triangleOffset + 2]};
                    for (size_t triangleVertex = 0; triangleVertex < triangle.size(); ++triangleVertex)
                    {
                        const bool bAlreadyInChunk =
                            std::find(chunkVertices.begin(), chunkVertices.end(), triangle[triangleVertex]) !=
                            chunkVertices.end();
                        bool bAlreadyInTriangle = false;
                        for (size_t previousVertex = 0; previousVertex < triangleVertex; ++previousVertex)
                        {
                            bAlreadyInTriangle = bAlreadyInTriangle || triangle[previousVertex] == triangle[triangleVertex];
                        }
                        if (!bAlreadyInChunk && !bAlreadyInTriangle)
                        {
                            ++additionalVertexCount;
                        }
                    }

                    const size_t chunkIndexCount = finalIndices.size() - chunkStart;
                    const size_t chunkTriangleCount = chunkIndexCount / 3;
                    if (chunkIndexCount > 0 &&
                        (chunkTriangleCount >= Format::ClusterMaxTriangles ||
                         additionalVertexCount > Format::ClusterMaxVertices - chunkVertices.size()))
                    {
                        if (chunkStart > UINT32_MAX || chunkIndexCount > UINT32_MAX)
                        {
                            error = "refined cluster range exceeds NVMESH v0 limits";
                            return false;
                        }
                        MeshCluster refinedCluster;
                        refinedCluster.IndexOffset = static_cast<uint32_t>(chunkStart);
                        refinedCluster.IndexCount = static_cast<uint32_t>(chunkIndexCount);
                        refinedCluster.VertexOffset = 0;
                        refinedCluster.VertexCount = 0;
                        finalClusters.push_back(refinedCluster);
                        chunkStart = finalIndices.size();
                        chunkVertices.clear();
                    }

                    for (const uint32_t index : triangle)
                    {
                        if (std::find(chunkVertices.begin(), chunkVertices.end(), index) == chunkVertices.end())
                        {
                            chunkVertices.push_back(index);
                        }
                        finalIndices.push_back(index);
                    }
                }

                const size_t chunkIndexCount = finalIndices.size() - chunkStart;
                if (chunkIndexCount == 0 || chunkStart > UINT32_MAX || chunkIndexCount > UINT32_MAX)
                {
                    error = "refined cluster range is invalid";
                    return false;
                }
                MeshCluster refinedCluster;
                refinedCluster.IndexOffset = static_cast<uint32_t>(chunkStart);
                refinedCluster.IndexCount = static_cast<uint32_t>(chunkIndexCount);
                refinedCluster.VertexOffset = 0;
                refinedCluster.VertexCount = 0;
                finalClusters.push_back(refinedCluster);
            }

            if (finalIndices.size() != coarseIndices.size() || finalIndices.size() > UINT32_MAX)
            {
                error = "cluster refinement changed the index count";
                return false;
            }

            const uint32_t* pFinalIndexData = finalIndices.data();
            for (MeshCluster& cluster : finalClusters)
            {
                MeshClusterizer::ComputeBoundingSphere(vertices.data(), static_cast<uint32_t>(sizeof(MeshVertexPnt)),
                                                       pFinalIndexData, cluster);
                MeshClusterizer::ComputeNormalCone(vertices.data(), static_cast<uint32_t>(sizeof(MeshVertexPnt)),
                                                   pFinalIndexData, cluster);
            }
            return true;
        }

        bool ValidateFinalClusters(const VariableArray<uint32_t>& coarseIndices,
                                   const VariableArray<MeshCluster>& finalClusters,
                                   const VariableArray<uint32_t>& finalIndices, uint32_t vertexCount,
                                   AnsiString& error)
        {
            if (finalClusters.empty() || finalIndices != coarseIndices)
            {
                error = "cluster refinement changed the ordered index stream";
                return false;
            }

            size_t expectedIndexOffset = 0;
            VariableArray<uint32_t> clusterVertices;
            clusterVertices.reserve(Format::ClusterMaxVertices);
            for (const MeshCluster& cluster : finalClusters)
            {
                if (cluster.IndexOffset != expectedIndexOffset || cluster.IndexCount == 0 || cluster.IndexCount % 3 != 0 ||
                    cluster.IndexCount / 3 > Format::ClusterMaxTriangles || cluster.VertexOffset != 0 ||
                    cluster.VertexCount != 0 || cluster.MaterialIndex != 0 || cluster.LODLevel != 0 ||
                    cluster.LODError != 0.0f || cluster.ParentStart != 0 || cluster.ParentCount != 0 ||
                    !std::isfinite(cluster.Bounds.CenterX) || !std::isfinite(cluster.Bounds.CenterY) ||
                    !std::isfinite(cluster.Bounds.CenterZ) || !std::isfinite(cluster.Bounds.Radius) ||
                    cluster.Bounds.Radius < 0.0f || !std::isfinite(cluster.ConeAxisX) ||
                    !std::isfinite(cluster.ConeAxisY) || !std::isfinite(cluster.ConeAxisZ) ||
                    !std::isfinite(cluster.ConeCutoff))
                {
                    error = "refined cluster contains unsupported NVMESH v0 data";
                    return false;
                }
                if (expectedIndexOffset > finalIndices.size() ||
                    cluster.IndexCount > finalIndices.size() - expectedIndexOffset)
                {
                    error = "refined cluster index range is invalid";
                    return false;
                }

                const size_t indexEnd = expectedIndexOffset + cluster.IndexCount;
                clusterVertices.assign(finalIndices.begin() + static_cast<std::ptrdiff_t>(expectedIndexOffset),
                                       finalIndices.begin() + static_cast<std::ptrdiff_t>(indexEnd));
                for (const uint32_t index : clusterVertices)
                {
                    if (index >= vertexCount)
                    {
                        error = "refined cluster contains an out-of-range index";
                        return false;
                    }
                }
                std::sort(clusterVertices.begin(), clusterVertices.end());
                clusterVertices.erase(std::unique(clusterVertices.begin(), clusterVertices.end()), clusterVertices.end());
                if (clusterVertices.size() > Format::ClusterMaxVertices)
                {
                    error = "refined cluster exceeds the NVMESH v0 vertex limit";
                    return false;
                }
                expectedIndexOffset = indexEnd;
            }

            if (expectedIndexOffset != finalIndices.size())
            {
                error = "refined cluster ranges do not cover the index stream";
                return false;
            }
            return true;
        }

        bool BuildNvmeshBytes(const VariableArray<MeshVertexPnt>& vertices,
                              const NorvesLib::Core::Container::VariableArray<MeshCluster>& clusters,
                              const NorvesLib::Core::Container::VariableArray<uint32_t>& indices,
                              const MaterialReferences& materialReferences, MeshByteArray& outBytes, AnsiString& error,
                              const MeshMaterialV1Plan* materialV1 = nullptr,
                              const MeshMaterialV1SetPlan* materialSet = nullptr,
                              Core::Container::Span<const Core::Asset::CookedMeshSubmesh> submeshes = {},
                              Core::Container::Span<const Core::Rendering::MeshVertexExtra> vertexExtras = {})
        {
            const bool bV1 = materialV1 || materialSet;
            const bool bHasVertexExtras = !vertexExtras.empty();
            if (bHasVertexExtras && bV1)
            {
                error = "clustered NVMESH v1 は拡張頂点に対応していない";
                return false;
            }
            if (bHasVertexExtras && vertexExtras.size() != vertices.size())
            {
                error = "NVMESH の拡張頂点数が通常の頂点数と一致しない";
                return false;
            }
            const size_t materialCount = materialSet ? materialSet->Materials.size() : 1;
            const size_t submeshCount = materialSet ? submeshes.size() : 1;
            if ((materialV1 && materialSet) || materialCount == 0 || materialCount > UINT32_MAX || submeshCount == 0 ||
                submeshCount > UINT32_MAX)
            {
                error = "invalid mesh material/submesh counts";
                return false;
            }
            const size_t materialRecordSize =
                bV1 ? Core::Asset::CookedMaterialFormatV1::RecordSize : Format::MaterialRecordSize;
            const size_t clusterRecordSize =
                bV1 ? Core::Asset::CookedMeshClusteredFormatV1::ClusterRecordSize : Format::ClusterRecordSize;
            if (vertices.empty() || vertices.size() > UINT32_MAX || clusters.empty() || clusters.size() > UINT32_MAX ||
                indices.empty() || indices.size() > UINT32_MAX)
            {
                if (error.empty())
                {
                    error = "mesh counts exceed NVMESH v0 limits";
                }
                return false;
            }

            VariableArray<uint8_t> stringTable;
            StringRefWire albedoReference;
            StringRefWire normalReference;
            StringRefWire armReference;
            StringRefWire emissiveReference;
            VariableArray<Core::Asset::CookedMaterialRecord> records;
            if (materialSet)
            {
                for (const auto& entry : materialSet->Materials)
                {
                    auto record = entry.Material;
                    Core::Asset::CookedMaterialStringRef* refs[] = {&record.Albedo, &record.Normal, &record.Arm,
                                                                    &record.Emissive};
                    for (size_t role = 0; role < 4; ++role)
                    {
                        StringRefWire wire;
                        if (!AppendStringReference(entry.Textures[role], stringTable, wire, error))
                        {
                            return false;
                        }
                        *refs[role] = {wire.Offset, wire.Length};
                    }
                    records.push_back(record);
                }
            }
            else
            {
                if (!AppendStringReference(materialReferences.Albedo, stringTable, albedoReference, error) ||
                    !AppendStringReference(materialReferences.Normal, stringTable, normalReference, error) ||
                    !AppendStringReference(materialReferences.Arm, stringTable, armReference, error) ||
                    (materialV1 &&
                     !AppendStringReference(materialV1->Textures[3], stringTable, emissiveReference, error)))
                {
                    return false;
                }
            }

            if (stringTable.size() > UINT32_MAX)
            {
                error = "mesh string table exceeds the NVMESH v0 32-bit size limit";
                return false;
            }

            size_t submeshTableSize = 0, materialTableSize = 0;
            size_t clusterTableSize = 0;
            size_t vertexPayloadSize = 0;
            size_t extraVertexSize = 0;
            size_t indexPayloadSize = 0;
            if (!CheckedMultiply(submeshCount, Format::SubmeshRecordSize, submeshTableSize) ||
                !CheckedMultiply(materialCount, materialRecordSize, materialTableSize) ||
                !CheckedMultiply(clusters.size(), clusterRecordSize, clusterTableSize) ||
                !CheckedMultiply(vertices.size(), Format::VertexRecordSize, vertexPayloadSize) ||
                !CheckedMultiply(vertexExtras.size(), Format::ExtraVertexRecordSize, extraVertexSize) ||
                !CheckedMultiply(indices.size(), sizeof(uint32_t), indexPayloadSize))
            {
                error = "mesh section size overflow";
                return false;
            }

            const size_t submeshTableOffset = Format::HeaderSize;
            size_t materialTableOffset = 0;
            size_t clusterTableOffset = 0;
            size_t stringTableOffset = 0;
            size_t vertexPayloadOffset = 0;
            size_t extraVertexOffset = 0;
            size_t indexPayloadOffset = 0;
            size_t fileSize = 0;
            size_t sectionEnd = 0;
            if (!CheckedAdd(submeshTableOffset, submeshTableSize, sectionEnd) ||
                !AlignUp(sectionEnd, Format::SectionAlignment, materialTableOffset) ||
                !CheckedAdd(materialTableOffset, materialTableSize, sectionEnd) ||
                !AlignUp(sectionEnd, Format::SectionAlignment, clusterTableOffset) ||
                !CheckedAdd(clusterTableOffset, clusterTableSize, sectionEnd) ||
                !AlignUp(sectionEnd, Format::SectionAlignment, stringTableOffset) ||
                !CheckedAdd(stringTableOffset, stringTable.size(), sectionEnd) ||
                !AlignUp(sectionEnd, Format::SectionAlignment, vertexPayloadOffset) ||
                !CheckedAdd(vertexPayloadOffset, vertexPayloadSize, sectionEnd) ||
                (bHasVertexExtras &&
                 (!AlignUp(sectionEnd, Format::SectionAlignment, extraVertexOffset) ||
                  !CheckedAdd(extraVertexOffset, extraVertexSize, sectionEnd))) ||
                !AlignUp(sectionEnd, Format::SectionAlignment, indexPayloadOffset) ||
                !CheckedAdd(indexPayloadOffset, indexPayloadSize, fileSize))
            {
                error = "mesh section offset overflow";
                return false;
            }

            const BoundsSphere totalBounds = CalculateBounds(vertices);
            if (!std::isfinite(totalBounds.CenterX) || !std::isfinite(totalBounds.CenterY) ||
                !std::isfinite(totalBounds.CenterZ) || !std::isfinite(totalBounds.Radius) || totalBounds.Radius < 0.0f)
            {
                error = "mesh total bounds are invalid";
                return false;
            }

            outBytes.assign(fileSize, 0);
            std::memcpy(outBytes.data() + HeaderOffset::Magic,
                        bV1 ? Core::Asset::CookedMeshClusteredFormatV1::Magic : Format::Magic, Format::MagicSize);
            WriteLe32(outBytes, HeaderOffset::HeaderSize, static_cast<uint32_t>(Format::HeaderSize));
            WriteLe16(outBytes, HeaderOffset::VersionMajor,
                      bV1 ? Core::Asset::CookedMeshClusteredFormatV1::VersionMajor : Format::VersionMajor);
            WriteLe16(outBytes, HeaderOffset::VersionMinor,
                      bHasVertexExtras ? Format::VersionMinorVertexExtra : Format::VersionMinor);
            WriteLe32(outBytes, HeaderOffset::EndianMarker, Format::EndianMarker);
            WriteLe32(outBytes, HeaderOffset::VertexRecordSize, static_cast<uint32_t>(Format::VertexRecordSize));
            WriteLe32(outBytes, HeaderOffset::SubmeshRecordSize, static_cast<uint32_t>(Format::SubmeshRecordSize));
            WriteLe32(outBytes, HeaderOffset::MaterialRecordSize, static_cast<uint32_t>(materialRecordSize));
            WriteLe32(outBytes, HeaderOffset::ClusterRecordSize, static_cast<uint32_t>(clusterRecordSize));
            WriteLe32(outBytes, HeaderOffset::StringRefRecordSize, static_cast<uint32_t>(Format::StringRefRecordSize));
            WriteLe64(outBytes, HeaderOffset::FileSize, static_cast<uint64_t>(fileSize));
            WriteLe64(outBytes, HeaderOffset::SubmeshTableOffset, static_cast<uint64_t>(submeshTableOffset));
            WriteLe64(outBytes, HeaderOffset::SubmeshTableSize, submeshTableSize);
            WriteLe64(outBytes, HeaderOffset::MaterialTableOffset, static_cast<uint64_t>(materialTableOffset));
            WriteLe64(outBytes, HeaderOffset::MaterialTableSize, materialTableSize);
            WriteLe64(outBytes, HeaderOffset::ClusterTableOffset, static_cast<uint64_t>(clusterTableOffset));
            WriteLe64(outBytes, HeaderOffset::ClusterTableSize, static_cast<uint64_t>(clusterTableSize));
            WriteLe64(outBytes, HeaderOffset::StringTableOffset, static_cast<uint64_t>(stringTableOffset));
            WriteLe64(outBytes, HeaderOffset::StringTableSize, static_cast<uint64_t>(stringTable.size()));
            WriteLe64(outBytes, HeaderOffset::VertexPayloadOffset, static_cast<uint64_t>(vertexPayloadOffset));
            WriteLe64(outBytes, HeaderOffset::VertexPayloadSize, static_cast<uint64_t>(vertexPayloadSize));
            WriteLe64(outBytes, HeaderOffset::IndexPayloadOffset, static_cast<uint64_t>(indexPayloadOffset));
            WriteLe64(outBytes, HeaderOffset::IndexPayloadSize, static_cast<uint64_t>(indexPayloadSize));
            WriteLe32(outBytes, HeaderOffset::VertexCount, static_cast<uint32_t>(vertices.size()));
            WriteLe32(outBytes, HeaderOffset::IndexCount, static_cast<uint32_t>(indices.size()));
            WriteLe32(outBytes, HeaderOffset::SubmeshCount, static_cast<uint32_t>(submeshCount));
            WriteLe32(outBytes, HeaderOffset::MaterialCount, static_cast<uint32_t>(materialCount));
            WriteLe32(outBytes, HeaderOffset::ClusterCount, static_cast<uint32_t>(clusters.size()));
            WriteLe32(outBytes, HeaderOffset::StringByteCount, static_cast<uint32_t>(stringTable.size()));
            WriteFloat32(outBytes, HeaderOffset::TotalBoundsCenterX, totalBounds.CenterX);
            WriteFloat32(outBytes, HeaderOffset::TotalBoundsCenterY, totalBounds.CenterY);
            WriteFloat32(outBytes, HeaderOffset::TotalBoundsCenterZ, totalBounds.CenterZ);
            WriteFloat32(outBytes, HeaderOffset::TotalBoundsRadius, totalBounds.Radius);
            WriteLe32(outBytes, HeaderOffset::ClusterAlgorithmId, Format::ClusterAlgorithmId);
            WriteLe32(outBytes, HeaderOffset::ClusterAlgorithmVersion, Format::ClusterAlgorithmVersion);
            WriteLe32(outBytes, HeaderOffset::ClusterMaxTriangles, Format::ClusterMaxTriangles);
            WriteLe32(outBytes, HeaderOffset::ClusterMaxVertices, Format::ClusterMaxVertices);
            WriteLe32(outBytes, HeaderOffset::ClusterSettingsFlags, Format::ClusterSettingsFlags);
            if (bHasVertexExtras)
            {
                WriteLe32(outBytes, HeaderOffset::Flags, Format::HeaderFlagVertexExtra);
                WriteLe64(outBytes, HeaderOffset::ExtraVertexOffset, extraVertexOffset);
                WriteLe64(outBytes, HeaderOffset::ExtraVertexSize, extraVertexSize);
            }

            if (materialSet)
            {
                for (size_t i = 0; i < submeshes.size(); ++i)
                {
                    const auto& submesh = submeshes[i];
                    const auto offset = submeshTableOffset + i * Format::SubmeshRecordSize;
                    WriteLe32(outBytes, offset + SubmeshRecordOffset::IndexOffset, submesh.IndexOffset);
                    WriteLe32(outBytes, offset + SubmeshRecordOffset::IndexCount, submesh.IndexCount);
                    WriteLe32(outBytes, offset + SubmeshRecordOffset::VertexOffset, submesh.VertexOffset);
                    WriteLe32(outBytes, offset + SubmeshRecordOffset::VertexCount, submesh.VertexCount);
                    WriteLe32(outBytes, offset + SubmeshRecordOffset::MaterialIndex, submesh.MaterialIndex);
                    WriteLe32(outBytes, offset + SubmeshRecordOffset::ClusterOffset, submesh.ClusterOffset);
                    WriteLe32(outBytes, offset + SubmeshRecordOffset::ClusterCount, submesh.ClusterCount);
                    WriteFloat32(outBytes, offset + SubmeshRecordOffset::BoundsCenterX, submesh.BoundsCenter.X);
                    WriteFloat32(outBytes, offset + SubmeshRecordOffset::BoundsCenterY, submesh.BoundsCenter.Y);
                    WriteFloat32(outBytes, offset + SubmeshRecordOffset::BoundsCenterZ, submesh.BoundsCenter.Z);
                    WriteFloat32(outBytes, offset + SubmeshRecordOffset::BoundsRadius, submesh.BoundsRadius);
                }
            }
            else
            {
                WriteLe32(outBytes, submeshTableOffset + SubmeshRecordOffset::IndexOffset, 0);
                WriteLe32(outBytes, submeshTableOffset + SubmeshRecordOffset::IndexCount,
                          static_cast<uint32_t>(indices.size()));
                WriteLe32(outBytes, submeshTableOffset + SubmeshRecordOffset::VertexOffset, 0);
                WriteLe32(outBytes, submeshTableOffset + SubmeshRecordOffset::VertexCount,
                          static_cast<uint32_t>(vertices.size()));
                WriteLe32(outBytes, submeshTableOffset + SubmeshRecordOffset::MaterialIndex, 0);
                WriteLe32(outBytes, submeshTableOffset + SubmeshRecordOffset::ClusterOffset, 0);
                WriteLe32(outBytes, submeshTableOffset + SubmeshRecordOffset::ClusterCount,
                          static_cast<uint32_t>(clusters.size()));
                WriteFloat32(outBytes, submeshTableOffset + SubmeshRecordOffset::BoundsCenterX, totalBounds.CenterX);
                WriteFloat32(outBytes, submeshTableOffset + SubmeshRecordOffset::BoundsCenterY, totalBounds.CenterY);
                WriteFloat32(outBytes, submeshTableOffset + SubmeshRecordOffset::BoundsCenterZ, totalBounds.CenterZ);
                WriteFloat32(outBytes, submeshTableOffset + SubmeshRecordOffset::BoundsRadius, totalBounds.Radius);
            }

            if (materialSet)
            {
                for (size_t i = 0; i < records.size(); ++i)
                {
                    if (Core::Asset::WriteCookedMaterialRecord(
                            records[i], stringTable.size(),
                            {outBytes.data() + materialTableOffset + i * materialRecordSize, materialRecordSize}) !=
                        Core::Asset::CookedMaterialStatus::Success)
                    {
                        error = "NVMESH v1 material set writer rejected values";
                        return false;
                    }
                }
            }
            else if (materialV1)
            {
                auto material = materialV1->Material;
                material.Albedo = {albedoReference.Offset, albedoReference.Length};
                material.Normal = {normalReference.Offset, normalReference.Length};
                material.Arm = {armReference.Offset, armReference.Length};
                material.Emissive = {emissiveReference.Offset, emissiveReference.Length};
                if (Core::Asset::WriteCookedMaterialRecord(
                        material, stringTable.size(), {outBytes.data() + materialTableOffset, materialRecordSize}) !=
                    Core::Asset::CookedMaterialStatus::Success)
                {
                    error = "NVMESH v1 material writer rejected values";
                    return false;
                }
            }
            else
            {
                WriteStringReference(outBytes, materialTableOffset + MaterialRecordOffset::AlbedoTexture,
                                     albedoReference);
                WriteStringReference(outBytes, materialTableOffset + MaterialRecordOffset::NormalTexture,
                                     normalReference);
                WriteStringReference(outBytes, materialTableOffset + MaterialRecordOffset::ArmTexture, armReference);
            }

            for (size_t clusterIndex = 0; clusterIndex < clusters.size(); ++clusterIndex)
            {
                const MeshCluster& cluster = clusters[clusterIndex];
                const size_t recordOffset = clusterTableOffset + clusterIndex * clusterRecordSize;
                WriteFloat32(outBytes, recordOffset + ClusterRecordOffset::BoundsCenterX, cluster.Bounds.CenterX);
                WriteFloat32(outBytes, recordOffset + ClusterRecordOffset::BoundsCenterY, cluster.Bounds.CenterY);
                WriteFloat32(outBytes, recordOffset + ClusterRecordOffset::BoundsCenterZ, cluster.Bounds.CenterZ);
                WriteFloat32(outBytes, recordOffset + ClusterRecordOffset::BoundsRadius, cluster.Bounds.Radius);
                WriteFloat32(outBytes, recordOffset + ClusterRecordOffset::ConeAxisX, cluster.ConeAxisX);
                WriteFloat32(outBytes, recordOffset + ClusterRecordOffset::ConeAxisY, cluster.ConeAxisY);
                WriteFloat32(outBytes, recordOffset + ClusterRecordOffset::ConeAxisZ, cluster.ConeAxisZ);
                WriteFloat32(outBytes, recordOffset + ClusterRecordOffset::ConeCutoff, cluster.ConeCutoff);
                WriteLe32(outBytes, recordOffset + ClusterRecordOffset::IndexOffset, cluster.IndexOffset);
                WriteLe32(outBytes, recordOffset + ClusterRecordOffset::IndexCount, cluster.IndexCount);
                WriteLe32(outBytes, recordOffset + ClusterRecordOffset::VertexOffset, 0);
                WriteLe32(outBytes, recordOffset + ClusterRecordOffset::VertexCount, cluster.VertexCount);
                WriteLe32(outBytes, recordOffset + ClusterRecordOffset::MaterialIndex, cluster.MaterialIndex);
                WriteLe32(outBytes, recordOffset + ClusterRecordOffset::LODLevel, cluster.LODLevel);
                WriteFloat32(outBytes, recordOffset + ClusterRecordOffset::LODError, cluster.LODError);
                WriteLe32(outBytes, recordOffset + ClusterRecordOffset::ParentStart, cluster.ParentStart);
                WriteLe32(outBytes, recordOffset + ClusterRecordOffset::ParentCount, cluster.ParentCount);
            }

            if (!stringTable.empty())
            {
                std::memcpy(outBytes.data() + stringTableOffset, stringTable.data(), stringTable.size());
            }

            for (size_t vertexIndex = 0; vertexIndex < vertices.size(); ++vertexIndex)
            {
                const MeshVertexPnt& vertex = vertices[vertexIndex];
                const size_t recordOffset = vertexPayloadOffset + vertexIndex * Format::VertexRecordSize;
                WriteFloat32(outBytes, recordOffset + VertexRecordOffset::PositionX, vertex.Position[0]);
                WriteFloat32(outBytes, recordOffset + VertexRecordOffset::PositionY, vertex.Position[1]);
                WriteFloat32(outBytes, recordOffset + VertexRecordOffset::PositionZ, vertex.Position[2]);
                WriteFloat32(outBytes, recordOffset + VertexRecordOffset::NormalX, vertex.Normal[0]);
                WriteFloat32(outBytes, recordOffset + VertexRecordOffset::NormalY, vertex.Normal[1]);
                WriteFloat32(outBytes, recordOffset + VertexRecordOffset::NormalZ, vertex.Normal[2]);
                WriteFloat32(outBytes, recordOffset + VertexRecordOffset::TexCoordU, vertex.TexCoord[0]);
                WriteFloat32(outBytes, recordOffset + VertexRecordOffset::TexCoordV, vertex.TexCoord[1]);
            }

            namespace ExtraOffset = Core::Rendering::MeshVertexExtraOffset;
            for (size_t vertexIndex = 0; vertexIndex < vertexExtras.size(); ++vertexIndex)
            {
                const Core::Rendering::MeshVertexExtra& extra = vertexExtras[vertexIndex];
                const size_t recordOffset = extraVertexOffset + vertexIndex * Format::ExtraVertexRecordSize;
                for (size_t component = 0; component < 4; ++component)
                {
                    WriteLe16(outBytes, recordOffset + ExtraOffset::Tangent + component * sizeof(uint16_t),
                              extra.Tangent[component]);
                    outBytes[recordOffset + ExtraOffset::Color0 + component] = extra.Color0[component];
                }
                for (size_t component = 0; component < 2; ++component)
                {
                    WriteLe16(outBytes, recordOffset + ExtraOffset::TexCoord1 + component * sizeof(uint16_t),
                              extra.TexCoord1[component]);
                }
            }

            for (size_t index = 0; index < indices.size(); ++index)
            {
                WriteLe32(outBytes, indexPayloadOffset + index * sizeof(uint32_t), indices[index]);
            }

            const uint64_t payloadHash =
                ComputeCookedMeshPayloadHash(outBytes.data() + submeshTableOffset, fileSize - submeshTableOffset);
            WriteLe64(outBytes, HeaderOffset::PayloadHash, payloadHash);
            return true;
        }
        bool InspectOptionalNumber(const JsonValue& object, const char* key, double minimum,
            double maximum, double& out)
        {
            const auto value=object.FindMember(key);
            if (!value.IsValid())
            {
                return true;
            }
            if (!value.IsNumber())
            {
                return false;
            }
            const double number=value.AsNumber();
            if (!std::isfinite(number) || number<minimum || number>maximum)
            {
                return false;
            }
            out=number;
            return true;
        }
        template<size_t N>
        bool InspectOptionalFactor(const JsonValue& object,const char* key,double (&out)[N])
        {
            const auto value=object.FindMember(key);
            if (!value.IsValid())
            {
                return true;
            }
            if (!value.IsArray() || value.GetArraySize()!=N)
            {
                return false;
            }
            for (size_t index=0;index<N;++index)
            {
                const auto item=value.GetArrayElement(index);
                if (!item.IsNumber() || !std::isfinite(item.AsNumber()) || item.AsNumber()<0 || item.AsNumber()>1)
                {
                    return false;
                }
                out[index]=item.AsNumber();
            }
            return true;
        }
        bool InspectMaterial(const JsonValue& material,MaterialInspection& out)
        {
            if (!material.IsObject())
            {
                return false;
            }
            const auto pbr=material.FindMember("pbrMetallicRoughness");
            if (pbr.IsValid() && (!pbr.IsObject() || !InspectOptionalFactor(pbr,"baseColorFactor",out.BaseColor) ||
                !InspectOptionalNumber(pbr,"metallicFactor",0,1,out.Metallic) ||
                !InspectOptionalNumber(pbr,"roughnessFactor",0,1,out.Roughness)))
            {
                return false;
            }
            if (!InspectOptionalFactor(material,"emissiveFactor",out.Emissive) ||
                !InspectOptionalNumber(material,"alphaCutoff",0,std::numeric_limits<double>::max(),out.AlphaCutoff))
            {
                return false;
            }
            const auto alpha=material.FindMember("alphaMode");
            if (alpha.IsValid())
            {
                AnsiString mode;
                if (!TryConvertAsciiString(alpha,mode))
                {
                    return false;
                }
                if (mode=="OPAQUE")
                {
                    out.AlphaMode=InspectionAlphaMode::Opaque;
                }
                else if (mode=="MASK")
                {
                    out.AlphaMode=InspectionAlphaMode::Mask;
                }
                else if (mode=="BLEND")
                {
                    out.AlphaMode=InspectionAlphaMode::Blend;
                }
                else
                {
                    return false;
                }
            }
            const auto doubleSided=material.FindMember("doubleSided");
            if (doubleSided.IsValid())
            {
                if (!doubleSided.IsBoolean())
                {
                    return false;
                }
                out.bDoubleSided=doubleSided.AsBool();
            }
            const auto normal=material.FindMember("normalTexture");
            const auto occlusion=material.FindMember("occlusionTexture");
            if ((normal.IsValid() && (!normal.IsObject() || !InspectOptionalNumber(normal,"scale",
                    -std::numeric_limits<double>::max(),std::numeric_limits<double>::max(),out.NormalScale))) ||
                (occlusion.IsValid() && (!occlusion.IsObject() || !InspectOptionalNumber(occlusion,"strength",0,1,out.OcclusionStrength))))
            {
                return false;
            }
            const auto extensions=material.FindMember("extensions");
            if (extensions.IsValid())
            {
                if (!extensions.IsObject())
                {
                    return false;
                }
                const auto emissive=extensions.FindMember("KHR_materials_emissive_strength");
                if (emissive.IsValid() && (!emissive.IsObject() || !InspectOptionalNumber(emissive,"emissiveStrength",
                    0,std::numeric_limits<double>::max(),out.EmissiveStrength)))
                {
                    return false;
                }
            }
            return true;
        }

        bool InspectGltfModelInternal(const uint8_t* sourceBytes,size_t sourceSize,const std::filesystem::path& sourcePath,
            ModelInspection& outInspection,AnsiString& error)
        {
            if (!sourceBytes || sourceSize==0)
            {
                error="inspect input is empty";
                return false;
            }
            Gltf::ContainerView container;
            const auto parsed=Gltf::ParseContainer({sourceBytes,sourceSize},container);
            if ((parsed!=Gltf::ContainerParseResult::Success && parsed!=Gltf::ContainerParseResult::NotGlb) ||
                container.Json.empty() || std::find(container.Json.begin(),container.Json.end(),uint8_t{0})!=container.Json.end())
            {
                error="invalid inspect glTF container";
                return false;
            }
            JsonDocument document;
            if (!JsonDocument::TryParseUtf8(container.Json,document) || !ValidateRequiredExtensions(document.GetRoot(),error))
            {
                error="invalid inspect glTF document";
                return false;
            }
            const auto root=document.GetRoot();
            VariableArray<AccessorInfo> accessors;
            VariableArray<BufferViewInfo> views;
            PrimitiveInfo primitive;
            Gltf::BufferSet buffers;
            VariableArray<MeshVertexPnt> vertices;
            VariableArray<uint32_t> indices;
            if (!ParseAccessors(root,accessors,error) || !ParseBufferViews(root,views,error) ||
                !ParsePrimitive(root,primitive,error) || !ResolveCookBuffers(root,container,sourcePath,buffers,error) ||
                !ExtractMesh(accessors,views,buffers,primitive,vertices,indices,error))
            {
                return false;
            }
            ModelInspection result;
            VariableArray<InspectionVertex> inspectionVertices(vertices.size());
            VariableArray<uint32_t> order(vertices.size()),representatives(vertices.size()),parents(vertices.size());
            for (size_t index=0;index<vertices.size();++index)
            {
                for (size_t axis=0;axis<3;++axis)
                {
                    inspectionVertices[index].Position[axis]=vertices[index].Position[axis];
                    inspectionVertices[index].Normal[axis]=vertices[index].Normal[axis];
                }
            }
            if (!InspectGeometry(inspectionVertices,indices,order,representatives,parents,result.Geometry))
            {
                error="inspect geometry failed";
                return false;
            }
            const auto images=root.FindMember("images");
            if (images.IsValid() && !images.IsArray())
            {
                error="inspect images must be an array";
                return false;
            }
            Gltf::BufferFileContext imageContext{sourcePath};
            for (size_t index=0;index<images.GetArraySize();++index)
            {
                Gltf::ImageSource image;
                if (Gltf::ImageSource::Resolve(root,index,buffers,image)!=Gltf::ImageSourceResult::Success)
                {
                    error="inspect image source is invalid: "+FormatInteger(index);
                    return false;
                }
                VariableArray<uint8_t> fileBytes;
                auto bytes=image.GetBytes(buffers);
                if (image.GetKind()==Gltf::ImageSourceKind::ExternalFile)
                {
                    if (Gltf::ReadBufferFile(image.GetExternalUri(),fileBytes,&imageContext)!=Gltf::ExternalBufferReadResult::Success)
                    {
                        error="inspect image file could not be read: "+FormatInteger(index);
                        return false;
                    }
                    bytes={fileBytes.data(),fileBytes.size()};
                }
                if (image.GetMime()!=Gltf::DataUriMime::Unknown && !Gltf::MatchesEmbeddedImageMime(bytes,image.GetMime()))
                {
                    error="inspect image MIME does not match signature: "+FormatInteger(index);
                    return false;
                }
                ImageInspection inspection;
                const auto status=InspectImage(bytes,inspection);
                if (status!=ImageInspectionStatus::Success)
                {
                    error="inspect image decode failed: image="+FormatInteger(index)+" status="+FormatInteger(static_cast<int>(status));
                    return false;
                }
                result.Images.push_back(inspection);
            }
            const auto materials=root.FindMember("materials");
            if (materials.IsValid() && !materials.IsArray())
            {
                error="inspect materials must be an array";
                return false;
            }
            if (primitive.bHasMaterial && primitive.MaterialIndex>=materials.GetArraySize())
            {
                error="inspect primitive material is out of range";
                return false;
            }
            result.bHasMaterial=primitive.bHasMaterial;
            result.MaterialIndex=primitive.MaterialIndex;
            for (size_t index=0;index<materials.GetArraySize();++index)
            {
                MaterialInspection material;
                if (!InspectMaterial(materials.GetArrayElement(index),material))
                {
                    error="inspect material coefficients are invalid: "+FormatInteger(index);
                    return false;
                }
                result.Materials.push_back(material);
            }
            outInspection=std::move(result);
            return true;
        }

        bool LoadCookImportSettings(const std::filesystem::path& sourcePath,
            const AssetImport::ImportSettingsFileOptions* importOptions,
            AssetImport::LoadedImportSettings& loadedImport, AnsiString& error)
        {
            const AssetImport::ImportSettingsFileOptions automaticImport;
            const auto& effectiveImport = importOptions != nullptr ? *importOptions : automaticImport;
            AssetImport::SettingsFileOutcome outcome;
            // source locator無しの自己完結入力はauto探索だけ省略する。
            if (!sourcePath.empty() || effectiveImport.bRequired || !effectiveImport.OverridePath.empty())
            {
                outcome = AssetImport::LoadImportSettingsFile(
                    sourcePath, effectiveImport, loadedImport);
            }
            if (outcome.Result != AssetImport::SettingsFileResult::Success)
            {
                error = AnsiString("import settings rejected: file=") +
                    FormatInteger(static_cast<int>(outcome.Result)) + " validation=" +
                    FormatInteger(static_cast<int>(outcome.Validation));
                return false;
            }
            return true;
        }

        struct MeshAttribute
        {
            VariableArray<float>* Values;
            uint32_t Width;
        };

        template <typename Result, typename Process>
        bool ProcessCookMesh(VariableArray<MeshVertexPnt>& vertices, VariableArray<uint32_t>& indices,
                             VertexExtraAttributes& extras, VariableArray<float>* sourceNormals,
                             VariableArray<MeshRepairGroup>* groups, Result& processed, Process process)
        {
            static_assert(offsetof(MeshVertexPnt, Position) == offsetof(MeshRepairVertex, Position) &&
                          offsetof(MeshVertexPnt, Normal) == offsetof(MeshRepairVertex, Normal) &&
                          offsetof(MeshVertexPnt, TexCoord) == offsetof(MeshRepairVertex, TexCoord));
            VariableArray<MeshRepairVertex> source(vertices.size());
            for (size_t i = 0; i < vertices.size(); ++i)
            {
                source[i] = std::bit_cast<MeshRepairVertex>(vertices[i]);
            }

            MeshRepairInput input;
            input.Vertices = source;
            input.Indices = indices;
            if (groups)
            {
                input.Groups = *groups;
            }
            // 属性の継ぎ目を残すため、存在する属性だけを頂点ごとに並べて比較する。
            const MeshAttribute attributes[] = {
                {&extras.Tangents, 4}, {&extras.Colors, 4}, {&extras.TexCoords1, 2}, {sourceNormals, 3}};
            for (const auto& attribute : attributes)
            {
                if (attribute.Values && !attribute.Values->empty())
                {
                    input.ExtraAttributeStride += attribute.Width;
                }
            }
            const size_t stride = input.ExtraAttributeStride;
            VariableArray<float> packed(vertices.size() * stride);
            size_t offset = 0;
            for (const auto& [values, width] : attributes)
            {
                if (!values || values->empty())
                {
                    continue;
                }
                for (size_t i = 0; i < vertices.size(); ++i)
                {
                    std::copy_n(values->data() + i * width, width, packed.data() + i * stride + offset);
                }
                offset += width;
            }
            input.ExtraAttributes = packed;

            if (!process(input, processed))
            {
                return false;
            }
            vertices.resize(processed.Vertices.size());
            for (size_t i = 0; i < vertices.size(); ++i)
            {
                vertices[i] = std::bit_cast<MeshVertexPnt>(processed.Vertices[i]);
            }
            indices = std::move(processed.Indices);
            if (groups)
            {
                *groups = std::move(processed.Groups);
            }
            offset = 0;
            for (const auto& [values, width] : attributes)
            {
                if (!values || values->empty())
                {
                    continue;
                }
                values->resize(vertices.size() * width);
                for (size_t i = 0; i < vertices.size(); ++i)
                {
                    const size_t start = processed.VertexSources[i] * stride + offset;
                    std::copy_n(packed.data() + start, width, values->data() + i * width);
                }
                offset += width;
            }
            return true;
        }

        bool RepairCookMesh(VariableArray<MeshVertexPnt>& vertices, VariableArray<uint32_t>& indices,
                            const AssetImport::MeshRepairImportSettings& repair, AnsiStringView logicalPath,
                            MeshCookResult& result, AnsiString& error,
                            VertexExtraAttributes& extras, VariableArray<float>& sourceNormals,
                            VariableArray<MeshRepairGroup>* groups = nullptr)
        {
            MeshRepairOptions options;
            options.bWeld = repair.bWeld;
            options.bRemoveDegenerate = repair.bRemoveDegenerate;
            options.bRebuildInvalidNormals = repair.RecomputeNormals == AssetImport::NormalRepairMode::Invalid;
            options.bDropSmallComponents = repair.bDropSmallComponents;
            options.MaxComponentTriangles = repair.MaxComponentTriangles;
            options.MaxComponentAreaRatio = repair.MaxComponentAreaRatio;
            MeshRepairResult repaired;
            AnsiString reason;
            const auto run = [&](const MeshRepairInput& input, MeshRepairResult& output)
            {
                return RepairMesh(input, options, output, reason);
            };
            if (!ProcessCookMesh(vertices, indices, extras, &sourceNormals, groups, repaired, run))
            {
                error = AnsiString("メッシュの修復に失敗しました: ") + reason;
                return false;
            }

            result.bRepaired = true;
            result.Repair = repaired.Report;
            const auto& report = result.Repair;
            const auto& in = report.Input;
            const auto& out = report.Output;
            std::fprintf(stderr,
                         "MESH_REPAIR asset=%.*s triangles_in=%u triangles_out=%u vertices_in=%u vertices_out=%u "
                         "components_in=%u components_out=%u boundary_edges_in=%llu boundary_edges_out=%llu "
                         "non_manifold_edges_in=%llu non_manifold_edges_out=%llu rebuilt_normals=%u "
                         "unresolved_normals=%u removed_degenerate=%u removed_duplicate=%u removed_triangle_area=%.9g "
                         "removed_components=%u removed_component_triangles=%u removed_component_area=%.9g\n",
                         static_cast<int>(std::min<size_t>(logicalPath.size(), std::numeric_limits<int>::max())),
                         logicalPath.data(), in.TriangleCount, out.TriangleCount,
                         in.VertexCount, out.VertexCount, in.ComponentCount, out.ComponentCount,
                         static_cast<unsigned long long>(in.BoundaryEdgeCount),
                         static_cast<unsigned long long>(out.BoundaryEdgeCount),
                         static_cast<unsigned long long>(in.NonManifoldEdgeCount),
                         static_cast<unsigned long long>(out.NonManifoldEdgeCount),
                         report.RebuiltNormalCount, report.UnresolvedNormalCount, report.RemovedDegenerateTriangleCount,
                         report.RemovedDuplicateTriangleCount, report.RemovedTriangleArea, report.RemovedComponentCount,
                         report.RemovedComponentTriangleCount, report.RemovedComponentArea);
            return true;
        }

        bool ResolveCollisionHash(uint64_t gltfSourceHash, const AssetImport::ImportSettings& settings,
                                  bool& requested, uint64_t& sourceHash, AnsiString& error)
        {
            requested = IsCollisionCookRequested(settings);
            if (requested && !ComputeCollisionCookSourceHash(gltfSourceHash, settings, sourceHash))
            {
                error = "衝突形状の入力ハッシュを計算できませんでした。";
                return false;
            }
            return true;
        }

        bool CookMeshCollision(const VariableArray<MeshVertexPnt>& vertices, const VariableArray<uint32_t>& indices,
                               const JsonValue& root, Core::Container::Span<const PrimitiveInfo> primitives,
                               Core::Container::Span<const MeshRepairGroup> ranges,
                               uint64_t gltfSourceHash, const AssetImport::ImportSettings& settings,
                               AnsiStringView logicalPath, bool bCollisionOnly, CollisionCookResult& out, AnsiString& error)
        {
            bool requested = false;
            uint64_t sourceHash = 0;
            if (!ResolveCollisionHash(gltfSourceHash, settings, requested, sourceHash, error))
            {
                return false;
            }
            if (!requested)
            {
                if (bCollisionOnly)
                {
                    error = "衝突形状を作るには、取り込み設定の collision.mode に none 以外の形状を指定してください。";
                    return false;
                }
                return true;
            }

            VariableArray<float> positions(vertices.size() * 3);
            for (size_t i = 0; i < vertices.size(); ++i)
            {
                std::copy_n(vertices[i].Position, 3, positions.data() + i * 3);
            }
            CollisionFitInput input;
            input.Positions = positions;
            input.Indices = indices;
            VariableArray<uint32_t> collisionIndices;
            size_t compared = 0, reversed = 0;
            VariableArray<uint16_t> surfaces;
            VariableArray<String> names;
            if (settings.Collision.Mode == AssetImport::CollisionImportMode::TriangleMesh)
            {
                const auto& mesh = settings.Collision.TriangleMesh;
                AssetImport::SourceMaterialCatalog catalog;
                if (AssetImport::ReadSourceMaterialCatalog(root, catalog) != AssetImport::SettingsResult::Success)
                {
                    error = "衝突形状の材質名を読み取れません。glTF の materials を確認してください。";
                    return false;
                }
                for (const auto& mapping : mesh.Surfaces)
                {
                    const auto& key = mapping.first;
                    if (std::none_of(catalog.begin(), catalog.end(), [&](const auto& material) { return material.Name == key; }))
                    {
                        error = "collision.triangleMesh.surfaces のキー「";
                        for (uint8_t byte : key)
                        {
                            if (byte == 0)
                            {
                                error += "\\u0000";
                            }
                            else
                            {
                                error += static_cast<char>(byte);
                            }
                        }
                        error += "」に一致する材質がありません。glTF の materials にある名前に直すか、キーを削除してください。";
                        return false;
                    }
                }

                // 修復で空になった範囲も元の primitive と同じ番号で参照する。
                surfaces.resize(indices.size() / 3);
                for (size_t i = 0; i < primitives.size(); ++i)
                {
                    const auto& primitive = primitives[i];
                    const AnsiString* name = &mesh.Surface;
                    if (primitive.bHasMaterial)
                    {
                        if (primitive.MaterialIndex >= catalog.size())
                        {
                            error = "glTF の primitive の material が materials の範囲外です。";
                            return false;
                        }
                        const auto found = mesh.Surfaces.find(catalog[primitive.MaterialIndex].Name);
                        if (found != mesh.Surfaces.end())
                        {
                            name = &found->second;
                        }
                    }
                    const auto found = std::find(names.begin(), names.end(), *name);
                    const auto surface = static_cast<uint16_t>(found - names.begin());
                    if (found == names.end())
                    {
                        names.push_back(*name);
                    }
                    const size_t first = ranges.empty() ? 0 : ranges[i].IndexStart / 3;
                    const size_t count = ranges.empty() ? surfaces.size() : ranges[i].IndexCount / 3;
                    std::fill_n(surfaces.begin() + first, count, surface);
                }

                // 描画では索引順の外積と逆の側が表になる。衝突用は全ての面で外積を表に向ける。
                collisionIndices = indices;
                for (size_t i = 0; i < collisionIndices.size(); i += 3)
                {
                    std::swap(collisionIndices[i + 1], collisionIndices[i + 2]);

                    // 頂点法線は滑らかに見せるために面の向きとずれるので、モデル全体の警告にだけ使う。
                    const auto& a = vertices[collisionIndices[i]];
                    const auto& b = vertices[collisionIndices[i + 1]];
                    const auto& c = vertices[collisionIndices[i + 2]];
                    double ab[3], ac[3], normal[3];
                    for (size_t axis = 0; axis < 3; ++axis)
                    {
                        ab[axis] = static_cast<double>(b.Position[axis]) - a.Position[axis];
                        ac[axis] = static_cast<double>(c.Position[axis]) - a.Position[axis];
                        normal[axis] = static_cast<double>(a.Normal[axis]) + b.Normal[axis] + c.Normal[axis];
                    }
                    const double x = ab[1] * ac[2] - ab[2] * ac[1];
                    const double y = ab[2] * ac[0] - ab[0] * ac[2];
                    const double z = ab[0] * ac[1] - ab[1] * ac[0];
                    if ((normal[0] == 0.0 && normal[1] == 0.0 && normal[2] == 0.0) ||
                        (x == 0.0 && y == 0.0 && z == 0.0))
                    {
                        continue;
                    }
                    ++compared;
                    if (x * normal[0] + y * normal[1] + z * normal[2] < 0.0)
                    {
                        ++reversed;
                    }
                }
                input.Indices = collisionIndices;
            }
            if (!CookCollisionShapes(input, settings.Collision, logicalPath, out, error, {surfaces, names}))
            {
                return false;
            }
            if (reversed > compared / 2)
            {
                std::fprintf(stderr,
                             "AssetCook warning: asset=%.*s 比較できた三角形の過半数で、面の向きが頂点法線の和と逆です。"
                             "描画でも裏返って見えるはずです。mesh.winding を見直してください。"
                             "axes.mirrorX で左右を反転する場合は auto を指定してください。\n",
                             static_cast<int>(logicalPath.size()), logicalPath.data());
            }
            out.SourceHash = sourceHash;
            return true;
        }

        bool SimplifyCookMesh(VariableArray<MeshVertexPnt>& vertices, VariableArray<uint32_t>& indices,
                              const AssetImport::MeshLodImportSettings& lod, AnsiStringView logicalPath,
                              MeshCookResult& result, AnsiString& error, VertexExtraAttributes& extras,
                              VariableArray<MeshRepairGroup>* groups = nullptr)
        {
            MeshSimplifyOptions options;
            options.TargetTriangles = lod.TargetTriangles;
            options.TargetRatio = lod.TargetRatio;
            options.MaxError = lod.MaxError;
            options.NormalWeight = lod.NormalWeight;
            options.TexCoordWeight = lod.UvWeight;
            options.bLockBoundary = lod.bLockBoundary;
            options.bPermissive = lod.bPermissive;
            MeshSimplifyResult simplified;
            AnsiString reason;
            const auto run = [&](const MeshRepairInput& input, MeshSimplifyResult& output)
            {
                const auto start = std::chrono::steady_clock::now();
                if (!SimplifyMesh(input, options, output, reason))
                {
                    return false;
                }
                output.Report.Milliseconds = static_cast<uint32_t>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start)
                        .count());
                return true;
            };
            if (!ProcessCookMesh(vertices, indices, extras, nullptr, groups, simplified, run))
            {
                error = AnsiString("メッシュの簡略化に失敗しました: ") + reason;
                return false;
            }

            result.bSimplified = true;
            result.Simplify = simplified.Report;
            const auto& report = result.Simplify;
            const auto& in = report.Input;
            const auto& out = report.Output;
            const int pathLength = static_cast<int>(std::min<size_t>(logicalPath.size(), std::numeric_limits<int>::max()));
            std::fprintf(stderr,
                         "MESH_SIMPLIFY asset=%.*s target=%u reached=%d triangles_in=%u triangles_out=%u "
                         "vertices_in=%u vertices_out=%u components_in=%u components_out=%u "
                         "boundary_edges_in=%llu boundary_edges_out=%llu non_manifold_edges_in=%llu "
                         "non_manifold_edges_out=%llu error_relative=%.9g error_absolute=%.9g "
                         "max_normal_angle_degrees=%.9g max_uv_distance=%.9g milliseconds=%u\n",
                         pathLength, logicalPath.data(), report.TargetTriangleCount, report.ReachedTarget() ? 1 : 0,
                         in.TriangleCount, out.TriangleCount, in.VertexCount, out.VertexCount,
                         in.ComponentCount, out.ComponentCount,
                         static_cast<unsigned long long>(in.BoundaryEdgeCount),
                         static_cast<unsigned long long>(out.BoundaryEdgeCount),
                         static_cast<unsigned long long>(in.NonManifoldEdgeCount),
                         static_cast<unsigned long long>(out.NonManifoldEdgeCount),
                         report.ErrorRelative, report.ErrorAbsolute, report.MaxNormalAngleDegrees,
                         report.MaxTexCoordDistance, report.Milliseconds);
            if (report.HasCrack())
            {
                std::fprintf(stderr, "MESH_SIMPLIFY_CRACK asset=%.*s boundary_edges_in=%llu boundary_edges_out=%llu\n",
                             pathLength, logicalPath.data(), static_cast<unsigned long long>(in.BoundaryEdgeCount),
                             static_cast<unsigned long long>(out.BoundaryEdgeCount));
            }
            return true;
        }

        bool CookMultiPrimitiveV1(const JsonValue& root, const Gltf::BufferSet& buffers,
                                  const std::filesystem::path& sourcePath, AnsiStringView logicalPath,
                                  uint64_t gltfSourceHash, const AssetImport::ImportSettingsFileOptions* importOptions,
                                  const VariableArray<AccessorInfo>& accessors,
                                  const VariableArray<BufferViewInfo>& bufferViews, MeshCookResult& out,
                                  AnsiString& error, bool bCollisionOnly)
        {
            VariableArray<PrimitiveInfo> primitives;
            VariableArray<uint64_t> keys;
            MeshMaterialV1SetPlan materials;
            if (!ParsePrimitiveSet(root, primitives, keys, error) ||
                !PrepareMeshMaterialV1Set(root, buffers, sourcePath, logicalPath, keys, gltfSourceHash, importOptions,
                                          materials, error))
            {
                return false;
            }
            const auto& repair = materials.Import.Settings.Geometry.Repair;
            const auto& lod = materials.Import.Settings.Geometry.Lod;
            VariableArray<MeshRepairGroup> ranges;
            SourceNormals sourceNormals;
            VertexExtraAttributes extras;
            VariableArray<MeshVertexPnt> vertices;
            VariableArray<uint32_t> indices;
            for (const auto& primitive : primitives)
            {
                VariableArray<MeshVertexPnt> localVertices;
                VariableArray<uint32_t> localIndices;
                if (!ExtractMesh(accessors, bufferViews, buffers, primitive, localVertices, localIndices, error,
                                 repair.bRequested ? &sourceNormals : nullptr))
                {
                    return false;
                }
                if (localVertices.size() > UINT32_MAX - vertices.size() ||
                    localIndices.size() > UINT32_MAX - indices.size())
                {
                    error = "NVMESH v1 combined geometry exceeds 32-bit limits";
                    return false;
                }
                MeshRepairGroup range{static_cast<uint32_t>(vertices.size()),
                                      static_cast<uint32_t>(localVertices.size()), static_cast<uint32_t>(indices.size()),
                                      static_cast<uint32_t>(localIndices.size())};
                if ((repair.bRequested || lod.bRequested) &&
                    !ExtractVertexExtraAttributes(accessors, bufferViews, buffers, primitive, range.VertexStart,
                                                  extras, error))
                {
                    return false;
                }
                vertices.insert(vertices.end(), localVertices.begin(), localVertices.end());
                for (uint32_t index : localIndices)
                {
                    indices.push_back(range.VertexStart + index);
                }
                ranges.push_back(range);
            }
            if (vertices.size() > SIZE_MAX / sizeof(MeshVertexPnt))
            {
                error = "NVMESH v1 vertex byte size overflow";
                return false;
            }
            const AssetImport::ImportVertexLayout layout{sizeof(MeshVertexPnt), offsetof(MeshVertexPnt, Position),
                                                         offsetof(MeshVertexPnt, Normal),
                                                         offsetof(MeshVertexPnt, TexCoord)};
            const auto nodeTransform = Gltf::ResolveMeshNodeTransform(root, 0);
            const auto nodeResult = Gltf::BakeMeshNodeTransform(nodeTransform,
                {reinterpret_cast<uint8_t*>(vertices.data()), vertices.size() * sizeof(MeshVertexPnt)},
                vertices.size(), layout, indices);
            if (nodeResult != Gltf::NodeTransformResult::Success)
            {
                error = AnsiString("glTF node transform rejected: ") + Gltf::NodeTransformResultName(nodeResult);
                return false;
            }
            if (!sourceNormals.Prepare(vertices, repair, error))
            {
                return false;
            }
            if (materials.Import.bPresent)
            {
                const auto transformed = AssetImport::ApplyImportTransform(
                    {reinterpret_cast<uint8_t*>(vertices.data()), vertices.size() * sizeof(MeshVertexPnt)},
                    vertices.size(), layout, indices, materials.Import.Settings.Geometry);
                if (transformed.Result != AssetImport::TransformResult::Success)
                {
                    error = "NVMESH v1 combined import transform rejected";
                    return false;
                }
            }
            MeshCookResult result;
            if (repair.bRequested && !RepairCookMesh(vertices, indices, repair, logicalPath, result, error,
                                                      extras, sourceNormals.Values, &ranges))
            {
                return false;
            }
            if (!CookMeshCollision(vertices, indices, root, primitives, ranges, gltfSourceHash,
                                   materials.Import.Settings.Geometry, logicalPath,
                                   bCollisionOnly, result.Collision, error))
            {
                return false;
            }
            if (bCollisionOnly)
            {
                out = std::move(result);
                return true;
            }
            if (lod.bRequested && !SimplifyCookMesh(vertices, indices, lod, logicalPath, result, error, extras, &ranges))
            {
                return false;
            }
            if (std::any_of(materials.Materials.begin(), materials.Materials.end(),
                            [](const auto& material)
                            {
                                return material.Sidedness == AssetImport::DoubleSidedSetting::Auto;
                            }))
            {
                // 材質で分割された閉曲面を開口と誤認しないよう、mesh全体で溶接する。
                VariableArray<InspectionVertex> inspect(vertices.size());
                for (size_t i = 0; i < vertices.size(); ++i)
                {
                    for (size_t axis = 0; axis < 3; ++axis)
                    {
                        inspect[i].Position[axis] = vertices[i].Position[axis];
                        inspect[i].Normal[axis] = vertices[i].Normal[axis];
                    }
                }
                VariableArray<uint32_t> order(vertices.size()), representatives(vertices.size()),
                    parents(vertices.size());
                VariableArray<GeometryClosureEdge> edges(indices.size());
                GeometryClosureInspection closed;
                if (!InspectGeometryClosure(inspect, indices, order, representatives, parents, edges, materials.Closure,
                                            closed))
                {
                    error = "NVMESH v1 combined geometry closure analysis failed";
                    return false;
                }
                if (!closed.bAlmostClosed)
                {
                    for (auto& material : materials.Materials)
                    {
                        if (material.Sidedness == AssetImport::DoubleSidedSetting::Auto)
                        {
                            material.Material.Flags |= Core::Asset::CookedMaterialFormatV1::DoubleSided;
                        }
                    }
                }
            }
            VariableArray<MeshCluster> clusters;
            VariableArray<uint32_t> finalIndices;
            VariableArray<Core::Asset::CookedMeshSubmesh> submeshes;
            for (size_t i = 0; i < ranges.size(); ++i)
            {
                const auto& range = ranges[i];
                if (range.IndexCount == 0)
                {
                    continue;
                }
                const auto& primitive = primitives[i];
                const uint64_t key = primitive.bHasMaterial ? primitive.MaterialIndex : ImplicitMeshMaterialIndex;
                const auto slot = std::lower_bound(keys.begin(), keys.end(), key) - keys.begin();
                const VariableArray<MeshVertexPnt> boundedVertices(
                    vertices.begin() + range.VertexStart, vertices.begin() + range.VertexStart + range.VertexCount);
                VariableArray<uint32_t> sourceIndices(indices.begin() + range.IndexStart,
                                                      indices.begin() + range.IndexStart + range.IndexCount);
                for (auto& index : sourceIndices)
                {
                    index -= range.VertexStart;
                }
                VariableArray<MeshCluster> coarseClusters, localClusters;
                VariableArray<uint32_t> coarseIndices, localIndices;
                MeshClusterizer::Clusterize(boundedVertices.data(), range.VertexCount, sizeof(MeshVertexPnt),
                                            sourceIndices.data(), static_cast<uint32_t>(sourceIndices.size()),
                                            coarseClusters, coarseIndices);
                if (!ValidateCoarseClusters(sourceIndices, coarseClusters, coarseIndices, range.VertexCount, error) ||
                    !RefineClusters(boundedVertices, coarseClusters, coarseIndices, localClusters, localIndices,
                                    error) ||
                    !ValidateFinalClusters(coarseIndices, localClusters, localIndices, range.VertexCount, error))
                {
                    return false;
                }
                if (localClusters.size() > UINT32_MAX - clusters.size() ||
                    localIndices.size() > UINT32_MAX - finalIndices.size())
                {
                    error = "NVMESH v1 combined cluster counts overflow";
                    return false;
                }
                const auto bounds = CalculateBounds(boundedVertices);
                Core::Asset::CookedMeshSubmesh submesh;
                submesh.IndexOffset = static_cast<uint32_t>(finalIndices.size());
                submesh.IndexCount = static_cast<uint32_t>(localIndices.size());
                submesh.VertexCount = static_cast<uint32_t>(vertices.size());
                submesh.MaterialIndex = static_cast<uint32_t>(slot);
                submesh.ClusterOffset = static_cast<uint32_t>(clusters.size());
                submesh.ClusterCount = static_cast<uint32_t>(localClusters.size());
                submesh.BoundsCenter = {bounds.CenterX, bounds.CenterY, bounds.CenterZ};
                submesh.BoundsRadius = bounds.Radius;
                for (auto& cluster : localClusters)
                {
                    cluster.IndexOffset += submesh.IndexOffset;
                    cluster.VertexCount = submesh.VertexCount;
                    cluster.MaterialIndex = submesh.MaterialIndex;
                    clusters.push_back(cluster);
                }
                for (uint32_t index : localIndices)
                {
                    finalIndices.push_back(range.VertexStart + index);
                }
                submeshes.push_back(submesh);
            }
            if (!BuildNvmeshBytes(vertices, clusters, finalIndices, {}, result.NvmeshBytes, error, nullptr, &materials,
                                  submeshes))
            {
                return false;
            }
            const auto parsed =
                ParseCookedMesh(AssetBlob::CopyBytes(result.NvmeshBytes, "AssetCook multi mesh validation"));
            if (!parsed.Succeeded())
            {
                error = "generated multi NVMESH failed self-validation: status=" +
                        FormatInteger(static_cast<int>(parsed.Status));
                return false;
            }
            result.VersionMajor = 1;
            result.SourceHash = materials.SourceHash;
            result.ImportSettingsHash = materials.SettingsHash;
            result.bHasImportSettings = materials.Import.bPresent;
            result.ImportSettingsPath = std::move(materials.Import.Path);
            result.DuplicateMaterialNameGroups = materials.DuplicateMaterialNameGroups;
            result.FirstDuplicateMaterialIndex = materials.FirstDuplicateMaterialIndex;
            result.SecondDuplicateMaterialIndex = materials.SecondDuplicateMaterialIndex;
            result.EmbeddedImages = std::move(materials.Images);
            result.VertexCount = static_cast<uint32_t>(vertices.size());
            result.IndexCount = static_cast<uint32_t>(finalIndices.size());
            result.ClusterCount = static_cast<uint32_t>(clusters.size());
            out = std::move(result);
            return true;
        }

        constexpr auto LegacySkeletalCollisionError =
            "旧 NVSKEL の cook は取り込み設定の collision に対応していません。--rig-split(NVSKEL v1)で cook してください。";

        bool FingerprintModelCookSourceInternal(const uint8_t* sourceBytes, size_t sourceSize,
            AnsiStringView format, const std::filesystem::path& sourcePath, AnsiStringView logicalPath,
            ModelCookFingerprint& outResult, AnsiString& error,
            const AssetImport::ImportSettingsFileOptions* importOptions,
            const Core::Skeletal::SkeletalGltfDecodeOptions* decodeOptions)
        {
            if (format != SupportedMeshFormat && format != SupportedMeshFormatV1 && format != SupportedSkeletalFormat)
            {
                error = "unsupported model fingerprint format";
                return false;
            }
            const Core::Skeletal::SkeletalGltfDecodeOptions options = decodeOptions ? *decodeOptions : Core::Skeletal::SkeletalGltfDecodeOptions{};
            if ((format != SupportedSkeletalFormat && decodeOptions != nullptr) ||
                !Core::Skeletal::IsValidSkeletalGltfDecodeOptions(options))
            {
                error = "骨格import指定が不正、または静的meshには対応していません";
                return false;
            }
            if (!sourceBytes || sourceSize==0)
            {
                error = "glTF source input is empty";
                return false;
            }
            Gltf::ContainerView container;
            const auto parsed = Gltf::ParseContainer({sourceBytes,sourceSize},container);
            if ((parsed != Gltf::ContainerParseResult::Success && parsed != Gltf::ContainerParseResult::NotGlb) ||
                container.Json.empty() || std::find(container.Json.begin(),container.Json.end(),uint8_t{0})!=container.Json.end())
            {
                error = "invalid glTF container for fingerprint";
                return false;
            }
            if (!ValidateRelativePath(logicalPath,"model logical path",error))
            {
                return false;
            }
            JsonDocument document;
            if (!JsonDocument::TryParseUtf8(container.Json,document) || !ValidateRequiredExtensions(document.GetRoot(),error))
            {
                error = "invalid glTF document for fingerprint";
                return false;
            }
            const auto root = document.GetRoot();
            Gltf::BufferSet buffers;
            if (!ResolveCookBuffers(root, container, sourcePath, buffers, error))
            {
                return false;
            }
            const uint64_t gltfSourceHash = ComputeGltfSourceHash(sourceBytes, sourceSize, buffers);
            if (format == SupportedMeshFormatV1)
            {
                if (HasMultiplePrimitives(root))
                {
                    VariableArray<PrimitiveInfo> primitives;
                    VariableArray<uint64_t> keys;
                    MeshMaterialV1SetPlan materials;
                    if (!ParsePrimitiveSet(root, primitives, keys, error) ||
                        !PrepareMeshMaterialV1Set(root, buffers, sourcePath, logicalPath, keys, gltfSourceHash,
                                                  importOptions, materials, error))
                    {
                        return false;
                    }
                    ModelCookFingerprint result;
                    if (!ResolveCollisionHash(gltfSourceHash, materials.Import.Settings.Geometry, result.bHasCollision,
                                              result.CollisionSourceHash, error))
                    {
                        return false;
                    }
                    result.SourceHash = materials.SourceHash;
                    result.ImportSettingsHash = materials.SettingsHash;
                    result.bHasImportSettings = materials.Import.bPresent;
                    result.ImportSettingsPath = std::move(materials.Import.Path);
                    result.DuplicateMaterialNameGroups = materials.DuplicateMaterialNameGroups;
                    result.FirstDuplicateMaterialIndex = materials.FirstDuplicateMaterialIndex;
                    result.SecondDuplicateMaterialIndex = materials.SecondDuplicateMaterialIndex;
                    for (auto& image : materials.Images)
                    {
                        result.EmbeddedImages.push_back({image.ImageIndex, std::move(image.LogicalPath),
                                                         std::move(image.Format), image.SourceHash});
                    }
                    outResult = std::move(result);
                    return true;
                }
                PrimitiveInfo primitive;
                MeshMaterialV1Plan material;
                if (!ParsePrimitive(root, primitive, error) ||
                    !PrepareMeshMaterialV1(
                        root, buffers, sourcePath, logicalPath, primitive.bHasMaterial, primitive.MaterialIndex,
                        gltfSourceHash, importOptions, material, error))
                {
                    return false;
                }
                ModelCookFingerprint result;
                if (!ResolveCollisionHash(gltfSourceHash, material.Import.Settings.Geometry, result.bHasCollision,
                                          result.CollisionSourceHash, error))
                {
                    return false;
                }
                result.SourceHash = material.SourceHash;
                result.ImportSettingsHash = material.SettingsHash;
                result.bHasImportSettings = material.Import.bPresent;
                result.ImportSettingsPath = material.Import.Path;
                result.DuplicateMaterialNameGroups = material.Resolved.DuplicateNameGroups;
                result.FirstDuplicateMaterialIndex = material.Resolved.FirstDuplicateMaterialIndex;
                result.SecondDuplicateMaterialIndex = material.Resolved.SecondDuplicateMaterialIndex;
                for (auto& image : material.Images)
                {
                    result.EmbeddedImages.push_back(
                        {image.ImageIndex, std::move(image.LogicalPath), std::move(image.Format), image.SourceHash});
                }
                outResult = std::move(result);
                return true;
            }
            AssetImport::LoadedImportSettings settings;
            if (!LoadCookImportSettings(sourcePath,importOptions,settings,error))
            {
                return false;
            }
            if (format==SupportedSkeletalFormat && IsCollisionCookRequested(settings.Settings))
            {
                error = LegacySkeletalCollisionError;
                return false;
            }
            if (format==SupportedSkeletalFormat && settings.bPresent &&
                !AssetImport::SupportsSkeletalScaleImport(settings.Settings))
            {
                error = "skeletal import supports only uniform scale/fit; axes, mirror, origin and mesh changes are unsupported";
                return false;
            }
            if (format==SupportedSkeletalFormat)
            {
                if (options.MorphPolicy == Core::Skeletal::SkeletalMorphPolicy::Reject && Gltf::HasMorphData(root))
                {
                    error = "骨格morphは既定で拒否します。除去する場合は明示Dropが必要です";
                    return false;
                }
                const auto meshes = root.FindMember("meshes");
                if (!meshes.IsArray() || meshes.GetArraySize() != 1)
                {
                    error = "骨格mesh数は1件である必要があります";
                    return false;
                }
                const auto primitives = meshes.GetArrayElement(0).FindMember("primitives");
                if (!primitives.IsArray() || primitives.GetArraySize() == 0 || primitives.GetArraySize() > Core::Skeletal::MaximumSubmeshCount)
                {
                    error = "骨格primitive数は1〜8件である必要があります";
                    return false;
                }
                for (size_t primitiveIndex = 0; primitiveIndex < primitives.GetArraySize(); ++primitiveIndex)
                {
                    const auto attributes = primitives.GetArrayElement(primitiveIndex).FindMember("attributes");
                    if (options.InfluencePolicy == Core::Skeletal::SkeletalInfluencePolicy::Strict)
                    {
                        const auto strict = Core::Skeletal::ValidateStrictInfluenceAttributes(attributes);
                        if (strict != Core::Skeletal::StrictInfluenceStatus::Success)
                        {
                            error = "skeletal strict influences rejected: status=" + FormatInteger(static_cast<int>(strict));
                            return false;
                        }
                    }
                    else
                    {
                        VariableArray<Core::Skeletal::SkeletalInfluenceSet> sets;
                        if (Core::Skeletal::CollectSkeletalInfluenceSets(attributes, sets) != Core::Skeletal::InfluenceSetCollectionStatus::Success)
                        {
                            error = "骨格のjoint/weightセット記述が不正です";
                            return false;
                        }
                    }
                }
            }

            ModelCookFingerprint result;
            if (!ResolveCollisionHash(gltfSourceHash, settings.Settings, result.bHasCollision,
                                      result.CollisionSourceHash, error))
            {
                return false;
            }
            if (format==SupportedMeshFormat)
            {
                PrimitiveInfo primitive;
                MaterialReferences references;
                VariableArray<MeshEmbeddedImage> images;
                if (!ParsePrimitive(root,primitive,error) ||
                    !ResolveMaterialReferences(root, primitive, logicalPath, buffers, sourcePath, importOptions,
                                               !importOptions || !importOptions->bReferenceExternalModelImages,
                                               images, references, error))
                {
                    return false;
                }
                for (auto& image : images)
                {
                    AppendCookedImageIndices(image.ImageIndex, result.CookedImages);
                    ModelImageFingerprint metadata;
                    metadata.ImageIndex=image.ImageIndex;
                    metadata.LogicalPath=std::move(image.LogicalPath);
                    metadata.Format=std::move(image.Format);
                    metadata.SourceHash=image.SourceHash;
                    result.EmbeddedImages.push_back(std::move(metadata));
                }
                auto& cookedImages = result.CookedImages;
                std::sort(cookedImages.begin(), cookedImages.end());
                cookedImages.erase(std::unique(cookedImages.begin(), cookedImages.end()), cookedImages.end());
                std::sort(result.EmbeddedImages.begin(),result.EmbeddedImages.end(),[](const auto& a,const auto& b)
                {
                    return a.ImageIndex<b.ImageIndex;
                });
            }
            const auto hash = AssetImport::AppendImportSettingsHash(
                gltfSourceHash,settings.bPresent,settings.Settings);
            if (!hash.bValid)
            {
                error = "invalid import settings hash";
                return false;
            }
            const auto policyHash = Core::Skeletal::AppendSkeletalImportPolicyHash(hash.Value, options);
            if (!policyHash.bValid)
            {
                error = "骨格importのpolicy hashを生成できません";
                return false;
            }
            result.SourceHash = format == SupportedMeshFormat
                ? AppendMeshV0ImagePolicyHash(policyHash.Value, importOptions)
                : policyHash.Value;
            result.bHasImportSettings=settings.bPresent;
            result.ImportSettingsPath=settings.Path;
            if (settings.bPresent)
            {
                result.ImportSettingsHash=AssetImport::AppendImportSettingsHash(
                    Format::Fnv1a64OffsetBasis,true,settings.Settings).Value;
            }
            outResult=std::move(result);
            return true;
        }

        // 入力の頂点を変換し、CookMeshDag で LOD の階層を作る。材質の参照を加えて NVMESH v1 に書き出し、読み直して検証する。
        bool CookLodGraphMesh(const VariableArray<MeshVertexPnt>& vertices, const VariableArray<uint32_t>& indices,
                              const MaterialReferences& materialReferences, MeshCookResult& outResult,
                              AnsiString& error, uint32_t fallbackMinTriangles, uint32_t dagRootMaxClusters,
                              uint32_t dagRootMinTriangles = 0, bool bLockOpenBoundary = false,
                              Core::Container::Span<const Core::Rendering::MeshVertexExtra> vertexExtras = {},
                              bool bRejectTopViewFolds = false)
        {
            if (!vertexExtras.empty() && vertexExtras.size() != vertices.size())
            {
                error = "LOD の階層へ渡す拡張の頂点の数が頂点の数と一致しません";
                return false;
            }

            const auto bakeStart = std::chrono::steady_clock::now();

            VariableArray<NorvesLib::Core::Asset::CookedMeshVertex> cookedVertices;
            cookedVertices.reserve(vertices.size());
            for (const MeshVertexPnt& vertex : vertices)
            {
                NorvesLib::Core::Asset::CookedMeshVertex cooked;
                cooked.Position = {vertex.Position[0], vertex.Position[1], vertex.Position[2]};
                cooked.Normal = {vertex.Normal[0], vertex.Normal[1], vertex.Normal[2]};
                cooked.TexCoord = {vertex.TexCoord[0], vertex.TexCoord[1]};
                cookedVertices.push_back(cooked);
            }

            CookMeshDagResult dag;
            AnsiString dagError;
            if (!BakeMeshLodDag(cookedVertices.data(), cookedVertices.size(), indices.data(), indices.size(), dag,
                                dagError, fallbackMinTriangles, dagRootMaxClusters, dagRootMinTriangles,
                                bLockOpenBoundary, vertexExtras.empty() ? nullptr : vertexExtras.data(), bRejectTopViewFolds))
            {
                error = AnsiString("LOD の階層の焼き込みに失敗しました: ") + dagError;
                return false;
            }
            dag.Output.AlbedoTexture = AnsiStringView(materialReferences.Albedo);
            dag.Output.NormalTexture = AnsiStringView(materialReferences.Normal);
            dag.Output.ArmTexture = AnsiStringView(materialReferences.Arm);

            // クラスタのグループを 128 KiB のページに詰めて NVMESH v1.1 に書く(常駐の根のページ群に粗い段とフォールバックの段)
            MeshCookResult result;
            NorvesLib::Core::Asset::CookedMeshPagedWriteInfo pageInfo;
            const NorvesLib::Core::Asset::CookedMeshPagedWriteStatus pageStatus =
                NorvesLib::Core::Asset::SerializeCookedMeshV1Paged(
                    dag.Output, NorvesLib::Core::Asset::CookedMeshPagedWriteOptions{}, result.NvmeshBytes, pageInfo);
            if (pageStatus == NorvesLib::Core::Asset::CookedMeshPagedWriteStatus::GroupExceedsPage)
            {
                error = AnsiString("クラスタのグループがページに収まりません(グループ ") +
                        FormatInteger(static_cast<int>(pageInfo.LargestGroupIndex)) + " が " +
                        FormatInteger(static_cast<int>(pageInfo.LargestGroupBytes)) + " バイト、ページの上限 " +
                        FormatInteger(static_cast<int>(NorvesLib::Core::Asset::CookedMeshFormatV1::PageSize)) +
                        " バイト)";
                return false;
            }
            if (pageStatus != NorvesLib::Core::Asset::CookedMeshPagedWriteStatus::Success)
            {
                error = AnsiString("NVMESH v1.1 の書き出しに失敗しました: status=") +
                        FormatInteger(static_cast<int>(pageStatus));
                return false;
            }

            const NorvesLib::Core::Container::Span<const uint8_t> meshSpan(result.NvmeshBytes.data(),
                                                                           result.NvmeshBytes.size());
            const auto parseResult = ParseCookedMesh(AssetBlob::CopyBytes(meshSpan, "AssetCook mesh self-validation"));
            if (!parseResult.Succeeded())
            {
                error = AnsiString("焼いた NVMESH v1 が自己検証に失敗しました: status=") +
                        FormatInteger(static_cast<int>(parseResult.Status));
                return false;
            }

            result.FormatMajor = 1;
            result.VersionMajor = 1;
            result.LODLevelCount = dag.Stats.LODLevelCount;
            result.VertexCount = static_cast<uint32_t>(dag.Output.Vertices.size());
            result.IndexCount =
                static_cast<uint32_t>(dag.Output.ClusterIndices.size() + dag.Output.FallbackIndices.size());
            result.ClusterCount = dag.Stats.ClusterCount;
            result.DagRejectedGroups = dag.Stats.RejectedGroupCount;
            result.PageCount = pageInfo.PageCount;
            result.RootPageCount = pageInfo.RootPageCount;
            result.RootPageBytes = pageInfo.RootPageBytes;
            result.RootPageClusterCount = pageInfo.RootPageClusterCount;
            result.RootPageMinLODLevel = pageInfo.RootPageMinLODLevel;
            result.MaxPageBytes = pageInfo.MaxPageBytes;
            result.LargestGroupBytes = pageInfo.LargestGroupBytes;
            result.DagMilliseconds = static_cast<uint32_t>(
                std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - bakeStart)
                    .count());
            outResult = std::move(result);
            return true;
        }

        bool ParseCookGltfDocument(Core::Container::Span<const uint8_t> source, const AnsiStringView* logicalPath,
                                   Gltf::ContainerView& container, JsonDocument& document, AnsiString& error)
        {
            if (source.data() == nullptr || source.empty())
            {
                error = "glTF JSON input is empty";
                return false;
            }
            const auto containerResult = Gltf::ParseContainer(source, container);
            if (containerResult != Gltf::ContainerParseResult::Success &&
                containerResult != Gltf::ContainerParseResult::NotGlb)
            {
                error = "invalid GLB container";
                return false;
            }
            if (container.Json.empty())
            {
                error = "glTF JSON input is empty";
                return false;
            }
            if (std::find(container.Json.begin(), container.Json.end(), uint8_t{0}) != container.Json.end())
            {
                error = "glTF JSON input contains an embedded NUL byte";
                return false;
            }
            if (logicalPath && !ValidateRelativePath(*logicalPath, "model logical path", error))
            {
                return false;
            }

            // JSONだけを厳密UTF8で解析し、BINは元sourceから借用する。hashにはBOMも残す。
            NorvesLib::Core::Container::String parseError;
            if (!JsonDocument::TryParseUtf8(container.Json, document, &parseError))
            {
                error = "failed to parse glTF JSON";
                return false;
            }

            const JsonValue root = document.GetRoot();
            if (!root.IsObject())
            {
                error = "glTF root must be an object";
                return false;
            }
            return ValidateRequiredExtensions(root, error);
        }

        bool CookGltfToNvmeshInternal(const uint8_t *sourceBytes, size_t sourceSize, AnsiStringView format,
                                      const std::filesystem::path &sourcePath, AnsiStringView logicalPath,
                                      MeshCookResult &outResult, AnsiString &error,
                                      const AssetImport::ImportSettingsFileOptions *importOptions,
                                      uint32_t fallbackMinTriangles, uint32_t dagRootMaxClusters, bool bCollisionOnly)
        {
            if (format != SupportedMeshFormat && format != SupportedMeshFormatV1 &&
                format != SupportedMeshFormatLodGraph)
            {
                error = AnsiString("unsupported mesh format: ") + AnsiString(format);
                return false;
            }
            Gltf::ContainerView container;
            JsonDocument document;
            if (!ParseCookGltfDocument({sourceBytes, sourceSize}, &logicalPath, container, document, error))
            {
                return false;
            }
            const JsonValue root = document.GetRoot();

            VariableArray<AccessorInfo> accessors;
            VariableArray<BufferViewInfo> bufferViews;
            const bool bMultiple = format == SupportedMeshFormatV1 && HasMultiplePrimitives(root);
            PrimitiveInfo primitive;
            if (!ParseAccessors(root, accessors, error) || !ParseBufferViews(root, bufferViews, error) ||
                (!bMultiple && !ParsePrimitive(root, primitive, error)))
            {
                return false;
            }

            Gltf::BufferSet buffers;
            if (!ResolveCookBuffers(root, container, sourcePath, buffers, error))
            {
                return false;
            }

            const uint64_t gltfSourceHash = ComputeGltfSourceHash(sourceBytes, sourceSize, buffers);
            if (bMultiple)
            {
                return CookMultiPrimitiveV1(root, buffers, sourcePath, logicalPath, gltfSourceHash, importOptions,
                                            accessors, bufferViews, outResult, error, bCollisionOnly);
            }

            const bool bV1 = format == SupportedMeshFormatV1;
            MeshMaterialV1Plan materialV1;
            AssetImport::LoadedImportSettings loadedImport;
            if (bV1)
            {
                if (!PrepareMeshMaterialV1(
                        root, buffers, sourcePath, logicalPath, primitive.bHasMaterial, primitive.MaterialIndex,
                        gltfSourceHash, importOptions, materialV1, error))
                {
                    return false;
                }
                loadedImport.Settings = materialV1.Import.Settings.Geometry;
                loadedImport.Path = materialV1.Import.Path;
                loadedImport.bPresent = materialV1.Import.bPresent;
            }
            else if (!LoadCookImportSettings(sourcePath, importOptions, loadedImport, error))
            {
                return false;
            }
            const auto& repair = loadedImport.Settings.Repair;
            const auto& lod = loadedImport.Settings.Lod;

            VariableArray<MeshVertexPnt> vertices;
            VariableArray<uint32_t> indices;
            SourceNormals sourceNormals;
            VertexExtraAttributes extras;
            if (!ExtractMesh(accessors, bufferViews, buffers, primitive, vertices, indices, error,
                             repair.bRequested ? &sourceNormals : nullptr))
            {
                return false;
            }
            if (vertices.size() > std::numeric_limits<size_t>::max() / sizeof(MeshVertexPnt))
            {
                error = "import vertex byte size overflow";
                return false;
            }
            const AssetImport::ImportVertexLayout layout{sizeof(MeshVertexPnt),
                offsetof(MeshVertexPnt, Position), offsetof(MeshVertexPnt, Normal), offsetof(MeshVertexPnt, TexCoord)};
            const auto nodeTransform = Gltf::ResolveMeshNodeTransform(root, 0);
            const auto nodeResult = Gltf::BakeMeshNodeTransform(nodeTransform,
                {reinterpret_cast<uint8_t*>(vertices.data()), vertices.size() * sizeof(MeshVertexPnt)},
                vertices.size(), layout, indices);
            if (nodeResult != Gltf::NodeTransformResult::Success)
            {
                error = AnsiString("glTF node transform rejected: ") + Gltf::NodeTransformResultName(nodeResult);
                return false;
            }

            if (!sourceNormals.Prepare(vertices, repair, error))
            {
                return false;
            }
            if (loadedImport.bPresent)
            {
                const auto transformed = AssetImport::ApplyImportTransform(
                    {reinterpret_cast<uint8_t*>(vertices.data()), vertices.size() * sizeof(MeshVertexPnt)},
                    vertices.size(), layout, indices, loadedImport.Settings);
                if (transformed.Result != AssetImport::TransformResult::Success)
                {
                    error = AnsiString("import transform rejected: status=") + FormatInteger(static_cast<int>(transformed.Result));
                    return false;
                }
            }

            MeshCookResult result;
            if ((!bV1 || repair.bRequested || lod.bRequested) &&
                !ExtractVertexExtraAttributes(accessors, bufferViews, buffers, primitive, 0, extras, error))
            {
                return false;
            }
            if (repair.bRequested && !RepairCookMesh(vertices, indices, repair, logicalPath, result, error,
                                                      extras, sourceNormals.Values))
            {
                return false;
            }
            if (!CookMeshCollision(vertices, indices, root, {&primitive, 1}, {}, gltfSourceHash,
                                   loadedImport.Settings, logicalPath,
                                   bCollisionOnly, result.Collision, error))
            {
                return false;
            }
            if (bCollisionOnly)
            {
                outResult = std::move(result);
                return true;
            }
            if (lod.bRequested && !SimplifyCookMesh(vertices, indices, lod, logicalPath, result, error, extras))
            {
                return false;
            }

            VariableArray<Core::Rendering::MeshVertexExtra> vertexExtras;
            if (!bV1)
            {
                const auto& [tangents, colors, texCoords1] = extras;
                AssetImport::VertexExtraInput input;
                input.VertexCount = vertices.size();
                input.Tangents = tangents;
                input.Colors = colors;
                input.TexCoords1 = texCoords1;
                input.VertexBytes = {reinterpret_cast<const uint8_t*>(vertices.data()),
                                     vertices.size() * sizeof(MeshVertexPnt)};
                input.Layout = layout;
                input.Indices = indices;
                const JsonValue materials = root.FindMember("materials");
                input.bMaterialHasNormalTexture = primitive.bHasMaterial && materials.IsArray() &&
                    primitive.MaterialIndex < materials.GetArraySize() &&
                    materials.GetArrayElement(primitive.MaterialIndex).FindMember("normalTexture").IsObject();
                input.Import = loadedImport.bPresent ? &loadedImport.Settings : nullptr;
                if (!nodeTransform.bIdentity)
                {
                    input.NodeMatrix = {nodeTransform.Matrix, 16};
                    input.NodeDeterminant = nodeTransform.Determinant;
                }

                AnsiString extraError;
                if (!AssetImport::BuildMeshVertexExtras(input, vertexExtras, extraError))
                {
                    error = extraError;
                    return false;
                }

                size_t zeroLengthTangentCount = 0;
                for (size_t i = 0; i < tangents.size(); i += 4)
                {
                    const double x = tangents[i];
                    const double y = tangents[i + 1];
                    const double z = tangents[i + 2];
                    if (std::isfinite(x) && std::isfinite(y) && std::isfinite(z) && std::isfinite(tangents[i + 3]) &&
                        std::sqrt(x * x + y * y + z * z) <= 1e-6)
                    {
                        ++zeroLengthTangentCount;
                    }
                }
                if (zeroLengthTangentCount > 0)
                {
                    const int assetLength = static_cast<int>(std::min<size_t>(logicalPath.size(), 4096));
                    std::fprintf(stderr,
                                 "AssetCook warning: asset=%.*s TANGENT の xyz の長さが 1e-6 以下の頂点 %zu 個を "
                                 "UV から生成した接線に置き換えました\n",
                                 assetLength, logicalPath.data(), zeroLengthTangentCount);
                }
            }

            MaterialReferences materialReferences;
            if (bV1)
            {
                materialReferences = {materialV1.Textures[0], materialV1.Textures[1], materialV1.Textures[2]};
                result.EmbeddedImages = std::move(materialV1.Images);
                result.VersionMajor = 1;
                result.DuplicateMaterialNameGroups = materialV1.Resolved.DuplicateNameGroups;
                result.FirstDuplicateMaterialIndex = materialV1.Resolved.FirstDuplicateMaterialIndex;
                result.SecondDuplicateMaterialIndex = materialV1.Resolved.SecondDuplicateMaterialIndex;
                if (materialV1.Sidedness == AssetImport::DoubleSidedSetting::Auto)
                {
                    VariableArray<InspectionVertex> inspect(vertices.size());
                    for (size_t i = 0; i < vertices.size(); ++i)
                    {
                        for (size_t axis = 0; axis < 3; ++axis)
                        {
                            inspect[i].Position[axis] = vertices[i].Position[axis];
                            inspect[i].Normal[axis] = vertices[i].Normal[axis];
                        }
                    }
                    VariableArray<uint32_t> order(vertices.size()), representatives(vertices.size()),
                        parents(vertices.size());
                    VariableArray<GeometryClosureEdge> edges(indices.size());
                    GeometryClosureInspection closed;
                    if (!InspectGeometryClosure(inspect, indices, order, representatives, parents, edges,
                                                materialV1.Closure, closed))
                    {
                        error = "NVMESH v1 doubleSided auto geometry analysis failed";
                        return false;
                    }
                    if (!closed.bAlmostClosed)
                    {
                        materialV1.Material.Flags |= Core::Asset::CookedMaterialFormatV1::DoubleSided;
                    }
                }
            }
            else if (!ResolveMaterialReferences(root, primitive, logicalPath, buffers, sourcePath, importOptions,
                                                !importOptions || !importOptions->bReferenceExternalModelImages,
                                                result.EmbeddedImages, materialReferences, error))
            {
                return false;
            }

            std::sort(result.EmbeddedImages.begin(), result.EmbeddedImages.end(),
                      [](const auto &left, const auto &right) { return left.ImageIndex < right.ImageIndex; });

            if (format == SupportedMeshFormatLodGraph)
            {
                MeshCookResult v1Result;
                if (!CookLodGraphMesh(vertices, indices, materialReferences, v1Result, error, fallbackMinTriangles,
                                    dagRootMaxClusters, 0, false, vertexExtras))
                {
                    return false;
                }
                const auto sourceHash = AssetImport::AppendImportSettingsHash(
                    gltfSourceHash, loadedImport.bPresent, loadedImport.Settings);
                if (!sourceHash.bValid)
                {
                    error = "invalid import settings hash";
                    return false;
                }
                v1Result.SourceHash = sourceHash.Value;
                v1Result.bRepaired = result.bRepaired;
                v1Result.Repair = result.Repair;
                v1Result.bSimplified = result.bSimplified;
                v1Result.Simplify = result.Simplify;
                v1Result.Collision = std::move(result.Collision);
                v1Result.EmbeddedImages = std::move(result.EmbeddedImages);
                v1Result.bHasImportSettings = loadedImport.bPresent;
                v1Result.ImportSettingsPath = loadedImport.Path;
                if (loadedImport.bPresent)
                {
                    v1Result.ImportSettingsHash =
                        AssetImport::AppendImportSettingsHash(Format::Fnv1a64OffsetBasis, true, loadedImport.Settings)
                            .Value;
                }
                outResult = std::move(v1Result);
                return true;
            }

            VariableArray<MeshCluster> coarseClusters;
            VariableArray<uint32_t> coarseIndices;
            MeshClusterizer::Clusterize(vertices.data(), static_cast<uint32_t>(vertices.size()),
                                        static_cast<uint32_t>(sizeof(MeshVertexPnt)), indices.data(),
                                        static_cast<uint32_t>(indices.size()), coarseClusters, coarseIndices);

            if (!ValidateCoarseClusters(indices, coarseClusters, coarseIndices, static_cast<uint32_t>(vertices.size()),
                                        error))
            {
                return false;
            }

            VariableArray<MeshCluster> finalClusters;
            VariableArray<uint32_t> finalIndices;
            if (!RefineClusters(vertices, coarseClusters, coarseIndices, finalClusters, finalIndices, error) ||
                !ValidateFinalClusters(coarseIndices, finalClusters, finalIndices,
                                       static_cast<uint32_t>(vertices.size()), error))
            {
                return false;
            }

            if (!BuildNvmeshBytes(vertices, finalClusters, finalIndices, materialReferences, result.NvmeshBytes, error,
                                  bV1 ? &materialV1 : nullptr, nullptr, {}, vertexExtras))
            {
                return false;
            }

            const NorvesLib::Core::Container::Span<const uint8_t> meshSpan(result.NvmeshBytes.data(),
                                                                           result.NvmeshBytes.size());
            const auto parseResult = ParseCookedMesh(AssetBlob::CopyBytes(meshSpan, "AssetCook mesh self-validation"));
            if (!parseResult.Succeeded())
            {
                error = AnsiString("generated NVMESH failed self-validation: status=") +
                        FormatInteger(static_cast<int>(parseResult.Status));
                return false;
            }

            const auto sourceHash = AssetImport::AppendImportSettingsHash(
                gltfSourceHash, loadedImport.bPresent, loadedImport.Settings);
            if (!sourceHash.bValid)
            {
                error = "invalid import settings hash";
                return false;
            }
            result.SourceHash = bV1
                ? materialV1.SourceHash
                : AppendMeshV0ImagePolicyHash(sourceHash.Value, importOptions);
            result.bHasImportSettings = loadedImport.bPresent;
            result.ImportSettingsPath = loadedImport.Path;
            if (loadedImport.bPresent)
            {
                result.ImportSettingsHash = AssetImport::AppendImportSettingsHash(
                    Format::Fnv1a64OffsetBasis, true, loadedImport.Settings).Value;
            }
            if (bV1)
            {
                result.ImportSettingsHash = materialV1.SettingsHash;
            }
            result.VertexCount = static_cast<uint32_t>(vertices.size());
            result.IndexCount = static_cast<uint32_t>(finalIndices.size());
            result.ClusterCount = static_cast<uint32_t>(finalClusters.size());
            outResult = std::move(result);
            return true;
        }

        // 起動画面の大きな球（石畳の高さマップで変位した緯度経度の球）を作って、LOD の階層を焼く。
        // 球の仕様（半径・分割・繰り返し・変位の深さ）は実行時の生成と共有の StartupBigSphereSpec.h にある。
        // 実行時の生成が作る 5 段の LOD は使わず、最も細かい段（LOD0）だけを入れて階層を焼く。
        bool CookDisplacedSphereInternal(const uint8_t* heightMapBytes, size_t heightMapSize, AnsiStringView format,
                                         AnsiStringView logicalPath, MeshCookResult& outResult, AnsiString& error,
                                         uint32_t fallbackMinTriangles, uint32_t dagRootMaxClusters)
        {
            namespace Spec = NorvesLib::Core::Rendering::MegaGeometry::StartupBigSphere;
            using NorvesLib::Core::Rendering::MegaGeometry::BuildProceduralMegaSphere;
            using NorvesLib::Core::Rendering::MegaGeometry::BuildProceduralMegaSphereHeightField;
            using NorvesLib::Core::Rendering::MegaGeometry::ProceduralMegaSphereData;
            using NorvesLib::Core::Rendering::MegaGeometry::ProceduralMegaSphereHeightField;
            using NorvesLib::Core::Rendering::MegaGeometry::ProceduralMegaSphereSettings;

            if (format != SupportedMeshFormatLodGraph)
            {
                error = "displaced-sphere は NVMESH v1 "
                        "の形式（nvmesh.v1.mesh3d.pnt.u32.lodgraph）だけを焼けます";
                return false;
            }
            if (heightMapBytes == nullptr || heightMapSize == 0 || heightMapSize > static_cast<size_t>(0x7fffffff))
            {
                error = "高さマップの入力が空か、大きすぎます";
                return false;
            }
            if (!ValidateRelativePath(logicalPath, "model logical path", error))
            {
                return false;
            }

            int width = 0;
            int height = 0;
            int channels = 0;
            stbi_us* pixels = stbi_load_16_from_memory(heightMapBytes, static_cast<int>(heightMapSize), &width, &height,
                                                       &channels, 1);
            if (pixels == nullptr)
            {
                error = AnsiString("高さマップを読めません: ") + AnsiString(stbi_failure_reason());
                return false;
            }
            ProceduralMegaSphereHeightField heightField;
            const bool bHeightFieldOk =
                width > 0 && width == height &&
                BuildProceduralMegaSphereHeightField(pixels, static_cast<uint32_t>(width), Spec::kHeightFieldFirstMip,
                                                     heightField);
            stbi_image_free(pixels);
            if (!bHeightFieldOk)
            {
                error = "高さマップは 2 の累乗の正方形の 16 "
                        "ビットのグレーにしてください";
                return false;
            }

            ProceduralMegaSphereSettings settings{};
            settings.Radius = Spec::kRadius;
            settings.Segments = Spec::kSegments;
            settings.Rings = Spec::kRings;
            settings.LODLevelCount = 1;
            settings.TexCoordRepeatU = Spec::kTexCoordRepeatU;
            settings.TexCoordRepeatV = Spec::kTexCoordRepeatV;
            settings.HeightField = &heightField;
            settings.DisplacementDepth = Spec::kDisplacementDepth;
            ProceduralMegaSphereData sphere;
            if (!BuildProceduralMegaSphere(settings, sphere) || sphere.Indices.empty())
            {
                error = "変位した球を作れませんでした";
                return false;
            }

            VariableArray<MeshVertexPnt> vertices;
            vertices.reserve(sphere.Vertices.size());
            for (const auto& source : sphere.Vertices)
            {
                MeshVertexPnt vertex;
                for (int axis = 0; axis < 3; ++axis)
                {
                    vertex.Position[axis] = source.Position[axis];
                    vertex.Normal[axis] = source.Normal[axis];
                }
                vertex.TexCoord[0] = source.TexCoord[0];
                vertex.TexCoord[1] = source.TexCoord[1];
                vertices.push_back(vertex);
            }

            // 材質は Game が石畳の材質を当てるので、メッシュには材質の参照を持たせない。
            MaterialReferences materialReferences;
            MeshCookResult v1Result;
            // 石の盛り上がりと目地(数 cm)は画面の数画素なので、形のずれ 1 画素で選ぶラスタの段がフォールバックの段
            // (影・RT が使う)より粗くなると、両者の面のずれで自己遮蔽の黒い斑点が出る。フォールバックの三角形数で根を止め、
            // ラスタの段がフォールバックより粗くならないようにする。
            if (!CookLodGraphMesh(vertices, sphere.Indices, materialReferences, v1Result, error, fallbackMinTriangles,
                                    dagRootMaxClusters, fallbackMinTriangles))
            {
                return false;
            }

            // 元は高さマップの内容と球の仕様。仕様の値を変えたら焼き直されるよう、値もハッシュに入れる。
            uint64_t hash = Format::Fnv1a64OffsetBasis;
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(heightMapSize));
            hash = Fnv1a64Update(hash, heightMapBytes, heightMapSize);
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(Spec::kSegments));
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(Spec::kRings));
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(Spec::kHeightFieldFirstMip));
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(std::bit_cast<uint32_t>(Spec::kRadius)));
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(std::bit_cast<uint32_t>(Spec::kDisplacementDepth)));
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(std::bit_cast<uint32_t>(Spec::kTexCoordRepeatU)));
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(std::bit_cast<uint32_t>(Spec::kTexCoordRepeatV)));
            v1Result.SourceHash = hash;
            outResult = std::move(v1Result);
            return true;
        }

        // 荒野の地形の区画 (tileX, tileZ) を高さ場から作って、LOD の階層を焼く。高さ場と区画の割り方は Game と共有の
        // TerrainHeightField.h にある。格子は kGridSpacing 間隔の正方形で、法線は高さ場の勾配、UV はワールドの XZ を
        // テクスチャの 1 枚の広さで割った値。外周の頂点は隣の区画と同じ位置・法線・UV になり、階層のどの段でも動かさない
        // （段の違う区画の間に割れ目を作らない）。
        bool CookTerrainTileInternal(uint32_t tileX, uint32_t tileZ, AnsiStringView format, AnsiStringView logicalPath,
                                     MeshCookResult& outResult, AnsiString& error, uint32_t fallbackMinTriangles,
                                     uint32_t dagRootMaxClusters)
        {
            namespace Terrain = NorvesLib::Core::Rendering::Terrain;
            namespace Spec = NorvesLib::Core::Rendering::Terrain::WastelandTerrain;

            if (format != SupportedMeshFormatLodGraph)
            {
                error = "terrain-tile は NVMESH v1 "
                        "の形式（nvmesh.v1.mesh3d.pnt.u32.lodgraph）だけを焼けます";
                return false;
            }
            if (tileX >= Spec::kTilesPerSide || tileZ >= Spec::kTilesPerSide)
            {
                error = "terrain-tile の区画の番号が範囲の外です";
                return false;
            }
            if (!ValidateRelativePath(logicalPath, "model logical path", error))
            {
                return false;
            }

            const Terrain::TerrainHeightField field(Spec::MakeParams());
            constexpr uint32_t cells = Spec::kTileCells;
            constexpr uint32_t side = cells + 1;

            VariableArray<MeshVertexPnt> vertices(static_cast<size_t>(side) * side);
            for (uint32_t row = 0; row < side; ++row)
            {
                for (uint32_t column = 0; column < side; ++column)
                {
                    // 隣の区画と外周の頂点がビット単位で同じ値になるよう、位置は全体の格子の番号から求める
                    const uint32_t globalColumn = tileX * cells + column;
                    const uint32_t globalRow = tileZ * cells + row;
                    const float x = -Spec::kHalfExtent + static_cast<float>(globalColumn) * Spec::kGridSpacing;
                    const float z = -Spec::kHalfExtent + static_cast<float>(globalRow) * Spec::kGridSpacing;
                    const Terrain::TerrainNormal normal = field.SampleNormal(x, z, Spec::kGridSpacing * 0.5f);
                    MeshVertexPnt& vertex = vertices[static_cast<size_t>(row) * side + column];
                    vertex.Position[0] = x;
                    vertex.Position[1] = field.SampleHeight(x, z);
                    vertex.Position[2] = z;
                    vertex.Normal[0] = normal.X;
                    vertex.Normal[1] = normal.Y;
                    vertex.Normal[2] = normal.Z;
                    vertex.TexCoord[0] = x / Spec::kTextureTileMeters;
                    vertex.TexCoord[1] = z / Spec::kTextureTileMeters;
                }
            }

            // 升目ごとに 2 つの三角形。巻き方は ProceduralMeshGenerator::GeneratePlane と同じ（上から見て時計回り。
            // FrontFace::Clockwise）。対角線は高さ場の補間と同じ規則（Terrain::UsesMainDiagonal。全体の格子の番号で
            // 升目ごとに交互）で選ぶ
            VariableArray<uint32_t> indices;
            indices.reserve(static_cast<size_t>(cells) * cells * 6);
            for (uint32_t row = 0; row < cells; ++row)
            {
                for (uint32_t column = 0; column < cells; ++column)
                {
                    const uint32_t i00 = row * side + column;
                    const uint32_t i10 = i00 + 1;
                    const uint32_t i01 = i00 + side;
                    const uint32_t i11 = i01 + 1;
                    if (Terrain::UsesMainDiagonal(tileX * cells + column, tileZ * cells + row))
                    {
                        indices.push_back(i00);
                        indices.push_back(i10);
                        indices.push_back(i11);
                        indices.push_back(i00);
                        indices.push_back(i11);
                        indices.push_back(i01);
                    }
                    else
                    {
                        indices.push_back(i00);
                        indices.push_back(i10);
                        indices.push_back(i01);
                        indices.push_back(i10);
                        indices.push_back(i11);
                        indices.push_back(i01);
                    }
                }
            }

            // 材質は Game が当てるので、メッシュには材質の参照を持たせない。
            MaterialReferences materialReferences;
            MeshCookResult v1Result;
            if (!CookLodGraphMesh(vertices, indices, materialReferences, v1Result, error, fallbackMinTriangles,
                                  dagRootMaxClusters, 0, true))
            {
                return false;
            }

            // 元は高さ場の値と区画の割り方。値を変えたら焼き直されるよう、値もハッシュに入れる
            // （高さ場の関数そのものの変更は、AssetCook の実行ファイルの変更として CookAssets が検出する）。
            const Terrain::TerrainHeightFieldParams& params = field.GetParams();
            uint64_t hash = Format::Fnv1a64OffsetBasis;
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(params.Seed));
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(tileX));
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(tileZ));
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(Spec::kTileCells));
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(Spec::kTilesPerSide));
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(params.MesaCount));
            for (const float value : {Spec::kHalfExtent, Spec::kGridSpacing, Spec::kTextureTileMeters,
                                      params.BasinRadius, params.BasinBlend, params.BowlHeight,
                                      params.RollingAmplitude, params.DuneWavelength, params.DuneAmplitude,
                                      params.MesaRingInner, params.MesaRingOuter, params.RidgeStart, params.RidgeCrest,
                                      params.RidgeHeight, params.RidgeRoughness})
            {
                hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(std::bit_cast<uint32_t>(value)));
            }
            v1Result.SourceHash = hash;
            outResult = std::move(v1Result);
            return true;
        }

        // DEM の格子（WastelandTerrain::kDemGridDescriptorPath。Game と同じファイル）を読んだ高さ場と、区画の並び
        struct DemTerrainSource
        {
            NorvesLib::Core::Container::TSharedPtr<const NorvesLib::Core::Rendering::Terrain::TerrainHeightField> Field;
            NorvesLib::Core::Rendering::Terrain::TerrainGridLayout Layout;
            VariableArray<std::filesystem::path> InputFiles;
            // 格子のファイルの SHA-256（記述の sha256 と一致することを確かめた値）
            AnsiString GridSha256;
            // 格子の記述の中身の FNV-1a（造成の値の変更をクックの元のハッシュに入れる）
            uint64_t DescriptorHash = 0;
            uint32_t TilesX = 0;
            uint32_t TilesZ = 0;
        };

        NorvesLib::Core::Asset::AssetReadResult ReadDemGridDescriptor()
        {
            namespace Spec = NorvesLib::Core::Rendering::Terrain::WastelandTerrain;

            NorvesLib::Core::Asset::AssetFileReader reader;
            NorvesLib::Core::Asset::AssetReadRequest request;
            request.InputPath = Spec::kDemGridDescriptorPath;
            request.bAllowAbsolutePath = false;
            request.MaxReadBytes = 1024u * 1024u;
            return reader.Read(request);
        }

        // LoadGrid が確認した格子のファイル名を、記述と同じフォルダの絶対パスに直す。
        bool AppendDemGridInputs(const NorvesLib::Core::Asset::AssetReadResult& descriptor, JsonDocument& document,
                                 VariableArray<std::filesystem::path>& inputFiles, AnsiString& error)
        {
            NorvesLib::Core::Container::Span<const uint8_t> text(descriptor.Blob.GetData(), descriptor.Blob.GetSize());
            if (text.size() >= 3 && text[0] == 0xefu && text[1] == 0xbbu && text[2] == 0xbfu)
            {
                text = {text.data() + 3, text.size() - 3};
            }
            if (!JsonDocument::TryParseUtf8(text, document))
            {
                error = "DEM の格子の記述が JSON として読めません";
                return false;
            }
            AnsiString fileName;
            if (!TryConvertAsciiString(document.GetRoot().FindMember("file"), fileName) || fileName.empty())
            {
                error = "DEM の格子のファイル名が不正です";
                return false;
            }
            const auto descriptorPath = std::filesystem::u8path(descriptor.Path.GetResolvedPath().c_str());
            inputFiles.push_back(descriptorPath);
            inputFiles.push_back(descriptorPath.parent_path() / fileName.c_str());
            return true;
        }

        // DEM の格子を読み、記述の sha256 と格子のファイルの SHA-256 が一致するか確かめて、区画の数を格子の大きさから決める。
        // inputBytes が空でなければ、CookAssets が渡した入力（一覧の source_path）が同じ記述であることも確かめる
        // （一覧と高さ場が別のファイルを指して、印と中身が食い違うのを防ぐ）
        bool LoadDemTerrainSource(const uint8_t* inputBytes, size_t inputSize, DemTerrainSource& out, AnsiString& error)
        {
            namespace Terrain = NorvesLib::Core::Rendering::Terrain;
            namespace Spec = NorvesLib::Core::Rendering::Terrain::WastelandTerrain;

            const auto descriptor = ReadDemGridDescriptor();
            if (!descriptor.Succeeded())
            {
                error = AnsiString("DEM の格子の記述を読めません: ") + Spec::kDemGridDescriptorPath;
                return false;
            }
            if (inputBytes != nullptr &&
                (inputSize != descriptor.Blob.GetSize() ||
                 std::memcmp(inputBytes, descriptor.Blob.GetData(), inputSize) != 0))
            {
                error = AnsiString("terrain-tile:dem の入力（一覧の source_path）が、高さ場の読む格子の記述と違います: ") +
                        Spec::kDemGridDescriptorPath;
                return false;
            }

            AnsiString loadError;
            out.Field = Spec::LoadDemGrid(loadError);
            if (!out.Field)
            {
                error = loadError;
                return false;
            }
            out.Layout = out.Field->GetGridLayout();

            JsonDocument document;
            if (!AppendDemGridInputs(descriptor, document, out.InputFiles, error))
            {
                return false;
            }
            const JsonValue declared = document.GetRoot().FindMember("sha256");
            if (!declared.IsString())
            {
                error = "DEM の格子の記述に sha256 がありません";
                return false;
            }
            const NorvesLib::Core::Container::Span<const uint8_t> gridBytes = out.Field->GetGridBytes();
            if (!ComputeSha256Hex(gridBytes.data(), gridBytes.size(), out.GridSha256))
            {
                error = "DEM の格子のファイルの SHA-256 を求められません";
                return false;
            }
            const String& declaredText = declared.AsString();
            bool bSameHash = declaredText.size() == out.GridSha256.size();
            for (size_t index = 0; bSameHash && index < declaredText.size(); ++index)
            {
                bSameHash = static_cast<uint32_t>(declaredText.data()[index]) ==
                            static_cast<uint32_t>(static_cast<unsigned char>(out.GridSha256[index]));
            }
            if (!bSameHash)
            {
                error = AnsiString("DEM の格子のファイルの SHA-256 が記述の sha256 と違います（格子を書き直したら記述も書き直す）: "
                                   "file=") +
                        out.GridSha256;
                return false;
            }

            out.DescriptorHash = Fnv1a64Update(Format::Fnv1a64OffsetBasis, descriptor.Blob.GetData(),
                                               descriptor.Blob.GetSize());
            out.TilesX = Spec::DemTileCount(out.Layout.Columns);
            out.TilesZ = Spec::DemTileCount(out.Layout.Rows);
            return true;
        }

        // 前哨地の造成（WastelandTerrain::MakeOutpostGrading）が区画の頂点に届くなら、造成の値をハッシュに足す
        // （造成の値を変えると、届く区画の元のハッシュが変わる）。届くかは、範囲の箱をぼかしの幅だけ広げた矩形と区画の矩形の重なりで見る
        uint64_t HashOutpostGradingIfTouched(uint64_t hash, const NorvesLib::Core::Rendering::Terrain::TerrainGridLayout& layout,
                                             uint32_t firstColumn, uint32_t cellsX, uint32_t firstRow, uint32_t cellsZ)
        {
            namespace Terrain = NorvesLib::Core::Rendering::Terrain;
            const Terrain::TerrainGrading grading = Terrain::WastelandTerrain::MakeOutpostGrading();
            const double tileMinX = layout.FirstX + static_cast<double>(firstColumn) * layout.Spacing;
            const double tileMaxX = layout.FirstX + static_cast<double>(firstColumn + cellsX) * layout.Spacing;
            const double tileMinZ = layout.FirstZ + static_cast<double>(firstRow) * layout.Spacing;
            const double tileMaxZ = layout.FirstZ + static_cast<double>(firstRow + cellsZ) * layout.Spacing;
            bool bTouched = false;
            for (const Terrain::TerrainGradePad& pad : grading.Pads)
            {
                const double reachX = static_cast<double>(pad.HalfX) + pad.Blend;
                const double reachZ = static_cast<double>(pad.HalfZ) + pad.Blend;
                bTouched = bTouched || (pad.CenterX + reachX >= tileMinX && pad.CenterX - reachX <= tileMaxX &&
                                        pad.CenterZ + reachZ >= tileMinZ && pad.CenterZ - reachZ <= tileMaxZ);
            }
            if (!bTouched)
            {
                return hash;
            }
            const auto add = [&hash](float value)
            { hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(std::bit_cast<uint32_t>(value))); };
            add(grading.OriginX);
            add(grading.OriginZ);
            add(grading.Height);
            add(grading.SlopeX);
            add(grading.SlopeZ);
            for (const Terrain::TerrainGradePad& pad : grading.Pads)
            {
                add(pad.CenterX);
                add(pad.CenterZ);
                add(pad.HalfX);
                add(pad.HalfZ);
                add(pad.Blend);
            }
            return hash;
        }

        // DEM の区画 (tileX, tileZ) の頂点と三角形を格子から作る。格子の点をそのまま頂点にし（高さはファイルの値）、
        // 法線は Game と同じ SampleNormal（間隔は格子の半分）、UV はワールドの XZ をテクスチャの 1 枚の広さで割った値。
        // 位置・法線・UV は全体の格子の番号から求めるので、隣の区画と外周の頂点がビット単位で同じになる
        bool BuildDemTerrainTile(const DemTerrainSource& source, uint32_t tileX, uint32_t tileZ,
                                 VariableArray<MeshVertexPnt>& outVertices, VariableArray<uint32_t>& outIndices,
                                 AnsiString& error)
        {
            namespace Terrain = NorvesLib::Core::Rendering::Terrain;
            namespace Spec = NorvesLib::Core::Rendering::Terrain::WastelandTerrain;

            const Terrain::TerrainGridLayout& layout = source.Layout;
            uint32_t firstColumn = 0;
            uint32_t cellsX = 0;
            uint32_t firstRow = 0;
            uint32_t cellsZ = 0;
            Spec::DemTileCellRange(tileX, layout.Columns, firstColumn, cellsX);
            Spec::DemTileCellRange(tileZ, layout.Rows, firstRow, cellsZ);
            if (cellsX == 0 || cellsZ == 0)
            {
                error = AnsiString("terrain-tile:dem の区画の番号が、格子の区画の並び（") +
                        FormatInteger(static_cast<int>(source.TilesX)) + " x " +
                        FormatInteger(static_cast<int>(source.TilesZ)) + "）の外です";
                return false;
            }

            const uint32_t sideX = cellsX + 1;
            const uint32_t sideZ = cellsZ + 1;
            const float normalSpacing = static_cast<float>(layout.Spacing * 0.5);
            outVertices.clear();
            outVertices.resize(static_cast<size_t>(sideX) * sideZ);
            for (uint32_t row = 0; row < sideZ; ++row)
            {
                for (uint32_t column = 0; column < sideX; ++column)
                {
                    const uint32_t globalColumn = firstColumn + column;
                    const uint32_t globalRow = firstRow + row;
                    const float x = static_cast<float>(layout.FirstX + static_cast<double>(globalColumn) * layout.Spacing);
                    const float z = static_cast<float>(layout.FirstZ + static_cast<double>(globalRow) * layout.Spacing);
                    const float y = source.Field->GetGridVertexHeight(globalColumn, globalRow);
                    const Terrain::TerrainNormal normal = source.Field->SampleNormal(x, z, normalSpacing);
                    if (!std::isfinite(y) || !std::isfinite(normal.X) || !std::isfinite(normal.Y) ||
                        !std::isfinite(normal.Z))
                    {
                        error = "DEM の区画の頂点の高さ・法線が有限でありません";
                        return false;
                    }
                    MeshVertexPnt& vertex = outVertices[static_cast<size_t>(row) * sideX + column];
                    vertex.Position[0] = x;
                    vertex.Position[1] = y;
                    vertex.Position[2] = z;
                    vertex.Normal[0] = normal.X;
                    vertex.Normal[1] = normal.Y;
                    vertex.Normal[2] = normal.Z;
                    vertex.TexCoord[0] = x / Spec::kTextureTileMeters;
                    vertex.TexCoord[1] = z / Spec::kTextureTileMeters;
                }
            }

            // 巻き方と対角線は手続きの区画（CookTerrainTileInternal）と同じ。対角線は高さ場の補間と同じ規則
            // （Terrain::UsesMainDiagonal。全体の格子の番号）
            outIndices.clear();
            outIndices.reserve(static_cast<size_t>(cellsX) * cellsZ * 6);
            for (uint32_t row = 0; row < cellsZ; ++row)
            {
                for (uint32_t column = 0; column < cellsX; ++column)
                {
                    const uint32_t i00 = row * sideX + column;
                    const uint32_t i10 = i00 + 1;
                    const uint32_t i01 = i00 + sideX;
                    const uint32_t i11 = i01 + 1;
                    if (Terrain::UsesMainDiagonal(firstColumn + column, firstRow + row))
                    {
                        outIndices.push_back(i00);
                        outIndices.push_back(i10);
                        outIndices.push_back(i11);
                        outIndices.push_back(i00);
                        outIndices.push_back(i11);
                        outIndices.push_back(i01);
                    }
                    else
                    {
                        outIndices.push_back(i00);
                        outIndices.push_back(i10);
                        outIndices.push_back(i01);
                        outIndices.push_back(i10);
                        outIndices.push_back(i11);
                        outIndices.push_back(i01);
                    }
                }
            }
            return true;
        }

        // 入力（一覧の source_path の中身）が遠景の地形の記述（format が kTerrainHorizonFormat の JSON）か
        bool IsTerrainHorizonDescriptor(const uint8_t* inputBytes, size_t inputSize)
        {
            if (inputBytes == nullptr || inputSize == 0)
            {
                return false;
            }
            NorvesLib::Core::Container::Span<const uint8_t> text(inputBytes, inputSize);
            if (text.size() >= 3 && text[0] == 0xefu && text[1] == 0xbbu && text[2] == 0xbfu)
            {
                text = {text.data() + 3, text.size() - 3};
            }
            JsonDocument document;
            if (!JsonDocument::TryParseUtf8(text, document))
            {
                return false;
            }
            const JsonValue format = document.GetRoot().FindMember("format");
            const AnsiStringView expected(NorvesLib::Core::Rendering::Terrain::kTerrainHorizonFormat);
            if (!format.IsString() || format.AsString().size() != expected.size())
            {
                return false;
            }
            for (size_t index = 0; index < expected.size(); ++index)
            {
                if (static_cast<uint32_t>(format.AsString().data()[index]) !=
                    static_cast<uint32_t>(static_cast<unsigned char>(expected[index])))
                {
                    return false;
                }
            }
            return true;
        }

        // 崖の細部を焼く遠景の段（castle）のメッシュの名前の接頭辞
        constexpr const char* kHorizonCliffLevelPrefix = "castle_";

        bool IsHorizonCliffLevelMesh(const AnsiString& name)
        {
            const size_t length = std::strlen(kHorizonCliffLevelPrefix);
            return name.size() > length && std::memcmp(name.data(), kHorizonCliffLevelPrefix, length) == 0;
        }

        // 遠景のメッシュの頂点（行ごとに並んだ格子）から、格子 layout の中の升目の範囲を求める。頂点が格子の点に
        // 並んでいなければ失敗する
        bool HorizonMeshCellRange(const VariableArray<MeshVertexPnt>& vertices,
                                  const NorvesLib::Core::Rendering::Terrain::TerrainGridLayout& layout,
                                  uint32_t& outFirstColumn, uint32_t& outCellsX, uint32_t& outFirstRow,
                                  uint32_t& outCellsZ, AnsiString& error)
        {
            if (vertices.empty() || !(layout.Spacing > 0.0))
            {
                error = "遠景の段のメッシュが空か、格子の間隔が正でありません";
                return false;
            }
            float maxX = vertices[0].Position[0];
            float maxZ = vertices[0].Position[2];
            for (const MeshVertexPnt& vertex : vertices)
            {
                maxX = std::max(maxX, vertex.Position[0]);
                maxZ = std::max(maxZ, vertex.Position[2]);
            }
            const double firstColumn = (static_cast<double>(vertices[0].Position[0]) - layout.FirstX) / layout.Spacing;
            const double firstRow = (static_cast<double>(vertices[0].Position[2]) - layout.FirstZ) / layout.Spacing;
            const double cellsX = (static_cast<double>(maxX) - vertices[0].Position[0]) / layout.Spacing;
            const double cellsZ = (static_cast<double>(maxZ) - vertices[0].Position[2]) / layout.Spacing;
            outFirstColumn = static_cast<uint32_t>(std::lround(firstColumn));
            outFirstRow = static_cast<uint32_t>(std::lround(firstRow));
            outCellsX = static_cast<uint32_t>(std::lround(cellsX));
            outCellsZ = static_cast<uint32_t>(std::lround(cellsZ));
            const uint32_t sideX = outCellsX + 1;
            if (firstColumn < -0.5 || firstRow < -0.5 || outCellsX == 0 || outCellsZ == 0 ||
                static_cast<size_t>(sideX) * (outCellsZ + 1) != vertices.size() ||
                outFirstColumn + outCellsX >= layout.Columns || outFirstRow + outCellsZ >= layout.Rows)
            {
                error = "遠景の段のメッシュの頂点が、段の格子の区画として並んでいません";
                return false;
            }
            for (size_t index = 0; index < vertices.size(); ++index)
            {
                const double x = layout.FirstX + static_cast<double>(outFirstColumn + index % sideX) * layout.Spacing;
                const double z = layout.FirstZ + static_cast<double>(outFirstRow + index / sideX) * layout.Spacing;
                if (std::abs(vertices[index].Position[0] - x) > 1.0e-3 || std::abs(vertices[index].Position[2] - z) > 1.0e-3)
                {
                    error = "遠景の段のメッシュの頂点が、段の格子の点に並んでいません";
                    return false;
                }
            }
            return true;
        }

        // 遠景の段（名前が prefix で始まるメッシュをすべて並べた格子）の高さを読む。メッシュはどれも行ごとに並んだ
        // 格子の区画で、隣の区画と境の頂点を共有する。格子の点がすべて埋まらなければ失敗する
        bool LoadHorizonLevelGrid(NorvesLib::Core::Asset::AssetFileReader& reader,
                                  const VariableArray<NorvesLib::Core::Rendering::Terrain::TerrainHorizonMesh>& meshes,
                                  const char* prefix, VariableArray<float>& outHeights,
                                  NorvesLib::Core::Rendering::Terrain::TerrainGridLayout& outLayout,
                                  VariableArray<std::filesystem::path>& inputFiles, AnsiString& error)
        {
            const size_t prefixLength = std::strlen(prefix);
            struct LevelMesh
            {
                VariableArray<float> Positions;
            };
            VariableArray<LevelMesh> levelMeshes;
            double minX = std::numeric_limits<double>::max();
            double minZ = std::numeric_limits<double>::max();
            double maxX = -std::numeric_limits<double>::max();
            double maxZ = -std::numeric_limits<double>::max();
            double spacing = 0.0;
            for (const NorvesLib::Core::Rendering::Terrain::TerrainHorizonMesh& entry : meshes)
            {
                if (entry.Name.size() <= prefixLength || std::memcmp(entry.Name.data(), prefix, prefixLength) != 0)
                {
                    continue;
                }
                const uint64_t vertexBytes = static_cast<uint64_t>(entry.VertexCount) * 8u * sizeof(float);
                const uint64_t expectedBytes =
                    vertexBytes + static_cast<uint64_t>(entry.TriangleCount) * 3u * sizeof(uint32_t);
                NorvesLib::Core::Asset::AssetReadRequest request;
                request.InputPath = entry.FilePath;
                request.bAllowAbsolutePath = false;
                request.MaxReadBytes = expectedBytes;
                const NorvesLib::Core::Asset::AssetReadResult file = reader.Read(request);
                AnsiString sha256;
                if (!file.Succeeded() || static_cast<uint64_t>(file.Blob.GetSize()) != expectedBytes ||
                    !ComputeSha256Hex(file.Blob.GetData(), file.Blob.GetSize(), sha256) || sha256 != entry.Sha256)
                {
                    error = AnsiString("遠景の段のメッシュを読めないか、大きさ・SHA-256 が記述と違います: ") + entry.FilePath;
                    return false;
                }
                inputFiles.push_back(std::filesystem::u8path(file.Path.GetResolvedPath().c_str()));
                LevelMesh& mesh = levelMeshes.emplace_back();
                mesh.Positions.resize(static_cast<size_t>(entry.VertexCount) * 3u);
                for (uint32_t index = 0; index < entry.VertexCount; ++index)
                {
                    float values[8];
                    std::memcpy(values, file.Blob.GetData() + static_cast<size_t>(index) * sizeof(values), sizeof(values));
                    for (int axis = 0; axis < 3; ++axis)
                    {
                        mesh.Positions[static_cast<size_t>(index) * 3u + axis] = values[axis];
                    }
                    minX = std::min(minX, static_cast<double>(values[0]));
                    maxX = std::max(maxX, static_cast<double>(values[0]));
                    minZ = std::min(minZ, static_cast<double>(values[2]));
                    maxZ = std::max(maxZ, static_cast<double>(values[2]));
                }
                if (spacing == 0.0 && entry.VertexCount > 1u)
                {
                    spacing = static_cast<double>(mesh.Positions[3] - mesh.Positions[0]);
                }
            }
            if (levelMeshes.empty() || !(spacing > 0.0))
            {
                error = AnsiString("遠景の記述に、崖の細部を焼く段のメッシュがありません: ") + prefix;
                return false;
            }
            outLayout.FirstX = minX;
            outLayout.FirstZ = minZ;
            outLayout.Spacing = spacing;
            outLayout.Columns = static_cast<uint32_t>(std::lround((maxX - minX) / spacing)) + 1u;
            outLayout.Rows = static_cast<uint32_t>(std::lround((maxZ - minZ) / spacing)) + 1u;
            outHeights.assign(static_cast<size_t>(outLayout.Columns) * outLayout.Rows,
                              std::numeric_limits<float>::quiet_NaN());
            for (const LevelMesh& mesh : levelMeshes)
            {
                for (size_t index = 0; index + 2 < mesh.Positions.size(); index += 3)
                {
                    const double column = (static_cast<double>(mesh.Positions[index]) - minX) / spacing;
                    const double row = (static_cast<double>(mesh.Positions[index + 2]) - minZ) / spacing;
                    const long roundedColumn = std::lround(column);
                    const long roundedRow = std::lround(row);
                    if (std::abs(column - static_cast<double>(roundedColumn)) > 1.0e-3 ||
                        std::abs(row - static_cast<double>(roundedRow)) > 1.0e-3)
                    {
                        error = "遠景の段のメッシュの頂点が、段の格子の点に並んでいません";
                        return false;
                    }
                    outHeights[static_cast<size_t>(roundedRow) * outLayout.Columns + static_cast<size_t>(roundedColumn)] =
                        mesh.Positions[index + 1];
                }
            }
            for (const float height : outHeights)
            {
                if (!std::isfinite(height))
                {
                    error = "遠景の段のメッシュを並べた格子に、高さの無い点があります";
                    return false;
                }
            }
            return true;
        }

        // 遠景の地形の記述（WastelandTerrain::kHorizonDescriptorPath。Scripts/Terrain/HorizonDem.py が書く）の meshIndex 番目の
        // メッシュを焼く（一覧では source_path をこの記述にした terrain-tile:dem:<meshIndex>,0）。メッシュのファイルの SHA-256 が
        // 記述と違えば失敗する。法線が NaN の頂点（近景の格子の外周）は、近景の区画と同じ SampleNormal で埋める。
        // 開いた外周（区画の境・縫い目の帯の両端・DEM の外の縁）の頂点は階層のどの段でも動かさない
        bool CookTerrainHorizonMeshInternal(const uint8_t* inputBytes, size_t inputSize, uint32_t meshIndex,
                                            uint32_t tileZ, MeshCookResult& outResult, AnsiString& error,
                                            uint32_t fallbackMinTriangles, uint32_t dagRootMaxClusters,
                                            bool bAllowCliffDetail)
        {
            namespace Terrain = NorvesLib::Core::Rendering::Terrain;
            namespace Spec = NorvesLib::Core::Rendering::Terrain::WastelandTerrain;

            NorvesLib::Core::Asset::AssetFileReader reader;
            NorvesLib::Core::Asset::AssetReadRequest descriptorRequest;
            descriptorRequest.InputPath = Spec::kHorizonDescriptorPath;
            descriptorRequest.bAllowAbsolutePath = false;
            descriptorRequest.MaxReadBytes = 4u * 1024u * 1024u;
            const NorvesLib::Core::Asset::AssetReadResult descriptor = reader.Read(descriptorRequest);
            if (!descriptor.Succeeded() || inputSize != descriptor.Blob.GetSize() ||
                std::memcmp(inputBytes, descriptor.Blob.GetData(), inputSize) != 0)
            {
                error = AnsiString("遠景の入力（一覧の source_path）が、遠景の地形の記述と違うか読めません: ") +
                        Spec::kHorizonDescriptorPath;
                return false;
            }
            VariableArray<Terrain::TerrainHorizonMesh> meshes;
            if (!Terrain::LoadTerrainHorizonMeshes(Spec::kHorizonDescriptorPath, meshes, error))
            {
                return false;
            }
            if (tileZ != 0 || meshIndex >= meshes.size())
            {
                error = AnsiString("遠景のメッシュの番号が記述の並び（") + FormatInteger(static_cast<int>(meshes.size())) +
                        " 個）の外です（terrain-tile:dem:<番号>,0）";
                return false;
            }
            const Terrain::TerrainHorizonMesh& entry = meshes[meshIndex];
            const uint64_t vertexBytes = static_cast<uint64_t>(entry.VertexCount) * 8u * sizeof(float);
            const uint64_t expectedBytes = vertexBytes + static_cast<uint64_t>(entry.TriangleCount) * 3u * sizeof(uint32_t);
            NorvesLib::Core::Asset::AssetReadRequest meshRequest;
            meshRequest.InputPath = entry.FilePath;
            meshRequest.bAllowAbsolutePath = false;
            meshRequest.MaxReadBytes = expectedBytes;
            const NorvesLib::Core::Asset::AssetReadResult file = reader.Read(meshRequest);
            if (!file.Succeeded() || static_cast<uint64_t>(file.Blob.GetSize()) != expectedBytes)
            {
                error = AnsiString("遠景のメッシュのファイルを読めないか、大きさが頂点 × 32 + 三角形 × 12 バイトと違います: ") +
                        entry.FilePath;
                return false;
            }
            AnsiString fileSha256;
            if (!ComputeSha256Hex(file.Blob.GetData(), file.Blob.GetSize(), fileSha256) || fileSha256 != entry.Sha256)
            {
                error = AnsiString("遠景のメッシュのファイルの SHA-256 が記述と違います（メッシュを書き直したら記述も書き直す）: ") +
                        entry.FilePath;
                return false;
            }

            VariableArray<std::filesystem::path> inputFiles;
            inputFiles.push_back(std::filesystem::u8path(descriptor.Path.GetResolvedPath().c_str()));
            inputFiles.push_back(std::filesystem::u8path(file.Path.GetResolvedPath().c_str()));

            // 近景の格子の外周の頂点の法線は、近景の区画（BuildDemTerrainTile）と同じ式で埋める
            NorvesLib::Core::Container::TSharedPtr<const Terrain::TerrainHeightField> nearField;
            float nearNormalSpacing = 0.0f;
            uint32_t normalsFromGrid = 0;
            VariableArray<MeshVertexPnt> vertices;
            vertices.resize(entry.VertexCount);
            const uint8_t* source = file.Blob.GetData();
            for (uint32_t index = 0; index < entry.VertexCount; ++index)
            {
                float values[8];
                std::memcpy(values, source + static_cast<size_t>(index) * sizeof(values), sizeof(values));
                MeshVertexPnt& vertex = vertices[index];
                for (uint32_t axis = 0; axis < 3; ++axis)
                {
                    vertex.Position[axis] = values[axis];
                    vertex.Normal[axis] = values[3 + axis];
                }
                vertex.TexCoord[0] = values[6];
                vertex.TexCoord[1] = values[7];
                if (std::isnan(vertex.Normal[0]))
                {
                    if (!nearField)
                    {
                        AnsiString loadError;
                        nearField = Spec::LoadDemGrid(loadError);
                        if (!nearField)
                        {
                            error = loadError;
                            return false;
                        }
                        const auto gridDescriptor = ReadDemGridDescriptor();
                        if (!gridDescriptor.Succeeded())
                        {
                            error = AnsiString("DEM の格子の記述を読めません: ") + Spec::kDemGridDescriptorPath;
                            return false;
                        }
                        JsonDocument gridDocument;
                        if (!AppendDemGridInputs(gridDescriptor, gridDocument, inputFiles, error))
                        {
                            return false;
                        }
                        nearNormalSpacing = static_cast<float>(nearField->GetGridLayout().Spacing * 0.5);
                    }
                    if (!nearField->Contains(vertex.Position[0], vertex.Position[2]))
                    {
                        error = "遠景のメッシュの、法線を近景の格子から引く頂点が近景の格子の外にあります";
                        return false;
                    }
                    const Terrain::TerrainNormal normal =
                        nearField->SampleNormal(vertex.Position[0], vertex.Position[2], nearNormalSpacing);
                    vertex.Normal[0] = normal.X;
                    vertex.Normal[1] = normal.Y;
                    vertex.Normal[2] = normal.Z;
                    ++normalsFromGrid;
                }
                const bool bFinite = std::isfinite(values[0]) && std::isfinite(values[1]) && std::isfinite(values[2]) &&
                                     std::isfinite(values[6]) && std::isfinite(values[7]);
                if (!bFinite || !std::isfinite(vertex.Normal[0]) || !std::isfinite(vertex.Normal[1]) ||
                    !std::isfinite(vertex.Normal[2]))
                {
                    error = "遠景のメッシュの頂点の位置・法線・UV が有限でありません";
                    return false;
                }
            }
            VariableArray<uint32_t> indices;
            indices.resize(static_cast<size_t>(entry.TriangleCount) * 3u);
            std::memcpy(indices.data(), source + vertexBytes, indices.size() * sizeof(uint32_t));
            for (const uint32_t index : indices)
            {
                if (index >= entry.VertexCount)
                {
                    error = "遠景のメッシュの三角形が頂点の並びの外を指しています";
                    return false;
                }
            }

            // castle の段の区画が崖の細部を焼く範囲（TerrainCliffDetail.cpp の遠景の範囲）に掛かれば、急な升目を細分して
            // 地層の凹凸を押し出す。区画の境の点が隣の区画と同じになるよう、格子は castle の段のメッシュをすべて並べて作る
            bool bCliffDetail = false;
            if (bAllowCliffDetail && IsHorizonCliffLevelMesh(entry.Name))
            {
                TerrainCliffHorizonGrid grid;
                VariableArray<float> levelHeights;
                if (!LoadHorizonLevelGrid(reader, meshes, kHorizonCliffLevelPrefix, levelHeights, grid.Layout,
                                          inputFiles, error))
                {
                    return false;
                }
                grid.Heights = levelHeights.data();
                uint32_t firstColumn = 0;
                uint32_t cellsX = 0;
                uint32_t firstRow = 0;
                uint32_t cellsZ = 0;
                if (!HorizonMeshCellRange(vertices, grid.Layout, firstColumn, cellsX, firstRow, cellsZ, error))
                {
                    return false;
                }
                if (TerrainCliffHorizonTileIntersects(grid, firstColumn, cellsX, firstRow, cellsZ))
                {
                    static_assert(sizeof(TerrainCliffVertex) == sizeof(MeshVertexPnt));
                    VariableArray<TerrainCliffVertex> cliffVertices(vertices.size());
                    std::memcpy(cliffVertices.data(), vertices.data(), vertices.size() * sizeof(MeshVertexPnt));
                    TerrainCliffTileStats cliffStats;
                    if (!BuildTerrainCliffHorizonTile(grid, firstColumn, cellsX, firstRow, cellsZ, Spec::kTextureTileMeters,
                                                      cliffVertices, indices, cliffStats, error))
                    {
                        return false;
                    }
                    vertices.resize(cliffVertices.size());
                    std::memcpy(vertices.data(), cliffVertices.data(), cliffVertices.size() * sizeof(MeshVertexPnt));
                    bCliffDetail = true;
                    std::printf("TERRAIN_CLIFF_DETAIL horizon=%s refined_cells=%u transition_cells=%u displaced_vertices=%u "
                                "vertices=%zu triangles=%zu\n",
                                entry.Name.c_str(), cliffStats.RefinedCells, cliffStats.TransitionCells,
                                cliffStats.DisplacedVertices, vertices.size(), indices.size() / 3);
                }
            }

            MaterialReferences materialReferences;
            MeshCookResult v1Result;
            if (!CookLodGraphMesh(vertices, indices, materialReferences, v1Result, error, fallbackMinTriangles,
                                  dagRootMaxClusters, 0, true))
            {
                return false;
            }
            uint64_t hash = Format::Fnv1a64OffsetBasis;
            hash = Fnv1a64Update(hash, reinterpret_cast<const uint8_t*>(fileSha256.data()), fileSha256.size());
            hash = Fnv1a64Update(hash, descriptor.Blob.GetData(), descriptor.Blob.GetSize());
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(meshIndex));
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(std::bit_cast<uint32_t>(Spec::kTextureTileMeters)));
            if (bCliffDetail)
            {
                hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(kTerrainCliffDetailVersion));
            }
            v1Result.SourceHash = hash;
            v1Result.InputFiles = std::move(inputFiles);
            std::printf("TERRAIN_HORIZON_MESH index=%u name=%s vertices=%zu triangles=%zu normals_from_grid=%u sha256=%s\n",
                        meshIndex, entry.Name.c_str(), vertices.size(), indices.size() / 3, normalsFromGrid,
                        fileSha256.c_str());
            outResult = std::move(v1Result);
            return true;
        }

        // DEM の格子の区画 (tileX, tileZ) を焼く（--generate terrain-tile:dem:<x>,<z>）。区画の数と格子の間隔は格子の記述
        // から決まり、外周の頂点は階層のどの段でも動かさない。元のハッシュには格子の SHA-256・記述の中身・区画の割り方を入れる。
        // 入力が遠景の地形の記述なら、(x, 0) は遠景の x 番目のメッシュ（CookTerrainHorizonMeshInternal）
        bool CookTerrainDemTileInternal(const uint8_t* inputBytes, size_t inputSize, uint32_t tileX, uint32_t tileZ,
                                        AnsiStringView format, AnsiStringView logicalPath, MeshCookResult& outResult,
                                        AnsiString& error, uint32_t fallbackMinTriangles, uint32_t dagRootMaxClusters,
                                        bool bAllowCliffDetail)
        {
            namespace Spec = NorvesLib::Core::Rendering::Terrain::WastelandTerrain;

            if (format != SupportedMeshFormatLodGraph)
            {
                error = "terrain-tile は NVMESH v1 "
                        "の形式（nvmesh.v1.mesh3d.pnt.u32.lodgraph）だけを焼けます";
                return false;
            }
            if (!ValidateRelativePath(logicalPath, "model logical path", error))
            {
                return false;
            }
            if (IsTerrainHorizonDescriptor(inputBytes, inputSize))
            {
                return CookTerrainHorizonMeshInternal(inputBytes, inputSize, tileX, tileZ, outResult, error,
                                                      fallbackMinTriangles, dagRootMaxClusters, bAllowCliffDetail);
            }

            DemTerrainSource source;
            if (!LoadDemTerrainSource(inputBytes, inputSize, source, error))
            {
                return false;
            }
            VariableArray<MeshVertexPnt> vertices;
            VariableArray<uint32_t> indices;
            // 崖の細部を焼く範囲（TerrainCliffDetail.cpp の近景の範囲）に掛かる区画は、急な升目を細分して地層の凹凸を押し出す。
            // bAllowCliffDetail が偽（terrain-tile:dem-plain）なら、どの区画も DEM の格子のまま焼く
            uint32_t firstColumn = 0;
            uint32_t cellsX = 0;
            uint32_t firstRow = 0;
            uint32_t cellsZ = 0;
            Spec::DemTileCellRange(tileX, source.Layout.Columns, firstColumn, cellsX);
            Spec::DemTileCellRange(tileZ, source.Layout.Rows, firstRow, cellsZ);
            const bool bCliffDetail = bAllowCliffDetail && cellsX != 0 && cellsZ != 0 &&
                                      TerrainCliffTileIntersects(source.Layout, firstColumn, cellsX, firstRow, cellsZ);
            if (bCliffDetail)
            {
                VariableArray<TerrainCliffVertex> cliffVertices;
                TerrainCliffTileStats cliffStats;
                if (!BuildTerrainCliffTile(*source.Field, firstColumn, cellsX, firstRow, cellsZ, Spec::kTextureTileMeters,
                                           cliffVertices, indices, cliffStats, error))
                {
                    return false;
                }
                vertices.resize(cliffVertices.size());
                static_assert(sizeof(TerrainCliffVertex) == sizeof(MeshVertexPnt));
                std::memcpy(vertices.data(), cliffVertices.data(), cliffVertices.size() * sizeof(MeshVertexPnt));
                std::printf("TERRAIN_CLIFF_DETAIL tile=%u,%u refined_cells=%u transition_cells=%u displaced_vertices=%u "
                            "vertices=%zu triangles=%zu\n",
                            tileX, tileZ, cliffStats.RefinedCells, cliffStats.TransitionCells,
                            cliffStats.DisplacedVertices, vertices.size(), indices.size() / 3);
            }
            else if (!BuildDemTerrainTile(source, tileX, tileZ, vertices, indices, error))
            {
                return false;
            }

            MaterialReferences materialReferences;
            MeshCookResult v1Result;
            if (!CookLodGraphMesh(vertices, indices, materialReferences, v1Result, error, fallbackMinTriangles,
                                  dagRootMaxClusters, 0, true))
            {
                return false;
            }

            uint64_t hash = Format::Fnv1a64OffsetBasis;
            hash = Fnv1a64Update(hash, reinterpret_cast<const uint8_t*>(source.GridSha256.data()),
                                 source.GridSha256.size());
            hash = Fnv1a64UpdateLe64(hash, source.DescriptorHash);
            hash = HashOutpostGradingIfTouched(hash, source.Layout, firstColumn, cellsX, firstRow, cellsZ);
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(tileX));
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(tileZ));
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(Spec::kDemTileCells));
            hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(std::bit_cast<uint32_t>(Spec::kTextureTileMeters)));
            if (bCliffDetail)
            {
                hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(kTerrainCliffDetailVersion));
                if (TerrainCliffCarveTouches(source.Layout, firstColumn, cellsX, firstRow, cellsZ))
                {
                    hash = Fnv1a64UpdateLe64(hash, static_cast<uint64_t>(kTerrainCliffCarveVersion));
                }
            }
            v1Result.SourceHash = hash;
            v1Result.InputFiles = std::move(source.InputFiles);
            std::printf("TERRAIN_DEM_TILE tile=%u,%u tiles=%ux%u grid=%ux%u spacing=%.9g vertices=%zu triangles=%zu "
                        "grid_sha256=%s\n",
                        tileX, tileZ, source.TilesX, source.TilesZ, source.Layout.Columns, source.Layout.Rows,
                        source.Layout.Spacing, vertices.size(), indices.size() / 3, source.GridSha256.c_str());
            outResult = std::move(v1Result);
            return true;
        }

        // 区画と蓋で同じ格子点を同じ世界座標に丸め、法線も地形全体の高さ場から求める。
        bool BuildTerrainNvtrnVertex(const Core::Rendering::Terrain::TerrainHeightField& field,
                                     const Core::Rendering::Terrain::TerrainGridLayout& layout,
                                     uint32_t globalColumn, uint32_t globalRow, MeshVertexPnt& vertex, AnsiString& error)
        {
            namespace Terrain = NorvesLib::Core::Rendering::Terrain;
            const float normalSpacing = static_cast<float>(layout.Spacing * 0.5);
            const double lastX = layout.FirstX + static_cast<double>(layout.Columns - 1) * layout.Spacing;
            const double lastZ = layout.FirstZ + static_cast<double>(layout.Rows - 1) * layout.Spacing;
            // float に丸めた端が格子の外へ出たときだけ、法線の採取点を最も近い内側の float に寄せる。
            const auto sampleCoordinate = [](float value, double first, double last)
            {
                if (static_cast<double>(value) < first)
                {
                    return std::nextafter(value, std::numeric_limits<float>::infinity());
                }
                if (static_cast<double>(value) > last)
                {
                    return std::nextafter(value, -std::numeric_limits<float>::infinity());
                }
                return value;
            };
            const float x = static_cast<float>(layout.FirstX + static_cast<double>(globalColumn) * layout.Spacing);
            const float z = static_cast<float>(layout.FirstZ + static_cast<double>(globalRow) * layout.Spacing);
            const float y = field.GetGridVertexHeight(globalColumn, globalRow);
            Terrain::TerrainNormal normal = field.SampleNormal(x, z, normalSpacing);
            if (!field.Contains(x, z))
            {
                normal = field.SampleNormal(sampleCoordinate(x, layout.FirstX, lastX),
                                             sampleCoordinate(z, layout.FirstZ, lastZ), normalSpacing);
            }
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) ||
                !std::isfinite(normal.X) || !std::isfinite(normal.Y) || !std::isfinite(normal.Z))
            {
                error = "NVTRN の頂点の位置・法線が有限でありません";
                return false;
            }
            vertex.Position[0] = x;
            vertex.Position[1] = y;
            vertex.Position[2] = z;
            vertex.Normal[0] = normal.X;
            vertex.Normal[1] = normal.Y;
            vertex.Normal[2] = normal.Z;
            vertex.TexCoord[0] = x / kTerrainNvtrnTextureTileMeters;
            vertex.TexCoord[1] = z / kTerrainNvtrnTextureTileMeters;
            return true;
        }

        // 各行で升目の左右の頂点が連続するので、上下の行の左端だけを受け取る。
        void AppendTerrainNvtrnCell(VariableArray<uint32_t>& indices, uint32_t column, uint32_t row,
                                    uint32_t i00, uint32_t i01)
        {
            const uint32_t i10 = i00 + 1;
            const uint32_t i11 = i01 + 1;
            if (Core::Rendering::Terrain::UsesMainDiagonal(column, row))
            {
                indices.push_back(i00);
                indices.push_back(i10);
                indices.push_back(i11);
                indices.push_back(i00);
                indices.push_back(i11);
                indices.push_back(i01);
            }
            else
            {
                indices.push_back(i00);
                indices.push_back(i10);
                indices.push_back(i01);
                indices.push_back(i10);
                indices.push_back(i11);
                indices.push_back(i01);
            }
        }

        bool BuildTerrainNvtrnTileGeometryInternal(const Core::Asset::CookedTerrainData& terrain,
            uint32_t tileX, uint32_t tileZ, TerrainNvtrnTileGeometry& outGeometry, AnsiString& error)
        {
            namespace Terrain = NorvesLib::Core::Rendering::Terrain;
            outGeometry = {};
            if (tileX >= terrain.TileCountX || tileZ >= terrain.TileCountZ)
            {
                error = AnsiString("terrain-tile:nvtrn の区画番号が範囲外です: tiles=") +
                        FormatInteger(terrain.TileCountX) + "x" + FormatInteger(terrain.TileCountZ);
                return false;
            }
            AnsiString fieldError;
            const auto field = Terrain::TerrainHeightField::CreateFromCookedTerrain(terrain, fieldError);
            if (!field)
            {
                error = AnsiString("NVTRN から高さ場を作れません: ") + fieldError;
                return false;
            }

            const Terrain::TerrainGridLayout layout = field->GetGridLayout();
            const uint32_t cells = terrain.TileCells;
            const uint32_t side = cells + 1;
            const uint32_t firstColumn = tileX * cells;
            const uint32_t firstRow = tileZ * cells;

            // 区画に重なる区間だけを切り出す。穴が掛からない区画には印の配列を作らない。
            VariableArray<uint8_t> holes;
            for (const auto& hole : terrain.SurfaceHoles)
            {
                for (const auto& span : hole.Spans)
                {
                    if (span.CellZ < firstRow || span.CellZ >= firstRow + cells)
                    {
                        continue;
                    }
                    const uint32_t begin = std::max(firstColumn, span.CellX);
                    const uint32_t end = std::min(firstColumn + cells, span.CellX + span.CellCount);
                    if (begin >= end)
                    {
                        continue;
                    }
                    if (holes.empty())
                    {
                        holes.resize(static_cast<size_t>(cells) * cells);
                    }
                    const size_t offset = static_cast<size_t>(span.CellZ - firstRow) * cells + (begin - firstColumn);
                    std::fill_n(holes.data() + offset, end - begin, uint8_t{1});
                }
            }

            auto& indices = outGeometry.Indices;
            indices.reserve(static_cast<size_t>(cells) * cells * 6);
            for (uint32_t row = 0; row < cells; ++row)
            {
                for (uint32_t column = 0; column < cells; ++column)
                {
                    if (!holes.empty() && holes[static_cast<size_t>(row) * cells + column])
                    {
                        continue;
                    }
                    const uint32_t i00 = row * side + column;
                    AppendTerrainNvtrnCell(indices, firstColumn + column, firstRow + row, i00, i00 + side);
                }
            }
            if (indices.empty())
            {
                error = AnsiString("地表の穴を除くと区画 (") + FormatInteger(tileX) + "," + FormatInteger(tileZ) +
                        ") に三角形が残りません";
                return false;
            }

            // 穴の内側で使われない頂点を飛ばし、格子の順を保って番号を詰める。
            VariableArray<uint32_t> remap;
            if (!holes.empty())
            {
                remap.resize(static_cast<size_t>(side) * side);
                for (uint32_t index : indices)
                {
                    remap[index] = 1;
                }
            }
            auto& vertices = outGeometry.Vertices;
            vertices.reserve(static_cast<size_t>(side) * side);
            for (uint32_t row = 0; row < side; ++row)
            {
                for (uint32_t column = 0; column < side; ++column)
                {
                    if (!remap.empty())
                    {
                        auto& index = remap[static_cast<size_t>(row) * side + column];
                        if (index == 0)
                        {
                            continue;
                        }
                        index = static_cast<uint32_t>(vertices.size());
                    }
                    if (!BuildTerrainNvtrnVertex(*field, layout, firstColumn + column, firstRow + row,
                                                 vertices.emplace_back(), error))
                    {
                        return false;
                    }
                }
            }
            if (!remap.empty())
            {
                for (auto& index : indices)
                {
                    index = remap[index];
                }
            }
            return true;
        }

        bool BuildTerrainNvtrnHoleLidGeometryInternal(const Core::Asset::CookedTerrainData& terrain,
            uint32_t holeId, AnsiStringView logicalPath, TerrainNvtrnTileGeometry& outGeometry, AnsiString& error)
        {
            namespace Terrain = NorvesLib::Core::Rendering::Terrain;
            outGeometry = {};
            const auto* hole = terrain.FindSurfaceHole(holeId);
            if (!hole)
            {
                error = AnsiString("地表の穴の番号 ") + FormatInteger(holeId) + " が見つかりません。登録された番号: ";
                if (terrain.SurfaceHoles.empty())
                {
                    error += "なし";
                }
                for (size_t i = 0; i < terrain.SurfaceHoles.size() && i < 8; ++i)
                {
                    if (i != 0)
                    {
                        error += ", ";
                    }
                    error += FormatInteger(terrain.SurfaceHoles[i].Id);
                }
                if (terrain.SurfaceHoles.size() > 8)
                {
                    error += " ほか";
                }
                return false;
            }
            if (!logicalPath.empty() && logicalPath != AnsiStringView(hole->LidLogicalPath))
            {
                error = AnsiString("地表の穴 ") + FormatInteger(holeId) + " の蓋の論理パスが一致しません。指定: " +
                        AnsiString(logicalPath) + "、表: " + hole->LidLogicalPath;
                return false;
            }
            AnsiString fieldError;
            const auto field = Terrain::TerrainHeightField::CreateFromCookedTerrain(terrain, fieldError);
            if (!field)
            {
                error = AnsiString("NVTRN から高さ場を作れません: ") + fieldError;
                return false;
            }

            const Terrain::TerrainGridLayout layout = field->GetGridLayout();

            // 区間の上下の格子点だけを集める。行順に並べて、隣の行と共有する点を 1 つにまとめる。
            const uint64_t stride = layout.Columns;
            VariableArray<uint64_t> points;
            size_t cellCount = 0;
            for (const auto& span : hole->Spans)
            {
                const uint64_t first = span.CellZ * stride + span.CellX;
                for (uint64_t x = 0; x <= span.CellCount; ++x)
                {
                    points.push_back(first + x);
                    points.push_back(first + x + stride);
                }
                cellCount += span.CellCount;
            }
            std::sort(points.begin(), points.end());
            points.erase(std::unique(points.begin(), points.end()), points.end());
            if (points.size() > UINT32_MAX || cellCount > UINT32_MAX / 6)
            {
                error = "地表の穴の蓋の頂点数または索引数が上限を超えています";
                return false;
            }
            auto& vertices = outGeometry.Vertices;
            vertices.reserve(points.size());
            for (uint64_t point : points)
            {
                if (!BuildTerrainNvtrnVertex(*field, layout, static_cast<uint32_t>(point % stride),
                                             static_cast<uint32_t>(point / stride), vertices.emplace_back(), error))
                {
                    return false;
                }
            }

            auto& indices = outGeometry.Indices;
            indices.reserve(cellCount * 6);
            const auto indexOf = [&](uint64_t point)
            {
                return static_cast<uint32_t>(std::lower_bound(points.begin(), points.end(), point) - points.begin());
            };
            for (const auto& span : hole->Spans)
            {
                const uint64_t first = span.CellZ * stride + span.CellX;
                const uint32_t top = indexOf(first);
                const uint32_t bottom = indexOf(first + stride);
                for (uint32_t x = 0; x < span.CellCount; ++x)
                {
                    AppendTerrainNvtrnCell(indices, span.CellX + x, span.CellZ, top + x, bottom + x);
                }
            }
            return true;
        }

        // 地形の記述または NVTRN を読み、近景の区画・外周の区画・地表の穴の蓋を同じ設定で焼く。
        bool CookTerrainNvtrnTileInternal(const uint8_t* inputBytes, size_t inputSize,
                                          const std::filesystem::path& inputPath, uint32_t tileX, uint32_t tileZ,
                                          AnsiStringView format, AnsiStringView logicalPath, MeshCookResult& outResult,
                                          AnsiString& error, uint32_t fallbackMinTriangles, uint32_t dagRootMaxClusters,
                                          TerrainTileSource source)
        {
            namespace Asset = NorvesLib::Core::Asset;
            namespace TerrainFormat = NorvesLib::Core::Asset::CookedTerrainFormatV0;

            if (format != SupportedMeshFormatLodGraph)
            {
                error = "terrain-tile:nvtrn は nvmesh.v1.mesh3d.pnt.u32.lodgraph だけを焼けます";
                return false;
            }
            if (!ValidateMeshLogicalPath(logicalPath, error))
            {
                return false;
            }
            if (inputBytes == nullptr && inputSize != 0)
            {
                error = "terrain-tile:nvtrn の入力バイト列が不正です";
                return false;
            }

            TerrainSpecCookResult specResult;
            const uint8_t* nvtrnBytes = inputBytes;
            size_t nvtrnSize = inputSize;
            if (inputSize < TerrainFormat::MagicSize ||
                std::memcmp(inputBytes, TerrainFormat::Magic, TerrainFormat::MagicSize) != 0)
            {
                if (!CookTerrainSpecFile(inputPath, specResult, error))
                {
                    return false;
                }
                nvtrnBytes = specResult.Build.NvtrnBytes.data();
                nvtrnSize = specResult.Build.NvtrnBytes.size();
            }

            const auto parsed = Asset::ParseCookedTerrain(AssetBlob::CopyBytes({nvtrnBytes, nvtrnSize}));
            if (!parsed.Succeeded())
            {
                error = AnsiString("NVTRN の解析に失敗しました: status=") + FormatInteger(static_cast<int>(parsed.Status));
                return false;
            }
            const Asset::CookedTerrainData& terrain = parsed.Terrain;
            TerrainNvtrnTileGeometry geometry;
            const bool bOuter = source == TerrainTileSource::NvtrnOuter;
            const bool bLid = source == TerrainTileSource::NvtrnHoleLid;
            const bool bBuilt = bLid ? BuildTerrainNvtrnHoleLidGeometryInternal(terrain, tileX, logicalPath, geometry, error)
                              : bOuter ? BuildTerrainNvtrnOuterTileGeometry(terrain, tileX, tileZ, geometry, error)
                                       : BuildTerrainNvtrnTileGeometry(terrain, tileX, tileZ, geometry, error);
            if (!bBuilt)
            {
                return false;
            }
            const auto& vertices = geometry.Vertices;
            const auto& indices = geometry.Indices;
            const uint32_t cells = bOuter ? terrain.OuterRing.TileCells : terrain.TileCells;
            MeshCookResult result;
            const bool bHasHoles = source == TerrainTileSource::Nvtrn &&
                                   indices.size() / 6 < static_cast<size_t>(cells) * cells;
            if (!CookLodGraphMesh(vertices, indices, {}, result, error, fallbackMinTriangles, dagRootMaxClusters,
                                  0, true, {}, bLid || bHasHoles))
            {
                return false;
            }
            uint64_t hash = Fnv1a64Update(Format::Fnv1a64OffsetBasis, nvtrnBytes, nvtrnSize);
            if (bOuter || bLid)
            {
                const AnsiStringView marker = bLid ? "terrain-tile:nvtrn:hole-lid" : "terrain-tile:nvtrn:outer";
                hash = Fnv1a64Update(hash, reinterpret_cast<const uint8_t*>(marker.data()), marker.size());
            }
            hash = Fnv1a64UpdateLe64(hash, tileX);
            if (!bLid)
            {
                hash = Fnv1a64UpdateLe64(hash, tileZ);
                hash = Fnv1a64UpdateLe64(hash, cells);
            }
            hash = Fnv1a64UpdateLe64(hash, std::bit_cast<uint32_t>(kTerrainNvtrnTextureTileMeters));
            hash = Fnv1a64UpdateLe64(hash, kTerrainNvtrnTileVersion);
            result.SourceHash = hash;
            result.InputFiles = std::move(specResult.InputFiles);
            if (bLid)
            {
                std::printf("TERRAIN_NVTRN_HOLE_LID id=%u cells=%zu vertices=%zu triangles=%zu\n",
                            tileX, indices.size() / 6, vertices.size(), indices.size() / 3);
            }
            else if (bOuter)
            {
                std::printf("TERRAIN_NVTRN_OUTER_TILE tile=%u,%u tiles=%ux%u vertices=%zu triangles=%zu edge_vertices=%u\n",
                    tileX, tileZ, terrain.OuterRing.TileCountX, terrain.OuterRing.TileCountZ,
                    vertices.size(), indices.size() / 3, geometry.EdgeVertexCount);
            }
            else
            {
                std::printf("TERRAIN_NVTRN_TILE tile=%u,%u tiles=%ux%u vertices=%zu triangles=%zu\n",
                            tileX, tileZ, terrain.TileCountX, terrain.TileCountZ, vertices.size(), indices.size() / 3);
            }
            outResult = std::move(result);
            return true;
        }

        struct SkeletalStringReference
        {
            uint64_t Offset = 0;
            uint32_t Length = 0;
        };

        bool AppendSkeletalString(const String& value,
                                  VariableArray<uint8_t>& stringTable,
                                  SkeletalStringReference& outReference,
                                  AnsiString& error)
        {
            using Char = String::value_type;
            const auto measured = Core::Asset::MeasureSkeletalNameEncoding<Char>(2, {value.data(), value.size()});
            if (!measured.Succeeded() || stringTable.size() > UINT32_MAX - measured.ByteCount)
            {
                error = "骨格名のUTF-8変換または32bit文字列表上限の検査に失敗しました";
                return false;
            }
            const size_t offset = stringTable.size();
            stringTable.resize(offset + measured.ByteCount);
            uint8_t* destination = measured.ByteCount == 0 ? nullptr : stringTable.data() + offset;
            if (!Core::Asset::EncodeSkeletalWireName<Char>(2, {value.data(), value.size()},
                    {destination, measured.ByteCount}).Succeeded())
            {
                stringTable.resize(offset);
                error = "骨格名をUTF-8へ変換できません";
                return false;
            }
            outReference = {offset, static_cast<uint32_t>(measured.ByteCount)};
            return true;
        }

        bool BuildNvskelBytes(const NorvesLib::Core::Skeletal::SkeletalGltfData& skeletal,
                              MeshByteArray& outBytes,
                              AnsiString& error, uint64_t maxBytes = UINT64_MAX)
        {
            if (!Core::Asset::IsValidSkeletalVertexExtras(
                    {skeletal.VertexExtras.data(), skeletal.VertexExtras.size()},
                    skeletal.VertexExtraFlags, skeletal.Vertices.size()))
            {
                error = "NVSKELの頂点拡張の件数、属性フラグ、接線またはUV1の値が不正です";
                return false;
            }
            for (const auto& clip : skeletal.Clips)
            {
                if (!clip.RootMotion.empty())
                {
                    error = "root_motion_requires_clipbank_v1";
                    return false;
                }
            }
            namespace SkeletalFormat = NorvesLib::Core::Asset::CookedSkeletalFormatV0;
            namespace SkeletalHeader = SkeletalFormat::HeaderOffset;
            namespace V02 = Core::Asset::CookedSkeletalFormatV02;
            const auto layout = Core::Skeletal::ResolveSkeletalSubmeshLayout(
                {skeletal.SubMeshes.data(), skeletal.SubMeshes.size()}, skeletal.Indices.size(), skeletal.MaterialSlots.size());
            if (!layout.Succeeded())
            {
                error = "骨格submesh/材質slotの所有範囲が不正です";
                return false;
            }
            VariableArray<Core::Skeletal::SkeletalSubMesh> submeshes = skeletal.SubMeshes;
            VariableArray<Core::Skeletal::SkeletalMaterialSlot> slots = skeletal.MaterialSlots;
            if (layout.bUsesImplicitSingleSubmesh)
            {
                submeshes.push_back(layout.ImplicitSubmesh);
                Core::Skeletal::SkeletalMaterialSlot slot;
                slot.Name = "Default";
                slots.push_back(std::move(slot));
            }
            if (skeletal.Vertices.empty() || skeletal.Indices.empty() || skeletal.Joints.empty() ||
                (skeletal.Clips.empty() || skeletal.Clips.size() > UINT32_MAX) || skeletal.Joints.size() > Core::Skeletal::LegacyMaximumJointCount ||
                skeletal.Vertices.size() > UINT32_MAX || skeletal.Indices.size() > UINT32_MAX)
            {
                error = "skeletal data exceeds the NVSKEL v0 count contract";
                return false;
            }

            // 最終scale済み頂点から保存boundsを計算する。
            for (auto& submesh : submeshes)
            {
                if (!Core::Skeletal::ComputeSkeletalSubmeshBounds(
                        {skeletal.Indices.data() + submesh.IndexStart, submesh.IndexCount}, skeletal.Vertices.size(),
                        [&skeletal](uint32_t index)
                        {
                            return skeletal.Vertices[index].Position;
                        }, submesh))
                {
                    error = "骨格submeshのindex/座標/boundsが不正です";
                    return false;
                }
            }

            size_t channelCount = 0;
            size_t sampleCount = 0;
            for (const NorvesLib::Core::Skeletal::SkeletalAnimationClip& clip : skeletal.Clips)
            {
                if (clip.Channels.empty() || !CheckedAdd(channelCount, clip.Channels.size(), channelCount))
                {
                    error = "skeletal channel count overflow";
                    return false;
                }
                for (const NorvesLib::Core::Skeletal::SkeletalAnimationChannel& channel : clip.Channels)
                {
                    if (channel.Samples.empty() || !CheckedAdd(sampleCount, channel.Samples.size(), sampleCount))
                    {
                        error = "skeletal sample count overflow";
                        return false;
                    }
                }
            }
            if (channelCount > UINT32_MAX || sampleCount > UINT32_MAX)
            {
                error = "skeletal animation counts exceed the NVSKEL v0 32-bit limit";
                return false;
            }

            VariableArray<uint8_t> stringTable;
            VariableArray<SkeletalStringReference> jointNames(skeletal.Joints.size());
            VariableArray<SkeletalStringReference> clipNames(skeletal.Clips.size());
            for (size_t jointIndex = 0; jointIndex < skeletal.Joints.size(); ++jointIndex)
            {
                if (!AppendSkeletalString(skeletal.Joints[jointIndex].Name, stringTable, jointNames[jointIndex], error))
                {
                    return false;
                }
            }
            for (size_t clipIndex = 0; clipIndex < skeletal.Clips.size(); ++clipIndex)
            {
                if (!AppendSkeletalString(skeletal.Clips[clipIndex].Name, stringTable, clipNames[clipIndex], error))
                {
                    return false;
                }
            }

            VariableArray<SkeletalStringReference> slotNames(slots.size());
            for (size_t slotIndex = 0; slotIndex < slots.size(); ++slotIndex)
            {
                if (!AppendSkeletalString(slots[slotIndex].Name, stringTable, slotNames[slotIndex], error))
                {
                    return false;
                }
            }

            size_t vertexSize = 0;
            size_t indexSize = 0;
            size_t jointSize = 0;
            size_t clipSize = 0;
            size_t channelSize = 0;
            size_t sampleSize = 0;
            if (!CheckedMultiply(skeletal.Vertices.size(), SkeletalFormat::VertexRecordSize, vertexSize) ||
                !CheckedMultiply(skeletal.Indices.size(), sizeof(uint32_t), indexSize) ||
                !CheckedMultiply(skeletal.Joints.size(), SkeletalFormat::JointRecordSize, jointSize) ||
                !CheckedMultiply(skeletal.Clips.size(), SkeletalFormat::ClipRecordSize, clipSize) ||
                !CheckedMultiply(channelCount, SkeletalFormat::ChannelRecordSize, channelSize) ||
                !CheckedMultiply(sampleCount, SkeletalFormat::SampleRecordSize, sampleSize))
            {
                error = "skeletal section size overflow";
                return false;
            }

            const size_t submeshSize = submeshes.size() * V02::SubmeshRecordSize;
            const size_t slotSize = slots.size() * V02::MaterialSlotRecordSize;
            const size_t vertexOffset = V02::HeaderSize;
            size_t sectionEnd = 0;
            size_t indexOffset = 0;
            size_t jointOffset = 0;
            size_t clipOffset = 0;
            size_t channelOffset = 0;
            size_t sampleOffset = 0;
            size_t submeshOffset = 0;
            size_t slotOffset = 0;
            size_t stringOffset = 0;
            size_t fileSize = 0;
            if (!CheckedAdd(vertexOffset, vertexSize, sectionEnd) ||
                !AlignUp(sectionEnd, SkeletalFormat::SectionAlignment, indexOffset) ||
                !CheckedAdd(indexOffset, indexSize, sectionEnd) ||
                !AlignUp(sectionEnd, SkeletalFormat::SectionAlignment, jointOffset) ||
                !CheckedAdd(jointOffset, jointSize, sectionEnd) ||
                !AlignUp(sectionEnd, SkeletalFormat::SectionAlignment, clipOffset) ||
                !CheckedAdd(clipOffset, clipSize, sectionEnd) ||
                !AlignUp(sectionEnd, SkeletalFormat::SectionAlignment, channelOffset) ||
                !CheckedAdd(channelOffset, channelSize, sectionEnd) ||
                !AlignUp(sectionEnd, SkeletalFormat::SectionAlignment, sampleOffset) ||
                !CheckedAdd(sampleOffset, sampleSize, sectionEnd) ||
                !AlignUp(sectionEnd, SkeletalFormat::SectionAlignment, submeshOffset) ||
                !CheckedAdd(submeshOffset, submeshSize, slotOffset) ||
                !CheckedAdd(slotOffset, slotSize, stringOffset) ||
                !CheckedAdd(stringOffset, stringTable.size(), fileSize))
            {
                error = "skeletal section offset overflow";
                return false;
            }

            constexpr size_t extraVertexRecordSize = Core::Asset::SkeletalVertexExtraWire::RecordSize;
            size_t extraVertexOffset = 0;
            if (!skeletal.VertexExtras.empty())
            {
                size_t extraVertexSize = 0;
                if (!CheckedMultiply(skeletal.VertexExtras.size(), extraVertexRecordSize, extraVertexSize) ||
                    !AlignUp(fileSize, SkeletalFormat::SectionAlignment, extraVertexOffset) ||
                    !CheckedAdd(extraVertexOffset, extraVertexSize, fileSize))
                {
                    error = "NVSKELの頂点拡張のサイズまたは位置が上限を超えました";
                    return false;
                }
            }

            if (fileSize > maxBytes)
            {
                error = "BVH cookのNVSKEL出力byte予算を超えました";
                return false;
            }
            outBytes.assign(fileSize, 0);
            std::memcpy(outBytes.data() + SkeletalHeader::Magic, SkeletalFormat::Magic, SkeletalFormat::MagicSize);
            WriteLe32(outBytes, SkeletalHeader::HeaderSize, static_cast<uint32_t>(V02::HeaderSize));
            WriteLe16(outBytes, SkeletalHeader::VersionMajor, SkeletalFormat::VersionMajor);
            WriteLe16(outBytes, SkeletalHeader::VersionMinor, V02::VersionMinor);
            WriteLe32(outBytes, SkeletalHeader::EndianMarker, SkeletalFormat::EndianMarker);
            WriteLe32(outBytes, SkeletalHeader::VertexRecordSize,
                      static_cast<uint32_t>(SkeletalFormat::VertexRecordSize));
            WriteLe32(outBytes, SkeletalHeader::JointRecordSize,
                      static_cast<uint32_t>(SkeletalFormat::JointRecordSize));
            WriteLe32(outBytes, SkeletalHeader::ClipRecordSize,
                      static_cast<uint32_t>(SkeletalFormat::ClipRecordSize));
            WriteLe32(outBytes, SkeletalHeader::ChannelRecordSize,
                      static_cast<uint32_t>(SkeletalFormat::ChannelRecordSize));
            WriteLe32(outBytes, SkeletalHeader::SampleRecordSize,
                      static_cast<uint32_t>(SkeletalFormat::SampleRecordSize));
            WriteLe64(outBytes, SkeletalHeader::FileSize, fileSize);
            WriteLe64(outBytes, SkeletalHeader::VertexOffset, vertexOffset);
            WriteLe64(outBytes, SkeletalHeader::VertexSize, vertexSize);
            WriteLe64(outBytes, SkeletalHeader::IndexOffset, indexOffset);
            WriteLe64(outBytes, SkeletalHeader::IndexSize, indexSize);
            WriteLe64(outBytes, SkeletalHeader::JointOffset, jointOffset);
            WriteLe64(outBytes, SkeletalHeader::JointSize, jointSize);
            WriteLe64(outBytes, SkeletalHeader::ClipOffset, clipOffset);
            WriteLe64(outBytes, SkeletalHeader::ClipSize, clipSize);
            WriteLe64(outBytes, SkeletalHeader::ChannelOffset, channelOffset);
            WriteLe64(outBytes, SkeletalHeader::ChannelSize, channelSize);
            WriteLe64(outBytes, SkeletalHeader::SampleOffset, sampleOffset);
            WriteLe64(outBytes, SkeletalHeader::SampleSize, sampleSize);
            WriteLe64(outBytes, SkeletalHeader::StringOffset, stringOffset);
            WriteLe64(outBytes, SkeletalHeader::StringSize, stringTable.size());
            WriteLe32(outBytes, SkeletalHeader::VertexCount, static_cast<uint32_t>(skeletal.Vertices.size()));
            WriteLe32(outBytes, SkeletalHeader::IndexCount, static_cast<uint32_t>(skeletal.Indices.size()));
            WriteLe32(outBytes, SkeletalHeader::JointCount, static_cast<uint32_t>(skeletal.Joints.size()));
            WriteLe32(outBytes, SkeletalHeader::ClipCount, static_cast<uint32_t>(skeletal.Clips.size()));
            WriteLe32(outBytes, SkeletalHeader::ChannelCount, static_cast<uint32_t>(channelCount));
            WriteLe32(outBytes, SkeletalHeader::SampleCount, static_cast<uint32_t>(sampleCount));
            WriteLe32(outBytes, V02::HeaderOffset::SubmeshRecordSize, V02::SubmeshRecordSize);
            WriteLe32(outBytes, V02::HeaderOffset::MaterialSlotRecordSize, V02::MaterialSlotRecordSize);
            WriteLe64(outBytes, V02::HeaderOffset::SubmeshOffset, submeshOffset);
            WriteLe64(outBytes, V02::HeaderOffset::SubmeshSize, submeshSize);
            WriteLe64(outBytes, V02::HeaderOffset::MaterialSlotOffset, slotOffset);
            WriteLe64(outBytes, V02::HeaderOffset::MaterialSlotSize, slotSize);
            WriteLe32(outBytes, V02::HeaderOffset::SubmeshCount, static_cast<uint32_t>(submeshes.size()));
            WriteLe32(outBytes, V02::HeaderOffset::MaterialSlotCount, static_cast<uint32_t>(slots.size()));
            if (!skeletal.VertexExtras.empty())
            {
                WriteLe64(outBytes, V02::HeaderOffset::ExtraVertexOffset, extraVertexOffset);
                WriteLe32(outBytes, V02::HeaderOffset::ExtraVertexRecordSize, static_cast<uint32_t>(extraVertexRecordSize));
                WriteLe32(outBytes, V02::HeaderOffset::ExtraVertexFlags, skeletal.VertexExtraFlags);
            }
            for (size_t element = 0; element < 16; ++element)
            {
                WriteFloat32(outBytes,
                             SkeletalHeader::MeshNodeGlobalTransform + element * sizeof(float),
                             skeletal.MeshNodeGlobalTransform[element]);
            }

            for (size_t vertexIndex = 0; vertexIndex < skeletal.Vertices.size(); ++vertexIndex)
            {
                const auto& vertex = skeletal.Vertices[vertexIndex];
                const size_t record = vertexOffset + vertexIndex * SkeletalFormat::VertexRecordSize;
                WriteFloat32(outBytes, record + SkeletalFormat::VertexOffset::Position + 0, vertex.Position.X);
                WriteFloat32(outBytes, record + SkeletalFormat::VertexOffset::Position + 4, vertex.Position.Y);
                WriteFloat32(outBytes, record + SkeletalFormat::VertexOffset::Position + 8, vertex.Position.Z);
                WriteFloat32(outBytes, record + SkeletalFormat::VertexOffset::Normal + 0, vertex.Normal.X);
                WriteFloat32(outBytes, record + SkeletalFormat::VertexOffset::Normal + 4, vertex.Normal.Y);
                WriteFloat32(outBytes, record + SkeletalFormat::VertexOffset::Normal + 8, vertex.Normal.Z);
                WriteFloat32(outBytes, record + SkeletalFormat::VertexOffset::TexCoord + 0, vertex.TexCoord.U);
                WriteFloat32(outBytes, record + SkeletalFormat::VertexOffset::TexCoord + 4, vertex.TexCoord.V);
                for (size_t influence = 0; influence < 4; ++influence)
                {
                    WriteLe32(outBytes,
                              record + SkeletalFormat::VertexOffset::JointIndices + influence * sizeof(uint32_t),
                              vertex.JointIndices[influence]);
                    WriteFloat32(outBytes,
                                 record + SkeletalFormat::VertexOffset::JointWeights + influence * sizeof(float),
                                 vertex.JointWeights[influence]);
                }
            }
            for (size_t index = 0; index < skeletal.Indices.size(); ++index)
            {
                WriteLe32(outBytes, indexOffset + index * sizeof(uint32_t), skeletal.Indices[index]);
            }
            for (size_t jointIndex = 0; jointIndex < skeletal.Joints.size(); ++jointIndex)
            {
                const auto& joint = skeletal.Joints[jointIndex];
                const size_t record = jointOffset + jointIndex * SkeletalFormat::JointRecordSize;
                WriteLe32(outBytes, record + SkeletalFormat::JointOffset::ParentIndex,
                          static_cast<uint32_t>(joint.ParentIndex));
                WriteLe32(outBytes, record + SkeletalFormat::JointOffset::NameOffset,
                          static_cast<uint32_t>(jointNames[jointIndex].Offset));
                WriteLe32(outBytes, record + SkeletalFormat::JointOffset::NameSize, jointNames[jointIndex].Length);
                for (size_t element = 0; element < 16; ++element)
                {
                    WriteFloat32(outBytes,
                                 record + SkeletalFormat::JointOffset::InverseBindMatrix + element * sizeof(float),
                                 joint.InverseBindMatrix[element]);
                }
            }

            size_t channelCursor = 0;
            size_t sampleCursor = 0;
            for (size_t clipIndex = 0; clipIndex < skeletal.Clips.size(); ++clipIndex)
            {
                const auto& clip = skeletal.Clips[clipIndex];
                const size_t clipRecord = clipOffset + clipIndex * SkeletalFormat::ClipRecordSize;
                WriteLe64(outBytes, clipRecord + SkeletalFormat::ClipOffset::NameOffset,
                          clipNames[clipIndex].Offset);
                WriteLe32(outBytes, clipRecord + SkeletalFormat::ClipOffset::NameSize, clipNames[clipIndex].Length);
                WriteFloat32(outBytes, clipRecord + SkeletalFormat::ClipOffset::Duration, clip.DurationSeconds);
                WriteLe32(outBytes, clipRecord + SkeletalFormat::ClipOffset::ChannelOffset,
                          static_cast<uint32_t>(channelCursor));
                WriteLe32(outBytes, clipRecord + SkeletalFormat::ClipOffset::ChannelCount,
                          static_cast<uint32_t>(clip.Channels.size()));
                for (const auto& channel : clip.Channels)
                {
                    const size_t channelRecord = channelOffset + channelCursor * SkeletalFormat::ChannelRecordSize;
                    WriteLe32(outBytes, channelRecord + SkeletalFormat::ChannelOffset::JointIndex, channel.JointIndex);
                    WriteLe32(outBytes, channelRecord + SkeletalFormat::ChannelOffset::Path,
                              static_cast<uint32_t>(channel.Path));
                    WriteLe32(outBytes, channelRecord + SkeletalFormat::ChannelOffset::Interpolation,
                              static_cast<uint32_t>(channel.Interpolation));
                    WriteLe32(outBytes, channelRecord + SkeletalFormat::ChannelOffset::SampleOffset,
                              static_cast<uint32_t>(sampleCursor));
                    WriteLe32(outBytes, channelRecord + SkeletalFormat::ChannelOffset::SampleCount,
                              static_cast<uint32_t>(channel.Samples.size()));
                    for (const auto& sample : channel.Samples)
                    {
                        const size_t sampleRecord = sampleOffset + sampleCursor * SkeletalFormat::SampleRecordSize;
                        WriteFloat32(outBytes, sampleRecord + SkeletalFormat::SampleOffset::Time, sample.TimeSeconds);
                        WriteFloat32(outBytes, sampleRecord + SkeletalFormat::SampleOffset::Value + 0, sample.Value.X);
                        WriteFloat32(outBytes, sampleRecord + SkeletalFormat::SampleOffset::Value + 4, sample.Value.Y);
                        WriteFloat32(outBytes, sampleRecord + SkeletalFormat::SampleOffset::Value + 8, sample.Value.Z);
                        WriteFloat32(outBytes, sampleRecord + SkeletalFormat::SampleOffset::Value + 12, sample.Value.W);
                        ++sampleCursor;
                    }
                    ++channelCursor;
                }
            }
            if (!stringTable.empty())
            {
                std::memcpy(outBytes.data() + stringOffset, stringTable.data(), stringTable.size());
            }

            for (size_t index = 0; index < submeshes.size(); ++index)
            {
                const auto& submesh = submeshes[index];
                const size_t record = submeshOffset + index * V02::SubmeshRecordSize;
                WriteLe32(outBytes, record, submesh.IndexStart);
                WriteLe32(outBytes, record + 4, submesh.IndexCount);
                WriteLe32(outBytes, record + 12, submesh.VertexCount);
                WriteLe32(outBytes, record + 16, submesh.MaterialSlot);
                WriteLe32(outBytes, record + 20, submesh.bNoShadow ? V02::SubmeshFlagNoShadow : 0);
                for (size_t axis = 0; axis < 3; ++axis)
                {
                    WriteFloat32(outBytes, record + 24 + axis * 4, submesh.BoundsCenter[axis]);
                }
                WriteFloat32(outBytes, record + 36, submesh.BoundsRadius);
            }
            for (size_t index = 0; index < slots.size(); ++index)
            {
                const size_t record = slotOffset + index * V02::MaterialSlotRecordSize;
                WriteLe64(outBytes, record, slotNames[index].Offset);
                WriteLe32(outBytes, record + 8, slotNames[index].Length);
            }
            for (size_t index = 0; index < skeletal.VertexExtras.size(); ++index)
            {
                Core::Asset::WriteSkeletalVertexExtraRecord(
                    outBytes.data() + extraVertexOffset + index * extraVertexRecordSize, skeletal.VertexExtras[index]);
            }
            const uint64_t payloadHash = NorvesLib::Core::Asset::ComputeCookedSkeletalV02Hash(
                outBytes.data() + SkeletalHeader::MeshNodeGlobalTransform,
                outBytes.data() + 256, outBytes.data() + V02::HeaderSize,
                outBytes.size() - V02::HeaderSize);
            WriteLe64(outBytes, SkeletalHeader::PayloadHash, payloadHash);
            return true;
        }

        bool CookGltfToNvskelInternal(const uint8_t* sourceBytes,
                                      size_t sourceSize,
                                      AnsiStringView format,
                                      const std::filesystem::path& sourcePath,
                                      SkeletalCookResult& outResult,
                                      AnsiString& error,
                          const Core::AssetImport::ImportSettingsFileOptions* importOptions,
                          const Core::Skeletal::SkeletalGltfDecodeOptions* decodeOptions, SkeletalCookDiagnostics& diagnostics,
                          const SkeletalBvhCookRequest* bvhRequest = nullptr, SkeletalBvhCookResult* bvhResult = nullptr,
                          const ClipOptimizeCookOptions* clipOptimize = nullptr)
        {
            if (format != SupportedSkeletalFormat)
            {
                error = AnsiString("unsupported skeletal format: ") + AnsiString(format);
                return false;
            }
            if (sourceBytes == nullptr || sourceSize == 0)
            {
                error = "glTF source input is empty";
                return false;
            }
            const Core::Skeletal::SkeletalGltfDecodeOptions options = decodeOptions ? *decodeOptions : Core::Skeletal::SkeletalGltfDecodeOptions{};
            if (!Core::Skeletal::IsValidSkeletalGltfDecodeOptions(options))
            {
                error = "骨格import指定が不正です";
                return false;
            }
            AssetImport::LoadedImportSettings loadedImport;
            if (!LoadCookImportSettings(sourcePath, importOptions, loadedImport, error))
            {
                return false;
            }
            if (IsCollisionCookRequested(loadedImport.Settings))
            {
                error = LegacySkeletalCollisionError;
                return false;
            }
            if (loadedImport.bPresent && !AssetImport::SupportsSkeletalScaleImport(loadedImport.Settings))
            {
                error = "skeletal import supports only uniform scale/fit; axes, mirror, origin and mesh changes are unsupported";
                return false;
            }
            Gltf::BufferSet sourceBuffers;
            auto decoded = bvhRequest != nullptr
                ? Core::Skeletal::DecodeBvhTargetRigGltfNativePath(
                    {sourceBytes, sourceSize}, sourcePath, &sourceBuffers, &loadedImport, &options)
                : Core::Skeletal::DecodeRigGltfNativePath(
                    {sourceBytes, sourceSize}, sourcePath, &sourceBuffers, &loadedImport, &options);
            diagnostics.bDecodeAttempted = true;
            diagnostics.DecodeStatus = static_cast<uint32_t>(decoded.Status);
            diagnostics.Report = decoded.Report;
            if (!decoded.Succeeded())
            {
                error = AnsiString("skeletal glTF decode failed: status=") +
                        FormatInteger(static_cast<int>(decoded.Status));
                if (options.InfluencePolicy == Core::Skeletal::SkeletalInfluencePolicy::ReduceToFour)
                {
                    error += " processed_vertices=" + FormatInteger(decoded.Report.ProcessedVertexCount);
                    if (decoded.Report.FailedVertexIndex != UINT64_MAX)
                        error += " failed_vertex=" + FormatInteger(decoded.Report.FailedVertexIndex);
                    if (decoded.Report.bHasFailedVertexDroppedWeight)
                    {
                        char number[64] = {};
                        const auto converted = std::to_chars(number, number + sizeof(number),
                            decoded.Report.FailedVertexDroppedWeight, std::chars_format::general,
                            std::numeric_limits<double>::max_digits10);
                        if (converted.ec == std::errc{})
                            error += " dropped_weight=" + AnsiString(AnsiStringView(number, static_cast<size_t>(converted.ptr - number)));
                    }
                }
                if (options.CubicSplinePolicy == Core::Skeletal::SkeletalCubicSplinePolicy::Bake && decoded.Report.bCubicScanStarted)
                {
                    error += " processed_channels=" + FormatInteger(decoded.Report.ProcessedAnimationChannelCount);
                    if (decoded.Report.FailedAnimationChannelIndex != UINT64_MAX)
                    {
                        error += " failed_channel=" + FormatInteger(decoded.Report.FailedAnimationChannelIndex);
                    }
                    if (decoded.Report.bHasCubicBakeFailure)
                    {
                        error += " cubic_bake_status=" + FormatInteger(decoded.Report.FailedCubicBakeStatus);
                    }
                }
                if (options.MorphPolicy == Core::Skeletal::SkeletalMorphPolicy::Drop && decoded.Report.bMorphScanComplete)
                {
                    error += " morph_validated_targets=" + FormatInteger(decoded.Report.DroppedMorphTargetCount);
                    error += " morph_validated_channels=" + FormatInteger(decoded.Report.DroppedMorphAnimationChannelCount);
                }
                if (decoded.Status == Core::Skeletal::SkeletalGltfDecodeStatus::InvalidSkeleton)
                {
                    error += reinterpret_cast<const char*>(u8" 関節の親が関節ではない node（Blender の Armature など）の場合、旧 NVSKEL 0.2 では対応していません。--rig-split（NVSKEL v1）で cook してください。");
                }
                return false;
            }

            if (bvhRequest != nullptr &&
                !Detail::ApplyBvhCookRequest(*bvhRequest, decoded.Data, bvhResult->Report, bvhResult->ClipIndex, error))
            {
                return false;
            }
            if (clipOptimize && clipOptimize->bEnabled)
            {
                Core::Container::VariableArray<Core::Skeletal::SkeletalRestTransform> defaultLocal;
                if (!Core::Animation::BuildLegacyClipOptimizeDefaultLocal(decoded.Data.Joints, defaultLocal))
                {
                    error = reinterpret_cast<const char*>(u8"クリップの最適化に失敗した: 既定ローカルの構築に失敗しました");
                    return false;
                }
                const Core::Animation::ClipOptimizeRig rig{decoded.Data.Joints, defaultLocal, decoded.Data.Vertices};
                std::string reason;
                if (!RunClipOptimizeStage(*clipOptimize, rig, decoded.Data.Clips, reason))
                {
                    error = AnsiString(reinterpret_cast<const char*>(u8"クリップの最適化に失敗した: ")) +
                            AnsiString(reason.c_str());
                    return false;
                }
            }
            SkeletalCookResult result;
            if (!BuildNvskelBytes(decoded.Data, result.NvskelBytes, error,
                    bvhRequest != nullptr ? bvhRequest->MaxNvskelBytes : UINT64_MAX))
            {
                return false;
            }
            const NorvesLib::Core::Container::Span<const uint8_t> span(result.NvskelBytes.data(),
                                                                        result.NvskelBytes.size());
            const auto parsed = NorvesLib::Core::Asset::ParseCookedSkeletal(
                AssetBlob::CopyBytes(span, "AssetCook skeletal self-validation"));
            if (!parsed.Succeeded())
            {
                error = AnsiString("generated NVSKEL failed self-validation: status=") +
                        FormatInteger(static_cast<int>(parsed.Status));
                return false;
            }

            // 新しい表とUTF名を再parse後に照合し、形式が妥当でも情報が消えた出力を拒否する。
            const auto& roundtrip = parsed.Data.Skeletal;
            if (parsed.Data.VersionMinor != Core::Asset::CookedSkeletalFormatV02::VersionMinor ||
                roundtrip.VertexExtras.size() != decoded.Data.VertexExtras.size() ||
                roundtrip.SubMeshes.size() != decoded.Data.SubMeshes.size() ||
                roundtrip.MaterialSlots.size() != decoded.Data.MaterialSlots.size() ||
                roundtrip.Clips.size() != decoded.Data.Clips.size() || roundtrip.Joints.size() != decoded.Data.Joints.size())
            {
                error = "NVSKEL0.2の表数量が再読込後に一致しません";
                return false;
            }
            if (roundtrip.VertexExtraFlags != decoded.Data.VertexExtraFlags)
            {
                error = "NVSKEL0.2の頂点拡張の属性フラグが再読込後に一致しません";
                return false;
            }
            for (size_t index = 0; index < decoded.Data.SubMeshes.size(); ++index)
            {
                const auto& expected = decoded.Data.SubMeshes[index];
                const auto& actual = roundtrip.SubMeshes[index];
                if (expected.IndexStart != actual.IndexStart || expected.IndexCount != actual.IndexCount ||
                    expected.MaterialSlot != actual.MaterialSlot || expected.bNoShadow != actual.bNoShadow ||
                    expected.VertexCount != actual.VertexCount)
                {
                    error = "NVSKEL0.2のsubmesh情報が再読込後に一致しません";
                    return false;
                }
            }
            for (size_t index = 0; index < decoded.Data.MaterialSlots.size(); ++index)
            {
                if (decoded.Data.MaterialSlots[index].Name != roundtrip.MaterialSlots[index].Name)
                {
                    error = "NVSKEL0.2の材質名が再読込後に一致しません";
                    return false;
                }
            }
            for (size_t index = 0; index < decoded.Data.Clips.size(); ++index)
            {
                if (decoded.Data.Clips[index].Name != roundtrip.Clips[index].Name)
                {
                    error = "NVSKEL0.2のclip名が再読込後に一致しません";
                    return false;
                }
            }
            for (size_t index = 0; index < decoded.Data.Joints.size(); ++index)
            {
                if (decoded.Data.Joints[index].Name != roundtrip.Joints[index].Name)
                {
                    error = "NVSKEL0.2の関節名が再読込後に一致しません";
                    return false;
                }
            }

            const auto sourceHash = AssetImport::AppendImportSettingsHash(
                ComputeGltfSourceHash(sourceBytes, sourceSize, sourceBuffers), loadedImport.bPresent, loadedImport.Settings);
            if (!sourceHash.bValid)
            {
                error = "invalid import settings hash";
                return false;
            }
            const auto policyHash = Core::Skeletal::AppendSkeletalImportPolicyHash(sourceHash.Value, options);
            if (!policyHash.bValid)
            {
                error = "骨格importのpolicy hashを生成できません";
                return false;
            }
            result.SourceHash = policyHash.Value;
            if (clipOptimize && clipOptimize->bEnabled)
            {
                result.SourceHash = AppendClipOptimizeHash(result.SourceHash, *clipOptimize);
            }
            if (bvhRequest != nullptr)
            {
                if (!Detail::AppendBvhCookHash(result.SourceHash, *bvhRequest, result.SourceHash))
                {
                    error = "BVH cook要求のhashを生成できません";
                    return false;
                }
                // 新旧全clipの値を再読込後も保持する。構造paddingは比較しない。
                for (size_t index = 0; index < decoded.Data.Clips.size(); ++index)
                {
                    if (!Detail::EqualBvhCookClip(decoded.Data.Clips[index], roundtrip.Clips[index]))
                    {
                        error = "BVH cookのclip値がNVSKEL再読込後に一致しません";
                        return false;
                    }
                }
            }
            result.DecodeReport = decoded.Report;
            result.bHasImportSettings = loadedImport.bPresent;
            result.ImportSettingsPath = loadedImport.Path;
            if (loadedImport.bPresent)
            {
                result.ImportSettingsHash = AssetImport::AppendImportSettingsHash(
                    Format::Fnv1a64OffsetBasis, true, loadedImport.Settings).Value;
            }
            result.VertexCount = static_cast<uint32_t>(decoded.Data.Vertices.size());
            result.IndexCount = static_cast<uint32_t>(decoded.Data.Indices.size());
            result.JointCount = static_cast<uint32_t>(decoded.Data.Joints.size());
            result.ClipCount = static_cast<uint32_t>(decoded.Data.Clips.size());
            result.SubmeshCount = static_cast<uint32_t>(parsed.Data.Skeletal.SubMeshes.size());
            result.MaterialSlotCount = static_cast<uint32_t>(parsed.Data.Skeletal.MaterialSlots.size());
            outResult = std::move(result);
            return true;
        }
    } // namespace

    bool IsFbxModelSource(const std::filesystem::path& path,
                          Core::Container::Span<const uint8_t> head) noexcept
    {
        // 拡張子を取り出すための確保を避け、隠しファイル名そのものの .fbx は除く。
        const auto& native = path.native();
        const size_t size = native.size();
        if (size > 4 && native[size - 4] == '.' &&
            (native[size - 3] == 'f' || native[size - 3] == 'F') &&
            (native[size - 2] == 'b' || native[size - 2] == 'B') &&
            (native[size - 1] == 'x' || native[size - 1] == 'X') &&
            native[size - 5] != '/' && native[size - 5] != '\\' && native[size - 5] != ':')
        {
            return true;
        }
        constexpr char binarySignature[] = "Kaydara FBX Binary";
        constexpr char asciiSignature[] = "; FBX";
        return head.data() != nullptr &&
               ((head.size() >= sizeof(binarySignature) - 1 &&
                 std::memcmp(head.data(), binarySignature, sizeof(binarySignature) - 1) == 0) ||
                (head.size() >= sizeof(asciiSignature) - 1 &&
                 std::memcmp(head.data(), asciiSignature, sizeof(asciiSignature) - 1) == 0));
    }

    bool RejectFbxModelSourceFile(const std::filesystem::path& path, Core::Container::AnsiString& error)
    {
        uint8_t head[18] = {};
        size_t size = 0;
        if (!IsFbxModelSource(path, {}))
        {
            std::ifstream file(path, std::ios::binary);
            if (file.is_open())
            {
                file.read(reinterpret_cast<char*>(head), sizeof(head));
                size = static_cast<size_t>(file.gcount());
            }
            if (!IsFbxModelSource(path, {head, size}))
            {
                return false;
            }
        }
        error = reinterpret_cast<const char*>(UnsupportedFbxSourceReason);
        return true;
    }

    MeshEmbeddedImage& MeshEmbeddedImage::operator=(const MeshEmbeddedImage& other)
    {
        if (this != &other)
        {
            MeshEmbeddedImage candidate(other);
            Swap(candidate);
        }
        return *this;
    }
    void MeshEmbeddedImage::Swap(MeshEmbeddedImage& other) noexcept
    {
        std::swap(ImageIndex, other.ImageIndex);
        std::swap(Roles, other.Roles);
        std::swap(Payload, other.Payload);
        std::swap(Width, other.Width);
        std::swap(Height, other.Height);
        std::swap(LogicalPath, other.LogicalPath);
        std::swap(Format, other.Format);
        std::swap(SourceHash, other.SourceHash);
        SourceImages.swap(other.SourceImages);
        m_OwnedBytes.swap(other.m_OwnedBytes);
        std::swap(m_BorrowedBytes, other.m_BorrowedBytes);
    }
    bool MeshEmbeddedImage::SetBytes(Core::Container::Span<const uint8_t> bytes, bool bBorrow)
    {
        if (bytes.empty() || bytes.data() == nullptr)
        {
            return false;
        }
        if (bBorrow)
        {
            // 自己所有bytesを借用へ切り替えると解放後にdanglingになるため拒否する。
            const auto begin = reinterpret_cast<uintptr_t>(bytes.data());
            const auto owned = reinterpret_cast<uintptr_t>(m_OwnedBytes.data());
            if (!m_OwnedBytes.empty() &&
                (begin >= owned ? begin - owned < m_OwnedBytes.size() : owned - begin < bytes.size()))
            {
                return false;
            }
            Core::Container::VariableArray<uint8_t> empty;
            m_OwnedBytes.swap(empty);
            m_BorrowedBytes = bytes;
        }
        else
        {
            Core::Container::VariableArray<uint8_t> candidate(bytes.begin(), bytes.end());
            m_OwnedBytes.swap(candidate);
            m_BorrowedBytes = {};
        }
        Payload = MeshImagePayload::Encoded;
        Width = Height = 0;
        return true;
    }
    bool MeshEmbeddedImage::SetRawRgba8(Core::Container::Span<const uint8_t> bytes, uint32_t width, uint32_t height)
    {
        if (!width || !height || static_cast<size_t>(width) > std::numeric_limits<size_t>::max() / height ||
            static_cast<size_t>(width) * height > std::numeric_limits<size_t>::max() / 4 ||
            bytes.size() != static_cast<size_t>(width) * height * 4 || !SetBytes(bytes, false))
        {
            return false;
        }
        Payload = MeshImagePayload::RawRgba8;
        Width = width;
        Height = height;
        return true;
    }
    Core::Container::Span<const uint8_t> MeshEmbeddedImage::GetBytes() const noexcept
    {
        return IsBorrowed() ? m_BorrowedBytes : Core::Container::Span<const uint8_t>(m_OwnedBytes.data(), m_OwnedBytes.size());
    }
    bool MeshEmbeddedImage::IsBorrowed() const noexcept
    {
        return !m_BorrowedBytes.empty();
    }

    bool InspectGltfModelNativePath(const uint8_t* sourceBytes, size_t sourceSize,
                                    const std::filesystem::path& sourcePath, ModelInspection& outInspection,
                                    Core::Container::AnsiString& error)
    {
        if (IsFbxModelSource(sourcePath, {sourceBytes, sourceSize}))
        {
            error = reinterpret_cast<const char*>(UnsupportedFbxSourceReason);
            return false;
        }
        if (!ValidateNativeCookPaths(sourcePath, nullptr, error))
        {
            return false;
        }
        return InspectGltfModelInternal(sourceBytes, sourceSize, sourcePath, outInspection, error);
    }

    bool ReadGltfSequenceFrame(Core::Container::Span<const uint8_t> source, const std::filesystem::path& sourcePath,
                               const GltfSequenceFrameOptions& options, GltfSequenceFrame& out, AnsiString& error)
    {
        if (IsFbxModelSource(sourcePath, source))
        {
            error = reinterpret_cast<const char*>(UnsupportedFbxSourceReason);
            return false;
        }
        if (!ValidateNativeCookPaths(sourcePath, nullptr, error))
        {
            return false;
        }
        if (source.size() > options.MaxInputBytes)
        {
            error = AnsiString("入力本体の長さ ") + FormatInteger(source.size()) + " バイトが上限 " +
                    FormatInteger(options.MaxInputBytes) + " バイトを超えます。";
            return false;
        }
        Gltf::ContainerView container;
        JsonDocument document;
        if (!ParseCookGltfDocument(source, nullptr, container, document, error))
        {
            return false;
        }
        const auto root = document.GetRoot();
        JsonValue primitive;
        if (!FindSequencePrimitive(root, primitive, error))
        {
            return false;
        }

        VariableArray<AccessorInfo> accessors;
        VariableArray<BufferViewInfo> views;
        SequenceAccessors selected;
        const bool bHasMesh = primitive.IsValid();
        if (bHasMesh && (!ParseAccessors(root, accessors, error) ||
                         !SelectSequenceAccessors(primitive, accessors, options, selected, error) ||
                         !ParseBufferViews(root, views, error)))
        {
            return false;
        }

        // 空フレームでも外部バッファがあれば、入力の長さとハッシュに含める。
        Gltf::BufferSet buffers;
        const auto descriptors = root.FindMember("buffers");
        const bool bNoBuffers = !descriptors.IsValid() || (descriptors.IsArray() && descriptors.GetArraySize() == 0);
        if ((bHasMesh || !bNoBuffers) &&
            !ResolveCookBuffers(root, container, sourcePath, buffers, error, options.MaxInputBytes - source.size()))
        {
            return false;
        }
        GltfSequenceFrame frame;
        if (bHasMesh && (!ExtractSequenceMesh(selected, views, buffers, frame, error) ||
                         !BakeSequenceTransform(root, frame, error)))
        {
            return false;
        }
        frame.SourceHash = ComputeGltfSourceHash(source.data(), source.size(), buffers);
        out = std::move(frame);
        return true;
    }

    bool CollectGltfExternalFilePaths(Core::Container::Span<const uint8_t> source, const std::filesystem::path& sourcePath,
                                      VariableArray<std::filesystem::path>& outPaths, AnsiString& error)
    {
        Gltf::ContainerView container;
        const auto parsed = Gltf::ParseContainer(source, container);
        JsonDocument document;
        if ((parsed != Gltf::ContainerParseResult::Success && parsed != Gltf::ContainerParseResult::NotGlb) ||
            !JsonDocument::TryParseUtf8(container.Json, document) || !document.GetRoot().IsObject())
        {
            // 解析エラーは変換側で報告するため、ここでは入力本体だけを照合できるようにする。
            outPaths.clear();
            return true;
        }

        std::error_code ec;
        const auto absolute = std::filesystem::absolute(sourcePath, ec);
        if (ec || !sourcePath.has_filename() || sourcePath.filename() == "." || sourcePath.filename() == "..")
        {
            error = "元のモデルのパスを絶対パスにできません。";
            return false;
        }
        const auto directory = std::filesystem::weakly_canonical(absolute.parent_path(), ec);
        if (ec)
        {
            error = "元のモデルのフォルダを正規化できません。";
            return false;
        }

        outPaths.clear();
        const auto root = document.GetRoot();
        for (const char* name : {"buffers", "images"})
        {
            const auto entries = root.FindMember(name);
            for (size_t i = 0; i < entries.GetArraySize(); ++i)
            {
                const auto uri = entries.GetArrayElement(i).FindMember("uri");
                if (!uri.IsString() || StartsWithDataUri(uri.AsString()))
                {
                    continue;
                }
                const auto& text = uri.AsString();
                // %23 や %3F と区別するため、# と ? は復号前に調べる。
                if (text.find('#') != String::npos || text.find('?') != String::npos)
                {
                    continue;
                }
                const Core::Container::Span<const uint8_t> encoded{reinterpret_cast<const uint8_t*>(text.data()), text.size()};
                VariableArray<uint8_t> decoded(encoded.size());
                const auto result = Gltf::DecodePercentBytes(encoded, {decoded.data(), decoded.size()});
                // 読み込み側が受け付けない URI は出力先と照合しない。
                if (result.Result != Gltf::BufferSourceResult::Success ||
                    !Gltf::IsValidRelativeBufferUri({decoded.data(), result.Size}))
                {
                    continue;
                }
                String utf8Uri;
                utf8Uri.append(reinterpret_cast<const char*>(decoded.data()), result.Size);
                const auto relative = Gltf::MakeNativeSourcePath(utf8Uri);
                if (relative.empty())
                {
                    continue;
                }

                auto path = std::filesystem::weakly_canonical(directory / relative, ec);
                if (!ec && std::filesystem::is_regular_file(path, ec))
                {
                    outPaths.push_back(std::move(path));
                }
            }
        }
        return true;
    }

    bool CollectModelV0TextureReferences(Core::Container::Span<const uint8_t> source, AnsiStringView logicalPath,
                                         Core::Container::Span<const uint32_t> cookedImages,
                                         VariableArray<AnsiString>& out, AnsiString& error)
    {
        Gltf::ContainerView container;
        const auto parsed = Gltf::ParseContainer(source, container);
        JsonDocument document;
        if ((parsed != Gltf::ContainerParseResult::Success && parsed != Gltf::ContainerParseResult::NotGlb) ||
            !JsonDocument::TryParseUtf8(container.Json, document))
        {
            error = "glTF の文書を解析できません。";
            return false;
        }
        const auto root = document.GetRoot();
        const auto meshes = root.FindMember("meshes");
        const auto primitives = meshes.GetArrayElement(0).FindMember("primitives");
        if (meshes.GetArraySize() != 1 || primitives.GetArraySize() == 0)
        {
            error = "glTF のメッシュは 1 つだけで、プリミティブを 1 つ以上含む必要があります。";
            return false;
        }
        const auto materials = root.FindMember("materials");
        VariableArray<uint8_t> visited(materials.GetArraySize(), 0);
        VariableArray<AnsiString> references;
        for (size_t i = 0; i < primitives.GetArraySize(); ++i)
        {
            const auto primitive = primitives.GetArrayElement(i);
            uint32_t index = 0;
            bool hasMaterial = false;
            if (!primitive.IsObject() || !TryReadOptionalUInt32(primitive, "material", 0, index, &hasMaterial) ||
                (hasMaterial && index >= materials.GetArraySize()))
            {
                error = "glTF のプリミティブが指定する材質の番号が不正です。";
                return false;
            }
            if (!hasMaterial || visited[index])
            {
                continue;
            }
            visited[index] = 1;
            const auto material = materials.GetArrayElement(index);
            const auto pbr = material.FindMember("pbrMetallicRoughness");
            if (!material.IsObject() || (pbr.IsValid() && !pbr.IsObject()))
            {
                error = "glTF の材質の記述が不正です。";
                return false;
            }
            const JsonValue infos[] = {pbr.FindMember("baseColorTexture"), pbr.FindMember("metallicRoughnessTexture"),
                                       material.FindMember("normalTexture"), material.FindMember("occlusionTexture"),
                                       material.FindMember("emissiveTexture")};
            for (const auto& info : infos)
            {
                if (!info.IsValid())
                {
                    continue;
                }
                uint32_t imageIndex = 0;
                if (!ResolveTextureImageIndex(root, info, "material", imageIndex, error))
                {
                    return false;
                }
                if (std::binary_search(cookedImages.begin(), cookedImages.end(), imageIndex))
                {
                    continue;
                }
                AnsiString reference;
                if (!ResolveReportTextureReference(root, imageIndex, logicalPath, reference, error))
                {
                    return false;
                }
                references.push_back(std::move(reference));
            }
        }
        std::sort(references.begin(), references.end());
        references.erase(std::unique(references.begin(), references.end()), references.end());
        out = std::move(references);
        return true;
    }

    bool FingerprintModelCookSourceNativePath(const uint8_t* sourceBytes, size_t sourceSize,
                                              Core::Container::AnsiStringView format,
                                              const std::filesystem::path& sourcePath,
                                              Core::Container::AnsiStringView logicalPath,
                                              ModelCookFingerprint& outResult, Core::Container::AnsiString& error,
                                              const Core::AssetImport::ImportSettingsFileOptions* importOptions,
                                              const Core::Skeletal::SkeletalGltfDecodeOptions* decodeOptions,
                                              const ClipOptimizeCookOptions* clipOptimize)
    {
        if (!ValidateNativeCookPaths(sourcePath, importOptions, error))
        {
            return false;
        }
        if (!FingerprintModelCookSourceInternal(sourceBytes, sourceSize, format, sourcePath, logicalPath, outResult,
                                                error, importOptions, decodeOptions))
        {
            return false;
        }
        if (clipOptimize && clipOptimize->bEnabled)
        {
            outResult.SourceHash = AppendClipOptimizeHash(outResult.SourceHash, *clipOptimize);
        }
        return true;
    }

    bool CookGltfToNvmeshNativePath(const uint8_t *sourceBytes, size_t sourceSize,
                                    Core::Container::AnsiStringView format, const std::filesystem::path &sourcePath,
                                    Core::Container::AnsiStringView logicalPath, MeshCookResult &outResult,
                                    Core::Container::AnsiString &error,
                                    const Core::AssetImport::ImportSettingsFileOptions *importOptions,
                                    uint32_t fallbackMinTriangles, uint32_t dagRootMaxClusters)
    {
        if (!ValidateNativeCookPaths(sourcePath, importOptions, error))
        {
            return false;
        }
        AnsiString internalError;
        if (!CookGltfToNvmeshInternal(sourceBytes, sourceSize, format, sourcePath, logicalPath, outResult,
                                      internalError, importOptions, fallbackMinTriangles, dagRootMaxClusters, false))
        {
            error = internalError.c_str();
            return false;
        }
        return true;
    }

    bool CookGltfCollisionNativePath(const uint8_t* sourceBytes, size_t sourceSize,
                                     Core::Container::AnsiStringView format, const std::filesystem::path& sourcePath,
                                     Core::Container::AnsiStringView logicalPath, CollisionCookResult& outResult,
                                     Core::Container::AnsiString& error,
                                     const Core::AssetImport::ImportSettingsFileOptions* importOptions)
    {
        MeshCookResult result;
        if (!ValidateNativeCookPaths(sourcePath, importOptions, error) ||
            !CookGltfToNvmeshInternal(sourceBytes, sourceSize, format, sourcePath, logicalPath, result, error,
                                      importOptions, 0, 0, true))
        {
            return false;
        }
        outResult = std::move(result.Collision);
        return true;
    }

    bool CookGltfToNvskelNativePath(const uint8_t* sourceBytes, size_t sourceSize,
                                    Core::Container::AnsiStringView format, const std::filesystem::path& sourcePath,
                                    SkeletalCookResult& outResult, Core::Container::AnsiString& error,
                                    const Core::AssetImport::ImportSettingsFileOptions* importOptions,
                                    const Core::Skeletal::SkeletalGltfDecodeOptions* decodeOptions,
                                    SkeletalCookDiagnostics* outDiagnostics,
                                    const ClipOptimizeCookOptions* clipOptimize)
    {
        if (outDiagnostics)
        {
            *outDiagnostics = {};
        }
        if (!ValidateNativeCookPaths(sourcePath, importOptions, error))
        {
            return false;
        }
        AnsiString internalError;
        SkeletalCookDiagnostics diagnostics;
        if (!CookGltfToNvskelInternal(sourceBytes, sourceSize, format, sourcePath, outResult, internalError,
                                      importOptions, decodeOptions, diagnostics, nullptr, nullptr, clipOptimize))
        {
            if (outDiagnostics)
            {
                *outDiagnostics = diagnostics;
            }
            error = internalError;
            return false;
        }
        if (outDiagnostics)
        {
            *outDiagnostics = diagnostics;
        }
        return true;
    }

    bool CookGltfWithBvhToNvskelNativePath(const uint8_t* sourceBytes, size_t sourceSize,
        Core::Container::AnsiStringView format, const std::filesystem::path& sourcePath,
        const SkeletalBvhCookRequest& request, SkeletalBvhCookResult& outResult,
        Core::Container::AnsiString& error, const Core::AssetImport::ImportSettingsFileOptions* importOptions,
        const Core::Skeletal::SkeletalGltfDecodeOptions* decodeOptions,
        const ClipOptimizeCookOptions* clipOptimize)
    {
        if (!ValidateNativeCookPaths(sourcePath, importOptions, error))
        {
            return false;
        }
        SkeletalBvhCookResult candidate;
        SkeletalCookDiagnostics diagnostics;
        if (!CookGltfToNvskelInternal(sourceBytes, sourceSize, format, sourcePath, candidate.Cook, error,
                importOptions, decodeOptions, diagnostics, &request, &candidate, clipOptimize))
        {
            return false;
        }
        static_assert(std::is_nothrow_move_assignable_v<SkeletalBvhCookResult>);
        outResult = std::move(candidate);
        return true;
    }

    bool CookGltfWithBvhToNvskelNativePath(const uint8_t* sourceBytes, size_t sourceSize,
        Core::Container::AnsiStringView format, const std::filesystem::path& sourcePath,
        const SkeletalBvhCookRequest& request, SkeletalBvhCookResult& outResult,
        Core::Container::AnsiString& error, const Core::AssetImport::ImportSettingsFileOptions* importOptions,
        const Core::Skeletal::SkeletalGltfDecodeOptions* decodeOptions)
    {
        return CookGltfWithBvhToNvskelNativePath(sourceBytes, sourceSize, format, sourcePath, request, outResult,
                                                 error, importOptions, decodeOptions, nullptr);
    }

    // 既存narrow呼出元のASCII互換境界。native APIと同名overloadを増やさず、literal/{}を曖昧にしない。
    bool InspectGltfModel(const uint8_t* sourceBytes, size_t sourceSize, Core::Container::AnsiStringView sourcePath,
                          ModelInspection& outInspection, Core::Container::AnsiString& error)
    {
        return InspectGltfModelNativePath(sourceBytes, sourceSize, LegacyModelLocator(sourcePath), outInspection,
                                          error);
    }

    bool FingerprintModelCookSource(const uint8_t* sourceBytes, size_t sourceSize,
                                    Core::Container::AnsiStringView format, Core::Container::AnsiStringView sourcePath,
                                    Core::Container::AnsiStringView logicalPath, ModelCookFingerprint& outResult,
                                    Core::Container::AnsiString& error,
                                    const Core::AssetImport::ImportSettingsFileOptions* importOptions,
                                    const Core::Skeletal::SkeletalGltfDecodeOptions* decodeOptions)
    {
        return FingerprintModelCookSourceNativePath(sourceBytes, sourceSize, format, LegacyModelLocator(sourcePath),
                                                    logicalPath, outResult, error, importOptions, decodeOptions);
    }

    bool IsSupportedMeshCookFormat(Core::Container::AnsiStringView format) noexcept
    {
        return format == SupportedMeshFormat || format == SupportedMeshFormatV1 ||
               format == SupportedMeshFormatLodGraph;
    }

    bool CookGltfToNvmesh(const uint8_t* sourceBytes, size_t sourceSize, Core::Container::AnsiStringView format,
                          Core::Container::AnsiStringView sourcePath, Core::Container::AnsiStringView logicalPath,
                          MeshCookResult &outResult, Core::Container::AnsiString &error,
                          const Core::AssetImport::ImportSettingsFileOptions *importOptions,
                          uint32_t fallbackMinTriangles, uint32_t dagRootMaxClusters)
    {
        return CookGltfToNvmeshNativePath(sourceBytes, sourceSize, format, LegacyModelLocator(sourcePath), logicalPath,
                                          outResult, error, importOptions, fallbackMinTriangles, dagRootMaxClusters);
    }

    bool TryParseTerrainTileGenerate(NorvesLib::Core::Container::AnsiStringView generate, uint32_t& outTileX,
                                     uint32_t& outTileZ, TerrainTileSource& outSource)
    {
        namespace Spec = NorvesLib::Core::Rendering::Terrain::WastelandTerrain;
        if (IsTerrainTileCliffDetailOffGenerate(generate))
        {
            // "dem-plain:" は崖の細部を焼かない DEM の区画（番号の形は "dem:" と同じ）
            const AnsiStringView plainPrefix("terrain-tile:dem-plain:");
            const AnsiString demGenerate =
                AnsiString("terrain-tile:dem:") + AnsiString(generate.substr(plainPrefix.size()));
            return TryParseTerrainTileGenerate(AnsiStringView(demGenerate), outTileX, outTileZ, outSource);
        }
        const AnsiStringView prefix("terrain-tile:");
        if (generate.size() <= prefix.size() || generate.substr(0, prefix.size()) != prefix)
        {
            return false;
        }
        AnsiStringView rest = generate.substr(prefix.size());
        // DEM と NVTRN の区画数はそれぞれの入力から決まる。
        const AnsiStringView demPrefix("dem:");
        const AnsiStringView nvtrnPrefix("nvtrn:");
        TerrainTileSource source = TerrainTileSource::Procedural;
        if (rest.size() > demPrefix.size() && rest.substr(0, demPrefix.size()) == demPrefix)
        {
            source = TerrainTileSource::Dem;
            rest = rest.substr(demPrefix.size());
        }
        else if (rest.size() > nvtrnPrefix.size() && rest.substr(0, nvtrnPrefix.size()) == nvtrnPrefix)
        {
            source = TerrainTileSource::Nvtrn;
            rest = rest.substr(nvtrnPrefix.size());
            const AnsiStringView lidPrefix("hole-lid:");
            if (rest.substr(0, lidPrefix.size()) == lidPrefix)
            {
                rest = rest.substr(lidPrefix.size());
                uint32_t id = 0;
                const char* const end = rest.data() + rest.size();
                const auto parsed = std::from_chars(rest.data(), end, id);
                if (parsed.ec != std::errc{} || parsed.ptr != end || id == 0)
                {
                    return false;
                }
                outTileX = id;
                outTileZ = 0;
                outSource = TerrainTileSource::NvtrnHoleLid;
                return true;
            }
            const AnsiStringView outerPrefix("outer:");
            if (rest.size() > outerPrefix.size() && rest.substr(0, outerPrefix.size()) == outerPrefix)
            {
                source = TerrainTileSource::NvtrnOuter;
                rest = rest.substr(outerPrefix.size());
            }
        }
        const size_t comma = rest.find(',');
        if (comma == AnsiStringView::npos || comma == 0)
        {
            return false;
        }
        uint32_t x = 0;
        uint32_t z = 0;
        const char* const end = rest.data() + rest.size();
        const auto parsedX = std::from_chars(rest.data(), rest.data() + comma, x);
        const auto parsedZ = std::from_chars(rest.data() + comma + 1, end, z);
        const uint32_t limit = source == TerrainTileSource::Dem ? 65536u : Spec::kTilesPerSide;
        if (parsedX.ec != std::errc{} || parsedX.ptr != rest.data() + comma || parsedZ.ec != std::errc{} ||
            parsedZ.ptr != end || (source != TerrainTileSource::Nvtrn && source != TerrainTileSource::NvtrnOuter &&
                                 (x >= limit || z >= limit)))
        {
            return false;
        }
        outTileX = x;
        outTileZ = z;
        outSource = source;
        return true;
    }

    bool IsTerrainTileCliffDetailOffGenerate(NorvesLib::Core::Container::AnsiStringView generate)
    {
        const AnsiStringView prefix("terrain-tile:dem-plain:");
        return generate.size() > prefix.size() && generate.substr(0, prefix.size()) == prefix;
    }

    bool CookTerrainTileToNvmesh(uint32_t tileX, uint32_t tileZ, NorvesLib::Core::Container::AnsiStringView format,
                                 NorvesLib::Core::Container::AnsiStringView logicalPath, MeshCookResult& outResult,
                                 NorvesLib::Core::Container::AnsiString& error, uint32_t fallbackMinTriangles,
                                 uint32_t dagRootMaxClusters)
    {
        AnsiString internalError;
        if (!CookTerrainTileInternal(tileX, tileZ, format, logicalPath, outResult, internalError, fallbackMinTriangles,
                                     dagRootMaxClusters))
        {
            error = internalError;
            return false;
        }
        return true;
    }

    bool CookTerrainDemTileToNvmesh(const uint8_t* inputBytes, size_t inputSize, uint32_t tileX, uint32_t tileZ,
                                    NorvesLib::Core::Container::AnsiStringView format,
                                    NorvesLib::Core::Container::AnsiStringView logicalPath, MeshCookResult& outResult,
                                    NorvesLib::Core::Container::AnsiString& error, uint32_t fallbackMinTriangles,
                                    uint32_t dagRootMaxClusters, bool bAllowCliffDetail)
    {
        AnsiString internalError;
        if (!CookTerrainDemTileInternal(inputBytes, inputSize, tileX, tileZ, format, logicalPath, outResult,
                                        internalError, fallbackMinTriangles, dagRootMaxClusters, bAllowCliffDetail))
        {
            error = internalError;
            return false;
        }
        return true;
    }

    bool BuildTerrainNvtrnTileGeometry(const Core::Asset::CookedTerrainData& terrain,
        uint32_t tileX, uint32_t tileZ, TerrainNvtrnTileGeometry& outGeometry, AnsiString& error)
    {
        return BuildTerrainNvtrnTileGeometryInternal(terrain, tileX, tileZ, outGeometry, error);
    }

    bool BuildTerrainNvtrnHoleLidGeometry(const Core::Asset::CookedTerrainData& terrain,
        uint32_t holeId, TerrainNvtrnTileGeometry& outGeometry, AnsiString& error)
    {
        return BuildTerrainNvtrnHoleLidGeometryInternal(terrain, holeId, {}, outGeometry, error);
    }

    bool BuildTerrainNvtrnOuterTileGeometry(const Core::Asset::CookedTerrainData& terrain,
        uint32_t tileX, uint32_t tileZ, TerrainNvtrnTileGeometry& outGeometry, AnsiString& error)
    {
        namespace Terrain = Core::Rendering::Terrain;
        namespace TerrainFormat = Core::Asset::CookedTerrainFormatV0;
        outGeometry = {};
        if (!terrain.bHasOuterRing)
        {
            error = "terrain-tile:nvtrn:outer の入力に外周がありません";
            return false;
        }
        const auto& ring = terrain.OuterRing;
        if (tileX >= ring.TileCountX || tileZ >= ring.TileCountZ)
        {
            error = AnsiString("terrain-tile:nvtrn:outer の区画番号が範囲外です: tiles=") +
                FormatInteger(ring.TileCountX) + "x" + FormatInteger(ring.TileCountZ);
            return false;
        }
        const auto* tile = terrain.FindOuterTile(tileX, tileZ);
        if (tile == nullptr)
        {
            error = "terrain-tile:nvtrn:outer の区画番号は穴の中です";
            return false;
        }
        const auto field = Terrain::TerrainHeightField::CreateOuterRingFromCookedTerrain(terrain, error);
        if (!field)
        {
            return false;
        }
        const auto nearField = Terrain::TerrainHeightField::CreateFromCookedTerrain(terrain, error);
        if (!nearField)
        {
            return false;
        }
        const auto layout = field->GetGridLayout();
        const auto nearLayout = nearField->GetGridLayout();
        const uint32_t cells = ring.TileCells;
        const uint32_t side = cells + 1;
        const uint32_t firstColumn = tileX * cells;
        const uint32_t firstRow = tileZ * cells;
        const uint32_t minX = ring.HoleTileMinX * cells;
        const uint32_t minZ = ring.HoleTileMinZ * cells;
        const uint32_t maxX = minX + ring.HoleTileCountX * cells;
        const uint32_t maxZ = minZ + ring.HoleTileCountZ * cells;
        const uint64_t ratio = static_cast<uint64_t>(std::round(layout.Spacing / nearLayout.Spacing));
        const uint64_t fineCells64 = ratio * cells;
        if (fineCells64 >= UINT32_MAX || static_cast<uint64_t>(side) * side + fineCells64 > UINT32_MAX)
        {
            error = "NVTRN の外周区画の頂点数が上限を超えます";
            return false;
        }
        const uint32_t fineCells = static_cast<uint32_t>(fineCells64);
        // 近景と同じ計算順で座標・高さ・法線・UV を作る。端の採取点だけを内側へ寄せる。
        const auto makeVertex = [&](const Terrain::TerrainHeightField& source, uint32_t column, uint32_t row,
                                    TerrainNvtrnTileVertex& vertex)
        {
            const auto grid = source.GetGridLayout();
            const float x = static_cast<float>(grid.FirstX + static_cast<double>(column) * grid.Spacing);
            const float z = static_cast<float>(grid.FirstZ + static_cast<double>(row) * grid.Spacing);
            const float y = source.GetGridVertexHeight(column, row);
            const float normalSpacing = static_cast<float>(grid.Spacing * 0.5);
            auto normal = source.SampleNormal(x, z, normalSpacing);
            if (!source.Contains(x, z))
            {
                const auto sampleCoordinate = [](float value, double first, double last)
                {
                    if (static_cast<double>(value) < first)
                    {
                        return std::nextafter(value, std::numeric_limits<float>::infinity());
                    }
                    if (static_cast<double>(value) > last)
                    {
                        return std::nextafter(value, -std::numeric_limits<float>::infinity());
                    }
                    return value;
                };
                normal = source.SampleNormal(
                    sampleCoordinate(x, grid.FirstX, grid.FirstX + static_cast<double>(grid.Columns - 1) * grid.Spacing),
                    sampleCoordinate(z, grid.FirstZ, grid.FirstZ + static_cast<double>(grid.Rows - 1) * grid.Spacing),
                    normalSpacing);
            }
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z) ||
                !std::isfinite(normal.X) || !std::isfinite(normal.Y) || !std::isfinite(normal.Z))
            {
                error = "NVTRN の外周区画の頂点の位置・法線が有限でありません";
                return false;
            }
            vertex.Position[0] = x;
            vertex.Position[1] = y;
            vertex.Position[2] = z;
            vertex.Normal[0] = normal.X;
            vertex.Normal[1] = normal.Y;
            vertex.Normal[2] = normal.Z;
            vertex.TexCoord[0] = x / kTerrainNvtrnTextureTileMeters;
            vertex.TexCoord[1] = z / kTerrainNvtrnTextureTileMeters;
            return true;
        };
        // 穴の角も格子の整数座標で判定し、近景の終端は近景自身の番号に合わせる。
        const auto nearColumn = [&](uint32_t column)
        {
            return column == maxX ? terrain.CellCountX : static_cast<uint32_t>((column - minX) * ratio);
        };
        const auto nearRow = [&](uint32_t row)
        {
            return row == maxZ ? terrain.CellCountZ : static_cast<uint32_t>((row - minZ) * ratio);
        };
        auto& vertices = outGeometry.Vertices;
        auto& indices = outGeometry.Indices;
        vertices.resize(static_cast<size_t>(side) * side);
        for (uint32_t row = 0; row <= cells; ++row)
        {
            for (uint32_t column = 0; column <= cells; ++column)
            {
                const uint32_t gx = firstColumn + column;
                const uint32_t gz = firstRow + row;
                const bool bHoleEdge = gx >= minX && gx <= maxX && gz >= minZ && gz <= maxZ &&
                    (gx == minX || gx == maxX || gz == minZ || gz == maxZ);
                auto& vertex = vertices[static_cast<size_t>(row) * side + column];
                if (!(bHoleEdge ? makeVertex(*nearField, nearColumn(gx), nearRow(gz), vertex)
                                : makeVertex(*field, gx, gz, vertex)))
                {
                    return false;
                }
            }
        }
        const uint32_t shared = tile->Flags & ~TerrainFormat::OuterTileFlagOuter;
        const bool bNegZ = (shared & TerrainFormat::OuterTileFlagSharedNegZ) != 0;
        const bool bPosZ = (shared & TerrainFormat::OuterTileFlagSharedPosZ) != 0;
        const bool bNegX = (shared & TerrainFormat::OuterTileFlagSharedNegX) != 0;
        const bool bPosX = (shared & TerrainFormat::OuterTileFlagSharedPosX) != 0;
        const auto appendTriangle = [&](uint32_t a, uint32_t b, uint32_t c)
        {
            const auto& pa = vertices[a].Position;
            const auto& pb = vertices[b].Position;
            const auto& pc = vertices[c].Position;
            const double crossY = (double(pb[2]) - pa[2]) * (double(pc[0]) - pa[0]) -
                                  (double(pb[0]) - pa[0]) * (double(pc[2]) - pa[2]);
            if (crossY == 0.0)
            {
                error = "NVTRN の外周区画に面積 0 の三角形があります";
                return false;
            }
            if (crossY > 0.0)
            {
                std::swap(b, c);
            }
            indices.push_back(a);
            indices.push_back(b);
            indices.push_back(c);
            return true;
        };
        for (uint32_t row = 0; row < cells; ++row)
        {
            for (uint32_t column = 0; column < cells; ++column)
            {
                if ((bNegZ && row == 0) || (bPosZ && row + 1 == cells) ||
                    (bNegX && column == 0) || (bPosX && column + 1 == cells))
                {
                    continue;
                }
                const uint32_t i00 = row * side + column;
                const uint32_t i10 = i00 + 1;
                const uint32_t i01 = i00 + side;
                const uint32_t i11 = i01 + 1;
                if (Terrain::UsesMainDiagonal(firstColumn + column, firstRow + row))
                {
                    if (!appendTriangle(i00, i10, i11) || !appendTriangle(i00, i11, i01))
                    {
                        return false;
                    }
                }
                else if (!appendTriangle(i00, i10, i01) || !appendTriangle(i10, i11, i01))
                {
                    return false;
                }
            }
        }
        if (shared != 0)
        {
            const bool bHorizontal = bNegZ || bPosZ;
            const uint32_t edgeColumn = bPosX ? cells : 0;
            const uint32_t edgeRow = bPosZ ? cells : 0;
            const auto coarseEdgeIndex = [&](uint32_t along, bool bInside)
            {
                const uint32_t column = bHorizontal ? along : (bInside ? (bPosX ? cells - 1 : 1) : edgeColumn);
                const uint32_t row = bHorizontal ? (bInside ? (bPosZ ? cells - 1 : 1) : edgeRow) : along;
                return row * side + column;
            };
            VariableArray<uint32_t> fineEdge(static_cast<size_t>(fineCells) + 1);
            for (uint32_t i = 0; i <= fineCells; ++i)
            {
                if (i % ratio == 0)
                {
                    fineEdge[i] = coarseEdgeIndex(static_cast<uint32_t>(i / ratio), false);
                    continue;
                }
                const uint32_t gx = firstColumn + (bHorizontal ? 0 : edgeColumn);
                const uint32_t gz = firstRow + (bHorizontal ? edgeRow : 0);
                TerrainNvtrnTileVertex vertex;
                if (!makeVertex(*nearField, nearColumn(gx) + (bHorizontal ? i : 0),
                    nearRow(gz) + (bHorizontal ? 0 : i), vertex))
                {
                    return false;
                }
                fineEdge[i] = static_cast<uint32_t>(vertices.size());
                vertices.push_back(vertex);
            }
            // 辺の始点からの比が小さい列を進める。同点は細かい側を先に進める。
            // 比の比較を整数の交差積にして、両端は隣のタイルと共有する粗い辺で閉じる。
            uint32_t i = 0, j = 0;
            while (i < fineCells || j < cells)
            {
                const bool bAdvanceFine = j == cells || (i < fineCells &&
                    static_cast<uint64_t>(i + 1) * cells <= static_cast<uint64_t>(j + 1) * fineCells);
                if (bAdvanceFine)
                {
                    if (!appendTriangle(fineEdge[i], fineEdge[i + 1], coarseEdgeIndex(j, true)))
                    {
                        return false;
                    }
                    ++i;
                }
                else
                {
                    if (!appendTriangle(fineEdge[i], coarseEdgeIndex(j + 1, true), coarseEdgeIndex(j, true)))
                    {
                        return false;
                    }
                    ++j;
                }
            }
            outGeometry.EdgeVertexCount = fineCells + 1;
        }
        return true;
    }

    bool ValidateMeshLogicalPath(Core::Container::AnsiStringView logicalPath, Core::Container::AnsiString& error)
    {
        return ValidateRelativePath(logicalPath, "model logical path", error);
    }

    bool CookTerrainNvtrnTileToNvmesh(const uint8_t* inputBytes, size_t inputSize,
                                      const std::filesystem::path& inputPath, uint32_t tileX, uint32_t tileZ,
                                      NorvesLib::Core::Container::AnsiStringView format,
                                      NorvesLib::Core::Container::AnsiStringView logicalPath, MeshCookResult& outResult,
                                      NorvesLib::Core::Container::AnsiString& error, uint32_t fallbackMinTriangles,
                                      uint32_t dagRootMaxClusters)
    {
        return CookTerrainNvtrnTileInternal(inputBytes, inputSize, inputPath, tileX, tileZ, format, logicalPath,
                                            outResult, error, fallbackMinTriangles, dagRootMaxClusters, TerrainTileSource::Nvtrn);
    }

    bool CookTerrainNvtrnOuterTileToNvmesh(const uint8_t* inputBytes, size_t inputSize,
                                      const std::filesystem::path& inputPath, uint32_t tileX, uint32_t tileZ,
                                      NorvesLib::Core::Container::AnsiStringView format,
                                      NorvesLib::Core::Container::AnsiStringView logicalPath, MeshCookResult& outResult,
                                      NorvesLib::Core::Container::AnsiString& error, uint32_t fallbackMinTriangles,
                                      uint32_t dagRootMaxClusters)
    {
        return CookTerrainNvtrnTileInternal(inputBytes, inputSize, inputPath, tileX, tileZ, format, logicalPath,
                                            outResult, error, fallbackMinTriangles, dagRootMaxClusters, TerrainTileSource::NvtrnOuter);
    }

    bool CookTerrainNvtrnHoleLidToNvmesh(const uint8_t* inputBytes, size_t inputSize,
                                      const std::filesystem::path& inputPath, uint32_t holeId,
                                      NorvesLib::Core::Container::AnsiStringView format,
                                      NorvesLib::Core::Container::AnsiStringView logicalPath, MeshCookResult& outResult,
                                      NorvesLib::Core::Container::AnsiString& error, uint32_t fallbackMinTriangles,
                                      uint32_t dagRootMaxClusters)
    {
        return CookTerrainNvtrnTileInternal(inputBytes, inputSize, inputPath, holeId, 0, format, logicalPath,
                                            outResult, error, fallbackMinTriangles, dagRootMaxClusters, TerrainTileSource::NvtrnHoleLid);
    }

    bool CheckTerrainDemTileSeam(uint32_t tileAX, uint32_t tileAZ, uint32_t tileBX, uint32_t tileBZ, bool& outPass,
                                 NorvesLib::Core::Container::AnsiString& outReport,
                                 NorvesLib::Core::Container::AnsiString& error)
    {
        namespace Spec = NorvesLib::Core::Rendering::Terrain::WastelandTerrain;
        using NorvesLib::Core::Asset::CookedMeshCluster;
        using NorvesLib::Core::Asset::CookedMeshVertex;

        outPass = false;
        outReport.clear();
        // B は A の東（+X）か南（+Z）の隣。境は B の最初の列（または行）の頂点の並び
        const bool bAlongX = tileBX == tileAX + 1 && tileBZ == tileAZ;
        const bool bAlongZ = tileBZ == tileAZ + 1 && tileBX == tileAX;
        if (!bAlongX && !bAlongZ)
        {
            error = "継ぎ目を確かめる 2 区画は、B が A の東（x+1）か南（z+1）の隣でなければなりません";
            return false;
        }

        DemTerrainSource source;
        if (!LoadDemTerrainSource(nullptr, 0, source, error))
        {
            return false;
        }
        const auto& layout = source.Layout;
        uint32_t firstColumnB = 0;
        uint32_t cellsXB = 0;
        uint32_t firstRowB = 0;
        uint32_t cellsZB = 0;
        Spec::DemTileCellRange(tileBX, layout.Columns, firstColumnB, cellsXB);
        Spec::DemTileCellRange(tileBZ, layout.Rows, firstRowB, cellsZB);
        // 境の線の座標（境に垂直な軸）と、境に沿う向きの最初の番号・升目の数
        const uint32_t seamIndex = bAlongX ? firstColumnB : firstRowB;
        const float seamValue = static_cast<float>((bAlongX ? layout.FirstX : layout.FirstZ) +
                                                   static_cast<double>(seamIndex) * layout.Spacing);
        const uint32_t alongFirst = bAlongX ? firstRowB : firstColumnB;
        const uint32_t alongCells = bAlongX ? cellsZB : cellsXB;
        const double alongOrigin = bAlongX ? layout.FirstZ : layout.FirstX;
        const int perpendicular = bAlongX ? 0 : 2;
        const int along = bAlongX ? 2 : 0;

        auto appendLine = [&outReport](const char* text) {
            outReport += text;
            outReport += "\n";
        };
        char line[512] = {};
        std::snprintf(line, sizeof(line), "seam a=%u,%u b=%u,%u axis=%s value=%.9g along_first=%u cells=%u tiles=%ux%u "
                      "grid_sha256=%s",
                      tileAX, tileAZ, tileBX, tileBZ, bAlongX ? "x" : "z", seamValue, alongFirst, alongCells,
                      source.TilesX, source.TilesZ, source.GridSha256.c_str());
        appendLine(line);

        // 境の上の元の頂点（両区画の入力の頂点）。番号は境に沿う向きの 0..alongCells
        VariableArray<MeshVertexPnt> reference[2];
        bool bAllPass = alongCells > 0;
        uint64_t crossMismatch = 0;
        const uint32_t tiles[2][2] = {{tileAX, tileAZ}, {tileBX, tileBZ}};
        auto alongIndex = [&](float value, int64_t& outIndex) -> bool {
            const double steps = (static_cast<double>(value) - alongOrigin) / layout.Spacing - alongFirst;
            const double rounded = std::round(steps);
            if (std::fabs(steps - rounded) > 1.0e-3 || rounded < 0.0 || rounded > static_cast<double>(alongCells))
            {
                return false;
            }
            outIndex = static_cast<int64_t>(rounded);
            return true;
        };
        auto sameBits = [](float a, float b) { return std::bit_cast<uint32_t>(a) == std::bit_cast<uint32_t>(b); };

        for (int t = 0; t < 2; ++t)
        {
            VariableArray<MeshVertexPnt> vertices;
            VariableArray<uint32_t> indices;
            if (!BuildDemTerrainTile(source, tiles[t][0], tiles[t][1], vertices, indices, error))
            {
                return false;
            }
            reference[t].resize(static_cast<size_t>(alongCells) + 1);
            VariableArray<uint8_t> found(static_cast<size_t>(alongCells) + 1, 0);
            for (const MeshVertexPnt& vertex : vertices)
            {
                int64_t k = 0;
                if (sameBits(vertex.Position[perpendicular], seamValue) && alongIndex(vertex.Position[along], k))
                {
                    reference[t][static_cast<size_t>(k)] = vertex;
                    found[static_cast<size_t>(k)] = 1;
                }
            }
            for (const uint8_t value : found)
            {
                bAllPass = bAllPass && value != 0;
            }

            VariableArray<CookedMeshVertex> cookedVertices;
            cookedVertices.reserve(vertices.size());
            for (const MeshVertexPnt& vertex : vertices)
            {
                CookedMeshVertex cooked;
                cooked.Position = {vertex.Position[0], vertex.Position[1], vertex.Position[2]};
                cooked.Normal = {vertex.Normal[0], vertex.Normal[1], vertex.Normal[2]};
                cooked.TexCoord = {vertex.TexCoord[0], vertex.TexCoord[1]};
                cookedVertices.push_back(cooked);
            }
            // クックと同じ引数（一覧は fallback_min_triangles・dag_root_max_clusters を持たない。外周を固定する）
            CookMeshDagResult dag;
            AnsiString dagError;
            if (!BakeMeshLodDag(cookedVertices.data(), cookedVertices.size(), indices.data(), indices.size(), dag,
                                dagError, 0, 0, 0, true))
            {
                error = AnsiString("LOD の階層の焼き込みに失敗しました: ") + dagError;
                return false;
            }
            const auto& output = dag.Output;

            // 段ごと（と、根のクラスタの集まり・フォールバックの段）に、境の上の辺と頂点を調べる。
            // 1 升目ぶん（番号の差が 1）の辺は 2 度出ない。境の 3 頂点で作る縦の三角形（境の線の上の折れ）の長い辺は
            // 内側の辺なので、ちょうど 2 つの三角形が共有しなければならない（1 つだけなら境の頂点が飛ばされ、割れ目になる）。
            // 境の上の頂点は、位置・法線・UV が元の頂点とビット単位で同じでなければならない
            struct SeamTally
            {
                VariableArray<uint32_t> SegmentUses;
                // 長い辺（両端の番号を low << 32 | high に詰めた値。三角形ごとに 1 つ）
                VariableArray<uint64_t> LongEdges;
                uint64_t VertexMismatch = 0;
                uint64_t Clusters = 0;
            };
            auto checkVertex = [&](const CookedMeshVertex& vertex, SeamTally& tally, int64_t& outIndex) -> bool {
                const float position[3] = {vertex.Position.X, vertex.Position.Y, vertex.Position.Z};
                if (!sameBits(position[perpendicular], seamValue))
                {
                    return false;
                }
                if (!alongIndex(position[along], outIndex))
                {
                    ++tally.VertexMismatch;
                    return false;
                }
                const MeshVertexPnt& expected = reference[t][static_cast<size_t>(outIndex)];
                if (!sameBits(vertex.Position.X, expected.Position[0]) || !sameBits(vertex.Position.Y, expected.Position[1]) ||
                    !sameBits(vertex.Position.Z, expected.Position[2]) || !sameBits(vertex.Normal.X, expected.Normal[0]) ||
                    !sameBits(vertex.Normal.Y, expected.Normal[1]) || !sameBits(vertex.Normal.Z, expected.Normal[2]) ||
                    !sameBits(vertex.TexCoord.U, expected.TexCoord[0]) || !sameBits(vertex.TexCoord.V, expected.TexCoord[1]))
                {
                    ++tally.VertexMismatch;
                }
                return true;
            };
            auto addTriangle = [&](const CookedMeshVertex* const (&corner)[3], SeamTally& tally) -> bool {
                int64_t k[3] = {};
                bool on[3] = {};
                bool bAny = false;
                for (int c = 0; c < 3; ++c)
                {
                    on[c] = checkVertex(*corner[c], tally, k[c]);
                    bAny = bAny || on[c];
                }
                for (int c = 0; c < 3; ++c)
                {
                    const int d = (c + 1) % 3;
                    if (on[c] && on[d])
                    {
                        const int64_t low = std::min(k[c], k[d]);
                        const int64_t high = std::max(k[c], k[d]);
                        if (high - low != 1)
                        {
                            tally.LongEdges.push_back((static_cast<uint64_t>(low) << 32) | static_cast<uint64_t>(high));
                        }
                        else
                        {
                            ++tally.SegmentUses[static_cast<size_t>(low)];
                        }
                    }
                }
                return bAny;
            };
            auto report = [&](const char* label, SeamTally& tally) {
                uint64_t covered = 0;
                uint64_t duplicate = 0;
                for (const uint32_t uses : tally.SegmentUses)
                {
                    covered += uses > 0 ? 1u : 0u;
                    duplicate += uses > 1 ? 1u : 0u;
                }
                // 長い辺ごとの共有の数。2 でないもの（開いた長い辺）を数える
                std::sort(tally.LongEdges.begin(), tally.LongEdges.end());
                uint64_t longEdges = 0;
                uint64_t openLongEdges = 0;
                for (size_t first = 0; first < tally.LongEdges.size();)
                {
                    size_t last = first;
                    while (last < tally.LongEdges.size() && tally.LongEdges[last] == tally.LongEdges[first])
                    {
                        ++last;
                    }
                    ++longEdges;
                    openLongEdges += last - first == 2 ? 0u : 1u;
                    first = last;
                }
                std::snprintf(line, sizeof(line),
                              "tile=%s %s clusters_on_seam=%llu segments=%llu/%u duplicate_segments=%llu "
                              "fold_edges=%llu open_fold_edges=%llu vertex_mismatch=%llu",
                              t == 0 ? "a" : "b", label, static_cast<unsigned long long>(tally.Clusters),
                              static_cast<unsigned long long>(covered), alongCells,
                              static_cast<unsigned long long>(duplicate), static_cast<unsigned long long>(longEdges),
                              static_cast<unsigned long long>(openLongEdges),
                              static_cast<unsigned long long>(tally.VertexMismatch));
                appendLine(line);
                return openLongEdges == 0 && duplicate == 0 && tally.VertexMismatch == 0;
            };
            auto tallyClusters = [&](auto&& include, SeamTally& tally) {
                tally.SegmentUses.assign(alongCells, 0u);
                for (const CookedMeshCluster& cluster : output.Clusters)
                {
                    if (!include(cluster))
                    {
                        continue;
                    }
                    bool bOnSeam = false;
                    for (uint32_t i = 0; i + 2 < cluster.IndexCount; i += 3)
                    {
                        const CookedMeshVertex* corner[3] = {};
                        for (uint32_t c = 0; c < 3; ++c)
                        {
                            corner[c] = &output.Vertices[cluster.VertexOffset +
                                                         output.ClusterIndices[cluster.IndexOffset + i + c]];
                        }
                        bOnSeam = addTriangle(corner, tally) || bOnSeam;
                    }
                    tally.Clusters += bOnSeam ? 1u : 0u;
                }
            };
            auto everySegmentOnce = [](const SeamTally& tally) {
                bool bOnce = true;
                for (const uint32_t uses : tally.SegmentUses)
                {
                    bOnce = bOnce && uses == 1;
                }
                return bOnce;
            };

            std::snprintf(line, sizeof(line), "tile=%s index=%u,%u vertices=%zu triangles=%zu dag_levels=%u clusters=%zu",
                          t == 0 ? "a" : "b", tiles[t][0], tiles[t][1], vertices.size(), indices.size() / 3,
                          output.LODLevelCount, output.Clusters.size());
            appendLine(line);
            for (uint32_t level = 0; level < output.LODLevelCount; ++level)
            {
                SeamTally tally;
                tallyClusters([level](const CookedMeshCluster& cluster) { return cluster.LODLevel == level; }, tally);
                char label[32] = {};
                std::snprintf(label, sizeof(label), "level=%u", level);
                bAllPass = report(label, tally) && bAllPass;
                // 最も細かい段は境の全部の辺を 1 度ずつ持つ
                if (level == 0)
                {
                    bAllPass = everySegmentOnce(tally) && bAllPass;
                }
            }
            // 根のクラスタの集まり（最も粗い切り口）と、フォールバックの段（影・RT が使う）も、境の全部の辺を 1 度ずつ持つ
            {
                SeamTally tally;
                tallyClusters([](const CookedMeshCluster& cluster) { return cluster.bIsRoot; }, tally);
                bAllPass = report("roots", tally) && everySegmentOnce(tally) && bAllPass;
            }
            {
                SeamTally tally;
                tally.SegmentUses.assign(alongCells, 0u);
                for (size_t i = 0; i + 2 < output.FallbackIndices.size(); i += 3)
                {
                    const CookedMeshVertex* corner[3] = {&output.Vertices[output.FallbackIndices[i]],
                                                         &output.Vertices[output.FallbackIndices[i + 1]],
                                                         &output.Vertices[output.FallbackIndices[i + 2]]};
                    addTriangle(corner, tally);
                }
                bAllPass = report("fallback", tally) && everySegmentOnce(tally) && bAllPass;
            }
        }

        // 両区画の境の頂点が、位置・法線・UV ともビット単位で同じか
        for (size_t k = 0; k < reference[0].size() && k < reference[1].size(); ++k)
        {
            const MeshVertexPnt& a = reference[0][k];
            const MeshVertexPnt& b = reference[1][k];
            bool bSame = true;
            for (int c = 0; c < 3; ++c)
            {
                bSame = bSame && sameBits(a.Position[c], b.Position[c]) && sameBits(a.Normal[c], b.Normal[c]);
            }
            bSame = bSame && sameBits(a.TexCoord[0], b.TexCoord[0]) && sameBits(a.TexCoord[1], b.TexCoord[1]);
            crossMismatch += bSame ? 0u : 1u;
        }
        std::snprintf(line, sizeof(line), "cross_tile_vertices=%zu cross_tile_mismatch=%llu", reference[0].size(),
                      static_cast<unsigned long long>(crossMismatch));
        appendLine(line);
        outPass = bAllPass && crossMismatch == 0;
        appendLine(outPass ? "result=pass" : "result=fail");
        return true;
    }

    bool CookDisplacedSphereToNvmesh(const uint8_t *heightMapBytes, size_t heightMapSize,
                                     NorvesLib::Core::Container::AnsiStringView format,
                                     NorvesLib::Core::Container::AnsiStringView logicalPath,
                                     MeshCookResult& outResult,
                                     NorvesLib::Core::Container::AnsiString& error,
                                     uint32_t fallbackMinTriangles, uint32_t dagRootMaxClusters)
    {
        AnsiString internalError;
        if (!CookDisplacedSphereInternal(heightMapBytes, heightMapSize, format, logicalPath, outResult, internalError,
                                         fallbackMinTriangles, dagRootMaxClusters))
        {
            error = internalError;
            return false;
        }
        return true;
    }

    bool IsSupportedSkeletalCookFormat(NorvesLib::Core::Container::AnsiStringView format) noexcept
    {
        return format == SupportedSkeletalFormat;
    }

    bool CookGltfToNvskel(const uint8_t* sourceBytes, size_t sourceSize, Core::Container::AnsiStringView format,
                          Core::Container::AnsiStringView sourcePath, SkeletalCookResult& outResult,
                          Core::Container::AnsiString& error,
                          const Core::AssetImport::ImportSettingsFileOptions* importOptions,
                          const Core::Skeletal::SkeletalGltfDecodeOptions* decodeOptions,
                          SkeletalCookDiagnostics* outDiagnostics)
    {
        return CookGltfToNvskelNativePath(sourceBytes, sourceSize, format, LegacyModelLocator(sourcePath), outResult,
                                          error, importOptions, decodeOptions, outDiagnostics);
    }
} // namespace NorvesLib::Tools::AssetCook
