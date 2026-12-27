// 地図を開けるかを判定し、開けない場合に表示する理由のキーを返す。
#pragma once

#include "Core/Public/Container/String.h"
#include "Core/Public/Container/VariableArray.h"

namespace Game::UI::Map
{
    namespace Container = NorvesLib::Core::Container;

    // 既定では全状況で地図を開ける。開けない状況を設ける側が理由を登録する。
    // 理由のキーは map.cannot_open.<理由> の形で Assets/Text/ja.strings.json に追加してから使う。
    struct MapOpenContext
    {
        // 理由のキーは直接追加してもよい。判定時には空のキーを無視する。
        Container::VariableArray<Container::String> BlockReasonKeys;

        // 空のキーと登録済みのキーは無視する。
        void Block(const Container::String& reasonKey);
        void Clear();
    };

    struct MapOpenCheck
    {
        bool bCanOpen = true;
        // 開けない場合は最初の空でない理由のキー、開ける場合は空。
        Container::String ReasonKey;
    };

    MapOpenCheck CanOpenMap(const MapOpenContext& context);
    MapOpenCheck CanOpenMap();
}
