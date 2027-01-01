#include "Resource/ImportSettings.h"
#include "Resource/AudioImportSettings.h"
#include "Text/JsonDocument.h"
#include "Resource/MaterialImportDocument.h"
#include "Resource/MaterialImportSettingsJson.h"
#include "Asset/CookedSkeletalNameCodec.h"
#include <utility>
#include <cmath>
#include <cstring>

namespace NorvesLib::Core::AssetImport
{
    namespace
    {
        bool EqualsAscii(const Container::String& value, const char* name)
        {
            size_t index = 0;
            while (index < value.size() && name[index] != 0)
            {
                if (static_cast<uint32_t>(value[index]) != static_cast<uint8_t>(name[index]))
                {
                    return false;
                }
                ++index;
            }
            return index == value.size() && name[index] == 0;
        }
        template<size_t Count>
        SettingsResult CheckFields(const JsonValue& object, const char* const (&names)[Count], size_t allowedCount = Count)
        {
            if (!object.IsObject())
            {
                return SettingsResult::InvalidType;
            }
            bool seen[Count] = {};
            for (size_t index = 0; index < object.GetObjectSize(); ++index)
            {
                bool bKnown = false;
                for (size_t field = 0; field < allowedCount; ++field)
                {
                    if (EqualsAscii(object.GetMemberName(index), names[field]))
                    {
                        if (seen[field])
                        {
                            return SettingsResult::DuplicateField;
                        }
                        seen[field] = true;
                        bKnown = true;
                        break;
                    }
                }
                if (!bKnown)
                {
                    return SettingsResult::UnknownField;
                }
            }
            return SettingsResult::Success;
        }
        SettingsResult ReadNumber(const JsonValue& value, double& out)
        {
            if (!value.IsNumber())
            {
                return SettingsResult::InvalidType;
            }
            const double number = value.AsNumber();
            if (!std::isfinite(number))
            {
                return SettingsResult::InvalidValue;
            }
            out = number;
            return SettingsResult::Success;
        }
        SettingsResult ReadBool(const JsonValue& value, bool& out)
        {
            if (!value.IsValid())
            {
                return SettingsResult::Success;
            }
            if (!value.IsBoolean())
            {
                return SettingsResult::InvalidType;
            }
            out = value.AsBool();
            return SettingsResult::Success;
        }
        template<class Enum, size_t Count>
        SettingsResult ReadEnum(const JsonValue& value, const char* const (&names)[Count], Enum& out)
        {
            if (!value.IsValid())
            {
                return SettingsResult::Success;
            }
            if (!value.IsString())
            {
                return SettingsResult::InvalidType;
            }
            const auto text = value.AsString();
            for (size_t index = 0; index < Count; ++index)
            {
                if (EqualsAscii(text, names[index]))
                {
                    out = static_cast<Enum>(index);
                    return SettingsResult::Success;
                }
            }
            return SettingsResult::InvalidValue;
        }
        SettingsResult ReadUnits(const JsonValue& units, ImportSettings& settings)
        {
            if (!units.IsValid())
            {
                return SettingsResult::Success;
            }
            constexpr const char* names[] = {"scale", "fit"};
            auto result = CheckFields(units, names);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            const auto scale = units.FindMember("scale");
            const auto fit = units.FindMember("fit");
            if (scale.IsValid() && fit.IsValid())
            {
                return SettingsResult::InvalidValue;
            }
            if (scale.IsValid())
            {
                return ReadNumber(scale, settings.Scale);
            }
            if (!fit.IsValid())
            {
                return SettingsResult::Success;
            }
            constexpr const char* fitFields[] = {"axis", "meters"};
            result = CheckFields(fit, fitFields);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            // fitのaxis/metersは省略不可。NoneはJSONから選べない。
            if (!fit.FindMember("axis").IsString() || !fit.FindMember("meters").IsNumber())
            {
                return SettingsResult::InvalidType;
            }
            constexpr const char* axes[] = {"", "up", "forward", "longest"};
            result = ReadEnum(fit.FindMember("axis"), axes, settings.Fit);
            if (result != SettingsResult::Success || settings.Fit == FitAxis::None)
            {
                return SettingsResult::InvalidValue;
            }
            return ReadNumber(fit.FindMember("meters"), settings.FitMeters);
        }
        SettingsResult ReadAxes(const JsonValue& axes, ImportSettings& settings)
        {
            if (!axes.IsValid())
            {
                return SettingsResult::Success;
            }
            constexpr const char* fields[] = {"up", "forward", "mirrorX"};
            auto result = CheckFields(axes, fields);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            constexpr const char* names[] = {"+X", "-X", "+Y", "-Y", "+Z", "-Z"};
            result = ReadEnum(axes.FindMember("up"), names, settings.Up);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            result = ReadEnum(axes.FindMember("forward"), names, settings.Forward);
            return result == SettingsResult::Success ? ReadBool(axes.FindMember("mirrorX"), settings.bMirrorX) : result;
        }
        SettingsResult ReadOrigin(const JsonValue& origin, ImportSettings& settings)
        {
            if (!origin.IsValid())
            {
                return SettingsResult::Success;
            }
            constexpr const char* fields[] = {"mode", "offset"};
            auto result = CheckFields(origin, fields);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            constexpr const char* modes[] = {"keep", "bounds_center", "bounds_bottom_center", "surface_centroid", "custom"};
            result = ReadEnum(origin.FindMember("mode"), modes, settings.Origin);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            const auto offset = origin.FindMember("offset");
            if (!offset.IsValid())
            {
                return SettingsResult::Success;
            }
            if (!offset.IsArray() || offset.GetArraySize() != 3)
            {
                return SettingsResult::InvalidType;
            }
            for (size_t index = 0; index < 3; ++index)
            {
                result = ReadNumber(offset.GetArrayElement(index), settings.OriginOffset[index]);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
            }
            return SettingsResult::Success;
        }
        SettingsResult ReadMesh(const JsonValue& mesh, ImportSettings& settings)
        {
            if (!mesh.IsValid())
            {
                return SettingsResult::Success;
            }
            constexpr const char* fields[] = {"winding", "flipU", "flipV"};
            auto result = CheckFields(mesh, fields);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            constexpr const char* modes[] = {"keep", "flip", "auto"};
            result = ReadEnum(mesh.FindMember("winding"), modes, settings.Winding);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            result = ReadBool(mesh.FindMember("flipU"), settings.bFlipU);
            return result == SettingsResult::Success ? ReadBool(mesh.FindMember("flipV"), settings.bFlipV) : result;
        }
        SettingsResult ReadPositiveInteger(const JsonValue& value, uint32_t& out)
        {
            double number = 0;
            const auto result = ReadNumber(value, number);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            if (number < 1 || number > UINT32_MAX || std::floor(number) != number)
            {
                return SettingsResult::InvalidValue;
            }
            out = static_cast<uint32_t>(number);
            return SettingsResult::Success;
        }
        SettingsResult ReadRepair(const JsonValue& repair, MeshRepairImportSettings& out)
        {
            if (!repair.IsValid())
            {
                return SettingsResult::Success;
            }
            constexpr const char* fields[] = {"weld", "removeDegenerate", "recomputeNormals", "dropSmallComponents"};
            auto result = CheckFields(repair, fields);
            if (result != SettingsResult::Success || repair.GetObjectSize() == 0)
            {
                return result;
            }
            out.bRequested = true;
            result = ReadBool(repair.FindMember("weld"), out.bWeld);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            result = ReadBool(repair.FindMember("removeDegenerate"), out.bRemoveDegenerate);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            constexpr const char* modes[] = {"off", "invalid"};
            result = ReadEnum(repair.FindMember("recomputeNormals"), modes, out.RecomputeNormals);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            const auto drop = repair.FindMember("dropSmallComponents");
            if (!drop.IsValid())
            {
                return SettingsResult::Success;
            }
            constexpr const char* limits[] = {"maxTriangles", "maxAreaRatio"};
            result = CheckFields(drop, limits);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            result = ReadPositiveInteger(drop.FindMember("maxTriangles"), out.MaxComponentTriangles);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            out.bDropSmallComponents = true;
            return ReadNumber(drop.FindMember("maxAreaRatio"), out.MaxComponentAreaRatio);
        }
        SettingsResult ReadOptionalNumber(const JsonValue& value, double& out)
        {
            return value.IsValid() ? ReadNumber(value, out) : SettingsResult::Success;
        }
        SettingsResult ReadLod(const JsonValue& lod, MeshLodImportSettings& out)
        {
            if (!lod.IsValid())
            {
                return SettingsResult::Success;
            }
            constexpr const char* fields[] = {"targetTriangles", "targetRatio", "maxError",
                "attributeWeights", "lockBoundary", "permissive"};
            auto result = CheckFields(lod, fields);
            if (result != SettingsResult::Success || lod.GetObjectSize() == 0)
            {
                return result;
            }
            out.bRequested = true;
            const auto triangles = lod.FindMember("targetTriangles");
            const auto ratio = lod.FindMember("targetRatio");
            if (triangles.IsValid() == ratio.IsValid())
            {
                return SettingsResult::InvalidValue;
            }
            result = triangles.IsValid() ? ReadPositiveInteger(triangles, out.TargetTriangles) :
                ReadNumber(ratio, out.TargetRatio);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            result = ReadOptionalNumber(lod.FindMember("maxError"), out.MaxError);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            const auto weights = lod.FindMember("attributeWeights");
            if (weights.IsValid())
            {
                constexpr const char* weightFields[] = {"normal", "uv"};
                result = CheckFields(weights, weightFields);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
                result = ReadOptionalNumber(weights.FindMember("normal"), out.NormalWeight);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
                result = ReadOptionalNumber(weights.FindMember("uv"), out.UvWeight);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
            }
            result = ReadBool(lod.FindMember("lockBoundary"), out.bLockBoundary);
            return result == SettingsResult::Success ? ReadBool(lod.FindMember("permissive"), out.bPermissive) : result;
        }
        SettingsResult ReadTriangleMesh(const JsonValue& mesh, TriangleMeshImportSettings& out)
        {
            constexpr const char* fields[] =
            {
                "maxTrianglesPerChunk", "maxQuantizationStep", "maxLeafTriangles", "surface", "surfaces"
            };
            auto result = CheckFields(mesh, fields);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            const auto chunk = mesh.FindMember("maxTrianglesPerChunk");
            if (chunk.IsValid())
            {
                result = ReadPositiveInteger(chunk, out.MaxTrianglesPerChunk);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
            }
            result = ReadOptionalNumber(mesh.FindMember("maxQuantizationStep"), out.MaxQuantizationStep);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            const auto leaf = mesh.FindMember("maxLeafTriangles");
            if (leaf.IsValid())
            {
                result = ReadPositiveInteger(leaf, out.MaxLeafTriangles);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
            }
            const auto surface = mesh.FindMember("surface");
            if (surface.IsValid())
            {
                if (!surface.IsString())
                {
                    return SettingsResult::InvalidType;
                }
                out.Surface = surface.AsString();
            }
            const auto surfaces = mesh.FindMember("surfaces");
            if (!surfaces.IsValid())
            {
                return SettingsResult::Success;
            }
            if (!surfaces.IsObject())
            {
                return SettingsResult::InvalidType;
            }
            for (size_t index = 0; index < surfaces.GetObjectSize(); ++index)
            {
                const auto& name = surfaces.GetMemberName(index);
                if (name.empty())
                {
                    return SettingsResult::InvalidValue;
                }
                auto [entry, bInserted] = out.Surfaces.try_emplace(
                    Container::VariableArray<uint8_t>(name.begin(), name.end()));
                if (!bInserted)
                {
                    return SettingsResult::DuplicateField;
                }
                if (out.Surfaces.size() > TriangleMeshImportSettings::MaxSurfaceMappings)
                {
                    return SettingsResult::InvalidValue;
                }
                const auto value = surfaces.GetMemberValue(index);
                if (!value.IsString())
                {
                    return SettingsResult::InvalidType;
                }
                entry->second = value.AsString();
            }
            return SettingsResult::Success;
        }
        SettingsResult ReadCollision(const JsonValue& collision, CollisionImportSettings& out)
        {
            if (!collision.IsValid())
            {
                return SettingsResult::Success;
            }
            constexpr const char* fields[] = {"mode", "box", "capsule", "compound", "convex", "perBone", "triangleMesh"};
            auto result = CheckFields(collision, fields);
            if (result != SettingsResult::Success || collision.GetObjectSize() == 0)
            {
                return result;
            }
            const auto mode = collision.FindMember("mode");
            if (!mode.IsValid())
            {
                return SettingsResult::InvalidValue;
            }
            constexpr const char* modes[] =
            {
                "none", "box", "capsule", "sphere", "convex", "compound", "per_bone_capsules", "triangle_mesh"
            };
            result = ReadEnum(mode, modes, out.Mode);
            if (result != SettingsResult::Success)
            {
                return result;
            }

            // 使わない欄は空のオブジェクトでも受け付けない。
            const auto box = collision.FindMember("box");
            const auto capsule = collision.FindMember("capsule");
            const auto compound = collision.FindMember("compound");
            const auto convex = collision.FindMember("convex");
            const auto perBone = collision.FindMember("perBone");
            const auto triangleMesh = collision.FindMember("triangleMesh");
            const bool bPerBone = out.Mode == CollisionImportMode::PerBoneCapsules;
            if ((box.IsValid() && out.Mode != CollisionImportMode::Box) ||
                (capsule.IsValid() && out.Mode != CollisionImportMode::Capsule && !bPerBone) ||
                (compound.IsValid() && out.Mode != CollisionImportMode::Compound) ||
                (convex.IsValid() && out.Mode != CollisionImportMode::Convex) ||
                (perBone.IsValid() && !bPerBone) ||
                (triangleMesh.IsValid() && out.Mode != CollisionImportMode::TriangleMesh))
            {
                return SettingsResult::InvalidValue;
            }
            if (triangleMesh.IsValid())
            {
                return ReadTriangleMesh(triangleMesh, out.TriangleMesh);
            }
            if (box.IsValid())
            {
                constexpr const char* boxFields[] = {"yawOnly", "aabb"};
                result = CheckFields(box, boxFields);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
                result = ReadBool(box.FindMember("yawOnly"), out.bBoxYawOnly);
                return result == SettingsResult::Success ? ReadBool(box.FindMember("aabb"), out.bBoxAabb) : result;
            }
            if (capsule.IsValid())
            {
                constexpr const char* capsuleFields[] = {"axis", "radiusPercentile"};
                result = CheckFields(capsule, capsuleFields);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
                const auto axis = capsule.FindMember("axis");
                if (bPerBone && axis.IsValid())
                {
                    return SettingsResult::InvalidValue;
                }
                constexpr const char* axes[] = {"up", "pca"};
                result = ReadEnum(axis, axes, out.CapsuleAxis);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
                result = ReadOptionalNumber(capsule.FindMember("radiusPercentile"), out.CapsuleRadiusPercentile);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
            }
            if (compound.IsValid())
            {
                constexpr const char* compoundFields[] = {"maxParts", "minVolumeRatio"};
                result = CheckFields(compound, compoundFields);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
                const auto parts = compound.FindMember("maxParts");
                if (parts.IsValid())
                {
                    result = ReadPositiveInteger(parts, out.CompoundMaxParts);
                    if (result != SettingsResult::Success)
                    {
                        return result;
                    }
                }
                return ReadOptionalNumber(compound.FindMember("minVolumeRatio"), out.CompoundMinVolumeRatio);
            }
            if (convex.IsValid())
            {
                constexpr const char* convexFields[] = {"maxVertices"};
                result = CheckFields(convex, convexFields);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
                const auto vertices = convex.FindMember("maxVertices");
                return vertices.IsValid() ? ReadPositiveInteger(vertices, out.ConvexMaxVertices) : SettingsResult::Success;
            }
            if (perBone.IsValid())
            {
                constexpr const char* perBoneFields[] = {"minWeight"};
                result = CheckFields(perBone, perBoneFields);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
                return ReadOptionalNumber(perBone.FindMember("minWeight"), out.PerBoneMinWeight);
            }
            return SettingsResult::Success;
        }
        SettingsResult ReadUtf8Text(const JsonValue& value, Container::AnsiString& out)
        {
            if (!value.IsString())
            {
                return SettingsResult::InvalidType;
            }
            const auto& text = value.AsString();
            const Container::Span<const Container::String::value_type> source{text.data(), text.size()};
            const auto measured = Asset::MeasureSkeletalNameEncoding(2, source);
            if (!measured.Succeeded() || measured.ByteCount == 0 || measured.ByteCount > 4096)
            {
                return SettingsResult::InvalidValue;
            }
            Container::VariableArray<uint8_t> bytes(measured.ByteCount);
            if (!Asset::EncodeSkeletalWireName(2, source, {bytes.data(), bytes.size()}).Succeeded())
            {
                return SettingsResult::InvalidValue;
            }
            out = Container::AnsiString(
                Container::AnsiStringView(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
            return SettingsResult::Success;
        }
        SettingsResult ReadClip(const JsonValue& clip, ClipImportSettings& out)
        {
            ClipImportSettings candidate;
            if (!clip.IsValid())
            {
                out = std::move(candidate);
                return SettingsResult::Success;
            }
            constexpr const char* fields[] = {"root_joint", "loop", "loop_threshold", "authored_fps",
                "source_fps", "time_scale", "analysis"};
            auto result = CheckFields(clip, fields);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            const auto rootJoint = clip.FindMember("root_joint");
            if (rootJoint.IsValid())
            {
                result = ReadUtf8Text(rootJoint, candidate.RootJoint);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
                candidate.Keys |= ClipKeyRootJoint;
            }
            const auto loop = clip.FindMember("loop");
            if (loop.IsValid())
            {
                if (loop.IsBoolean())
                {
                    candidate.Loop = loop.AsBool() ? ClipLoopSetting::Loop : ClipLoopSetting::Once;
                }
                else if (loop.IsString())
                {
                    constexpr const char* modes[] = {"auto", "true", "false"};
                    result = ReadEnum(loop, modes, candidate.Loop);
                    if (result != SettingsResult::Success)
                    {
                        return result;
                    }
                }
                else
                {
                    return SettingsResult::InvalidType;
                }
                candidate.Keys |= ClipKeyLoop;
            }
            struct NumberField
            {
                const char* Name;
                uint32_t Key;
                double* Value;
                bool bAllowZero;
            };
            const NumberField numbers[] = {
                {"loop_threshold", ClipKeyLoopThreshold, &candidate.LoopThreshold, true},
                {"authored_fps", ClipKeyAuthoredFps, &candidate.AuthoredFps, false},
                {"source_fps", ClipKeySourceFps, &candidate.SourceFps, false},
                {"time_scale", ClipKeyTimeScale, &candidate.TimeScale, false},
            };
            for (const auto& number : numbers)
            {
                const auto value = clip.FindMember(number.Name);
                if (!value.IsValid())
                {
                    continue;
                }
                result = ReadNumber(value, *number.Value);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
                if (number.bAllowZero ? *number.Value < 0 : *number.Value <= 0)
                {
                    return SettingsResult::InvalidValue;
                }
                candidate.Keys |= number.Key;
            }
            const auto analysis = clip.FindMember("analysis");
            if (analysis.IsValid())
            {
                result = ReadBool(analysis, candidate.bAnalysis);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
                candidate.Keys |= ClipKeyAnalysis;
            }
            constexpr uint32_t fpsKeys = ClipKeyAuthoredFps | ClipKeySourceFps;
            const uint32_t specifiedFps = candidate.Keys & fpsKeys;
            if ((specifiedFps != 0 && specifiedFps != fpsKeys) ||
                (!candidate.bAnalysis && candidate.Keys != ClipKeyAnalysis))
            {
                return SettingsResult::InvalidValue;
            }
            out = std::move(candidate);
            return SettingsResult::Success;
        }
        SettingsResult ReadSkinnedLod(const JsonValue& skinnedLod, SkinnedLodImportSettings& out)
        {
            SkinnedLodImportSettings candidate;
            if (!skinnedLod.IsValid())
            {
                out = std::move(candidate);
                return SettingsResult::Success;
            }
            constexpr const char* fields[] = {"parts", "targets", "thetaRef"};
            auto result = CheckFields(skinnedLod, fields);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            candidate.bRequested = true;
            const auto parts = skinnedLod.FindMember("parts");
            if (parts.IsValid())
            {
                if (!parts.IsArray())
                {
                    return SettingsResult::InvalidType;
                }
                if (parts.GetArraySize() != 2)
                {
                    return SettingsResult::InvalidValue;
                }
                uint32_t limits[2] = {};
                for (size_t index = 0; index < 2; ++index)
                {
                    double value = 0;
                    result = ReadNumber(parts.GetArrayElement(index), value);
                    if (result != SettingsResult::Success)
                    {
                        return result;
                    }
                    if (value < 1 || value > MaximumSkinnedLodParts || std::floor(value) != value)
                    {
                        return SettingsResult::InvalidValue;
                    }
                    limits[index] = static_cast<uint32_t>(value);
                }
                if (limits[0] > limits[1])
                {
                    return SettingsResult::InvalidValue;
                }
                candidate.MinParts = limits[0];
                candidate.MaxParts = limits[1];
            }
            const auto targets = skinnedLod.FindMember("targets");
            if (targets.IsValid())
            {
                if (!targets.IsArray())
                {
                    return SettingsResult::InvalidType;
                }
                if (targets.GetArraySize() == 0 || targets.GetArraySize() > MaximumSkinnedLodTargets)
                {
                    return SettingsResult::InvalidValue;
                }
                candidate.Targets.clear();
                candidate.Targets.reserve(targets.GetArraySize());
                for (size_t index = 0; index < targets.GetArraySize(); ++index)
                {
                    double value = 0;
                    result = ReadNumber(targets.GetArrayElement(index), value);
                    if (result != SettingsResult::Success)
                    {
                        return result;
                    }
                    if (value <= 0 || value > 1 || (index == 0 ? value != 1 : value >= candidate.Targets.back()))
                    {
                        return SettingsResult::InvalidValue;
                    }
                    candidate.Targets.push_back(value);
                }
            }
            const auto thetaRef = skinnedLod.FindMember("thetaRef");
            if (thetaRef.IsValid())
            {
                result = ReadNumber(thetaRef, candidate.ThetaRef);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
                if (candidate.ThetaRef <= 0 || candidate.ThetaRef > 3.141592653589793)
                {
                    return SettingsResult::InvalidValue;
                }
            }
            out = std::move(candidate);
            return SettingsResult::Success;
        }
        SettingsResult ReadSurfaceSamples(const JsonValue& surfaceSamples, SurfaceSampleImportSettings& out)
        {
            SurfaceSampleImportSettings candidate;
            if (!surfaceSamples.IsValid())
            {
                out = candidate;
                return SettingsResult::Success;
            }
            constexpr const char* fields[] = {"count"};
            auto result = CheckFields(surfaceSamples, fields);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            candidate.bRequested = true;
            const auto count = surfaceSamples.FindMember("count");
            if (count.IsValid())
            {
                double value = 0;
                result = ReadNumber(count, value);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
                if (value < 1 || value > Skeletal::MaximumSurfaceSampleCount || std::floor(value) != value)
                {
                    return SettingsResult::InvalidValue;
                }
                candidate.Count = static_cast<uint32_t>(value);
            }
            out = candidate;
            return SettingsResult::Success;
        }
        SettingsResult CheckMeta(const JsonValue& meta)
        {
            if (!meta.IsValid())
            {
                return SettingsResult::Success;
            }
            constexpr const char* fields[] = {"generator", "seed", "note"};
            const auto result = CheckFields(meta, fields);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            for (const char* name : {"generator", "note"})
            {
                const auto value = meta.FindMember(name);
                if (value.IsValid() && !value.IsString())
                {
                    return SettingsResult::InvalidType;
                }
            }
            const auto seed = meta.FindMember("seed");
            if (seed.IsValid())
            {
                double value = 0;
                const auto seedResult = ReadNumber(seed, value);
                if (seedResult != SettingsResult::Success)
                {
                    return seedResult;
                }
                if (value < 0 || value > 9007199254740991.0 || std::floor(value) != value)
                {
                    return SettingsResult::InvalidValue;
                }
            }
            return SettingsResult::Success;
        }

        SettingsResult ReadAudioNumber(const JsonValue& value, double minimum, double maximum, double& out)
        {
            if (!value.IsValid())
            {
                return SettingsResult::Success;
            }
            const auto result = ReadNumber(value, out);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            return out < minimum || out > maximum ? SettingsResult::InvalidValue : SettingsResult::Success;
        }

        SettingsResult ReadAudioTrim(const JsonValue& trim, AudioTrimSettings& out)
        {
            constexpr const char* fields[] = {"threshold_db", "min_keep_ms", "fade_ms"};
            auto result = CheckFields(trim, fields);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            const auto threshold = trim.FindMember("threshold_db");
            if (!threshold.IsValid())
            {
                return SettingsResult::InvalidValue;
            }
            result = ReadNumber(threshold, out.ThresholdDb);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            if (out.ThresholdDb < -120 || out.ThresholdDb >= 0)
            {
                return SettingsResult::InvalidValue;
            }
            result = ReadAudioNumber(trim.FindMember("min_keep_ms"), 0, 600000, out.MinKeepMs);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            return ReadAudioNumber(trim.FindMember("fade_ms"), 0, 10000, out.FadeMs);
        }

        SettingsResult ReadAudioNormalize(const JsonValue& normalize, AudioNormalizeSettings& out)
        {
            constexpr const char* fields[] = {"target_lufs", "true_peak_db"};
            auto result = CheckFields(normalize, fields);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            const auto target = normalize.FindMember("target_lufs");
            if (!target.IsValid())
            {
                return SettingsResult::InvalidValue;
            }
            result = ReadAudioNumber(target, -70, 0, out.TargetLufs);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            return ReadAudioNumber(normalize.FindMember("true_peak_db"), -60, 0, out.TruePeakDb);
        }

        SettingsResult ReadAudioFrame(const JsonValue& value, uint64_t& out)
        {
            if (!value.IsNumber())
            {
                return SettingsResult::InvalidType;
            }
            // 小数が double への丸めで整数になる場合も拒否する。
            const double frame = value.AsNumber();
            if (!value.IsIntegerLiteral() || frame < 0 || frame > 9007199254740991.0)
            {
                return SettingsResult::InvalidValue;
            }
            out = static_cast<uint64_t>(frame);
            return SettingsResult::Success;
        }

        SettingsResult ReadAudioLoop(const JsonValue& loop, AudioLoopSettings& out)
        {
            constexpr const char* fields[] = {"mode", "start_frames", "end_frames", "crossfade_ms"};
            auto result = CheckFields(loop, fields);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            const auto mode = loop.FindMember("mode");
            if (!mode.IsValid())
            {
                return SettingsResult::InvalidValue;
            }
            constexpr const char* modes[] = {"none", "smpl", "manual", "auto"};
            result = ReadEnum(mode, modes, out.Mode);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            const auto start = loop.FindMember("start_frames");
            const auto end = loop.FindMember("end_frames");
            const bool bManual = out.Mode == AudioLoopMode::Manual;
            if (start.IsValid() != bManual || end.IsValid() != bManual)
            {
                return SettingsResult::InvalidValue;
            }
            if (bManual)
            {
                result = ReadAudioFrame(start, out.StartFrame);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
                result = ReadAudioFrame(end, out.EndFrame);
                if (result != SettingsResult::Success)
                {
                    return result;
                }
                if (out.StartFrame >= out.EndFrame)
                {
                    return SettingsResult::InvalidValue;
                }
            }
            const double maximum = out.Mode == AudioLoopMode::None ? 0 : 60000;
            return ReadAudioNumber(loop.FindMember("crossfade_ms"), 0, maximum, out.CrossfadeMs);
        }

        SettingsResult ReadAudioCategory(const JsonValue& value, AudioImportCategory& out)
        {
            constexpr const char* names[] = {"", "sfx", "ambience", "footstep", "music", "ui"};
            const auto result = ReadEnum(value, names, out);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            return out == AudioImportCategory::Unspecified ? SettingsResult::InvalidValue : SettingsResult::Success;
        }

        SettingsResult ReadAudio(const JsonValue& audio, AudioImportSettings& out)
        {
            if (!audio.IsValid())
            {
                return SettingsResult::Success;
            }
            constexpr const char* fields[] = {"category", "gain_db", "mono_downmix", "trim", "normalize", "loop", "meta"};
            auto result = CheckFields(audio, fields);
            if (result != SettingsResult::Success)
            {
                return result;
            }
            const auto read = [&](const JsonValue& value, AudioImportKey key, auto& target, auto parse)
            {
                if (result != SettingsResult::Success || !value.IsValid())
                {
                    return;
                }
                result = parse(value, target);
                if (result == SettingsResult::Success)
                {
                    out.Keys |= key;
                }
            };
            read(audio.FindMember("category"), AudioKeyCategory, out.Category, ReadAudioCategory);
            read(audio.FindMember("gain_db"), AudioKeyGainDb, out.GainDb, [](const JsonValue& value, double& gain)
            {
                return ReadAudioNumber(value, -120, 120, gain);
            });
            read(audio.FindMember("mono_downmix"), AudioKeyMonoDownmix, out.bMonoDownmix, ReadBool);
            read(audio.FindMember("trim"), AudioKeyTrim, out.Trim, ReadAudioTrim);
            read(audio.FindMember("normalize"), AudioKeyNormalize, out.Normalize, ReadAudioNormalize);
            read(audio.FindMember("loop"), AudioKeyLoop, out.Loop, ReadAudioLoop);

            const auto meta = audio.FindMember("meta");
            if (result != SettingsResult::Success || !meta.IsValid())
            {
                return result;
            }
            constexpr const char* metaFields[] = {"source", "conversion"};
            result = CheckFields(meta, metaFields);
            read(meta.FindMember("source"), AudioKeyMetaSource, out.MetaSource, ReadUtf8Text);
            read(meta.FindMember("conversion"), AudioKeyMetaConversion, out.MetaConversion, ReadUtf8Text);
            return result;
        }
    } // namespace

    static SettingsResult CheckSettingsHeader(const JsonValue& root, bool bAllowMaterials)
    {
        if (!root.IsObject())
        {
            return SettingsResult::InvalidRoot;
        }
        constexpr const char* fields[] = {"version", "meta", "units", "axes", "origin", "mesh",
            "repair", "lod", "material", "collision", "clip", "audio", "skinnedLod", "surfaceSamples", "materials"};
        auto result = CheckFields(root, fields, bAllowMaterials ? 15 : 14);
        if (result != SettingsResult::Success)
        {
            return result;
        }
        const auto version = root.FindMember("version");
        if (!version.IsNumber() || version.AsNumber() != ImportSettingsSchemaVersion)
        {
            return SettingsResult::InvalidVersion;
        }
        return SettingsResult::Success;
    }

    static SettingsResult ParseGeometrySettings(const JsonValue& root, ImportSettings& outSettings, bool bDocument)
    {
        auto result = CheckSettingsHeader(root, bDocument);
        if (result != SettingsResult::Success)
        {
            return result;
        }
        ImportSettings candidate;
        result = ReadUnits(root.FindMember("units"), candidate);
        if (result != SettingsResult::Success)
        {
            return result;
        }
        result = ReadAxes(root.FindMember("axes"), candidate);
        if (result != SettingsResult::Success)
        {
            return result;
        }
        result = ReadOrigin(root.FindMember("origin"), candidate);
        if (result != SettingsResult::Success)
        {
            return result;
        }
        result = ReadMesh(root.FindMember("mesh"), candidate);
        if (result != SettingsResult::Success)
        {
            return result;
        }
        result = ReadRepair(root.FindMember("repair"), candidate.Repair);
        if (result != SettingsResult::Success)
        {
            return result;
        }
        result = ReadLod(root.FindMember("lod"), candidate.Lod);
        if (result != SettingsResult::Success)
        {
            return result;
        }
        result = ReadCollision(root.FindMember("collision"), candidate.Collision);
        if (result != SettingsResult::Success)
        {
            return result;
        }
        result = CheckMeta(root.FindMember("meta"));
        if (result != SettingsResult::Success)
        {
            return result;
        }
        for (const char* name : {"material", "clip", "audio", "skinnedLod", "surfaceSamples"})
        {
            if (bDocument && (std::strcmp(name, "material") == 0 || std::strcmp(name, "clip") == 0 ||
                std::strcmp(name, "skinnedLod") == 0 || std::strcmp(name, "surfaceSamples") == 0))
            {
                continue;
            }
            const auto reserved = root.FindMember(name);
            if (reserved.IsValid() && (!reserved.IsObject() || reserved.GetObjectSize() != 0))
            {
                return SettingsResult::UnsupportedFeature;
            }
        }
        result = ValidateSettings(candidate);
        if (result == SettingsResult::Success)
        {
            outSettings = candidate;
        }
        return result;
    }
    SettingsResult ParseSettings(const JsonValue& root, ImportSettings& outSettings)
    {
        return ParseGeometrySettings(root, outSettings, false);
    }
    SettingsResult ParseImportSettingsDocument(const JsonValue& root, ImportSettingsDocument& out)
    {
        ImportSettingsDocument candidate;
        auto status = ParseGeometrySettings(root, candidate.Geometry, true);
        if (status != SettingsResult::Success)
        {
            return status;
        }
        status = ReadClip(root.FindMember("clip"), candidate.Clip);
        if (status != SettingsResult::Success)
        {
            return status;
        }
        status = ReadSkinnedLod(root.FindMember("skinnedLod"), candidate.SkinnedLod);
        if (status != SettingsResult::Success)
        {
            return status;
        }
        status = ReadSurfaceSamples(root.FindMember("surfaceSamples"), candidate.SurfaceSamples);
        if (status != SettingsResult::Success)
        {
            return status;
        }
        const auto material = root.FindMember("material");
        status = ParseAssetMaterialSettings(material, candidate.Profile, candidate.AssetMaterial);
        if (status != SettingsResult::Success)
        {
            return status;
        }
        candidate.bAssetMaterialSpecified = material.IsObject() && material.GetObjectSize() != 0;
        const auto overrides = root.FindMember("materials");
        if (overrides.IsValid())
        {
            if (!overrides.IsArray() || overrides.GetArraySize() > UINT32_MAX)
            {
                return SettingsResult::InvalidType;
            }
            candidate.Materials.reserve(overrides.GetArraySize());
            for (size_t index = 0; index < overrides.GetArraySize(); ++index)
            {
                MaterialOverrideSettings entry;
                status = ParseMaterialOverrideSettings(overrides.GetArrayElement(index), entry);
                if (status != SettingsResult::Success)
                {
                    return status;
                }
                candidate.Materials.push_back(std::move(entry));
            }
        }
        out = std::move(candidate);
        return SettingsResult::Success;
    }

    SettingsResult ParseAudioImportDocument(const JsonValue& root, AudioImportSettings& out)
    {
        auto result = CheckSettingsHeader(root, true);
        if (result != SettingsResult::Success)
        {
            return result;
        }
        result = CheckMeta(root.FindMember("meta"));
        if (result != SettingsResult::Success)
        {
            return result;
        }
        // 音声に適用しない節は空の場合に限って受け付ける。
        for (size_t index = 0; index < root.GetObjectSize(); ++index)
        {
            const auto& name = root.GetMemberName(index);
            if (EqualsAscii(name, "version") || EqualsAscii(name, "meta") || EqualsAscii(name, "audio"))
            {
                continue;
            }
            const auto section = root.GetMemberValue(index);
            const bool bMaterials = EqualsAscii(name, "materials");
            if (bMaterials ? !section.IsArray() : !section.IsObject())
            {
                return SettingsResult::InvalidType;
            }
            if ((bMaterials ? section.GetArraySize() : section.GetObjectSize()) != 0)
            {
                return SettingsResult::UnsupportedFeature;
            }
        }
        AudioImportSettings candidate;
        result = ReadAudio(root.FindMember("audio"), candidate);
        if (result == SettingsResult::Success)
        {
            out = std::move(candidate);
        }
        return result;
    }
} // namespace NorvesLib::Core::AssetImport
