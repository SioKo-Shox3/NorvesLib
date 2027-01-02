// 地形と配置の入力を検査し、NVNAV と World のパッケージを生成する。
#include "NavCooker.h"

#include "AssetCookOutput.h"
#include "CookOutputPaths.h"
#include "GrassFieldCooker.h"
#include "ImportCliOptions.h"
#include "NativeCookPath.h"
#include "ProvenanceSidecar.h"
#include "ScatterSpec.h"
#include "AI/Navigation/NavCookedTiles.h"
#include "AI/Navigation/NavStaticFootprints.h"
#include "AI/Navigation/NavTerrainSources.h"
#include "Asset/CookedGrassFieldFormat.h"
#include "Container/Map.h"
#include "Scene/SurfaceRegistry.h"
#include "Vegetation/GrassField.h"
#include "Vegetation/GrassFieldAsset.h"
#include "Vegetation/GrassSpecies.h"

#include <array>
#include <chrono>
#include <cmath>
#include <stdexcept>

namespace NorvesLib::Tools::AssetCook
{
    namespace Detail
    {
        // 定義は SingleAssetCook.cpp にある。
        bool ValidateSingleCookOutputs(const std::filesystem::path& package, const std::filesystem::path& manifest,
                                       std::filesystem::path& packagePath, std::filesystem::path& manifestPath,
                                       std::string& error);
        bool GuardSingleCookInputs(const std::filesystem::path& packagePath, const std::filesystem::path& manifestPath,
                                   AssetKind kind, const Core::Container::VariableArray<std::filesystem::path>& inputs,
                                   std::string& error);
    }

    namespace
    {
        namespace AI = Modules::AI;
        namespace Asset = Core::Asset;
        namespace Veg = Core::Vegetation;
        using Core::Container::AnsiString;
        using Core::Container::Span;
        using Core::Container::VariableArray;
        using Core::JsonValue;
        using Path = std::filesystem::path;
        using Bytes = VariableArray<uint8_t>;

        struct InputError : std::runtime_error
        {
            using std::runtime_error::runtime_error;
        };

        Bytes ReadBytes(const Path& path)
        {
            Bytes bytes;
            std::string detail;
            if (!Detail::ReadSkeletalBinaryFile(path, bytes, detail))
            {
                throw InputError("入力を読み込めません: " + Detail::DescribeCookPath(path));
            }
            return bytes;
        }

        Core::JsonDocument ParseJson(const Path& path, Span<const uint8_t> bytes)
        {
            if (bytes.size() >= 3 && std::memcmp(bytes.data(), "\xef\xbb\xbf", 3) == 0)
            {
                bytes = {bytes.data() + 3, bytes.size() - 3};
            }
            Core::JsonDocument doc;
            if (!Core::JsonDocument::TryParseUtf8(bytes, doc))
            {
                throw InputError("UTF-8 の JSON を解析できません: " + Detail::DescribeCookPath(path));
            }
            return doc;
        }

        AnsiString Utf8(const Core::Container::String& text)
        {
            const Span<const Core::Container::String::value_type> units{text.data(), text.size()};
            const auto size = Asset::MeasureSkeletalNameEncoding(2, units);
            if (!size.Succeeded())
            {
                throw InputError("文字列には NUL を含まない Unicode を指定してください");
            }
            Bytes bytes(size.ByteCount);
            if (!Asset::EncodeSkeletalWireName(2, units, bytes).Succeeded())
            {
                throw InputError("文字列を UTF-8 に変換できません");
            }
            AnsiString result;
            result.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            return result;
        }

        void CheckKeys(JsonValue object, std::initializer_list<const char*> allowed,
                       std::initializer_list<const char*> extra = {})
        {
            if (!object.IsObject())
            {
                throw InputError("設定には JSON オブジェクトが必要です");
            }
            for (size_t i = 0; i < object.GetObjectSize(); ++i)
            {
                const auto& name = object.GetMemberName(i);
                const auto matches = [&](const char* key) { return ScatterSpecInput::KeyEquals(name, key); };
                if (std::none_of(allowed.begin(), allowed.end(), matches) && std::none_of(extra.begin(), extra.end(), matches))
                {
                    throw InputError("未知のキーです: " + Detail::ToStdString(Utf8(name)));
                }
                for (size_t j = 0; j < i; ++j)
                {
                    if (name == object.GetMemberName(j))
                    {
                        throw InputError("キーが重複しています: " + Detail::ToStdString(Utf8(name)));
                    }
                }
            }
        }

        void CheckVersion(JsonValue root)
        {
            const auto version = root.FindMember("version");
            if (!version.IsNumber() || version.AsNumber() != 0)
            {
                throw InputError("version には 0 を指定してください");
            }
        }

        AnsiString Text(JsonValue object, const char* key)
        {
            const auto value = object.FindMember(key);
            if (!value.IsString() || value.AsString().empty())
            {
                throw InputError(std::string(key) + " には空でない文字列が必要です");
            }
            return Utf8(value.AsString());
        }

