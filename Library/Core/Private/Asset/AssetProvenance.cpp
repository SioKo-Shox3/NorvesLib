#include "Asset/AssetProvenance.h"

#include "Asset/AssetManifest.h"
#include "Text/JsonDocument.h"
#include "Text/JsonWriter.h"

#include <charconv>
#include <utility>

namespace NorvesLib::Core::Asset
{
    namespace
    {
        using Container::AnsiString;
        using Container::VariableArray;

        template <typename Enum>
        struct EnumEntry
        {
            Enum Value;
            const char* Name;
        };

        constexpr EnumEntry<AssetProvenanceOrigin> Origins[] =
        {
            {AssetProvenanceOrigin::AiGenerated, "ai_generated"},
            {AssetProvenanceOrigin::HumanMade, "human_made"},
            {AssetProvenanceOrigin::ThirdParty, "third_party"},
            {AssetProvenanceOrigin::Mixed, "mixed"}
        };

        constexpr EnumEntry<AssetProvenanceToolRole> ToolRoles[] =
        {
            {AssetProvenanceToolRole::Image, "image"},
            {AssetProvenanceToolRole::Shape, "shape"},
            {AssetProvenanceToolRole::Texture, "texture"},
            {AssetProvenanceToolRole::Rig, "rig"},
            {AssetProvenanceToolRole::Weights, "weights"},
            {AssetProvenanceToolRole::Motion, "motion"},
            {AssetProvenanceToolRole::Audio, "audio"},
            {AssetProvenanceToolRole::Other, "other"}
        };

        constexpr EnumEntry<AssetProvenanceCommercial> CommercialValues[] =
        {
            {AssetProvenanceCommercial::Yes, "yes"},
            {AssetProvenanceCommercial::No, "no"},
            {AssetProvenanceCommercial::Unknown, "unknown"}
        };

        constexpr EnumEntry<AssetProvenanceTrainingStatus> TrainingStatuses[] =
        {
            {AssetProvenanceTrainingStatus::Clear, "clear"},
            {AssetProvenanceTrainingStatus::TermsApply, "terms-apply"},
            {AssetProvenanceTrainingStatus::Unverified, "unverified"}
        };

        template <typename Enum, size_t N>
        const char* EnumName(Enum value, const EnumEntry<Enum> (&entries)[N])
        {
            for (const auto& entry : entries)
            {
                if (entry.Value == value)
                {
                    return entry.Name;
                }
            }
            return nullptr;
        }

        enum class TextRule : uint8_t
        {
            Optional,
            Required,
            OptionalHash,
            RequiredHash
        };

        // 解析・検証・書き出しで同じ欄をたどる。ここでの並びが JSON の出力順になる。
        constexpr auto ToolFields = [](auto& tool, auto field)
        {
            return field("role", tool.Role, ToolRoles) &&
                   field("name", tool.Name, TextRule::Required) &&
                   field("version", tool.Version, TextRule::Optional) &&
                   field("file", tool.File, TextRule::Optional) &&
                   field("license", tool.License, TextRule::Optional) &&
                   field("page", tool.Page, TextRule::Optional);
        };

        constexpr auto RecordFields = [](auto& record, auto field)
        {
            return field("path", record.Path, TextRule::Required) &&
                   field("hash", record.Hash, TextRule::RequiredHash);
        };

        constexpr auto InputFields = [](auto& input, auto field)
        {
            return field("kind", input.Kind, TextRule::Required) &&
                   field("path", input.Path, TextRule::Required) &&
                   field("hash", input.Hash, TextRule::RequiredHash);
        };

        constexpr auto PostprocessFields = [](auto& step, auto field)
        {
            return field("tool", step.Tool, TextRule::Required) &&
                   field("script", step.Script, TextRule::Optional) &&
                   field("args", step.Args, TextRule::Optional) &&
                   field("input_hash", step.InputHash, TextRule::OptionalHash) &&
                   field("output_hash", step.OutputHash, TextRule::OptionalHash);
        };

