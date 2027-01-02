// 煙の連番の記述を読み、計算区間と連番画像の制約を含めて検査する。
#include "FluidFlipbookSpec.h"

#include "Text/JsonDocument.h"
#include "Text/JsonUnicodeScalar.h"
#include "Text/UnicodeText.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::Container::AnsiString;
        using Core::Container::Span;
        using Core::Container::String;
        using Core::Container::VariableArray;
        using Core::JsonValue;
        using Spec = FluidFlipbookSpec;

        const char* Utf8(const char8_t* text)
        {
            return reinterpret_cast<const char*>(text);
        }

        AnsiString Decimal(auto value)
        {
            char text[64];
            const auto result = std::to_chars(text, text + sizeof(text) - 1, value);
            *result.ptr = 0;
            return text;
        }

        bool Equals(const String& text, const char* key)
        {
            size_t i = 0;
            while (i < text.size() && key[i] != 0 && text[i] == key[i])
            {
                ++i;
            }
            return i == text.size() && key[i] == 0;
        }

        AnsiString KeyText(const String& key)
        {
            AnsiString text;
            const bool bValid = Core::TextDetail::ForEachUnicodeScalar<String::value_type>(
                {key.data(), key.size()}, [&](uint32_t scalar)
                {
                    if (scalar < 0x20)
                    {
                        constexpr char Hex[] = "0123456789abcdef";
                        text += "\\u00";
                        text += Hex[scalar / 16];
                        text += Hex[scalar % 16];
                        return;
                    }
                    const auto encoded = Core::TextDetail::EncodeJsonUnicodeScalar<char>(scalar);
                    text.append(encoded.Units, encoded.Count);
                });
            return bValid && !text.empty() ? text : "\"\"";
        }

        // 再帰で読む前に深さを制限する。版 1 の最も深い配列・オブジェクトは 4 階層。
        bool PrepareJson(Span<const uint8_t> bytes, VariableArray<uint8_t>& copy, AnsiString& error)
        {
            size_t depth = 0;
            size_t line = 1;
            bool bString = false;
            for (size_t i = 0; i < bytes.size(); ++i)
            {
                const uint8_t ch = bytes[i];
                if (ch == '\n' || (ch == '\r' && (i + 1 == bytes.size() || bytes[i + 1] != '\n')))
                {
                    ++line;
                }
                if (bString && ch == '\\' && i + 1 < bytes.size())
                {
                    ++i;
                }
                else if (ch == '"')
                {
                    bString = !bString;
                }
                else if (!bString && (ch == '{' || ch == '['))
                {
                    if (++depth > 32)
                    {
                        error = "$: " + Decimal(line) + Utf8(u8" 行目の入れ子が深すぎます。版 1 の 4 階層以内にしてください");
                        return false;
                    }
                }
                else if (!bString && depth && (ch == '}' || ch == ']'))
                {
                    --depth;
                }
                else if (!bString && (ch == '-' || (ch >= '0' && ch <= '9')))
                {
                    // double の範囲外だと JsonDocument が欄名を返す前に止まる。
                    // どの欄にも許されない null に置き換え、他の誤りと同じ順で診断する。
                    const char* first = reinterpret_cast<const char*>(bytes.data() + i);
                    double number = 0.0;
                    const auto parsed = std::from_chars(first, first + (bytes.size() - i), number);
                    const size_t length = static_cast<size_t>(parsed.ptr - first);
                    if (parsed.ec == std::errc::result_out_of_range && length >= 4)
                    {
                        if (copy.empty())
                        {
                            copy.assign(bytes.begin(), bytes.end());
                        }
                        std::copy_n("null", 4, copy.data() + i);
                        std::fill_n(copy.data() + i + 4, length - 4, ' ');
                    }
                    if (length > 0)
                    {
                        i += length - 1;
                    }
                }
            }
            return true;
        }

        AnsiString JsonError(Span<const uint8_t> bytes, const String& detail)
        {
            const auto message = Utf8(u8"正しい UTF-8 の JSON を指定してください");
            constexpr String::value_type Marker[] = TEXT(" at position ");
            const size_t start = detail.find(Marker);
            if (start == String::npos)
            {
                return AnsiString("$: ") + message;
            }
            size_t position = 0;
            for (size_t i = start + sizeof(Marker) / sizeof(Marker[0]) - 1; i < detail.size(); ++i)
            {
                position = position * 10 + static_cast<size_t>(detail[i] - '0');
            }

            // 解析位置は UTF-8 のバイト数とは限らず、ネイティブ文字の単位で数える。
            size_t line = 1;
            size_t units = 0;
            for (size_t i = 0; i < bytes.size() && units < position; ++i)
            {
                const auto ch = bytes[i];
                if (ch == '\r' || (ch == '\n' && (i == 0 || bytes[i - 1] != '\r')))
                {
                    ++line;
                }
                if (sizeof(String::value_type) == 1 || (ch & 0xc0) != 0x80)
                {
                    units += sizeof(String::value_type) == 2 && ch >= 0xf0 ? 2 : 1;
                }
            }
            return "$: " + Decimal(line) + Utf8(u8" 行目付近を読めません。") + message;
        }

        enum class Presence
        {
            Required,
            Optional
        };

        constexpr auto Optional = Presence::Optional;
        constexpr double Infinity = std::numeric_limits<double>::infinity();

        struct Range
        {
            double Lower;
            double Upper;
            bool bExcludeLower = false;
        };

        constexpr Range Finite{-Infinity, Infinity};
        constexpr Range NonNegative{0, Infinity};
        constexpr Range Positive{0, Infinity, true};
        constexpr Range Unit{0, 1};

        struct Field
        {
            JsonValue Value;
            AnsiString Path;
            AnsiString& Error;
            VariableArray<size_t> ReadIndices{};

            bool Fail(const AnsiString& message, bool bShowNumber = true) const
            {
                if (Error.empty())
                {
                    Error = Path.empty() ? "$" : Path;
                    Error += ": ";
                    Error += message;
                    if (bShowNumber && Value.IsNumber())
                    {
                        Error += Utf8(u8"(値 ");
                        Error += Decimal(Value.AsNumber()) + ")";
                    }
                }
                return false;
            }

            AnsiString ChildPath(const AnsiString& key) const
            {
                return Path.empty() ? key : Path + "." + key;
            }

            // 記述の順で欄を取り出す。重複もその欄の番で報告し、残った欄だけが未知の欄になる。
            Field Get(const char* key)
            {
                return Get(key, Error);
            }

            Field Get(const char* key, AnsiString& error)
            {
                Field child{{}, ChildPath(key), error};
                for (size_t i = 0; i < Value.GetObjectSize(); ++i)
                {
                    if (Equals(Value.GetMemberName(i), key))
                    {
                        if (child.Value.IsValid())
                        {
                            child.Fail(Utf8(u8"同じ欄は 1 回だけ指定してください"));
                            break;
                        }
                        child.Value = Value.GetMemberValue(i);
                        ReadIndices.push_back(i);
                    }
                }
                return child;
            }

            bool Object(auto read, Presence presence = Presence::Required)
            {
                if (!Value.IsValid() && presence == Optional)
                {
                    return true;
                }
                if (!Value.IsObject())
                {
                    return Fail(Utf8(u8"JSON オブジェクトを指定してください"));
                }
                if (!read(*this) || !Error.empty())
                {
                    return false;
                }
                for (size_t i = 0; i < Value.GetObjectSize(); ++i)
                {
                    if (std::find(ReadIndices.begin(), ReadIndices.end(), i) == ReadIndices.end())
                    {
                        Field unknown{Value.GetMemberValue(i), ChildPath(KeyText(Value.GetMemberName(i))), Error};
                        return unknown.Fail(Utf8(u8"未知の欄です。版 1 で定義された欄だけを指定してください"));
                    }
                }
                return true;
            }

            bool UInt(uint32_t& out, uint32_t lower, uint32_t upper, Presence presence = Presence::Required) const
            {
                if (!Value.IsValid() && presence == Optional)
                {
                    return true;
                }
                const double number = Value.AsNumber();
                if (!Value.IsIntegerLiteral() || !std::isfinite(number) || number < lower || number > upper)
                {
                    AnsiString message = Utf8(u8"小数点や指数を使わずに");
                    if (lower == upper)
                    {
                        message += Utf8(u8"整数 ") + Decimal(lower) + " ";
                    }
                    else
                    {
                        message += " " + Decimal(lower) + Utf8(u8" 以上 ") + Decimal(upper) + Utf8(u8" 以下の整数");
                    }
                    // 8.0 や 1e1 を変換後の整数で表示すると、書き方の誤りが見えなくなる。
                    return Fail(message + Utf8(u8"を指定してください"), Value.IsIntegerLiteral());
                }
                out = static_cast<uint32_t>(number);
                return true;
            }

            bool Number(double& out, Range range, Presence presence = Presence::Required) const
            {
                if (!Value.IsValid() && presence == Optional)
                {
                    return true;
                }
                const double number = Value.AsNumber();
                if (!Value.IsNumber() || !std::isfinite(number) || number > range.Upper ||
                    (range.bExcludeLower ? number <= range.Lower : number < range.Lower))
                {
                    AnsiString message;
                    if (std::isfinite(range.Lower))
                    {
                        message += Decimal(range.Lower);
                        if (std::isfinite(range.Upper))
                        {
                            message += range.bExcludeLower ? Utf8(u8" より大きく ") : Utf8(u8" 以上 ");
                            message += Decimal(range.Upper) + Utf8(u8" 以下の");
                        }
                        else
                        {
                            message += range.bExcludeLower ? Utf8(u8" より大きい") : Utf8(u8" 以上の");
                        }
                    }
                    return Fail(message + Utf8(u8"有限の数を指定してください"));
                }
                out = number;
                return true;
            }

            bool Pair(Spec::Pair& out, Range range, Presence presence = Presence::Required) const
            {
                if (!Value.IsValid() && presence == Optional)
                {
                    return true;
                }
                if (!Value.IsArray() || Value.GetArraySize() != 2)
                {
                    return Fail(Utf8(u8"2 つの数を配列 [x, y] で指定してください"));
                }
                return Field{Value.GetArrayElement(0), Path + "[0]", Error}.Number(out.X, range) &&
                       Field{Value.GetArrayElement(1), Path + "[1]", Error}.Number(out.Y, range);
            }

            bool Edge(Spec::Boundary& out) const
            {
                if (!Value.IsValid())
                {
                    return true;
                }
                if (Equals(Value.AsString(), "open"))
                {
                    out = Spec::Boundary::Open;
                }
                else if (Equals(Value.AsString(), "wall"))
                {
                    out = Spec::Boundary::Wall;
                }
                else
                {
                    return Fail(Utf8(u8"文字列 open または wall を指定してください"));
                }
                return true;
            }

            bool Name(AnsiString& out) const
            {
                const auto& name = Value.AsString();
                const auto allowed = [](auto ch)
                {
                    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                           (ch >= '0' && ch <= '9') || ch == '_' || ch == '-';
                };
                if (name.empty() || name.size() > 63 || !std::all_of(name.begin(), name.end(), allowed))
                {
                    return Fail(Utf8(u8"半角英数字・_・- だけで 1〜63 文字の名前を指定してください"));
                }
                for (auto ch : name)
                {
                    out.push_back(static_cast<char>(ch));
                }
                return true;
            }
        };

        bool ReadAtlas(Field& object, Spec& spec)
        {
            auto& atlas = spec.Atlas;
            if (!object.Get("columns").UInt(atlas.Columns, 1, 64) ||
                !object.Get("rows").UInt(atlas.Rows, 1, 64))
            {
                return false;
            }
            const auto count = object.Get("frame_count");
            if (!count.UInt(atlas.FrameCount, 1, atlas.Columns * atlas.Rows))
            {
                return false;
            }
            if (atlas.FrameCount / spec.Time.DurationSeconds > 240.0)
            {
                return count.Fail(Utf8(u8"time.duration_seconds に対して毎秒 240 コマ以下にしてください"));
            }
            const auto width = object.Get("frame_width");
            if (!width.UInt(atlas.FrameWidth, 4, 2048))
            {
                return false;
            }
            if (atlas.FrameWidth * atlas.Columns > 8192)
            {
                return width.Fail(Utf8(u8"columns との積を 8192 画素以下にしてください"));
            }
            const auto height = object.Get("frame_height");
            if (!height.UInt(atlas.FrameHeight, 4, 2048))
            {
                return false;
            }
            if (atlas.FrameHeight * atlas.Rows > 8192)
            {
                return height.Fail(Utf8(u8"rows との積を 8192 画素以下にしてください"));
            }
            const auto cells = object.Get("cells_per_pixel");
            if (!cells.UInt(atlas.CellsPerPixel, 1, 8, Optional))
            {
                return false;
            }
            return std::max(atlas.FrameWidth, atlas.FrameHeight) * atlas.CellsPerPixel <= 4096 ||
                   cells.Fail(Utf8(u8"frame_width、frame_height との積をそれぞれ 4096 以下にしてください"));
        }

        bool ReadNoiseScaleAndRate(Field& object, const Spec& spec, double& scaleMeters, double& rate)
        {
            const double width = spec.Domain.WidthMeters;
            const double height = width * spec.Atlas.FrameHeight / spec.Atlas.FrameWidth;
            // 長辺に並ぶ雑音の升目を 100 万個までに抑える。下限が 0 に丸まっても大きさは正に保つ。
            const double minimum = std::max(std::max(width, height) / 1'000'000.0,
                                            std::numeric_limits<double>::denorm_min());
            return object.Get("scale_meters").Number(scaleMeters, {minimum, Infinity}) &&
                   object.Get("rate").Number(rate, {0, 1000});
        }

        bool ReadSource(Field& object, const Spec& spec, Spec::Source& source)
        {
            if (!object.Get("center_meters").Pair(source.CenterMeters, Finite) ||
                !object.Get("radius_meters").Number(source.RadiusMeters, Positive) ||
                !object.Get("edge_softness").Number(source.EdgeSoftness, Unit, Optional) ||
                !object.Get("start_seconds").Number(source.StartSeconds, NonNegative, Optional))
            {
                return false;
            }
            const auto end = object.Get("end_seconds");
            if (!end.Number(source.EndSeconds, NonNegative, Optional))
            {
                return false;
            }
            if (source.EndSeconds < source.StartSeconds)
            {
                return end.Fail(Utf8(u8"start_seconds 以上の時刻を指定してください"));
            }
            return object.Get("density_rate").Number(source.DensityRate, NonNegative) &&
                   object.Get("temperature_rate").Number(source.TemperatureRate, NonNegative, Optional) &&
                   object.Get("velocity_mps").Pair(source.VelocityMps, Finite, Optional) &&
                   object.Get("velocity_rate").Number(source.VelocityRate, NonNegative, Optional) &&
                   object.Get("noise").Object([&](Field& noise)
                   {
                       return noise.Get("amount").Number(source.Noise.Amount, Unit) &&
                              ReadNoiseScaleAndRate(noise, spec, source.Noise.ScaleMeters, source.Noise.Rate);
                   }, Optional);
        }

        bool ReadSources(const Field& field, Spec& spec)
        {
            const size_t count = field.Value.GetArraySize();
            if (count < 1 || count > 64)
            {
                return field.Fail(Utf8(u8"煙の発生源を 1〜64 個の配列で指定してください"));
            }
            spec.Sources.resize(count);
            for (size_t i = 0; i < count; ++i)
            {
                Field item{field.Value.GetArrayElement(i), "sources[" + Decimal(i) + "]", field.Error};
                if (!item.Object([&](Field& object)
                    {
                        return ReadSource(object, spec, spec.Sources[i]);
                    }))
                {
                    return false;
                }
            }
            return true;
        }

        bool CheckInterval(const Field& sources, const Spec& spec)
        {
            const uint32_t frames = spec.Atlas.FrameCount;
            const uint32_t steps = spec.Loop.bEnabled ? frames + spec.Loop.BlendFrames : frames - 1;
            const double end = spec.Time.WarmupSeconds + spec.Time.DurationSeconds * steps / frames;
            if (end == 0.0)
            {
                return sources.Fail(Utf8(u8"1 コマで助走がないと煙が出ません。time.warmup_seconds を正にするか、"
                                         "atlas.frame_count を増やしてください"));
            }
            for (const auto& source : spec.Sources)
            {
                // 開始時刻は非負なので、両方の終了時刻より早ければ重なりに長さがある。
                if (source.StartSeconds < end && source.StartSeconds < source.EndSeconds)
                {
                    return true;
                }
            }
            return sources.Fail(Utf8(u8"少なくとも 1 つの発生源が計算区間（0 秒から ") + Decimal(end) +
                                Utf8(u8" 秒まで）に煙を出すようにしてください。時刻が一点で重なるだけでは足りません"));
        }

        bool ReadLoop(Field& object, Spec& spec)
        {
            const auto enabled = object.Get("enabled");
            if (enabled.Value.IsValid() && !enabled.Value.IsBoolean())
            {
                return enabled.Fail(Utf8(u8"true または false を指定してください"));
            }
            spec.Loop.bEnabled = enabled.Value.AsBool();
            const auto blend = object.Get("blend_frames");
            if (spec.Loop.bEnabled)
            {
                const uint32_t frames = spec.Atlas.FrameCount;
                return blend.UInt(spec.Loop.BlendFrames, Spec::LoopSpec::MinBlendFrames(frames), frames);
            }
            return blend.UInt(spec.Loop.BlendFrames, 0, 0, Optional);
        }

        bool ReadSpec(Field& root, Spec& spec)
        {
            const auto format = root.Get("format");
            if (!Equals(format.Value.AsString(), Spec::Format))
            {
                return format.Fail(Utf8(u8"文字列 norves.fluid_flipbook を指定してください"));
            }
            uint32_t version = 0;
            if (!root.Get("version").UInt(version, Spec::Version, Spec::Version) ||
                !root.Get("name").Name(spec.Name) ||
                !root.Get("seed").UInt(spec.Seed, 0, UINT32_MAX))
            {
                return false;
            }
            if (!root.Get("domain").Object([&](Field& domain)
                {
                    return domain.Get("width_meters").Number(spec.Domain.WidthMeters, {0, 10000, true}) &&
                           domain.Get("left").Edge(spec.Domain.Left) &&
                           domain.Get("right").Edge(spec.Domain.Right) &&
                           domain.Get("bottom").Edge(spec.Domain.Bottom) &&
                           domain.Get("top").Edge(spec.Domain.Top);
                }) ||
                !root.Get("time").Object([&](Field& time)
                {
                    return time.Get("duration_seconds").Number(spec.Time.DurationSeconds, {0, 600, true}) &&
                           time.Get("warmup_seconds").Number(spec.Time.WarmupSeconds, {0, 600}, Optional) &&
                           time.Get("max_step_seconds").Number(spec.Time.MaxStepSeconds, {0, 1, true}, Optional) &&
                           time.Get("cfl").Number(spec.Time.Cfl, {0, 4, true}, Optional);
                }) ||
                !root.Get("atlas").Object([&](Field& atlas)
                {
                    return ReadAtlas(atlas, spec);
                }))
            {
                return false;
            }

            const auto sources = root.Get("sources");
            if (!ReadSources(sources, spec))
            {
                return false;
            }
            // 発生期間の検査に必要な繰り返し設定を先に読む。設定自体の誤りは本来の順で返す。
            AnsiString loopError;
            const bool bLoopValid = root.Get("loop", loopError).Object([&](Field& loop)
            {
                return ReadLoop(loop, spec);
            }, Optional);
            if (bLoopValid && !CheckInterval(sources, spec))
            {
                return false;
            }
            if (!root.Get("buoyancy").Object([&](Field& buoyancy)
                {
                    return buoyancy.Get("temperature_mps2").Number(spec.Buoyancy.TemperatureMps2, Finite) &&
                           buoyancy.Get("density_mps2").Number(spec.Buoyancy.DensityMps2, Finite);
                }) ||
                !root.Get("vorticity").Object([&](Field& vorticity)
                {
                    return vorticity.Get("confinement").Number(spec.Vorticity.Confinement, NonNegative);
                }) ||
                !root.Get("turbulence").Object([&](Field& turbulence)
                {
                    return turbulence.Get("strength_mps2").Number(spec.Turbulence.StrengthMps2, NonNegative) &&
                           ReadNoiseScaleAndRate(turbulence, spec, spec.Turbulence.ScaleMeters, spec.Turbulence.Rate);
                }, Optional) ||
                !root.Get("dissipation").Object([&](Field& dissipation)
                {
                    return dissipation.Get("density_rate").Number(spec.Dissipation.DensityRate, NonNegative) &&
                           dissipation.Get("temperature_rate").Number(spec.Dissipation.TemperatureRate, NonNegative) &&
                           dissipation.Get("velocity_rate").Number(spec.Dissipation.VelocityRate, NonNegative);
                }) ||
                !root.Get("pressure").Object([&](Field& pressure)
                {
                    return pressure.Get("tolerance").Number(spec.Pressure.Tolerance, {0, 0.1, true}, Optional) &&
                           pressure.Get("max_iterations").UInt(spec.Pressure.MaxIterations, 1, 100000, Optional);
                }, Optional))
            {
                return false;
            }
            if (!bLoopValid)
            {
                root.Error = std::move(loopError);
                return false;
            }
            return root.Get("output").Object([&](Field& output)
            {
                return output.Get("density_max").Number(spec.Output.DensityMax, NonNegative, Optional) &&
                       output.Get("temperature_max").Number(spec.Output.TemperatureMax, NonNegative, Optional) &&
                       output.Get("motion_scale").Pair(spec.Output.MotionScale, {0, 4}, Optional) &&
                       output.Get("edge_fade").Number(spec.Output.EdgeFade, {0, 0.5}, Optional);
            }, Optional);
        }
    }

    bool ParseFluidFlipbookSpec(Span<const uint8_t> utf8, FluidFlipbookSpec& out, AnsiString& error)
    {
        error.clear();
        if (!utf8.data() && !utf8.empty())
        {
            error = Utf8(u8"$: 正しい UTF-8 の JSON を指定してください");
            return false;
        }
        if (utf8.size() >= 3 && utf8[0] == 0xef && utf8[1] == 0xbb && utf8[2] == 0xbf)
        {
            utf8 = {utf8.data() + 3, utf8.size() - 3};
        }
        VariableArray<uint8_t> copy;
        if (!PrepareJson(utf8, copy, error))
        {
            return false;
        }
        if (!copy.empty())
        {
            utf8 = {copy.data(), copy.size()};
        }
        Core::JsonDocument document;
        String detail;
        if (!Core::JsonDocument::TryParseUtf8(utf8, document, &detail))
        {
            error = JsonError(utf8, detail);
            return false;
        }
        FluidFlipbookSpec parsed;
        Field root{document.GetRoot(), {}, error};
        if (!root.Object([&](Field& object)
            {
                return ReadSpec(object, parsed);
            }))
        {
            return false;
        }
        out = std::move(parsed);
        return true;
    }
}