        Path RelativePath(const AnsiString& text)
        {
            const auto* begin = reinterpret_cast<const char8_t*>(text.data());
            Path path(begin, begin + text.size());
            if (path.has_root_path())
            {
                throw InputError("参照先には相対パスを指定してください: " + Detail::ToStdString(text));
            }
            return path;
        }

        float ReadFloat(JsonValue value, const char* key)
        {
            const double number = value.AsNumber();
            if (!value.IsNumber() || !std::isfinite(number) || std::abs(number) > std::numeric_limits<float>::max())
            {
                throw InputError(std::string(key) + " には有限の数値が必要です");
            }
            return static_cast<float>(number);
        }

        template<size_t N>
        std::array<float, N> ReadVector(JsonValue object, const char* key)
        {
            const auto array = object.FindMember(key);
            if (!array.IsArray() || array.GetArraySize() != N)
            {
                throw InputError(std::string(key) + " の要素数が正しくありません");
            }
            std::array<float, N> values;
            for (size_t i = 0; i < N; ++i)
            {
                values[i] = ReadFloat(array.GetArrayElement(i), key);
            }
            return values;
        }

        Math::Vector3 ReadVec3(JsonValue object, const char* key)
        {
            const auto v = ReadVector<3>(object, key);
            return {v[0], v[1], v[2]};
        }

        void ReadProfile(JsonValue profile, AI::NavBakeInput& bake, AI::NavGrassCostSettings& grass)
        {
            CheckKeys(profile, {"cell_size_m", "tile_cells", "max_walkable_slope_deg", "absolute_max_slope_deg",
                                "cliff_step_height_m",
                                "shallow_water_depth_m", "deep_water_depth_m", "grass_reference_height_m"});
            const auto tile = profile.FindMember("tile_cells");
            const double n = tile.AsNumber();
            if (!tile.IsNumber() || !(n >= 1 && n <= 1024) || n != std::floor(n))
            {
                throw InputError("tile_cells は 1..1024 の整数で指定してください");
            }
            bake.Grid.TileCells = static_cast<uint32_t>(n);
            auto number = [&](const char* key) { return ReadFloat(profile.FindMember(key), key); };
            bake.Grid.CellSize = number("cell_size_m");
            grass.ReferenceHeightMeters = number("grass_reference_height_m");
            if (bake.Grid.CellSize <= 0)
            {
                throw InputError("cell_size_m は正の数値で指定してください");
            }
            auto& s = bake.Settings;
            const auto walkable = profile.FindMember("max_walkable_slope_deg");
            s.MaxWalkableSlopeDegrees = ReadFloat(walkable, "max_walkable_slope_deg");
            if (profile.HasMember("absolute_max_slope_deg"))
            {
                constexpr double verticalDegrees = 90.0;
                const auto absolute = profile.FindMember("absolute_max_slope_deg");
                if (!absolute.IsNumber() || !std::isfinite(absolute.AsNumber()) ||
                    absolute.AsNumber() < walkable.AsNumber() || absolute.AsNumber() > verticalDegrees)
                {
                    throw InputError("absolute_max_slope_deg には max_walkable_slope_deg 以上、90 以下の有限の数値を指定してください");
                }
                s.AbsoluteMaxSlopeDegrees = static_cast<float>(absolute.AsNumber());
            }
            s.CliffStepHeight = number("cliff_step_height_m");
            s.ShallowWaterDepth = number("shallow_water_depth_m");
            s.DeepWaterDepth = number("deep_water_depth_m");
            if (s.MaxWalkableSlopeDegrees < 0 || s.CliffStepHeight < 0 || s.ShallowWaterDepth < 0 || s.DeepWaterDepth < 0)
            {
                throw InputError("傾斜・段差・水深のしきい値には 0 以上の数値を指定してください");
            }
        }

        void LoadTerrain(const Path& specPath, JsonValue reference, Span<const uint8_t> spec,
                         Asset::CookedTerrainData& terrain, NavCookResult& result)
        {
            CheckKeys(reference, {"path", "cooked_hash"});
            const auto path = Text(reference, "path");
            (void)RelativePath(path);
            const auto hashText = Text(reference, "cooked_hash");
            uint64_t recorded = 0;
            const auto end = hashText.data() + hashText.size();
            const auto parsed = std::from_chars(hashText.data(), end, recorded, 16);
            if (hashText.size() != 16 || parsed.ec != std::errc{} || parsed.ptr != end)
            {
                throw InputError("地形の cooked_hash は16桁の16進数で指定してください");
            }
            VariableArray<Path> inputs;
            AnsiString error;
            if (!ScatterSpecInput::LoadTerrain(specPath, path, recorded, terrain, result.SourceTerrainHash, inputs, error) ||
                !ScatterSpecInput::SourceHash(spec, result.SourceTerrainHash, inputs, result.SourceHash, error))
            {
                throw InputError(error.c_str());
            }
        }

