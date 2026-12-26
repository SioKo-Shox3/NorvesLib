// 地図の準備と解放、毎フレームの更新、決めた経路の発見による動作確認を行う。
#include "UI/Map/MapRuntime.h"

#include "Asset/AssetFileReader.h"
#include "Asset/AssetSystem.h"
#include "Engine/Engine.h"
#include "Input/GameInputActions.h"
#include "Logging/LogMacros.h"
#include "Rendering/RenderResources.h"
#include "Scenes/SceneCatalog.h"
#include "UI/UiSystem.h"
#include <cmath>
#include <utility>

namespace Game::UI::Map
{
    namespace
    {
        namespace Rendering = NorvesLib::Core::Rendering;

        bool LoadMapTransform(NorvesLib::Core::Engine::Engine& engine, const Container::String& mapAssetDir,
                              MapProjection& projection)
        {
            const auto assets = engine.GetTerrainSystem().GetAssetSystem();
            if (assets)
            {
                const Container::String path = "Assets/" + mapAssetDir + "/map_transform.json";
                const auto resolved = assets->ResolveAsset(Container::AnsiStringView(path.data(), path.size()),
                                                           NorvesLib::Core::Asset::AssetKind::Raw);
                if (resolved.Succeeded())
                {
                    const auto bytes = resolved.Blob.GetSpan();
                    size_t offset = 0;
                    if (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF)
                    {
                        offset = 3;
                    }
                    Container::String text;
                    if (bytes.size() > offset)
                    {
                        text.append(reinterpret_cast<const char*>(bytes.data() + offset), bytes.size() - offset);
                    }
                    Container::String error;
                    if (!projection.LoadFromJsonText(text, &error))
                    {
                        LOG_WARNING("地図の座標変換の JSON を読み込めませんでした。 path=%s error=%s",
                                    path.c_str(), error.c_str());
                        return false;
                    }
                    LOG_INFO("MAP_RUNTIME transform=%s", resolved.UsedCooked() ? "cooked" : "loose");
                    return true;
                }
                LOG_INFO("AssetSystem で地図の座標変換を解決できないため、展開済みのファイルを読みます。"
                         " path=%s status=%u reason=%s",
                         path.c_str(), static_cast<uint32_t>(resolved.Status), resolved.Reason.c_str());
            }

            if (!projection.LoadFromAsset(mapAssetDir + "/map_transform.json")) return false;
            LOG_INFO("MAP_RUNTIME transform=%s", "file");
            return true;
        }

        void LoadMapTiles(NorvesLib::Core::Engine::Engine& engine, const Container::String& mapAssetDir,
                          MapTilePyramid& tiles)
        {
            namespace Asset = NorvesLib::Core::Asset;
            const Container::String relative = mapAssetDir + "/map_tiles.json";
            const Container::String path = "Assets/" + relative;
            Asset::AssetBlob blob;
            const auto assets = engine.GetTerrainSystem().GetAssetSystem();
            if (assets)
            {
                const auto resolved = assets->ResolveAsset(Container::AnsiStringView(path.data(), path.size()),
                                                           Asset::AssetKind::Raw);
                if (resolved.Succeeded())
                {
                    blob = resolved.Blob;
                }
                else if (resolved.LooseReadStatus != Asset::AssetReadStatus::FileNotFound &&
                         resolved.PackageReadStatus != Asset::AssetReadStatus::FileNotFound)
                {
                    LOG_WARNING("地図のタイル目録を解決できないため、展開済みのファイルを探します。 path=%s reason=%s",
                                path.c_str(), resolved.Reason.c_str());
                }
            }
            if (!blob.IsValid())
            {
                const auto file = Asset::AssetFileReader().Read(Container::AnsiStringView(relative.data(), relative.size()));
                if (!file.Succeeded())
                {
                    if (file.Status == Asset::AssetReadStatus::FileNotFound)
                    {
                        LOG_INFO("地図のタイル目録がないため、縮小版だけを使います。 path=%s", path.c_str());
                    }
                    else
                    {
                        LOG_WARNING("地図のタイル目録を読めないため、縮小版だけを使います。 path=%s reason=%s",
                                    path.c_str(), file.Reason.c_str());
                    }
                    return;
                }
                blob = file.Blob;
            }

            Container::String text;
            if (!blob.IsEmpty())
            {
                text.append(reinterpret_cast<const char*>(blob.GetData()), blob.GetSize());
            }
            Container::String error;
            if (!tiles.LoadFromJsonText(text, &error))
            {
                LOG_WARNING("地図のタイル目録が不正なため、縮小版だけを使います。 path=%s error=%s",
                            path.c_str(), error.c_str());
            }
            else if (mapAssetDir != "Maps/" + tiles.GetRegion())
            {
                LOG_WARNING("地図とタイル目録の地域が違うため、縮小版だけを使います。 path=%s region=%s",
                            path.c_str(), tiles.GetRegion().c_str());
                tiles.Clear();
            }
        }

