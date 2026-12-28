#include "Resource/GLTFAnalyzer.h"
#include "Resource/ModelAssetLoader.h"
#include "Resource/ModelStaging.h"
#include "Resource/GltfAccessorRange.h"
#include "Resource/GltfDocumentProfile.h"
#include "Resource/GltfBufferJson.h"
#include "Resource/GltfBufferFile.h"
#include "Resource/GltfImageSource.h"
#include "Resource/GltfNativePath.h"
#include "Resource/GltfNodeTransform.h"
#include "Resource/ImportSettingsFile.h"
#include "Resource/ImportSettingsHash.h"
#include "Resource/ImportTransform.h"
#include "Resource/VertexTangentGeneration.h"
#include "Asset/AssetManifest.h"
#include "Asset/AssetPackageFormat.h"
#include "Asset/AssetPath.h"
#include <limits>
#include "Resource/SkeletalGltfDecode.h"

#include "Engine/Engine.h"
#include "Engine/NorvesEngine.h"
#include "Logging/LogMacros.h"
#include "Platform/PlatformFile.h"
#include "Platform/RuntimePaths.h"
#include "Rendering/MegaGeometry/MeshClusterizer.h"
#include "Rendering/ProceduralMeshGenerator.h"
#include "Rendering/RenderResources.h"
#include "Text/JsonDocument.h"
#include "Thread/Atomic.h"
#include "Thread/JobSystem.h"
#include "Thread/Mutex.h"
#include "Thread/Task.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <utility>

namespace NorvesLib::Core::ResourceIO
{
    using namespace NorvesLib::Core::Container;
    using namespace NorvesLib::Core::ResourceIO::ModelStaging;

    namespace
    {
        constexpr uint32_t GLTF_FLOAT_COMPONENT = 5126;
        constexpr uint32_t GLTF_UINT8_COMPONENT = 5121;
        constexpr uint32_t GLTF_UINT16_COMPONENT = 5123;
        constexpr uint32_t GLTF_UINT32_COMPONENT = 5125;
        constexpr uint32_t INVALID_GLTF_INDEX = UINT32_MAX;

        using LoadProfileClock = std::chrono::steady_clock;

        LoadProfileClock::time_point LoadProfileNow()
        {
            return LoadProfileClock::now();
        }

        double LoadProfileElapsedMs(LoadProfileClock::time_point startTime)
        {
            return std::chrono::duration<double, std::milli>(LoadProfileClock::now() - startTime).count();
        }

        struct AccessorInfo
        {
            uint32_t BufferView = 0;
            size_t ByteOffset = 0;
            uint32_t ComponentType = 0;
            uint32_t Count = 0;
            String Type;
            bool bNormalized = false;
            bool bNormalizedValid = true;
            bool bSparse = false;
            // 任意の頂点属性を読む際に使う数値欄の検査結果。
            bool bNumbersValid = true;
        };

        struct BufferViewInfo
        {
            uint32_t Buffer = 0;
            size_t ByteLength = 0;
            size_t ByteOffset = 0;
            size_t ByteStride = 0;
            // byteStride の省略と明示された 0 を区別する。
            bool bHasByteStride = false;
            // 任意の頂点属性を読む際に使う数値欄の検査結果。
            bool bNumbersValid = true;
        };

        struct PrimitiveInfo
        {
            uint32_t PositionAccessor = INVALID_GLTF_INDEX;
            uint32_t NormalAccessor = INVALID_GLTF_INDEX;
            uint32_t TexCoordAccessor = INVALID_GLTF_INDEX;
            uint32_t TangentAccessor = INVALID_GLTF_INDEX;
            uint32_t Color0Accessor = INVALID_GLTF_INDEX;
            uint32_t TexCoord1Accessor = INVALID_GLTF_INDEX;
            uint32_t IndexAccessor = INVALID_GLTF_INDEX;
            uint32_t MaterialIndex = INVALID_GLTF_INDEX;
            bool bHasTangent = false;
            bool bHasColor0 = false;
            bool bHasTexCoord1 = false;
            bool bHasMaterial = false;
            String MeshName;
        };

        struct AsyncModelLoadKey
        {
            String m_ResolvedPath;
            bool m_bUseMaterialVirtualTexture;
            const Asset::AssetSystem* m_pAssetSystem;

            bool operator<(const AsyncModelLoadKey& other) const
            {
                if (m_pAssetSystem != other.m_pAssetSystem)
                {
                    return std::less<const Asset::AssetSystem*>{}(m_pAssetSystem, other.m_pAssetSystem);
                }
                if (m_bUseMaterialVirtualTexture != other.m_bUseMaterialVirtualTexture)
                {
                    return m_bUseMaterialVirtualTexture < other.m_bUseMaterialVirtualTexture;
                }
                return m_ResolvedPath < other.m_ResolvedPath;
            }
        };

        struct AsyncModelLoadRequest
        {
            explicit AsyncModelLoadRequest(AsyncModelLoadKey&& key)
                : m_Key(std::move(key))
            {
            }

            uint32_t RequestId = 0;
            // glTF を直接読むときは AssetSystem が空。クック済みの場合は要求時の AssetSystem を完了まで保持する。
            CookedModelLoadPlan Plan;
            const AsyncModelLoadKey m_Key;
            Thread::TaskPtr Task;
            CookedModelCpuLoadResult Result;
            VariableArray<NorvesLib::Core::Delegate<void, Rendering::ModelHandle>> Callbacks;
            // 完了処理ではロックを解いた後に取り消しの有無を読むため、アトミックに扱う。
            Thread::Atomic<bool> Cancelled{false};
        };

        Thread::Mutex g_AsyncModelLoadMutex;
        VariableArray<TSharedPtr<AsyncModelLoadRequest>> g_PendingModelLoads;
        Map<AsyncModelLoadKey, TSharedPtr<AsyncModelLoadRequest>> g_PendingModelLoadsByKey;
        Thread::Atomic<uint32_t> g_NextAsyncModelLoadRequestId{1};
        bool g_bAsyncModelLoadAdmissionOpen = true;
        thread_local uint32_t GAsyncModelLoadCallbackDepth = 0;

        void RemovePendingModelLoadKeyLocked(const TSharedPtr<AsyncModelLoadRequest>& request)
        {
            // 取り消し後に同じキーで再要求された場合は、新しい登録を残す。
            auto it = g_PendingModelLoadsByKey.find(request->m_Key);
            if (it != g_PendingModelLoadsByKey.end() && it->second == request)
            {
                g_PendingModelLoadsByKey.erase(it);
            }
        }

        class CallbackContextGuard
        {
        public:
            CallbackContextGuard()
            {
                ++GAsyncModelLoadCallbackDepth;
            }

            ~CallbackContextGuard()
            {
                --GAsyncModelLoadCallbackDepth;
            }
        };

        String ResolveAssetPath(const String& path)
        {
            return NorvesLib::Core::GEngine.GetRuntimePaths().ResolveAssetPath(path);
        }

        bool UseCookedModelsOnly()
        {
            const auto mode = Asset::SelectAssetFallbackMode(
                NorvesLib::Core::GEngine.GetAssetFallbackPolicy(), Asset::AssetKind::Model,
                Asset::AssetFallbackMode::FailOnCookedFailure);
            return mode == Asset::AssetFallbackMode::CookedOnly;
        }

        bool CanReadGltfFile(const String& path)
        {
            if (UseCookedModelsOnly())
            {
                NORVES_LOG_ERROR("GLTFAnalyzer",
                                 "クック済みのデータだけを読む設定のため、glTF を直接読みません。%s", path.c_str());
                return false;
            }
            return true;
        }

        bool IsAbsoluteLikePath(const String& path)
        {
            return !path.empty() &&
                   (path[0] == '/' ||
                    path[0] == '\\' ||
                    (path.size() >= 2 && path[1] == ':'));
        }

        bool IsDataUri(const String& uri)
        {
            return uri.size() >= 5 && uri.substr(0, 5) == "data:";
        }

        TextureReference BuildTextureReference(const String& gltfRequestPath,
                                               const String& gltfDirectory,
                                               const String& uri)
        {
            TextureReference reference;
            if (uri.empty() || IsDataUri(uri))
            {
                return reference;
            }

            reference.ResolvedFallbackPath = Platform::NormalizePathLexically(Platform::JoinPath(gltfDirectory, uri));
            if (IsAbsoluteLikePath(gltfRequestPath) || IsAbsoluteLikePath(uri))
            {
                return reference;
            }

            const String requestDirectory = Platform::GetParentPath(gltfRequestPath);
            if (requestDirectory.empty())
            {
                return reference;
            }

            reference.RequestPath = Platform::NormalizePathLexically(Platform::JoinPath(requestDirectory, uri), '/');
            return reference;
        }

        size_t GetComponentSize(uint32_t componentType)
        {
            switch (componentType)
            {
            case GLTF_FLOAT_COMPONENT:
            case GLTF_UINT32_COMPONENT:
                return 4;
            case GLTF_UINT16_COMPONENT:
                return 2;
            case GLTF_UINT8_COMPONENT:
                return 1;
            default:
                return 0;
            }
        }

