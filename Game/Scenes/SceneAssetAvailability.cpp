// シーンに必要な資産の種類と読み込み設定に応じて、マニフェストの登録か元のファイルを調べる。
#include "Scenes/SceneAssetAvailability.h"

#include "Core/Public/Asset/AssetManifest.h"
#include "Core/Public/Asset/AssetSystem.h"
#include "Core/Public/Container/StringView.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/Platform/PlatformFile.h"
#include "Core/Public/Platform/RuntimePaths.h"
#include "Core/Public/Rendering/RenderResources.h"

using namespace NorvesLib::Core;

namespace Game::Scenes
{
    namespace
    {
        Asset::AssetKind RequiredAssetKind(Container::AnsiStringView path)
        {
            const auto dot = path.rfind('.');
            if (dot == Container::AnsiStringView::npos)
            {
                return Asset::AssetKind::Raw;
            }
            const auto extension = path.substr(dot);
            if (extension.compare(".gltf") == 0 || extension.compare(".glb") == 0)
            {
                return Asset::AssetKind::Model;
            }
            if (extension.compare(".png") == 0 || extension.compare(".jpg") == 0)
            {
                return Asset::AssetKind::Texture;
            }
            return Asset::AssetKind::Raw;
        }
    }

    bool IsRequiredAssetAvailable(const char *assetPath)
    {
        const auto kind = RequiredAssetKind(assetPath);
        if (Asset::IsCookedOnly(NorvesLib::Core::GEngine.GetAssetFallbackPolicy(), kind))
        {
            auto *engine = NorvesLib::Core::Engine::GEngine;
            if (!engine)
            {
                return false;
            }
            const auto assets = engine->GetRenderResources().MegaGeometry().GetModelAssetSystem();
            return assets && assets->FindCookedVariant(assetPath, kind).ShouldUseCooked();
        }

        const auto resolvedPath = NorvesLib::Core::GEngine.GetRuntimePaths().ResolveContentPath(Container::String(assetPath));
        return Platform::PathExists(resolvedPath);
    }

    bool RequiresManifestForAssetCheck()
    {
        const auto &policy = NorvesLib::Core::GEngine.GetAssetFallbackPolicy();
        return Asset::IsCookedOnly(policy, Asset::AssetKind::Model) ||
               Asset::IsCookedOnly(policy, Asset::AssetKind::Texture);
    }
}
