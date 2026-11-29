// GameThread 専用。Base → Weather → Shot（最上段）の順に重ね、全部空なら bValid=false を返す。
#pragma once

#include "Cinematic/PostProcessWeatherMap.h"
#include "Container/PointerTypes.h"
#include "Container/String.h"
#include "Container/StringView.h"
#include "Container/VariableArray.h"
#include "Rendering/PostProcessProfile.h"

namespace NorvesLib::Modules::Cinematic
{
    /// GameThread 専用。Base → Weather → Shot の順に合成し、ショットを最上段に置く。
    /// レイヤーが全部空なら出力は bValid=false になる。
    class PostProcessLayers
    {
    public:
        PostProcessLayers();
        ~PostProcessLayers();
        PostProcessLayers(const PostProcessLayers&) = delete;
        PostProcessLayers& operator=(const PostProcessLayers&) = delete;

        /// 根を替えると読み込み元の追跡を捨てる。現在の値と遷移は保つ。
        void SetAssetRoot(const Core::Container::AnsiString& assetRoot);
        const Core::Container::AnsiString& GetAssetRoot() const;
        bool SetBaseProfile(Core::Container::AnsiStringView name, float seconds);
        void ClearBaseProfile(float seconds);
        bool SetWeatherProfile(Core::Container::AnsiStringView name, float weight, float seconds);
        void ClearWeather(float seconds);
        /// 環境入力をコピーする。nullptr なら天候を解除し、初回の指定までは手動の天候を保つ。
        void SetWeatherInputs(const PostProcessWeatherInputs* inputs);
        void SetWeatherTint(const float shadowTint[3]);
        void ClearWeatherTint();
        void SetShotOverride(const Core::Rendering::PostProcessProfile& profile, float seconds, Core::Rendering::PostProcessBlendCurve curve,
            bool bForceSnapOnCut = false);
        void ClearShotOverride(float seconds, Core::Rendering::PostProcessBlendCurve curve);
        void Advance(float unscaledDt);
        const Core::Rendering::PostProcessSettings& GetOutput() const;
        bool IsLayerActive(Core::Rendering::PostProcessLayer layer) const;
        bool HasActiveLayer() const;
        /// 資産の根を保ち、レイヤー・色合わせ・読み込み元を初期化する。
        void Reset();

    private:
        using Layer = Core::Rendering::PostProcessLayer;
        using Curve = Core::Rendering::PostProcessBlendCurve;
        using Profile = Core::Rendering::PostProcessProfile;

        enum class WeatherInputState { Unset, Disabled, Enabled };

        struct NamedSource
        {
            Core::Container::AnsiString Name;
            Core::Rendering::PostProcessProfileSource Source;
        };

        struct LayerTarget
        {
            NamedSource* Source = nullptr;
            Profile Original; // 色合わせを載せる前の目標。資産の根を替えても保持する。
            bool bAssigned = false; // 解除の遷移を始めた時点で false にする。
            double Remaining = 0.0;
            Curve BlendCurve = Curve::SmoothStep;
        };

        void ResetWeatherMapSource();
        /// 天候表を適用し、このフレームで既に読み込みを確認した候補を返す。
        NamedSource* UpdateWeatherFromMap(float dt);
        NamedSource* FindOrLoad(Core::Container::AnsiStringView name, bool* bCreated = nullptr);
        LayerTarget& Target(Layer layer);
        bool SetNamedProfile(Layer layer, Core::Container::AnsiStringView name, float seconds);
        /// 検証済みの読み込み元をレイヤーに割り当て、指定した秒数で遷移する。
        void AssignNamedProfile(Layer layer, NamedSource* source, float seconds);
        void ApplyTarget(Layer layer);
        void ClearTarget(Layer layer, float seconds, Curve curve);

        Core::Container::AnsiString m_AssetRoot;
        PostProcessWeatherMapSource m_WeatherMapSource;
        PostProcessWeatherInputs m_WeatherInputs;
        WeatherInputState m_WeatherInputState = WeatherInputState::Unset;
        Core::Container::VariableArray<Core::Container::AnsiString> m_InvalidWeatherProfiles;
        Core::Container::VariableArray<Core::Container::TUniquePtr<NamedSource>> m_Sources;
        NamedSource* m_PendingWeather = nullptr; // 天候表で選ばれ、正常に読めるのを待っている候補。
        Core::Rendering::PostProcessProfileMixer m_Mixer;
        LayerTarget m_Targets[static_cast<unsigned>(Layer::Count)];
        float m_ShadowTint[3] = {1.0f, 1.0f, 1.0f};
        bool m_bHasWeatherTint = false;
    };
}
