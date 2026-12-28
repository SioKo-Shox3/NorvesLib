#include "CookOutputPackage.h"
#include "AudioMeasure.h"
#include "CookRigPayload.h"
#include "CookReferenceValues.h"
#include "VorbisImporter.h"
#include "VideoFrameHashes.h"
#include "Asset/CookedAudioFormat.h"
#include "Asset/CookedCollisionFormat.h"
#include "Asset/CookedFurMaterialFormat.h"
#include "Asset/CookedMeshFormat.h"
#include "Asset/CookedSkeletalFormat.h"
#include "Asset/CookedTextureFormat.h"
#include "Asset/CookedVideoFormat.h"
#include "FileStream/Package.h"
#include <algorithm>
#include <cstring>
#include <exception>
namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using namespace Core::Asset;
        using Core::Container::AnsiString;
        using Core::Container::AnsiStringView;
        bool Equal(AnsiStringView a, const char* b)
        {
            return a.size() == std::strlen(b) && (a.empty() || std::memcmp(a.data(), b, a.size()) == 0);
        }
        bool Fail(AnsiString& error, const char* code)
        {
            error = "cook_output_package: ";
            error.append(code);
            return false;
        }
        template <bool bSkinned, typename Vertex>
        void AnalyzeVertices(const Core::Container::VariableArray<Vertex>& vertices,
                             const Core::Container::VariableArray<uint32_t>& indices, CookModelAnomalies& out)
        {
            Core::Container::VariableArray<float> positions, normals, texCoords, weights;
            Core::Container::VariableArray<uint32_t> joints;
            positions.reserve(vertices.size() * 3);
            normals.reserve(vertices.size() * 3);
            texCoords.reserve(vertices.size() * 2);
            if constexpr (bSkinned)
            {
                joints.reserve(vertices.size() * 4);
                weights.reserve(vertices.size() * 4);
            }
            for (const auto& vertex : vertices)
            {
                positions.insert(positions.end(), {vertex.Position.X, vertex.Position.Y, vertex.Position.Z});
                normals.insert(normals.end(), {vertex.Normal.X, vertex.Normal.Y, vertex.Normal.Z});
                texCoords.insert(texCoords.end(), {vertex.TexCoord.U, vertex.TexCoord.V});
                if constexpr (bSkinned)
                {
                    for (size_t i = 0; i < 4; ++i)
                    {
                        joints.push_back(vertex.JointIndices[i]);
                        weights.push_back(vertex.JointWeights[i]);
                    }
                }
            }
            const ModelAnalysisInput input{positions, normals, texCoords, indices, joints, weights,
                                           bSkinned ? 4u : 0u};
            AnsiString analysisError;
            // 異常の集計不能は package の検証結果を変えない。
            out.bAnalyzed = AnalyzeModelGeometry(input, out.Geometry, analysisError);
        }
        void AppendTextures(const Core::Skeletal::SkinMeshV1Data& mesh, CookModelAnomalies& out)
        {
            for (const auto& material : mesh.Materials)
            {
                for (const auto& texture : material.Textures)
                {
                    if (!texture.empty())
                    {
                        out.ReferencedTextures.push_back(texture);
                    }
                }
            }
        }
        void AppendTextures(const CookedMeshData& mesh, CookModelAnomalies& out)
        {
            for (const auto& material : mesh.Materials)
            {
                const CookedMeshStringRef refs[] = {material.AlbedoTexture, material.NormalTexture,
                                                    material.ArmTexture, material.EmissiveTexture};
                for (const auto& ref : refs)
                {
                    if (ref.StringLength != 0)
                    {
                        out.ReferencedTextures.push_back(AnsiString(mesh.GetString(ref)));
                    }
                }
            }
        }
        template <typename Mesh>
        void CollectTextures(const Mesh& mesh, CookModelAnomalies& out)
        {
            auto& textures = out.ReferencedTextures;
            try
            {
                AppendTextures(mesh, out);
                std::sort(textures.begin(), textures.end());
                textures.erase(std::unique(textures.begin(), textures.end()), textures.end());
                out.bTextureReferencesKnown = true;
            }
            catch (...)
            {
                // 材質の集計に失敗しても、パッケージの検証結果と頂点の解析結果は保持する。
                textures.clear();
                out.bTextureReferencesKnown = false;
            }
        }
        bool Profile(const AssetCookedReference& row, const AssetBlob& payload, const FileStream::Package& package,
                     CookAssetMetrics& metrics, AnsiString& error)
        {
            const auto format = AnsiStringView(row.Format);
            if (row.bHasRigSplitMetadata)
            {
                AssetRigSplitMetadata actual;
                const AssetKind kinds[] = {AssetKind::Unknown, AssetKind::Skeleton, AssetKind::Model,
                                           AssetKind::Animation};
                const AssetPackageFourCC types[] = {0, MakeAssetPackageFourCC('S', 'k', 'e', '1'),
                                                    MakeAssetPackageFourCC('S', 'k', 'm', '1'),
                                                    MakeAssetPackageFourCC('A', 'n', 'm', '1')};
                if (!Detail::InspectCookedRigPayload(format, {payload.GetData(), payload.GetSize()},
                                                     row.RigSplitMetadata.Profile, actual, error) ||
                    actual.Role < 1 || actual.Role > 3 || row.Kind != kinds[actual.Role] ||
                    row.EntryType != types[actual.Role] ||
                    !Detail::CookReferenceValues::SameRigMetadata(row.RigSplitMetadata, actual))
                {
                    return Fail(error, "rig_metadata_mismatch");
                }
                metrics.Joints = actual.JointCount;
                metrics.Triangles = actual.IndexCount / 3;
                if (actual.Role == 2)
                {
                    namespace S = Core::Skeletal;
                    S::SkinMeshV1 mesh;
                    S::RigV1Report parseReport;
                    const auto limits = Detail::RigLimitsForProfile(actual.Profile);
                    if (S::ParseSkinMeshV1({payload.GetData(), payload.GetSize()}, mesh, parseReport, limits,
                                          S::RigImportProfile(actual.Profile)))
                    {
                        const auto& data = *mesh.GetData();
                        AnalyzeVertices<true>(data.Vertices, data.Indices, metrics.Anomalies);
                        CollectTextures(data, metrics.Anomalies);
                    }
                }
                return true;
            }
            if (row.Kind == AssetKind::Raw)
            {
                // rawは任意の有効FourCCを保持する。型名だけで他kindのparserへ送らない。
                const auto text = FormatAssetPackageFourCCText(row.EntryType);
                AssetPackageFourCC parsed = 0;
                return (Equal(format, "raw.v0") && TryParseAssetPackageFourCCText(text, parsed) &&
                        parsed == row.EntryType) ||
                       Fail(error, "raw_profile_mismatch");
            }
            if (row.Kind == AssetKind::Texture)
            {
                CookedTexturePixelFormat pixel = CookedTexturePixelFormat::RGBA8UNorm;
                CookedTextureColorSpace color = CookedTextureColorSpace::Linear;
                if (Equal(format, "nvtex.v0.rgba8.srgb"))
                {
                    color = CookedTextureColorSpace::SRGB;
                }
                else if (Equal(format, "nvtex.v0.rgba8.linear"))
                {
                }
                else if (Equal(format, "nvtex.v0.rg8.linear"))
                {
                    pixel = CookedTexturePixelFormat::RG8UNorm;
                }
                else if (Equal(format, "nvtex.v0.r8.linear"))
                {
                    pixel = CookedTexturePixelFormat::R8UNorm;
                }
                else if (Equal(format, "nvtex.v0.2.bc7.srgb"))
                {
                    pixel = CookedTexturePixelFormat::BC7;
                    color = CookedTextureColorSpace::SRGB;
                }
                else if (Equal(format, "nvtex.v0.2.bc5.linear"))
                {
                    pixel = CookedTexturePixelFormat::BC5;
                }
                else if (Equal(format, "nvtex.v0.2.bc7.linear"))
                {
                    pixel = CookedTexturePixelFormat::BC7;
                }
                else if (Equal(format, "nvtex.v0.2.bc4.linear"))
                {
                    pixel = CookedTexturePixelFormat::BC4;
                }
                else if (Equal(format, "nvtex.v0.2.r16.linear"))
                {
                    pixel = CookedTexturePixelFormat::R16UNorm;
                }
                else
                {
                    return Fail(error, "texture_format_unsupported");
                }
                if (row.EntryType != MakeAssetPackageFourCC('T', 'e', 'x', '0'))
                {
                    return Fail(error, "texture_type_mismatch");
                }
                const auto parsed = ParseCookedTexture(payload);
                if (parsed.Succeeded())
                {
                    for (const auto& mip : parsed.Texture.Mips)
                    {
                        metrics.TextureBytes += mip.DataSize;
                    }
                }
                return (parsed.Succeeded() && parsed.Texture.PixelFormat == pixel &&
                        parsed.Texture.ColorSpace == color) ||
                       Fail(error, "texture_payload_mismatch");
            }
            if (row.Kind == AssetKind::Material)
            {
                if (!Equal(format, CookedFurMaterialFormatV0::ManifestFormat) ||
                    row.EntryType != CookedFurMaterialFormatV0::PackageEntryType)
                {
                    return Fail(error, "material_profile_mismatch");
                }
                return ParseCookedFurMaterial(payload).Succeeded() || Fail(error, "material_payload_mismatch");
            }
            if (row.Kind == AssetKind::Collision)
            {
                if (!Equal(format, CookedCollisionFormatV0::ManifestFormat) ||
                    row.EntryType != CookedCollisionFormatV0::PackageEntryType)
                {
                    return Fail(error, "collision_profile_mismatch");
                }
                return ParseCookedCollision(payload.GetSpan()).Succeeded() || Fail(error, "collision_payload_mismatch");
            }
            if (row.Kind == AssetKind::Audio)
            {
                const bool bV0 = Equal(format, "nvaud.v0.pcm16") && row.EntryType == CookedAudioFormatV0::EntryType;
                const bool bV1Pcm16 = Equal(format, CookedAudioFormatV1::ManifestFormatPcm16) &&
                                      row.EntryType == CookedAudioFormatV1::EntryType;
                const bool bVorbis = Equal(format, CookedAudioFormatV1::ManifestFormatVorbis) &&
                                     row.EntryType == CookedAudioFormatV1::EntryType;
                if (!bV0 && !bV1Pcm16 && !bVorbis)
                {
                    return Fail(error, "audio_profile_mismatch");
                }
                const auto parsed = ParseCookedAudio(payload);
                const auto& audio = parsed.Audio;
                if (!parsed.Succeeded() || audio.FormatVersion != row.CookedVersion)
                {
                    return Fail(error, "audio_payload_mismatch");
                }
                DecodedVorbis decoded;
                if (bVorbis)
                {
                    if (audio.Codec != CookedAudioCodec::Vorbis ||
                        !DecodeVorbisPcm16(audio.GetEncodedBytes(), decoded, error) ||
                        decoded.FrameCount != audio.TotalFrames || decoded.SampleRate != audio.SampleRate ||
                        decoded.ChannelCount != audio.ChannelCount)
                    {
                        return Fail(error, "audio_payload_mismatch");
                    }
                }
                else if (audio.BitsPerSample != 16 || (bV1Pcm16 && audio.Codec != CookedAudioCodec::Pcm16))
                {
                    return Fail(error, "audio_payload_mismatch");
                }
                const auto pcm = bVorbis ? decoded.GetPcmBytes() : audio.GetPcmBytes();
                metrics.Audio.Measurement = MeasurePcm16(pcm, audio.ChannelCount, audio.SampleRate,
                                                         audio.HasLoop, audio.LoopStartFrame, audio.LoopEndFrame);
                metrics.Audio.bAnalyzed = true;
                return true;
            }
            if (row.Kind == AssetKind::Video)
            {
                if (!Equal(format, CookedVideoFormatV0::ManifestFormat) ||
                    row.EntryType != CookedVideoFormatV0::EntryType || !row.bHasVideoMetadata)
                {
                    return Fail(error, "video_profile_mismatch");
                }
                const auto parsed = ParseCookedVideo(payload);
                if (!parsed.Succeeded())
                {
                    return Fail(error, "video_payload_mismatch");
                }
                const auto& info = parsed.Video.Info;
                FileStream::PackageEntry hashEntry;
                if (!package.GetEntry(1, hashEntry) || hashEntry.Name != row.EntryName ||
                    hashEntry.Type != VideoFrameHashFormatV0::EntryType)
                {
                    return Fail(error, "video_frame_hash_entry_mismatch");
                }
                const auto bytes = package.OpenEntry(hashEntry);
                VideoFrameHashes hashes;
                if (!bytes.IsValid() || !ParseVideoFrameHashes(bytes.GetSpan(), hashes) ||
                    hashes.NvvidHash != row.CookedHash || hashes.Frames.size() != info.Frames.size() ||
                    hashes.Width != info.Width || hashes.Height != info.Height)
                {
                    return Fail(error, "video_frame_hash_mismatch");
                }
                const auto& metadata = row.VideoMetadata;
                return (metadata.FrameCount == info.Frames.size() && metadata.FpsNumerator == info.FpsNumerator &&
                        metadata.FpsDenominator == info.FpsDenominator) ||
                       Fail(error, "video_metadata_mismatch");
            }
            if ((row.Kind == AssetKind::Model && (Equal(format, "nvmesh.v0.mesh3d.pnt.u32.clustered") ||
                                                  Equal(format, "nvmesh.v1.mesh3d.pnt.u32.clustered"))))
            {
                if (row.EntryType != MakeAssetPackageFourCC('M', 's', 'h', '0'))
                {
                    return Fail(error, "mesh_type_mismatch");
                }
                const auto parsed = ParseCookedMesh(payload);
                if (parsed.Succeeded())
                {
                    metrics.Triangles = parsed.Mesh.Indices.size() / 3;
                    AnalyzeVertices<false>(parsed.Mesh.Vertices, parsed.Mesh.Indices, metrics.Anomalies);
                    CollectTextures(parsed.Mesh, metrics.Anomalies);
                }
                return (parsed.Succeeded() &&
                        parsed.Mesh.VersionMajor == (Equal(format, "nvmesh.v1.mesh3d.pnt.u32.clustered") ? 1 : 0)) ||
                       Fail(error, "mesh_payload_mismatch");
            }
            if (row.Kind == AssetKind::Model && Equal(format, "nvskel.v0.skinned.pnujiw.u32"))
            {
                if (row.EntryType != CookedSkeletalFormatV0::EntryType || !row.bHasSkeletalMetadata ||
                    !row.SkeletalMetadata.bHasSubmeshCounts)
                {
                    return Fail(error, "skeletal_profile_mismatch");
                }
                const auto parsed = ParseCookedSkeletal(payload);
                if (!parsed.Succeeded() || parsed.Data.VersionMinor != CookedSkeletalFormatV02::VersionMinor)
                {
                    return Fail(error, "skeletal_payload_mismatch");
                }
                const auto& data = parsed.Data.Skeletal;
                metrics.Triangles = data.Indices.size() / 3;
                metrics.Joints = data.Joints.size();
                AnalyzeVertices<true>(data.Vertices, data.Indices, metrics.Anomalies);
                const auto& counts = row.SkeletalMetadata;
                return (counts.VertexCount == data.Vertices.size() && counts.IndexCount == data.Indices.size() &&
                        counts.JointCount == data.Joints.size() && counts.ClipCount == data.Clips.size() &&
                        counts.SubmeshCount == data.SubMeshes.size() &&
                        counts.MaterialSlotCount == data.MaterialSlots.size()) ||
                       Fail(error, "skeletal_metadata_mismatch");
            }
            return Fail(error, "profile_unsupported");
        }
    } // namespace
    bool ValidateCookOutputPackage(const Core::Asset::AssetCookedReference& expected,
                                   Core::Container::Span<const uint8_t> bytes, CookOutputPackageFingerprint& out,
                                   AnsiString& error)
    {
        error.clear();
        try
        {
            const uint32_t version =
                (expected.Kind == AssetKind::Model && Equal(expected.Format, "nvmesh.v1.mesh3d.pnt.u32.clustered")) ||
                        (expected.Kind == AssetKind::Audio &&
                         (Equal(expected.Format, CookedAudioFormatV1::ManifestFormatPcm16) ||
                          Equal(expected.Format, CookedAudioFormatV1::ManifestFormatVorbis))) ||
                        Equal(expected.Format, "nvskel.v1.skeleton") ||
                        Equal(expected.Format, "nvskel.v1.skinmesh.pnujiw.u32") ||
                        Equal(expected.Format, "nvskel.v1.clips")
                    ? 1u
                    : 0u;
            if (expected.CookedVersion != version || expected.EntryName.empty() || bytes.empty() ||
                bytes.data() == nullptr)
            {
                return Fail(error, "invalid_reference_or_bytes");
            }
            const bool bSkeletal =
                expected.Kind == AssetKind::Model && Equal(expected.Format, "nvskel.v0.skinned.pnujiw.u32");
            if (!bSkeletal && expected.bHasSkeletalMetadata)
            {
                return Fail(error, "unexpected_skeletal_metadata");
            }
            if (expected.Kind != AssetKind::Video && expected.bHasVideoMetadata)
            {
                return Fail(error, "unexpected_video_metadata");
            }
            FileStream::Package package;
            FileStream::PackageEntry entry;
            if (!package.LoadFromMemory(bytes) || package.GetFormat() != FileStream::PackageFormat::V1 ||
                package.GetEntryCount() != (expected.Kind == AssetKind::Video ? 2u : 1u))
            {
                return Fail(error, "package_shape_mismatch");
            }
            if (!package.FindEntry(expected.EntryName, expected.EntryType, entry) ||
                entry.PayloadHash != expected.CookedHash)
            {
                return Fail(error, "entry_mismatch");
            }
            const auto payload = package.OpenEntry(entry);
            if (!payload.IsValid() ||
                ComputeAssetPackagePayloadHash(payload.GetData(), payload.GetSize()) != expected.CookedHash)
            {
                return Fail(error, "payload_hash_mismatch");
            }
            CookAssetMetrics metrics;
            metrics.CookedBytes = bytes.size();
            if (!Profile(expected, payload, package, metrics, error))
            {
                return false;
            }
            out = {static_cast<uint64_t>(bytes.size()), ComputeAssetPackagePayloadHash(bytes.data(), bytes.size()),
                   metrics};
            return true;
        }
        catch (const std::exception&)
        {
            return Fail(error, "validation_exception");
        }
    }
} // namespace NorvesLib::Tools::AssetCook
