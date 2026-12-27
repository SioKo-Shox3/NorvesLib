#include "Engine/Engine.h"
#include "Engine/DisplaySettingsPolicy.h"
#include "Application/IApplication.h"
#include "Application/IWindow.h"
#include "Application/IApplicationHandler.h"
#include "Component/GhostPoseComponent.h"
#include "Component/GroundContactComponent.h"
#include "Component/FurCoatComponent.h"
#include "Component/HighlightComponent.h"
#include "Diagnostics/CrashHandlers.h"
#include "Logging/LogMacros.h"
#include "Module/ModuleRegistry.h"
#include "Platform/PlatformGraphics.h"
#include "RHI/IDevice.h"
#include "RHI/RHIErrors.h"
#include <cmath>
#include <cstring>

namespace NorvesLib::Core::Engine
{
    // 内部同期sinkは公開guardへ再入せず、開始済みの固定providerへだけ送る。
    class Engine::HapticsDeviceOutput final : public Input::IHapticsOutput
    {
    public:
        explicit HapticsDeviceOutput(Engine& engine) : m_Engine(engine)
        {
        }
        bool IsConnected(uint8_t slot) const noexcept override
        {
            return slot < Input::GamepadSlotCount && m_Engine.m_bInputDevicesStarted &&
                m_Engine.HasGamepadInputDevice() && m_Engine.m_InputSystem.GetState().GetGamepadState(slot).Connected;
        }
        bool SetVibration(uint8_t slot, float low, float high) noexcept override
        {
            if (!m_Engine.m_bInputDevicesStarted || slot >= Input::GamepadSlotCount)
            {
                return false;
            }
            for (auto& entry : m_Engine.m_InputDevices)
            {
                if (entry.bGamepadProvider && entry.bNeedsShutdown)
                {
                    return entry.Device->SetVibration(slot, low, high);
                }
            }
            return false;
        }
    private:
        Engine& m_Engine;
    };

    // グローバルエンジンインスタンスの実体
    Engine *GEngine = nullptr;

    Engine::Engine()
        : m_TerrainSurfaceProvider(m_TerrainSystem, m_SurfaceRegistry, m_EnvironmentSystem, m_Vegetation),
          m_VegetationSurfaceProvider(m_Vegetation, m_SurfaceRegistry, m_TerrainSystem, m_EnvironmentSystem),
          m_InputMapper(m_InputSystem.GetState()),
          m_InputDebugOverlay(m_InputSystem, m_InputRouter, m_InputMapper),
          m_InputRebindCapture(m_InputSystem, m_InputRouter, m_InputMapper)
    {
        (void)Component::WorldFieldInteractorComponent::StaticClass();
        // 静的ライブラリから型が落ちず、シーンの読み込みで名前から作れるように登録する。
        (void)Component::GroundContactComponent::StaticClass();
        (void)Component::FurCoatComponent::StaticClass();
        (void)Component::GhostPoseComponent::StaticClass();
        (void)Component::HighlightComponent::StaticClass();
        m_ScatterSystem.SetRenderWorld(&m_RenderWorld);
        // 物理モジュールの有無にかかわらず地形の高さを照会できるよう、生成時に結ぶ。
        // m_TerrainSystem は m_SceneQuery より先に宣言され、後で破棄される。
        m_SceneQuery.SetTerrainSystem(&m_TerrainSystem);
        // 地形は照会ごとに TerrainSystem::FindTerrain で探し、地形の外では種別を返さない。
        // TerrainComponent の登録・解除をまたいで provider を結んでおける。
        const auto terrainResult = m_SceneQuery.BindSurfaceProvider(m_TerrainSurfaceProvider, Scene::kTerrainSurfaceProviderPriority);
        if (terrainResult != Scene::EPhysicsSceneQueryResult::Success)
        {
            LOG_WARNING("SURFACE_PROVIDER_BIND_FAILED kind=terrain result=%u 表面の provider を結べません", static_cast<unsigned>(terrainResult));
        }
        const auto vegetationResult = m_SceneQuery.BindSurfaceProvider(m_VegetationSurfaceProvider, Scene::kVegetationSurfaceProviderPriority);
        if (vegetationResult != Scene::EPhysicsSceneQueryResult::Success)
        {
            LOG_WARNING("SURFACE_PROVIDER_BIND_FAILED kind=vegetation result=%u 表面の provider を結べません", static_cast<unsigned>(vegetationResult));
        }
        m_ParticleSystem.GetHitEffects().SetSurfaceRegistry(&m_SurfaceRegistry);

        // 音の通りにくさの評価に使うシーンと環境の情報をエンジンから借りる。
        m_Acoustics.SetSources(Scene::AcousticSources{&m_SceneQuery, &m_SurfaceRegistry, &m_Vegetation, &m_TerrainSystem, &m_EnvironmentSystem});
        m_InputSystem.SetRouter(&m_InputRouter);
        // 設定/active contextが無ければ入力を消費せず、旧controllerへ透過する。
        m_InputMapper.Attach(m_InputRouter);
        // 製品の UI はゲームより先に入力を受け、画面の積みが Menu のポーズ理由を管理する。
        m_UiSystem.AttachServices(m_InputRouter, m_SimulationPauseState);
        // 同一Engineの正本/配線と単一ownerがctorで確定している。
        (void)m_InputDebugOverlay.Attach();
        (void)m_InputRebindCapture.Attach();
        m_SimulationPauseState.OnChanged.Add([](uint32_t reasons)
        {
            Module::GetModuleRegistry().DispatchPauseStateChanged(reasons);
        });
    }

