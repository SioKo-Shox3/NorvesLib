// GameThread の環境状態、固定刻みの遷移と描画への公開を管理する。
#pragma once

#include "Container/VariableArray.h"
#include "Debug/DebugConfig.h"
#include "Delegate/MulticastDelegate.h"
#include "Environment/EnvironmentState.h"
#include "Environment/RainSplashBudget.h"
#include "Environment/SunPath.h"
#include "Environment/WeatherSchedule.h"
#include "Particle/VfxEffectSystem.h"
#include "Rendering/RainModel.h"

#include <cstdint>

#if NORVES_BUILD_DEVELOPMENT
namespace NorvesLib::Debug
{
    class TuningGroup;
}
#endif

namespace NorvesLib::Core::Rendering
{
    class RenderWorld;
}

namespace NorvesLib::Core::Environment
{
    enum class EEnvironmentChange : uint8_t
    {
        Enabled,
        Disabled,
        TargetSet,
        Immediate,
        Snapped,
        Loaded,
        TimeSkipped,
        OverridePushed,
        OverridePopped
    };

    using EnvironmentOverrideScope = uint32_t;

    /**
     * @brief GameThread 専用の気象の正本。
     *
     * 既定では無効で、無効の間は空・霧・雲の層・風を書き込まず、シーンの直接設定が効く。
     * Enable 後はポーズ中も毎フレーム、空・霧・雲の層・風・環境を書き出すため、シーンの直接設定は
     * 次のフレームで上書きされる。Manual では天気と太陽を SetTarget または SetImmediate で変える。
     * Clock では GameTimeSeconds / 3600 を 24 時間に巻き、太陽は SunPath、天候は種から作る予定表で決める。
     * ClockTimeScale は Clock の通常の進みに掛け、手動の太陽は上書きの層で重ねる。
     * 時計の遷移中は通常の進行を止め、World の経過時間に沿って次に来る指定時刻へ滑らかに進む。
     * Clock が太陽を動かす間だけ、SceneRevision の太陽の量子化の幅を 1 度にする。
     * 解決には Enable で受けた場面の土台を使い、状態にある欄だけを重ねて大気定数などを保持する。
     * Enable で RainTuning.json を読み、上書き後の雨量に応じた霧の密度の増分を Resolve で足す。
     * Enable で NightLight.json を読み、解決後の太陽高度から月明かりと夜の露出の下限を空へ書く。
     * Enable 後の最初の PublishTo で雨の調整値を一度渡す。
     * 近距離の雨は雨量と連動する効果として管理し、毎フレーム PublishTo の後で更新する。
     * 霧と雨の調整値はシーンの revision に入らない。
     * Disable 後の最初の PublishTo は環境の値（EnvironmentParameters）だけを既定値へ一度戻す。
     * 空・霧・雲の層・風は書き戻さず、同じフレームで次のシーンが書いた値を残す。
     *
     * Tick には TimeSystem の World チャンネルの dt を渡し、ポーズの門の中でのみ呼ぶ。
     * World の倍率は遷移と濡れにも適用され、FramePacket::TotalTime の壁時計は使わない。
     * SetImmediate・SnapToTarget・LoadState・SkipTime・SkipTo は描画履歴を切る DiscontinuityId を増やす。
     * OnTimeSkipped は時刻の通知であり、描画履歴を切る印ではない。
     * SetTarget と上書きの層は増やさない。無効中の状態変更命令は無視して警告する。
     */
    class EnvironmentSystem
    {
    public:
        static constexpr uint64_t StepsPerSecond = 30;
        static constexpr double MaxTickDeltaSeconds = 1.0;
        static constexpr double MaxSkipSeconds = 86400.0;
        /// 濡れの復元で積分する過去の長さ（秒）と刻み（秒）。
        static constexpr double WetnessRestoreWindowSeconds = 3600.0;
        static constexpr double WetnessRestoreStepSeconds = 10.0;
        /// 時計が太陽を動かすときに SceneRevision へ渡す量子化の幅（度）。
        static constexpr float ClockSunRevisionQuantizationDegrees = 1.0f;
        /// 手動の太陽の上書きに使う上書きの層の識別子。
        static constexpr EnvironmentOverrideScope ManualSunOverrideScope = 0xFFFFFFFFu;