        // 追加の各入力は長さを先に混ぜる。配置 spec は入れ子の依存も含む cook 元のハッシュで表す。
        void MixHashWord(uint64_t& hash, uint64_t word)
        {
            for (unsigned shift = 0; shift < 64; shift += 8)
            {
                hash = (hash ^ static_cast<uint8_t>(word >> shift)) * Asset::AssetPackageFormatV1::Fnv1a64Prime;
            }
        }

        void MixFile(uint64_t& hash, Span<const uint8_t> bytes)
        {
            MixHashWord(hash, bytes.size());
            for (uint8_t byte : bytes)
            {
                hash = (hash ^ byte) * Asset::AssetPackageFormatV1::Fnv1a64Prime;
            }
        }

        template<class Result>
        Bytes ReadOrCook(const Path& path, const char* extension,
                         bool (*cook)(const Path&, Result&, AnsiString&), uint64_t& sourceHash)
        {
            if (path.extension() == extension)
            {
                auto bytes = ReadBytes(path);
                MixFile(sourceHash, bytes);
                return bytes;
            }
            Result result;
            AnsiString error;
            if (!cook(path, result, error))
            {
                throw InputError(error.c_str());
            }
            MixHashWord(sourceHash, sizeof(result.SourceHash));
            MixHashWord(sourceHash, result.SourceHash);
            return std::move(result.Bytes);
        }

        Core::Container::TUniquePtr<Veg::GrassField> LoadGrass(const Path& dir, JsonValue grass, NavCookResult& result)
        {
            CheckKeys(grass, {"path", "species_table"});
            const auto bytes = ReadOrCook(dir / RelativePath(Text(grass, "path")), ".nvgfld", CookGrassFieldSpecFile, result.SourceHash);
            const auto parsed = Asset::ParseCookedGrassField(Asset::AssetBlob::CopyBytes(bytes));
            if (!parsed.Succeeded())
            {
                throw InputError("草の場の NVGFLD を解析できません");
            }
            Veg::GrassSpeciesTable table;
            if (grass.HasMember("species_table"))
            {
                const auto path = dir / RelativePath(Text(grass, "species_table"));
                MixFile(result.SourceHash, ReadBytes(path));
                AnsiString pathText;
                Core::Container::String reason;
                if (!Detail::EncodeCookPathUtf8(path, pathText) || !Veg::TryLoadGrassSpeciesTable(pathText.c_str(), table, &reason))
                {
                    throw InputError("草の種別表を読み込めません: " + Detail::DescribeCookPath(path));
                }
            }
            Core::Container::String missing;
            auto field = Veg::BuildGrassFieldFromCooked(parsed.Field, table, missing);
            if (!field)
            {
                throw InputError("NVGFLD から草の場を構築できません");
            }
            if (!missing.empty())
            {
                result.MissingGrassSpecies = Utf8(missing);
            }
            return field;
        }

        AI::ENavStaticShape ReadShape(JsonValue value)
        {
            const auto shape = Text(value, "shape");
            if (shape == "box")
            {
                return AI::ENavStaticShape::Box;
            }
            if (shape == "sphere")
            {
                return AI::ENavStaticShape::Sphere;
            }
            if (shape == "capsule")
            {
                return AI::ENavStaticShape::Capsule;
            }
            throw InputError("コライダーの shape は sphere・box・capsule のいずれかを指定してください");
        }

        Math::Quaternion ReadRotation(JsonValue value, const char* key, bool bNormalize)
        {
            const auto q = ReadVector<4>(value, key);
            if (!bNormalize)
            {
                return {q[0], q[1], q[2], q[3]};
            }
            // G12 の配置は物理の読み手と同じく、単精度の成分から倍精度で長さを求める。
            double squared = 0.0;
            for (float component : q)
            {
                squared += double(component) * component;
            }
            if (squared <= 0.0 || !std::isfinite(squared))
            {
                throw InputError("rotation の長さには有限の正数が必要です");
            }
            const double length = std::sqrt(squared);
            return {static_cast<float>(q[0] / length), static_cast<float>(q[1] / length),
                    static_cast<float>(q[2] / length), static_cast<float>(q[3] / length)};
        }

        void CheckPlacementSurface(JsonValue surface)
        {
            if (!surface.IsValid() || (surface.IsIntegerLiteral() && surface.AsNumber() >= 0 && surface.AsNumber() <= 255))
            {
                return;
            }
            const auto& name = surface.AsString();
            if (surface.IsString() && !name.empty() && name.size() <= Core::Scene::SurfaceRegistry::MaximumNameBytes &&
                std::all_of(name.begin(), name.end(), [](auto ch)
                {
                    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                           (ch >= '0' && ch <= '9') || ch == '_';
                }))
            {
                return;
            }
            throw InputError("surface には 0..255 の整数か、英数字と下線からなる有効な表面名を指定してください");
        }

