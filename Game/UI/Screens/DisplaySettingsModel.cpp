// 表示設定の候補を作り、選んだ設定を窓と保存先に反映する。
#include "DisplaySettingsModel.h"
#include "Application/IWindow.h"
#include "Engine/Engine.h"
#include "Logging/LogMacros.h"
#include "Save/SettingsStore.h"
#include <algorithm>
#include <cmath>
#include <iterator>

namespace Game::UI
{
    using namespace NorvesLib::Core;
    using Engine::ClientSize;
    using Engine::DisplayHdrMode;
    using Engine::DisplayHdrStatus;
    using Engine::MonitorInfo;
    using Engine::WindowMode;
    using NorvesLib::Core::Save::SettingsStore;

    namespace
    {
        bool TryGetWindowedClientSize(const NorvesLib::IWindow& window, WindowMode mode, ClientSize& size)
        {
            return mode == WindowMode::Windowed && window.GetWindowMode() == WindowMode::Windowed &&
                window.GetClientSize(size.Width, size.Height);
        }

        bool SameDeviceName(const char* left, const char* right)
        {
            const auto lower = [](char c)
            {
                return c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c;
            };
            for (size_t i = 0; i < Engine::MonitorDeviceNameCapacity; ++i)
            {
                if (lower(left[i]) != lower(right[i]))
                {
                    return false;
                }
                if (left[i] == '\0')
                {
                    return true;
                }
            }
            return true;
        }

        size_t CycleIndex(size_t index, size_t count, int direction)
        {
            return direction > 0 ? (index + 1) % count : (index + count - 1) % count;
        }

        template<typename Choices, typename T>
        T CycleChoice(const Choices& choices, T current, int direction)
        {
            const size_t count = std::size(choices);
            for (size_t i = 0; i < count; ++i)
            {
                if (choices[i] == current)
                {
                    return choices[CycleIndex(i, count, direction)];
                }
            }
            return choices[0];
        }
    } // namespace

    void DisplaySettingsModel::Attach(SettingsStore* store)
    {
        EndHdrCalibration(false);
        if (m_Store != store)
        {
            m_bDirty = false;
        }
        m_Store = store;
        m_Pending = Engine::GEngine ? Engine::GEngine->GetDisplaySettings() : Engine::DisplaySettings{};
        m_bPending = false;
        m_bResolutionSelected = false;
        m_bHdrModeEdited = false;
        m_bPaperWhiteEdited = false;
        m_SecondsSinceChange = 0.0f;

        m_Monitors.clear();
        if (IsAvailable())
        {
            m_Monitors = Engine::GEngine->GetMainWindow()->EnumerateMonitors();
        }
        RebuildResolutions();
    }

    void DisplaySettingsModel::Detach()
    {
        EndHdrCalibration(false);
        Flush();
        m_bPending = false;
        m_bHdrModeEdited = false;
        m_bPaperWhiteEdited = false;
        m_Store = nullptr;
        m_bDirty = false;
    }

    bool DisplaySettingsModel::IsAvailable() const
    {
        return Engine::GEngine && Engine::GEngine->GetMainWindow();
    }

    bool DisplaySettingsModel::IsBorderless() const
    {
        return m_Pending.Mode == WindowMode::Borderless;
    }

    void DisplaySettingsModel::SetBorderless(bool bBorderless)
    {
        const auto mode = bBorderless ? WindowMode::Borderless : WindowMode::Windowed;
        if (m_Pending.Mode != mode)
        {
            m_Pending.Mode = mode;
            MarkPending();
            RebuildResolutions();
        }
    }

    size_t DisplaySettingsModel::GetMonitorCount() const
    {
        return m_Monitors.size();
    }

    size_t DisplaySettingsModel::GetMonitorIndex() const
    {
        size_t primary = 0;
        for (size_t i = 0; i < m_Monitors.size(); ++i)
        {
            const auto& monitor = m_Monitors[i];
            if (m_Pending.HasMonitorDeviceName() && SameDeviceName(m_Pending.MonitorDeviceName, monitor.DeviceName))
            {
                return i;
            }
            if (monitor.bPrimary)
            {
                primary = i;
            }
        }
        return primary;
    }

    MonitorInfo DisplaySettingsModel::GetMonitor(size_t index) const
    {
        return index < m_Monitors.size() ? m_Monitors[index] : MonitorInfo{.Dpi = 0};
    }

