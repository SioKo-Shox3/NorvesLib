// 確認ビューアで資産を 1 本ずつ差し替えるための資源と状態の受け渡しを定義する。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Container/PointerTypes.h"
#include "Core/Public/Container/VariableArray.h"
#include "Core/Public/Math/GeometryTypes.h"
#include "Core/Public/Rendering/MegaGeometry/MegaGeometryTypes.h"
#include "Core/Public/Rendering/RenderTypes.h"
#include "GameModes/AssetPreview/AssetViewerReloadPlan.h"

namespace NorvesLib::Core::GameMode
{
    struct GameModeContext;
}

namespace Game::GameModes
{
    struct AssetPreviewData;
    struct AssetPreviewInstance;
    struct AssetPreviewSkeletalResult;

    /// 読み込み済みの新版。静的モデルには Model と MegaMesh、骨格つき資産には Skeletal を指定する。
    struct AssetPreviewReplacement
    {
        NorvesLib::Core::Rendering::ModelHandle Model;
        NorvesLib::Core::Rendering::MegaGeometry::MegaMeshHandle MegaMesh;
        NorvesLib::Core::Container::TSharedPtr<const AssetPreviewSkeletalResult> Skeletal;
        // 骨格のスロット順に並べ、無効なハンドルのスロットは取り付け時の材質を保つ。
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Rendering::MaterialHandle> SkinSlotMaterials;
        NorvesLib::Math::AABB Bounds;
        uint32_t Version = 0;
        double LoadMilliseconds = -1.0;
    };

    /// 差し替え直前の視点、回転台、クリップの再生状態を記録する。
    AssetViewerCarryState CaptureAssetPreviewCarryState(
        NorvesLib::Core::GameMode::GameModeContext& ctx, const AssetPreviewData& data,
        const AssetPreviewInstance& instance);

    /// ゲームスレッドで指定した資産の親子を作り直す。失敗時は元の表示を保ち、outReason に理由を返す。
    /// 新しい静的モデルは成否にかかわらずこの関数が引き取る。旧版のモデルはモード終了時に解放する。
    /// カメラの値は呼び出し側の記録と確認用。リグを維持し、現在の視点とホーム位置は変更しない。
    bool ReplaceAssetPreviewInstance(
        NorvesLib::Core::GameMode::GameModeContext& ctx, AssetPreviewData& data, size_t index,
        AssetPreviewReplacement&& replacement, const AssetViewerCarryState& state,
        NorvesLib::Core::Container::String& outReason);
} // namespace Game::GameModes

#endif // NORVES_BUILD_DEVELOPMENT