        void ReadNavOwner(JsonValue value, AI::NavStaticCollider& collider)
        {
            const auto owner = Text(value, "owner");
            if (owner != "entity" && owner != "detached")
            {
                throw InputError("コライダーの owner は entity または detached を指定してください");
            }
            collider.bHasEntity = owner == "entity";
            const std::initializer_list<const char*> entityKeys = {"local_position", "local_rotation"};
            const auto extra = collider.bHasEntity ? entityKeys : std::initializer_list<const char*>{};
            switch (collider.Shape)
            {
            case AI::ENavStaticShape::Box:
                CheckKeys(value, {"owner", "shape", "position", "rotation", "scale", "half_extents"}, extra);
                break;
            case AI::ENavStaticShape::Capsule:
                CheckKeys(value, {"owner", "shape", "position", "rotation", "scale", "radius", "half_height"}, extra);
                break;
            case AI::ENavStaticShape::Sphere:
                CheckKeys(value, {"owner", "shape", "position", "rotation", "scale", "radius"}, extra);
                break;
            }
            if (value.HasMember("local_position"))
            {
                collider.LocalPose.position = ReadVec3(value, "local_position");
            }
            if (value.HasMember("local_rotation"))
            {
                collider.LocalPose.rotation = ReadRotation(value, "local_rotation", false);
            }
        }

        void AppendCollider(JsonValue value, bool bPlacement, VariableArray<AI::NavObstacleFootprint>& footprints)
        {
            AI::NavStaticCollider collider;
            collider.Shape = ReadShape(value);
            if (bPlacement)
            {
                CheckPlacementSurface(value.FindMember("surface"));
            }
            else
            {
                ReadNavOwner(value, collider);
            }

            auto& transform = collider.WorldTransform;
            transform.position = ReadVec3(value, "position");
            if (value.HasMember("rotation"))
            {
                transform.rotation = ReadRotation(value, "rotation", bPlacement);
            }
            if (value.HasMember("scale"))
            {
                transform.scale = ReadVec3(value, "scale");
                if (bPlacement && (transform.scale.x <= 0 || transform.scale.y <= 0 || transform.scale.z <= 0))
                {
                    throw InputError("配置の scale には各成分が正の値を指定してください");
                }
            }
            if (collider.Shape == AI::ENavStaticShape::Box)
            {
                collider.HalfExtents = ReadVec3(value, bPlacement ? "halfExtents" : "half_extents");
            }
            else
            {
                collider.Radius = ReadFloat(value.FindMember("radius"), "radius");
                if (collider.Shape == AI::ENavStaticShape::Capsule)
                {
                    const char* key = bPlacement ? "halfHeight" : "half_height";
                    collider.CapsuleHalfHeight = ReadFloat(value.FindMember(key), key);
                }
            }
            if (!AI::AppendNavColliderFootprint(collider, footprints))
            {
                throw InputError("コライダーの寸法または変換が不正です");
            }
        }

        using ScatterSources = Core::Container::Map<AnsiString, Path>;

        ScatterSources ReadScatterSources(const Path& dir, JsonValue sources)
        {
            ScatterSources result;
            if (sources.IsValid() && !sources.IsObject())
            {
                throw InputError("scatter_sources には散布名と相対パスの対応を指定してください");
            }
            for (size_t i = 0; i < sources.GetObjectSize(); ++i)
            {
                const auto& name = sources.GetMemberName(i);
                const auto value = sources.GetMemberValue(i);
                if (name.empty() || !value.IsString() || value.AsString().empty())
                {
                    throw InputError("scatter_sources の散布名とパスには空でない文字列が必要です");
                }
                if (!result.emplace(Utf8(name), dir / RelativePath(Utf8(value.AsString()))).second)
                {
                    throw InputError("scatter_sources の散布名が重複しています");
                }
            }
            return result;
        }

        Asset::CookedScatterData LoadScatter(const Path& path, uint64_t& sourceHash)
        {
            const auto bytes = ReadOrCook(path, ".nvsct", CookScatterSpecFile, sourceHash);
            auto parsed = Asset::ParseCookedScatter(Asset::AssetBlob::CopyBytes(bytes));
            if (!parsed.Succeeded())
            {
                throw InputError("散布の NVSCT を解析できません: " + Detail::DescribeCookPath(path));
            }
            return std::move(parsed.Scatter);
        }