        constexpr auto LicenseFields = [](auto& license, auto field)
        {
            return field("id", license.Id, TextRule::Required) &&
                   field("commercial", license.Commercial, CommercialValues) &&
                   field("attribution", license.Attribution, TextRule::Optional) &&
                   field("notes_ref", license.NotesRef, TextRule::Optional);
        };

        constexpr auto TrainingFields = [](auto& data, auto field)
        {
            return field("name", data.Name, TextRule::Required) &&
                   field("status", data.Status, TrainingStatuses) &&
                   field("ref", data.Ref, TextRule::Optional);
        };

        constexpr auto ProvenanceFields = [](auto& value, auto field)
        {
            return field("schema", value.Schema) &&
                   field("origin", value.Origin, Origins) &&
                   field("created", value.Created, TextRule::Optional) &&
                   field("tools", value.Tools, ToolFields) &&
                   field("records", value.Records, RecordFields) &&
                   field("inputs", value.Inputs, InputFields) &&
                   field("postprocess", value.Postprocess, PostprocessFields) &&
                   field("output_hash", value.OutputHash, TextRule::OptionalHash) &&
                   field("license", value.License) &&
                   field("training_data", value.TrainingData, TrainingFields);
        };

        // 欄の名前は呼び出し元から借り、エラーを返すときだけ位置を文字列にする。
        struct FieldPath
        {
            const FieldPath* Parent = nullptr;
            const char* Key = nullptr;
            size_t Index = 0;

            void AppendTo(AnsiString& text) const
            {
                if (!Parent)
                {
                    return;
                }
                Parent->AppendTo(text);
                if (Key)
                {
                    if (!text.empty())
                    {
                        text += ".";
                    }
                    text += Key;
                }
                else
                {
                    char digits[32];
                    const auto result = std::to_chars(digits, digits + sizeof(digits), Index);
                    text += "[";
                    text.append(digits, result.ptr - digits);
                    text += "]";
                }
            }
        };

        bool Fail(AnsiString& error, const FieldPath& path, const char* reason)
        {
            error.clear();
            path.AppendTo(error);
            if (error.empty())
            {
                error = "provenance";
            }
            error += ": ";
            error += reason;
            return false;
        }

        bool CheckArraySize(size_t size, const FieldPath& path, AnsiString& error)
        {
            return size <= AssetProvenanceMaxArraySize || Fail(error, path, "配列の要素数が上限を超えています");
        }

        bool CheckText(const AnsiString& text, const FieldPath& path, AnsiString& error)
        {
            if (text.size() > AssetProvenanceMaxStringLength)
            {
                return Fail(error, path, "文字列の長さが上限を超えています");
            }
            for (const auto character : text)
            {
                if (character < 0x20 || character > 0x7e)
                {
                    return Fail(error, path, "印字できる ASCII 文字だけを使ってください");
                }
            }
            return true;
        }

        template <typename T, typename Fields>
        bool ReadObject(const JsonValue& object, T& value, const FieldPath& path, AnsiString& error, Fields fields);

        bool ReadField(const JsonValue& field, uint32_t& schema, const FieldPath& path, AnsiString& error)
        {
            if (!field.IsIntegerLiteral())
            {
                return Fail(error, path, "整数を指定してください");
            }
            schema = field.AsUInt32();
            return true;
        }

        bool CheckJsonText(const JsonValue& field, const FieldPath& path, AnsiString& error)
        {
            if (!field.IsString())
            {
                return Fail(error, path, "文字列を指定してください");
            }
            return CheckText(field.AsString(), path, error);
        }

        constexpr const char* HashError = "ハッシュは 0〜9 と a〜f を使って 16 桁で指定してください";

