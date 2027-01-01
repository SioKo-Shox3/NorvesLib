// 地形の凍結の強さを補間し、保護領域の配列と一覧ファイルを同じ規則で検査する。
#include "Vegetation/ProtectionTerrainData.h"

#include "TerrainLayerSamples.h"
#include "Text/JsonDocument.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

namespace NorvesLib::Core::Vegetation
{
    float ProtectionStrengthGrid::Sample(double x, double z) const
    {
        TerrainLayerSamples::Corners corners;
        if (!TerrainLayerSamples::FindCorners(*this, x, z, TerrainLayerSamples::Protection.BytesPerPixel, corners))
        {
            return 0;
        }
        return corners.Interpolate(0);
    }

    bool BuildProtectionStrengthGrid(const Asset::CookedTerrainData& terrain, ProtectionStrengthGrid& out,
                                     const char*& outError)
    {
        return TerrainLayerSamples::BuildGrid(terrain, TerrainLayerSamples::Protection, out, outError);
    }

    namespace
    {
        using Container::AnsiString;
        using Container::VariableArray;

        AnsiString Index(size_t index)
        {
            char digits[32];
            const auto result = std::to_chars(digits, digits + sizeof(digits), index);
            AnsiString text = "[";
            text.append(digits, static_cast<size_t>(result.ptr - digits));
            text += "]";
            return text;
        }

        bool Fail(AnsiString& error, const AnsiString& field, const char* reason)
        {
            error = field + " の指定に誤りがあります。" + reason;
            return false;
        }

        bool CheckFields(const JsonValue& object, const AnsiString& prefix, const char* const* fields,
                         size_t count, AnsiString& error)
        {
            for (size_t i = 0; i < object.GetObjectSize(); ++i)
            {
                const auto& name = object.GetMemberName(i);
                if (std::find(fields, fields + count, name) == fields + count)
                {
                    return Fail(error, prefix + name, "この欄は使えません。");
                }
                for (size_t j = 0; j < i; ++j)
                {
                    if (object.GetMemberName(j) == name)
                    {
                        return Fail(error, prefix + name, "同じ欄が複数あります。");
                    }
                }
            }
            return true;
        }

        bool ReadFloat(const JsonValue& value, float& out)
        {
            const double number = value.AsNumber();
            if (!value.IsNumber() || !std::isfinite(number) || std::abs(number) > std::numeric_limits<float>::max())
            {
                return false;
            }
            out = static_cast<float>(number);
            return number == 0 || out != 0;
        }

        bool ReadPair(const JsonValue& value, float& x, float& z)
        {
            return value.IsArray() && value.GetArraySize() == 2 &&
                   ReadFloat(value.GetArrayElement(0), x) && ReadFloat(value.GetArrayElement(1), z);
        }