    void DisplaySettingsModel::CycleMonitor(int direction)
    {
        if (direction == 0 || m_Monitors.size() < 2)
        {
            return;
        }

        const size_t next = CycleIndex(GetMonitorIndex(), m_Monitors.size(), direction);
        const char* name = m_Monitors[next].DeviceName;
        if (!SameDeviceName(name, m_Pending.MonitorDeviceName))
        {
            m_Pending.SetMonitorDeviceName(name);
            MarkPending();
            RebuildResolutions();
        }
    }

    void DisplaySettingsModel::RebuildResolutions()
    {
        const auto* window = Engine::GEngine ? Engine::GEngine->GetMainWindow() : nullptr;
        const ClientSize requested{m_Pending.ClientWidth, m_Pending.ClientHeight};
        if (!window)
        {
            m_CurrentResolution = requested;
            m_Resolutions = {requested};
            return;
        }

        ClientSize actual;
        const bool bUseActual = !m_bPending && TryGetWindowedClientSize(*window, m_Pending.Mode, actual);
        // 最大化した窓の実寸は外枠込みで収まる寸法を超えることがあるので、候補用の写しだけを補正する。
        ClientSize current = bUseActual ? actual : requested;
        m_Resolutions = window->GetResolutionCandidates(
            m_Pending.Mode, m_Pending.HasMonitorDeviceName() ? m_Pending.MonitorDeviceName : nullptr, current);
        m_CurrentResolution = bUseActual ? actual : current;
    }

    ClientSize DisplaySettingsModel::GetResolution() const
    {
        return m_CurrentResolution;
    }

    bool DisplaySettingsModel::CanChangeResolution() const
    {
        return !IsBorderless() && std::any_of(m_Resolutions.begin(), m_Resolutions.end(), [this](ClientSize size)
        {
            return size != m_CurrentResolution;
        });
    }

    void DisplaySettingsModel::CycleResolution(int direction)
    {
        if (direction == 0 || !CanChangeResolution())
        {
            return;
        }
        m_CurrentResolution = CycleChoice(m_Resolutions, m_CurrentResolution, direction);
        m_Pending.ClientWidth = m_CurrentResolution.Width;
        m_Pending.ClientHeight = m_CurrentResolution.Height;
        m_bResolutionSelected = true;
        MarkPending();
    }

    bool DisplaySettingsModel::GetVSync() const
    {
        return m_Pending.bVSync;
    }

    void DisplaySettingsModel::SetVSync(bool bVSync)
    {
        if (m_Pending.bVSync != bVSync)
        {
            m_Pending.bVSync = bVSync;
            MarkPending();
        }
    }

    uint32_t DisplaySettingsModel::GetFrameRateLimit() const
    {
        return m_Pending.FrameRateLimit;
    }

    void DisplaySettingsModel::CycleFrameRateLimit(int direction)
    {
        if (direction == 0)
        {
            return;
        }
        const auto next = CycleChoice(kFrameRateLimitChoices, m_Pending.FrameRateLimit, direction);
        if (m_Pending.FrameRateLimit != next)
        {
            m_Pending.FrameRateLimit = next;
            MarkPending();
        }
    }

    DisplayHdrStatus DisplaySettingsModel::GetHdrStatus() const
    {
        return IsAvailable() ? Engine::GEngine->GetDisplayHdrStatus() : DisplayHdrStatus{};
    }

    void DisplaySettingsModel::CycleHdrMode(int direction)
    {
        if (direction == 0 || !GetHdrStatus().bAvailable)
        {
            return;
        }
        constexpr DisplayHdrMode choices[] = {DisplayHdrMode::Off, DisplayHdrMode::Auto, DisplayHdrMode::On};
        m_Pending.HdrMode = CycleChoice(choices, GetHdrMode(), direction);
        m_bHdrModeEdited = true;
        MarkPending();
    }

    bool DisplaySettingsModel::CanChangePaperWhite() const
    {
        const auto status = GetHdrStatus();
        return status.bAvailable && (GetHdrMode() != DisplayHdrMode::Off || status.bActive);
    }

