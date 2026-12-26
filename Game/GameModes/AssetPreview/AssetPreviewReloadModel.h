// 確認ビューアで試行ごとに焼き直した静的モデルを読み込む関数と結果を定義する。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Container/String.h"
#include "Core/Public/Math/GeometryTypes.h"
#include "Core/Public/Rendering/MegaGeometry/MegaGeometryTypes.h"
#include "Core/Public/Rendering/RenderResourcesFwd.h"
#include "Core/Public/Rendering/RenderTypes.h"

namespace Game::GameModes
{
    struct AssetPreviewReloadModelResult
    {
        NorvesLib::Core::Rendering::ModelHandle Model;
        NorvesLib::Core::Rendering::MegaGeometry::MegaMeshHandle MegaMesh;
        NorvesLib::Math::AABB Bounds = NorvesLib::Math::AABB::CreateInvalid();
        double LoadMilliseconds = -1.0;
        NorvesLib::Core::Container::String Reason;
    };

    /// GameThread で試行専用のマニフェストから NVMESH v0 を同期に読み込む。材質は先頭の 1 つだけを扱う。
    /// 試行の資産は共有の AssetSystem やキャッシュに触れずに読み、未登録の画像だけは通常の参照解決に任せる。
    /// 成功時は呼び出し側のモードのスコープが Model を解放する。失敗時は Reason に理由を返す。
    bool LoadAssetPreviewReloadModel(NorvesLib::Core::Rendering::RenderResources& resources,
                                     const NorvesLib::Core::Container::String& attemptDirectory,
                                     const NorvesLib::Core::Container::String& manifestPath,
                                     const NorvesLib::Core::Container::String& logicalPath,
                                     AssetPreviewReloadModelResult& out);
} // namespace Game::GameModes

#endif
