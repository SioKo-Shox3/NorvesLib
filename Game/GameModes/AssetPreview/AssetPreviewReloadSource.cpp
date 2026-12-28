// 確認ビューアの元のモデルと依存ファイルを探し、焼き直しに使うパスと引数を組み立てる。
#include "GameModes/AssetPreview/AssetPreviewReloadSource.h"

#if NORVES_BUILD_DEVELOPMENT

#include "GameModes/AssetPreview/AssetPreviewBvhSettings.h"
#include "Core/Private/Resource/GltfContainer.h"
#include "Core/Public/Asset/FileChangeWatcher.h"
#include "Core/Public/Container/StringBuilder.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/Platform/PlatformFile.h"
#include "Core/Public/Platform/PlatformProcess.h"
#include "Core/Public/Platform/PlatformString.h"
#include "Core/Public/Text/JsonDocument.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <ctime>
#include <filesystem>
#include <utility>

namespace Game::GameModes
{
    namespace Core = NorvesLib::Core;
    namespace Platform = Core::Platform;
    using Core::Container::String;
    using Core::Container::VariableArray;
    using Core::JsonValue;

    namespace
    {
        /// GameThread で外部 URI を復号し、AssetCook が受け付ける相対パスだけを返す。
        String DecodeExternalUri(const String& uri)
        {
            if (uri.empty() || uri.find("data:") == 0)
            {
                return {};
            }

            String decoded;
            decoded.reserve(uri.size());
            const auto hasValidSegmentEnd = [&]()
            {
                return !decoded.empty() && decoded.back() != '/' && decoded.back() != ' ' && decoded.back() != '.';
            };
            for (size_t i = 0; i < uri.size(); ++i)
            {
                char ch = uri[i];
                if (ch == '?' || ch == '#')
                {
                    return {};
                }
                if (ch == '%')
                {
                    if (uri.size() - i < 3)
                    {
                        return {};
                    }
                    const char* digits = uri.data() + i + 1;
                    unsigned int value = 0;
                    const auto result = std::from_chars(digits, digits + 2, value, 16);
                    if (result.ec != std::errc{} || result.ptr != digits + 2)
                    {
                        return {};
                    }
                    ch = static_cast<char>(value);
                    i += 2;
                }
                // Gltf::IsValidRelativeBufferUri と同じく、空の要素、末尾の空白や点、. と .. も拒む。
                if (ch < ' ' || ch > '~' || ch == '\\' || ch == ':' ||
                    (ch == '/' && !hasValidSegmentEnd()))
                {
                    return {};
                }
                decoded.push_back(ch);
            }
            if (!hasValidSegmentEnd())
            {
                return {};
            }
            return decoded;
        }

        /// GameThread でリンクを解決し、モデルの親ディレクトリ内にあるファイルの絶対パスを返す。
        bool ResolveExternalPath(const std::filesystem::path& directory, const String& relative, String& outPath)
        {
            std::error_code error;
            const auto path = std::filesystem::weakly_canonical(directory / relative.c_str(), error);
            if (error)
            {
                return false;
            }
            const auto parts = std::mismatch(directory.begin(), directory.end(), path.begin(), path.end());
            if (parts.first != directory.end() || parts.second == path.end())
            {
                return false;
            }
            return Platform::WideToUtf8(path.c_str(), path.native().size(), outPath);
        }

        /// GameThread で glTF の添字を読む。指定がない場合や整数でない場合は無効な添字を返す。
        uint32_t ReadIndex(JsonValue value)
        {
            const uint32_t index = value.AsUInt32(UINT32_MAX);
            return value.AsNumber(-1.0) == index ? index : UINT32_MAX;
        }

        /// GameThread で v0 の唯一のプリミティブが指定した材質を引く。材質の省略時は画像も使わない。
        JsonValue FindStaticMaterial(JsonValue root)
        {
            const auto meshes = root.FindMember("meshes");
            const auto primitives = meshes.GetArrayElement(0).FindMember("primitives");
            if (meshes.GetArraySize() != 1 || primitives.GetArraySize() != 1)
            {
                return {};
            }
            const auto index = ReadIndex(primitives.GetArrayElement(0).FindMember("material"));
            return root.FindMember("materials").GetArrayElement(index);
        }