        // 長いフレームでも同じ位置の処理は一度にまとめ、次の間隔までの端数を残す。
        bool IsDue(double& elapsed, double dt, double interval)
        {
            elapsed += dt;
            if (elapsed < interval) return false;
            elapsed = interval > 0.0 ? std::fmod(elapsed, interval) : 0.0;
            return true;
        }
    } // namespace

    Container::String ResolveMapRegionForScene(Container::AnsiStringView sceneId)
    {
        if (!sceneId.empty() && sceneId == Container::AnsiStringView(Scenes::kGrasslandSceneId)) return "Maps/Grassland";
        return {};
    }

    Container::String ResolveMapRegionForGameMode(NorvesLib::Core::GameMode::GameModeId mode)
    {
        for (const auto& scene : Scenes::kSceneCatalog)
        {
            if (scene.Mode != mode) continue;
            auto region = ResolveMapRegionForScene(scene.Id);
            if (!region.empty()) return region;
        }
        return {};
    }

    MapRuntime::MapRuntime()
        : m_Lifetime(Container::MakeShared<Lifetime>())
    {
    }

    MapRuntime::~MapRuntime()
    {
        Detach();
    }

    void MapRuntime::SetProgressWriteBack(NorvesLib::Core::Delegate<void> writeBack)
    {
        m_ProgressWriteBack = std::move(writeBack);
    }

    void MapRuntime::SetRetainedSceneMarkers(Container::VariableArray<MapMarkerDesc> markers)
    {
        if (m_Scene.SetRetainedMarkers(std::move(markers)) && IsAttached())
        {
            m_Markers.RefreshFrom(m_Scene);
        }
    }

    bool MapRuntime::Attach(NorvesLib::Core::Engine::Engine& engine, const Container::String& mapAssetDir,
                            const MapRuntimeSettings& settings)
    {
        Detach();
        m_Engine = &engine;
        m_Settings = settings;
        // 設定のチャンネル名はビューなので、呼び出し側の文字列が消えても使えるようにする。
        m_MiniMapChannel = Container::AnsiString(settings.MiniMap.Channel);
        m_Settings.MiniMap.Channel = {m_MiniMapChannel.data(), m_MiniMapChannel.size()};
        m_Smoke = {};
        m_RevealElapsed = m_EnemyElapsed = m_SceneElapsed = 0.0;

        m_bDummy = mapAssetDir.empty() || !LoadMapTransform(engine, mapAssetDir, m_Projection);
        if (m_bDummy)
        {
            LOG_INFO("地図の画像が無いのでダミーの地図を使います。");
            if (!m_Projection.SetTransform(MakeDummyMapTransform(settings.Dummy)))
            {
                LOG_ERROR("ダミーの地図の座標変換が無効です。");
                Detach();
                if (m_SmokeOptions.bEnabled) FinishSmoke("attach_failed");
                return false;
            }
        }
        else
        {
            LoadMapTiles(engine, mapAssetDir, m_Tiles);
        }
        if (!m_Grid.Initialize(m_Projection.GetTransform()))
        {
            LOG_ERROR("地図の発見済みの格子を初期化できませんでした。");
            Detach();
            if (m_SmokeOptions.bEnabled) FinishSmoke("attach_failed");
            return false;
        }

        m_Markers = {};
        if (!m_Markers.LoadRulesFromAsset(MapMarkerRegistry::DefaultRulesAssetPath))
        {
            LOG_WARNING("地図のマーカーの表示規則を読み込めませんでした。");
        }
        m_Scene.SetWorld(&engine.GetWorld());
        m_Enemies.SetWorld(&engine.GetWorld());
        m_Markers.RefreshFrom(m_Scene);
        m_Markers.RefreshFrom(m_Enemies);
        m_Screen.Configure(settings.Screen);
        UpdateScreenSources();

        if (!RequestTexture(mapAssetDir))
        {
            if (m_bDummy)
            {
                LOG_ERROR("格子の地図のテクスチャの要求が受け付けられませんでした。");
                Detach();
                if (m_SmokeOptions.bEnabled) FinishSmoke("attach_failed");
                return false;
            }
            m_bFallbackPending = true;
        }
        ApplyPendingFallback();
        LOG_INFO("MAP_RUNTIME attached source=%s", m_bDummy ? "dummy" : "asset");
        m_bOwnsProgress = !m_bDummy;
        return true;
    }

