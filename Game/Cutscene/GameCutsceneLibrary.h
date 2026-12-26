// 論理名から検査済みのカットシーンを読み込む関数を宣言する。
#pragma once

#include "Cinematic/Timeline.h"
#include "Core/Public/Text/IdentityPool.h"

namespace Game::Cutscene
{
    /// 起動時に資産ルートの Cutscenes 直下にある台本名を登録し、初回からハッシュで名前を引けるようにする。
    void RegisterGameCutsceneNames();

    /// CutsceneId の名前から Assets/Cutscenes/<名前>.cutscene.json を読み、検査に通ったら outTimeline に入れて true を返す。
    /// CutsceneId は実行時に名前の文字列から作った Identity であること。名前は ToString で引く。
    [[nodiscard]] bool LoadGameCutsceneTimeline(const NorvesLib::Core::Identity& cutsceneId,
                                               NorvesLib::Modules::Cinematic::Timeline& outTimeline);
} // namespace Game::Cutscene