    bool Engine::WindowedSizeRequest::operator==(const WindowedSizeRequest& other) const
    {
        return Detail::IsSameMonitorDeviceName(MonitorDeviceName, other.MonitorDeviceName) &&
            RequestedSize == other.RequestedSize && Dpi == other.Dpi &&
            WorkRect.Left == other.WorkRect.Left && WorkRect.Top == other.WorkRect.Top &&
            WorkRect.Right == other.WorkRect.Right && WorkRect.Bottom == other.WorkRect.Bottom;
    }

    Engine::WindowedSizeRequest Engine::SanitizeForWindow(DisplaySettings& settings, const NorvesLib::IWindow* window)
    {
        const auto monitors = window ? window->EnumerateMonitors() : Container::VariableArray<MonitorInfo>{};
        Detail::SanitizeDisplaySettings(settings, monitors.data(), monitors.size());

        WindowedSizeRequest request;
        const char* deviceName = Detail::ResolveMonitorDeviceName(
            monitors.data(), monitors.size(), settings.MonitorDeviceName);
        std::memcpy(request.MonitorDeviceName, deviceName, sizeof(request.MonitorDeviceName));
        request.RequestedSize = {settings.ClientWidth, settings.ClientHeight};

        // モニターが見つからないときは、記録と比較の両方で空の矩形と DPI 0 を使う。
        const int32_t index = Detail::FindMonitorIndexByName(monitors.data(), monitors.size(), deviceName);
        if (index >= 0)
        {
            request.WorkRect = monitors[index].WorkRect;
            request.Dpi = monitors[index].Dpi;
        }
        return request;
    }

    void Engine::SetStartupDisplaySettings(const DisplaySettings& settings)
    {
        const auto* window = m_MainWindow.get();
        m_DisplaySettings = settings;
        const auto request = SanitizeForWindow(m_DisplaySettings, window);
        std::memcpy(m_AppliedWindowMonitor, request.MonitorDeviceName, sizeof(m_AppliedWindowMonitor));

        const bool bWindowed = window && window->GetWindowMode() == WindowMode::Windowed;
        m_AppliedWindowedSize = bWindowed ? WindowedSizeRecord{true, request} : WindowedSizeRecord{};
    }