    bool MapRuntime::RequestTexture(const Container::String& mapAssetDir)
    {
        auto& textures = m_Engine->GetRenderResources().Textures();
        m_Lifetime->Owner = this;
        // 作り直した後も、古い匿名テクスチャは要求を出した先に返す。
        const auto onReady = [life = m_Lifetime, generation = m_Lifetime->Generation, dummy = m_bDummy,
                              &textures](Rendering::TextureHandle handle)
        {
            if (!life->Owner || life->Generation != generation)
            {
                if (dummy && handle.IsValid()) textures.ReleaseTexture(handle);
                return;
            }
            if (!handle.IsValid())
            {
                // 要求中に呼ばれることもあるため、ここでは別のテクスチャを要求しない。
                if (dummy)
                {
                    LOG_ERROR("格子の地図のテクスチャを取得できませんでした。");
                }
                else
                {
                    life->Owner->m_bFallbackPending = true;
                }
                return;
            }
            life->Owner->m_Texture = {handle, textures.GetTextureClearSerial()};
            life->Owner->UpdateScreenSources();
        };
        if (m_bDummy)
        {
            return RequestDummyMapTexture(textures, m_Settings.Dummy, onReady) != 0;
        }
        // キャッシュにある場合はこの呼び出しの中で結果が届き、要求番号は 0 になる。
        const auto id = textures.LoadTextureAsync("Assets/" + mapAssetDir + "/Map.png", onReady,
                                                  Rendering::TextureColorEncoding::Srgb);
        return id != 0 || IsTextureReady();
    }

    void MapRuntime::ApplyPendingFallback()
    {
        if (!m_bFallbackPending) return;
        m_bFallbackPending = false;
        LOG_WARNING("MAP_RUNTIME fallback=dummy 地図の画像を取得できないため、格子の地図に切り替えます。");

        if (m_bOwnsProgress)
        {
            m_ProgressWriteBack.InvokeIfBound();
        }
        MapProjection projection;
        if (!projection.SetTransform(MakeDummyMapTransform(m_Settings.Dummy)) ||
            !m_Grid.Initialize(projection.GetTransform()))
        {
            LOG_ERROR("格子の地図の座標変換または発見済みの格子を初期化できませんでした。");
            return;
        }
        m_bOwnsProgress = false;
        m_Projection = projection;
        m_bDummy = true;
        m_Tiles.Clear();
        ++m_Lifetime->Generation;
        m_Texture = {};
        if (!RequestTexture({}))
        {
            LOG_ERROR("格子の地図のテクスチャの要求が受け付けられませんでした。");
        }
        UpdateScreenSources();
    }

    void MapRuntime::UpdateScreenSources()
    {
        MapScreenSources sources{&m_Projection, &m_Grid, &m_Markers, m_Texture, &m_Engine->GetInputSystem().GetState()};
        if (!m_bDummy && m_Tiles.HasLevels() && IsTextureReady())
        {
            sources.Tiles = &m_Tiles;
            sources.Textures = &m_Engine->GetRenderResources().Textures();
        }
        m_Screen.SetSources(sources);
    }

    void MapRuntime::Detach()
    {
        if (!IsAttached()) return;
        if (m_bOwnsProgress)
        {
            m_ProgressWriteBack.InvokeIfBound();
            m_bOwnsProgress = false;
        }

        // 積む要求だけが残っている場合も取り消す。
        m_Engine->GetUiSystem().GetScreenStack().RemoveNow(m_Screen);
        m_bPushPending = false;
        m_Screen.EndDestinationSelect();
        m_Screen.SetSources({});
        m_Tiles.Clear();
        m_bFallbackPending = false;
        m_Lifetime->Owner = nullptr;
        ++m_Lifetime->Generation;
        if (m_bDummy && m_Texture.Texture.IsValid())
        {
            m_Engine->GetRenderResources().Textures().ReleaseTexture(m_Texture.Texture);
        }
        m_Texture = {};
        m_Scene.SetWorld(nullptr);
        m_Enemies.SetWorld(nullptr);
        m_Engine = nullptr;
    }