        bool ReadField(const JsonValue& field, AnsiString& text, const FieldPath& path, AnsiString& error, TextRule rule)
        {
            if (!CheckJsonText(field, path, error))
            {
                return false;
            }
            if ((rule == TextRule::OptionalHash || rule == TextRule::RequiredHash) && field.AsString().empty())
            {
                return Fail(error, path, HashError);
            }
            text = field.AsString();
            return true;
        }

        template <typename Enum, size_t N>
        bool ReadField(const JsonValue& field, Enum& value, const FieldPath& path, AnsiString& error,
                       const EnumEntry<Enum> (&entries)[N])
        {
            if (!CheckJsonText(field, path, error))
            {
                return false;
            }
            for (const auto& entry : entries)
            {
                if (field.AsString() == entry.Name)
                {
                    value = entry.Value;
                    return true;
                }
            }
            return Fail(error, path, "定義されていない値です");
        }

        bool ReadField(const JsonValue& field, AssetProvenanceLicense& license, const FieldPath& path,
                       AnsiString& error)
        {
            return ReadObject(field, license, path, error, LicenseFields);
        }

        template <typename T, typename Fields>
        bool ReadField(const JsonValue& field, VariableArray<T>& items, const FieldPath& path,
                       AnsiString& error, Fields fields)
        {
            if (!field.IsArray())
            {
                return Fail(error, path, "配列を指定してください");
            }
            if (!CheckArraySize(field.GetArraySize(), path, error))
            {
                return false;
            }
            items.resize(field.GetArraySize());
            for (size_t i = 0; i < items.size(); ++i)
            {
                if (!ReadObject(field.GetArrayElement(i), items[i], {&path, nullptr, i}, error, fields))
                {
                    return false;
                }
            }
            return true;
        }

        template <typename T, typename Fields>
        bool ReadObject(const JsonValue& object, T& value, const FieldPath& path, AnsiString& error, Fields fields)
        {
            if (!object.IsObject())
            {
                return Fail(error, path, "オブジェクトを指定してください");
            }

            for (size_t i = 0; i < object.GetObjectSize(); ++i)
            {
                const auto& key = object.GetMemberName(i);
                if (key.empty())
                {
                    return Fail(error, path, "キーが空です");
                }
                if (!CheckText(key, path, error))
                {
                    return false;
                }
                const FieldPath member{&path, key.c_str()};
                for (size_t j = 0; j < i; ++j)
                {
                    if (object.GetMemberName(j) == key)
                    {
                        return Fail(error, member, "キーが重複しています");
                    }
                }

                bool bFound = false;
                const auto read = [&](const char* name, auto& target, const auto&... rules)
                {
                    if (key != name)
                    {
                        return true;
                    }
                    bFound = true;
                    return ReadField(object.GetMemberValue(i), target, member, error, rules...);
                };
                if (!fields(value, read))
                {
                    return false;
                }
                if (!bFound)
                {
                    return Fail(error, member, "定義されていないキーです");
                }
            }
            return true;
        }

        template <typename T, typename Fields>
        bool ValidateObject(const T& value, const FieldPath& path, AnsiString& error, Fields fields);

        bool ValidateField(uint32_t schema, const FieldPath& path, AnsiString& error)
        {
            return schema == 1 || Fail(error, path, "整数の 1 を指定してください");
        }

        bool ValidateField(const AnsiString& text, const FieldPath& path, AnsiString& error, TextRule rule)
        {
            if (text.empty())
            {
                return rule == TextRule::Optional || rule == TextRule::OptionalHash ||
                       Fail(error, path, "必須の文字列がないか、空です");
            }
            if (!CheckText(text, path, error))
            {
                return false;
            }
            if (rule == TextRule::OptionalHash || rule == TextRule::RequiredHash)
            {
                uint64_t hash = 0;
                if (!TryParseAssetHashHex(text, hash))
                {
                    return Fail(error, path, HashError);
                }
            }
            return true;
        }