    void DisplaySettingsModel::CyclePaperWhite(int direction)
    {
        if (direction == 0 || !CanChangePaperWhite())
        {
            return;
        }

        // 保存値が刻みの途中でも、操作した方向にある最初の候補を選ぶ。端の次は自動に戻る。
        constexpr float step = 20.0f;
        const float current = GetPaperWhiteNits();
        float next = 0.0f;
        for (float value = direction > 0 ? Engine::MinPaperWhiteNits : Engine::MaxPaperWhiteNits;
             value >= Engine::MinPaperWhiteNits && value <= Engine::MaxPaperWhiteNits;
             value += direction > 0 ? step : -step)
        {
            if (current == 0.0f || (direction > 0 ? value > current : value < current))
            {
                next = value;
                break;
            }
        }
        m_Pending.PaperWhiteNits = next;
        m_bPaperWhiteEdited = true;
        MarkPending();
    }

    void DisplaySettingsModel::BeginHdrCalibration()
    {
        if (m_bCalibratingHdr)
        {
            return;
        }

        Flush();
        if (m_bPending || !CanCalibrateHdr())
        {
            return;
        }

        // 自動の 0 を復元できるように、表示中の輝度ではなく設定値を控える。
        m_Pending = Engine::GEngine->GetDisplaySettings();
        m_OriginalPaperWhiteNits = m_Pending.PaperWhiteNits;
        m_OriginalPeakNits = m_Pending.PeakNits;
        m_bCalibratingHdr = true;
    }

    float DisplaySettingsModel::GetCalibrationPaperWhiteNits() const
    {
        return m_Pending.PaperWhiteNits == 0.0f ? GetHdrStatus().AutoPaperWhiteNits : m_Pending.PaperWhiteNits;
    }

    float DisplaySettingsModel::GetCalibrationPeakNits() const
    {
        const float peak = m_Pending.PeakNits == 0.0f ? GetHdrStatus().PeakNits : m_Pending.PeakNits;
        return std::max(peak, GetCalibrationPaperWhiteNits());
    }

    void DisplaySettingsModel::SetCalibrationPaperWhiteNits(float nits)
    {
        SetCalibrationNits(Engine::Detail::SanitizePaperWhiteNits(nits), m_Pending.PeakNits);
    }

    void DisplaySettingsModel::SetCalibrationPeakNits(float nits)
    {
        SetCalibrationNits(m_Pending.PaperWhiteNits, Engine::Detail::SanitizePeakNits(nits));
    }

    void DisplaySettingsModel::ResetHdrCalibration()
    {
        SetCalibrationNits(0.0f, 0.0f);
    }

    void DisplaySettingsModel::SetCalibrationNits(float paperWhiteNits, float peakNits)
    {
        if (!m_bCalibratingHdr || (paperWhiteNits == m_Pending.PaperWhiteNits && peakNits == m_Pending.PeakNits))
        {
            return;
        }
        m_Pending.PaperWhiteNits = paperWhiteNits;
        m_Pending.PeakNits = peakNits;
        m_bCalibrationPending = true;
        m_SecondsSinceChange = 0.0f;
    }

    void DisplaySettingsModel::ApplyHdrCalibration()
    {
        m_bCalibrationPending = false;
        if (!Engine::GEngine)
        {
            return;
        }

        // 最小化中に取り消す場合も、窓の配置や寸法の変更を一緒に要求しない。
        auto settings = Engine::GEngine->GetDisplaySettings();
        if (settings.PaperWhiteNits == m_Pending.PaperWhiteNits && settings.PeakNits == m_Pending.PeakNits)
        {
            return;
        }
        settings.PaperWhiteNits = m_Pending.PaperWhiteNits;
        settings.PeakNits = m_Pending.PeakNits;
        // 窓の操作に失敗しても、エンジンは渡した輝度を保持する。
        Engine::GEngine->ApplyDisplaySettings(settings);
    }

    void DisplaySettingsModel::EndHdrCalibration(bool bCommit)
    {
        if (!m_bCalibratingHdr)
        {
            return;
        }
        if (!bCommit)
        {
            m_Pending.PaperWhiteNits = m_OriginalPaperWhiteNits;
            m_Pending.PeakNits = m_OriginalPeakNits;
        }
        else if (m_Pending.PeakNits != 0.0f)
        {
            // 白を下げ直したときに選んだピークに戻せるよう、確定時だけ補正値を書き戻す。
            m_Pending.PeakNits = GetCalibrationPeakNits();
        }
        m_bCalibratingHdr = false;
        ApplyHdrCalibration();

        const bool bWhiteChanged = m_Pending.PaperWhiteNits != m_OriginalPaperWhiteNits;
        const bool bPeakChanged = m_Pending.PeakNits != m_OriginalPeakNits;
        if (!bCommit || !m_Store || (!bWhiteChanged && !bPeakChanged))
        {
            return;
        }

        // 起動時の値が保存値と異なることがあるため、変更した項目だけを写す。
        auto settings = m_Store->Get();
        if (bWhiteChanged)
        {
            settings.PaperWhiteNits = m_Pending.PaperWhiteNits;
        }
        if (bPeakChanged)
        {
            settings.PeakNits = m_Pending.PeakNits;
        }
        if (m_Store->Set(settings))
        {
            m_bDirty = true;
        }
    }