        /// GameThread で材質のテクスチャから画像の添字を引く。
        uint32_t FindImageIndex(JsonValue textures, JsonValue info)
        {
            const auto texture = textures.GetArrayElement(ReadIndex(info.FindMember("index")));
            return ReadIndex(texture.FindMember("source"));
        }

        void AddWatchPath(AssetPreviewReloadSource& source, const String& path)
        {
            auto& watched = source.WatchPaths;
            if (std::find(watched.begin(), watched.end(), path) == watched.end())
            {
                watched.push_back(path);
            }
        }

        // 保存中の差し替えを見分けるため、解析に渡すバイト列から監視と同じハッシュを取る。
        AssetPreviewFileContent ReadSourceFile(const String& path, VariableArray<uint8_t>& bytes)
        {
            const auto read = Platform::ReadFileBytes(path, bytes);
            if (!read.bSuccess)
            {
                return {read.Kind == Platform::FileErrorKind::NotFound, false, 0};
            }
            return {true, true, Core::Asset::ComputeContentHash(bytes)};
        }

        /// 設定と参照先は、後から作られたときにも通知を受け取れるように存在確認より先に登録する。
        void CollectBvhSettings(AssetPreviewReloadSource& source)
        {
            source.BvhSettingsPath = source.SourcePath + AssetPreviewBvhSettingsSuffix;
            AddWatchPath(source, source.BvhSettingsPath);

            VariableArray<uint8_t> bytes;
            source.BvhSettingsContent = ReadSourceFile(source.BvhSettingsPath, bytes);
            if (!source.BvhSettingsContent.bExists)
            {
                if (!source.BvhSettingsContent.bKnown)
                {
                    source.BvhSettingsError = "bvh_settings_read_failed";
                }
                return;
            }
            AssetPreviewBvhSettings settings;
            if (!ParseAssetPreviewBvhSettings({bytes.data(), bytes.size()}, settings, source.BvhSettingsError))
            {
                return;
            }

            // glTF の外部 URI と違い、設定では絶対パスや親ディレクトリへの参照も許す。
            const auto directory = Platform::GetParentPath(source.BvhSettingsPath);
            const auto resolve = [&](const String& file)
            {
                const auto path = Platform::NormalizePathLexically(Platform::JoinPath(directory, file));
                if (!Platform::IsAbsolutePath(path))
                {
                    return String{};
                }
                AddWatchPath(source, path);
                return path;
            };
            const auto bvhPath = resolve(settings.BvhFile);
            const auto roleProfilePath = resolve(settings.RoleProfileFile);
            if (!Platform::FileExists(bvhPath))
            {
                source.BvhSettingsError = "bvh_file_missing";
                return;
            }
            if (!Platform::FileExists(roleProfilePath))
            {
                source.BvhSettingsError = "role_profile_missing";
                return;
            }
            source.bHasBvhSettings = true;
            AppendAssetPreviewBvhCookArguments(bvhPath, roleProfilePath, settings, source.BvhCookArguments);
        }

        /// GameThread で同じ論理パスの画像をまとめる。色の指定はほかの用途より優先する。
        String AddImage(AssetPreviewReloadSource& source, const String& path, const String& uri, bool bColor)
        {
            const String logicalPath = "viewer/" + uri;
            for (auto& image : source.Images)
            {
                if (image.LogicalPath == logicalPath)
                {
                    image.bColor = image.bColor || bColor;
                    return logicalPath;
                }
            }
            source.Images.push_back({path, logicalPath, bColor});
            return logicalPath;
        }