    const DisplaySettings& Engine::GetDisplaySettings() const
    {
        return m_DisplaySettings;
    }

    static Platform::DisplayHdrInfo QueryWindowHdrInfo(const NorvesLib::IWindow& window)
    {
        const auto info = Platform::QueryDisplayHdrInfo(window.GetNativeHandle());
        return info.bValid ? info : Platform::DisplayHdrInfo{};
    }

    static Rendering::HdrPresentationSettings MakeHdrPresentation(
        RHI::HdrMode mode, const DisplaySettings& settings, const Platform::DisplayHdrInfo& info)
    {
        // SDR では OS の白やパネルのピークが変わっても描画の設定を変えない。
        if (mode == RHI::HdrMode::Off)
        {
            return {};
        }
        const float white = Detail::ResolvePaperWhiteNits(settings.PaperWhiteNits, info.SdrWhiteNits);
        return {mode, white, Detail::ResolvePeakNits(settings.PeakNits, info.MaxLuminanceNits, white)};
    }

    Rendering::HdrPresentationSettings Engine::PrepareStartupHdrPresentation()
    {
        // 使える形式は最初のスワップチェーンを作った後で確定する。
        const auto info = QueryWindowHdrInfo(*m_MainWindow);
        const bool wantsHdr = Detail::WantsHdrPresentation(info.bHdrEnabled, GetRequestedHdrMode(), m_bImGuiDebugEnabled);
        m_LastHdrPresentation = MakeHdrPresentation(wantsHdr ? RHI::HdrMode::Auto : RHI::HdrMode::Off,
                                                   m_DisplaySettings, info);
        return m_LastHdrPresentation;
    }

#if NORVES_ENABLE_LOGGING
    static const char* HdrReasonName(DisplayHdrReason reason)
    {
        switch (reason)
        {
        case DisplayHdrReason::None: return "none";
        case DisplayHdrReason::SettingOff: return "setting_off";
        case DisplayHdrReason::ImGui: return "imgui";
        case DisplayHdrReason::NoHdrSurface: return "no_hdr_surface";
        case DisplayHdrReason::OsHdrOff: return "os_hdr_off";
        }
        return "unknown";
    }
#endif

    void Engine::RefreshDisplayHdr()
    {
        RefreshDisplayHdrInternal(false);
    }

