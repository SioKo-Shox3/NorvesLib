// 衝突の力積から再生音と音量を求める設定と写像を定義する。
#pragma once

#include "Audio/ISoundSystem.h"
#include "Container/VariableArray.h"

#include <cstdint>

namespace NorvesLib::Modules::Audio
{
    /// 衝突の強さを音へ写す設定。力積の単位は N·s。
    struct ImpactSoundMapSettings
    {
        float ThresholdImpulse = 1.0f; ///< これ未満の力積は無音。0 以上。
        float MaxImpulse = 20.0f; ///< この力積で上限に達する。ThresholdImpulse より大きい。
        float MinVolume = 0.2f; ///< 閾値ちょうどの線形音量。0 以上 1 以下。
        float MaxVolume = 1.0f; ///< 上限の線形音量。MinVolume 以上 1 以下。
        Core::Container::VariableArray<SoundId> Variations; ///< 力積の範囲を等分した各区間で鳴らす音。弱い順に 1 個以上。
    };

    /// 1 回の衝突に対する再生音と音量。
    struct ImpactSoundResult
    {
        bool bAudible = false; ///< 閾値に達し、鳴らす音が選ばれたか。
        float Volume = 0.0f; ///< 線形音量。
        uint32_t VariationIndex = 0; ///< Variations の添字。
        SoundId Sound; ///< 鳴らす音。
    };

    /// 力積の増加に応じて音量と添字を単調非減少にし、上限でクランプする。
    class ImpactSoundMap
    {
    public:
        /// 設定を検査し、有効なら適用して true を返す。不正なら前の設定を保つ。
        bool Configure(const ImpactSoundMapSettings& settings);
        /// 有効な設定が適用されているかを返す。
        [[nodiscard]] bool IsConfigured() const;
        /// 力積に対応する音を返す。未設定・非有限・閾値未満なら無音。
        [[nodiscard]] ImpactSoundResult Evaluate(float normalImpulse) const;
        /// 現在の設定を返す。
        [[nodiscard]] const ImpactSoundMapSettings& GetSettings() const;

    private:
        ImpactSoundMapSettings m_Settings;
        bool m_bConfigured = false;
    };
} // namespace NorvesLib::Modules::Audio
