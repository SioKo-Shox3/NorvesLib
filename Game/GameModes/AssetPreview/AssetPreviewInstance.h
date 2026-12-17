#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Container/PointerTypes.h"
#include "Core/Public/Rendering/MegaGeometry/MegaGeometryTypes.h"
#include "GameModes/AssetPreview/AssetViewerModel.h"

#include <cstdint>

namespace NorvesLib::Core
{
    class World;
    namespace Component
    {
        class SkinnedMeshComponent;
    }
}

namespace Game::GameModes
{
    struct AssetPreviewSkeletalResult;

    /// 配置に成功した資産の記録。親と子の寿命はモードのスコープが管理する。
    struct AssetPreviewInstance
    {
        bool bSkeletal = false;
        NorvesLib::Core::Container::String Path;
        uint32_t Version = 0; // 表示中の版。初回は 0 で、差し替えるたびに呼び出し側が進める。
        uint64_t ParentId = 0;
        uint64_t ChildId = 0;
        double LoadMilliseconds = -1.0; // 負なら記録なし。

        // 静的モデルの描画データと読み込みの最終処理時間を引くためのキー。
        NorvesLib::Core::Rendering::MegaGeometry::MegaMeshHandle MegaMesh;
        uint32_t RequestId = 0;

        // 骨格つき資産だけが、読み込み結果を通じて資産とクリップの共有参照を保つ。
        NorvesLib::Core::Container::TSharedPtr<const AssetPreviewSkeletalResult> Skeletal;
        NorvesLib::Core::Container::VariableArray<AssetViewerBonePair> BonePairs;

        float TurntableDegreesPerSecond = 0.0f;
        bool bTurntablePaused = false;
        float TurntableAngleDegrees = 0.0f;

        NorvesLib::Core::Component::SkinnedMeshComponent* ResolveSkinnedMesh(NorvesLib::Core::World& world) const;
    };

    void TickAssetPreviewTurntables(NorvesLib::Core::World& world,
                                    NorvesLib::Core::Container::Span<AssetPreviewInstance> instances, float deltaTime);

    /// 姿勢の評価が終わった後にゲームスレッドで呼ぶ。
    void DrawAssetPreviewSkeletonLines(NorvesLib::Core::Container::Span<const AssetPreviewInstance> instances);
} // namespace Game::GameModes

#endif
