// 風の時刻を管理し、気象、風、リスナー位置、足元の草から環境音の標本を作る。
#pragma once

#include "Audio/AmbienceMixer.h"
#include "Math/Vector3.h"
#include "Object/EntityHandle.h"
#include "Rendering/Wind.h"

#include <cstdint>

namespace NorvesLib::Core::Engine
{
    class Engine;
}

namespace NorvesLib::Core::Environment
{
    class EnvironmentSystem;
}

namespace NorvesLib::Core::Vegetation
{
    class GrassField;
}

namespace Game::Gameplay::Audio
{
    namespace AudioModule = NorvesLib::Modules::Audio;

    /// 位置はワールド座標。気象、場面の風、草の場は標本を作る間だけ借りる。
    struct AmbienceEnvironmentInputs
    {
        const NorvesLib::Core::Environment::EnvironmentSystem* Environment = nullptr;
        const NorvesLib::Core::Vegetation::GrassField* GrassField = nullptr;
        NorvesLib::Math::Vector3 ListenerPosition{};
        bool bHasListener = false;
        NorvesLib::Math::Vector3 GrassProbePosition{};
        bool bHasGrassProbe = false;
        double GameTimeSeconds = 0.0;
        const NorvesLib::Core::Rendering::WindParameters* SceneWind = nullptr; ///< 気象が無効なときに使う場面の風。null なら風なし。
    };

    /// 気象が無いか無効なら、雨量・濡れ・雲量・霧・時刻は 0 とし、風には場面の風 SceneWind を使う。
    /// 草の密度は気象の有無にかかわらず足元で求める。
    /// 樹冠の密度は未実装で、屋内度はゾーンが上書きするため、どちらも 0 を返す。
    [[nodiscard]] AudioModule::AudioEnvironmentSample BuildAmbienceEnvironmentSample(const AmbienceEnvironmentInputs& inputs);

    /// GameThread 専用。環境音の入力元がない間も風の時刻を進める。
    class AmbienceWindClock final
    {
    public:
        explicit AmbienceWindClock(NorvesLib::Core::Engine::Engine& engine);

        /// 描画と起点をそろえるには、最初のフレームから毎回、シミュレーション後に呼ぶ。
        /// SampleEnvironment からも呼ぶが、同じシミュレーションの通し番号では一度だけ進める。
        void Update();
        [[nodiscard]] double GetSeconds() const { return m_GameTimeSeconds; }

    private:
        NorvesLib::Core::Engine::Engine& m_Engine;
        uint64_t m_LastSimulationSerial = 0;
        double m_GameTimeSeconds = 0.0;
    };

    /// GameThread 専用。持ち主は Engine と風の時計を入力元より長く生かす。
    class AmbienceEnvironmentSource final : public AudioModule::IAudioEnvironmentSource
    {
    public:
        AmbienceEnvironmentSource(NorvesLib::Core::Engine::Engine& engine, AmbienceWindClock& clock);
        void SetGrassProbe(NorvesLib::Core::EntityHandle entity);
        void ClearGrassProbe();

        /// 気象が無効なら場面の風（RenderingCoordinator::GetWindParameters()）を使う。
        /// 風速と突風は音声モジュールが解決したリスナーの位置で求める。
        /// 位置を取得できないときはメインカメラの位置を使い、カメラも無効なら原点を使う。
        [[nodiscard]] AudioModule::AudioEnvironmentSample SampleEnvironment() const override;

    private:
        // 同じ非数値で毎回解決し直さないよう、正規化前の値をビット列で比較する。
        struct WindInputs
        {
            uint32_t StateBits[3];
            uint32_t SceneBits[3];
            bool bEnabled;
            bool operator==(const WindInputs&) const = default;
        };

        NorvesLib::Core::Engine::Engine& m_Engine;
        AmbienceWindClock& m_Clock;
        NorvesLib::Core::EntityHandle m_GrassProbe;
        mutable WindInputs m_CachedInputs{};
        mutable NorvesLib::Core::Rendering::WindParameters m_CachedWind;
        mutable bool m_bHasCachedWind = false;
    };
} // 名前空間 Game::Gameplay::Audio
