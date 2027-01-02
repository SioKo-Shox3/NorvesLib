#include "MeshSequenceSpec.h"

#include "AssetCookOutput.h"
#include "NativeCookPath.h"
#include "Resource/ImportSettingsFile.h"
#include "Text/JsonDocument.h"
#include "Text/UnicodeText.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <system_error>
#include <utility>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        namespace Format = Core::Asset::CookedMeshSequenceFormatV0;
        using Core::Container::AnsiString;
        using Core::Container::VariableArray;
        using Core::JsonValue;
        using Path = std::filesystem::path;

        AnsiString Decimal(uint64_t value, size_t width = 0)
        {
            char digits[20];
            const auto end = std::to_chars(digits, digits + sizeof(digits), value);
            const size_t length = static_cast<size_t>(end.ptr - digits);
            AnsiString result;
            if (length < width)
            {
                result.append(width - length, '0');
            }
            result.append(digits, length);
            return result;
        }

        // 未定義の欄名に NUL や改行が含まれても、診断が途中で切れないようにする。
        AnsiString DisplayFieldName(const AnsiString& name)
        {
            AnsiString result;
            for (const unsigned char ch : name)
            {
                if (ch < 0x20)
                {
                    constexpr char Hex[] = "0123456789abcdef";
                    result += "\\u00";
                    result += Hex[ch >> 4];
                    result += Hex[ch & 15];
                }
                else
                {
                    result += static_cast<char>(ch);
                }
            }
            if (result.empty())
            {
                result = "「」";
            }
            return result;
        }

        // 数値が double の範囲を超えると、欄の検査より前に JSON の解析が止まる。
        // 数値と数値配列では、解析位置から直前の欄名まで戻って表示する。
        AnsiString DescribeJsonError(Core::Container::Span<const uint8_t> text, const AnsiString& detail)
        {
            constexpr char Marker[] = " at position ";
            constexpr auto Fallback = "メッシュ列の記述を UTF-8 の JSON として解析できません。";
            const size_t marker = detail.find(Marker);
            if (marker == AnsiString::npos || detail.find("JSON数値") != 0)
            {
                return Fallback;
            }
            size_t position = 0;
            const auto parsed = std::from_chars(detail.data() + marker + (sizeof(Marker) - 1), detail.end(), position);
            if (parsed.ec != std::errc{} || parsed.ptr != detail.end() || position > text.size())
            {
                return Fallback;
            }
            while (position > 0 && text[position - 1] != ':')
            {
                --position;
            }
            if (position == 0)
            {
                return Fallback;
            }
            --position;
            while (position > 0 && Core::TextDetail::IsJsonWhitespace(text[position - 1]))
            {
                --position;
            }
            if (position < 2 || text[position - 1] != '"')
            {
                return Fallback;
            }
            size_t start = position - 2;
            while (start > 0 && text[start] != '"')
            {
                --start;
            }
            Core::JsonDocument key;
            if (!Core::JsonDocument::TryParseUtf8({text.data() + start, position - start}, key) ||
                !key.GetRoot().IsString())
            {
                return Fallback;
            }
            return DisplayFieldName(key.GetRoot().AsString()) + " の数値は double で表せる範囲を超えています。";
        }

        template<size_t Count>
        bool CheckFields(JsonValue object, const char* parent, const char* const (&names)[Count], AnsiString& error)
        {
            if (!object.IsObject())
            {
                error = AnsiString(parent) + " には JSON オブジェクトを指定してください。";
                return false;
            }
            // FindMember では同じ名前の最初の値しか見えないので、先に全欄を列挙する。
            bool bSeen[Count] = {};
            for (size_t i = 0; i < object.GetObjectSize(); ++i)
            {
                const auto& name = object.GetMemberName(i);
                const auto field = std::find(names, names + Count, name);
                if (field == names + Count || bSeen[field - names])
                {
                    error = parent;
                    error += ".";
                    error += DisplayFieldName(name);
                    error += field == names + Count ? " は未定義の欄です。" : " が重複しています。";
                    return false;
                }
                bSeen[field - names] = true;
            }
            return true;
        }

        template<typename UInt>
        bool ReadInteger(JsonValue value, const char* field, uint64_t minimum, uint64_t maximum,
                         UInt& out, AnsiString& error)
        {
            if (!value.IsIntegerLiteral() || value.AsNumber() < static_cast<double>(minimum) ||
                value.AsNumber() > static_cast<double>(maximum))
            {
                error = AnsiString(field) + " には " + Decimal(minimum) + "〜" + Decimal(maximum) +
                        " の整数を指定してください。";
                return false;
            }
            out = static_cast<UInt>(value.AsNumber());
            return true;
        }

        bool ReadFps(JsonValue fps, MeshSequenceSpec& spec, AnsiString& error)
        {
            if (!fps.IsValid())
            {
                return true;
            }
            if (!fps.IsArray())
            {
                return ReadInteger(fps, "fps", 1, UINT32_MAX, spec.FpsNumerator, error);
            }
            if (fps.GetArraySize() != 2)
            {
                error = "fps の配列には [分子, 分母] の 2 要素を指定してください。";
                return false;
            }
            return ReadInteger(fps.GetArrayElement(0), "fps[0]", 1, UINT32_MAX, spec.FpsNumerator, error) &&
                   ReadInteger(fps.GetArrayElement(1), "fps[1]", 1, UINT32_MAX, spec.FpsDenominator, error);
        }

        bool ReadMaterial(JsonValue material, MeshSequenceSpec& spec, AnsiString& error)
        {
            using Material = Core::Asset::CookedMeshSequenceMaterial;
            if (!material.IsValid() || material.AsString() == "opaque")
            {
                return true;
            }
            if (material.AsString() == "translucent")
            {
                spec.Material = Material::Translucent;
            }
            else if (material.AsString() == "refraction")
            {
                spec.Material = Material::Refraction;
            }
            else
            {
                error = "material には opaque、translucent、refraction のいずれかを指定してください。";
                return false;
            }
            return true;
        }

        bool ReadVelocity(JsonValue velocity, MeshSequenceSpec& spec, AnsiString& error)
        {
            if (!velocity.IsValid())
            {
                return true;
            }
            constexpr const char* Names[] = {"attribute", "scale"};
            if (!CheckFields(velocity, "velocity", Names, error))
            {
                return false;
            }
            if (const auto attribute = velocity.FindMember("attribute"); attribute.IsValid())
            {
                const auto& name = attribute.AsString();
                if (name.size() < 2 || name.size() > 64 || name[0] != '_' ||
                    !std::all_of(name.begin(), name.end(), [](char ch) { return ch >= '!' && ch <= '~'; }))
                {
                    error = "velocity.attribute は _ で始め、空白を除く印字可能な ASCII 文字で 2〜64 文字にしてください。";
                    return false;
                }
                spec.VelocityAttribute = name;
            }
            if (const auto scale = velocity.FindMember("scale"); scale.IsValid())
            {
                if (!scale.IsNumber() || !std::isfinite(scale.AsNumber()) || scale.AsNumber() <= 0)
                {
                    error = "velocity.scale には 0 より大きい有限の数を指定してください。";
                    return false;
                }
                spec.VelocityScale = scale.AsNumber();
            }
            return true;
        }

        bool ReadLimits(JsonValue limits, MeshSequenceSpec& spec, AnsiString& error)
        {
            if (!limits.IsValid())
            {
                return true;
            }
            constexpr const char* Names[] = {"max_vertices", "max_triangles", "max_frame_input_bytes", "max_output_bytes"};
            if (!CheckFields(limits, "limits", Names, error))
            {
                return false;
            }
            constexpr uint64_t MaxBytes = (1ull << 53) - 1;
            const auto read = [&](const char* key, uint64_t minimum, uint64_t maximum, auto& out)
            {
                const auto value = limits.FindMember(key);
                return !value.IsValid() ||
                       ReadInteger(value, (AnsiString("limits.") + key).c_str(), minimum, maximum, out, error);
            };
            return read("max_vertices", 3, Format::MaxFrameVertexCount, spec.MaxFrameVertices) &&
                   read("max_triangles", 1, Format::MaxFrameTriangleCount, spec.MaxFrameTriangles) &&
                   read("max_frame_input_bytes", 1, MaxBytes, spec.MaxFrameInputBytes) &&
                   read("max_output_bytes", 1, MaxBytes, spec.MaxOutputBytes);
        }

        struct FramePattern
        {
            Path Directory;
            AnsiString Prefix;
            AnsiString Suffix;
            size_t Width = 0;
        };

        bool ReadPattern(JsonValue value, const Path& parent, FramePattern& pattern, AnsiString& error)
        {
            const auto& text = value.AsString();
            if (text.empty() || text.find('\0') != AnsiString::npos)
            {
                error = "frames.pattern には NUL を含まないパスを指定してください。";
                return false;
            }
            const Path path = Core::Gltf::MakeNativeSourcePath(text);
            AnsiString name;
            if ((!path.is_absolute() && path.has_root_path()) ||
                !Detail::EncodeCookPathUtf8(path.filename(), name) || name.empty())
            {
                error = "frames.pattern には記述ファイルからの相対パスか絶対パスでファイル名を指定してください。";
                return false;
            }

            // フォルダ名に含まれる # は置換しない。
            const size_t first = name.find('#');
            const size_t last = name.FindLast('#');
            if (first == AnsiString::npos || last - first >= 10 ||
                !std::all_of(name.begin() + first, name.begin() + last + 1, [](char ch) { return ch == '#'; }))
            {
                error = "frames.pattern のファイル名には # を 1〜10 個続けて 1 か所だけ入れてください。";
                return false;
            }
            const size_t dot = name.FindLast('.');
            AnsiString extension = dot == AnsiString::npos ? AnsiString{} : name.substr(dot);
            for (auto& ch : extension)
            {
                if (ch >= 'A' && ch <= 'Z')
                {
                    ch = static_cast<char>(ch - 'A' + 'a');
                }
            }
            if (extension != ".glb" && extension != ".gltf")
            {
                error = "frames.pattern の拡張子は .glb か .gltf にしてください。";
                return false;
            }
            pattern.Directory = (parent / path.parent_path()).lexically_normal();
            pattern.Prefix = name.substr(0, first);
            pattern.Suffix = name.substr(last + 1);
            pattern.Width = last - first + 1;
            return true;
        }

        bool ReadFrames(JsonValue frames, const Path& parent, FramePattern& pattern,
                        MeshSequenceSpec& spec, AnsiString& error)
        {
            constexpr const char* Names[] = {"pattern", "first", "last", "empty"};
            uint32_t first = 0, last = 0;
            if (!CheckFields(frames, "frames", Names, error) ||
                !ReadPattern(frames.FindMember("pattern"), parent, pattern, error) ||
                !ReadInteger(frames.FindMember("first"), "frames.first", 0, UINT32_MAX, first, error) ||
                !ReadInteger(frames.FindMember("last"), "frames.last", 0, UINT32_MAX, last, error))
            {
                return false;
            }
            if (first > last)
            {
                error = "frames.first は frames.last 以下にしてください。";
                return false;
            }
            const uint64_t count = static_cast<uint64_t>(last) - first + 1;
            if (count > Format::MaxFrameCount)
            {
                error = "frames.first から frames.last までの上限は " + Decimal(Format::MaxFrameCount) +
                        " 件です。最初に上限を超える番号は " + Decimal(uint64_t{first} + Format::MaxFrameCount) + " です。";
                return false;
            }
            // 最後の番号が UINT32_MAX でも、番号を増やして 0 に戻ることがないようにする。
            spec.Frames.resize(static_cast<size_t>(count));
            for (size_t i = 0; i < spec.Frames.size(); ++i)
            {
                spec.Frames[i].Number = static_cast<uint32_t>(uint64_t{first} + i);
            }

            const auto empty = frames.FindMember("empty");
            if (empty.IsValid() && !empty.IsArray())
            {
                error = "frames.empty には空のフレームの番号を配列で指定してください。";
                return false;
            }
            for (size_t i = 0; i < empty.GetArraySize(); ++i)
            {
                uint32_t number = 0;
                if (!ReadInteger(empty.GetArrayElement(i), "frames.empty", first, last, number, error))
                {
                    return false;
                }
                auto& frame = spec.Frames[number - first];
                if (frame.bEmpty)
                {
                    error = "frames.empty で番号 " + Decimal(number) + " が重複しています。";
                    return false;
                }
                frame.bEmpty = true;
            }
            return true;
        }

        // 昇順の番号を連続する範囲にまとめる。省略分は範囲の数ではなく番号の件数で示す。
        void AppendRanges(AnsiString& error, const char* message, const VariableArray<uint32_t>& numbers)
        {
            if (numbers.empty())
            {
                return;
            }
            error += message;
            error += "（全 " + Decimal(numbers.size()) + " 件）";
            size_t i = 0;
            for (size_t group = 0; i < numbers.size() && group < 16; ++group)
            {
                const uint32_t first = numbers[i++];
                while (i < numbers.size() && uint64_t{numbers[i - 1]} + 1 == numbers[i])
                {
                    ++i;
                }
                if (group != 0)
                {
                    error += ", ";
                }
                error += Decimal(first);
                if (numbers[i - 1] != first)
                {
                    error += "-" + Decimal(numbers[i - 1]);
                }
            }
            if (i < numbers.size())
            {
                error += "、ほか " + Decimal(numbers.size() - i) + " 件";
            }
            error += "。";
        }

        bool ResolveFiles(const FramePattern& pattern, MeshSequenceSpec& spec, AnsiString& error)
        {
            VariableArray<uint32_t> missing, unavailable, notRegular, unexpected;
            AnsiString firstMissingName;
            bool bAllEmpty = true;
            for (auto& frame : spec.Frames)
            {
                bAllEmpty &= frame.bEmpty;
                const auto name = pattern.Prefix + Decimal(frame.Number, pattern.Width) + pattern.Suffix;
                Path path = pattern.Directory / Core::Gltf::MakeNativeSourcePath(name);
                std::error_code ec;
                const auto status = std::filesystem::status(path, ec);
                // Windows で無効な名前やネットワークのエラーを欠番に数えない。
                const bool bMissing = status.type() == std::filesystem::file_type::not_found &&
                    (!ec || (ec.category() == std::system_category() &&
                             Core::AssetImport::IsMissingWindowsSettingsFileError(static_cast<uint32_t>(ec.value()))));
                if (bMissing && frame.bEmpty)
                {
                    continue;
                }
                if (bMissing)
                {
                    if (missing.empty())
                    {
                        firstMissingName = name;
                    }
                    missing.push_back(frame.Number);
                }
                else if (ec || !std::filesystem::status_known(status) ||
                         status.type() == std::filesystem::file_type::unknown)
                {
                    unavailable.push_back(frame.Number);
                }
                else if (!std::filesystem::is_regular_file(status))
                {
                    notRegular.push_back(frame.Number);
                }
                else if (frame.bEmpty)
                {
                    unexpected.push_back(frame.Number);
                }
                else
                {
                    frame.Path = std::move(path);
                }
            }

            AppendRanges(error, "ファイルが見つからない番号", missing);
            if (!missing.empty())
            {
                error += "最初の欠番に対応するファイル名は「" + firstMissingName + "」です。";
            }
            AppendRanges(error, "ファイルの状態を調べられない番号", unavailable);
            AppendRanges(error, "通常のファイルではない番号", notRegular);
            AppendRanges(error, "frames.empty で空と指定したのにファイルがある番号", unexpected);
            if (bAllEmpty)
            {
                error += "frames.empty ですべてのフレームを空にはできません。";
            }
            return error.empty();
        }
    } // namespace

    bool LoadMeshSequenceSpec(const Path& path, MeshSequenceSpec& out, AnsiString& error)
    {
        error.clear();
        MeshSequenceSpec spec;
        std::string detail;
        if (!Detail::ReadSkeletalBinaryFile(path, spec.SourceBytes, detail))
        {
            AnsiString name;
            if (!Detail::EncodeCookPathUtf8(path, name))
            {
                name = "パスを表示できません";
            }
            error = "メッシュ列の記述ファイルを読み込めません（" + name + "）。";
            return false;
        }

        // ハッシュ用の元データを変更せず、解析時だけ先頭の UTF-8 BOM を除く。
        Core::Container::Span<const uint8_t> text(spec.SourceBytes.data(), spec.SourceBytes.size());
        if (text.size() >= 3 && text[0] == 0xef && text[1] == 0xbb && text[2] == 0xbf)
        {
            text = {text.data() + 3, text.size() - 3};
        }
        Core::JsonDocument document;
        AnsiString parseError;
        if (!Core::JsonDocument::TryParseUtf8(text, document, &parseError))
        {
            error = DescribeJsonError(text, parseError);
            return false;
        }
        const auto root = document.GetRoot();
        constexpr const char* Names[] = {"version", "frames", "fps", "material", "velocity", "limits"};
        if (!CheckFields(root, "メッシュ列", Names, error))
        {
            return false;
        }
        const auto version = root.FindMember("version");
        if (!version.IsIntegerLiteral() || version.AsNumber() != 1)
        {
            error = "version には整数の 1 を指定してください。";
            return false;
        }
        FramePattern pattern;
        if (!ReadFrames(root.FindMember("frames"), path.parent_path(), pattern, spec, error) ||
            !ReadFps(root.FindMember("fps"), spec, error) ||
            !ReadMaterial(root.FindMember("material"), spec, error) ||
            !ReadVelocity(root.FindMember("velocity"), spec, error) ||
            !ReadLimits(root.FindMember("limits"), spec, error) ||
            !ResolveFiles(pattern, spec, error))
        {
            return false;
        }
        out = std::move(spec);
        return true;
    }
} // namespace NorvesLib::Tools::AssetCook
