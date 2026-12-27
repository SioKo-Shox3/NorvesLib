#pragma once

#include "Application/IWindow.h"
#include "Platform/Windows/WindowsKeyRepeatGate.h"
#include "Platform/Windows/RawMouseMotionTracker.h"
#include "Platform/NativeWindowHandle.h"
#include "Container/String.h"
#include "Container/PointerTypes.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

namespace NorvesLib::Core::Input { class InputSystem; }

namespace NorvesLib
{
    namespace Core
    {
        namespace Platform
        {

            /**
             * @brief Windows向けウィンドウの実装クラス
             *
             * IWindowインターフェースを実装し、Windows APIを使用した
             * ウィンドウの作成と管理を行います。
             */
            class WindowsWindow : public NorvesLib::IWindow
            {
            public:
                /**
                 * @brief コンストラクタ
                 */
                WindowsWindow();

                /**
                 * @brief デストラクタ
                 */
                virtual ~WindowsWindow() override;

                // IWindowインターフェースの実装
                bool Create(const Container::String& title, const WindowCreateDesc& desc) override;
                virtual bool Create(const Container::String &title, int width, int height) override;
                virtual void Destroy() override;
                virtual void Show() override;
                virtual void ShowInBackground() override;
                virtual void Hide() override;
                virtual void SetTitle(const Container::String &title) override;
                virtual void Resize(int width, int height) override;
                bool SetWindowMode(Engine::WindowMode mode) override;
                Engine::WindowMode GetWindowMode() const override { return m_WindowMode; }
                bool SetClientSize(int width, int height) override;
                bool SetClientSizeKeepMaximized(int width, int height) override;
                Container::VariableArray<Engine::MonitorInfo> EnumerateMonitors() const override;
                bool MoveToMonitor(const char* deviceName) override;
                float GetDpiScale() const override;
                Container::VariableArray<Engine::ClientSize> GetResolutionCandidates(
                    Engine::WindowMode mode, const char* monitorDeviceName, Engine::ClientSize& current) const override;
                virtual bool IsActive() const override;
                bool IsInputFocused() const override { return m_InputFocused; }
                bool IsMinimized() const override { return m_bMinimized; }
                uint32_t ConsumeCloseRequests() noexcept override;
                uint32_t ConsumeModalLoopExits() noexcept override;
                uint32_t ConsumeDisplayEnvironmentChanges() noexcept override;
                void SetInputSuppressed(bool suppressed) noexcept override;
                bool SetRawMouseEnabled(bool enabled) noexcept override;
                bool IsRawMouseEnabled() const noexcept override { return m_RawMouseEnabled; }
                bool SetCursorMode(ECursorMode mode) noexcept override;
                ECursorMode GetRequestedCursorMode() const noexcept override { return m_RequestedCursorMode; }
                ECursorMode GetCursorMode() const noexcept override { return m_EffectiveCursorMode; }
                virtual NativeWindowHandle GetNativeHandle() const override;
                virtual bool GetClientSize(int &width, int &height) const override;

                /**
                 * @brief HWNDを取得
                 * @return ウィンドウハンドル
                 */
                HWND GetHWND() const;
                bool ShouldTranslateKeyMessage(WPARAM key,LPARAM flags) const;

            private:
                /**
                 * @brief ウィンドウプロシージャ
                 */
                static LRESULT CALLBACK WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam);

                /**
                 * @brief ウィンドウクラスを登録
                 * @return 登録の成否
                 */
                bool RegisterWindowClass();
                void SetInputFocused(bool focused) noexcept;
                bool AcceptsInput() const noexcept { return m_InputFocused && !m_bInputSuppressed; }
                void SetMinimized(bool minimized) noexcept;
                void CheckMonitorChange() noexcept;
                void HandleRawMouseInput(HRAWINPUT handle,Input::InputSystem& input);
                bool HasNativeInputFocus() const noexcept;
                bool ApplyCursorMode(bool forceClip = false) noexcept;
                void UpdateCursorAppearance() noexcept;