        /// GameThread で変更通知の後か試行の開始時にだけ元のファイルを読み、外部参照を列挙する。
        void CollectDependencies(AssetPreviewReloadSource& source)
        {
            VariableArray<uint8_t> bytes;
            source.ModelContent = ReadSourceFile(source.SourcePath, bytes);
            if (!source.ModelContent.bExists)
            {
                return;
            }
            Core::Gltf::ContainerView container;
            const auto parsed = Core::Gltf::ParseContainer({bytes.data(), bytes.size()}, container);
            Core::JsonDocument document;
            if ((parsed != Core::Gltf::ContainerParseResult::Success && parsed != Core::Gltf::ContainerParseResult::NotGlb) ||
                !Core::JsonDocument::TryParseUtf8(container.Json, document))
            {
                return;
            }

            Core::Container::WideString parent;
            if (!Platform::Utf8ToWide(Platform::GetParentPath(source.SourcePath), parent))
            {
                return;
            }
            std::error_code error;
            const auto directory = std::filesystem::weakly_canonical(parent.c_str(), error);
            if (error || directory.empty())
            {
                return;
            }

            const auto root = document.GetRoot();
            const auto collectExternal = [&](JsonValue entry, String& path) -> String
            {
                auto uri = DecodeExternalUri(entry.FindMember("uri").AsString());
                if (uri.empty() || !ResolveExternalPath(directory, uri, path))
                {
                    return {};
                }
                AddWatchPath(source, path);
                return uri;
            };
            const auto buffers = root.FindMember("buffers");
            for (size_t i = 0; i < buffers.GetArraySize(); ++i)
            {
                String path;
                collectExternal(buffers.GetArrayElement(i), path);
            }

            const auto images = root.FindMember("images");
            if (source.bSkeletal)
            {
                String reason;
                if (!BuildAssetPreviewSkinMaterialPlan(root, source.SkinSlots, reason))
                {
                    // 材質を解析できない場合の診断はモデルを焼く段に任せる。
                    return;
                }
                const auto collectImage = [&](AssetPreviewSkinSlotImage& image, bool bColor)
                {
                    const auto uri = collectExternal(images.GetArrayElement(image.ImageIndex), image.SourcePath);
                    if (!uri.empty())
                    {
                        image.LogicalPath = AddImage(source, image.SourcePath, uri, bColor);
                    }
                };
                for (auto& slot : source.SkinSlots)
                {
                    collectImage(slot.Albedo, true);
                    collectImage(slot.Normal, false);
                    collectImage(slot.Arm, false);
                }
                return;
            }

            // 静的モデルは外部画像をすべて監視し、唯一のプリミティブの材質が使うものだけを焼く。
            const auto material = FindStaticMaterial(root);
            const auto pbr = material.FindMember("pbrMetallicRoughness");
            const auto textures = root.FindMember("textures");
            const auto albedo = FindImageIndex(textures, pbr.FindMember("baseColorTexture"));
            const auto normal = FindImageIndex(textures, material.FindMember("normalTexture"));
            const auto arm = FindImageIndex(textures, pbr.FindMember("metallicRoughnessTexture"));
            for (size_t i = 0; i < images.GetArraySize(); ++i)
            {
                String path;
                const auto uri = collectExternal(images.GetArrayElement(i), path);
                if (!uri.empty() && (i == albedo || i == normal || i == arm))
                {
                    AddImage(source, path, uri, i == albedo);
                }
            }
        }
    } // namespace

