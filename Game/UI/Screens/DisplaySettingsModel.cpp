// 表示設定の候補を作り、窓への反映に成功した表示設定を保存先に渡す。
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
    using Engine::MonitorInfo;
    using Engine::WindowMode;
    using NorvesLib::Core::Save::SettingsStore;

    namespace
    {
        bool IsMainWindowMinimized()
        {
            const auto* window = Engine::GEngine ? Engine::GEngine->GetMainWindow() : nullptr;
            return window && window->IsMinimized();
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
        if (m_Store != store)
        {
            m_bDirty = false;
        }
        m_Store = store;
        m_Pending = Engine::GEngine ? Engine::GEngine->GetDisplaySettings() : Engine::DisplaySettings{};
        m_bPending = false;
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
        Flush();
        m_bPending = false;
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
            RebuildResolutions();
            MarkPending();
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
            RebuildResolutions();
            MarkPending();
        }
    }

    void DisplaySettingsModel::RebuildResolutions(bool bKeepIfCurrentListed)
    {
        ClientSize current{m_Pending.ClientWidth, m_Pending.ClientHeight};
        Container::VariableArray<ClientSize> candidates;
        const auto* window = Engine::GEngine ? Engine::GEngine->GetMainWindow() : nullptr;
        if (window)
        {
            candidates = window->GetResolutionCandidates(
                m_Pending.Mode, m_Pending.HasMonitorDeviceName() ? m_Pending.MonitorDeviceName : nullptr, current);
        }
        else
        {
            candidates.push_back(current);
        }

        // 反映後も元の寸法に戻せるよう、補正後の寸法が候補にあれば一覧を残す。
        if (!bKeepIfCurrentListed || std::find(m_Resolutions.begin(), m_Resolutions.end(), current) == m_Resolutions.end())
        {
            m_Resolutions.swap(candidates);
        }
        m_CurrentResolution = current;
    }

    ClientSize DisplaySettingsModel::GetResolution() const
    {
        return m_CurrentResolution;
    }

    bool DisplaySettingsModel::CanChangeResolution() const
    {
        return !IsBorderless() && m_Resolutions.size() >= 2;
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

    void DisplaySettingsModel::MarkPending()
    {
        m_bPending = true;
        m_SecondsSinceChange = 0.0f;
    }

    void DisplaySettingsModel::Tick(float realDeltaSeconds)
    {
        if (!m_bPending || realDeltaSeconds < 0.0f || std::isnan(realDeltaSeconds))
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
        if (!m_bPending || !Engine::GEngine)
        {
            return;
        }
        // 最小化の間は窓が表示方式の切り替えを断るので、復元の後に反映する。
        if (IsMainWindowMinimized())
        {
            return;
        }
        m_bPending = false;
        const bool bApplied = Engine::GEngine->ApplyDisplaySettings(m_Pending);
        if (!bApplied)
        {
            NORVES_LOG_WARNING("DisplaySettingsModel", "表示の設定を窓に反映できませんでした。");
        }
        m_Pending = Engine::GEngine->GetDisplaySettings();
        RebuildResolutions(true);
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