    void Engine::RefreshDisplayHdrInternal(bool bRetryOnly)
    {
        if (!m_MainWindow || !m_RenderWorld.IsInitialized())
        {
            return;
        }

        const auto candidates = m_RenderWorld.QueryPresentationSurfaces();
        const auto count = static_cast<uint32_t>(candidates.size());
        // 使える形式が一つもない間は次のフレームで判定し直し、再試行だけのフレームでは OS を照会しない。
        m_bHdrSurfaceRetryPending =
            RHI::Detail::ChoosePresentationSurface(candidates.data(), count, RHI::HdrMode::Auto) == RHI::kNoPresentationSurface;
        if (m_bHdrSurfaceRetryPending && bRetryOnly)
        {
            return;
        }

        const auto info = QueryWindowHdrInfo(*m_MainWindow);
        const auto mode = GetRequestedHdrMode();
        if (m_bHdrSurfaceRetryPending && Detail::WantsHdrPresentation(info.bHdrEnabled, mode, m_bImGuiDebugEnabled))
        {
            // HDR の方式を決められない間は、描画に渡した値と表示中の状態を保つ。
            return;
        }

        const auto decision = Detail::DecideHdrPresentation(
            info.bHdrEnabled, candidates.data(), count, mode, m_bImGuiDebugEnabled);
        const auto presentation = MakeHdrPresentation(decision.Mode, m_DisplaySettings, info);
        const bool available = m_bHdrSurfaceRetryPending ? m_DisplayHdrStatus.bAvailable :
            !m_bImGuiDebugEnabled && Detail::HasHdrPresentationSurface(candidates.data(), count);
        const bool changed = presentation != m_LastHdrPresentation;
        if (changed)
        {
            m_RenderWorld.SetHdrPresentation(presentation);
            m_LastHdrPresentation = presentation;
        }

#if NORVES_ENABLE_LOGGING
        const bool explainImGui = decision.Reason == DisplayHdrReason::ImGui &&
            mode != DisplayHdrMode::Off && !m_bImGuiHdrReasonLogged;
        if (!m_bHdrStatusLogged || changed || available != m_DisplayHdrStatus.bAvailable ||
            decision.Reason != m_DisplayHdrStatus.Reason || info.bHdrEnabled != m_bLastOsHdrEnabled || explainImGui)
        {
            const char* format = decision.Mode == RHI::HdrMode::ScRGB ? "scRGB" :
                                 decision.Mode == RHI::HdrMode::HDR10 ? "HDR10" : "off";
            LOG_INFO("DISPLAY_HDR mode=%s reason=%s paper_white_nits=%g peak_nits=%g os_hdr=%d available=%d%s",
                     format, HdrReasonName(decision.Reason), presentation.PaperWhiteNits, presentation.PeakNits,
                     info.bHdrEnabled, available, explainImGui ? " ImGui のデバッグ表示を使うため SDR で表示します" : "");
            m_bHdrStatusLogged = true;
            m_bLastOsHdrEnabled = info.bHdrEnabled;
            m_bImGuiHdrReasonLogged |= explainImGui;
        }
#endif
        m_DisplayHdrStatus.bActive = decision.Mode != RHI::HdrMode::Off;
        m_DisplayHdrStatus.bAvailable = available;
        m_DisplayHdrStatus.Reason = decision.Reason;
        m_DisplayHdrStatus.PaperWhiteNits = presentation.PaperWhiteNits;
        m_DisplayHdrStatus.AutoPaperWhiteNits = Detail::ResolvePaperWhiteNits(0.0f, info.SdrWhiteNits);
        m_DisplayHdrStatus.PeakNits = presentation.PeakNits;
    }

