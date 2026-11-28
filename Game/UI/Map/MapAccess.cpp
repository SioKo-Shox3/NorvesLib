// 登録された理由の順序を保ち、地図を開けるかを判定する。
#include "MapAccess.h"

namespace Game::UI::Map
{
    void MapOpenContext::Block(const Container::String& reasonKey)
    {
        if (reasonKey.empty())
        {
            return;
        }

        for (const auto& key : BlockReasonKeys)
        {
            if (key == reasonKey)
            {
                return;
            }
        }
        BlockReasonKeys.push_back(reasonKey);
    }

    void MapOpenContext::Clear()
    {
        BlockReasonKeys.clear();
    }

    MapOpenCheck CanOpenMap(const MapOpenContext& context)
    {
        for (const auto& key : context.BlockReasonKeys)
        {
            if (!key.empty())
            {
                return {false, key};
            }
        }
        return {};
    }

    MapOpenCheck CanOpenMap()
    {
        return CanOpenMap(MapOpenContext{});
    }
}