        bool ReadRegion(const JsonValue& object, const AnsiString& path, ProtectionRegion& region, AnsiString& error)
        {
            if (!object.IsObject())
            {
                return Fail(error, path, "領域はオブジェクトで指定してください。");
            }
            const auto& shape = object.FindMember("shape").AsString();
            if (shape == "circle")
            {
                region.Shape = ProtectionShape::Circle;
            }
            else if (shape == "box")
            {
                region.Shape = ProtectionShape::Box;
            }
            else if (shape == "polygon")
            {
                region.Shape = ProtectionShape::Polygon;
            }
            else
            {
                return Fail(error, path + ".shape", "circle、box、polygon のいずれかを指定してください。");
            }

            const bool bCircle = region.Shape == ProtectionShape::Circle;
            const bool bBox = region.Shape == ProtectionShape::Box;
            const char* geometry = bCircle ? "radius_m" : bBox ? "half_extents_m" : "points";
            const char* fields[] = {"shape", "stage", "priority", "falloff_m", "center", geometry, "yaw_degrees"};
            const AnsiString prefix = path + ".";
            if (!CheckFields(object, prefix, fields, std::size(fields) - (bCircle ? 1 : 0), error))
            {
                return false;
            }

            const auto& stage = object.FindMember("stage").AsString();
            if (stage == "freeze")
            {
                region.Stage = ProtectionStage::Freeze;
            }
            else if (stage == "no_trail")
            {
                region.Stage = ProtectionStage::NoTrail;
            }
            else
            {
                return Fail(error, prefix + "stage", "freeze または no_trail を指定してください。");
            }

            const auto priority = object.FindMember("priority");
            if (priority.IsValid())
            {
                if (!priority.IsIntegerLiteral() || priority.AsNumber() < INT32_MIN || priority.AsNumber() > INT32_MAX)
                {
                    return Fail(error, prefix + "priority", "符号付き 32 ビットの整数を指定してください。");
                }
                region.Priority = static_cast<int32_t>(priority.AsNumber());
            }

            constexpr const char* NumberError = "float に収まる有限の数を指定してください。";
            constexpr const char* PairError = "float に収まる有限の数を [x, z] の形で指定してください。";
            const auto falloff = object.FindMember("falloff_m");
            if (falloff.IsValid() && !ReadFloat(falloff, region.Falloff))
            {
                return Fail(error, prefix + "falloff_m", NumberError);
            }
            const auto center = object.FindMember("center");
            if ((bCircle || bBox || center.IsValid()) && !ReadPair(center, region.CenterX, region.CenterZ))
            {
                return Fail(error, prefix + "center", PairError);
            }
            const auto yaw = object.FindMember("yaw_degrees");
            if (yaw.IsValid())
            {
                float degrees;
                if (!ReadFloat(yaw, degrees))
                {
                    return Fail(error, prefix + "yaw_degrees", NumberError);
                }
                region.Yaw = static_cast<float>(degrees * (std::numbers::pi / 180.0));
            }

            const auto value = object.FindMember(geometry);
            const AnsiString field = prefix + geometry;
            if (bCircle)
            {
                if (!ReadFloat(value, region.Radius))
                {
                    return Fail(error, field, NumberError);
                }
            }
            else if (bBox)
            {
                if (!ReadPair(value, region.HalfExtentX, region.HalfExtentZ))
                {
                    return Fail(error, field, PairError);
                }
            }
            else
            {
                if (!value.IsArray())
                {
                    return Fail(error, field, "頂点の配列を指定してください。");
                }
                region.Points.reserve(value.GetArraySize());
                for (size_t i = 0; i < value.GetArraySize(); ++i)
                {
                    Math::Vector2 point;
                    if (!ReadPair(value.GetArrayElement(i), point.x, point.y))
                    {
                        return Fail(error, field + Index(i), PairError);
                    }
                    region.Points.push_back(point);
                }
            }

            const auto result = ValidateProtectionRegion(region);
            if (!result.Succeeded())
            {
                AnsiString location = result.Error == ProtectionRegionError::NegativeFalloff ? prefix + "falloff_m" : field;
                if (result.PointIndex != SIZE_MAX)
                {
                    location += Index(result.PointIndex);
                }
                if (result.OtherEdgeIndex != SIZE_MAX)
                {
                    location += " と " + field + Index(result.OtherEdgeIndex) + " から始まる辺";
                }
                return Fail(error, location, GetProtectionRegionErrorDescription(result.Error));
            }
            return true;
        }
    } // namespace

    bool ParseProtectionRegions(const JsonValue& regions, VariableArray<ProtectionRegion>& out, AnsiString& outError)
    {
        out.clear();
        outError.clear();
        if (!regions.IsArray())
        {
            return Fail(outError, "regions", "領域の配列を指定してください。");
        }
        out.reserve(regions.GetArraySize());
        for (size_t i = 0; i < regions.GetArraySize(); ++i)
        {
            ProtectionRegion region;
            if (!ReadRegion(regions.GetArrayElement(i), "regions" + Index(i), region, outError))
            {
                out.clear();
                return false;
            }
            out.push_back(std::move(region));
        }
        return true;
    }

    bool ParseProtectionRegionList(Container::Span<const uint8_t> utf8Bytes, VariableArray<ProtectionRegion>& out,
                                   AnsiString& outError)
    {
        out.clear();
        if (utf8Bytes.size() >= 3 && utf8Bytes[0] == 0xef && utf8Bytes[1] == 0xbb && utf8Bytes[2] == 0xbf)
        {
            utf8Bytes = utf8Bytes.subspan(3);
        }

        JsonDocument document;
        if (!JsonDocument::TryParseUtf8(utf8Bytes, document))
        {
            outError = "保護領域の一覧を UTF-8 の JSON として読み取れません。";
            return false;
        }
        const auto root = document.GetRoot();
        if (!root.IsObject())
        {
            outError = "保護領域の一覧は format と regions を持つオブジェクトで指定してください。";
            return false;
        }
        const char* fields[] = {"format", "regions"};
        if (!CheckFields(root, "", fields, std::size(fields), outError))
        {
            return false;
        }
        if (root.FindMember("format").AsString() != ProtectionRegionListFormat)
        {
            outError = AnsiString("format には ") + ProtectionRegionListFormat + " を指定してください。";
            return false;
        }
        return ParseProtectionRegions(root.FindMember("regions"), out, outError);
    }
} // namespace NorvesLib::Core::Vegetation