        void Enable(const EnvironmentState& initial, const EnvironmentSceneBase& base);
        void Disable();
        bool IsEnabled() const;
        /// 有効で、太陽の指定が Clock なら true。
        bool IsClockActive() const;
        /// 時計の時刻（時、[0, 24)）。GameTimeSeconds / 3600 を 24 時間に巻いた値。
        double GetClockHours() const;
#if NORVES_BUILD_DEVELOPMENT
        /// 時計と進行中の時刻遷移を止め、太陽と TimeOfDayHours を hours 時に合わせる。
        /// 再指定しても GameTimeSeconds と天候は変わらない。Clock が無効か hours が非有限なら false。
        bool HoldClock(double hours);
        /// 太陽を現在のゲーム時刻に戻し、時計と時刻遷移を再開する。
        void ReleaseClock();
        /// HoldClock で時計を止めている間だけ true。
        bool IsClockHeld() const;
#endif
        /// Clock の通常の進行を止め、World の seconds 秒で次に来る指定時刻に着く。
        /// 公開の float 精度で現在と同じ時刻なら、進行中の遷移を解除し、時刻を変えずに true を返す。
        /// 異なる時刻で seconds が 0 なら SkipTo で飛ばす。Clock が無効、引数が非有限、または seconds が負なら false。
        bool TransitionClockToHours(double hours, double seconds);
        /// Clock が現在書き込む太陽・時刻と、天候の予定表が決める欄を返す。
        EnvironmentFieldMask GetClockDrivenFields() const;
        /// 手動の太陽を上書きの層で重ねる。Clock の太陽より勝つ。DiscontinuityId は進めない。
        void SetManualSunOverride(float altitudeDegrees, float azimuthDegrees);
        /// 手動の太陽の上書きを外す。
        void ClearManualSunOverride();

        void SetTarget(const EnvironmentTarget& target);
        /// プリセットの根を設定する。無効中も受け付け、有効・無効の切り替え後も保持する。空なら作業ディレクトリを使う。
        void SetPresetRoot(const Container::String& rootDirectory);
        /// SetPresetRoot で設定した根を返す。空なら作業ディレクトリを使う。
        /// SetPresetLocation で選んだ資産のルートを置き場にしたときも空を返すので、置き場は GetPresetLocation で見る。
        const Container::String& GetPresetRoot() const;
        /// プリセットと環境データの置き場を設定する。選んだ資産のルートから読むときは
        /// EnvironmentDataLocation::FromRuntimePaths を渡す。無効中も受け付け、有効・無効の切り替え後も保持する。
        void SetPresetLocation(const EnvironmentDataLocation& location);
        /// プリセットと環境データの置き場を返す。
        const EnvironmentDataLocation& GetPresetLocation() const;
        /// 名前のプリセットを読み、遷移の目標として SetTarget へ渡す。DiscontinuityId は進めない。
        bool ApplyPreset(const Container::String& name);
        void SetImmediate(const EnvironmentTarget& target);
        void SnapToTarget();
        /// JSON から読んだ状態（FromJson）を当てる口。DiscontinuityId を 1 進める。
        void LoadState(const EnvironmentState& state);
        void SkipTime(double seconds);
        /// ゲーム時刻を T（秒）まで飛ばす。T が今以下・非有限なら何もしない。飛ばす長さは MaxSkipSeconds で挟む。
        /// Clock では天候を T の値にし、濡れを予定表の雨量で復元する。DiscontinuityId を 1 進め、OnChanged（TimeSkipped）と
        /// OnTimeSkipped をそれぞれ 1 回呼ぶ。暗転などの画面の演出は呼ぶ側が受け持つ。
        void SkipTo(double gameTimeSeconds);
        void Tick(float worldDeltaSeconds);

