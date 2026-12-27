// 確認ビューアでモデルと画像のマニフェストを試行ごとにまとめる。
#include "GameModes/AssetPreview/AssetPreviewAttemptManifest.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Asset/AssetPath.h"
#include "Core/Public/Container/Set.h"
#include "Core/Public/Container/VariableArray.h"
#include "Core/Public/Platform/PlatformFile.h"
#include "Core/Public/Text/JsonDocument.h"
#include "Core/Public/Text/JsonWriter.h"

#include <filesystem>
#include <Windows.h>

namespace Game::GameModes
{
    namespace Core = NorvesLib::Core;
    namespace Platform = Core::Platform;
    using Core::Container::Set;
    using Core::Container::Span;
    using Core::Container::String;
    using Core::Container::VariableArray;
    using Core::Container::WideString;
    using Core::JsonValue;
    using Core::JsonWriter;

    namespace
    {
        constexpr uint32_t ManifestVersion = 1;

        // 試行内では種類が違っても、同じ論理パスと variant の組を重複とする。
        struct EntryKey
        {
            String LogicalPath;
            String Variant;

            bool operator<(const EntryKey& other) const
            {
                return LogicalPath == other.LogicalPath ? Variant < other.Variant : LogicalPath < other.LogicalPath;
            }
        };

        // 配列の要素にはキーがない。骨格の metadata など、名前を列挙せずにすべての値を写す。
        bool CopyValue(JsonWriter& writer, JsonValue value, const char* key = nullptr)
        {
            switch (value.GetType())
            {
            case Core::JsonType::Object:
                key ? writer.BeginObject(key) : writer.BeginObject();
                for (size_t i = 0; i < value.GetObjectSize(); ++i)
                {
                    const String& name = value.GetMemberName(i);
                    if (name.find('\0') != String::npos || !CopyValue(writer, value.GetMemberValue(i), name.c_str()))
                    {
                        return false;
                    }
                }
                writer.EndObject();
                break;
            case Core::JsonType::Array:
                key ? writer.BeginArray(key) : writer.BeginArray();
                for (size_t i = 0; i < value.GetArraySize(); ++i)
                {
                    if (!CopyValue(writer, value.GetArrayElement(i)))
                    {
                        return false;
                    }
                }
                writer.EndArray();
                break;
            case Core::JsonType::String:
                key ? writer.WriteString(key, value.AsString()) : writer.WriteStringElement(value.AsString());
                break;
            case Core::JsonType::Number:
                // v1 の数量は 32 ビット。double で元の整数を区別できない範囲では書き出さない。
                if (value.IsIntegerLiteral() && (value.AsNumber() <= -0x1p53 || value.AsNumber() >= 0x1p53))
                {
                    return false;
                }
                key ? writer.WriteNumber(key, value.AsNumber()) : writer.WriteNumberElement(value.AsNumber());
                break;
            case Core::JsonType::Boolean:
                key ? writer.WriteBool(key, value.AsBool()) : writer.WriteBoolElement(value.AsBool());
                break;
            case Core::JsonType::Null:
                key ? writer.WriteNull(key) : writer.WriteNullElement();
                break;
            default:
                return false;
            }
            return !writer.HasError();
        }

        bool AppendManifest(const String& path, JsonWriter& writer, Set<EntryKey>& seen, String& outReason)
        {
            VariableArray<uint8_t> bytes;
            if (!Platform::ReadFileBytes(path, bytes).bSuccess)
            {
                outReason = "read_failed:" + path;
                return false;
            }

            Core::JsonDocument document;
            if (!Core::JsonDocument::TryParseUtf8(bytes, document) || !document.GetRoot().IsObject())
            {
                outReason = "json_invalid:" + path;
                return false;
            }

            const JsonValue root = document.GetRoot();
            if (root.FindMember("version").AsNumber() != ManifestVersion)
            {
                outReason = "version_mismatch";
                return false;
            }
            const JsonValue assets = root.FindMember("assets");
            if (!assets.IsArray())
            {
                outReason = "assets_missing:" + path;
                return false;
            }

            for (size_t i = 0; i < assets.GetArraySize(); ++i)
            {
                const JsonValue entry = assets.GetArrayElement(i);
                const String& logicalPath = entry.FindMember("logical_path").AsString();
                const String& variant = entry.FindMember("variant").AsString();
                const auto normalized = Core::Asset::AssetPath::Normalize(logicalPath);
                if (!normalized.HasLogicalPath() || variant.empty())
                {
                    outReason = "entry_invalid:" + path;
                    return false;
                }
                if (!seen.insert(EntryKey{normalized.GetLogicalPath(), variant}).second)
                {
                    outReason = "duplicate_entry:" + logicalPath;
                    return false;
                }
                if (!CopyValue(writer, entry))
                {
                    outReason = "entry_invalid:" + path;
                    return false;
                }
            }
            return true;
        }
    } // namespace

    bool MergeAssetPreviewAttemptManifests(Span<const String> inputManifestPaths, const String& outputManifestPath,
                                           String& outReason)
    {
        outReason.clear();
        if (inputManifestPaths.empty())
        {
            outReason = "inputs_missing";
            return false;
        }
        WideString output;
        if (Platform::ToNativePath(outputManifestPath, output) != 0)
        {
            outReason = "write_failed";
            return false;
        }

        JsonWriter writer(true);
        writer.BeginObject();
        writer.WriteUInt64("version", ManifestVersion);
        writer.BeginArray("assets");
        Set<EntryKey> seen;
        for (const String& path : inputManifestPaths)
        {
            WideString input;
            if (Platform::ToNativePath(path, input) != 0)
            {
                outReason = "read_failed:" + path;
                return false;
            }
            // 大文字小文字や相対表記の違いに加え、リンクで同じファイルを指す場合も除く。
            std::error_code error;
            if (CompareStringOrdinal(input.c_str(), -1, output.c_str(), -1, TRUE) == CSTR_EQUAL ||
                std::filesystem::equivalent(input.c_str(), output.c_str(), error))
            {
                outReason = "output_is_input:" + path;
                return false;
            }
            if (!AppendManifest(path, writer, seen, outReason))
            {
                return false;
            }
        }
        writer.EndArray();
        writer.EndObject();

        const String json = writer.ToString();
        const Span<const uint8_t> bytes(reinterpret_cast<const uint8_t*>(json.data()), json.size());
        if (!writer.IsComplete() || !Platform::WriteFileAtomic(outputManifestPath, bytes, false).bSuccess)
        {
            outReason = "write_failed";
            return false;
        }
        return true;
    }
} // namespace Game::GameModes

#endif