    void DisplaySettingsModel::MarkPending()
    {
        m_bPending = true;
        m_SecondsSinceChange = 0.0f;
    }

    void DisplaySettingsModel::Tick(float realDeltaSeconds)
    {
        const auto* window = Engine::GEngine ? Engine::GEngine->GetMainWindow() : nullptr;
        if (window && window->IsMinimized())
        {
            return;
        }
        if (!m_bPending && !m_bCalibrationPending)
        {
            ClientSize actual;
            if (window && TryGetWindowedClientSize(*window, m_Pending.Mode, actual) && actual != m_CurrentResolution)
            {
                RebuildResolutions();
            }
            return;
        }
        if (realDeltaSeconds < 0.0f || std::isnan(realDeltaSeconds))
        {
            return;
        }
        m_SecondsSinceChange += realDeltaSeconds;
        if (m_SecondsSinceChange >= kDisplayApplyDebounceSeconds)
        {
            Flush();
        }
    }

    void DisplaySettingsModel::Flush()
    {
        if ((!m_bPending && !m_bCalibrationPending) || !Engine::GEngine)
        {
            return;
        }
        auto* window = Engine::GEngine->GetMainWindow();
        if (m_bCalibratingHdr)
        {
            if (m_bCalibrationPending && (!window || !window->IsMinimized()))
            {
                ApplyHdrCalibration();
            }
            return;
        }
        if (window && window->IsMinimized())
        {
            // 窓には復元後に反映する。そのまま終了しても選んだ値が残るよう、先に保存先に渡す。
            UpdateStore();
            return;
        }
        m_bPending = false;
        bool bApplied = Engine::GEngine->ApplyDisplaySettings(m_Pending);
        if (bApplied && m_bResolutionSelected && m_Pending.Mode == WindowMode::Windowed)
        {
            // エンジンは前回と同じ要求寸法の適用を省くため、選び直した寸法を窓に直接渡す。
            bApplied = window && window->SetClientSize(m_Pending.ClientWidth, m_Pending.ClientHeight);
            m_bResolutionSelected = false;
        }
        if (!bApplied)
        {
            NORVES_LOG_WARNING("DisplaySettingsModel", "表示の設定を窓に反映できませんでした。");
        }
        m_Pending = Engine::GEngine->GetDisplaySettings();
        RebuildResolutions();
        // 窓への反映に失敗してもエンジンは要求した値を保持するため、その値は保存しない。
        if (bApplied)
        {
            UpdateStore();
        }
    }

    void DisplaySettingsModel::UpdateStore()
    {
        if (!m_Store)
        {
            return;
        }

        const auto& current = m_Store->Get();
        auto settings = current;
        // ボーダレスでもウィンドウ表示に戻したときの寸法を保存する。
        settings.ResolutionWidth = static_cast<uint32_t>(m_Pending.ClientWidth);
        settings.ResolutionHeight = static_cast<uint32_t>(m_Pending.ClientHeight);
        settings.bFullscreen = IsBorderless();
        settings.MonitorDeviceName = m_Pending.HasMonitorDeviceName() ? m_Pending.MonitorDeviceName : "";
        settings.bVSync = m_Pending.bVSync;
        settings.FrameRateLimit = m_Pending.FrameRateLimit;
        if (m_bHdrModeEdited)
        {
            settings.HdrMode = GetHdrMode();
            m_bHdrModeEdited = false;
        }
        if (m_bPaperWhiteEdited)
        {
            settings.PaperWhiteNits = GetPaperWhiteNits();
            m_bPaperWhiteEdited = false;
        }
        if (settings == current)
        {
            return;
        }

        if (m_Store->Set(settings))
        {
            m_bDirty = true;
        }
    }
} // namespace Game::UI