        Core::Streaming::StreamingBounds ReadCellBounds(JsonValue bounds)
        {
            if (!bounds.IsArray() || bounds.GetArraySize() != 4)
            {
                throw InputError("G12 の配置を参照するときは、cell_bounds_xz にその配置を中身に持つセルの水平の範囲 [minX, minZ, maxX, maxZ] を指定してください");
            }
            const auto readAxis = [&](size_t axis, float& min, float& max)
            {
                const auto low = bounds.GetArrayElement(axis);
                const auto high = bounds.GetArrayElement(axis + 2);
                min = ReadFloat(low, "cell_bounds_xz");
                max = ReadFloat(high, "cell_bounds_xz");
                if (low.AsNumber() >= high.AsNumber() || min >= max)
                {
                    throw InputError("cell_bounds_xz の各軸は最小値が最大値より小さく、単精度でもその大小関係を保つ必要があります");
                }
            };
            Core::Streaming::StreamingBounds result{{0, 0, 0}, {0, 0, 0}};
            readAxis(0, result.Min.x, result.Max.x);
            readAxis(1, result.Min.z, result.Max.z);
            return result;
        }

        void AppendPlacementScatter(JsonValue value, const ScatterSources& sources, const Core::Streaming::StreamingBounds& cellBounds,
                                    VariableArray<AI::NavObstacleFootprint>& footprints, uint64_t& sourceHash)
        {
            const auto name = Text(value, "name");
            AI::NavScatterColliderOverride entry;
            entry.CellBounds = cellBounds;
            entry.Species = Text(value, "species");
            entry.Shape = ReadShape(value);
            if (entry.Shape == AI::ENavStaticShape::Box)
            {
                throw InputError("散布の shape は sphere または capsule を指定してください");
            }
            entry.Radius = ReadFloat(value.FindMember("radius"), "radius");
            if (entry.Shape == AI::ENavStaticShape::Capsule)
            {
                entry.HalfHeight = ReadFloat(value.FindMember("halfHeight"), "halfHeight");
            }
            if (value.HasMember("centerHeight"))
            {
                entry.CenterHeight = ReadFloat(value.FindMember("centerHeight"), "centerHeight");
            }
            const auto found = sources.find(name);
            if (found == sources.end())
            {
                throw InputError("散布 " + Detail::ToStdString(name) + " の NVSCT を statics の scatter_sources で指定してください");
            }
            uint32_t appended = 0;
            if (!AI::AppendNavScatterOverrideFootprints(LoadScatter(found->second, sourceHash), entry, footprints, appended))
            {
                throw InputError("散布 " + Detail::ToStdString(name) + " の種または上書きした衝突形状が不正です");
            }
        }

        void LoadStatics(const Path& dir, JsonValue reference, VariableArray<AI::NavObstacleFootprint>& footprints,
                         uint64_t& sourceHash)
        {
            CheckKeys(reference, {"path", "scatter_sources", "cell_bounds_xz"});
            const auto sources = ReadScatterSources(dir, reference.FindMember("scatter_sources"));
            const auto path = dir / RelativePath(Text(reference, "path"));
            const auto bytes = ReadBytes(path);
            MixFile(sourceHash, bytes);
            const auto doc = ParseJson(path, bytes);
            const auto root = doc.GetRoot();
            const auto format = root.FindMember("format");
            const bool bPlacement = format.IsValid();
            Core::Streaming::StreamingBounds cellBounds;
            if (bPlacement)
            {
                if (!format.IsString() || format.AsString() != "norves.static-colliders.v1")
                {
                    throw InputError("配置の format は norves.static-colliders.v1 を指定してください");
                }
                cellBounds = ReadCellBounds(reference.FindMember("cell_bounds_xz"));
            }
            else
            {
                if (reference.HasMember("cell_bounds_xz"))
                {
                    throw InputError("cell_bounds_xz は G12 の配置の参照にだけ指定できます");
                }
                CheckKeys(root, {"version", "colliders", "scatter"});
                CheckVersion(root);
            }
            for (const char* key : {"colliders", "scatter"})
            {
                const auto array = root.FindMember(key);
                if (array.IsValid() && !array.IsArray())
                {
                    throw InputError(std::string(key) + " には配列が必要です");
                }
            }
            const auto colliders = root.FindMember("colliders");
            for (size_t i = 0; i < colliders.GetArraySize(); ++i)
            {
                AppendCollider(colliders.GetArrayElement(i), bPlacement, footprints);
            }
            const auto scatter = root.FindMember("scatter");
            for (size_t i = 0; i < scatter.GetArraySize(); ++i)
            {
                const auto ref = scatter.GetArrayElement(i);
                if (bPlacement)
                {
                    AppendPlacementScatter(ref, sources, cellBounds, footprints, sourceHash);
                }
                else
                {
                    CheckKeys(ref, {"path"});
                    const auto scatterPath = path.parent_path() / RelativePath(Text(ref, "path"));
                    AI::AppendNavScatterFootprints(LoadScatter(scatterPath, sourceHash), footprints);
                }
            }
        }

        struct TileRange
        {
            int64_t Begin;
            int64_t End;
        };

