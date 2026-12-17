// 確認ビューアで骨格付き資産の再読み込みに使う材質を作成する関数を宣言する。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Container/Span.h"
#include "Core/Public/Container/String.h"
#include "Core/Public/Container/VariableArray.h"
#include "Core/Public/Rendering/RenderTypes.h"

namespace NorvesLib::Core::GameMode
{
    struct GameModeContext;
} // namespace NorvesLib::Core::GameMode

namespace Game::GameModes
{
    struct AssetPreviewSkinSlot;

    /// GameThread 専用。試行のマニフェストにある画像からスロットの順に材質を作る。
    /// 画像の論理パスがすべて空のスロットには無効なハンドルを返す。
    /// 失敗時は outSlotMaterials を空にし、outReason に理由を返す。作成済みの資源はモード終了時に解放する。
    bool BuildAssetPreviewSkinMaterials(NorvesLib::Core::GameMode::GameModeContext& ctx,
                                        const NorvesLib::Core::Container::String& manifestPath,
                                        NorvesLib::Core::Container::Span<const AssetPreviewSkinSlot> slots,
                                        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Rendering::MaterialHandle>& outSlotMaterials,
                                        NorvesLib::Core::Container::String& outReason);
} // namespace Game::GameModes

#endif