        /// 上書きの層を掛けた後の状態。読み手はこれを読む。
        const EnvironmentState& GetState() const;
        /// 上書きの層を掛ける前の状態。
        const EnvironmentState& GetBaseState() const;
        const EnvironmentSceneBase& GetSceneBase() const;
        /// 現在の雨の調整値を返す。
        const Rendering::RainTuning& GetRainTuning() const;
        /// 上書きの層を掛けた状態を場面の土台へ重ね、霧の密度に雨の増分を足した描画用の値。
        EnvironmentResolved Resolve() const;

        bool PushOverride(EnvironmentOverrideScope scope, const EnvironmentTarget& target);
        bool PopOverride(EnvironmentOverrideScope scope);

        void PublishTo(Rendering::RenderWorld& renderWorld);

        /// 有効で雨量 > 0 の間だけ近距離の雨の効果のインスタンスを 1 つ持ち、
        /// 雨量・風・調整値と草の密度から求めた値と、着水・滴りの確率を変わったときに渡す。
        /// 雨量 0・無効・効果が読めないときは破棄する。毎フレーム PublishTo の後に呼ぶ。
        void UpdateRainNear(Particle::VfxEffectSystem& effects);

        /// 状態を変える命令のたびに、変化の種類と上書き後の状態を通知する。
        MulticastDelegate<EEnvironmentChange, const EnvironmentState&>& OnChanged();
        /// 時刻を飛ばしたあとに、飛ばす前と後のゲーム時刻（秒）を通知する。履歴を切る印ではない（印は DiscontinuityId）。
        MulticastDelegate<double, double>& OnTimeSkipped();

    private:
        enum class RainNearParameter : uint32_t
        {
            BoxHalfWidth,
            BoxHeight,
            VelocityMin,
            VelocityMax,
            Color,
            Size,
            Acceleration,
            Fraction,
            Shutter,
            FadeDistance,
            HeightFieldChildProbability,
            DepthChildProbability,
            ShelterChildProbability,
            ShelterMinClearance,
            Count
        };

        struct RainNearParameterState
        {
            Particle::VfxValue Value;
            bool bSent = false;
        };

        struct RainNearModules
        {
            uint32_t Box = 0;
            uint32_t Velocity = 0;
            uint32_t Color = 0;
            uint32_t Size = 0;
            uint32_t Acceleration = 0;
            uint32_t Wind = 0;
            uint32_t Activation = 0;
            uint32_t Renderer = 0;
            uint32_t HeightField = 0;
            uint32_t Depth = 0;
        };

        struct FieldTransition
        {
            bool bActive = false;
            float From = 0.0f;
            float To = 0.0f;
            uint64_t StartStep = 0;
            float DurationSeconds = 0.0f;
            ETransitionCurve Curve = ETransitionCurve::SmoothStep;
        };

        struct ClockTransition
        {
            uint64_t TotalNanoseconds = 0;
            uint64_t AppliedNanoseconds = 0;
            double DurationSeconds = 0.0;
            double ElapsedSeconds = 0.0;
        };

        struct OverrideEntry
        {
            EnvironmentOverrideScope Scope;
            EnvironmentTarget Target;
        };

