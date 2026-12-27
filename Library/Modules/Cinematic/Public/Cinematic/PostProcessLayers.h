// GameThread 専用。Base → Weather → Shot（最上段）の順に重ね、全部空なら bValid=false を返す。
// Advance で場所の表をホットリロードし、入退場の通知に応じて最上段の場所の基盤を設定・解除する。
#pragma once

#include "Cinematic/PostProcessLocationGameMode.h"
#include "Cinematic/PostProcessWeatherMap.h"
#include "Container/PointerTypes.h"
#include "Container/String.h"
#include "Container/StringView.h"
#include "Container/VariableArray.h"
#include "GameMode/GameModeId.h"
#include "Rendering/PostProcessProfile.h"

namespace NorvesLib::Modules::Cinematic
{
    /// GameThread 専用。Base → Weather → Shot の順に合成し、ショットを最上段に置く。
    /// レイヤーが全部空なら出力は bValid=false になる。
    /// Advance で場所の表をホットリロードし、入退場時と表の更新時に、
    /// 表に載っている最上段のモードに合わせて基盤を設定・解除する。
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
        /// GameThread 専用。未登録の名前は読み込みを開始し、最新の読み込みに成功したときだけ値を返す。
        /// レイヤーの割り当てと遷移は変えない。取得できなければ outProfile は変更しない。
        bool TryGetProfile(Core::Container::AnsiStringView name, Core::Rendering::PostProcessProfile& outProfile);
        bool SetBaseProfile(Core::Container::AnsiStringView name, float seconds);
        void ClearBaseProfile(float seconds);
        /// 入場したモードを末尾に積み、場所の基盤を指定し直す。
        void EnterLocation(Core::GameMode::GameModeId mode);
        /// 退場したモードと同じ ID を末尾から探して 1 件だけ除き、残ったモードに合わせて基盤を更新する。
        void LeaveLocation(Core::GameMode::GameModeId mode);
        /// 再開したモードが並びに無ければ末尾に積み、場所の基盤を指定し直す。
        void ResumeLocation(Core::GameMode::GameModeId mode);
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

        void ResetLocationTracker();
        /// 新しい場所の表を正常に読み込んだときだけ true を返す。
        bool PollLocationTable(double deltaSeconds);
        /// 入場・再開時は同名のプロファイルも明示的に指定し直す。
        void ReapplyLocation(bool bExplicit);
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
        // 場所の表の変更を追跡し、最後に正常に読めた表を保つ。
        Core::Container::TUniquePtr<Core::Asset::TextAssetReloadTracker> m_LocationTracker;
        PostProcessLocationTable m_LocationTable;
        bool m_bLocationReadFailed = false; // 読み込み失敗が続く間は最初の 1 回だけ警告する。
        Core::Container::VariableArray<Core::GameMode::GameModeId> m_LocationModes; // 入場順。末尾が最上段。
        Core::Container::AnsiString m_LocationProfile; // 空なら場所が設定した基盤はない。
        Core::GameMode::GameModeId m_LocationOwner{}; // 基盤を置いたモード。m_LocationProfile が空でないときだけ有効。
        float m_LocationBlendSeconds = 0.0f; // 場所の基盤を外すときの遷移時間。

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