    void MapRuntime::ResetEnemyMarkerIds()
    {
        m_Enemies.ResetMarkerIds();
        m_Markers.RemoveSource(MapEnemySource::SourceName);
    }

    bool MapRuntime::IsTextureReady() const
    {
        return IsAttached() && m_Texture.Texture.IsValid() &&
               m_Texture.TextureClearSerial == m_Engine->GetRenderResources().Textures().GetTextureClearSerial();
    }

    bool MapRuntime::IsMapOpen() const
    {
        return IsAttached() && (m_bPushPending || m_Engine->GetUiSystem().GetScreenStack().Contains(m_Screen));
    }

    bool MapRuntime::OpenMap()
    {
        if (!IsAttached()) return false;
        const auto check = CanOpenMap(m_OpenContext);
        if (!check.bCanOpen)
        {
            LOG_INFO("MAP_OPEN blocked reason=%s", check.ReasonKey.c_str());
            return false;
        }
        if (IsMapOpen()) return true;

        m_Screen.Configure(m_Settings.Screen);
        m_Engine->GetUiSystem().GetScreenStack().RequestPush(m_Screen);
        m_bPushPending = true;
        LOG_INFO("MAP_OPEN ok");
        return true;
    }

    void MapRuntime::CloseMap()
    {
        if (IsMapOpen()) m_Engine->GetUiSystem().GetScreenStack().RequestRemove(m_Screen);
    }

    void MapRuntime::Tick(float realDeltaSeconds, bool bSceneReady)
    {
        if (!IsAttached()) return;
        ApplyPendingFallback();
        const double dt = std::isfinite(realDeltaSeconds) && realDeltaSeconds > 0.0f ? realDeltaSeconds : 0.0;
        auto& ui = m_Engine->GetUiSystem();
        auto& stack = ui.GetScreenStack();
        const auto& channels = ui.GetHudChannels();
        // 前フレームの要求は UI が反映済み。ここから先は同じフレームの二重要求を防ぐ。
        m_bPushPending = false;
        const bool open = stack.Contains(m_Screen);
        const bool reveal = IsDue(m_RevealElapsed, dt, m_Settings.RevealIntervalSeconds);
        const bool enemyRefreshDue = IsDue(m_EnemyElapsed, dt, m_Settings.EnemyRefreshIntervalSeconds);
        MapPlayerPose pose;
        bool hasPlayer = false;
        if (open || reveal || MiniMapWidget::GetVisibleAlpha(channels, m_Settings.MiniMap) > 0.0f)
        {
            hasPlayer = FindMapPlayerPose(m_Engine->GetWorld(), pose);
            if (hasPlayer)
            {
                m_Markers.SetPlayer(pose.WorldX, pose.WorldZ, pose.YawDegrees);
                if (reveal)
                {
                    m_Grid.Reveal(pose.WorldX, pose.WorldZ, m_Settings.RevealRadiusMeters);
                    // 移動中の敵を前回の位置で発見しないよう、判定直前に位置を更新する。
                    m_Markers.RefreshFrom(m_Enemies);
                    m_Markers.UpdateDiscovery(pose.WorldX, pose.WorldZ);
                }
            }
            else
            {
                m_Markers.ClearPlayer();
            }
        }
        if (enemyRefreshDue && !(reveal && hasPlayer)) m_Markers.RefreshFrom(m_Enemies);
        if (IsDue(m_SceneElapsed, dt, m_Settings.SceneRefreshIntervalSeconds)) m_Markers.RefreshFrom(m_Scene);

        if (!open && !stack.IsModalOpen())
        {
            const auto action = m_Engine->GetInputMapper().GetAction(InputActions::GameplayContext, InputActions::Map);
            if (action.Valid && action.Active && action.Button.Pressed) OpenMap();
        }
        if (open && m_Screen.ConsumeCloseRequest()) CloseMap();

        if (!IsMapOpen() && IsTextureReady())
        {
            m_MiniMap.Draw(ui.MakeWidgetContext(), channels, m_Projection, m_Texture, hasPlayer ? &pose : nullptr,
                           m_Settings.MiniMap);
        }
        if (m_SmokeOptions.bEnabled && !m_Smoke.bDone) TickSmoke(bSceneReady);
    }

