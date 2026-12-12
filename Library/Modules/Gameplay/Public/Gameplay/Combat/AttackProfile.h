#pragma once

#include "Text/IdentityPool.h"

#include <cstdint>

namespace NorvesLib::Modules::Gameplay::Combat
{
    enum class ERehitPolicy : uint8_t
    {
        OncePerVictim,
        OncePerPart,
        Interval
    };

    enum class EPerVictimPolicy : uint8_t
    {
        FirstPart,
        HighestPriority,
        AllParts
    };

    /// 攻撃ごとに共有する設定。Hitbox へ渡した後は変更しない。
    struct AttackProfile
    {
        Core::Identity ProfileId;
        Core::Identity WindowEventName;
        float MaxDurationSeconds = 1.0f;
        ERehitPolicy RehitPolicy = ERehitPolicy::OncePerVictim;
        float RehitIntervalSeconds = 0.0f;
        EPerVictimPolicy PerVictimPolicy = EPerVictimPolicy::FirstPart;
        uint32_t HitMask = ~uint32_t{0};
        float Damage = 0.0f;
        float Stagger = 0.0f;
        float HitStopSecondsHint = 0.0f;
        // 当たりで相手の表面への突き立てを試みる。
        bool bStab = false;
        // 突き立てた表面の法線に沿って押し込む深さ (m)。
        float StabDepthMeters = 0.10f;
        // 深さ 0 から最大の深さまで押し込む時間 (秒)。
        float StabInsertSeconds = 0.08f;
        // 最大の深さから深さ 0 まで引き抜く時間 (秒)。
        float StabPullSeconds = 0.15f;
    };
} // namespace NorvesLib::Modules::Gameplay::Combat