        TileRange CoveredAxis(double origin, double length, double tileSize, JsonValue bounds, size_t axis)
        {
            double low = 0;
            double high = length;
            if (bounds.IsValid())
            {
                const auto min = bounds.GetArrayElement(axis);
                const auto max = bounds.GetArrayElement(axis + 2);
                if (!min.IsNumber() || !max.IsNumber() || !std::isfinite(min.AsNumber()) ||
                    !std::isfinite(max.AsNumber()) || min.AsNumber() >= max.AsNumber())
                {
                    throw InputError("bounds_xz の各軸は有限で、最小値が最大値より小さい必要があります");
                }
                low = std::max(low, min.AsNumber() - origin);
                high = std::min(high, max.AsNumber() - origin);
            }
            if (low >= high)
            {
                throw InputError("bounds_xz と地形が重なっていません");
            }
            const double begin = std::floor(low / tileSize);
            const double end = std::ceil(high / tileSize);
            if (end > static_cast<double>(INT32_MAX) + 1 || begin >= end)
            {
                throw InputError("ナビのタイル座標が表現できる範囲を超えています");
            }
            return {static_cast<int64_t>(begin), static_cast<int64_t>(end)};
        }

        void BakeTiles(const Asset::CookedTerrainData& terrain, JsonValue bounds, AI::NavBakeInput& bake, NavCookResult& result)
        {
            if (bounds.IsValid() && (!bounds.IsArray() || bounds.GetArraySize() != 4))
            {
                throw InputError("bounds_xz は [minX, minZ, maxX, maxZ] で指定してください");
            }
            bake.Grid.OriginX = static_cast<float>(terrain.OriginX);
            bake.Grid.OriginZ = static_cast<float>(terrain.OriginZ);
            if (bake.Grid.OriginX != terrain.OriginX || bake.Grid.OriginZ != terrain.OriginZ)
            {
                throw InputError("地形の原点をナビの格子座標で正確に表せません");
            }
            const double tileSize = static_cast<double>(bake.Grid.CellSize) * bake.Grid.TileCells;
            const double spacing = terrain.CellSizeM;
            const auto xs = CoveredAxis(terrain.OriginX, spacing * terrain.CellCountX, tileSize, bounds, 0);
            const auto zs = CoveredAxis(terrain.OriginZ, spacing * terrain.CellCountZ, tileSize, bounds, 1);
            const auto count = static_cast<uint64_t>(xs.End - xs.Begin) * (zs.End - zs.Begin);
            if (count > UINT32_MAX)
            {
                throw InputError("タイル数が NVNAV の上限を超えています");
            }

            result.bDirectionalSlopeEnabled = bake.Settings.AbsoluteMaxSlopeDegrees > bake.Settings.MaxWalkableSlopeDegrees;
            VariableArray<AI::NavTile> tiles;
            tiles.reserve(static_cast<size_t>(count));
            const auto start = std::chrono::steady_clock::now();
            for (int64_t z = zs.Begin; z < zs.End; ++z)
            {
                for (int64_t x = xs.Begin; x < xs.End; ++x)
                {
                    bake.Tile = {static_cast<int32_t>(x), static_cast<int32_t>(z)};
                    AI::NavTile tile;
                    if (!AI::NavGridBaker::Bake(bake, tile))
                    {
                        throw InputError("ナビのタイルを焼けません: x=" + std::to_string(x) + " z=" + std::to_string(z));
                    }
                    result.CellCount += tile.GetCellCount();
                    result.BlockedCells += std::count_if(tile.Flags.begin(), tile.Flags.end(),
                        [](uint8_t flags) { return (flags & AI::kNavBlockingFlags) != 0; });
                    if (result.bDirectionalSlopeEnabled)
                    {
                        result.DirectionalCells += std::count_if(tile.Flags.begin(), tile.Flags.end(),
                            [](uint8_t flags) { return AI::HasNavFlag(flags, AI::ENavCellFlags::DirectionalSlope); });
                    }
                    result.RegionCount += tile.RegionCount;
                    tiles.push_back(std::move(tile));
                }
            }
            result.BakeMilliseconds = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - start).count();
            result.TileCount = static_cast<uint32_t>(tiles.size());
            if (AI::WriteNavTilesToCookedNav(tiles, result.SourceTerrainHash, bake.Settings, result.Bytes) !=
                Asset::CookedNavWriteStatus::Success)
            {
                throw InputError("焼いたタイルを NVNAV v0 に書き出せません");
            }
            result.PayloadHash = Asset::ComputeCookedNavFileHash(result.Bytes);
        }

