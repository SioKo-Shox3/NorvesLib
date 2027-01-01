#include "Resource/ImportSettings.h"
#include "Resource/AudioImportSettings.h"
#include "Resource/ClipImportSettings.h"
#include "Asset/AssetPackageFormat.h"
#include "Scene/SurfaceRegistry.h"
#include <bit>
#include <cmath>
#include <limits>

namespace NorvesLib::Core::AssetImport
{
    namespace
    {
        bool IsCollisionRatioValid(double value) noexcept
        {
            return value > 0.0 && value <= 1.0 &&
                static_cast<float>(value) > 0.0f && static_cast<float>(value) <= 1.0f;
        }

        bool IsSurfaceNameValid(const Container::AnsiString& name) noexcept
        {
            if (name.empty() || name.size() > Scene::SurfaceRegistry::MaximumNameBytes)
            {
                return false;
            }
            for (const char ch : name)
            {
                if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                    (ch >= '0' && ch <= '9') || ch == '_'))
                {
                    return false;
                }
            }
            return true;
        }

        bool IsTriangleMeshValid(const TriangleMeshImportSettings& mesh) noexcept
        {
            if (mesh.MaxTrianglesPerChunk < 1 || mesh.MaxTrianglesPerChunk > 65536 ||
                !IsCollisionRatioValid(mesh.MaxQuantizationStep) ||
                mesh.MaxLeafTriangles < 1 || mesh.MaxLeafTriangles > 16 ||
                (!mesh.Surface.empty() && !IsSurfaceNameValid(mesh.Surface)) ||
                mesh.Surfaces.size() > TriangleMeshImportSettings::MaxSurfaceMappings)
            {
                return false;
            }
            for (const auto& [material, surface] : mesh.Surfaces)
            {
                if (material.empty() || !IsSurfaceNameValid(surface))
                {
                    return false;
                }
            }
            return true;
        }

        bool IsCollisionValid(const CollisionImportSettings& settings) noexcept
        {
            using Mode = CollisionImportMode;
            const auto mode = settings.Mode;
            const double weight = settings.PerBoneMinWeight;
            if (mode > Mode::TriangleMesh || settings.CapsuleAxis > CollisionImportCapsuleAxis::Pca ||
                (settings.bBoxYawOnly && settings.bBoxAabb) ||
                !IsCollisionRatioValid(settings.CapsuleRadiusPercentile) ||
                !IsCollisionRatioValid(settings.CompoundMinVolumeRatio) ||
                settings.CompoundMaxParts < 1 || settings.CompoundMaxParts > 32 ||
                settings.ConvexMaxVertices < 4 || settings.ConvexMaxVertices > 256 ||
                !std::isfinite(weight) || weight < 0.0 || weight >= 1.0 ||
                static_cast<float>(weight) < 0.0f || static_cast<float>(weight) >= 1.0f)
            {
                return false;
            }

            // 骨ごとのカプセルでは capsule 欄のうち半径の割合だけを使う。
            const CollisionImportSettings defaults;
            return (mode == Mode::Box || (!settings.bBoxYawOnly && !settings.bBoxAabb)) &&
                (mode == Mode::Capsule || settings.CapsuleAxis == defaults.CapsuleAxis) &&
                (mode == Mode::Capsule || mode == Mode::PerBoneCapsules ||
                    settings.CapsuleRadiusPercentile == defaults.CapsuleRadiusPercentile) &&
                (mode == Mode::Compound || (settings.CompoundMaxParts == defaults.CompoundMaxParts &&
                    settings.CompoundMinVolumeRatio == defaults.CompoundMinVolumeRatio)) &&
                (mode == Mode::Convex || settings.ConvexMaxVertices == defaults.ConvexMaxVertices) &&
                (mode == Mode::PerBoneCapsules || settings.PerBoneMinWeight == defaults.PerBoneMinWeight) &&
                (mode == Mode::TriangleMesh ? IsTriangleMeshValid(settings.TriangleMesh) :
                    settings.TriangleMesh == defaults.TriangleMesh);
        }
    }

    SettingsResult ValidateSettings(const ImportSettings& settings) noexcept
    {
        if (!std::isfinite(settings.Scale) || settings.Scale <= 0 ||
            !std::isfinite(settings.FitMeters) || settings.FitMeters <= 0 ||
            static_cast<uint8_t>(settings.Fit) > static_cast<uint8_t>(FitAxis::Longest) ||
            static_cast<uint8_t>(settings.Up) > static_cast<uint8_t>(SignedAxis::NegativeZ) ||
            static_cast<uint8_t>(settings.Forward) > static_cast<uint8_t>(SignedAxis::NegativeZ) ||
            static_cast<uint8_t>(settings.Up) / 2 == static_cast<uint8_t>(settings.Forward) / 2 ||
            static_cast<uint8_t>(settings.Origin) > static_cast<uint8_t>(OriginMode::Custom) ||
            static_cast<uint8_t>(settings.Winding) > static_cast<uint8_t>(WindingMode::Auto))
        {
            return SettingsResult::InvalidValue;
        }
        if ((settings.Fit == FitAxis::None && settings.FitMeters != 1.0) ||
            (settings.Fit != FitAxis::None && settings.Scale != 1.0))
        {
            return SettingsResult::InvalidValue;
        }
        for (const double value : settings.OriginOffset)
        {
            if (!std::isfinite(value) || (settings.Origin != OriginMode::Custom && value != 0.0))
            {
                return SettingsResult::InvalidValue;
            }
        }
        const auto& repair = settings.Repair;
        if (static_cast<uint8_t>(repair.RecomputeNormals) > static_cast<uint8_t>(NormalRepairMode::Invalid) ||
            (!repair.bRequested && (!repair.bWeld || !repair.bRemoveDegenerate ||
                repair.RecomputeNormals != NormalRepairMode::Invalid || repair.bDropSmallComponents)))
        {
            return SettingsResult::InvalidValue;
        }
        if (repair.bDropSmallComponents)
        {
            if (repair.MaxComponentTriangles == 0 || !std::isfinite(repair.MaxComponentAreaRatio) ||
                repair.MaxComponentAreaRatio <= 0.0 || repair.MaxComponentAreaRatio >= 1.0)
            {
                return SettingsResult::InvalidValue;
            }
        }
        else if (repair.MaxComponentTriangles != 0 || repair.MaxComponentAreaRatio != 0.0)
        {
            return SettingsResult::InvalidValue;
        }
        if (!IsCollisionValid(settings.Collision))
        {
            return SettingsResult::InvalidValue;
        }
        const auto& lod = settings.Lod;
        if (!lod.bRequested)
        {
            return lod == MeshLodImportSettings{} ? SettingsResult::Success : SettingsResult::InvalidValue;
        }
        if ((lod.TargetTriangles == 0) == (lod.TargetRatio == 0.0) ||
            !std::isfinite(lod.TargetRatio) || lod.TargetRatio < 0.0 || lod.TargetRatio > 1.0 ||
            !std::isfinite(lod.MaxError) || lod.MaxError <= 0.0 ||
            !std::isfinite(lod.NormalWeight) || lod.NormalWeight < 0.0 ||
            !std::isfinite(lod.UvWeight) || lod.UvWeight < 0.0)
        {
            return SettingsResult::InvalidValue;
        }
        return SettingsResult::Success;
    }

    CanonicalSettings EncodeCanonicalSettings(const ImportSettings& settings) noexcept
    {
        static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559);
        CanonicalSettings result;
        if (ValidateSettings(settings) != SettingsResult::Success)
        {
            return result;
        }
        size_t index = 0;
        const auto append = [&](uint64_t value, size_t count)
        {
            for (size_t byte = 0; byte < count; ++byte)
            {
                result.Bytes[index++] = static_cast<uint8_t>(value >> (byte * 8));
            }
        };
        const auto appendDouble = [&](double value)
        {
            append(std::bit_cast<uint64_t>(value == 0.0 ? 0.0 : value), 8);
        };
        append(ImportSettingsSchemaVersion, 4);
        appendDouble(settings.Scale);
        append(static_cast<uint8_t>(settings.Fit), 1);
        appendDouble(settings.FitMeters);
        append(static_cast<uint8_t>(settings.Up), 1);
        append(static_cast<uint8_t>(settings.Forward), 1);
        append(settings.bMirrorX ? 1 : 0, 1);
        append(static_cast<uint8_t>(settings.Origin), 1);
        for (const double value : settings.OriginOffset)
        {
            appendDouble(value);
        }
        append(static_cast<uint8_t>(settings.Winding), 1);
        append(settings.bFlipU ? 1 : 0, 1);
        append(settings.bFlipV ? 1 : 0, 1);
        const auto& repair = settings.Repair;
        if (repair.bRequested)
        {
            append(ImportSettingsRepairVersion, 4);
            append(repair.bWeld ? 1 : 0, 1);
            append(repair.bRemoveDegenerate ? 1 : 0, 1);
            append(static_cast<uint8_t>(repair.RecomputeNormals), 1);
            append(repair.bDropSmallComponents ? 1 : 0, 1);
            append(repair.MaxComponentTriangles, 4);
            appendDouble(repair.MaxComponentAreaRatio);
        }
        const auto& lod = settings.Lod;
        if (lod.bRequested)
        {
            append(ImportSettingsLodVersion, 4);
            append(lod.TargetTriangles, 4);
            appendDouble(lod.TargetRatio);
            appendDouble(lod.MaxError);
            appendDouble(lod.NormalWeight);
            appendDouble(lod.UvWeight);
            append(lod.bLockBoundary ? 1 : 0, 1);
            append(lod.bPermissive ? 1 : 0, 1);
        }
        result.Size = index;
        return result;
    }

    namespace
    {
        struct CanonicalSettingsWriter
        {
            Container::VariableArray<uint8_t>& Bytes;

            void Append(uint64_t value, size_t count)
            {
                for (size_t byte = 0; byte < count; ++byte)
                {
                    Bytes.push_back(static_cast<uint8_t>(value >> (byte * 8)));
                }
            }

            void AppendDouble(double value)
            {
                static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559);
                Append(std::bit_cast<uint64_t>(value == 0.0 ? 0.0 : value), 8);
            }

            void AppendString(const Container::AnsiString& value)
            {
                Append(static_cast<uint32_t>(value.size()), 4);
                for (const char byte : value)
                {
                    Bytes.push_back(static_cast<uint8_t>(byte));
                }
            }
        };

        uint64_t AppendCanonicalSettingsHash(uint64_t hash, const Container::VariableArray<uint8_t>& canonical)
        {
            if (canonical.empty())
            {
                return hash;
            }
            const auto append = [&](uint8_t byte)
            {
                hash = (hash ^ byte) * Asset::AssetPackageFormatV1::Fnv1a64Prime;
            };
            for (size_t byte = 0; byte < sizeof(uint64_t); ++byte)
            {
                append(static_cast<uint8_t>(static_cast<uint64_t>(canonical.size()) >> (byte * 8)));
            }
            for (const uint8_t byte : canonical)
            {
                append(byte);
            }
            return hash;
        }
    }

    Container::VariableArray<uint8_t> EncodeCanonicalCollisionSettings(const CollisionImportSettings& settings)
    {
        Container::VariableArray<uint8_t> result;
        if (settings.Mode == CollisionImportMode::None)
        {
            return result;
        }
        CanonicalSettingsWriter writer{result};
        writer.Append(CollisionImportSettingsCanonicalVersion, 4);
        writer.Append(static_cast<uint8_t>(settings.Mode), 1);
        switch (settings.Mode)
        {
        case CollisionImportMode::Box:
            writer.Append(settings.bBoxYawOnly ? 1 : 0, 1);
            writer.Append(settings.bBoxAabb ? 1 : 0, 1);
            break;
        case CollisionImportMode::Capsule:
            writer.Append(static_cast<uint8_t>(settings.CapsuleAxis), 1);
            writer.AppendDouble(settings.CapsuleRadiusPercentile);
            break;
        case CollisionImportMode::Convex:
            writer.Append(settings.ConvexMaxVertices, 4);
            break;
        case CollisionImportMode::Compound:
            writer.Append(settings.CompoundMaxParts, 4);
            writer.AppendDouble(settings.CompoundMinVolumeRatio);
            break;
        case CollisionImportMode::PerBoneCapsules:
            writer.AppendDouble(settings.CapsuleRadiusPercentile);
            writer.AppendDouble(settings.PerBoneMinWeight);
            break;
        case CollisionImportMode::TriangleMesh:
        {
            const auto& mesh = settings.TriangleMesh;
            writer.Append(TriangleMeshBuildVersion, 4);
            writer.Append(mesh.MaxTrianglesPerChunk, 4);
            writer.AppendDouble(mesh.MaxQuantizationStep);
            writer.Append(mesh.MaxLeafTriangles, 4);
            writer.AppendString(mesh.Surface);
            writer.Append(mesh.Surfaces.size(), 4);
            Container::AnsiString name;
            for (const auto& [material, surface] : mesh.Surfaces)
            {
                name.clear();
                name.reserve(material.size());
                for (const uint8_t byte : material)
                {
                    name.push_back(static_cast<char>(byte));
                }
                writer.AppendString(name);
                writer.AppendString(surface);
            }
            break;
        }
        case CollisionImportMode::Sphere:
        case CollisionImportMode::None:
            break;
        }
        return result;
    }

    uint64_t AppendCollisionImportSettingsHash(uint64_t hash, const CollisionImportSettings& settings)
    {
        return AppendCanonicalSettingsHash(hash, EncodeCanonicalCollisionSettings(settings));
    }

    Container::VariableArray<uint8_t> EncodeCanonicalClipSettings(const ClipImportSettings& settings)
    {
        Container::VariableArray<uint8_t> result;
        if (!settings.IsPresent())
        {
            return result;
        }
        CanonicalSettingsWriter writer{result};
        writer.Append(ClipImportSettingsCanonicalVersion, 4);
        writer.Append(settings.Keys, 4);
        if (settings.Keys & ClipKeyRootJoint) { writer.AppendString(settings.RootJoint); }
        if (settings.Keys & ClipKeyLoop) { writer.Append(static_cast<uint8_t>(settings.Loop), 1); }
        if (settings.Keys & ClipKeyLoopThreshold) { writer.AppendDouble(settings.LoopThreshold); }
        if (settings.Keys & ClipKeyAuthoredFps) { writer.AppendDouble(settings.AuthoredFps); }
        if (settings.Keys & ClipKeySourceFps) { writer.AppendDouble(settings.SourceFps); }
        if (settings.Keys & ClipKeyTimeScale) { writer.AppendDouble(settings.TimeScale); }
        if (settings.Keys & ClipKeyAnalysis) { writer.Append(settings.bAnalysis ? 1 : 0, 1); }
        return result;
    }

    uint64_t AppendClipImportSettingsHash(uint64_t hash, const ClipImportSettings& settings)
    {
        return AppendCanonicalSettingsHash(hash, EncodeCanonicalClipSettings(settings));
    }

    Container::VariableArray<uint8_t> EncodeCanonicalAudioSettings(const AudioImportSettings& settings)
    {
        Container::VariableArray<uint8_t> result;
        if (!settings.IsPresent())
        {
            return result;
        }
        CanonicalSettingsWriter writer{result};
        writer.Append(AudioImportSettingsCanonicalVersion, 4);
        writer.Append(settings.Keys, 4);
        if (settings.Has(AudioKeyCategory)) { writer.Append(static_cast<uint8_t>(settings.Category), 1); }
        if (settings.Has(AudioKeyGainDb)) { writer.AppendDouble(settings.GainDb); }
        if (settings.Has(AudioKeyMonoDownmix)) { writer.Append(settings.bMonoDownmix ? 1 : 0, 1); }
        if (settings.Has(AudioKeyTrim))
        {
            writer.AppendDouble(settings.Trim.ThresholdDb);
            writer.AppendDouble(settings.Trim.MinKeepMs);
            writer.AppendDouble(settings.Trim.FadeMs);
        }
        if (settings.Has(AudioKeyNormalize))
        {
            writer.AppendDouble(settings.Normalize.TargetLufs);
            writer.AppendDouble(settings.Normalize.TruePeakDb);
        }
        if (settings.Has(AudioKeyLoop))
        {
            writer.Append(static_cast<uint8_t>(settings.Loop.Mode), 1);
            writer.Append(settings.Loop.StartFrame, 8);
            writer.Append(settings.Loop.EndFrame, 8);
            writer.AppendDouble(settings.Loop.CrossfadeMs);
        }
        if (settings.Has(AudioKeyMetaSource)) { writer.AppendString(settings.MetaSource); }
        if (settings.Has(AudioKeyMetaConversion)) { writer.AppendString(settings.MetaConversion); }
        return result;
    }

    uint64_t AppendAudioImportSettingsHash(uint64_t hash, const AudioImportSettings& settings)
    {
        return AppendCanonicalSettingsHash(hash, EncodeCanonicalAudioSettings(settings));
    }
} // namespace NorvesLib::Core::AssetImport