    bool Engine::ApplyDisplaySettings(const DisplaySettings& settings)
    {
        auto* window = m_MainWindow.get();
        DisplaySettings next = settings;
        const auto request = SanitizeForWindow(next, window);
        bool bSuccess = true;
        if (window)
        {
            const bool bRetry = m_bRetryWindowPlacement;
            const bool bModeChanged = window->GetWindowMode() != next.Mode;
            const bool bMonitorChanged = !Detail::IsSameMonitorDeviceName(
                request.MonitorDeviceName, m_AppliedWindowMonitor);
            const bool bApplyWindowedSize = next.Mode == WindowMode::Windowed &&
                (!m_AppliedWindowedSize.bValid || m_AppliedWindowedSize.Request != request);
            const auto recordResult = [&bSuccess]([[maybe_unused]] const char* operation, bool bSucceeded)
            {
                if (!bSucceeded)
                {
                    bSuccess = false;
                    LOG_WARNING("DISPLAY_SETTINGS_WINDOW_FAILED operation=%s 主窓の操作に失敗しました", operation);
                }
            };

            // ウィンドウ表示に戻すときは移動前に保存した配置を復元し、ボーダレスには移動後に切り替える。
            if (bModeChanged && next.Mode == WindowMode::Windowed)
            {
                recordResult("SetWindowMode", window->SetWindowMode(WindowMode::Windowed));
            }
            // 手で別のモニターへ移した窓も、寸法を適用する前に指定のモニターへ戻す。
            if (bSuccess && (bModeChanged || bMonitorChanged || bRetry || bApplyWindowedSize))
            {
                recordResult("MoveToMonitor", window->MoveToMonitor(request.MonitorDeviceName));
                if (bSuccess)
                {
                    std::memcpy(m_AppliedWindowMonitor, request.MonitorDeviceName, sizeof(m_AppliedWindowMonitor));
                    if (bMonitorChanged && next.Mode == WindowMode::Borderless)
                    {
                        m_AppliedWindowedSize.bValid = false;
                    }
                }
                else if (bApplyWindowedSize)
                {
                    m_AppliedWindowedSize.bValid = false;
                }
            }
            if (bSuccess && bApplyWindowedSize)
            {
                const auto& previous = m_AppliedWindowedSize.Request;
                const ClientSize size = request.RequestedSize;
                if (m_AppliedWindowedSize.bValid && previous.RequestedSize == size &&
                    Detail::IsSameMonitorDeviceName(previous.MonitorDeviceName, request.MonitorDeviceName))
                {
                    // 作業領域か DPI だけが変わったときは、最大化を解かずに復元先を更新する。
                    recordResult("SetClientSizeKeepMaximized", window->SetClientSizeKeepMaximized(size.Width, size.Height));
                }
                else
                {
                    recordResult("SetClientSize", window->SetClientSize(size.Width, size.Height));
                }
                m_AppliedWindowedSize = bSuccess ? WindowedSizeRecord{true, request} : WindowedSizeRecord{};
            }
            if (bSuccess && (bModeChanged || bRetry) && next.Mode == WindowMode::Borderless)
            {
                recordResult("SetWindowMode", window->SetWindowMode(WindowMode::Borderless));
            }
            m_bRetryWindowPlacement = !bSuccess;
        }

        // 同じフレームの BeginFrame で寸法・VSync・倍率を一度の作り直しで反映できるよう、窓の操作直後の実寸を渡す。
        int clientWidth = 0;
        int clientHeight = 0;
        if (window && window->GetClientSize(clientWidth, clientHeight))
        {
            m_RenderWorld.Resize(static_cast<uint32_t>(clientWidth), static_cast<uint32_t>(clientHeight));
        }
        m_RenderWorld.SetVSync(next.bVSync);
        m_RenderWorld.SetRenderScale(next.RenderScale);

        LOG_INFO("DISPLAY_SETTINGS_APPLIED mode=%s client=%dx%d monitor=%s window=%s vsync=%d render_scale=%.2f",
                 next.Mode == WindowMode::Borderless ? "borderless" : "windowed", next.ClientWidth, next.ClientHeight,
                 next.HasMonitorDeviceName() ? next.MonitorDeviceName : "primary", bSuccess ? "ok" : "failed",
                 next.bVSync ? 1 : 0, static_cast<double>(next.RenderScale));
        m_DisplaySettings = next;
        RefreshDisplayHdr();
        return bSuccess;
    }