    uint32_t MapRuntime::RevealSmokePath()
    {
        const double radius = m_Settings.RevealRadiusMeters;
        if (!IsAttached() || !std::isfinite(radius) || radius <= 0.0) return 0;

        const auto& world = m_Projection.GetTransform();
        const double dx = world.WorldMaxX - world.WorldMinX;
        const double dz = world.WorldMaxZ - world.WorldMinZ;
        const double length = std::hypot(dx, dz);
        const double steps = std::ceil(length / radius);
        if (!std::isfinite(steps) || steps > UINT32_MAX) return 0;

        uint32_t added = 0;
        for (uint32_t i = 0; i < steps; ++i)
        {
            const double t = i * radius / length;
            added += m_Grid.Reveal(world.WorldMinX + dx * t, world.WorldMinZ + dz * t, radius);
        }
        // 最後の区間が半径より短くても終点を含める。
        return added + m_Grid.Reveal(world.WorldMaxX, world.WorldMaxZ, radius);
    }

    void MapRuntime::ConfigureSmoke(const MapSmokeOptions& options)
    {
        m_SmokeOptions = options;
        m_Smoke = {};
    }

    void MapRuntime::NotifySceneModeEntered()
    {
        m_bSceneModeEntered = true;
    }

    void MapRuntime::NotifySceneModeEnterFailed()
    {
        if (m_SmokeOptions.bEnabled && !m_Smoke.bDone) FinishSmoke("scene_enter_failed");
    }

    void MapRuntime::TickSmoke(bool bSceneReady)
    {
        // 最初の更新はシーンへの入場より先に来るので、モードに入るまで数えない。
        if (!m_bSceneModeEntered) return;
        ++m_Smoke.Frames;

        const auto& stack = m_Engine->GetUiSystem().GetScreenStack();
        if (m_Smoke.TopFrame == 0)
        {
            // 地図が最前面に来るまで毎フレーム準備を確かめ、準備中は地図を開かない。
            if (!bSceneReady)
            {
                // 一度も準備ができていなければ準備を待つ上限で、準備の後に戻ったなら準備からの上限で打ち切る。
                if (m_Smoke.ReadyFrame == 0)
                {
                    if (m_Smoke.Frames > m_SmokeOptions.SceneReadyTimeoutFrames) FinishSmoke("scene_not_ready");
                }
                else if (m_Smoke.Frames - m_Smoke.ReadyFrame > m_SmokeOptions.TimeoutFrames)
                {
                    FinishSmoke("timeout");
                }
                return;
            }
            if (m_Smoke.ReadyFrame == 0)
            {
                m_Smoke.ReadyFrame = m_Smoke.Frames;
                if (!m_Engine->GetUiSystem().IsInitialized())
                {
                    FinishSmoke("ui_uninitialized");
                    return;
                }
            }
        }
        if (m_Smoke.ReadyFrame != 0 && m_Smoke.Frames - m_Smoke.ReadyFrame > m_SmokeOptions.TimeoutFrames)
        {
            FinishSmoke("timeout");
            return;
        }

        if (m_Smoke.TopFrame == 0)
        {
            if (!IsTextureReady()) return;
            if (!IsMapOpen()) OpenMap();
            if (stack.GetTop() != &m_Screen) return;
            m_Smoke.TopFrame = m_Smoke.Frames;
        }
        if (m_Smoke.Frames - m_Smoke.TopFrame < m_SmokeOptions.SettleFrames) return;

        if (!stack.Contains(m_Screen))
        {
            FinishSmoke("closed");
            return;
        }
        if (m_Screen.GetLastMapBoardCount() == 0)
        {
            FinishSmoke("not_drawn");
            return;
        }
        RevealSmokePath();
        FinishSmoke(nullptr);
    }

    void MapRuntime::FinishSmoke(const char* failureReason)
    {
        if (m_Smoke.bDone) return;
        m_Smoke.bDone = true;
        const uint32_t revealed = m_Grid.CountRevealed();
        if (!failureReason && !revealed) failureReason = "unrevealed";
        if (failureReason)
        {
            LOG_ERROR("MAP_SMOKE=FAIL reason=%s", failureReason);
        }
        else
        {
            Container::VariableArray<MapMarkerView> visible;
            m_Markers.CollectVisible(visible);
            LOG_INFO("MAP_SMOKE=PASS revealed=%u markers=%zu texture=%s boards=%u", revealed, visible.size(),
                     m_bDummy ? "dummy" : "asset", m_Screen.GetLastMapBoardCount());
        }
        auto* engine = m_Engine ? m_Engine : NorvesLib::Core::Engine::GEngine;
        if (!engine) return;
        if (failureReason) engine->RequestExit(1);
        else if (m_SmokeOptions.bExitWhenDone) engine->RequestExit(0);
    }
} // namespace Game::UI::Map
