// 地図のデータと画面をまとめて保持し、ゲーム側から更新する窓口を定義する。
#pragma once

#include "Container/PointerTypes.h"
#include "Container/StringView.h"
#include "Delegate/Delegate.h"
#include "GameMode/GameModeId.h"
#include "UI/Map/MapAccess.h"
#include "UI/Map/MapDummyTexture.h"
#include "UI/Map/MapMarkerSceneSource.h"
#include "UI/Map/MapScreen.h"
#include "UI/Map/MapTilePyramid.h"
#include "UI/Map/MapWorldSources.h"
#include "UI/Map/MiniMapWidget.h"
#include <cstdint>

namespace NorvesLib::Core::Engine
{
    class Engine;
} // namespace NorvesLib::Core::Engine

namespace Game::UI::Map
{
    // Assets からの相対パスを返す。地域の指定がないシーンでは空にする。
    Container::String ResolveMapRegionForScene(Container::AnsiStringView sceneId);

    // モードに対応するシーンの地域を返す。ランチャーなど、地域がない場合は空にする。
    Container::String ResolveMapRegionForGameMode(NorvesLib::Core::GameMode::GameModeId mode);

    struct MapRuntimeSettings
    {
        double RevealIntervalSeconds = 0.5;
        double RevealRadiusMeters = 40.0;
        double EnemyRefreshIntervalSeconds = 0.5;
        double SceneRefreshIntervalSeconds = 2.0;
        MapDummyDesc Dummy;
        MapScreenSettings Screen;
        MiniMapSettings MiniMap;
    };

    struct MapSmokeOptions
    {
        bool bEnabled = false;
        // 成功時に自分で終了を要求するか。撮影側に終了を任せるときは false。
        // 失敗時は常に終了コード 1 を要求する。
        bool bExitWhenDone = true;
        uint32_t SettleFrames = 30;    // 地図が最前面に来てから経路を発見するまでのフレーム数。
        uint32_t TimeoutFrames = 1800; // シーンの準備ができてから、確認を終えるまでの上限のフレーム数。
        // 最初にランチャー以外のモードに入ってから、シーンの準備ができるまで待つ上限のフレーム数。
        uint32_t SceneReadyTimeoutFrames = 36000;
    };

    // GameThread 専用。GameApplicationHandler が値で持ち、エンジンの終了前に Detach する。
    class MapRuntime
    {
    public:
        MapRuntime();
        ~MapRuntime();
        MapRuntime(const MapRuntime&) = delete;
        MapRuntime& operator=(const MapRuntime&) = delete;

        // mapAssetDir は「Maps/<地域>」。空の場合や変換・画像を読めない場合は格子の地図を使う。
        bool Attach(NorvesLib::Core::Engine::Engine& engine, const Container::String& mapAssetDir,
                    const MapRuntimeSettings& settings = {});
        void Detach();
        bool IsAttached() const { return m_Engine != nullptr; }

        /// プレイを作り直すとき、前のシーンの敵が World から外れた後に呼ぶ。
        /// 敵の番号を振り直しても、発見済みの印は残る。
        void ResetEnemyMarkerIds();

        /// 地域の地図を取り付け、格子とマーカーがそろったときだけ true を返す。
        /// ダミーの地図での発見は、地域の地図の保存値と混ざらないように保存しない。
        bool HasSavableProgress() const { return m_bOwnsProgress; }

        /// 取り外しやダミーの地図への切り替えで、保存対象の格子を捨てる直前に呼ぶ処理を設定する。
        void SetProgressWriteBack(NorvesLib::Core::Delegate<void> writeBack);

        // Attach の前後どちらでも設定できる。
        void ConfigureSmoke(const MapSmokeOptions& options);
        // ランチャー以外の GameMode の Enter が Succeeded を返した後に呼ぶ。地図の確認はこの後から数える。
        void NotifySceneModeEntered();
        // ランチャー以外の GameMode を作れなかったとき、または Enter が Failed を返したときに呼ぶ。
        // 地図の確認が未完了なら、地図を開かずに失敗で終える。
        void NotifySceneModeEnterFailed();
        // 地図の確認が有効で結果がまだ出ていない間は true。ハンドラはこの間、撮影の開始と終了を待たせる。
        bool IsHoldingEngineCapture() const { return m_SmokeOptions.bEnabled && !m_Smoke.bDone; }
        void Tick(float realDeltaSeconds, bool bSceneReady);

        bool OpenMap();
        void CloseMap();
        bool IsMapOpen() const;
        bool IsTextureReady() const;
        MapOpenContext& GetOpenContext() { return m_OpenContext; }
        MapScreen& GetScreen() { return m_Screen; }
        DiscoveredGrid& GetGrid() { return m_Grid; }
        MapMarkerRegistry& GetMarkers() { return m_Markers; }
        const MapProjection& GetProjection() const { return m_Projection; }

        // 地図を取り付け直しても補う印を保持する。シーンを離れるときは空の一覧を渡す。
        void SetRetainedSceneMarkers(Container::VariableArray<MapMarkerDesc> markers);

        // 世界の矩形の最小の角から最大の角までを発見し、新たに発見したセル数を返す。
        uint32_t RevealSmokePath();

    private:
        struct Lifetime
        {
            MapRuntime* Owner = nullptr;
            uint64_t Generation = 0;
        };

        struct SmokeState
        {
            uint64_t Frames = 0;     // 最初のシーンのモードに入ってからのフレーム数。
            uint64_t ReadyFrame = 0; // シーンの準備完了を最初に確認した時点の Frames。
            uint64_t TopFrame = 0;
            bool bDone = false;
        };

        bool RequestTexture(const Container::String& mapAssetDir);
        void ApplyPendingFallback();
        void UpdateScreenSources();
        void TickSmoke(bool bSceneReady);
        void FinishSmoke(const char* failureReason);

        NorvesLib::Core::Engine::Engine* m_Engine = nullptr;
        Container::TSharedPtr<Lifetime> m_Lifetime;
        Container::AnsiString m_MiniMapChannel;
        MapRuntimeSettings m_Settings;
        MapProjection m_Projection;
        DiscoveredGrid m_Grid;
        MapMarkerRegistry m_Markers;
        MapMarkerSceneSource m_Scene;
        MapEnemySource m_Enemies;
        MapBoardTexture m_Texture;
        MapTilePyramid m_Tiles;
        bool m_bDummy = false;
        bool m_bFallbackPending = false;
        bool m_bOwnsProgress = false;
        NorvesLib::Core::Delegate<void> m_ProgressWriteBack;

        MapOpenContext m_OpenContext;
        MapScreen m_Screen;
        MiniMapWidget m_MiniMap;
        bool m_bPushPending = false;
        double m_RevealElapsed = 0.0;
        double m_EnemyElapsed = 0.0;
        double m_SceneElapsed = 0.0;
        bool m_bSceneModeEntered = false;
        MapSmokeOptions m_SmokeOptions;
        SmokeState m_Smoke;
    };
} // namespace Game::UI::Map