        void Cook(const Path& path, NavCookResult& result)
        {
            const auto bytes = ReadBytes(path);
            const auto doc = ParseJson(path, bytes);
            const auto root = doc.GetRoot();
            CheckKeys(root, {"version", "terrain", "profile", "grass", "statics", "bounds_xz"});
            CheckVersion(root);
            AI::NavBakeInput bake;
            AI::NavGrassCostSettings grassSettings;
            ReadProfile(root.FindMember("profile"), bake, grassSettings);
            Asset::CookedTerrainData terrain;
            LoadTerrain(path, root.FindMember("terrain"), bytes, terrain, result);

            Core::Container::TUniquePtr<Veg::GrassField> grass;
            if (root.HasMember("grass"))
            {
                grass = LoadGrass(path.parent_path(), root.FindMember("grass"), result);
            }
            AI::CookedTerrainNavSource source;
            AnsiString error;
            if (!source.Initialize(terrain, grass.get(), grassSettings, error))
            {
                throw InputError(error.c_str());
            }
            result.HasGrass = grass != nullptr;
            result.HasWater = source.HasWaterLayer();
            VariableArray<AI::NavObstacleFootprint> obstacles;
            const auto statics = root.FindMember("statics");
            if (statics.IsArray())
            {
                for (size_t i = 0; i < statics.GetArraySize(); ++i)
                {
                    LoadStatics(path.parent_path(), statics.GetArrayElement(i), obstacles, result.SourceHash);
                }
            }
            else if (statics.IsValid())
            {
                LoadStatics(path.parent_path(), statics, obstacles, result.SourceHash);
            }
            result.FootprintCount = obstacles.size();
            bake.Terrain = &source;
            bake.StaticObstacles = obstacles;
            BakeTiles(terrain, root.FindMember("bounds_xz"), bake, result);
        }

