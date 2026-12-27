#include "Rendering/Screen.h"
#include "Rendering/View.h"
#include "RHI/IDevice.h"
#include "RHI/ISwapChain.h"
#include "RHI/ICommandList.h"
#include "Logging/LogMacros.h"

namespace NorvesLib::Core::Rendering
{

    bool Screen::Initialize(Container::TSharedPtr<RHI::IDevice> device, const ScreenSettings &settings)
    {
        if (m_bInitialized)
        {
            return false;
        }

        m_Device = device;
        m_Width = settings.Width;
        m_Height = settings.Height;
        m_bVSyncEnabled = settings.bVSync;

        // SwapChain作成
        if (m_Device && settings.WindowHandle.IsValid())
        {
            RHI::SwapChainDesc swapChainDesc;
            swapChainDesc.windowHandle = settings.WindowHandle;
            swapChainDesc.width = m_Width;
            swapChainDesc.height = m_Height;
            swapChainDesc.format = RHI::Format::B8G8R8A8_UNORM;
            swapChainDesc.bufferCount = settings.BackBufferCount;
            swapChainDesc.vsync = m_bVSyncEnabled;
            swapChainDesc.hdrMode = settings.HdrPresentation.Mode;
            swapChainDesc.peakNits = settings.HdrPresentation.PeakNits;

            m_SwapChain = m_Device->CreateSwapChain(swapChainDesc);
            if (!m_SwapChain)
            {
                NORVES_LOG_ERROR("Screen", "Failed to create SwapChain");
                return false;
            }

            LOG_INFO("Screen: SwapChain created (%ux%u, %u buffers)",
                     m_SwapChain->GetWidth(), m_SwapChain->GetHeight(), m_SwapChain->GetBufferCount());
        }

        m_bInitialized = true;
        return true;
    }

    void Screen::Shutdown()
    {
        if (!m_bInitialized)
        {
            return;
        }

        // 共有リソースレジストリをクリア（テクスチャ参照をデバイス破棄前に解放）
        m_SharedResourceRegistry.Clear();

        // Viewをクリア
        m_Views.clear();
        m_ViewPriorities.clear();

        // RHIリソース解放
        m_CurrentBackBuffer = nullptr;
        m_SwapChain.reset();
        m_Device.reset();

        m_bInitialized = false;
    }

    void Screen::Resize(uint32_t width, uint32_t height)
    {
        if (width == m_Width && height == m_Height)
        {
            return;
        }

        if (m_SwapChain && (m_SwapChain->GetWidth() != width || m_SwapChain->GetHeight() != height))
        {
            m_SwapChain->Resize(width, height);
        }
        UpdateViewSize(width, height);
    }

    void Screen::ApplyDisplaySettings(const RHI::SwapChainDisplaySettings &settings)
    {
        m_bVSyncEnabled = settings.bVSync;
        if (m_SwapChain)
        {
            m_SwapChain->ApplyDisplaySettings(settings);
        }

        const uint32_t width = settings.Width != 0 ? settings.Width : m_Width;
        const uint32_t height = settings.Height != 0 ? settings.Height : m_Height;
        if (width != m_Width || height != m_Height)
        {
            UpdateViewSize(width, height);
        }
    }

    void Screen::UpdateViewSize(uint32_t width, uint32_t height)
    {
        m_Width = width;
        m_Height = height;

        for (auto &view : m_Views)
        {
            if (view)
            {
                view->Resize(width, height);
            }
        }
    }

    void Screen::AddView(Container::TSharedPtr<View> view, int32_t priority)
    {
        if (!view)
        {
            return;
        }

        // 優先度順に挿入位置を検索
        size_t insertIndex = 0;
        for (size_t i = 0; i < m_ViewPriorities.size(); ++i)
        {
            if (priority < m_ViewPriorities[i])
            {
                break;
            }
            insertIndex = i + 1;
        }

        // 挿入
        m_Views.insert(m_Views.begin() + insertIndex, view);
        m_ViewPriorities.insert(m_ViewPriorities.begin() + insertIndex, priority);
    }

    void Screen::RemoveView(Container::TSharedPtr<View> view)
    {
        for (size_t i = 0; i < m_Views.size(); ++i)
        {
            if (m_Views[i] == view)
            {
                m_Views.erase(m_Views.begin() + i);
                m_ViewPriorities.erase(m_ViewPriorities.begin() + i);
                return;
            }
        }
    }

    RHI::SwapChainBeginFrameStatus Screen::BeginFrame()
    {
        // フレーム開始時にView間共有リソースをクリア
        m_SharedResourceRegistry.BeginFrame();

        // SwapChainから次のバックバッファを取得
        if (m_SwapChain)
        {
            const RHI::SwapChainBeginFrameStatus status = m_SwapChain->BeginFrame();
            if (status != RHI::SwapChainBeginFrameStatus::Success)
            {
                return status;
            }
        }

        return RHI::SwapChainBeginFrameStatus::Success;
    }

    void Screen::CompositeViews()
    {
        // 各Viewの出力をScreenサーフェスに合成
        for (auto &view : m_Views)
        {
            if (view && view->IsEnabled())
            {
                // TODO: Viewの出力テクスチャをScreenに描画
            }
        }
    }

    RHI::SwapChainEndFrameResult Screen::EndFrame(
        Container::TSharedPtr<RHI::ICommandList> commandList)
    {
        // コマンドリストをサブミットしてPresent
        if (m_SwapChain && commandList)
        {
            return m_SwapChain->EndFrame(commandList);
        }
        RHI::SwapChainEndFrameResult result;
        result.Status = RHI::SwapChainEndFrameStatus::InvalidCommandList;
        return result;
    }

    void Screen::SetVSync(bool bEnabled)
    {
        if (m_bVSyncEnabled == bEnabled)
        {
            return;
        }

        m_bVSyncEnabled = bEnabled;
        if (m_SwapChain)
        {
            m_SwapChain->SetVSync(bEnabled);
        }
    }

} // namespace NorvesLib::Core::Rendering
