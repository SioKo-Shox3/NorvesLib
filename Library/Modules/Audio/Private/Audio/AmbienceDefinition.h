// 環境音の定義と曲線、および再読込時に参照する音の照会口を定める。
#pragma once

#include "Audio/AmbienceMixer.h"
#include "Math/Vector3.h"

namespace NorvesLib::Modules::Audio::Private
{
    /// グループの層の平滑後の重みの最大がこの値以下なら、そのグループを無音とみなす。
    /// 定義の検査と実行時の正規化で共有する。
    inline constexpr double kAmbienceGroupSilenceWeight = 1e-6;

    /// 層の重みがグループの無音の閾値を超えるか。定義の検査と実行時の無音判定で共有する。
    [[nodiscard]] inline bool ExceedsAmbienceGroupSilence(float weight)
    {
        return static_cast<double>(weight) > kAmbienceGroupSilenceWeight;
    }

    struct AmbienceCurvePoint
    {
        float X = 0.0f;
        float Y = 0.0f;
    };

    /// X が狭義単調増加する区分線形の曲線。
    struct AmbienceCurve
    {
        Core::Container::VariableArray<AmbienceCurvePoint> Points;
        /// 点の間は線形補間し、範囲外は近い端、非有限の入力は最初の点の値を返す。
        [[nodiscard]] float Evaluate(float x) const;
        /// [minX, maxX] での曲線の値の最大を返す。maxX が +∞ なら右端より外の値(最後の点の y)も含める。空の曲線は 0 とする。
        [[nodiscard]] float GetMaxYInRange(float minX, float maxX) const;
    };

    struct AmbienceInputCurve
    {
        AudioEnvironmentInput Input = AudioEnvironmentInput::Rain;
        AmbienceCurve Curve;
    };

    struct AmbienceLayerDefinition
    {
        Core::Container::String Id;
        SoundId Sound;
        AudioBusId Bus = AudioBusId::Ambient;
        Core::Container::VariableArray<AmbienceInputCurve> GainCurves; ///< 積で重みにする。空なら重み 1。
        float TimeConstantSeconds = kAmbienceDefaultLayerTimeConstantSeconds;
        Core::Container::VariableArray<AmbienceInputCurve> PitchCurves; ///< 和で半音にする。空なら 0。
        SoundSpatialMode Spatial = SoundSpatialMode::TwoD;
        Math::Vector3 Offset;             ///< リスナーから 3D の層までのワールド座標系での変位（m）。
        uint32_t GroupIndex = UINT32_MAX; ///< Groups の添字。UINT32_MAX はグループなし。

        /// ゲイン曲線の値の積を [0, 1] に丸める。
        [[nodiscard]] float EvaluateWeight(const AudioEnvironmentSample& sample) const;
        /// 各ゲイン曲線の入力の有効範囲内の最大値を、EvaluateWeight と同じ順序で float のまま掛け、[0, 1] に丸める。
        /// 各入力は独立なので、実行時の重みの上限になる。
        [[nodiscard]] float EvaluateMaxWeight() const;
        /// ピッチ曲線の値の和を [-12, 12] に丸めた半音を返す。
        [[nodiscard]] float EvaluatePitchSemitones(const AudioEnvironmentSample& sample) const;
    };

    struct AmbienceDefinition
    {
        Core::Container::VariableArray<AmbienceLayerDefinition> Layers;   ///< JSON の定義順。
        Core::Container::VariableArray<Core::Container::String> Groups;   ///< 最初に出てきた順のグループ名。
    };

    struct AmbienceSoundInfo
    {
        bool bExists = false;
        bool bLoop = false;
        bool bHasStereoClip = false;
    };

    /// 音の登録状態とループ・クリップ形式を引く。
    class IAmbienceSoundLookup
    {
    public:
        virtual ~IAmbienceSoundLookup() = default;
        [[nodiscard]] virtual AmbienceSoundInfo FindSound(SoundId id) const = 0;
    };

    /// 検査を通れば outDefinition を置き換える。誤りはすべて outReport に集め、以前の定義を保って false を返す。
    [[nodiscard]] bool ParseAmbienceDefinition(Core::Container::Span<const uint8_t> jsonBytes, const IAmbienceSoundLookup& lookup,
                                               AmbienceDefinition& outDefinition, AmbienceReloadReport& outReport);
} // 名前空間 NorvesLib::Modules::Audio::Private
