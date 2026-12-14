#pragma once

#include "Container/String.h"
#include "Text/IdentityPool.h"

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
    };

} // namespace NorvesLib::Core::GameMode