        void CookCommand(int argc, char** argv)
        {
            // 引数の値は argv に借用し、二重指定と値の欠落を区別する。
            struct Option { std::string_view Name; const char* Value = nullptr; };
            Option options[] = {{"--input"}, {"--out"}, {"--manifest"}, {"--logical"}, {"--kind"},
                                {"--entry"}, {"--entry-type"}, {"--format"}, {"--variant"}};
            auto find = [&](std::string_view name) -> Option&
            {
                for (auto& option : options)
                {
                    if (name == option.Name) return option;
                }
                throw InputError("未知の引数です: " + std::string(name));
            };
            ProvenanceCliOptions provenanceOptions;
            for (int i = 1; i < argc; ++i)
            {
                const char* argumentError = nullptr;
                const auto parsed = ParseProvenanceArgument(argc, argv, i, provenanceOptions, argumentError);
                if (parsed == ImportArgumentResult::Rejected)
                {
                    throw InputError(argumentError);
                }
                if (parsed == ImportArgumentResult::Accepted)
                {
                    continue;
                }
                const std::string_view arg(argv[i]);
                const auto equals = arg.find('=');
                auto& option = find(arg.substr(0, equals));
                if (option.Value)
                {
                    throw InputError("引数が重複しています: " + std::string(option.Name));
                }
                if (equals != arg.npos)
                {
                    option.Value = argv[i] + equals + 1;
                }
                else if (i + 1 < argc && !std::string_view(argv[i + 1]).starts_with("--"))
                {
                    option.Value = argv[++i];
                }
                if (!option.Value || !*option.Value)
                {
                    throw InputError("引数の値が必要です: " + std::string(option.Name));
                }
            }
            if (!find("--variant").Value) find("--variant").Value = "default";
            for (const auto& option : options)
            {
                if (!option.Value) throw InputError("必須の引数がありません: " + std::string(option.Name));
            }
            if (std::string_view(find("--kind").Value) != "world" || std::string_view(find("--entry-type").Value) != "Nav0")
            {
                throw InputError("nvnav.v0 には --kind world と --entry-type Nav0 を指定してください");
            }

            Path inputPath, packagePath, manifestPath;
            std::string detail;
            Asset::AssetCookedReference ref;
            ref.Variant = find("--variant").Value;
            if (!Detail::MakeAbsolutePath(find("--input").Value, inputPath, detail))
            {
                throw InputError("パスまたは variant が不正です: " + detail);
            }
            if (!Detail::ValidateSingleCookOutputs(find("--out").Value, find("--manifest").Value,
                                                   packagePath, manifestPath, detail) ||
                !Detail::GuardSingleCookInputs(packagePath, manifestPath, Asset::AssetKind::World, {inputPath}, detail))
            {
                throw InputError(detail);
            }
            if (!Detail::NormalizeSkeletalManifestPath(find("--logical").Value, ref.LogicalPath, detail) ||
                !Detail::NormalizeSkeletalManifestPath(find("--entry").Value, ref.EntryName, detail) ||
                !Detail::ValidateSkeletalAsciiField(ref.Variant, detail) ||
                !Detail::MakeSkeletalCookedPackageManifestPath(packagePath, manifestPath.parent_path(), ref.CookedPackage, detail))
            {
                throw InputError("パスまたは variant が不正です: " + detail);
            }
            CookProvenance provenance;
            AnsiString error;
            if (!PrepareSingleCookProvenance(inputPath, find("--logical").Value, provenanceOptions, provenance, error))
            {
                throw InputError(error.c_str());
            }
            const auto record = std::filesystem::weakly_canonical(provenance.FilePath);
            for (const auto* output : {&packagePath, &manifestPath})
            {
                const auto path = std::filesystem::weakly_canonical(*output);
#if defined(_WIN32)
                const bool same = Detail::CookOutputPaths::SamePath(record, path);
#else
                const bool same = record == path;
#endif
                if (same || (provenance.bFilePresent && std::filesystem::exists(path) &&
                             std::filesystem::equivalent(record, path)))
                {
                    throw InputError("ナビの出力先に生成元の記録ファイルは指定できません。");
                }
            }
            NavCookResult result;
            CookProvenanceSourceGuard guard;
            if (!guard.Open(provenance, inputPath, error) || !CookNavSpecFile(inputPath, result, error))
            {
                throw InputError(error.c_str());
            }

            guard.Close();

            Bytes package;
            ref.EntryType = Asset::CookedNavFormatV0::PackageEntryType;
            if (!Detail::BuildSingleSkeletalEntryPackage(ref.EntryName, ref.EntryType, result.Bytes, package, ref.CookedHash, detail))
            {
                throw InputError("ナビのパッケージを構築できません: " + detail);
            }
            ref.Kind = Asset::AssetKind::World;
            ref.Format = Asset::CookedNavFormatV0::ManifestFormat;
            ref.EntryTypeText = "Nav0";
            ref.SourceHash = result.SourceHash;
            ref.SourceHashHex = Asset::FormatAssetHashHex(ref.SourceHash);
            ref.CookedHashHex = Asset::FormatAssetHashHex(ref.CookedHash);
            ref.CookedVersion = 0;
            ApplyCookProvenance(provenance, ref);
            if (!VerifyCookProvenanceFile(provenance, error))
            {
                throw InputError(error.c_str());
            }
            AnsiString manifest;
            if (!Detail::BuildMergedManifestJson(manifestPath, {&ref, 1}, manifest, detail) ||
                !Detail::WriteSkeletalBinaryFile(packagePath, package, detail) ||
                !Detail::WriteSkeletalTextFile(manifestPath, manifest, detail) ||
                !Detail::ValidateSkeletalManifestOutput(manifestPath, manifest, detail) ||
                !Detail::ValidatePackageOutput(packagePath, Detail::ToStdString(ref.EntryName), ref.EntryType,
                    std::vector<uint8_t>(result.Bytes.begin(), result.Bytes.end()), detail))
            {
                throw InputError("ナビのパッケージまたは manifest の出力に失敗しました: " + detail);
            }
            if (!result.MissingGrassSpecies.empty())
            {
                std::cerr << "警告: 草の種別表にない種には既定値を使いました: " << result.MissingGrassSpecies.c_str() << "\n";
            }
            std::cout << "NAV_COOKED tiles=" << result.TileCount << " cells=" << result.CellCount
                      << " blocked_cells=" << result.BlockedCells << " regions=" << result.RegionCount
                      << " footprints=" << result.FootprintCount << " water=" << (result.HasWater ? "layer" : "none")
                      << " grass=" << (result.HasGrass ? "yes" : "no") << " bytes=" << result.Bytes.size()
                      << " payload_hash=" << Asset::FormatAssetHashHex(result.PayloadHash).c_str()
                      << " source_terrain_hash=" << Asset::FormatAssetHashHex(result.SourceTerrainHash).c_str()
                      << " bake_ms=" << result.BakeMilliseconds;
            if (result.bDirectionalSlopeEnabled)
            {
                std::cout << " directional_cells=" << result.DirectionalCells;
            }
            std::cout << "\n";
        }
    }

    bool CookNavSpecFile(const std::filesystem::path& specPath, NavCookResult& out, Core::Container::AnsiString& error)
    {
        try
        {
            NavCookResult result;
            Cook(specPath, result);
            out = std::move(result);
            error.clear();
            return true;
        }
        catch (const InputError& e)
        {
            error = e.what();
        }
        catch (const std::exception&)
        {
            error = "ナビを焼けません。入力パス・格子の寸法と利用可能なメモリを確認してください";
        }
        return false;
    }

    bool RunNavCookCommand(int argc, char** argv, int& outExitCode)
    {
        for (int i = 1; i < argc; ++i)
        {
            const std::string_view arg(argv[i]);
            if (arg != "--format=nvnav.v0" &&
                !(arg == "--format" && i + 1 < argc && std::string_view(argv[i + 1]) == Asset::CookedNavFormatV0::ManifestFormat))
            {
                continue;
            }
            try
            {
                CookCommand(argc, argv);
                outExitCode = 0;
            }
            catch (const InputError& e)
            {
                std::cerr << "AssetCook error: " << e.what() << "\n";
                outExitCode = 1;
            }
            catch (const std::exception&)
            {
                std::cerr << "AssetCook error: ナビの出力に失敗しました。パスと利用可能なメモリを確認してください\n";
                outExitCode = 1;
            }
            return true;
        }
        return false;
    }
}
