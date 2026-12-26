// シーンの休憩点からファストトラベルの行き先を集め、地図のマーカーと対応付ける。
#pragma once

#include "FastTravelNode.h"
#include "Container/Span.h"
#include "Container/VariableArray.h"
#include <cstdint>

namespace NorvesLib::Core
{
    class World;
} // namespace NorvesLib::Core

namespace Game::FastTravel
{
    class FastTravelRegistry;

    // 配置された休憩点。移動先に選べず、休むことだけができる点も含む。
    struct FastTravelRestPoint
    {
        FastTravelNode Node; // Id は休憩点の PointId。
        uint64_t ObjectId = 0; // 近接操作の通知と照合する、持ち主の Entity の ID。
        bool bFastTravel = false;
        bool bCanRest = false; // 保存か時間経過のいずれかが有効なら休める。
        float UnlockRadiusMeters = 0.0f;
    };

    inline constexpr float kFastTravelDefaultUnlockRadiusMeters = 5.0f;

    // 以下は GameThread 専用。根から深さ優先で辿り、出力を置き換える。
    // 破棄待ちの階層と位置が非有限の点は地図と同じく除く。
    // PointId が空なら省き、重複時は最初の配置だけを採る。どちらもここでは警告しない。
    void CollectRestPoints(const NorvesLib::Core::World& world, Container::VariableArray<FastTravelRestPoint>& out);

    // 休憩点の bFastTravel が真なら行き先を追加または更新し、偽なら同じ ID の行き先を外す。
    // 今回見つからなかった行き先と到達記録は残す。行き先の表が変わったときだけ真を返す。
    bool MergeFastTravelNodes(Container::Span<const FastTravelRestPoint> points, FastTravelRegistry& registry);

    // シーンを離れるときに行き先の定義をすべて外し、到達記録を残す。
    void ClearFastTravelNodes(FastTravelRegistry& registry);

    // 寝床のマーカー ID（rest:<PointId>）に対応する行き先がなければ nullptr を返す。
    const FastTravelNode* FindFastTravelNodeByMarkerId(const FastTravelRegistry& registry,
                                                     const Container::String& markerId);
} // namespace Game::FastTravel
