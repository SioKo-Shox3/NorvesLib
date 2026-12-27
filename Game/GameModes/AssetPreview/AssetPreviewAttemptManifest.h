// 確認ビューアで同じ試行のマニフェストをまとめる関数を宣言する。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Container/Span.h"
#include "Core/Public/Container/String.h"

namespace Game::GameModes
{
    /// 同じディレクトリにある各段の資産を入力順にまとめ、別のファイルに書き出す。
    /// 論理パスと variant が重複した場合など、失敗時は outReason に理由を返す。
    bool MergeAssetPreviewAttemptManifests(
        NorvesLib::Core::Container::Span<const NorvesLib::Core::Container::String> inputManifestPaths,
        const NorvesLib::Core::Container::String& outputManifestPath, NorvesLib::Core::Container::String& outReason);
} // namespace Game::GameModes

#endif