        bool LoadRainNearEffect(Container::String& error);
        void SetRainNearParameter(Particle::VfxEffectSystem& effects, RainNearParameter parameter,
            uint32_t moduleIndex, const char* name, const Particle::VfxValue& value);
        void LoadClockData();
        void RebuildWeatherTrack();
        static float ToPublicClockHours(double wrappedHours);
        void ApplyClock();
        void ApplyClockSun();
        bool EvaluateClockWeather(double gameTimeSeconds, EnvironmentTarget& outTarget) const;
        float ScheduledRainAt(double gameTimeSeconds) const;
        float RestoreClockWetness(double windowStartSeconds, double endSeconds, float startWetness) const;
        void SkipBy(double seconds);
        void ClearTransitions();
        float EvaluateField(EEnvironmentField field, uint64_t step) const;
        void RefreshFields();
        void RebuildEffective();
        void StepOnce();
        void AdvanceNanoseconds(uint64_t nanoseconds);
        void AdvanceClockWithoutSteps(uint64_t nanoseconds);
        void AdvanceClockTransition(double worldDeltaSeconds);
        void Notify(EEnvironmentChange change);

        bool m_bEnabled = false;
        bool m_bRestorePending = false;
        bool m_bRainTuningPublishPending = false;
        Rendering::RainTuning m_RainTuning = Rendering::MakeDefaultRainTuning();
        RainSplashBudgetSettings m_RainSplashBudget = MakeDefaultRainSplashBudgetSettings();
        Particle::VfxEffectAsset m_RainNearAsset;
        RainNearModules m_RainNearModules;
        Particle::VfxEffectHandle m_RainNearHandle;
        RainNearParameterState m_RainNearParameters[static_cast<uint32_t>(RainNearParameter::Count)];
        uint32_t m_RainNearParticleCount = 0;
        float m_RainSplashLifetimeSeconds = 0.0f;
        float m_RainNearGrassDensity = 0.0f;
        float m_RainNearWindCoupling = 0.0f;
        float m_RainNearWindScale = 0.0f;
        bool m_bRainNearAssetReady = false;
        bool m_bRainNearRecreatePending = false;
        bool m_bRainNearCreateWarning = false;
        bool m_bRainNearParameterWarning = false;
        /// プリセットと環境データの置き場。既定は作業ディレクトリ。
        EnvironmentDataLocation m_PresetLocation;
        SunPathSettings m_SunPath;
        NightLightSettings m_NightLight;
        WeatherScheduleSettings m_WeatherSchedule;
        Container::VariableArray<EnvironmentTarget> m_WeatherPresets;
        WeatherTrack m_WeatherTrack;
        bool m_bWeatherReady = false;
        EnvironmentSceneBase m_SceneBase;
        EnvironmentState m_BaseState;
        EnvironmentState m_EffectiveState;
        uint64_t m_TotalNanoseconds = 0;
        uint64_t m_StepCount = 0;
        FieldTransition m_Transitions[EnvironmentFieldCount] = {};
        ClockTransition m_ClockTransition;
#if NORVES_BUILD_DEVELOPMENT
        static constexpr EnvironmentOverrideScope TuningWeatherOverrideScope = 0xE17E0007u;

        // 登録簿が借りる値は解除まで同じ場所に置く。
        struct TuningState
        {
            Debug::TuningGroup* pEnvironment = nullptr;
            Debug::TuningGroup* pRain = nullptr;
            Debug::TuningGroup* pSplash = nullptr;
            bool bClockHeld = false;
            float ClockHours = 0.0f;
            bool bWeatherHeld = false;
            EnvironmentState Weather;
            Rendering::RainTuning Rain;
            RainSplashBudgetSettings Splash;
        };

        void RegisterTuning(const Container::String& rainTuningPath, const Container::String& rainSplashBudgetPath);
        void UnregisterTuning();
        void SyncEnvironmentTuning();
        bool ApplyEnvironmentTuning();

        uint64_t m_TuningRegistrationSerial = 0;
        TuningState m_Tuning;
        bool m_bClockHeld = false;
        float m_HeldClockHours = 0.0f;
#endif
        Container::VariableArray<OverrideEntry> m_Overrides;
        MulticastDelegate<EEnvironmentChange, const EnvironmentState&> m_OnChanged;
        MulticastDelegate<double, double> m_OnTimeSkipped;
    };
} // namespace NorvesLib::Core::Environment
