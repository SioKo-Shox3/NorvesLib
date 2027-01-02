// 液体の焼き付け用 JSON を読み、計算条件と出力形式の上限を検査する。
#include "FluidLiquidSpec.h"

#include "Container/StringView.h"
#include "Text/JsonDocument.h"
#include "Text/UnicodeText.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <iterator>
#include <limits>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        namespace Format = Core::Asset::CookedMeshSequenceFormatV0;
        namespace Simulation = Core::Simulation;
        using Core::Container::AnsiString;
        using Core::Container::AnsiStringView;
        using Core::Container::Span;
        using Core::Container::VariableArray;
        using Core::JsonValue;
        using Simulation::LiquidSolverConfig;
        using Simulation::LiquidSource;
        using Simulation::LiquidVector3;

        AnsiString Decimal(uint64_t value)
        {
            char digits[20];
            const auto end = std::to_chars(digits, digits + sizeof(digits), value);
            return AnsiString(AnsiStringView(digits, static_cast<size_t>(end.ptr - digits)));
        }

        // JsonValue では 1、1.0、1e0 の表示が同じになるので、診断用に元の範囲を残す。
        // 名前も 1 件に数え、配列とオブジェクトは中身をまとめて飛ばせるようにする。
        struct Token
        {
            AnsiStringView Text;
            size_t Count = 1;
        };

        bool PrepareJson(Span<const uint8_t> bytes, VariableArray<Token>& tokens,
                         VariableArray<uint8_t>& copy, AnsiString& error)
        {
            const char* text = reinterpret_cast<const char*>(bytes.data());
            size_t parents[32];
            size_t depth = 0;
            for (size_t i = 0; i < bytes.size();)
            {
                const size_t start = i;
                const char ch = text[i++];
                if (Core::TextDetail::IsJsonWhitespace(ch) || ch == ',' || ch == ':')
                {
                    continue;
                }
                if (ch == '}' || ch == ']')
                {
                    if (depth != 0)
                    {
                        const size_t parent = parents[--depth];
                        auto& token = tokens[parent];
                        token.Text = {token.Text.data(), static_cast<size_t>(text + i - token.Text.data())};
                        token.Count = tokens.size() - parent;
                    }
                    continue;
                }
                if (ch == '{' || ch == '[')
                {
                    // 再帰で読む前に深さを制限する。版 1 の記述は最大 4 階層。
                    if (depth == std::size(parents))
                    {
                        error = "$: 入れ子は 4 階層以内にしてください（深さ " + Decimal(depth + 1) + "）。";
                        return false;
                    }
                    parents[depth++] = tokens.size();
                }
                else if (ch == '"')
                {
                    while (i < bytes.size() && text[i++] != '"')
                    {
                        if (text[i - 1] == '\\' && i < bytes.size())
                        {
                            ++i;
                        }
                    }
                }
                else
                {
                    while (i < bytes.size() && !Core::TextDetail::IsJsonWhitespace(text[i]) &&
                           text[i] != ',' && text[i] != ']' && text[i] != '}')
                    {
                        ++i;
                    }
                    // 範囲外の数は JsonDocument が欄名を得る前に拒む。
                    // 解析用のコピーだけを、どの欄にも許されない null に置き換える。
                    if (i - start >= 4 && (ch == '-' || Core::TextDetail::IsJsonDigit(ch)))
                    {
                        double value = 0.0;
                        const auto result = std::from_chars(text + start, text + i, value);
                        if (result.ec == std::errc::result_out_of_range && result.ptr == text + i)
                        {
                            if (copy.empty())
                            {
                                copy.assign(bytes.begin(), bytes.end());
                            }
                            std::copy_n("null", 4, copy.data() + start);
                            std::fill(copy.data() + start + 4, copy.data() + i, ' ');
                        }
                    }
                }
                tokens.push_back(Token{{text + start, i - start}});
            }
            return true;
        }

        enum class Presence
        {
            Required,
            Optional
        };
        constexpr auto Optional = Presence::Optional;

        struct Range
        {
            double Lower;
            double Upper;
            const char* Rule;
            bool bIncludeLower = false;
            bool bIncludeUpper = true;
        };

        constexpr double MaxNumber = (std::numeric_limits<double>::max)();
        constexpr Range Finite{-MaxNumber, MaxNumber, "有限の数", true};
        constexpr Range NonNegative{0, MaxNumber, "0 以上の有限の数", true};
        constexpr Range Positive{0, MaxNumber, "0 より大きい有限の数"};

        template<typename Enum>
        struct Option
        {
            const char* Name;
            Enum Value;
        };

        struct Field
        {
            JsonValue Value;
            const Token* Raw;
            AnsiString Path;
            AnsiString& Error;
            VariableArray<size_t> ReadIndices{};

            AnsiString Written() const
            {
                return Raw ? AnsiString(Raw->Text) : AnsiString("指定なし");
            }

            bool Fail(const AnsiString& rule) const
            {
                if (Error.empty())
                {
                    Error = (Path.empty() ? AnsiString("$") : Path) + ": " + rule + "（値 " + Written() + "）。";
                }
                return false;
            }

            AnsiString ChildPath(const AnsiString& name) const
            {
                return Path.empty() ? name : Path + "." + name;
            }

            Field Get(const char* key)
            {
                Field result{{}, nullptr, ChildPath(key), Error};
                const Token* token = Raw + 1;
                for (size_t i = 0; i < Value.GetObjectSize(); ++i)
                {
                    ++token;
                    if (Value.GetMemberName(i) == key)
                    {
                        const bool bDuplicate = result.Value.IsValid();
                        result.Value = Value.GetMemberValue(i);
                        result.Raw = token;
                        if (bDuplicate)
                        {
                            result.Fail("同じ欄は 1 回だけ指定してください");
                            break;
                        }
                        ReadIndices.push_back(i);
                    }
                    token += token->Count;
                }
                return result;
            }

            Field Element(size_t index) const
            {
                const Token* token = Raw + 1;
                for (size_t i = 0; i < index; ++i)
                {
                    token += token->Count;
                }
                return {Value.GetArrayElement(index), token, Path + "[" + Decimal(index) + "]", Error};
            }

            // 形や放出方法に応じて読んだ欄だけを許す。
            bool Object(auto read, auto& out, Presence presence = Presence::Required)
            {
                if (!Value.IsValid() && presence == Optional)
                {
                    return true;
                }
                if (!Value.IsObject())
                {
                    return Fail("JSON オブジェクトを指定してください");
                }
                if (!read(*this, out) || !Error.empty())
                {
                    return false;
                }
                if (ReadIndices.size() == Value.GetObjectSize())
                {
                    return true;
                }
                const Token* token = Raw + 1;
                for (size_t i = 0; i < Value.GetObjectSize(); ++i)
                {
                    const auto key = token->Text;
                    ++token;
                    if (std::find(ReadIndices.begin(), ReadIndices.end(), i) == ReadIndices.end())
                    {
                        const AnsiString name(key.size() == 2 ? key : key.substr(1, key.size() - 2));
                        Field unknown{Value.GetMemberValue(i), token, ChildPath(name), Error};
                        return unknown.Fail("このオブジェクトでは指定できない欄です");
                    }
                    token += token->Count;
                }
                return true;
            }

            template<typename Enum, size_t Count>
            bool Choice(Enum& out, const Option<Enum> (&options)[Count], Presence presence = Presence::Required) const
            {
                if (!Value.IsValid() && presence == Optional)
                {
                    return true;
                }
                for (const auto& option : options)
                {
                    if (Value.AsString() == option.Name)
                    {
                        out = option.Value;
                        return true;
                    }
                }
                AnsiString names = options[0].Name;
                for (size_t i = 1; i < Count; ++i)
                {
                    names += "、";
                    names += options[i].Name;
                }
                return Fail("文字列 " + names + " のいずれかを指定してください");
            }

            template<typename UInt>
            bool Integer(UInt& out, uint64_t lower, uint64_t upper, Presence presence = Presence::Required) const
            {
                if (!Value.IsValid() && presence == Optional)
                {
                    return true;
                }
                const double number = Value.AsNumber();
                if (!Value.IsIntegerLiteral() || !std::isfinite(number) ||
                    number < static_cast<double>(lower) || number > static_cast<double>(upper))
                {
                    const auto rule = lower == upper ? "整数 " + Decimal(lower) + " " :
                                      Decimal(lower) + "〜" + Decimal(upper) + " の整数";
                    return Fail("小数点や指数を使わずに " + rule + "を指定してください");
                }
                out = static_cast<UInt>(number);
                return true;
            }

            bool Number(double& out, Range range, Presence presence = Presence::Required) const
            {
                if (!Value.IsValid() && presence == Optional)
                {
                    return true;
                }
                const double number = Value.AsNumber();
                if (!Value.IsNumber() || !std::isfinite(number) ||
                    (range.bIncludeLower ? number < range.Lower : number <= range.Lower) ||
                    (range.bIncludeUpper ? number > range.Upper : number >= range.Upper))
                {
                    return Fail(AnsiString(range.Rule) + "を指定してください");
                }
                out = number;
                return true;
            }

            bool Vector(LiquidVector3& out, Range range = Finite, Presence presence = Presence::Required) const
            {
                if (!Value.IsValid() && presence == Optional)
                {
                    return true;
                }
                if (Value.GetArraySize() != 3)
                {
                    return Fail("3 つの数を配列 [x, y, z] で指定してください");
                }
                return Element(0).Number(out.X, range) && Element(1).Number(out.Y, range) &&
                       Element(2).Number(out.Z, range);
            }
        };

        bool ReadBoundaries(Field& object, LiquidSolverConfig& config)
        {
            using Boundary = Simulation::LiquidBoundaryType;
            constexpr Option<Boundary> Types[] = {{"wall", Boundary::Wall}, {"open", Boundary::Open}};
            constexpr const char* Names[] = {"min_x", "max_x", "min_y", "max_y", "min_z", "max_z"};
            for (size_t i = 0; i < std::size(Names); ++i)
            {
                if (!object.Get(Names[i]).Choice(config.Boundaries[i], Types, Optional))
                {
                    return false;
                }
            }
            return true;
        }

        bool ReadDomain(Field& object, LiquidSolverConfig& config)
        {
            const auto origin = object.Get("min_meters");
            double width = 0.0;
            if (!origin.Vector(config.Origin, Finite, Optional))
            {
                return false;
            }
            const auto extent = object.Get("width_meters");
            if (!extent.Number(width, Positive))
            {
                return false;
            }
            const auto cells = object.Get("cells");
            if (cells.Value.GetArraySize() != 3)
            {
                return cells.Fail("各軸の升目の数を配列 [x, y, z] で指定してください");
            }
            auto& nx = config.CellCountX;
            auto& ny = config.CellCountY;
            auto& nz = config.CellCountZ;
            if (!cells.Element(0).Integer(nx, 4, 1024) || !cells.Element(1).Integer(ny, 4, 1024) ||
                !cells.Element(2).Integer(nz, 4, 1024))
            {
                return false;
            }
            if (nx * ny * nz > (1u << 27))
            {
                return cells.Fail("3 軸の升目の数の積を 134217728 以下にしてください");
            }
            const double h = width / static_cast<double>(nx);
            if (h <= 0.0 || !std::isfinite(config.Origin.X + h * nx) ||
                !std::isfinite(config.Origin.Y + h * ny) || !std::isfinite(config.Origin.Z + h * nz))
            {
                return extent.Fail("升目の幅が正で、領域の最大の角が有限になるようにしてください。domain.min_meters は " +
                                   origin.Written() + "、domain.cells は " + cells.Written() + " です");
            }
            config.CellSize = h;
            return object.Get("gravity_mps2").Vector(config.Gravity, Finite, Optional) &&
                   object.Get("boundaries").Object(ReadBoundaries, config, Optional);
        }

        bool ReadFps(const Field& fps, FluidLiquidSpec& spec)
        {
            if (!fps.Value.IsArray())
            {
                return fps.Integer(spec.FpsNumerator, 1, UINT32_MAX, Optional);
            }
            if (fps.Value.GetArraySize() != 2)
            {
                return fps.Fail("配列は [分子, 分母] の 2 要素にしてください");
            }
            return fps.Element(0).Integer(spec.FpsNumerator, 1, UINT32_MAX) &&
                   fps.Element(1).Integer(spec.FpsDenominator, 1, UINT32_MAX);
        }

        bool ReadTime(Field& object, FluidLiquidSpec& spec)
        {
            double seconds = 0.0;
            if (!object.Get("warmup_seconds").Number(spec.WarmupSeconds, NonNegative, Optional))
            {
                return false;
            }
            const auto duration = object.Get("duration_seconds");
            if (!duration.Number(seconds, Positive))
            {
                return false;
            }
            const auto fps = object.Get("fps");
            if (!ReadFps(fps, spec))
            {
                return false;
            }
            const double rate = static_cast<double>(spec.FpsNumerator) / spec.FpsDenominator;
            const double count = std::round(seconds * rate);
            if (!std::isfinite(count) || count < 1 || count > Format::MaxFrameCount)
            {
                return duration.Fail("time.fps（" + (fps.Value.IsValid() ? fps.Written() : AnsiString("既定の 30")) +
                                     "）との積を四捨五入したコマ数を 1〜" + Decimal(Format::MaxFrameCount) +
                                     " にしてください");
            }
            spec.FrameCount = static_cast<uint32_t>(count);
            return true;
        }

        bool ReadDirection(const Field& field, LiquidVector3& direction, double speed)
        {
            if (speed > 0.0 && !field.Value.IsValid())
            {
                return field.Fail("speed_mps が 0 より大きいときは向きを指定してください");
            }
            return field.Vector(direction, Finite, Optional) &&
                   (direction.X != 0 || direction.Y != 0 || direction.Z != 0 ||
                    field.Fail("長さが 0 でない向きを指定してください"));
        }

        // 外積の計算で成分の積があふれないように、各ベクトルを最大成分で割る。
        LiquidVector3 Scaled(const LiquidVector3& v)
        {
            const double scale = (std::max)({std::abs(v.X), std::abs(v.Y), std::abs(v.Z)});
            return scale == 0.0 ? v : LiquidVector3{v.X / scale, v.Y / scale, v.Z / scale};
        }

        bool ReadBox(Field& object, auto& box, double speed = 0.0)
        {
            if (!object.Get("half_extents_meters").Vector(box.HalfExtents, Positive))
            {
                return false;
            }
            const auto direction = object.Get("direction");
            if (!ReadDirection(direction, box.Direction, speed))
            {
                return false;
            }
            const auto up = object.Get("up");
            if (!up.Vector(box.Up, Finite, Optional))
            {
                return false;
            }
            const auto a = Scaled(box.Direction);
            const auto b = Scaled(box.Up);
            if (a.X * b.Y == a.Y * b.X && a.Y * b.Z == a.Z * b.Y && a.Z * b.X == a.X * b.Z)
            {
                if (!up.Value.IsValid())
                {
                    return up.Fail("既定の [0,1,0] は " + direction.Path + "（" + direction.Written() +
                                   "）と平行です。どちらかの向きを変えてください");
                }
                return up.Fail(direction.Path + " と平行にならないように、長さが 0 でない向きを指定してください");
            }
            return true;
        }

        bool ReadSource(Field& object, LiquidSource& source)
        {
            using Shape = Simulation::LiquidSourceShape;
            using Mode = Simulation::LiquidSourceMode;
            constexpr Option<Shape> Shapes[] = {{"box", Shape::Box}, {"sphere", Shape::Sphere}};
            constexpr Option<Mode> Modes[] = {{"continuous", Mode::Continuous}, {"once", Mode::Once}};
            if (!object.Get("shape").Choice(source.Shape, Shapes) ||
                !object.Get("mode").Choice(source.Mode, Modes, Optional) ||
                !object.Get("center_meters").Vector(source.Center) ||
                !object.Get("speed_mps").Number(source.Speed, NonNegative, Optional))
            {
                return false;
            }
            if (source.Shape == Shape::Box)
            {
                source.Direction = {0.0, 0.0, 1.0};
                if (!ReadBox(object, source, source.Speed))
                {
                    return false;
                }
            }
            else if (!object.Get("radius_meters").Number(source.Radius, Positive) ||
                     !ReadDirection(object.Get("direction"), source.Direction, source.Speed))
            {
                return false;
            }
            if (!object.Get("start_seconds").Number(source.StartTime, NonNegative, Optional))
            {
                return false;
            }
            if (source.Mode == Mode::Once)
            {
                return true;
            }
            // 計算が終わるまで放出する。計算側は無限大を受け付けない。
            source.EndTime = MaxNumber;
            const auto end = object.Get("end_seconds");
            return end.Number(source.EndTime, NonNegative, Optional) &&
                   (source.EndTime >= source.StartTime || end.Fail("start_seconds 以上の時刻を指定してください"));
        }

        bool ReadObstacle(Field& object, FluidLiquidObstacle& obstacle)
        {
            using Shape = FluidLiquidObstacle::EShape;
            constexpr Option<Shape> Shapes[] =
            {
                {"box", Shape::Box}, {"sphere", Shape::Sphere}, {"capsule", Shape::Capsule}
            };
            if (!object.Get("shape").Choice(obstacle.Shape, Shapes))
            {
                return false;
            }
            if (obstacle.Shape == Shape::Capsule)
            {
                return object.Get("start_meters").Vector(obstacle.Start) &&
                       object.Get("end_meters").Vector(obstacle.End) &&
                       object.Get("radius_meters").Number(obstacle.Radius, Positive);
            }
            return object.Get("center_meters").Vector(obstacle.Center) &&
                   (obstacle.Shape == Shape::Box ? ReadBox(object, obstacle) :
                    object.Get("radius_meters").Number(obstacle.Radius, Positive));
        }

        bool ReadList(const Field& field, auto read, auto& items, Presence presence = Presence::Required)
        {
            if (!field.Value.IsValid() && presence == Optional)
            {
                return true;
            }
            if (!field.Value.IsArray() || (presence == Presence::Required && !field.Value.GetArraySize()))
            {
                return field.Fail(presence == Optional ? "配列を指定してください" : "1 個以上の源を配列で指定してください");
            }
            const Token* token = field.Raw + 1;
            for (size_t i = 0; i < field.Value.GetArraySize(); ++i)
            {
                Field item{field.Value.GetArrayElement(i), token, field.Path + "[" + Decimal(i) + "]", field.Error};
                if (!item.Object(read, items.emplace_back()))
                {
                    return false;
                }
                token += token->Count;
            }
            return true;
        }

        bool ReadSolver(Field& object, LiquidSolverConfig& config)
        {
            auto& axis = config.ParticlesPerCellAxis;
            if (!object.Get("particles_per_cell_axis").Integer(axis, 1, 4, Optional))
            {
                return false;
            }
            // 0 は計算側が粒の目標数から上下限を決める指定なので、そのまま渡す。
            const uint32_t target = axis * axis * axis;
            if (!object.Get("min_particles_per_cell").Integer(config.MinParticlesPerCell, 0, target, Optional))
            {
                return false;
            }
            const auto maximum = object.Get("max_particles_per_cell");
            if (!maximum.Integer(config.MaxParticlesPerCell, 0, UINT32_MAX, Optional))
            {
                return false;
            }
            if (config.MaxParticlesPerCell != 0 && config.MaxParticlesPerCell < target)
            {
                return maximum.Fail("0 または solver.particles_per_cell_axis の 3 乗（" +
                                    Decimal(target) + "）以上の整数を指定してください");
            }
            if (!object.Get("max_particles").Integer(config.MaxParticleCount, 1, UINT32_MAX, Optional) ||
                !object.Get("cfl").Number(config.CflNumber, {0, 5, "0 より大きく 5 以下の数"}, Optional))
            {
                return false;
            }
            const auto maxStep = object.Get("max_step_seconds");
            if (!maxStep.Number(config.MaxTimeStep, Positive, Optional))
            {
                return false;
            }
            const auto minStep = object.Get("min_step_seconds");
            if (!minStep.Number(config.MinTimeStep, Positive, Optional))
            {
                return false;
            }
            if (config.MinTimeStep > config.MaxTimeStep)
            {
                if (!minStep.Value.IsValid())
                {
                    return maxStep.Fail("solver.min_step_seconds の既定値 0.00001 以上にしてください");
                }
                const auto limit = maxStep.Value.IsValid() ? maxStep.Written() : AnsiString("既定の 1/60 秒");
                return minStep.Fail("solver.max_step_seconds（" + limit + "）以下にしてください");
            }
            return object.Get("pressure_tolerance").Number(config.PressureTolerance,
                       {0, 1, "0 より大きく 1 より小さい数", false, false}, Optional) &&
                   object.Get("pressure_max_iterations").Integer(config.PressureMaxIterations, 1, UINT32_MAX, Optional);
        }

        bool ReadSurface(Field& object, FluidLiquidSurfaceSpec& surface)
        {
            if (!object.Get("samples_per_cell").Integer(surface.SamplesPerCell, 1, 4, Optional) ||
                !object.Get("kernel_radius_cells").Number(surface.KernelRadiusCells,
                    {0.5, 4, "0.5 より大きく 4 以下の数"}, Optional))
            {
                return false;
            }
            const auto particle = object.Get("particle_radius_cells");
            return particle.Number(surface.ParticleRadiusCells, {0, 2, "0 より大きく 2 以下の数"}, Optional) &&
                   (surface.ParticleRadiusCells < surface.KernelRadiusCells ||
                    particle.Fail("surface.kernel_radius_cells より小さくしてください")) &&
                   object.Get("smoothing_iterations").Integer(surface.SmoothingIterations, 0, 32, Optional);
        }

        bool ReadSpec(Field& root, FluidLiquidSpec& spec)
        {
            using Material = Core::Asset::CookedMeshSequenceMaterial;
            constexpr Option<Material> Materials[] =
            {
                {"opaque", Material::Opaque}, {"translucent", Material::Translucent}, {"refraction", Material::Refraction}
            };
            const auto format = root.Get("format");
            if (format.Value.AsString() != FluidLiquidSpec::Format)
            {
                return format.Fail("文字列 norves.fluid_liquid を指定してください");
            }
            uint32_t version = 0;
            if (!root.Get("version").Integer(version, FluidLiquidSpec::Version, FluidLiquidSpec::Version))
            {
                return false;
            }
            const auto name = root.Get("name");
            const auto& text = name.Value.AsString();
            const auto allowed = [](char ch)
            {
                return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                       (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
            };
            if (text.empty() || text.size() > 64 || !std::all_of(text.begin(), text.end(), allowed))
            {
                return name.Fail("半角英数字と _、- だけで 1〜64 文字の名前を指定してください");
            }
            spec.Name = text;
            return root.Get("seed").Integer(spec.Solver.Seed, 0, UINT32_MAX, Optional) &&
                   root.Get("domain").Object(ReadDomain, spec.Solver) &&
                   root.Get("time").Object(ReadTime, spec) &&
                   ReadList(root.Get("sources"), ReadSource, spec.Sources) &&
                   ReadList(root.Get("obstacles"), ReadObstacle, spec.Obstacles, Optional) &&
                   root.Get("solver").Object(ReadSolver, spec.Solver, Optional) &&
                   root.Get("surface").Object(ReadSurface, spec.Surface, Optional) &&
                   root.Get("mesh").Object([](Field& mesh, uint32_t& limit)
                   {
                       return mesh.Get("max_triangles").Integer(limit, 4, Format::MaxFrameTriangleCount, Optional);
                   }, spec.MaxTriangles, Optional) &&
                   root.Get("material").Choice(spec.Material, Materials, Optional) &&
                   root.Get("limits").Object([](Field& limits, uint64_t& bytes)
                   {
                       return limits.Get("max_output_bytes").Integer(bytes, 1, (1ull << 53) - 1, Optional);
                   }, spec.MaxOutputBytes, Optional);
        }
    } // namespace

    bool ParseFluidLiquidSpec(Span<const uint8_t> utf8, FluidLiquidSpec& out, AnsiString& error)
    {
        error.clear();
        if (!utf8.data() || utf8.empty())
        {
            error = "$: 液体の記述を UTF-8 の JSON で指定してください（入力なし）。";
            return false;
        }
        auto text = utf8;
        if (text.size() >= 3 && text[0] == 0xef && text[1] == 0xbb && text[2] == 0xbf)
        {
            text = text.subspan(3);
        }
        VariableArray<Token> tokens;
        VariableArray<uint8_t> copy;
        if (!PrepareJson(text, tokens, copy, error))
        {
            return false;
        }
        Core::JsonDocument document;
        if (!Core::JsonDocument::TryParseUtf8(copy.empty() ? text : Span<const uint8_t>(copy), document))
        {
            error = "$: 液体の記述を正しい UTF-8 の JSON で指定してください。";
            return false;
        }

        FluidLiquidSpec parsed;
        Field root{document.GetRoot(), tokens.data(), {}, error};
        if (!root.Object(ReadSpec, parsed))
        {
            return false;
        }
        parsed.SourceBytes.assign(utf8.begin(), utf8.end());
        out = std::move(parsed);
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook
