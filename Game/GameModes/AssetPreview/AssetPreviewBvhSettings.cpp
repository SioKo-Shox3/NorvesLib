// 確認ビューア専用の BVH 設定を検証し、AssetCook に渡す引数を組み立てる。
#include "GameModes/AssetPreview/AssetPreviewBvhSettings.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Private/Asset/CookedSkeletalNameCodec.h"
#include "Core/Public/Text/JsonDocument.h"

#include <algorithm>

namespace Game::GameModes
{
    namespace Core = NorvesLib::Core;
    using Core::Container::Span;
    using Core::Container::String;
    using Core::Container::VariableArray;

    namespace
    {
        // FindMember は最初の値を返すので、読み取る前に同じ項目の重複も調べる。
        template<size_t Count>
        bool CheckMembers(Core::JsonValue object, const char* const (&allowed)[Count], String& outReason)
        {
            bool seen[Count] = {};
            for (size_t i = 0; i < object.GetObjectSize(); ++i)
            {
                const auto& name = object.GetMemberName(i);
                const auto* match = std::find(allowed, allowed + Count, name);
                if (match == allowed + Count)
                {
                    outReason = "unknown_member:" + name;
                    return false;
                }
                const auto index = match - allowed;
                if (seen[index])
                {
                    outReason = "duplicate_member:" + name;
                    return false;
                }
                seen[index] = true;
            }
            return true;
        }

        bool IsValidClipName(const String& name)
        {
            // AssetCook は値の位置でも --dump-fk を検出すると単体処理を行わない。
            if (name.empty() || name == "--dump-fk" || name.find("--dump-fk=") == 0)
            {
                return false;
            }

            // ValidateSkeletalRoleFileRequest と同じ符号化と SkeletalBvhClipLimits の既定の上限を使う。
            constexpr size_t MaxClipNameBytes = 4096;
            const auto measured = Core::Asset::MeasureSkeletalNameEncoding(
                2, Span<const String::value_type>{name.data(), name.size()});
            return measured.Succeeded() && measured.ByteCount <= MaxClipNameBytes;
        }
    } // namespace

    bool ParseAssetPreviewBvhSettings(Span<const uint8_t> bytes, AssetPreviewBvhSettings& out, String& outReason)
    {
        out = {};
        outReason.clear();
        if (bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf)
        {
            bytes = bytes.subspan(3);
        }

        Core::JsonDocument document;
        if (!Core::JsonDocument::TryParseUtf8(bytes, document) || !document.GetRoot().IsObject())
        {
            outReason = "json_invalid";
            return false;
        }
        const auto root = document.GetRoot();
        constexpr const char* RootMembers[] = {"version", "bvh"};
        if (!CheckMembers(root, RootMembers, outReason))
        {
            return false;
        }
        const auto version = root.FindMember("version");
        if (!version.IsIntegerLiteral() || version.AsNumber() != 1)
        {
            outReason = "version_unsupported";
            return false;
        }
        const auto bvh = root.FindMember("bvh");
        if (!bvh.IsObject())
        {
            outReason = bvh.IsValid() ? "bvh_invalid" : "bvh_missing";
            return false;
        }
        constexpr const char* BvhMembers[] = {"file", "role_profile", "operation", "clip_name"};
        if (!CheckMembers(bvh, BvhMembers, outReason))
        {
            return false;
        }

        const auto& file = bvh.FindMember("file").AsString();
        const auto& profile = bvh.FindMember("role_profile").AsString();
        const auto& operation = bvh.FindMember("operation").AsString();
        const auto& clipName = bvh.FindMember("clip_name").AsString();
        if (file.empty() || file.find('\0') != String::npos)
        {
            outReason = file.empty() ? "file_empty" : "file_invalid";
            return false;
        }
        if (profile.empty() || profile.find('\0') != String::npos)
        {
            outReason = profile.empty() ? "role_profile_empty" : "role_profile_invalid";
            return false;
        }
        if (operation != "add" && operation != "replace")
        {
            outReason = "operation_invalid";
            return false;
        }
        if (!IsValidClipName(clipName))
        {
            outReason = "clip_name_invalid";
            return false;
        }

        out = {file, profile, operation, clipName};
        return true;
    }

    void AppendAssetPreviewBvhCookArguments(const String& bvhPath, const String& roleProfilePath,
                                            const AssetPreviewBvhSettings& settings, VariableArray<String>& inOutArguments)
    {
        inOutArguments.insert(inOutArguments.end(), {
            "--bvh", bvhPath, "--role-profile", roleProfilePath,
            "--clip-operation", settings.Operation, "--clip-name", settings.ClipName
        });
    }
} // namespace Game::GameModes

#endif