    bool Engine::ReportFatalError(const std::exception* exception, const char* fallbackMessage) noexcept
    {
        const char* message = exception ? exception->what() : (fallbackMessage ? fallbackMessage : "");
        const char* gpuName = "";
        char lastGpuUploadAsset[sizeof(m_LastGpuUploadAsset)]{};
        FatalErrorKind kind = FatalErrorKind::Unknown;
        bool bRecorded = false;

        try
        {
            Container::TSharedPtr<RHI::IDevice> device;
            {
                Thread::ScopedLock lock(m_FatalErrorMutex);
                if (!m_bHasFatalErrorInfo)
                {
                    if (const auto* deviceError = dynamic_cast<const RHI::DeviceLostError*>(exception))
                    {
                        kind = deviceError->GetKind() == RHI::DeviceLostKind::OutOfDeviceMemory
                            ? FatalErrorKind::GpuOutOfMemory
                            : FatalErrorKind::GpuDeviceLost;
                    }

                    std::memcpy(lastGpuUploadAsset, m_LastGpuUploadAsset, sizeof(lastGpuUploadAsset));
                    try
                    {
                        device = GetRenderWorld().GetRenderingCoordinator().GetDevice();
                        if (device)
                        {
                            if (kind == FatalErrorKind::Unknown)
                            {
                                RHI::DeviceLostKind deviceKind{};
                                if (device->TryGetFatalResultKind(deviceKind))
                                {
                                    kind = deviceKind == RHI::DeviceLostKind::OutOfDeviceMemory
                                        ? FatalErrorKind::GpuOutOfMemory
                                        : FatalErrorKind::GpuDeviceLost;
                                }
                                else if (device->IsDeviceLost())
                                {
                                    kind = FatalErrorKind::GpuDeviceLost;
                                }
                            }
                            gpuName = device->GetCapabilities().DeviceName;
                        }

                        m_FatalErrorInfo.Message = message;
                        m_FatalErrorInfo.LastGpuUploadAsset = lastGpuUploadAsset;
                        m_FatalErrorInfo.GpuName = gpuName;
                    }
                    catch (...)
                    {
                        // 文字列の確保に失敗しても、種別と確保できた項目を残す。
                    }

                    m_FatalErrorInfo.Kind = kind;
                    m_bHasFatalErrorInfo = true;
                    bRecorded = true;
                }
            }

            if (bRecorded)
            {
                NORVES_LOG_ERROR("Engine",
                                 "FATAL_ERROR kind=%s gpu=\"%s\" last_upload=\"%s\" message=\"%s\"",
                                 ToString(kind), gpuName, lastGpuUploadAsset, message);
            }
            else
            {
                NORVES_LOG_ERROR("Engine", "FATAL_ERROR_IGNORED");
            }
        }
        catch (...)
        {
            // 記録やログ出力で例外が発生しても、終了要求は発行する。
        }

        if (bRecorded)
        {
            Diagnostics::ReportRenderFatal(kind == FatalErrorKind::GpuDeviceLost, message);
        }

        RequestExit(1);
        return bRecorded;
    }

    bool Engine::TryGetFatalErrorInfo(FatalErrorInfo& outInfo) const
    {
        Thread::ScopedLock lock(m_FatalErrorMutex);
        if (!m_bHasFatalErrorInfo)
        {
            return false;
        }

        outInfo = m_FatalErrorInfo;
        return true;
    }

    void Engine::NoteGpuUploadAsset(const char* name)
    {
        Thread::ScopedLock lock(m_FatalErrorMutex);
        size_t index = 0;
        if (name)
        {
            for (; index < sizeof(m_LastGpuUploadAsset) - 1 && name[index] != '\0'; ++index)
            {
                m_LastGpuUploadAsset[index] = name[index];
            }
        }
        m_LastGpuUploadAsset[index] = '\0';
    }

    void Engine::UpdateWorldFieldInteractors()
    {
        const auto& camera = m_RenderWorld.GetRenderingCoordinator().GetMainCamera();
        Container::VariableArray<Rendering::WorldFieldInteractor> interactors;
        m_WorldFieldInteractorGatherer.Gather(
            Math::Vector3(camera.PositionX, camera.PositionY, camera.PositionZ), interactors);
        m_RenderWorld.SetWorldFieldInteractors({interactors.data(), interactors.size()});
        // 枯れ度の源も毎フレーム渡す。
        m_Vegetation.PublishDrynessSources(m_RenderWorld,
            static_cast<float>(camera.PositionX), static_cast<float>(camera.PositionZ));
    }

    Engine::~Engine()
    {
        (void)m_SceneQuery.UnbindSurfaceProvider(m_VegetationSurfaceProvider);
        (void)m_SceneQuery.UnbindSurfaceProvider(m_TerrainSurfaceProvider);
        m_ParticleSystem.GetHitEffects().SetSurfaceRegistry(nullptr);
        // セルの解放が参照する World と描画資源が生きている間に停止する。
        m_StreamingSystem.Shutdown();
        m_ScatterSystem.Clear();
        (void)ShutdownInputDevices();
        m_InputRebindCapture.Detach();
        m_InputDebugOverlay.Detach();
        // UI は入力ルーターとポーズ状態より後に破棄されるため、両方が生きているここで外す。
        m_UiSystem.DetachServices();
        m_InputMapper.Detach();
        m_InputSystem.SetRouter(nullptr);
        // TUniquePtrにより自動的に解放される
        // m_GameModeStateMachineのデストラクタが呼ばれる
    }