        template <typename Enum, size_t N>
        bool ValidateField(Enum value, const FieldPath& path, AnsiString& error, const EnumEntry<Enum> (&entries)[N])
        {
            return EnumName(value, entries) != nullptr || Fail(error, path, "値が未設定か、定義されていません");
        }

        bool ValidateField(const AssetProvenanceLicense& license, const FieldPath& path, AnsiString& error)
        {
            return ValidateObject(license, path, error, LicenseFields);
        }

        template <typename T, typename Fields>
        bool ValidateField(const VariableArray<T>& items, const FieldPath& path, AnsiString& error, Fields fields)
        {
            if (!CheckArraySize(items.size(), path, error))
            {
                return false;
            }
            for (size_t i = 0; i < items.size(); ++i)
            {
                if (!ValidateObject(items[i], {&path, nullptr, i}, error, fields))
                {
                    return false;
                }
            }
            return true;
        }

        template <typename T, typename Fields>
        bool ValidateObject(const T& value, const FieldPath& path, AnsiString& error, Fields fields)
        {
            return fields(value, [&](const char* key, const auto& member, const auto&... rules)
            {
                return ValidateField(member, {&path, key}, error, rules...);
            });
        }

        template <typename T, typename Fields>
        void WriteFields(JsonWriter& writer, const T& value, Fields fields);

        void WriteField(JsonWriter& writer, const char* key, uint32_t schema)
        {
            writer.WriteUInt64(key, schema);
        }

        void WriteField(JsonWriter& writer, const char* key, const AnsiString& text, TextRule)
        {
            if (!text.empty())
            {
                writer.WriteString(key, text.c_str());
            }
        }

        template <typename Enum, size_t N>
        void WriteField(JsonWriter& writer, const char* key, Enum value, const EnumEntry<Enum> (&entries)[N])
        {
            writer.WriteString(key, EnumName(value, entries));
        }

        void WriteField(JsonWriter& writer, const char* key, const AssetProvenanceLicense& license)
        {
            writer.BeginObject(key);
            WriteFields(writer, license, LicenseFields);
            writer.EndObject();
        }

        template <typename T, typename Fields>
        void WriteField(JsonWriter& writer, const char* key, const VariableArray<T>& items, Fields fields)
        {
            if (items.empty())
            {
                return;
            }
            writer.BeginArray(key);
            for (const auto& item : items)
            {
                writer.BeginObject();
                WriteFields(writer, item, fields);
                writer.EndObject();
            }
            writer.EndArray();
        }

        template <typename T, typename Fields>
        void WriteFields(JsonWriter& writer, const T& value, Fields fields)
        {
            fields(value, [&](const char* key, const auto& member, const auto&... rules)
            {
                WriteField(writer, key, member, rules...);
                return !writer.HasError();
            });
        }
    }

    bool TryParseAssetProvenance(const JsonValue& value, AssetProvenance& outProvenance, AnsiString& error)
    {
        AssetProvenance parsed;
        if (!ReadObject(value, parsed, {}, error, ProvenanceFields) || !ValidateAssetProvenance(parsed, error))
        {
            return false;
        }
        outProvenance = std::move(parsed);
        return true;
    }

    bool ValidateAssetProvenance(const AssetProvenance& provenance, AnsiString& error)
    {
        error.clear();
        return ValidateObject(provenance, {}, error, ProvenanceFields);
    }

    bool TryWriteAssetProvenanceJson(const AssetProvenance& provenance, AnsiString& outJson, AnsiString& error)
    {
        if (!ValidateAssetProvenance(provenance, error))
        {
            return false;
        }

        JsonWriter writer;
        writer.BeginObject();
        WriteFields(writer, provenance, ProvenanceFields);
        writer.EndObject();
        if (!writer.IsComplete())
        {
            return Fail(error, {}, "JSON の書き出しに失敗しました");
        }
        outJson = writer.ToString();
        return true;
    }
}
