/// ファストトラベルの状態機械が GameThread からテレポートの前後を通知するためのインターフェース。
/// しがみつきや敵の追跡など、移動に応じて状態を変えるゲーム側のシステムが実装する。
#pragma once

#include "Core/Public/Container/String.h"
#include "Math/Vector3.h"

namespace Game::FastTravel
{
    namespace Container = NorvesLib::Core::Container;

    struct FastTravelTeleportEvent
    {
        Container::String NodeId;           ///< 行き先のノードの識別子。
        NorvesLib::Math::Vector3 Position;  ///< 行き先の位置。
        float YawDegrees = 0.0f;            ///< 行き先の向き（度）。
        bool bApplied = false;              ///< 事後通知でのみ有効。中断やタイムアウトで移動しなかった場合は false。
    };

    class ITeleportListener
    {
    public:
        /// テレポートの通知先を破棄する。
        virtual ~ITeleportListener() = default;

        /// テレポート要求の直前に呼ぶ。通知先はしがみつきや敵の追跡をここで解除できる。
        virtual void OnBeforeTeleport(const FastTravelTeleportEvent& travelEvent) = 0;
        /// テレポートの適用後、または中断により適用されないことが決まった後に呼ぶ。
        /// OnBeforeTeleport の呼び出し 1 回につき、この通知を必ず 1 回届ける。
        virtual void OnAfterTeleport(const FastTravelTeleportEvent& travelEvent) = 0;
    };
}