        size_t GetComponentCount(const String& type)
        {
            if (type == "SCALAR")
            {
                return 1;
            }
            if (type == "VEC2")
            {
                return 2;
            }
            if (type == "VEC3")
            {
                return 3;
            }
            if (type == "VEC4")
            {
                return 4;
            }
            return 0;
        }

        size_t GetAccessorStride(const AccessorInfo& accessor, const BufferViewInfo& bufferView)
        {
            if (bufferView.ByteStride != 0)
            {
                return bufferView.ByteStride;
            }

            return GetComponentSize(accessor.ComponentType) * GetComponentCount(accessor.Type);
        }

        bool ValidateAccessorBounds(const AccessorInfo& accessor,
                                    const BufferViewInfo& bufferView,
                                    Container::Span<const uint8_t> bufferData,
                                    size_t declaredBufferSize,
                                    const char* label,
                                    bool bOptionalAttribute = false)
        {
            const size_t componentSize = !bOptionalAttribute && accessor.ComponentType == GLTF_UINT8_COMPONENT
                ? 0 : GetComponentSize(accessor.ComponentType);
            const size_t elementSize = componentSize * GetComponentCount(accessor.Type);
            const size_t stride = GetAccessorStride(accessor, bufferView);
            const auto range = Gltf::ComputeAccessorByteRange(bufferData.size(), declaredBufferSize,
                bufferView.ByteOffset, bufferView.ByteLength, accessor.ByteOffset, accessor.Count, elementSize, stride);
            if (!range.bValid)
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "%s の accessor のレイアウトまたは宣言のバイト範囲が不正", label);
                return false;
            }
            return true;
        }

        float ReadFloatValue(const uint8_t* pData)
        {
            float value = 0.0f;
            std::memcpy(&value, pData, sizeof(float));
            return value;
        }

        uint16_t ReadUInt16Value(const uint8_t* pData)
        {
            uint16_t value = 0;
            std::memcpy(&value, pData, sizeof(uint16_t));
            return value;
        }

        uint32_t ReadUInt32Value(const uint8_t* pData)
        {
            uint32_t value = 0;
            std::memcpy(&value, pData, sizeof(uint32_t));
            return value;
        }

        bool IsGltfUInt32(const JsonValue& member)
        {
            if (!member.IsNumber())
            {
                return false;
            }

            const double value = member.AsNumber();
            return std::isfinite(value) && value >= 0.0 && std::floor(value) == value && value <= UINT32_MAX;
        }

        bool IsValidGltfUInt32Member(const JsonValue& object, const char* name, bool bRequired)
        {
            const JsonValue member = object.FindMember(name);
            return member.IsValid() ? IsGltfUInt32(member) : !bRequired;
        }

        bool ParseAccessors(const JsonValue& root, VariableArray<AccessorInfo>& outAccessors)
        {
            JsonValue accessorsValue = root.FindMember("accessors");
            if (!accessorsValue.IsArray())
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "Missing accessors array");
                return false;
            }

            outAccessors.clear();
            outAccessors.reserve(accessorsValue.GetArraySize());

            for (size_t index = 0; index < accessorsValue.GetArraySize(); ++index)
            {
                JsonValue accessorValue = accessorsValue.GetArrayElement(index);
                if (!accessorValue.IsObject())
                {
                    NORVES_LOG_ERROR("GLTFAnalyzer", "accessors[%zu] is not an object", index);
                    return false;
                }

                AccessorInfo accessor;
                accessor.BufferView = accessorValue.FindMember("bufferView").AsUInt32();
                accessor.ByteOffset = static_cast<size_t>(accessorValue.FindMember("byteOffset").AsUInt32(0));
                accessor.ComponentType = accessorValue.FindMember("componentType").AsUInt32();
                accessor.Count = accessorValue.FindMember("count").AsUInt32();
                accessor.Type = accessorValue.FindMember("type").AsString();
                const JsonValue normalized = accessorValue.FindMember("normalized");
                accessor.bNormalized = normalized.AsBool(false);
                accessor.bNormalizedValid = !normalized.IsValid() || normalized.IsBoolean();
                accessor.bSparse = accessorValue.FindMember("sparse").IsValid();
                accessor.bNumbersValid = IsValidGltfUInt32Member(accessorValue, "bufferView", true) &&
                    IsValidGltfUInt32Member(accessorValue, "byteOffset", false) &&
                    IsValidGltfUInt32Member(accessorValue, "componentType", true) &&
                    IsValidGltfUInt32Member(accessorValue, "count", true);
                outAccessors.push_back(std::move(accessor));
            }

            return true;
        }

        bool ParseBufferViews(const JsonValue& root, VariableArray<BufferViewInfo>& outBufferViews)
        {
            JsonValue bufferViewsValue = root.FindMember("bufferViews");
            if (!bufferViewsValue.IsArray())
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "Missing bufferViews array");
                return false;
            }

            outBufferViews.clear();
            outBufferViews.reserve(bufferViewsValue.GetArraySize());

            for (size_t index = 0; index < bufferViewsValue.GetArraySize(); ++index)
            {
                JsonValue bufferViewValue = bufferViewsValue.GetArrayElement(index);
                if (!bufferViewValue.IsObject())
                {
                    NORVES_LOG_ERROR("GLTFAnalyzer", "bufferViews[%zu] is not an object", index);
                    return false;
                }

                BufferViewInfo bufferView;
                bufferView.Buffer = bufferViewValue.FindMember("buffer").AsUInt32();
                bufferView.ByteLength = static_cast<size_t>(bufferViewValue.FindMember("byteLength").AsUInt32());
                bufferView.ByteOffset = static_cast<size_t>(bufferViewValue.FindMember("byteOffset").AsUInt32(0));
                bufferView.ByteStride = static_cast<size_t>(bufferViewValue.FindMember("byteStride").AsUInt32(0));
                bufferView.bHasByteStride = bufferViewValue.FindMember("byteStride").IsValid();
                bufferView.bNumbersValid = IsValidGltfUInt32Member(bufferViewValue, "buffer", true) &&
                    IsValidGltfUInt32Member(bufferViewValue, "byteLength", true) &&
                    IsValidGltfUInt32Member(bufferViewValue, "byteOffset", false) &&
                    IsValidGltfUInt32Member(bufferViewValue, "byteStride", false);
                outBufferViews.push_back(std::move(bufferView));
            }

            return true;
        }

        bool TryReadOptionalGltfIndex(const JsonValue& object, const char* name, uint32_t& outIndex, bool& bOutPresent)
        {
            const JsonValue member = object.FindMember(name);
            bOutPresent = member.IsValid();
            if (!bOutPresent)
            {
                outIndex = INVALID_GLTF_INDEX;
                return true;
            }
            if (!IsGltfUInt32(member))
            {
                return false;
            }

            outIndex = static_cast<uint32_t>(member.AsNumber());
            return true;
        }

        bool ParsePrimitiveInfo(const JsonValue& root, PrimitiveInfo& outPrimitiveInfo)
        {
            JsonValue meshesValue = root.FindMember("meshes");
            if (!meshesValue.IsArray() || meshesValue.GetArraySize() == 0)
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "Missing meshes array");
                return false;
            }

            JsonValue meshValue = meshesValue.GetArrayElement(0);
            JsonValue primitivesValue = meshValue.FindMember("primitives");
            if (!primitivesValue.IsArray() || primitivesValue.GetArraySize() == 0)
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "Missing primitives array");
                return false;
            }

            JsonValue primitiveValue = primitivesValue.GetArrayElement(0);
            JsonValue attributesValue = primitiveValue.FindMember("attributes");
            if (!attributesValue.IsObject())
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "Missing primitive attributes");
                return false;
            }

            outPrimitiveInfo.PositionAccessor = attributesValue.FindMember("POSITION").AsUInt32(INVALID_GLTF_INDEX);
            outPrimitiveInfo.NormalAccessor = attributesValue.FindMember("NORMAL").AsUInt32(INVALID_GLTF_INDEX);
            outPrimitiveInfo.TexCoordAccessor = attributesValue.FindMember("TEXCOORD_0").AsUInt32(INVALID_GLTF_INDEX);
            outPrimitiveInfo.IndexAccessor = primitiveValue.FindMember("indices").AsUInt32(INVALID_GLTF_INDEX);
            if (!TryReadOptionalGltfIndex(attributesValue, "TANGENT", outPrimitiveInfo.TangentAccessor,
                                          outPrimitiveInfo.bHasTangent))
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "%s の accessor 番号が非負の整数ではない", "TANGENT");
                return false;
            }
            if (!TryReadOptionalGltfIndex(attributesValue, "COLOR_0", outPrimitiveInfo.Color0Accessor,
                                          outPrimitiveInfo.bHasColor0))
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "%s の accessor 番号が非負の整数ではない", "COLOR_0");
                return false;
            }
            if (!TryReadOptionalGltfIndex(attributesValue, "TEXCOORD_1", outPrimitiveInfo.TexCoord1Accessor,
                                          outPrimitiveInfo.bHasTexCoord1))
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "%s の accessor 番号が非負の整数ではない", "TEXCOORD_1");
                return false;
            }
            if (!TryReadOptionalGltfIndex(primitiveValue, "material", outPrimitiveInfo.MaterialIndex,
                                          outPrimitiveInfo.bHasMaterial))
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "primitive の material が非負の整数ではない");
                return false;
            }
            outPrimitiveInfo.MeshName = meshValue.FindMember("name").AsString();

            if (outPrimitiveInfo.PositionAccessor == INVALID_GLTF_INDEX ||
                outPrimitiveInfo.NormalAccessor == INVALID_GLTF_INDEX ||
                outPrimitiveInfo.TexCoordAccessor == INVALID_GLTF_INDEX ||
                outPrimitiveInfo.IndexAccessor == INVALID_GLTF_INDEX)
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "Missing required primitive accessors");
                return false;
            }

            return true;
        }

        struct MaterialImageSources
        {
            Gltf::ImageSource Albedo;
            Gltf::ImageSource Normal;
            Gltf::ImageSource Arm;
        };

        bool ResolveMaterialImage(const JsonValue& root, const JsonValue& textureInfo,
                                  const Gltf::BufferSet& buffers, const String& requestPath,
                                  const String& gltfDirectory, TextureReference& reference,
                                  Gltf::ImageSource& source)
        {
            if (!textureInfo.IsObject())
            {
                return true;
            }
            const auto textureIndex = textureInfo.FindMember("index").AsUInt32(INVALID_GLTF_INDEX);
            const auto textures = root.FindMember("textures");
            if (!textures.IsArray() || textureIndex >= textures.GetArraySize())
            {
                return false;
            }
            const auto imageIndex = textures.GetArrayElement(textureIndex).FindMember("source").AsUInt32(INVALID_GLTF_INDEX);
            if (Gltf::ImageSource::Resolve(root, imageIndex, buffers, source) != Gltf::ImageSourceResult::Success)
            {
                return false;
            }
            if (source.GetKind() == Gltf::ImageSourceKind::ExternalFile)
            {
                String uri;
                for (const uint8_t value : source.GetExternalUri())
                {
                    uri.push_back(static_cast<String::value_type>(value));
                }
                reference = BuildTextureReference(requestPath, gltfDirectory, uri);
                return reference.HasReference();
            }
            // 埋込み画像のRequestPathは空のままにし、finalize時のmanifest検索へ渡さない。
            const auto bytes = source.GetBytes(buffers);
            return Gltf::MatchesEmbeddedImageMime(bytes, source.GetMime());
        }

        JsonValue SelectPrimitiveMaterial(const JsonValue& root, uint32_t materialIndex, bool bWarnOutOfRange)
        {
            const auto materials = root.FindMember("materials");
            if (!materials.IsArray() || materials.GetArraySize() == 0)
            {
                return {};
            }
            const size_t selected = materialIndex == INVALID_GLTF_INDEX ? 0 : materialIndex;
            if (selected >= materials.GetArraySize())
            {
                if (bWarnOutOfRange)
                {
                    NORVES_LOG_WARNING("GLTFAnalyzer", "材質の番号が範囲外: %u", materialIndex);
                }
                return {};
            }
            return materials.GetArrayElement(selected);
        }

        bool ParseMaterialTextures(const JsonValue& root,
                                   const String& gltfRequestPath,
                                   const String& gltfDirectory,
                                   uint32_t materialIndex, const Gltf::BufferSet& buffers,
                                   MaterialTextureInfo& outMaterialInfo, MaterialImageSources& outImages)
        {
            outMaterialInfo = {};
            const auto material = SelectPrimitiveMaterial(root, materialIndex, true);
            if (!material.IsValid())
            {
                return true;
            }
            outMaterialInfo.bDoubleSided = material.FindMember("doubleSided").AsBool(false);
            const auto pbr = material.FindMember("pbrMetallicRoughness");
            return ResolveMaterialImage(root, material.FindMember("normalTexture"), buffers,
                       gltfRequestPath, gltfDirectory, outMaterialInfo.Normal, outImages.Normal) &&
                   ResolveMaterialImage(root, pbr.FindMember("baseColorTexture"), buffers,
                       gltfRequestPath, gltfDirectory, outMaterialInfo.Albedo, outImages.Albedo) &&
                   ResolveMaterialImage(root, pbr.FindMember("metallicRoughnessTexture"), buffers,
                       gltfRequestPath, gltfDirectory, outMaterialInfo.Arm, outImages.Arm);
        }

        bool StageMaterialImage(const Gltf::ImageSource& image, const Gltf::BufferSet& buffers,
                                const TextureReference& reference, const String& name,
                                StagedTextureData& outTexture, const char* role, uint32_t requestId)
        {
            if (image.GetKind() == Gltf::ImageSourceKind::DataUri ||
                image.GetKind() == Gltf::ImageSourceKind::BufferView)
            {
                return StageStandardTextureBytes(image.GetBytes(buffers), name, outTexture, role, requestId);
            }
            return StageStandardTexture(reference, name, outTexture, role, requestId);
        }

        enum class OptionalVertexAttribute
        {
            Tangent,
            Color0,
            TexCoord1
        };

        bool ReadOptionalVertexAttribute(const VariableArray<AccessorInfo>& accessors,
                                         const VariableArray<BufferViewInfo>& bufferViews,
                                         const Gltf::BufferSet& buffers, uint32_t accessorIndex,
                                         OptionalVertexAttribute attribute, size_t vertexCount,
                                         VariableArray<float>& outValues)
        {
            const bool bTangent = attribute == OptionalVertexAttribute::Tangent;
            const bool bColor = attribute == OptionalVertexAttribute::Color0;
            const char* label = bTangent ? "TANGENT" : (bColor ? "COLOR_0" : "TEXCOORD_1");
            if (accessorIndex >= accessors.size())
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "%s の accessor 番号が範囲外", label);
                return false;
            }
            const auto& accessor = accessors[accessorIndex];
            if (!accessor.bNumbersValid)
            {
                NORVES_LOG_ERROR("GLTFAnalyzer",
                                 "%s の accessor の bufferView・byteOffset・componentType・count に、必須欄の欠落または 0 以上 UINT32_MAX 以下の整数でない値がある",
                                 label);
                return false;
            }
            if (!accessor.bNormalizedValid)
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "%s の accessor の normalized が真偽値ではない", label);
                return false;
            }
            if (accessor.bSparse)
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "%s の sparse の accessor は対応外", label);
                return false;
            }
            if (accessor.BufferView >= bufferViews.size())
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "%s の bufferView 番号が範囲外", label);
                return false;
            }
            const auto& bufferView = bufferViews[accessor.BufferView];
            if (!bufferView.bNumbersValid)
            {
                NORVES_LOG_ERROR("GLTFAnalyzer",
                                 "%s の bufferView の buffer・byteOffset・byteLength・byteStride に、必須欄の欠落または 0 以上 UINT32_MAX 以下の整数でない値がある",
                                 label);
                return false;
            }
            if (bufferView.Buffer >= buffers.GetCount())
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "%s の buffer 番号が範囲外", label);
                return false;
            }

            const size_t componentCount = GetComponentCount(accessor.Type);
            const size_t outputComponentCount = attribute == OptionalVertexAttribute::TexCoord1 ? 2 : 4;
            const bool bFillAlpha = bColor && componentCount == 3;
            const bool bFloat = accessor.ComponentType == GLTF_FLOAT_COMPONENT && !accessor.bNormalized;
            const bool bUnorm = !bTangent && accessor.bNormalized &&
                (accessor.ComponentType == GLTF_UINT8_COMPONENT || accessor.ComponentType == GLTF_UINT16_COMPONENT);
            if ((componentCount != outputComponentCount && !bFillAlpha) || (!bFloat && !bUnorm))
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "%s の accessor の型が対応外", label);
                return false;
            }
            if (accessor.Count != vertexCount)
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "%s の accessor の個数が POSITION と一致しない", label);
                return false;
            }

            const size_t componentSize = GetComponentSize(accessor.ComponentType);
            const size_t elementSize = componentSize * componentCount;
            if (bufferView.bHasByteStride &&
                (bufferView.ByteStride < 4 || bufferView.ByteStride > 252 ||
                 bufferView.ByteStride % 4 != 0 || bufferView.ByteStride < elementSize))
            {
                NORVES_LOG_ERROR("GLTFAnalyzer",
                                 "%s の bufferView の byteStride が 4〜252 の 4 の倍数でないか、要素の大きさより小さい",
                                 label);
                return false;
            }
            if (accessor.ByteOffset % componentSize != 0 || accessor.ByteOffset % 4 != 0)
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "%s の accessor の byteOffset が部品の大きさと 4 の両方の倍数ではない", label);
                return false;
            }
            if ((bufferView.ByteOffset + accessor.ByteOffset) % componentSize != 0)
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "%s の bufferView と accessor の byteOffset の合計が部品の大きさの倍数ではない", label);
                return false;
            }

            const auto buffer = buffers.GetBytes(bufferView.Buffer);
            if (!ValidateAccessorBounds(accessor, bufferView, buffer,
                                        buffers.GetDeclaredByteLength(bufferView.Buffer), label, true))
            {
                return false;
            }

            const size_t stride = GetAccessorStride(accessor, bufferView);
            const uint8_t* pBase = buffer.data() + bufferView.ByteOffset + accessor.ByteOffset;
            outValues.resize(vertexCount * outputComponentCount);
            for (size_t vertexIndex = 0; vertexIndex < vertexCount; ++vertexIndex)
            {
                const uint8_t* pElement = pBase + vertexIndex * stride;
                float* pValues = outValues.data() + vertexIndex * outputComponentCount;
                for (size_t component = 0; component < componentCount; ++component)
                {
                    const uint8_t* pValue = pElement + component * componentSize;
                    if (bFloat)
                    {
                        pValues[component] = ReadFloatValue(pValue);
                    }
                    else if (accessor.ComponentType == GLTF_UINT8_COMPONENT)
                    {
                        pValues[component] = *pValue / 255.0f;
                    }
                    else
                    {
                        pValues[component] = ReadUInt16Value(pValue) / 65535.0f;
                    }
                }
                if (bFillAlpha)
                {
                    pValues[3] = 1.0f;
                }
            }
            return true;
        }

        bool ExtractMeshData(const VariableArray<AccessorInfo>& accessors,
                             const VariableArray<BufferViewInfo>& bufferViews,
                             const Gltf::BufferSet& buffers,
                             const PrimitiveInfo& primitiveInfo,
                             VariableArray<Rendering::Mesh3DVertex>& outVertices,
                             VariableArray<uint32_t>& outIndices)
        {
            if (primitiveInfo.PositionAccessor >= accessors.size() ||
                primitiveInfo.NormalAccessor >= accessors.size() ||
                primitiveInfo.TexCoordAccessor >= accessors.size() ||
                primitiveInfo.IndexAccessor >= accessors.size())
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "Accessor index is invalid");
                return false;
            }

            const AccessorInfo& positionAccessor = accessors[primitiveInfo.PositionAccessor];
            const AccessorInfo& normalAccessor = accessors[primitiveInfo.NormalAccessor];
            const AccessorInfo& texCoordAccessor = accessors[primitiveInfo.TexCoordAccessor];
            const AccessorInfo& indexAccessor = accessors[primitiveInfo.IndexAccessor];

            if (positionAccessor.BufferView >= bufferViews.size() ||
                normalAccessor.BufferView >= bufferViews.size() ||
                texCoordAccessor.BufferView >= bufferViews.size() ||
                indexAccessor.BufferView >= bufferViews.size())
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "bufferView index is invalid");
                return false;
            }

            const BufferViewInfo& positionBufferView = bufferViews[positionAccessor.BufferView];
            const BufferViewInfo& normalBufferView = bufferViews[normalAccessor.BufferView];
            const BufferViewInfo& texCoordBufferView = bufferViews[texCoordAccessor.BufferView];
            const BufferViewInfo& indexBufferView = bufferViews[indexAccessor.BufferView];

            if (positionBufferView.Buffer >= buffers.GetCount() ||
                normalBufferView.Buffer >= buffers.GetCount() ||
                texCoordBufferView.Buffer >= buffers.GetCount() ||
                indexBufferView.Buffer >= buffers.GetCount())
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "buffer index is invalid");
                return false;
            }
            const auto positionBuffer = buffers.GetBytes(positionBufferView.Buffer);
            const auto normalBuffer = buffers.GetBytes(normalBufferView.Buffer);
            const auto texCoordBuffer = buffers.GetBytes(texCoordBufferView.Buffer);
            const auto indexBuffer = buffers.GetBytes(indexBufferView.Buffer);

            if (positionAccessor.ComponentType != GLTF_FLOAT_COMPONENT || positionAccessor.Type != "VEC3" ||
                normalAccessor.ComponentType != GLTF_FLOAT_COMPONENT || normalAccessor.Type != "VEC3" ||
                texCoordAccessor.ComponentType != GLTF_FLOAT_COMPONENT || texCoordAccessor.Type != "VEC2" ||
                indexAccessor.Type != "SCALAR")
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "Unsupported accessor type");
                return false;
            }

            if (positionAccessor.Count != normalAccessor.Count || positionAccessor.Count != texCoordAccessor.Count)
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "Vertex attribute counts do not match");
                return false;
            }

            if (!ValidateAccessorBounds(positionAccessor, positionBufferView, positionBuffer,
                                        buffers.GetDeclaredByteLength(positionBufferView.Buffer), "POSITION") ||
                !ValidateAccessorBounds(normalAccessor, normalBufferView, normalBuffer,
                                        buffers.GetDeclaredByteLength(normalBufferView.Buffer), "NORMAL") ||
                !ValidateAccessorBounds(texCoordAccessor, texCoordBufferView, texCoordBuffer,
                                        buffers.GetDeclaredByteLength(texCoordBufferView.Buffer), "TEXCOORD_0") ||
                !ValidateAccessorBounds(indexAccessor, indexBufferView, indexBuffer,
                                        buffers.GetDeclaredByteLength(indexBufferView.Buffer), "indices"))
            {
                return false;
            }

            size_t positionStride = GetAccessorStride(positionAccessor, positionBufferView);
            size_t normalStride = GetAccessorStride(normalAccessor, normalBufferView);
            size_t texCoordStride = GetAccessorStride(texCoordAccessor, texCoordBufferView);
            size_t indexStride = GetAccessorStride(indexAccessor, indexBufferView);

            const uint8_t* pPositionBase = positionBuffer.data() + positionBufferView.ByteOffset + positionAccessor.ByteOffset;
            const uint8_t* pNormalBase = normalBuffer.data() + normalBufferView.ByteOffset + normalAccessor.ByteOffset;
            const uint8_t* pTexCoordBase = texCoordBuffer.data() + texCoordBufferView.ByteOffset + texCoordAccessor.ByteOffset;
            const uint8_t* pIndexBase = indexBuffer.data() + indexBufferView.ByteOffset + indexAccessor.ByteOffset;

            outVertices.resize(positionAccessor.Count);
            for (uint32_t vertexIndex = 0; vertexIndex < positionAccessor.Count; ++vertexIndex)
            {
                const uint8_t* pPosition = pPositionBase + static_cast<size_t>(vertexIndex) * positionStride;
                const uint8_t* pNormal = pNormalBase + static_cast<size_t>(vertexIndex) * normalStride;
                const uint8_t* pTexCoord = pTexCoordBase + static_cast<size_t>(vertexIndex) * texCoordStride;

                Rendering::Mesh3DVertex& vertex = outVertices[vertexIndex];
                vertex.Position[0] = ReadFloatValue(pPosition + sizeof(float) * 0);
                vertex.Position[1] = ReadFloatValue(pPosition + sizeof(float) * 1);
                vertex.Position[2] = ReadFloatValue(pPosition + sizeof(float) * 2);
                vertex.Normal[0] = ReadFloatValue(pNormal + sizeof(float) * 0);
                vertex.Normal[1] = ReadFloatValue(pNormal + sizeof(float) * 1);
                vertex.Normal[2] = ReadFloatValue(pNormal + sizeof(float) * 2);
                vertex.TexCoord[0] = ReadFloatValue(pTexCoord + sizeof(float) * 0);
                vertex.TexCoord[1] = ReadFloatValue(pTexCoord + sizeof(float) * 1);
            }

            outIndices.resize(indexAccessor.Count);
            if (indexAccessor.ComponentType == GLTF_UINT32_COMPONENT)
            {
                for (uint32_t index = 0; index < indexAccessor.Count; ++index)
                {
                    outIndices[index] = ReadUInt32Value(pIndexBase + static_cast<size_t>(index) * indexStride);
                }
            }
            else if (indexAccessor.ComponentType == GLTF_UINT16_COMPONENT)
            {
                for (uint32_t index = 0; index < indexAccessor.Count; ++index)
                {
                    outIndices[index] = static_cast<uint32_t>(
                        ReadUInt16Value(pIndexBase + static_cast<size_t>(index) * indexStride));
                }
            }
            else
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "Unsupported index component type: %u", indexAccessor.ComponentType);
                return false;
            }

            if (!Gltf::ValidateVertexIndices(outIndices, outVertices.size()))
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "Mesh index exceeds vertex count");
                return false;
            }

            // エンジンの時計回りfront-face規則に合わせる。
            for (uint32_t index = 0; index + 2 < outIndices.size(); index += 3)
            {
                std::swap(outIndices[index + 1], outIndices[index + 2]);
            }

            return true;
        }

        Rendering::BoundingSphere CalculateBoundingSphere(const VariableArray<Rendering::Mesh3DVertex>& vertices)
        {
            Rendering::BoundingBox bounds = Rendering::BoundingBox::CreateInvalid();
            for (const auto& vertex : vertices)
            {
                bounds.Expand(vertex.Position[0], vertex.Position[1], vertex.Position[2]);
            }

            Rendering::BoundingSphere sphere;
            sphere.CenterX = (bounds.MinX + bounds.MaxX) * 0.5f;
            sphere.CenterY = (bounds.MinY + bounds.MaxY) * 0.5f;
            sphere.CenterZ = (bounds.MinZ + bounds.MaxZ) * 0.5f;

            float radiusSquared = 0.0f;
            for (const auto& vertex : vertices)
            {
                float deltaX = vertex.Position[0] - sphere.CenterX;
                float deltaY = vertex.Position[1] - sphere.CenterY;
                float deltaZ = vertex.Position[2] - sphere.CenterZ;
                radiusSquared = std::max(radiusSquared, deltaX * deltaX + deltaY * deltaY + deltaZ * deltaZ);
            }

            sphere.Radius = std::sqrt(radiusSquared);
            return sphere;
        }

        bool BuildModelStaging(const String& gltfRequestPath,
                               const String& resolvedGltfPath,
                               ModelStagingData& outStaging,
                               const char* role,
                               uint32_t requestId,
                               const AssetImport::ImportSettingsFileOptions* importOptions = nullptr)
        {
            if (!CanReadGltfFile(resolvedGltfPath))
            {
                return false;
            }

            auto totalStartTime = LoadProfileNow();
            VariableArray<uint8_t> sourceBytes;
            if (!ModelStaging::ReadBinaryFile(resolvedGltfPath, sourceBytes, role, requestId, "gltf_source_read"))
            {
                return false;
            }
            Gltf::ContainerView container;
            const auto parsed = Gltf::ParseContainer(sourceBytes, container);
            if ((parsed != Gltf::ContainerParseResult::Success && parsed != Gltf::ContainerParseResult::NotGlb) ||
                container.Json.empty() ||
                std::find(container.Json.begin(), container.Json.end(), uint8_t{0}) != container.Json.end())
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "Invalid glTF/GLB container or JSON bytes");
                return false;
            }
            // JSONを厳密UTF8で解析し、BINはsourceBytesから借用する。
            JsonDocument document;
            String parseError;
            auto jsonParseStartTime = LoadProfileNow();
            if (!JsonDocument::TryParseUtf8(container.Json, document, &parseError))
            {
                NORVES_LOG_INFO("AssetLoadProfile",
                                "stage=gltf_json_parse role=%s request_id=%u path=\"%s\" json_bytes=%zu ms=%.3f success=0",
                                role,
                                static_cast<unsigned int>(requestId),
                                resolvedGltfPath.c_str(),
                                container.Json.size(),
                                LoadProfileElapsedMs(jsonParseStartTime));
                NORVES_LOG_ERROR("GLTFAnalyzer", "Failed to parse glTF JSON: %s", parseError.c_str());
                return false;
            }
            NORVES_LOG_INFO("AssetLoadProfile",
                            "stage=gltf_json_parse role=%s request_id=%u path=\"%s\" json_bytes=%zu ms=%.3f success=1",
                            role,
                            static_cast<unsigned int>(requestId),
                            resolvedGltfPath.c_str(),
                            container.Json.size(),
                            LoadProfileElapsedMs(jsonParseStartTime));

            JsonValue root = document.GetRoot();
            if (!root.IsObject())
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "glTF root is not an object");
                return false;
            }

            const auto extensionStatus = Gltf::CheckRequiredExtensions(root);
            if (extensionStatus != Gltf::RequiredExtensionsStatus::Success)
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "%s", Gltf::RequiredExtensionsError(extensionStatus));
                return false;
            }

            Gltf::BufferFileContext bufferContext{Gltf::MakeNativeSourcePath(resolvedGltfPath)};
            if (bufferContext.SourceFile.empty())
            {
                return false;
            }
            const String gltfDirectory = Platform::GetParentPath(resolvedGltfPath);

            VariableArray<AccessorInfo> accessors;
            VariableArray<BufferViewInfo> bufferViews;
            const auto metadataStart = LoadProfileNow();
            const bool bMetadataSuccess = ParseAccessors(root, accessors) && ParseBufferViews(root, bufferViews);
            NORVES_LOG_INFO("AssetLoadProfile",
                "stage=gltf_buffer_metadata_parse role=%s request_id=%u path=\"%s\" accessors=%zu buffer_views=%zu buffers=%zu ms=%.3f success=%d",
                role, static_cast<unsigned int>(requestId), resolvedGltfPath.c_str(), accessors.size(), bufferViews.size(),
                root.FindMember("buffers").GetArraySize(), LoadProfileElapsedMs(metadataStart), bMetadataSuccess ? 1 : 0);
            if (!bMetadataSuccess)
            {
                return false;
            }
            Gltf::BufferSet buffers;
            const auto bufferStart = LoadProfileNow();
            const auto bufferResult = Gltf::ResolveJsonBuffers(root, container,
                Gltf::ReadBufferFile, &bufferContext, buffers);
            const bool bBuffersSuccess = bufferResult.Result == Gltf::BufferResolveResult::Success;
            size_t bufferBytes = 0;
            for (size_t index = 0; index < buffers.GetCount(); ++index)
            {
                bufferBytes += buffers.GetSourceBytes(index).size();
            }
            NORVES_LOG_INFO("AssetLoadProfile",
                "stage=gltf_buffer_read_total role=%s request_id=%u path=\"%s\" buffers=%zu bytes=%zu ms=%.3f success=%d",
                role, static_cast<unsigned int>(requestId), resolvedGltfPath.c_str(), buffers.GetCount(),
                bufferBytes, LoadProfileElapsedMs(bufferStart), bBuffersSuccess ? 1 : 0);
            if (!bBuffersSuccess)
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "Failed to resolve glTF buffer: index=%zu result=%u",
                    bufferResult.BufferIndex, static_cast<unsigned int>(bufferResult.Result));
                return false;
            }

            PrimitiveInfo primitiveInfo;
            auto primitiveParseStartTime = LoadProfileNow();
            if (!ParsePrimitiveInfo(root, primitiveInfo))
            {
                NORVES_LOG_INFO("AssetLoadProfile",
                                "stage=gltf_primitive_parse role=%s request_id=%u path=\"%s\" ms=%.3f success=0",
                                role,
                                static_cast<unsigned int>(requestId),
                                resolvedGltfPath.c_str(),
                                LoadProfileElapsedMs(primitiveParseStartTime));
                return false;
            }
            NORVES_LOG_INFO("AssetLoadProfile",
                            "stage=gltf_primitive_parse role=%s request_id=%u path=\"%s\" mesh=\"%s\" material_index=%u ms=%.3f success=1",
                            role,
                            static_cast<unsigned int>(requestId),
                            resolvedGltfPath.c_str(),
                            primitiveInfo.MeshName.c_str(),
                            static_cast<unsigned int>(primitiveInfo.MaterialIndex),
                            LoadProfileElapsedMs(primitiveParseStartTime));

            VariableArray<Rendering::Mesh3DVertex> vertices;
            VariableArray<uint32_t> indices;
            auto meshExtractStartTime = LoadProfileNow();
            if (!ExtractMeshData(accessors, bufferViews, buffers, primitiveInfo, vertices, indices))
            {
                NORVES_LOG_INFO("AssetLoadProfile",
                                "stage=gltf_mesh_extract role=%s request_id=%u path=\"%s\" vertices=%zu indices=%zu ms=%.3f success=0",
                                role,
                                static_cast<unsigned int>(requestId),
                                resolvedGltfPath.c_str(),
                                vertices.size(),
                                indices.size(),
                                LoadProfileElapsedMs(meshExtractStartTime));
                return false;
            }
            NORVES_LOG_INFO("AssetLoadProfile",
                            "stage=gltf_mesh_extract role=%s request_id=%u path=\"%s\" vertices=%zu indices=%zu vertex_bytes=%zu index_bytes=%zu ms=%.3f success=1",
                            role,
                            static_cast<unsigned int>(requestId),
                            resolvedGltfPath.c_str(),
                            vertices.size(),
                            indices.size(),
                            vertices.size() * sizeof(Rendering::Mesh3DVertex),
                            indices.size() * sizeof(uint32_t),
                            LoadProfileElapsedMs(meshExtractStartTime));

            if (vertices.size() > std::numeric_limits<size_t>::max() / sizeof(Rendering::Mesh3DVertex))
            {
                return false;
            }
            const AssetImport::ImportVertexLayout layout{sizeof(Rendering::Mesh3DVertex),
                offsetof(Rendering::Mesh3DVertex, Position), offsetof(Rendering::Mesh3DVertex, Normal),
                offsetof(Rendering::Mesh3DVertex, TexCoord)};
            const auto nodeTransform = Gltf::ResolveMeshNodeTransform(root, 0);
            const auto nodeTransformResult = Gltf::BakeMeshNodeTransform(nodeTransform,
                {reinterpret_cast<uint8_t*>(vertices.data()), vertices.size() * sizeof(Rendering::Mesh3DVertex)},
                vertices.size(), layout, indices);
            if (nodeTransformResult != Gltf::NodeTransformResult::Success)
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "glTF node transform rejected: %s",
                    Gltf::NodeTransformResultName(nodeTransformResult));
                return false;
            }

            AssetImport::LoadedImportSettings loadedImport;
            const AssetImport::ImportSettingsFileOptions automaticImport;
            const auto settingsResult = AssetImport::LoadImportSettingsFile(bufferContext.SourceFile,
                importOptions != nullptr ? *importOptions : automaticImport, loadedImport);
            if (settingsResult.Result != AssetImport::SettingsFileResult::Success)
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "Import settings rejected: file=%u validation=%u",
                    static_cast<unsigned int>(settingsResult.Result), static_cast<unsigned int>(settingsResult.Validation));
                return false;
            }
            String sidecarPath;
            (void)Gltf::NativeSourcePathToUtf8(loadedImport.Path, sidecarPath);
            std::replace(sidecarPath.begin(), sidecarPath.end(), '\\', '/');
            uint64_t settingsHash = 0;
            if (loadedImport.bPresent)
            {
                if (loadedImport.Settings.Repair.bRequested)
                {
                    NORVES_LOG_WARNING("GLTFAnalyzer", "IMPORT_SETTINGS_COOK_ONLY section=%s path=%s",
                        "repair", sidecarPath.c_str());
                }
                if (loadedImport.Settings.Lod.bRequested)
                {
                    NORVES_LOG_WARNING("GLTFAnalyzer", "IMPORT_SETTINGS_COOK_ONLY section=%s path=%s",
                        "lod", sidecarPath.c_str());
                }
                if (loadedImport.Settings.Collision.Mode != AssetImport::CollisionImportMode::None)
                {
                    NORVES_LOG_WARNING("GLTFAnalyzer", "IMPORT_SETTINGS_COOK_ONLY section=%s path=%s",
                        "collision", sidecarPath.c_str());
                }
                const auto transformed = AssetImport::ApplyImportTransform(
                    {reinterpret_cast<uint8_t*>(vertices.data()), vertices.size() * sizeof(Rendering::Mesh3DVertex)},
                    vertices.size(), layout, indices, loadedImport.Settings);
                if (transformed.Result != AssetImport::TransformResult::Success)
                {
                    NORVES_LOG_ERROR("GLTFAnalyzer", "Import transform rejected: status=%u",
                        static_cast<unsigned int>(transformed.Result));
                    return false;
                }
                settingsHash = AssetImport::AppendImportSettingsHash(
                    Asset::AssetPackageFormatV1::Fnv1a64OffsetBasis, true, loadedImport.Settings).Value;
            }
            NORVES_LOG_INFO("AssetLoadProfile",
                "stage=gltf_import_settings role=%s request_id=%u sidecar=\"%s\" present=%d settings_hash=%llu",
                role, static_cast<unsigned int>(requestId), sidecarPath.c_str(),
                loadedImport.bPresent ? 1 : 0, static_cast<unsigned long long>(settingsHash));

            VariableArray<float> tangents;
            VariableArray<float> colors;
            VariableArray<float> texCoords1;
            if ((primitiveInfo.bHasTangent &&
                 !ReadOptionalVertexAttribute(accessors, bufferViews, buffers, primitiveInfo.TangentAccessor,
                                              OptionalVertexAttribute::Tangent, vertices.size(), tangents)) ||
                (primitiveInfo.bHasColor0 &&
                 !ReadOptionalVertexAttribute(accessors, bufferViews, buffers, primitiveInfo.Color0Accessor,
                                              OptionalVertexAttribute::Color0, vertices.size(), colors)) ||
                (primitiveInfo.bHasTexCoord1 &&
                 !ReadOptionalVertexAttribute(accessors, bufferViews, buffers, primitiveInfo.TexCoord1Accessor,
                                              OptionalVertexAttribute::TexCoord1, vertices.size(), texCoords1)))
            {
                return false;
            }

            const JsonValue materials = root.FindMember("materials");
            AssetImport::VertexExtraInput extraInput;
            extraInput.VertexCount = vertices.size();
            extraInput.Tangents = tangents;
            extraInput.Colors = colors;
            extraInput.TexCoords1 = texCoords1;
            extraInput.VertexBytes = {reinterpret_cast<const uint8_t*>(vertices.data()),
                vertices.size() * sizeof(Rendering::Mesh3DVertex)};
            extraInput.Layout = layout;
            extraInput.Indices = indices;
            extraInput.bMaterialHasNormalTexture = primitiveInfo.bHasMaterial && materials.IsArray() &&
                primitiveInfo.MaterialIndex < materials.GetArraySize() &&
                materials.GetArrayElement(primitiveInfo.MaterialIndex).FindMember("normalTexture").IsObject();
            extraInput.Import = loadedImport.bPresent ? &loadedImport.Settings : nullptr;
            if (!nodeTransform.bIdentity)
            {
                extraInput.NodeMatrix = {nodeTransform.Matrix, 16};
                extraInput.NodeDeterminant = nodeTransform.Determinant;
            }

            VariableArray<Rendering::MeshVertexExtra> extras;
            AnsiString extraError;
            if (!AssetImport::BuildMeshVertexExtras(extraInput, extras, extraError))
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "拡張の頂点の属性を拒否: %s", extraError.c_str());
                return false;
            }

            VariableArray<Rendering::MegaGeometry::MeshCluster> clusters;
            VariableArray<uint32_t> clusterizedIndices;
            auto clusterizeStartTime = LoadProfileNow();
            Rendering::MegaGeometry::MeshClusterizer::Clusterize(
                vertices.data(),
                static_cast<uint32_t>(vertices.size()),
                sizeof(Rendering::Mesh3DVertex),
                indices.data(),
                static_cast<uint32_t>(indices.size()),
                clusters,
                clusterizedIndices);

            if (clusters.empty() || clusterizedIndices.empty())
            {
                NORVES_LOG_INFO("AssetLoadProfile",
                                "stage=gltf_clusterize role=%s request_id=%u path=\"%s\" clusters=%zu clusterized_indices=%zu ms=%.3f success=0",
                                role,
                                static_cast<unsigned int>(requestId),
                                resolvedGltfPath.c_str(),
                                clusters.size(),
                                clusterizedIndices.size(),
                                LoadProfileElapsedMs(clusterizeStartTime));
                NORVES_LOG_ERROR("GLTFAnalyzer", "MeshClusterizer returned an empty result");
                return false;
            }
            NORVES_LOG_INFO("AssetLoadProfile",
                            "stage=gltf_clusterize role=%s request_id=%u path=\"%s\" clusters=%zu clusterized_indices=%zu cluster_bytes=%zu index_bytes=%zu ms=%.3f success=1",
                            role,
                            static_cast<unsigned int>(requestId),
                            resolvedGltfPath.c_str(),
                            clusters.size(),
                            clusterizedIndices.size(),
                            clusters.size() * sizeof(Rendering::MegaGeometry::MeshCluster),
                            clusterizedIndices.size() * sizeof(uint32_t),
                            LoadProfileElapsedMs(clusterizeStartTime));

            const auto finiteBounds = [](const Rendering::BoundingSphere& bounds)
            {
                return std::isfinite(bounds.CenterX) && std::isfinite(bounds.CenterY) &&
                    std::isfinite(bounds.CenterZ) && std::isfinite(bounds.Radius) && bounds.Radius >= 0.0f;
            };
            const auto totalBounds = CalculateBoundingSphere(vertices);
            if (loadedImport.bPresent)
            {
                if (!finiteBounds(totalBounds))
                {
                    NORVES_LOG_ERROR("GLTFAnalyzer", "Imported model bounds are not representable");
                    return false;
                }
                for (const auto& cluster : clusters)
                {
                    if (!finiteBounds(cluster.Bounds) || !std::isfinite(cluster.ConeAxisX) ||
                        !std::isfinite(cluster.ConeAxisY) || !std::isfinite(cluster.ConeAxisZ) ||
                        !std::isfinite(cluster.ConeCutoff) || !std::isfinite(cluster.LODError))
                    {
                        NORVES_LOG_ERROR("GLTFAnalyzer", "Imported cluster data is not representable");
                        return false;
                    }
                }
            }

            String debugName = primitiveInfo.MeshName;
            if (debugName.empty())
            {
                (void)Gltf::NativeSourcePathToUtf8(bufferContext.SourceFile.stem(), debugName);
            }

            MaterialTextureInfo materialInfo;
            MaterialImageSources materialImages;
            auto materialTextureParseStartTime = LoadProfileNow();
            bool bMaterialTextureParseSuccess = ParseMaterialTextures(
                root,
                gltfRequestPath,
                gltfDirectory,
                primitiveInfo.MaterialIndex, buffers,
                materialInfo, materialImages);
            NORVES_LOG_INFO("AssetLoadProfile",
                            "stage=gltf_material_texture_parse role=%s request_id=%u path=\"%s\" albedo=%d normal=%d arm=%d ms=%.3f success=%d",
                            role,
                            static_cast<unsigned int>(requestId),
                            resolvedGltfPath.c_str(),
                            (materialInfo.Albedo.HasReference() || materialImages.Albedo.GetKind() != Gltf::ImageSourceKind::Unknown) ? 1 : 0,
                            (materialInfo.Normal.HasReference() || materialImages.Normal.GetKind() != Gltf::ImageSourceKind::Unknown) ? 1 : 0,
                            (materialInfo.Arm.HasReference() || materialImages.Arm.GetKind() != Gltf::ImageSourceKind::Unknown) ? 1 : 0,
                            LoadProfileElapsedMs(materialTextureParseStartTime),
                            bMaterialTextureParseSuccess ? 1 : 0);

            if (!bMaterialTextureParseSuccess)
            {
                NORVES_LOG_ERROR("GLTFAnalyzer", "Invalid material image source");
                return false;
            }

            outStaging.Vertices = std::move(vertices);
            outStaging.VertexExtras = std::move(extras);
            outStaging.ClusterizedIndices = std::move(clusterizedIndices);
            outStaging.Clusters = std::move(clusters);
            outStaging.TotalBounds = totalBounds;
            outStaging.DebugName = debugName;
            outStaging.ResolvedPath = resolvedGltfPath;
            outStaging.TextureReferences = materialInfo;

            auto textureStagingStartTime = LoadProfileNow();
            bool bAlbedoStagingSuccess = StageMaterialImage(
                materialImages.Albedo, buffers, materialInfo.Albedo,
                debugName + "_Albedo",
                outStaging.AlbedoTexture,
                role,
                requestId);
            bool bNormalStagingSuccess = StageMaterialImage(
                materialImages.Normal, buffers, materialInfo.Normal,
                debugName + "_Normal",
                outStaging.NormalTexture,
                role,
                requestId);
            const bool bEmbeddedArm = materialImages.Arm.GetKind() == Gltf::ImageSourceKind::DataUri ||
                materialImages.Arm.GetKind() == Gltf::ImageSourceKind::BufferView;
            const bool bArmStagingSuccess = bEmbeddedArm
                ? StageArmTextureBytes(materialImages.Arm.GetBytes(buffers), debugName,
                    outStaging.AOTexture, outStaging.RoughnessTexture, outStaging.MetallicTexture, role, requestId)
                : StageArmTextures(materialInfo.Arm, debugName,
                    outStaging.AOTexture, outStaging.RoughnessTexture, outStaging.MetallicTexture, role, requestId);
            bool bTextureStagingSuccess =
                bAlbedoStagingSuccess &&
                bNormalStagingSuccess &&
                bArmStagingSuccess;
            NORVES_LOG_INFO("AssetLoadProfile",
                            "stage=gltf_texture_staging role=%s request_id=%u path=\"%s\" textures=%u prepared_textures=%u loose_texture_bytes=%zu ms=%.3f success=%d",
                            role,
                            static_cast<unsigned int>(requestId),
                            resolvedGltfPath.c_str(),
                            static_cast<unsigned int>(GetStagedTextureCount(outStaging)),
                            static_cast<unsigned int>(GetStagedPreparedTextureCount(outStaging)),
                            GetStagedLooseTextureBytes(outStaging),
                            LoadProfileElapsedMs(textureStagingStartTime),
                            bTextureStagingSuccess ? 1 : 0);
            if (!bTextureStagingSuccess)
            {
                return false;
            }

            size_t vertexBytes = outStaging.Vertices.size() * sizeof(Rendering::Mesh3DVertex);
            size_t indexBytes = outStaging.ClusterizedIndices.size() * sizeof(uint32_t);
            size_t clusterBytes = outStaging.Clusters.size() * sizeof(Rendering::MegaGeometry::MeshCluster);
            NORVES_LOG_INFO("AssetLoadProfile",
                            "stage=gltf_staging_total role=%s request_id=%u path=\"%s\" debug_name=\"%s\" vertices=%zu indices=%zu clusters=%zu vertex_bytes=%zu index_bytes=%zu cluster_bytes=%zu loose_texture_bytes=%zu prepared_textures=%u cpu_staging_bytes=%zu ms=%.3f success=1",
                            role,
                            static_cast<unsigned int>(requestId),
                            resolvedGltfPath.c_str(),
                            outStaging.DebugName.c_str(),
                            outStaging.Vertices.size(),
                            outStaging.ClusterizedIndices.size(),
                            outStaging.Clusters.size(),
                            vertexBytes,
                            indexBytes,
                            clusterBytes,
                            GetStagedLooseTextureBytes(outStaging),
                            static_cast<unsigned int>(GetStagedPreparedTextureCount(outStaging)),
                            vertexBytes + indexBytes + clusterBytes + GetStagedLooseTextureBytes(outStaging),
                            LoadProfileElapsedMs(totalStartTime));
            return true;
        }
    } // anonymous namespace

    bool ModelStaging::BuildModelStagingFromLooseGltf(const String& requestPath,
                                                    const String& resolvedPath,
                                                    ModelStagingData& outStaging,
                                                    const char* role,
                                                    uint32_t requestId,
                                                    const AssetImport::ImportSettingsFileOptions* importOptions)
    {
        ModelStagingData candidate;
        if (!BuildModelStaging(requestPath, resolvedPath, candidate, role, requestId, importOptions))
        {
            return false;
        }
        outStaging = std::move(candidate);
        return true;
    }

    Skeletal::SkeletalGltfDecodeResult GLTFAnalyzer::AnalyzeSkeletal(const String& gltfPath,
        const Skeletal::SkeletalGltfDecodeOptions* decodeOptions)
    {
        const String resolvedPath = ResolveAssetPath(gltfPath);
        Container::VariableArray<uint8_t> sourceBytes;
        if (!CanReadGltfFile(resolvedPath) ||
            !ModelStaging::ReadBinaryFile(resolvedPath, sourceBytes, "skeletal", 0, "gltf_skeletal_source_read"))
        {
            Skeletal::SkeletalGltfDecodeResult result;
            result.Status = Skeletal::SkeletalGltfDecodeStatus::FileReadFailed;
            return result;
        }
        return Skeletal::DecodeSkeletalGltf({sourceBytes.data(), sourceBytes.size()}, resolvedPath, nullptr, nullptr, decodeOptions);
    }

    Rendering::ModelHandle GLTFAnalyzer::LoadModel(const String& gltfPath,
                                                   Rendering::ModelLoadResourceContext resources)
    {
        const bool bUseMaterialVirtualTexture = resources.Textures.IsMaterialVirtualTextureEnabled();
        ModelStagingData staging;
        String resolvedGltfPath = ResolveAssetPath(gltfPath);
        if (!BuildModelStaging(gltfPath, resolvedGltfPath, staging, "caller", 0))
        {
            return Rendering::ModelHandle::Invalid();
        }

        return FinalizeModelStaging(staging, resources, "caller", 0, bUseMaterialVirtualTexture);
    }

    uint32_t GLTFAnalyzer::LoadModelAsync(const String& gltfPath,
                                          Rendering::ModelLoadResourceContext resources,
                                          Delegate<void, Rendering::ModelHandle> callback)
    {
        CookedModelLoadPlan plan;
        if (UseCookedModelsOnly())
        {
            plan.AssetSystem = resources.MegaGeometry.GetModelAssetSystem();
            if (!plan.AssetSystem)
            {
                NORVES_LOG_ERROR("GLTFAnalyzer",
                                 "クック済みモデルを読み込めません。マニフェストの設定と読み込みの受付状態を確認してください。%s",
                                 gltfPath.c_str());
                return 0;
            }

            const auto path = Asset::AssetPath::Normalize(AnsiStringView(gltfPath.data(), gltfPath.size()));
            if (!path.IsValid() || path.IsAbsolute() || !path.HasLogicalPath())
            {
                NORVES_LOG_ERROR("GLTFAnalyzer",
                                 "クック済みモデルの論理パスが不正です。絶対パスは指定できません。%s",
                                 gltfPath.c_str());
                return 0;
            }
            plan.NormalizedLogicalPath = path.GetLogicalPath();
        }

        plan.bUseMaterialVirtualTexture = resources.Textures.IsMaterialVirtualTextureEnabled();
        AsyncModelLoadKey key{plan.AssetSystem ? plan.NormalizedLogicalPath : ResolveAssetPath(gltfPath),
                              plan.bUseMaterialVirtualTexture, plan.AssetSystem.get()};
        {
            Thread::ScopedLock lock(g_AsyncModelLoadMutex);
            if (!g_bAsyncModelLoadAdmissionOpen)
            {
                return 0;
            }
            auto pendingIt = g_PendingModelLoadsByKey.find(key);
            if (pendingIt != g_PendingModelLoadsByKey.end() && pendingIt->second)
            {
                if (callback.IsBound())
                {
                    pendingIt->second->Callbacks.push_back(std::move(callback));
                }
                return pendingIt->second->RequestId;
            }
        }

        auto request = MakeShared<AsyncModelLoadRequest>(std::move(key));
        request->RequestId = g_NextAsyncModelLoadRequestId.FetchAdd(1, std::memory_order_relaxed);
        plan.RequestPath = gltfPath;
        request->Plan = std::move(plan);
        if (callback.IsBound())
        {
            request->Callbacks.push_back(std::move(callback));
        }

        // 要求がタスクを所有するので、タスクからは弱参照で要求を取得する。
        TWeakPtr<AsyncModelLoadRequest> weakRequest = request;
        request->Task = Thread::Task::Create([weakRequest]()
        {
            auto pending = weakRequest.lock();
            if (!pending)
            {
                return;
            }
            if (pending->Plan.AssetSystem)
            {
                pending->Result.bSuccess = LoadCookedModelForWorker(
                    pending->Plan, pending->RequestId, pending->Result);
                return;
            }
            pending->Result.bSuccess = BuildModelStaging(
                pending->Plan.RequestPath,
                pending->m_Key.m_ResolvedPath,
                pending->Result.Staging,
                "worker",
                pending->RequestId);
        }, Thread::TaskPriority::NORMAL);

        {
            Thread::ScopedLock lock(g_AsyncModelLoadMutex);
            if (!g_bAsyncModelLoadAdmissionOpen)
            {
                return 0;
            }
            auto pendingIt = g_PendingModelLoadsByKey.find(request->m_Key);
            if (pendingIt != g_PendingModelLoadsByKey.end() && pendingIt->second)
            {
                for (auto& pendingCallback : request->Callbacks)
                {
                    if (pendingCallback.IsBound())
                    {
                        pendingIt->second->Callbacks.push_back(std::move(pendingCallback));
                    }
                }
                return pendingIt->second->RequestId;
            }
            g_PendingModelLoads.push_back(request);
            g_PendingModelLoadsByKey[request->m_Key] = request;
            if (!Thread::JobSystem::Get().SubmitTask(request->Task))
            {
                request->Cancelled.Store(true, std::memory_order_release);
                request->Callbacks.clear();
                auto pendingRequest = std::find(
                    g_PendingModelLoads.begin(), g_PendingModelLoads.end(), request);
                if (pendingRequest != g_PendingModelLoads.end())
                {
                    g_PendingModelLoads.erase(pendingRequest);
                }
                RemovePendingModelLoadKeyLocked(request);
                return 0;
            }
        }
        NORVES_LOG_INFO("GLTFAnalyzer", "モデルの非同期読み込みを開始しました。%s (RequestId=%u)",
                        request->m_Key.m_ResolvedPath.c_str(),
                        static_cast<unsigned int>(request->RequestId));
        return request->RequestId;
    }

    uint32_t GLTFAnalyzer::FlushCompletedModelLoads(Rendering::ModelLoadResourceContext resources,
                                                    uint32_t maxLoadsPerFrame)
    {
        auto flushStartTime = LoadProfileNow();
        VariableArray<TSharedPtr<AsyncModelLoadRequest>> completedRequests;
        double detachMs = 0.0;

        {
            auto detachStartTime = LoadProfileNow();
            Thread::ScopedLock lock(g_AsyncModelLoadMutex);
            for (auto it = g_PendingModelLoads.begin(); it != g_PendingModelLoads.end();)
            {
                auto& request = *it;
                if (!request || !request->Task ||
                    (!request->Task->IsCompleted() && !request->Task->IsCanceled()))
                {
                    ++it;
                    continue;
                }

                RemovePendingModelLoadKeyLocked(request);
                completedRequests.push_back(request);
                it = g_PendingModelLoads.erase(it);

                if (maxLoadsPerFrame > 0 &&
                    completedRequests.size() >= static_cast<size_t>(maxLoadsPerFrame))
                {
                    break;
                }
            }
            detachMs = LoadProfileElapsedMs(detachStartTime);
        }

        uint32_t processedCount = 0;
        uint32_t successCount = 0;
        uint32_t failedCount = 0;
        for (const auto& request : completedRequests)
        {
            Rendering::ModelHandle modelHandle = Rendering::ModelHandle::Invalid();
            if (request->Cancelled.Load(std::memory_order_acquire))
            {
                // 取り消した要求では GPU 資源の作成とコールバックを省き、要求とともに CPU 側のデータを解放する。
                ++processedCount;
                NORVES_LOG_INFO("GLTFAnalyzer",
                                "取り消したモデルの完了処理を省略しました。%s (RequestId=%u)",
                                request->m_Key.m_ResolvedPath.c_str(),
                                static_cast<unsigned int>(request->RequestId));
                continue;
            }
            if (request->Result.bSuccess)
            {
                if (Engine::GEngine)
                {
                    Engine::GEngine->NoteGpuUploadAsset(request->m_Key.m_ResolvedPath.c_str());
                }
                modelHandle = FinalizeModelStaging(
                    request->Result.Staging,
                    resources,
                    "main_render",
                    request->RequestId,
                    request->m_Key.m_bUseMaterialVirtualTexture);
                if (modelHandle.IsValid())
                {
                    ++successCount;
                }
                else
                {
                    ++failedCount;
                }
            }
            else
            {
                ++failedCount;
                NORVES_LOG_ERROR("GLTFAnalyzer", "モデルのデータを準備できませんでした。%s",
                                 request->m_Key.m_ResolvedPath.c_str());
            }

            for (const auto& callback : request->Callbacks)
            {
                if (callback.IsBound())
                {
                    CallbackContextGuard callbackContext;
                    callback(modelHandle);
                }
            }
            ++processedCount;
        }

        if (processedCount > 0)
        {
            NORVES_LOG_INFO("AssetLoadProfile",
                            "stage=gltf_model_flush role=main_render processed=%u success=%u failed=%u max_loads_per_frame=%u detach_ms=%.3f flush_ms=%.3f",
                            static_cast<unsigned int>(processedCount),
                            static_cast<unsigned int>(successCount),
                            static_cast<unsigned int>(failedCount),
                            static_cast<unsigned int>(maxLoadsPerFrame),
                            detachMs,
                            LoadProfileElapsedMs(flushStartTime));
        }

        return processedCount;
    }

    void GLTFAnalyzer::CancelPendingModelLoadsAndWait()
    {
        VariableArray<TSharedPtr<AsyncModelLoadRequest>> pendingRequests;
        {
            Thread::ScopedLock lock(g_AsyncModelLoadMutex);
            pendingRequests = std::move(g_PendingModelLoads);
            g_PendingModelLoads.clear();
            g_PendingModelLoadsByKey.clear();
            for (const auto& request : pendingRequests)
            {
                if (request)
                {
                    request->Callbacks.clear();
                }
            }
        }

        for (const auto& request : pendingRequests)
        {
            if (request && request->Task)
            {
                request->Task->Cancel();
                request->Task->Wait();
            }
        }

        if (!pendingRequests.empty())
        {
            NORVES_LOG_INFO("GLTFAnalyzer",
                            "保留中のモデルの非同期読み込みを %zu 件取り消しました。",
                            pendingRequests.size());
        }
    }

    void GLTFAnalyzer::CancelModelLoad(uint32_t requestId)
    {
        if (requestId == 0)
        {
            return;
        }

        Thread::ScopedLock lock(g_AsyncModelLoadMutex);
        for (const auto& request : g_PendingModelLoads)
        {
            if (request && request->RequestId == requestId)
            {
                // 完了時にワーカーの結果を破棄できるよう、要求は一覧に残す。
                request->Cancelled.Store(true, std::memory_order_release);
                request->Callbacks.clear();

                // 同じパスと方式で新たな要求を受け付ける。
                RemovePendingModelLoadKeyLocked(request);
                NORVES_LOG_INFO("GLTFAnalyzer",
                                "モデルの非同期読み込みを取り消しました。%s (RequestId=%u)",
                                request->m_Key.m_ResolvedPath.c_str(),
                                static_cast<unsigned int>(requestId));
                return;
            }
        }
        // 処理済みの要求や未知の要求番号は無視する。
    }

    uint32_t GLTFAnalyzer::GetPendingAsyncModelLoadCount()
    {
        Thread::ScopedLock lock(g_AsyncModelLoadMutex);
        return static_cast<uint32_t>(g_PendingModelLoads.size());
    }

    void GLTFAnalyzer::CloseAsyncAssetLoadAdmissionAndWait()
    {
        assert(GAsyncModelLoadCallbackDepth == 0);

        VariableArray<TSharedPtr<AsyncModelLoadRequest>> pendingRequests;
        {
            Thread::ScopedLock lock(g_AsyncModelLoadMutex);
            g_bAsyncModelLoadAdmissionOpen = false;
            pendingRequests = std::move(g_PendingModelLoads);
            g_PendingModelLoads.clear();
            g_PendingModelLoadsByKey.clear();
            for (const auto& request : pendingRequests)
            {
                if (request)
                {
                    request->Cancelled.Store(true, std::memory_order_release);
                    request->Callbacks.clear();
                }
            }
        }

        for (const auto& request : pendingRequests)
        {
            if (request && request->Task)
            {
                request->Task->Cancel();
                request->Task->Wait();
            }
        }
    }

    void GLTFAnalyzer::ReopenAsyncAssetLoadAdmission()
    {
        Thread::ScopedLock lock(g_AsyncModelLoadMutex);
        if (g_PendingModelLoads.empty())
        {
            g_bAsyncModelLoadAdmissionOpen = true;
        }
    }

} // namespace NorvesLib::Core::ResourceIO
