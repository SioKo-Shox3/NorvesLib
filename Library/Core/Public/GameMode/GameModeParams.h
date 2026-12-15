#pragma once

#include "Container/String.h"
#include "Text/IdentityPool.h"

#include <cstdint>

namespace NorvesLib::Core::GameMode
{

    /**
     * @brief ゲームモード起動パラメータ
     *
     * GameModeRegistryのCreate / IGameModeControllerのRequest*メソッドに渡す
     * 汎用パラメータ構造体。Phase 3以降で必要に応じてフィールドを追加する。
     */
    struct GameModeParams
    {
        Container::String ModelPath;

        /// CutsceneMode で再生するカットシーンの ID。実行時に名前の文字列から作ること（読み込みで名前を引くため）。
        NorvesLib::Core::Identity CutsceneId;

        /// カットシーンの再生表に登録した要求の枠番号。既定値ではどの要求とも結び付けない。
        uint32_t CutscenePlaybackSlot = UINT32_MAX;

        /// 再生要求の世代。CutsceneMode は枠番号と世代が一致する要求とだけ結び付く。既定値の 0 は無効。
        uint32_t CutscenePlaybackGeneration = 0;
    };

} // namespace NorvesLib::Core::GameMode