    namespace
    {
        struct InputDeviceCallGuard
        {
            explicit InputDeviceCallGuard(bool& busy) : Busy(busy)
            {
                Busy = true;
            }
            ~InputDeviceCallGuard()
            {
                Busy = false;
            }
            bool& Busy;
        };
    }

    bool Engine::HasGamepadInputDevice() const noexcept
    {
        for (const auto& entry : m_InputDevices)
        {
            if (entry.bGamepadProvider)
            {
                return true;
            }
        }
        return false;
    }
    bool Engine::HasPendingInputDeviceShutdown() const noexcept
    {
        for (const auto& entry : m_InputDevices)
        {
            if (entry.bNeedsShutdown)
            {
                return true;
            }
        }
        return false;
    }
    bool Engine::AddInputDevice(Container::TUniquePtr<Input::IInputDevice> device)
    {
        if (!device || m_bInputDevicesBusy || m_HapticsService.IsBusy() || m_bInputDevicesStarted || HasPendingInputDeviceShutdown())
        {
            return false;
        }
        InputDeviceCallGuard guard(m_bInputDevicesBusy);
        const bool gamepad = device->ProvidesGamepadState();
        if (gamepad && HasGamepadInputDevice())
        {
            return false;
        }
        device->SetFocused(m_bInputDevicesFocused);
        m_InputDevices.push_back({std::move(device), gamepad, false});
        return true;
    }
    bool Engine::InitializeInputDevices()
    {
        if (m_bInputDevicesBusy || m_HapticsService.IsBusy())
        {
            return false;
        }
        if (m_bInputDevicesStarted)
        {
            return true;
        }
        if (HasPendingInputDeviceShutdown())
        {
            return false;
        }
        InputDeviceCallGuard guard(m_bInputDevicesBusy);
        m_bInputDevicesHaveTime = false;
        try
        {
            for (auto& entry : m_InputDevices)
            {
                // false/例外でも部分初期化資源の終了義務を保持する。
                entry.bNeedsShutdown = true;
                entry.Device->SetFocused(m_bInputDevicesFocused);
                if (!entry.Device->Initialize())
                {
                    (void)StopInputDevicesInternal();
                    return false;
                }
            }
        }
        catch (...)
        {
            (void)StopInputDevicesInternal();
            return false;
        }
        m_bInputDevicesStarted = true;
        (void)m_HapticsService.SetFocused(m_bInputDevicesFocused);
        (void)m_HapticsService.SetPaused(m_bHapticsPaused);
        return true;
    }
    bool Engine::PollInputDevices(double unscaledTimeSeconds)
    {
        if (m_bInputDevicesBusy || m_HapticsService.IsBusy() || !m_bInputDevicesStarted || !std::isfinite(unscaledTimeSeconds) ||
            unscaledTimeSeconds < 0 || (m_bInputDevicesHaveTime && unscaledTimeSeconds < m_InputDeviceTime))
        {
            return false;
        }
        InputDeviceCallGuard guard(m_bInputDevicesBusy);
        m_InputDeviceTime = unscaledTimeSeconds;
        m_bInputDevicesHaveTime = true;
        bool success = true;
        for (auto& entry : m_InputDevices)
        {
            // falseでも他deviceを処理する。例外はRunのcleanupへ伝播する。
            if (!entry.Device->PollEvents(m_InputSystem, unscaledTimeSeconds))
            {
                success = false;
            }
        }
        return success;
    }
    bool Engine::SetInputDevicesFocused(bool focused) noexcept
    {
        return SetInputDevicesFocused(focused, focused);
    }
    bool Engine::SetInputDevicesFocused(bool devicesFocused, bool inputFocused) noexcept
    {
        if (m_bInputDevicesBusy || m_HapticsService.IsBusy())
        {
            return false;
        }
        InputDeviceCallGuard guard(m_bInputDevicesBusy);
        m_bInputDevicesFocused = devicesFocused;
        m_InputSystem.SetInputFocused(inputFocused);
        (void)m_HapticsService.SetFocused(devicesFocused);
        const bool stopped = devicesFocused || FlushHapticsInternal();
        for (auto& entry : m_InputDevices)
        {
            // 振動の停止信号を送れなくても、各機器で個別に停止を試みる。
            entry.Device->SetFocused(devicesFocused);
        }
        return stopped;
    }
    bool Engine::StopInputDevicesInternal() noexcept
    {
        const bool hadActivity = m_bInputDevicesStarted || HasPendingInputDeviceShutdown();
        (void)m_HapticsService.StopAll();
        if (m_bInputDevicesStarted)
        {
            (void)FlushHapticsInternal();
        }
        // 最終停止結果は全slotを停止するbackendのTryShutdownを正とする。
        m_bInputDevicesStarted = false;
        m_bInputDevicesHaveTime = false;
        bool success = true;
        for (size_t index = m_InputDevices.size(); index > 0; --index)
        {
            auto& entry = m_InputDevices[index - 1];
            if (!entry.bNeedsShutdown)
            {
                continue;
            }
            if (entry.Device->TryShutdown())
            {
                entry.bNeedsShutdown = false;
            }
            else
            {
                // 残りを止め、失敗deviceの終了義務は次の呼出しまで保持する。
                success = false;
            }
        }
        if (hadActivity)
        {
            m_InputRebindCapture.Abort();
            m_InputMapper.CancelAll();
            m_InputSystem.DeferReleaseAll();
        }
        return success;
    }
    bool Engine::ShutdownInputDevices() noexcept
    {
        if (m_bInputDevicesBusy || m_HapticsService.IsBusy())
        {
            return false;
        }
        InputDeviceCallGuard guard(m_bInputDevicesBusy);
        return StopInputDevicesInternal();
    }

