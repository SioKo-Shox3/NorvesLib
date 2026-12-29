// 動画を全画面で再生するモードの生成関数を宣言する。
#pragma once

#include "Cinematic/CutsceneGameMode.h"

namespace Game::GameModes
{
    /// CutsceneId に動画の論理 ID を指定して Push する。ホストと入力はカットシーンの設定を使う。
    [[nodiscard]] NorvesLib::Core::GameMode::GameModeRegistry::Creator MakeCutsceneVideoModeCreator(
        NorvesLib::Modules::Cinematic::CutsceneGameModeConfig config);
} // namespace Game::GameModes