    bool ResolveAssetPreviewReloadSource(const String& logicalPath, bool bSkeletal,
                                         AssetPreviewReloadSource& out, String& outReason)
    {
        AssetPreviewReloadSource source;
        source.LogicalPath = logicalPath;
        source.bSkeletal = bSkeletal;
        const auto resolved = Core::GEngine.GetRuntimePaths().ResolveAssetPath(logicalPath);
        out = {};
        outReason.clear();
        if (resolved.empty() || Platform::GetAbsolutePath(resolved, source.SourcePath) != 0 ||
            !Platform::FileExists(source.SourcePath))
        {
            outReason = "source_missing";
            return false;
        }
        const auto dot = source.SourcePath.FindLast('.');
        String extension = dot == String::npos ? String{} : source.SourcePath.substr(dot);
        for (char& ch : extension)
        {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        if (extension != ".gltf" && extension != ".glb")
        {
            outReason = "source_not_gltf";
            return false;
        }

        source.WatchPaths.push_back(source.SourcePath);
        source.WatchPaths.push_back(source.SourcePath + AssetPreviewImportSettingsSuffix);
        if (bSkeletal)
        {
            CollectBvhSettings(source);
        }
        CollectDependencies(source);
        out = std::move(source);
        return true;
    }

    bool FindAssetCookExecutable(String& outPath, String& outTried)
    {
        outPath.clear();
        outTried.clear();
        const String executableDirectory = Platform::GetExecutableDirectory();
        if (executableDirectory.empty())
        {
            return false;
        }

        const String directory = Platform::NormalizePathLexically(executableDirectory);
        const String game = Platform::GetParentPath(directory);
        const String build = Platform::GetParentPath(game);
        const String config = directory.substr(directory.FindLast('\\') + 1);
        const String tools = Platform::JoinPath(build, "Tools\\AssetCook");
        const String candidate = Platform::JoinPath(Platform::JoinPath(tools, config), "AssetCook.exe");
        if (Platform::FileExists(candidate))
        {
            outPath = candidate;
            return true;
        }
        const String adjacent = Platform::JoinPath(directory, "AssetCook.exe");
        if (Platform::FileExists(adjacent))
        {
            outPath = adjacent;
            return true;
        }
        outTried = candidate + "\n" + adjacent;
        return false;
    }

    bool MakeAssetPreviewReloadSessionRoot(String& outRoot)
    {
        outRoot.clear();
        String parent;
        if (Platform::GetAbsolutePath(".harness\\viewer-assets", parent) != 0)
        {
            return false;
        }

        const auto now = std::time(nullptr);
        std::tm local{};
        char prefix[32]{};
        if (localtime_s(&local, &now) != 0 || std::strftime(prefix, sizeof(prefix), "s%Y%m%d-%H%M%S-", &local) == 0)
        {
            return false;
        }
        for (uint32_t serial = 1; serial != 0; ++serial)
        {
            const auto name = Core::Container::StringBuilder().Append(prefix).AppendFormat("%u", serial).ToString();
            const String path = Platform::JoinPath(parent, name);
            if (Platform::PathExists(path))
            {
                continue;
            }
            if (!Platform::CreateDirectories(path).bSuccess)
            {
                return false;
            }
            outRoot = path;
            return true;
        }
        return false;
    }

    void BuildAssetPreviewCookSteps(const AssetPreviewReloadSource& source, const String& attemptDirectory,
                                    const String& versionedLogicalPath, VariableArray<AssetPreviewCookStep>& outSteps)
    {
        outSteps.clear();
        const bool bSkeletal = source.bSkeletal;
        // 隣の .import.json は AssetCook が既定で探す。マニフェストは段ごとに別のファイルへ書き、後でまとめる。
        auto& model = outSteps.emplace_back();
        model.Label = "model";
        model.ManifestPath = Platform::JoinPath(attemptDirectory, model.Label + ".manifest.json");
        model.OutputLogPath = Platform::JoinPath(attemptDirectory, "cook-0.log");
        model.Arguments = {
            "--input", source.SourcePath, "--out", Platform::JoinPath(attemptDirectory, "model.nvpkg"),
            "--manifest", model.ManifestPath, "--logical", versionedLogicalPath, "--kind", "model", "--variant", "default",
            "--entry", bSkeletal ? "model.nvskel" : "model.nvmesh", "--entry-type", bSkeletal ? "Skl0" : "Msh0",
            "--format", bSkeletal ? "nvskel.v0.skinned.pnujiw.u32" : "nvmesh.v0.mesh3d.pnt.u32.clustered"
        };
        if (!bSkeletal)
        {
            // プレビューの再読み込みでは、静的モデルの画像から RGBA8 の画素を直接読む。
            model.Arguments.push_back("--model-textures=rgba8");
        }
        if (bSkeletal && source.bHasBvhSettings && source.BvhSettingsError.empty())
        {
            model.Arguments.insert(model.Arguments.end(), source.BvhCookArguments.begin(), source.BvhCookArguments.end());
        }

        for (const auto& image : source.Images)
        {
            const String number = Core::Container::StringBuilder().AppendFormat("%zu", outSteps.size()).ToString();
            auto& step = outSteps.emplace_back();
            step.Label = "image" + number;
            step.ManifestPath = Platform::JoinPath(attemptDirectory, step.Label + ".manifest.json");
            step.OutputLogPath = Platform::JoinPath(attemptDirectory, "cook-" + number + ".log");
            step.Arguments = {
                "--input", image.SourcePath, "--out", Platform::JoinPath(attemptDirectory, step.Label + ".nvpkg"),
                "--manifest", step.ManifestPath, "--logical", image.LogicalPath, "--kind", "texture",
                "--entry", "image.nvtex", "--entry-type", "Tex0",
                "--format", image.bColor ? "nvtex.v0.rgba8.srgb" : "nvtex.v0.rgba8.linear", "--variant", "default"
            };
        }
    }
} // namespace Game::GameModes

#endif
