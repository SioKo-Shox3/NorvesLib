#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Rendering/MegaGeometry/MegaGeometryTypes.h"
#include "Core/Public/Rendering/RenderResourcesFwd.h"
#include "GameModes/AssetPreview/AssetViewerModel.h"

namespace NorvesLib::Core
{
    class SkeletalAssetResource;
} // namespace NorvesLib::Core

namespace NorvesLib::Core::Component
{
    class SkinnedMeshComponent;
} // namespace NorvesLib::Core::Component

namespace Game::GameModes
{
    /// 静的モデルの描画データから資産ビューアの入力を作る。メッシュがなければ out を初期化して false を返す。
    bool InspectAssetPreviewStaticModel(
        const NorvesLib::Core::Rendering::MegaGeometryResources& mega,
        NorvesLib::Core::Rendering::MegaGeometry::MegaMeshHandle mesh,
        const NorvesLib::Core::Rendering::RenderResources& resources,
        AssetViewerAssetInput& out);

    /// メッシュか骨格がなければ out を初期化して false を返す。component がなければ画像の一覧は空になる。
    bool InspectAssetPreviewSkeletal(
        const NorvesLib::Core::SkeletalAssetResource& asset,
        const NorvesLib::Core::Component::SkinnedMeshComponent* component,
        const NorvesLib::Core::Rendering::RenderResources& resources,
        AssetViewerAssetInput& out);
} // namespace Game::GameModes

#endif // NORVES_BUILD_DEVELOPMENT
