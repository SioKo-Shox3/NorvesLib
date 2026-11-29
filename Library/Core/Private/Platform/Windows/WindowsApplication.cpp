#include "Platform/Windows/WindowsApplication.h"
#include "Platform/Windows/WindowsWindow.h"
#include "Logging/LogMacros.h"
#include <algorithm>

using namespace NorvesLib::Core::Container;

namespace NorvesLib
{
    namespace Core
    {
        namespace Platform
        {

            WindowsApplication::WindowsApplication()
                : m_hInstance(GetModuleHandle(nullptr)), m_mainWindow(nullptr), m_isRunning(false),
                  m_bExitRequested(false), m_ExitCode(0)
            {
            }

            WindowsApplication::~WindowsApplication()
            {
                // 明示的なシャットダウンが呼ばれていなかった場合の保険
                if (m_isRunning)
                {
                    Shutdown();
                }
            }

            bool WindowsApplication::Initialize(const Core::Container::VariableArray<Core::Container::String> &args)
            {
                // コマンドライン引数を保存
                m_args = args;

                // 初期化成功
                m_isRunning = true;
                return true;
            }

            void WindowsApplication::Shutdown()
            {
                if (m_isRunning)
                {
                    // すべてのウィンドウを閉じる
                    for (auto &window : m_windows)
                    {
                        if (window)
                        {
                            window->Destroy();
                        }
                    }

                    m_windows.clear();
                    m_CloseRequestHeads.clear();
                    m_mainWindow = nullptr;
                    m_isRunning = false;
                }
            }

            IWindow *WindowsApplication::GetMainWindow()
            {
                return m_mainWindow.get();
            }

            void WindowsApplication::RegisterWindow(Core::Container::TSharedPtr<IWindow> window)
            {
                // 新しいウィンドウを登録
                m_windows.push_back(window);
                try
                {
                    m_CloseRequestHeads.push_back({});
                }
                catch (...)
                {
                    m_windows.pop_back();
                    throw;
                }

                // メインウィンドウが未設定の場合は、最初のウィンドウをメインウィンドウとして設定
                if (!m_mainWindow)
                {
                    m_mainWindow = window;
                }
            }

            void WindowsApplication::UnregisterWindow(Core::Container::TSharedPtr<IWindow> window)
            {
                // ウィンドウの検索と削除
                auto it = std::find(m_windows.begin(), m_windows.end(), window);
                if (it != m_windows.end())
                {
                    // メインウィンドウだった場合は nullptr に設定
                    if (*it == m_mainWindow)
                    {
                        m_mainWindow = nullptr;
                    }

                    const auto index = it - m_windows.begin();
                    m_windows.erase(it);
                    if (static_cast<size_t>(index) < m_CloseRequestHeads.size())
                    {
                        m_CloseRequestHeads.erase(m_CloseRequestHeads.begin() + index);
                    }
                }
            }

            HINSTANCE WindowsApplication::GetInstance() const
            {
                return m_hInstance;
            }

            const Core::Container::VariableArray<Core::Container::String> &WindowsApplication::GetCommandLineArgs() const
            {
                return m_args;
            }

            void WindowsApplication::PumpMessages()
            {
                MSG msg = {};
                while (PeekMessage(&msg, nullptr, 0, 0, PM_REMOVE))
                {
                    if (msg.message == WM_QUIT)
                    {
                        NORVES_LOG_INFO("WindowsApplication", "WM_QUITを受信しました (exit code=%d)", static_cast<int>(msg.wParam));
                        m_ExitCode = static_cast<int>(msg.wParam);
                        m_bExitRequested = true;
                        return;
                    }

                    bool translate=true;
                    if(msg.message==WM_KEYDOWN || msg.message==WM_SYSKEYDOWN)
                    {
                        for(const auto& window:m_windows)
                        {
                            auto* native=dynamic_cast<WindowsWindow*>(window.get());
                            if(native && native->GetHWND()==msg.hwnd)
                            {
                                translate=native->ShouldTranslateKeyMessage(msg.wParam,msg.lParam);
                                break;
                            }
                        }
                    }
                    // WndProcで捨てる旧repeatから先にWM_CHARを生成しない。
                    if(translate) TranslateMessage(&msg);
                    DispatchMessage(&msg);
                }
            }

            bool WindowsApplication::ConsumeCloseRequest(int64_t& outRequestedAtNanoseconds) noexcept
            {
                const size_t count = (std::min)(m_windows.size(), m_CloseRequestHeads.size());
                size_t oldest = count;
                for (size_t i = 0; i < count; ++i)
                {
                    auto& head = m_CloseRequestHeads[i];
                    if (!head.bPending && m_windows[i])
                    {
                        int64_t requestedAt;
                        if (m_windows[i]->ConsumeCloseRequest(requestedAt))
                        {
                            head = {true, requestedAt};
                        }
                    }
                    if (head.bPending && (oldest == count || head.RequestedAtNanoseconds < m_CloseRequestHeads[oldest].RequestedAtNanoseconds))
                    {
                        oldest = i;
                    }
                }

                if (oldest == count) return false;
                auto& head = m_CloseRequestHeads[oldest];
                outRequestedAtNanoseconds = head.RequestedAtNanoseconds;
                head.bPending = false;
                return true;
            }

            bool WindowsApplication::IsExitRequested() const
            {
                return m_bExitRequested;
            }

            int WindowsApplication::GetExitCode() const
            {
                return m_ExitCode;
            }

        } // namespace Platform
    } // namespace Core
} // namespace NorvesLib
