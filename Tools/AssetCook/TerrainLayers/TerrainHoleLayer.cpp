// 穴に含まれる升目を行ごとにまとめ、地形の穴の表と HOL0 に同じ印を記録する。
#include "TerrainLayerRegistry.h"

#include "MeshCooker.h"
#include "TerrainMasks.h"
#include "TerrainSpecInput.h"
#include "Asset/AssetPath.h"
#include "Container/Map.h"
#include "Vegetation/ProtectionRegion.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <limits>
#include <numbers>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::JsonValue;
        using Core::Asset::CookedTerrainSurfaceHole;
        using Core::Container::AnsiString;
        using Core::Container::Map;
        using Core::Container::VariableArray;
        using TerrainSpecInput::ChildField;
        using TerrainSpecInput::FailField;
        using TerrainSpecInput::IndexedField;
        using TerrainSpecInput::ReadInteger;
        using TerrainSpecInput::ReadText;
        namespace Terrain = Core::Asset::CookedTerrainFormatV0;
        namespace Vegetation = Core::Vegetation;

        struct HolePoint
        {
            double X, Z;
        };

        struct HoleItem
        {
            CookedTerrainSurfaceHole Hole;
            Vegetation::ProtectionShape Shape = Vegetation::ProtectionShape::Circle;
            double CenterX = 0, CenterZ = 0;
            double Yaw = 0;
            double Radius = 0;
            double HalfExtentX = 0, HalfExtentZ = 0;
            VariableArray<HolePoint> Points;
            std::filesystem::path PngPath;
            uint32_t Threshold = 128;
        };

        bool ReadHoleNumber(const JsonValue& value, double& out)
        {
            const double number = value.AsNumber();
            if (!value.IsNumber() || !std::isfinite(number) || std::abs(number) > std::numeric_limits<float>::max())
            {
                return false;
            }
            out = number;
            return number == 0 || static_cast<float>(number) != 0;
        }

        bool ReadHolePair(const JsonValue& value, double& x, double& z)
        {
            return value.IsArray() && value.GetArraySize() == 2 &&
                   ReadHoleNumber(value.GetArrayElement(0), x) && ReadHoleNumber(value.GetArrayElement(1), z);
        }

        bool ReadHoleRegion(const JsonValue& item, const AnsiString& field, const std::filesystem::path& path,
                            HoleItem& out, AnsiString& error)
        {
            const auto& shape = item.FindMember("shape").AsString();
            const bool bCircle = shape == "circle";
            const bool bBox = shape == "box";
            if (!bCircle && !bBox && shape != "polygon")
            {
                return FailField(path, field + ".shape", item.FindMember("shape"),
                                 "circle、box、polygon、png のいずれかを指定してください。", error);
            }
            const char* geometry = bCircle ? "radius_m" : bBox ? "half_extents_m" : "points";
            const char* keys[] = {"name", "id", "lid", "shape", "center", geometry, "yaw_degrees"};
            if (!TerrainSpecInput::CheckObject(item, field, keys, std::size(keys) - (bCircle ? 1 : 0), path, error))
            {
                return false;
            }

            constexpr const char* PairError = "float に収まる有限の数を [x, z] の形で指定してください。";
            constexpr const char* NumberError = "float に収まる有限の数を指定してください。";
            const auto center = item.FindMember("center");
            if ((bCircle || bBox || center.IsValid()) && !ReadHolePair(center, out.CenterX, out.CenterZ))
            {
                return FailField(path, field + ".center", center, PairError, error);
            }
            const auto yaw = item.FindMember("yaw_degrees");
            if (yaw.IsValid())
            {
                double degrees;
                if (!ReadHoleNumber(yaw, degrees))
                {
                    return FailField(path, field + ".yaw_degrees", yaw, NumberError, error);
                }
                out.Yaw = std::remainder(degrees, 360.0) * (std::numbers::pi / 180.0);
            }

            const auto value = item.FindMember(geometry);
            const auto location = ChildField(field, geometry);
            if (bCircle)
            {
                out.Shape = Vegetation::ProtectionShape::Circle;
                if (!ReadHoleNumber(value, out.Radius))
                {
                    return FailField(path, location, value, NumberError, error);
                }
            }
            else if (bBox)
            {
                out.Shape = Vegetation::ProtectionShape::Box;
                if (!ReadHolePair(value, out.HalfExtentX, out.HalfExtentZ))
                {
                    return FailField(path, location, value, PairError, error);
                }
            }
            else
            {
                out.Shape = Vegetation::ProtectionShape::Polygon;
                if (!value.IsArray())
                {
                    return FailField(path, location, value, "頂点の配列を指定してください。", error);
                }
                out.Points.resize(value.GetArraySize());
                for (size_t i = 0; i < out.Points.size(); ++i)
                {
                    auto& point = out.Points[i];
                    if (!ReadHolePair(value.GetArrayElement(i), point.X, point.Z))
                    {
                        return FailField(path, IndexedField(location, i), value.GetArrayElement(i), PairError, error);
                    }
                }
            }

            // ProtectionRegion は座標が float で、広い地形では境界上の升目を落とすため、形の検査にだけ使う。
            Vegetation::ProtectionRegion region;
            region.Shape = out.Shape;
            region.Yaw = static_cast<float>(out.Yaw);
            region.Radius = static_cast<float>(out.Radius);
            region.HalfExtentX = static_cast<float>(out.HalfExtentX);
            region.HalfExtentZ = static_cast<float>(out.HalfExtentZ);
            region.Points.reserve(out.Points.size());
            for (const auto& point : out.Points)
            {
                region.Points.emplace_back(static_cast<float>(point.X), static_cast<float>(point.Z));
            }
            const auto result = Vegetation::ValidateProtectionRegion(region);
            if (!result.Succeeded())
            {
                AnsiString target = result.PointIndex == SIZE_MAX ? location : IndexedField(location, result.PointIndex);
                if (result.OtherEdgeIndex != SIZE_MAX)
                {
                    target += " と " + IndexedField(location, result.OtherEdgeIndex) + " から始まる辺";
                }
                return FailField(path, target, value, Vegetation::GetProtectionRegionErrorDescription(result.Error), error);
            }
            return true;
        }

        bool ReadHoleItem(const JsonValue& item, const AnsiString& field, const std::filesystem::path& path,
                          HoleItem& out, AnsiString& error)
        {
            if (!item.IsObject())
            {
                return FailField(path, field, item, "穴をオブジェクトで指定してください。", error);
            }
            if (item.FindMember("shape").AsString() == "png")
            {
                const char* keys[] = {"name", "id", "lid", "shape", "path", "threshold"};
                if (!TerrainSpecInput::CheckObject(item, field, keys, std::size(keys), path, error) ||
                    !TerrainSpecInput::ReadSpecPath(item.FindMember("path"), path, field + ".path", out.PngPath, error))
                {
                    return false;
                }
                const auto threshold = item.FindMember("threshold");
                if (threshold.IsValid() && !ReadInteger(threshold, path, (field + ".threshold").c_str(), 1, 255, out.Threshold,
                                                        "1 以上 255 以下の整数を指定してください。", error))
                {
                    return false;
                }
            }
            else if (!ReadHoleRegion(item, field, path, out, error))
            {
                return false;
            }

            auto& hole = out.Hole;
            const auto name = item.FindMember("name");
            const auto lid = item.FindMember("lid");
            AnsiString input;
            if (!ReadText(name, path, (field + ".name").c_str(), hole.Name, error) ||
                !ReadInteger(item.FindMember("id"), path, (field + ".id").c_str(), 1, UINT32_MAX, hole.Id,
                             "1 以上 4294967295 以下の整数を指定してください。", error) ||
                !ReadText(lid, path, (field + ".lid").c_str(), input, error))
            {
                return false;
            }
            const auto printable = [](const AnsiString& text)
            {
                return text.size() <= Terrain::MaxSemanticBytes && std::all_of(text.begin(), text.end(), [](char c)
                {
                    return c >= 0x20 && c <= 0x7e;
                });
            };
            if (!printable(hole.Name))
            {
                return FailField(path, field + ".name", name, "印字可能な ASCII 文字で 1～255 バイトの名前を指定してください。", error);
            }
            const auto normalized = Core::Asset::AssetPath::Normalize(input.c_str());
            if (!normalized.HasLogicalPath() || !printable(input) ||
                !ValidateMeshLogicalPath(normalized.GetLogicalPath(), error))
            {
                return FailField(path, field + ".lid", lid,
                                 "印字可能な ASCII 文字で 1～255 バイトの相対論理パスを指定してください。「:」は使えません。", error);
            }
            hole.LidLogicalPath = normalized.GetLogicalPath();
            return true;
        }

        template <typename Key>
        bool CheckUniqueHoleField(Map<Key, size_t>& seen, const Key& value, size_t index, const char* key, AnsiString& error)
        {
            const auto [previous, inserted] = seen.emplace(value, index);
            if (!inserted)
            {
                error = ChildField(IndexedField("holes.items", index), key) + " と " +
                        ChildField(IndexedField("holes.items", previous->second), key) + " が重複しています。穴ごとに異なる値を指定してください。";
            }
            return inserted;
        }

        bool ReadHoleImage(const HoleItem& item, TerrainLayerComputeContext& context, TerrainPaintImage& image, AnsiString& error)
        {
            VariableArray<uint8_t> bytes;
            if (!context.Inputs.Read(item.PngPath, bytes, error))
            {
                return false;
            }
            if (!DecodeTerrainPaintPng(bytes, context.bFlipZ, image, error))
            {
                error = TerrainSpecInput::DescribePath(item.PngPath) + " を取り込めません。" + error;
                return false;
            }
            const auto& grid = context.Grid.GetHeights();
            if (image.Width != grid.Width - 1 || image.Height != grid.Height - 1)
            {
                char detail[192];
                std::snprintf(detail, sizeof(detail), "は %u×%u 画素です。近景の升目と同じ %u×%u 画素にしてください。",
                              image.Width, image.Height, grid.Width - 1, grid.Height - 1);
                error = TerrainSpecInput::DescribePath(item.PngPath) + detail;
                return false;
            }
            return true;
        }

        Vegetation::ProtectionBounds GetHoleBounds(const HoleItem& item)
        {
            const double x = item.CenterX;
            const double z = item.CenterZ;
            if (item.Shape == Vegetation::ProtectionShape::Circle)
            {
                return {x - item.Radius, z - item.Radius, x + item.Radius, z + item.Radius};
            }

            const double c = std::cos(item.Yaw);
            const double s = std::sin(item.Yaw);
            if (item.Shape == Vegetation::ProtectionShape::Box)
            {
                const double ex = std::abs(c) * item.HalfExtentX + std::abs(s) * item.HalfExtentZ;
                const double ez = std::abs(s) * item.HalfExtentX + std::abs(c) * item.HalfExtentZ;
                return {x - ex, z - ez, x + ex, z + ez};
            }

            const double limit = std::numeric_limits<double>::max();
            Vegetation::ProtectionBounds bounds{limit, limit, -limit, -limit};
            for (const auto& point : item.Points)
            {
                const double px = x + (point.X * c + point.Z * s);
                const double pz = z + (point.Z * c - point.X * s);
                bounds.MinX = std::min(bounds.MinX, px);
                bounds.MinZ = std::min(bounds.MinZ, pz);
                bounds.MaxX = std::max(bounds.MaxX, px);
                bounds.MaxZ = std::max(bounds.MaxZ, pz);
            }
            return bounds;
        }

        double PolygonDistance(const VariableArray<HolePoint>& points, HolePoint p)
        {
            bool bInside = false;
            double distance = std::numeric_limits<double>::max();
            for (size_t i = 0; i < points.size(); ++i)
            {
                const auto& a = points[i];
                const auto& b = points[(i + 1) % points.size()];
                const double dx = b.X - a.X;
                const double dz = b.Z - a.Z;
                const double cross = dx * (p.Z - a.Z) - dz * (p.X - a.X);
                if (cross == 0 && p.X >= std::min(a.X, b.X) && p.X <= std::max(a.X, b.X) &&
                    p.Z >= std::min(a.Z, b.Z) && p.Z <= std::max(a.Z, b.Z))
                {
                    return 0;
                }
                // +X 方向の半直線と辺の交差を数える。頂点を二重に数えないよう Z の下端だけを含める。
                if ((a.Z > p.Z) != (b.Z > p.Z) && (cross > 0) == (b.Z > a.Z))
                {
                    bInside = !bInside;
                }

                const double projection = (p.X - a.X) * dx + (p.Z - a.Z) * dz;
                const double lengthSquared = dx * dx + dz * dz;
                if (projection <= 0 || projection >= lengthSquared)
                {
                    const auto& end = projection <= 0 ? a : b;
                    distance = std::min(distance, std::hypot(p.X - end.X, p.Z - end.Z));
                }
                else
                {
                    distance = std::min(distance, std::abs(cross) / std::sqrt(lengthSquared));
                }
            }
            return bInside ? 0 : distance;
        }

        double HoleDistance(const HoleItem& item, double dx, double dz)
        {
            if (item.Shape == Vegetation::ProtectionShape::Circle)
            {
                return std::hypot(dx, dz) - item.Radius;
            }

            const double c = std::cos(item.Yaw);
            const double s = std::sin(item.Yaw);
            const HolePoint local{dx * c - dz * s, dx * s + dz * c};
            if (item.Shape == Vegetation::ProtectionShape::Box)
            {
                const double ex = std::max(0.0, std::abs(local.X) - item.HalfExtentX);
                const double ez = std::max(0.0, std::abs(local.Z) - item.HalfExtentZ);
                return std::hypot(ex, ez);
            }
            return PolygonDistance(item.Points, local);
        }

        AnsiString Coordinates(uint32_t x, uint32_t z)
        {
            char text[48];
            std::snprintf(text, sizeof(text), "(%u, %u)", x, z);
            return text;
        }

        class TerrainHoleLayer final : public ITerrainLayer
        {
        public:
            bool ParseSpec(const TerrainLayerSpecContext& context, const JsonValue& section, AnsiString& error) override
            {
                const char* keys[] = {"items"};
                if (!TerrainSpecInput::CheckObject(section, "holes", keys, std::size(keys), context.SpecPath, error))
                {
                    return false;
                }
                const auto items = section.FindMember("items");
                if (!items.IsArray() || items.GetArraySize() == 0)
                {
                    return FailField(context.SpecPath, "holes.items", items,
                                     "穴を 1 つ以上含む配列を指定してください。穴がない場合は holes 節を削除してください。", error);
                }

                m_TileCells = context.TileCells;
                m_Items.resize(items.GetArraySize());
                Map<uint32_t, size_t> ids;
                Map<AnsiString, size_t> names;
                Map<AnsiString, size_t> lids;
                for (size_t i = 0; i < m_Items.size(); ++i)
                {
                    const auto& hole = m_Items[i].Hole;
                    if (!ReadHoleItem(items.GetArrayElement(i), IndexedField("holes.items", i), context.SpecPath, m_Items[i], error) ||
                        !CheckUniqueHoleField(ids, hole.Id, i, "id", error) ||
                        !CheckUniqueHoleField(names, hole.Name, i, "name", error) ||
                        !CheckUniqueHoleField(lids, hole.LidLogicalPath, i, "lid", error))
                    {
                        return false;
                    }
                }
                return true;
            }

            bool Compute(TerrainLayerComputeContext& context, AnsiString& error) override
            {
                const auto& grid = context.Grid.GetHeights();
                if (m_TileCells == 0 || (grid.Width - 1) % m_TileCells != 0 || (grid.Height - 1) % m_TileCells != 0)
                {
                    error = "近景の升目を指定のタイルに分割できません。";
                    return false;
                }
                const size_t tilesX = (grid.Width - 1) / m_TileCells;
                const size_t tilesZ = (grid.Height - 1) / m_TileCells;
                VariableArray<uint32_t> tileCounts(tilesX * tilesZ);
                // 重複した升目から先に読んだ穴を引けるよう、公開前の格子には項目の添字に 1 を足して記録する。
                VariableArray<double> field(grid.HeightsM.size());
                for (size_t i = 0; i < m_Items.size(); ++i)
                {
                    if (!MarkHole(i, context, field, tileCounts, error))
                    {
                        error = IndexedField("holes.items", i) + error;
                        return false;
                    }
                }

                m_Pixels.resize(field.size());
                for (size_t i = 0; i < field.size(); ++i)
                {
                    field[i] = field[i] > 0 ? 1.0 : 0.0;
                    m_Pixels[i] = field[i] > 0 ? 255 : 0;
                }
                context.SurfaceHoles.reserve(m_Items.size());
                for (auto& item : m_Items)
                {
                    context.SurfaceHoles.push_back(std::move(item.Hole));
                }
                return context.Grid.PublishField(TerrainGridField::Hole, std::move(field), error);
            }

            void GetOutputs(VariableArray<TerrainLayerOutput>& out) const override
            {
                out.push_back({Terrain::HoleLayerFourCC, Core::Asset::CookedTexturePixelFormat::R8UNorm, Terrain::HoleSemantic});
            }

            bool CutTile(size_t outputIndex, const TerrainLayerTile& tile, VariableArray<uint8_t>& outBytes,
                         AnsiString& error) const override
            {
                if (outputIndex != 0)
                {
                    error = "穴の出力番号が範囲外です。";
                    return false;
                }
                return CutTerrainHoleTile(tile, m_Pixels, outBytes, error);
            }

        private:
            bool MarkHole(size_t index, TerrainLayerComputeContext& context, VariableArray<double>& field,
                          VariableArray<uint32_t>& tileCounts, AnsiString& error)
            {
                auto& item = m_Items[index];
                const auto& grid = context.Grid.GetHeights();
                const double cell = context.Grid.GetCellSizeM();
                uint32_t beginX = 0, beginZ = 0;
                uint32_t endX = grid.Width - 1, endZ = grid.Height - 1;
                TerrainPaintImage image;
                const double tolerance = cell / 1000;
                const bool bFromPng = !item.PngPath.empty();
                if (bFromPng)
                {
                    if (!ReadHoleImage(item, context, image, error))
                    {
                        error = ".path の画像に誤りがあります。" + error;
                        return false;
                    }
                }
                else
                {
                    const auto bounds = GetHoleBounds(item);
                    if (bounds.MinX < -tolerance || bounds.MinZ < -tolerance ||
                        bounds.MaxX > endX * cell + tolerance || bounds.MaxZ > endZ * cell + tolerance)
                    {
                        error = " の外接矩形が近景の範囲を超えています。外周の帯には穴を開けられません。";
                        return false;
                    }
                    // 丸め誤差で境界上の升目を落とさないよう、探索範囲と内外判定に同じ許容幅を使う。
                    const auto limitRange = [cell, tolerance](double minimum, double maximum, uint32_t& begin, uint32_t& end)
                    {
                        begin = static_cast<uint32_t>(std::max(0.0, std::floor((minimum - tolerance) / cell)));
                        end = static_cast<uint32_t>(std::min<double>(end, std::ceil((maximum + tolerance) / cell)));
                    };
                    limitRange(bounds.MinX, bounds.MaxX, beginX, endX);
                    limitRange(bounds.MinZ, bounds.MaxZ, beginZ, endZ);
                }

                auto& spans = item.Hole.Spans;
                const size_t tilesX = (grid.Width - 1) / m_TileCells;
                for (uint32_t z = beginZ; z < endZ; ++z)
                {
                    for (uint32_t x = beginX; x < endX; ++x)
                    {
                        const bool bInside = bFromPng
                            ? image.Values[static_cast<size_t>(z) * image.Width + x] >= item.Threshold
                            : HoleDistance(item, (x + 0.5) * cell - item.CenterX, (z + 0.5) * cell - item.CenterZ) < tolerance;
                        if (!bInside)
                        {
                            continue;
                        }
                        double& owner = field[static_cast<size_t>(z) * grid.Width + x];
                        if (owner != 0)
                        {
                            const size_t previous = static_cast<size_t>(owner) - 1;
                            error = "「" + item.Hole.Name + "」と " + IndexedField("holes.items", previous) + "「" +
                                    m_Items[previous].Hole.Name + "」が升目 " + Coordinates(x, z) + " で重なっています。";
                            return false;
                        }
                        owner = static_cast<double>(index + 1);
                        const uint32_t tx = x / m_TileCells, tz = z / m_TileCells;
                        if (++tileCounts[tz * tilesX + tx] == m_TileCells * m_TileCells)
                        {
                            error = " の升目 " + Coordinates(x, z) + " を含めるとタイル " + Coordinates(tx, tz) +
                                    " のすべての升目が穴になり、地表の三角形が残りません。";
                            return false;
                        }
                        if (!spans.empty() && spans.back().CellZ == z && spans.back().CellX + spans.back().CellCount == x)
                        {
                            ++spans.back().CellCount;
                        }
                        else
                        {
                            spans.push_back({x, z, 1});
                        }
                    }
                }
                if (spans.empty())
                {
                    error = " に含まれる升目がありません。升目の中心を 1 つ以上含めてください。";
                    return false;
                }
                return true;
            }

            uint32_t m_TileCells = 0;
            VariableArray<HoleItem> m_Items;
            VariableArray<uint8_t> m_Pixels;
        };

        Core::Container::TUniquePtr<ITerrainLayer> CreateTerrainHoleLayer()
        {
            return Core::Container::MakeUnique<TerrainHoleLayer>();
        }
    }

    extern const TerrainLayerRegistration TerrainHoleLayerRegistration =
    {
        "holes", "holes", TerrainLayerStage::Hole, CreateTerrainHoleLayer
    };
}
