// 洞窟の JSON を読み、欄の値と格子の細かさに対する形の大きさを検査する。
#include "CaveSpec.h"
#include "Container/Set.h"
#include "TerrainLayers/TerrainSpecInput.h"
#include "Text/JsonUnicodeScalar.h"
#include "Text/UnicodeText.h"
#include "Text/Utf8.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    using Core::Container::AnsiString;
    using Core::Container::Span;
    using TerrainSpecInput::DescribePath;

    double GetCaveMaxWallOffsetM(const CaveSpec& spec)
    {
        return spec.Roughness.AmplitudeM + spec.Strata.DepthM;
    }

    bool FailCaveSpec(const std::filesystem::path& specPath, const AnsiString& field,
                      const AnsiString& reason, AnsiString& outError)
    {
        outError = "洞窟の記述「" + DescribePath(specPath) + "」の " + field + ": " + reason;
        return false;
    }

    namespace
    {
        using Core::JsonValue;
        using Core::Container::Set;
        using Core::Container::String;
        using Core::Container::VariableArray;
        using Vector3 = Core::Container::FixedArray<double, 3>;

        bool ReadUtf8(const String& text, AnsiString& out)
        {
            out.clear();
            bool bHasNul = false;
            const bool bValid = Core::TextDetail::ForEachUnicodeScalar<String::value_type>(
                {text.data(), text.size()}, [&](uint32_t scalar)
                {
                    bHasNul |= scalar == 0;
                    Core::AppendUtf8(out, scalar);
                });
            return bValid && !bHasNul && !out.empty();
        }

        bool FailJson(Span<const uint8_t> bytes, const String& detail, const std::filesystem::path& path, AnsiString& error)
        {
            AnsiString message;
            constexpr char Marker[] = " at position ";
            const size_t marker = ReadUtf8(detail, message) ? message.FindLast(Marker) : AnsiString::npos;
            size_t position = AnsiString::npos;
            if (marker != AnsiString::npos)
            {
                const char* digits = message.data() + marker + sizeof(Marker) - 1;
                const auto parsed = std::from_chars(digits, message.end(), position);
                if (parsed.ec != std::errc{} || parsed.ptr != message.end())
                {
                    position = AnsiString::npos;
                }
            }

            // 解析器の位置は復号後のコード単位。表示する列は Unicode の符号位置で数える。
            // 位置がないときは、最初に UTF-8 として読めない文字まで進む。
            const char* reason = "JSON の文法に誤りがあります。";
            size_t units = 0, line = 1, column = 1;
            bool bAfterCr = false;
            const Span<const char> text{reinterpret_cast<const char*>(bytes.data()), bytes.size()};
            for (size_t offset = 0; units < position && offset < text.size();)
            {
                const auto decoded = Core::DecodeUtf8(text, offset);
                if (!decoded.bValid)
                {
                    reason = "UTF-8 として読めない文字があります。ファイルを UTF-8 で保存してください。";
                    break;
                }
                offset += decoded.Length;
                const uint32_t scalar = decoded.Codepoint;
                units += Core::TextDetail::EncodeJsonUnicodeScalar<String::value_type>(scalar).Count;
                if (scalar == '\r' || scalar == '\n')
                {
                    if (scalar != '\n' || !bAfterCr)
                    {
                        ++line;
                    }
                    column = 1;
                }
                else
                {
                    ++column;
                }
                bAfterCr = scalar == '\r';
            }
            char location[80];
            std::snprintf(location, sizeof(location), "%zu 行 %zu 文字目", line, column);
            return FailCaveSpec(path, location, reason, error);
        }

        AnsiString Format(double number)
        {
            char buffer[48];
            const auto result = std::to_chars(buffer, buffer + sizeof(buffer) - 1, number, std::chars_format::general, 12);
            *result.ptr = '\0';
            return buffer;
        }

        struct Range
        {
            double Min;
            double Max;
            bool bExcludeMin = false;
        };

        constexpr Range Coordinate{-100000, 100000};
        constexpr Range Length{0, 10000, true};
        constexpr Range Offset{0, 10000};
        constexpr Range Fraction{0, 1};
        constexpr Range PositiveFraction{0, 1, true};
        constexpr Range Yaw{-360, 360};

        // 値とその場所を一緒に渡す。省略できる欄でも明示した null は型の誤りとする。
        struct Field
        {
            const std::filesystem::path& Path;
            AnsiString& Error;
            JsonValue Value;
            AnsiString Name;

            Field Child(const char* key) const
            {
                return {Path, Error, Value.FindMember(key), Name.empty() ? AnsiString(key) : TerrainSpecInput::ChildField(Name, key)};
            }

            Field At(size_t index) const
            {
                return {Path, Error, Value.GetArrayElement(index), TerrainSpecInput::IndexedField(Name, index)};
            }

            bool Fail(const AnsiString& reason) const
            {
                return FailCaveSpec(Path, Name.empty() ? "$" : Name, reason, Error);
            }

            template<size_t N>
            bool Object(const char* const (&keys)[N]) const
            {
                if (!Value.IsObject())
                {
                    return Fail("オブジェクトを指定してください。");
                }
                bool seen[N]{};
                for (size_t i = 0; i < Value.GetObjectSize(); ++i)
                {
                    AnsiString key;
                    if (!ReadUtf8(Value.GetMemberName(i), key) ||
                        std::any_of(key.begin(), key.end(), [](unsigned char ch)
                        {
                            return ch < 0x20;
                        }))
                    {
                        return Fail("欄の名前が空か、使えない文字を含んでいます。");
                    }
                    const auto match = std::find(keys, keys + N, key);
                    if (match == keys + N)
                    {
                        return Child(key.c_str()).Fail("ここでは使えない欄です。欄の名前を確認してください。");
                    }
                    if (seen[match - keys])
                    {
                        return Child(key.c_str()).Fail("同じ欄が重複しています。指定は一つにしてください。");
                    }
                    seen[match - keys] = true;
                }
                return true;
            }

            bool Text(AnsiString& out) const
            {
                return (Value.IsString() && ReadUtf8(Value.AsString(), out)) ||
                       Fail("空でない Unicode 文字列を指定してください。NUL は使えません。");
            }

            bool Unique(AnsiString& out, Set<AnsiString>& used) const
            {
                return Text(out) && (used.insert(out).second || Fail("名前が重複しています。別の名前を指定してください。"));
            }

            bool Number(double& out, Range range) const
            {
                if (!Value.IsValid())
                {
                    return Fail("必須の欄です。数値を指定してください。");
                }
                if (!Value.IsNumber() || !std::isfinite(Value.AsNumber()))
                {
                    return Fail("有限の数値を指定してください。");
                }
                out = Value.AsNumber();
                if (out < range.Min || out > range.Max || (range.bExcludeMin && out == range.Min))
                {
                    return Fail(Format(range.Min) + (range.bExcludeMin ? " より大きく " : " 以上 ") +
                                Format(range.Max) + " 以下の数値を指定してください。");
                }
                return true;
            }

            bool OptionalNumber(double& out, Range range) const
            {
                return !Value.IsValid() || Number(out, range);
            }

            bool Integer(uint32_t& out, uint32_t minimum, uint32_t maximum) const
            {
                if (!Value.IsIntegerLiteral() || !std::isfinite(Value.AsNumber()) ||
                    Value.AsNumber() < minimum || Value.AsNumber() > maximum)
                {
                    return Fail(minimum == maximum ? "整数 " + Format(minimum) + " を指定してください。" :
                                Format(minimum) + " 以上 " + Format(maximum) + " 以下の整数を指定してください。");
                }
                out = Value.AsUInt32();
                return true;
            }

            bool Vector(Vector3& out, Range range) const
            {
                if (Value.GetArraySize() != 3)
                {
                    return Fail("数値を [X, Y, Z] の順に三つ指定してください。");
                }
                for (size_t i = 0; i < 3; ++i)
                {
                    if (!At(i).Number(out[i], range))
                    {
                        return false;
                    }
                }
                return true;
            }

            template<typename T, typename ReadElement>
            bool Array(VariableArray<T>& out, ReadElement read) const
            {
                if (!Value.IsValid())
                {
                    return true;
                }
                if (!Value.IsArray())
                {
                    return Fail("配列を指定してください。");
                }
                out.reserve(Value.GetArraySize());
                for (size_t i = 0; i < Value.GetArraySize(); ++i)
                {
                    if (!read(At(i), out.emplace_back()))
                    {
                        return false;
                    }
                }
                return true;
            }
        };

        bool ReadMaterials(const Field& materials, CaveSpec& spec)
        {
            if (!materials.Object({"wall", "floor", "ceiling"}) || !materials.Child("wall").Text(spec.WallMaterial))
            {
                return false;
            }
            spec.FloorMaterial = spec.CeilingMaterial = spec.WallMaterial;
            return (!materials.Value.HasMember("floor") || materials.Child("floor").Text(spec.FloorMaterial)) &&
                   (!materials.Value.HasMember("ceiling") || materials.Child("ceiling").Text(spec.CeilingMaterial));
        }

        bool ReadWalls(const Field& walls, CaveSpec& spec)
        {
            if (!walls.Value.IsValid())
            {
                return true;
            }
            if (!walls.Object({"roughness", "strata"}))
            {
                return false;
            }
            const Field roughness = walls.Child("roughness");
            if (roughness.Value.IsValid())
            {
                auto& r = spec.Roughness;
                if (!roughness.Object({"amplitude_m", "wavelength_m", "octaves", "gain"}) ||
                    !roughness.Child("amplitude_m").Number(r.AmplitudeM, Offset) ||
                    !roughness.Child("wavelength_m").Number(r.WavelengthM, Length) ||
                    (roughness.Value.HasMember("octaves") && !roughness.Child("octaves").Integer(r.Octaves, 1, 8)) ||
                    !roughness.Child("gain").OptionalNumber(r.Gain, PositiveFraction))
                {
                    return false;
                }
                const double spacing = r.WavelengthM / (1u << (r.Octaves - 1));
                if (r.AmplitudeM > 0 && spacing < 2 * spec.CellSizeM)
                {
                    return roughness.Child("wavelength_m").Fail(
                        "最も細かい凹凸の間隔 " + Format(r.WavelengthM) + " / 2^(" + Format(r.Octaves) + " - 1) = " +
                        Format(spacing) + " m が格子 2 個分（2 × " + Format(spec.CellSizeM) +
                        " m）を下回ります。wavelength_m を大きくするか、octaves を減らしてください。");
                }
            }
            const Field strata = walls.Child("strata");
            if (strata.Value.IsValid())
            {
                auto& s = spec.Strata;
                if (!strata.Object({"thickness_m", "depth_m", "edge_ratio"}) ||
                    !strata.Child("thickness_m").Number(s.ThicknessM, Length) ||
                    !strata.Child("depth_m").Number(s.DepthM, Offset) ||
                    !strata.Child("edge_ratio").OptionalNumber(s.EdgeRatio, {0.001, 1}))
                {
                    return false;
                }
                if (s.DepthM > 0 && s.ThicknessM < 2 * spec.CellSizeM)
                {
                    return strata.Child("thickness_m").Fail(
                        "層の厚さ " + Format(s.ThicknessM) + " m が格子 2 個分（2 × " + Format(spec.CellSizeM) +
                        " m）を下回ります。thickness_m を大きくするか、cell_size_m を小さくしてください。");
                }
            }
            return true;
        }

        template<typename T, typename ReadPoint>
        bool ReadPoints(const Field& points, VariableArray<T>& out, ReadPoint read)
        {
            if (points.Value.GetArraySize() < 2)
            {
                return points.Fail("点を 2 個以上、配列で指定してください。");
            }
            if (!points.Array(out, read))
            {
                return false;
            }
            for (size_t i = 1; i < out.size(); ++i)
            {
                const auto& a = out[i - 1].PositionM;
                const auto& b = out[i].PositionM;
                if (std::hypot(a[0] - b[0], a[1] - b[1], a[2] - b[2]) < 0.001)
                {
                    return points.At(i).Child("position").Fail("直前の点から 1 mm 以上離してください。");
                }
            }
            return true;
        }

        struct ShapeReader
        {
            const CaveSpec& Spec;
            double FloorFlatness;
            Set<AnsiString> Names;
            Set<AnsiString> Holes;

            bool ReadNameAndFloor(const Field& item, AnsiString& name, double& flatness)
            {
                flatness = FloorFlatness;
                return item.Child("name").Unique(name, Names) &&
                       item.Child("floor_flatness").OptionalNumber(flatness, Fraction);
            }

            // 水平の半径、部屋の幅・奥行の半分、柱の半径には同じ下限を使う。
            bool CheckRadius(const Field& field, double radius) const
            {
                const double offset = GetCaveMaxWallOffsetM(Spec);
                if (radius - offset < Spec.CellSizeM)
                {
                    return field.Fail("寸法から壁の最大の出入りを引くと " + Format(radius) + " - " + Format(offset) +
                                      " = " + Format(radius - offset) + " m で、格子の一辺 " + Format(Spec.CellSizeM) +
                                      " m を下回ります。寸法を大きくするか、amplitude_m や depth_m を小さくしてください。");
                }
                return true;
            }

            bool CheckHeight(const Field& field, double halfHeight, double flatness) const
            {
                const double offset = GetCaveMaxWallOffsetM(Spec);
                const double scale = Spec.FloorRoughnessScale;
                // 床の位置は、平らに切った面と壁の出入りで持ち上がった底のうち高い方。
                const double remaining = halfHeight - offset;
                const double height = remaining + std::min(halfHeight * (1 - flatness) - scale * offset, remaining);
                if (height < 2 * Spec.CellSizeM)
                {
                    const auto span = Format(halfHeight) + " - " + Format(offset);
                    return field.Fail("床から天井までの高さが (" + span + ") + min(" + Format(halfHeight) +
                                      " × (1 - " + Format(flatness) + ") - " + Format(scale) + " × " + Format(offset) +
                                      ", " + span + ") = " + Format(height) + " m で、格子 2 個分（2 × " +
                                      Format(Spec.CellSizeM) + " m）を下回ります。高さを大きくするか、amplitude_m や "
                                      "depth_m を小さくしてください。床の設定で狭くなる場合は floor_flatness を小さくしてください。");
                }
                return true;
            }

            bool ReadOpening(const Field& item, Vector3& position, double& horizontal, double& vertical, double flatness) const
            {
                const Field width = item.Child("radius_horizontal_m");
                const Field height = item.Child("radius_vertical_m");
                return item.Child("position").Vector(position, Coordinate) &&
                       width.Number(horizontal, Length) && height.Number(vertical, Length) &&
                       CheckRadius(width, horizontal) && CheckHeight(height, vertical, flatness);
            }

            bool Tunnel(const Field& item, CaveTunnelSpec& tunnel)
            {
                return item.Object({"name", "points", "floor_flatness"}) &&
                       ReadNameAndFloor(item, tunnel.Name, tunnel.FloorFlatness) &&
                       ReadPoints(item.Child("points"), tunnel.Points, [&](const Field& point, CaveTunnelPoint& p)
                       {
                           return point.Object({"position", "radius_horizontal_m", "radius_vertical_m"}) &&
                                  ReadOpening(point, p.PositionM, p.RadiusHorizontalM, p.RadiusVerticalM, tunnel.FloorFlatness);
                       });
            }

            bool Pillar(const Field& item, CavePillarSpec& pillar) const
            {
                return item.Object({"points"}) &&
                       ReadPoints(item.Child("points"), pillar.Points, [&](const Field& point, CavePillarPoint& p)
                       {
                           const Field radius = point.Child("radius_m");
                           return point.Object({"position", "radius_m"}) && point.Child("position").Vector(p.PositionM, Coordinate) &&
                                  radius.Number(p.RadiusM, Length) && CheckRadius(radius, p.RadiusM);
                       });
            }

            bool Room(const Field& item, CaveRoomSpec& room)
            {
                const Field extents = item.Child("half_extents_m");
                const Field corner = item.Child("corner_radius_m");
                const Field shape = item.Child("shape");
                auto& half = room.HalfExtentsM;
                AnsiString type;
                if (!item.Object({"name", "shape", "center", "half_extents_m", "corner_radius_m", "yaw_degrees", "floor_flatness"}) ||
                    !ReadNameAndFloor(item, room.Name, room.FloorFlatness) || !shape.Text(type) ||
                    !item.Child("center").Vector(room.CenterM, Coordinate) || !extents.Vector(half, Length) ||
                    !item.Child("yaw_degrees").OptionalNumber(room.YawDegrees, Yaw))
                {
                    return false;
                }
                if (type == "rounded_box")
                {
                    room.Shape = CaveRoomShape::RoundedBox;
                    if (!corner.Number(room.CornerRadiusM, {0, std::min({half[0], half[1], half[2]})}))
                    {
                        return false;
                    }
                }
                else if (type == "ellipsoid")
                {
                    if (corner.Value.IsValid())
                    {
                        return corner.Fail("ellipsoid には角がありません。corner_radius_m を削除してください。");
                    }
                }
                else
                {
                    return shape.Fail("ellipsoid または rounded_box を指定してください。");
                }
                return CheckRadius(extents.At(0), half[0]) && CheckRadius(extents.At(2), half[2]) &&
                       CheckHeight(extents.At(1), half[1], room.FloorFlatness);
            }

            bool Mouth(const Field& item, CaveMouthSpec& mouth)
            {
                return item.Object({"name", "terrain_hole", "position", "yaw_degrees", "pitch_degrees", "radius_horizontal_m",
                                    "radius_vertical_m", "inner_length_m", "outer_length_m", "floor_flatness"}) &&
                       ReadNameAndFloor(item, mouth.Name, mouth.FloorFlatness) &&
                       item.Child("terrain_hole").Unique(mouth.TerrainHole, Holes) &&
                       item.Child("yaw_degrees").Number(mouth.YawDegrees, Yaw) &&
                       item.Child("pitch_degrees").OptionalNumber(mouth.PitchDegrees, {-90, 90}) &&
                       item.Child("inner_length_m").OptionalNumber(mouth.InnerLengthM, Length) &&
                       item.Child("outer_length_m").OptionalNumber(mouth.OuterLengthM, Length) &&
                       ReadOpening(item, mouth.PositionM, mouth.RadiusHorizontalM, mouth.RadiusVerticalM, mouth.FloorFlatness);
            }
        };

        bool ReadSpec(const Field& root, CaveSpec& spec)
        {
            uint32_t version = 0;
            if (!root.Object({"version", "seed", "cell_size_m", "blend_m", "floor", "walls", "materials",
                              "tunnels", "rooms", "pillars", "mouths"}) ||
                !root.Child("version").Integer(version, 1, 1) ||
                (root.Value.HasMember("seed") && !root.Child("seed").Integer(spec.Seed, 0, UINT32_MAX)) ||
                !root.Child("cell_size_m").OptionalNumber(spec.CellSizeM, {0.05, 10}) ||
                !root.Child("blend_m").OptionalNumber(spec.BlendM, {0, 100}) ||
                !ReadMaterials(root.Child("materials"), spec) || !ReadWalls(root.Child("walls"), spec))
            {
                return false;
            }

            const Field floor = root.Child("floor");
            double flatness = 0.3;
            if (floor.Value.IsValid() &&
                (!floor.Object({"flatness", "roughness_scale"}) ||
                 !floor.Child("flatness").OptionalNumber(flatness, Fraction) ||
                 !floor.Child("roughness_scale").OptionalNumber(spec.FloorRoughnessScale, Fraction)))
            {
                return false;
            }

            ShapeReader shapes{spec, flatness, {}, {}};
            if (!root.Child("tunnels").Array(spec.Tunnels, [&](const Field& item, CaveTunnelSpec& tunnel)
                {
                    return shapes.Tunnel(item, tunnel);
                }) ||
                !root.Child("rooms").Array(spec.Rooms, [&](const Field& item, CaveRoomSpec& room)
                {
                    return shapes.Room(item, room);
                }))
            {
                return false;
            }
            if (spec.Tunnels.empty() && spec.Rooms.empty())
            {
                return root.Fail("tunnels に通路を 1 本以上、または rooms に部屋を 1 つ以上指定してください。");
            }
            return root.Child("pillars").Array(spec.Pillars, [&](const Field& item, CavePillarSpec& pillar)
                   {
                       return shapes.Pillar(item, pillar);
                   }) &&
                   root.Child("mouths").Array(spec.Mouths, [&](const Field& item, CaveMouthSpec& mouth)
                   {
                       return shapes.Mouth(item, mouth);
                   });
        }
    } // namespace

    bool ParseCaveSpec(Span<const uint8_t> bytes, const std::filesystem::path& specPath,
                       CaveSpec& outSpec, AnsiString& outError)
    {
        outError.clear();
        if (bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf)
        {
            bytes = {bytes.data() + 3, bytes.size() - 3};
        }
        Core::JsonDocument document;
        Core::Container::String detail;
        if (!Core::JsonDocument::TryParseUtf8(bytes, document, &detail))
        {
            return FailJson(bytes, detail, specPath, outError);
        }

        CaveSpec candidate;
        candidate.SpecPath = specPath;
        if (!ReadSpec({specPath, outError, document.GetRoot(), {}}, candidate))
        {
            return false;
        }
        outSpec = std::move(candidate);
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook
