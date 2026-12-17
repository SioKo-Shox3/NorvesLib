// 環境音のミキサーと、環境入力・再読込・層の状態を受け渡す型を定義する。
#pragma once

#include "Audio/AudioReverb.h"
#include "Audio/AudioTypes.h"
#include "Audio/ISoundSystem.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/StringView.h"
#include "Container/VariableArray.h"

#include <cstdint>

namespace NorvesLib::Modules::Audio
{
    /// 環境音の入力の 1 標本。供給のない欄は 0。
    struct AudioEnvironmentSample
    {
        float Rain = 0.0f;           ///< 雨量（0～1）。
        float WindSpeed = 0.0f;      ///< 風速（m/s）。0 以上。
        float WindGust = 0.0f;       ///< 突風の強さ（0～1）。
        float Fog = 0.0f;            ///< 霧の濃さ（0～1）。
        float TimeOfDayHours = 0.0f; ///< 時刻（時）。0 以上 24 未満。
        float Indoor = 0.0f;         ///< 屋内度（0～1）。ゾーンが上書きする。
        float CanopyDensity = 0.0f;  ///< 樹冠の密度（0～1）。
        float GrassDensity = 0.0f;   ///< 草擦れの層が使う足元の草の密度（0～1）。
        float Wetness = 0.0f;        ///< 濡れ（0～1）。
        float CloudCover = 0.0f;     ///< 雲量（0～1）。
    };

    /// 曲線が参照する入力の欄。JSON では小文字のスネークケースで指定する。
    enum class AudioEnvironmentInput : uint8_t
    {
        Rain, WindSpeed, WindGust, Fog, TimeOfDayHours, Indoor, CanopyDensity, GrassDensity, Wetness, CloudCover
    };
    inline constexpr uint32_t kAudioEnvironmentInputCount = 10;

    /// JSON で使う入力名を返す。範囲外なら空文字列を返す。
    [[nodiscard]] const char* GetAudioEnvironmentInputName(AudioEnvironmentInput input) noexcept;
    /// 入力名を完全一致で引く。失敗時は outInput を保つ。
    [[nodiscard]] bool TryParseAudioEnvironmentInputName(Core::Container::AnsiStringView name, AudioEnvironmentInput& outInput) noexcept;
    /// 指定した欄の値を返す。範囲外なら 0 を返す。
    [[nodiscard]] float GetAudioEnvironmentInputValue(const AudioEnvironmentSample& sample, AudioEnvironmentInput input) noexcept;
    /// 非有限値は 0 にする。風速の下限は 0、時刻は [0, 24) に折り返し、ほかの欄は [0, 1] に丸める。
    [[nodiscard]] AudioEnvironmentSample SanitizeAudioEnvironmentSample(const AudioEnvironmentSample& sample) noexcept;

    /// 環境音に入力を供給する。GameThread 専用。
    class IAudioEnvironmentSource
    {
    public:
        virtual ~IAudioEnvironmentSource() = default;
        /// 現在の入力を返す。供給のない欄は 0 のままにする。
        [[nodiscard]] virtual AudioEnvironmentSample SampleEnvironment() const = 0;
    };

    /// 環境音の定義を受理できなかった理由。
    enum class AmbienceRejectReason : uint8_t
    {
        ParseError,         ///< JSON を解析できない。
        UnsupportedVersion, ///< 定義の版に対応していない。
        UnknownKey,         ///< 未知のキーがある。
        MissingField,       ///< 必須の欄がない。
        InvalidValue,       ///< 値の型・範囲・組み合わせが不正。
        DuplicateLayer,     ///< 層の id が重複している。
        UnknownInput,       ///< 曲線の入力名に対応する欄がない。
        MissingSound,       ///< 参照した音が定義されていない。
        NonLoopingSound,    ///< 参照した音がループでない。
        SpatialStereoClip,  ///< 3D の音にステレオのクリップが含まれる。
        NonMonotonicCurve,  ///< 曲線の x が狭義単調増加でない。
        GroupZeroWeight,    ///< 各入力の有効範囲内の最大値を実行時と同じ順序で float として掛け、[0, 1] に丸めた層の最大の重みが全層で 0 になる。
                            ///< float の積が 0 に丸まる場合も含む。正の重みを持つ層が 1 つでもあればこの検査を通る。
                            ///< 実行時はグループ内の平滑後の重みの最大が 0 のときだけ無音とみなす。
        NoSoundSystem,      ///< 音の参照を検査するサウンドシステムがない。
    };

    /// 定義を受理できなかった箇所とその説明。
    struct AmbienceDiagnostic
    {
        AmbienceRejectReason Reason = AmbienceRejectReason::ParseError;
        Core::Container::String Path;
        Core::Container::String Detail;
    };

    /// 再読込の検査結果。受理したときは定義内の層数を返す。
    struct AmbienceReloadReport
    {
        bool bAccepted = false;
        uint32_t LayerCount = 0;
        Core::Container::VariableArray<AmbienceDiagnostic> Diagnostics;
    };

    /// 層一つの現在の状態。
    struct AmbienceLayerState
    {
        Core::Container::String Id;
        SoundId Sound;
        AudioBusId Bus = AudioBusId::Ambient;
        float TargetWeight = 0.0f;   ///< 平滑化する前の曲線の積。
        float SmoothedWeight = 0.0f; ///< 一次平滑化した重み。
        /// グループの正規化と SnapTo のフェードを反映した線形ゲイン。
        /// グループ内の平滑後の重みの最大が正なら、二乗和の平方根で割って正規化する。
        /// グループの全層の重みが 0 になった Update で保持の比を一度だけ決め、正の重みに戻るまで各層の目標にする。
        /// 保持の比には、グループに履歴があれば直前の Update で出したゲイン、なければ等配分（1 / √層数）を使う。
        float Gain = 0.0f;
        float PitchSemitones = 0.0f;
        bool bDormant = true;        ///< 休眠中。
        bool bPlaying = false;       ///< 再生インスタンスを持つ。
    };

    /// 現在の層数と、休眠・復帰・再生失敗・再読込の累積回数。
    struct AmbienceRuntimeDiagnostics
    {
        uint32_t ActiveLayerCount = 0;
        uint32_t DormantLayerCount = 0;
        uint64_t SleepCount = 0;
        uint64_t WakeCount = 0;
        uint64_t PlayFailedCount = 0;
        uint32_t AppliedReloadCount = 0;
        uint32_t RejectedReloadCount = 0;
    };

    inline constexpr float kAmbienceDormantEnterDb = -55.0f;               ///< この値未満で休眠する。
    inline constexpr float kAmbienceDormantExitDb = -52.0f;                ///< この値を超えると復帰する。
    inline constexpr float kAmbienceDefaultSnapFadeSeconds = 1.5f;         ///< SnapTo の既定フェード時間（秒、暫定）。
    inline constexpr float kAmbienceDefaultLayerTimeConstantSeconds = 1.0f; ///< tau_sec 省略時の時定数（秒、暫定）。
    inline constexpr float kAudioZoneDefaultTimeConstantSeconds = 0.8f;     ///< ゾーンの屋内度の既定時定数（秒、暫定）。
    inline constexpr uint32_t kAmbiencePhaseSeed = 0x47523735u;            ///< 復帰時の位相を決める乱数の固定シード。

    /// 環境入力から各層のゲインを決めて環境音を鳴らす。すべて GameThread 専用。
    class IAmbienceMixer
    {
    public:
        virtual ~IAmbienceMixer() = default;
        /// 検査を通れば次の Update で適用する定義を保留して Success を返す。
        /// 不正なら有効な定義と保留中の定義を保ち、診断を記録して Rejected を返す。
        virtual AudioResult Reload(Core::Container::Span<const uint8_t> jsonBytes, AmbienceReloadReport& outReport) = 0;
        /// 入力の供給元を借用する。nullptr で外し、SetEnvironmentSample の値を使う。
        virtual void SetEnvironmentSource(IAudioEnvironmentSource* source) = 0;
        /// 供給元がないときの入力を与える。入力は SanitizeAudioEnvironmentSample で丸め、各層の時定数で寄せる。
        /// SnapTo のフェード中に与えた値は、供給元がなければフェードが終わった次の Update から効く。
        virtual void SetEnvironmentSample(const AudioEnvironmentSample& sample) = 0;
        /// 指定した標本を専用に保持し、フェードが終わる Update まで SetEnvironmentSample や供給元の値に依らず、この標本から各層の目標を求める。
        /// フェード中は層の重みの平滑化を飛ばし、バスごとに現在のゲインから目標のゲインへ移す。フェードの終わりにゲインは浮動小数点の丸めの範囲で目標に一致する。
        /// 全層の重みが 0 のグループは、保持の比をフェードの終点にする。
        /// フェードが終わる Update では、起きている層（3D の層を含む）の再生に終点のゲインとピッチを送る。
        /// 物理ボイスに最後に適用した値と少しでも違えば届ける。送れなければ次の Update で送り直す。
        /// グループ内ではゲインの二乗を補間し、ゲインの二乗和を 1 に保つ。
        /// 次の Update から供給元の値を使う。供給元がなければ最後に置いた標本を使う。
        /// 屋内度とリバーブはゾーンの時定数で寄せ続ける。
        /// fadeSeconds が非有限または負なら状態を保ち InvalidState を返す。0 なら次の Update で即座に移す。
        virtual AudioResult SnapTo(const AudioEnvironmentSample& sample, float fadeSeconds = kAmbienceDefaultSnapFadeSeconds) = 0;
        [[nodiscard]] virtual bool HasActiveDefinition() const = 0;
        /// outStates を空にして、層の状態を定義順に詰める。
        virtual void GetLayerStates(Core::Container::VariableArray<AmbienceLayerState>& outStates) const = 0;
        /// ゾーンの上書きを反映した屋内度を返す。
        [[nodiscard]] virtual float GetEffectiveIndoor() const = 0;
        /// 直近の Update でリバーブに渡す環境入力を返す。
        [[nodiscard]] virtual AudioReverbEnvironment GetReverbEnvironment() const = 0;
        [[nodiscard]] virtual AmbienceRuntimeDiagnostics GetDiagnostics() const = 0;
    };
} // 名前空間 NorvesLib::Modules::Audio
