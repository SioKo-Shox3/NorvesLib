// 確認ビューアで骨格つき資産を焼き直すときに使う BVH の設定を定義する。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Container/Span.h"
#include "Core/Public/Container/String.h"
#include "Core/Public/Container/VariableArray.h"

#include <cstdint>

namespace Game::GameModes
{
    /// 元のファイル名の拡張子を残したまま末尾に付ける、ビューア専用の設定ファイルの接尾辞。
    inline constexpr char AssetPreviewBvhSettingsSuffix[] = ".preview.json";

    /// AssetCook の単体処理で追加または置換するクリップ 1 件分の設定。
    struct AssetPreviewBvhSettings
    {
        NorvesLib::Core::Container::String BvhFile;
        NorvesLib::Core::Container::String RoleProfileFile;
        NorvesLib::Core::Container::String Operation;
        NorvesLib::Core::Container::String ClipName;
    };

    /// UTF-8 の JSON を検証し、パスは設定に書かれたまま返す。
    /// 失敗時は out を空にし、outReason に理由のコードを返す。
    bool ParseAssetPreviewBvhSettings(NorvesLib::Core::Container::Span<const uint8_t> bytes,
                                      AssetPreviewBvhSettings& out, NorvesLib::Core::Container::String& outReason);

    /// 解決済みの絶対パスと検証済みの設定から、骨格つき資産の単体処理に必要な BVH の引数を末尾に足す。
    void AppendAssetPreviewBvhCookArguments(const NorvesLib::Core::Container::String& bvhPath,
                                            const NorvesLib::Core::Container::String& roleProfilePath,
                                            const AssetPreviewBvhSettings& settings,
                                            NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String>& inOutArguments);
} // namespace Game::GameModes

#endif