                /**
                 * @brief ウィンドウクラス名を取得
                 * @return ウィンドウクラス名
                 */
                static const TCHAR *GetWindowClassName();

                /**
                 * @brief ウィンドウサイズを調整
                 * @param style ウィンドウスタイル
                 * @param exStyle 拡張ウィンドウスタイル
                 * @param dpi 外枠の計算に使う DPI
                 * @param width ウィンドウ幅（調整される）
                 * @param height ウィンドウ高さ（調整される）
                 * @return 外枠を含む大きさを取得できたら true
                 */
                static bool AdjustWindowSize(DWORD style, DWORD exStyle, UINT dpi, int& width, int& height);

                bool GetFrameSize(UINT dpi, int& width, int& height) const;
                static bool ReadMonitorInfo(HMONITOR monitor, Engine::MonitorInfo& info);
                static HMONITOR FindMonitor(const char* deviceName, Engine::MonitorInfo& info);
                bool ReadClientSize(int& width, int& height) const;
                // 戻り先の指定がなければ作業領域の中央に配置する。枠の大きさを取得できなければ空の矩形を返す。
                RECT BuildNormalPosition(const Engine::MonitorInfo& monitor, Engine::ClientSize size,
                                         const RECT* normalHint, DWORD exStyle) const;
                bool ApplyMaximizedPlacement(WINDOWPLACEMENT& placement);
                bool ApplyWindowRect(const Engine::DisplayRect& rect, HWND insertAfter = nullptr,
                                     UINT flags = SWP_NOZORDER | SWP_NOACTIVATE);
                void RequestBorderlessRefit();
                bool ApplyBorderlessRect(const Engine::MonitorInfo& monitor);
                bool RestoreWindowedPlacement();
                bool CreateInternal(const Container::String& title, const WindowCreateDesc& desc,
                                    const Engine::MonitorInfo* monitor);

            private:
                static bool s_classRegistered; // ウィンドウクラス登録フラグ
                HWND m_hWnd;                   // ウィンドウハンドル
                HINSTANCE m_hInstance;         // アプリケーションインスタンスハンドル
                bool m_InputFocused = false;
                bool m_bInputSuppressed = false;
                bool m_bMinimized = false;
                bool m_bIgnoreSuggestedDpiRect = false;
                // 最小化中に画面構成や DPI が変わったら、復帰時にモニターの矩形を当て直す。
                bool m_bBorderlessRefitPending = false;
                Engine::WindowMode m_WindowMode = Engine::WindowMode::Windowed;
                WINDOWPLACEMENT m_WindowedPlacement{};
                DWORD m_WindowedStyle = 0;
                DWORD m_WindowedExStyle = 0;
                uint32_t m_CloseRequestCount = 0; // 前回の取り出しから届いた閉じる要求の回数
                uint32_t m_ModalLoopExitCount = 0; // 前回の取り出しから終わったモーダルのループの回数
                uint32_t m_DisplayEnvironmentChangeCount = 0;
                HMONITOR m_LastMonitor = nullptr;
                WindowsKeyRepeatGate m_KeyRepeatGate;
                bool m_RawMouseEnabled = false;
                bool m_OwnsRawMouseRegistration = false;
                RawMouseMotionTracker m_RawMouseTracker;
                ECursorMode m_RequestedCursorMode=ECursorMode::Normal;
                ECursorMode m_EffectiveCursorMode=ECursorMode::Normal;
                bool m_OwnsCursorClip=false;
                RECT m_LastCursorClip{};
                bool m_isActive;               // アクティブ状態フラグ
                Container::String m_title;     // ウィンドウタイトル
                int m_width;                   // クライアント領域の幅(物理 px)
                int m_height;                  // クライアント領域の高さ(物理 px)
            };

        } // namespace Platform
    } // namespace Core
} // namespace NorvesLib
