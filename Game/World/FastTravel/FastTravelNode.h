// ファストトラベルの行き先と解放条件を定義する。既定の寝床は到着時に時間を進め、オートセーブを要求する。
// 目印では設定側が経過時間を 0 にし、到着時のオートセーブを無効にする。
#pragma once

#include "Core/Public/Container/String.h"
#include "Math/Vector3.h"
#include <cstdint>

namespace Game::FastTravel
{
    namespace Container = NorvesLib::Core::Container;

    // 行き先の種類（寝床・目印）。
    enum class EFastTravelNodeKind : uint8_t
    {
        Bed,
        Landmark
    };

    // 解放条件（訪問・睡眠・常時）。
    enum class EFastTravelUnlock : uint8_t
    {
        Visit,
        Sleep,
        Always
    };

    // 解放のきっかけになる出来事。
    enum class EFastTravelUnlockEvent : uint8_t
    {
        Visit,
        Sleep
    };

    // 寝床で眠ったときに進める時間の既定値（分）。
    inline constexpr double kFastTravelDefaultSleepMinutes = 480.0;

    struct FastTravelNode
    {
        Container::String Id;              // 空でないノードの識別子。
        NorvesLib::Math::Vector3 Position; // ワールド座標での到着位置。
        float YawDegrees = 0.0f;           // 到着時の向き（度）。
        EFastTravelNodeKind Kind = EFastTravelNodeKind::Bed;
        EFastTravelUnlock Unlock = EFastTravelUnlock::Visit;
        Container::String NameKey;         // 表示名の文字列キー。
        bool bAutoSaveOnArrival = true;
        double AdvanceTimeMinutes = kFastTravelDefaultSleepMinutes; // 0 以下なら時間を進めない。

        bool operator==(const FastTravelNode&) const = default;
    };
} // 名前空間 Game::FastTravel