    bool Engine::FlushHapticsInternal() noexcept
    {
        (void)m_HapticsService.SetFocused(m_bInputDevicesFocused);
        (void)m_HapticsService.SetPaused(m_bHapticsPaused);
        HapticsDeviceOutput output(*this);
        return m_HapticsService.FlushOutputs(output);
    }
    bool Engine::FlushHaptics() noexcept
    {
        if (m_bInputDevicesBusy || m_HapticsService.IsBusy())
        {
            return false;
        }
        InputDeviceCallGuard guard(m_bInputDevicesBusy);
        return FlushHapticsInternal();
    }
    bool Engine::SetHapticsPaused(bool paused) noexcept
    {
        if (m_bInputDevicesBusy || m_HapticsService.IsBusy())
        {
            return false;
        }
        InputDeviceCallGuard guard(m_bInputDevicesBusy);
        m_bHapticsPaused = paused;
        (void)m_HapticsService.SetPaused(paused);
        return !paused || FlushHapticsInternal();
    }
    bool Engine::UpdateHaptics(double unscaledDeltaSeconds) noexcept
    {
        if (m_bInputDevicesBusy || m_HapticsService.IsBusy() || !m_bInputDevicesStarted ||
            !std::isfinite(unscaledDeltaSeconds) || unscaledDeltaSeconds < 0)
        {
            return false;
        }
        InputDeviceCallGuard guard(m_bInputDevicesBusy);
        (void)m_HapticsService.SetFocused(m_bInputDevicesFocused);
        (void)m_HapticsService.SetPaused(m_bHapticsPaused);
        HapticsDeviceOutput output(*this);
        return m_HapticsService.Update(unscaledDeltaSeconds, output);
    }

} // namespace NorvesLib::Core::Engine
