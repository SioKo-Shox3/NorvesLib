// 地形スペックの入力を読み、誤りのある項目と値を示す。
#include "TerrainSpecInput.h"
#include "NativeCookPath.h"
#include "Asset/CookedSkeletalNameCodec.h"
#include "Asset/CookedTextureFormat.h"
#include "Text/UnicodeText.h"
#include <charconv>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <new>
#include <stdexcept>
#include <system_error>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        using Core::JsonValue;
        using Core::Container::AnsiString;
        using Core::Container::String;

        void AppendUtf8(uint32_t scalar, AnsiString& out)
        {
            if (scalar < 0x80)
            {
                out.push_back(static_cast<char>(scalar));
            }
            else if (scalar < 0x800)
            {
                out.push_back(static_cast<char>(0xc0 | (scalar >> 6)));
                out.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
            }
            else if (scalar < 0x10000)
            {
                out.push_back(static_cast<char>(0xe0 | (scalar >> 12)));
                out.push_back(static_cast<char>(0x80 | ((scalar >> 6) & 0x3f)));
                out.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
            }
            else
            {
                out.push_back(static_cast<char>(0xf0 | (scalar >> 18)));
                out.push_back(static_cast<char>(0x80 | ((scalar >> 12) & 0x3f)));
                out.push_back(static_cast<char>(0x80 | ((scalar >> 6) & 0x3f)));
                out.push_back(static_cast<char>(0x80 | (scalar & 0x3f)));
            }
        }

        void AppendDiagnosticText(const String& text, AnsiString& out)
        {
            constexpr char Hex[] = "0123456789abcdef";
            const bool bValid = Core::TextDetail::ForEachUnicodeScalar<String::value_type>(
                {text.data(), text.size()}, [&](uint32_t scalar)
                {
                    if (scalar < 0x20)
                    {
                        out.append("\\u00");
                        out.push_back(Hex[(scalar >> 4) & 15]);
                        out.push_back(Hex[scalar & 15]);
                    }
                    else if (scalar == '"' || scalar == '\\')
                    {
                        out.push_back('\\');
                        out.push_back(static_cast<char>(scalar));
                    }
                    else
                    {
                        AppendUtf8(scalar, out);
                    }
                });
            if (!bValid)
            {
                out.append("<不正な Unicode>");
            }
        }

        AnsiString DescribeValue(const JsonValue& value)
        {
            AnsiString description;
            if (!value.IsValid())
            {
                description = "<未指定>";
            }
            else if (value.IsString())
            {
                description.push_back('"');
                AppendDiagnosticText(value.AsString(), description);
                description.push_back('"');
            }
            else if (value.IsNumber())
            {
                char buffer[64];
                const auto converted = std::to_chars(buffer, buffer + sizeof(buffer), value.AsNumber(),
                                                     std::chars_format::general, std::numeric_limits<double>::max_digits10);
                if (converted.ec == std::errc{})
                {
                    description.append(buffer, static_cast<size_t>(converted.ptr - buffer));
                }
                else
                {
                    description = "<数値>";
                }
            }
            else if (value.IsBoolean())
            {
                description = value.AsBool() ? "true" : "false";
            }
            else if (value.IsNull())
            {
                description = "null";
            }
            else if (value.IsArray())
            {
                description = value.GetArraySize() == 0 ? "[]" : "[...]";
            }
            else
            {
                description = value.GetObjectSize() == 0 ? "{}" : "{...}";
            }
            return description;
        }

        bool KeyEquals(const String& name, const char* key)
        {
            const size_t length = std::strlen(key);
            if (name.size() != length)
            {
                return false;
            }
            for (size_t i = 0; i < length; ++i)
            {
                if (name[i] != key[i])
                {
                    return false;
                }
            }
            return true;
        }
    } // namespace

    namespace TerrainSpecInput
    {
        AnsiString DescribePath(const std::filesystem::path& path)
        {
            AnsiString text;
            if (!Detail::EncodeCookPathUtf8(path, text))
            {
                text = "<パスの Unicode が不正>";
            }
            return text;
        }

        bool FailField(const std::filesystem::path& path, const AnsiString& field, const JsonValue& value,
                       const char* guidance, AnsiString& error)
        {
            error = "地形スペック「";
            error += DescribePath(path);
            error += "」の ";
            error += field;
            error += " = ";
            error += DescribeValue(value);
            error += "。";
            error += guidance;
            return false;
        }

        bool CheckKeys(const JsonValue& object, const char* parent, const char* const* keys, size_t count,
                       const std::filesystem::path& path, AnsiString& error)
        {
            for (size_t i = 0; i < object.GetObjectSize(); ++i)
            {
                const auto& name = object.GetMemberName(i);
                AnsiString field = parent;
                if (!field.empty())
                {
                    field += ".";
                }
                AppendDiagnosticText(name, field);
                bool bKnown = false;
                for (size_t k = 0; k < count; ++k)
                {
                    if (KeyEquals(name, keys[k]))
                    {
                        bKnown = true;
                        break;
                    }
                }
                if (!bKnown)
                {
                    AnsiString guidance = "未知のキーです。許されるキー: ";
                    for (size_t k = 0; k < count; ++k)
                    {
                        if (k != 0)
                        {
                            guidance += ", ";
                        }
                        guidance += keys[k];
                    }
                    guidance += "。未知のキーを削除してください。";
                    return FailField(path, field, object.GetMemberValue(i), guidance.c_str(), error);
                }
                for (size_t previous = 0; previous < i; ++previous)
                {
                    if (name == object.GetMemberName(previous))
                    {
                        return FailField(path, field, object.GetMemberValue(i),
                                         "同じキーが重複しています。指定を一つにしてください。", error);
                    }
                }
            }
            return true;
        }

        bool ReadText(const JsonValue& value, const std::filesystem::path& path, const char* field,
                      AnsiString& out, AnsiString& error)
        {
            if (!value.IsString() || value.AsString().empty())
            {
                return FailField(path, field, value, "空でない文字列を指定してください。", error);
            }
            const auto& text = value.AsString();
            const Span<const String::value_type> units{text.data(), text.size()};
            const auto measured = Core::Asset::MeasureSkeletalNameEncoding(2, units);
            if (!measured.Succeeded())
            {
                return FailField(path, field, value, "NUL を含まない有効な Unicode 文字列を指定してください。", error);
            }
            VariableArray<uint8_t> bytes(measured.ByteCount);
            if (!Core::Asset::EncodeSkeletalWireName(2, units, {bytes.data(), bytes.size()}).Succeeded())
            {
                return FailField(path, field, value, "有効な Unicode 文字列を指定してください。", error);
            }
            out.clear();
            if (!bytes.empty())
            {
                out.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            }
            return true;
        }

        bool ReadNumber(const JsonValue& value, const std::filesystem::path& path, const char* field,
                        double& out, AnsiString& error)
        {
            if (!value.IsNumber() || !std::isfinite(value.AsNumber()))
            {
                return FailField(path, field, value, "有限の数値を指定してください。", error);
            }
            out = value.AsNumber();
            return true;
        }

        bool ReadInteger(const JsonValue& value, const std::filesystem::path& path, const char* field,
                         uint32_t minimum, uint32_t maximum, uint32_t& out, const char* guidance, AnsiString& error)
        {
            if (!value.IsIntegerLiteral() || !std::isfinite(value.AsNumber()) ||
                value.AsNumber() < static_cast<double>(minimum) || value.AsNumber() > static_cast<double>(maximum))
            {
                return FailField(path, field, value, guidance, error);
            }
            out = static_cast<uint32_t>(value.AsNumber());
            return true;
        }

        bool ReadSpecPath(const JsonValue& value, const std::filesystem::path& specPath, const AnsiString& field,
                          std::filesystem::path& out, AnsiString& error)
        {
            AnsiString text;
            if (!ReadText(value, specPath, field.c_str(), text, error))
            {
                return false;
            }
            try
            {
                const auto* pathBegin = reinterpret_cast<const char8_t*>(text.data());
                const std::filesystem::path input(pathBegin, pathBegin + text.size());
                if (!input.is_absolute() && (input.has_root_name() || input.has_root_directory()))
                {
                    return FailField(specPath, field, value,
                                     "完全な絶対パスか、スペックの親からの相対パスを指定してください。", error);
                }
                out = (input.is_absolute() ? input : specPath.parent_path() / input).lexically_normal();
            }
            catch (const std::filesystem::filesystem_error&)
            {
                return FailField(specPath, field, value, "ファイルパスとして使える文字列に修正してください。", error);
            }
            return true;
        }

        AnsiString ChildField(const AnsiString& parent, const char* key)
        {
            AnsiString field = parent;
            field += ".";
            field += key;
            return field;
        }

        AnsiString IndexedField(const AnsiString& parent, size_t index)
        {
            AnsiString field = parent;
            char buffer[32];
            const auto converted = std::to_chars(buffer, buffer + sizeof(buffer), index);
            field += "[";
            field.append(buffer, static_cast<size_t>(converted.ptr - buffer));
            field += "]";
            return field;
        }

        bool CheckObject(const JsonValue& value, const AnsiString& field, const char* const* keys, size_t count,
                               const std::filesystem::path& path, AnsiString& error)
        {
            if (!value.IsObject())
            {
                return FailField(path, field, value, "オブジェクトを指定してください。", error);
            }
            return CheckKeys(value, field.c_str(), keys, count, path, error);
        }

        bool ReadNumberFields(const JsonValue& object, const AnsiString& parent, const NumberField* numbers, size_t count,
                               const std::filesystem::path& path, AnsiString& error)
        {
            for (size_t i = 0; i < count; ++i)
            {
                const NumberField& number = numbers[i];
                const JsonValue value = object.FindMember(number.Key);
                if (!value.IsValid())
                {
                    continue;
                }
                const AnsiString field = ChildField(parent, number.Key);
                if (!ReadNumber(value, path, field.c_str(), *number.Destination, error))
                {
                    return false;
                }
                const double result = *number.Destination;
                if ((number.Range == NumberRange::NonNegative && result < 0.0) ||
                    (number.Range == NumberRange::Positive && result <= 0.0) ||
                    (number.Range == NumberRange::Unit && (result < 0.0 || result > 1.0)))
                {
                    const char* guidance = number.Range == NumberRange::NonNegative ? "0 以上の数値を指定してください。" :
                                           number.Range == NumberRange::Positive ? "0 より大きい数値を指定してください。" :
                                           "0 以上 1 以下の数値を指定してください。";
                    return FailField(path, field, value, guidance, error);
                }
            }
            return true;
        }

        bool ReadBinary(const std::filesystem::path& path, VariableArray<uint8_t>& bytes, AnsiString& detail)
        {
            std::ifstream input(path, std::ios::binary | std::ios::ate);
            if (!input)
            {
                detail = "ファイルを開けません。パスと読み取り権限を確認してください。";
                return false;
            }
            const std::streamoff length = input.tellg();
            if (length < 0 || static_cast<uint64_t>(length) > bytes.max_size() ||
                static_cast<uint64_t>(length) > static_cast<uint64_t>(std::numeric_limits<std::streamsize>::max()))
            {
                detail = "ファイルの大きさを取得できないか、扱える大きさを超えています。入力を確認してください。";
                return false;
            }
            try
            {
                bytes.resize(static_cast<size_t>(length));
            }
            catch (const std::bad_alloc&)
            {
                detail = "ファイルを読むメモリを確保できません。入力を小さくしてください。";
                return false;
            }
            catch (const std::length_error&)
            {
                detail = "ファイルが配列の上限を超えます。入力を小さくしてください。";
                return false;
            }
            input.seekg(0, std::ios::beg);
            if (!bytes.empty())
            {
                input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
            }
            if (!input)
            {
                detail = "ファイルを最後まで読めません。入力と読み取り権限を確認してください。";
                return false;
            }
            return true;
        }

        void HashFile(uint64_t& hash, Span<const uint8_t> bytes)
        {
            constexpr uint64_t Prime = Core::Asset::CookedTextureFormatV0::Fnv1a64Prime;
            const uint64_t size = static_cast<uint64_t>(bytes.size());
            for (unsigned i = 0; i < 8; ++i)
            {
                hash ^= static_cast<uint8_t>(size >> (i * 8));
                hash *= Prime;
            }
            for (uint8_t byte : bytes)
            {
                hash ^= byte;
                hash *= Prime;
            }
        }
    } // namespace TerrainSpecInput
} // namespace NorvesLib::Tools::AssetCook
