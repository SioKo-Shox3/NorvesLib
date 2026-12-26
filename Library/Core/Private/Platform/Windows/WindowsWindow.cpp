#include "Platform/Windows/WindowsWindow.h"
#include "Platform/Windows/WindowsKeyMap.h"
#include "Engine/DisplaySettingsPolicy.h"
#include "Engine/Engine.h"
#include "Input/InputSystem.h"
#include "Logging/LogMacros.h"
#include <algorithm>
#include <stdexcept>
#include <ShellScalingApi.h>
#include <windowsx.h>
#include <cstddef>
#include <cstdint>

using namespace NorvesLib::Core::Container;

namespace NorvesLib
{
    namespace Core
    {
        namespace Platform
        {

            namespace
            {
                void LogWindowModeFailure(const char* operation, const char* message)
                {
                    // ログの処理で上書きされる前にエラーを記録する。
                    const DWORD error = GetLastError();
                    LOG_WARNING("WINDOW_MODE_FAILED operation=%s error=%lu %s", operation, error, message);
                }

                bool ReadWindowStyle(HWND window, int index, DWORD& value)
                {
                    // スタイルが 0 の場合と失敗を区別する。
                    SetLastError(ERROR_SUCCESS);
                    value = static_cast<DWORD>(GetWindowLong(window, index));
                    return value != 0 || GetLastError() == ERROR_SUCCESS;
                }

                bool WriteWindowStyle(HWND window, int index, DWORD value)
                {
                    SetLastError(ERROR_SUCCESS);
                    return SetWindowLong(window, index, static_cast<LONG>(value)) != 0 || GetLastError() == ERROR_SUCCESS;
                }

                // 外枠を含む窓が作業領域に収まるように、画面座標で左上の位置を調整する。
                RECT FitWindowRectToWorkArea(const Engine::DisplayRect& work, int width, int height, POINT position)
                {
                    const int left = std::max(work.Left, std::min<int>(position.x, work.Right - width));
                    const int top = std::max(work.Top, std::min<int>(position.y, work.Bottom - height));
                    return {left, top, left + width, top + height};
                }

                bool IsWindowsKeyRepeat(WPARAM wParam, uint32_t vk, LPARAM lParam, const WindowsKeyRepeatGate &gate)
                {
                    if ((lParam & 0x40000000) == 0)
                    {
                        return false;
                    }

                    // 修飾キーの第30ビットは左右共通なので、今回の側の押下記録を調べる。
                    // フォーカスを得る前から押していたキーもリピートとして扱う。
                    if (wParam == VK_CONTROL || wParam == VK_SHIFT || wParam == VK_MENU)
                    {
                        return gate.CanTranslate(vk, true) || gate.IsHeldBeforeFocus(vk);
                    }
                    return true;
                }

                void ReleaseWindowsKey(uint32_t vk, WindowsKeyRepeatGate &gate, Input::InputSystem &input)
                {
                    const auto code = TranslateWindowsKeyCode(vk);
                    // 解放を補った Shift に後からキーアップが届いても、二重に通知しない。
                    const bool skipReleaseEvent = (vk == VK_LSHIFT || vk == VK_RSHIFT) &&
                        !gate.CanTranslate(vk, true) && !input.GetState().IsKeyDown(code);
                    gate.Release(vk);
                    if (skipReleaseEvent)
                    {
                        return;
                    }

                    if (code != Input::KeyCode::None)
                    {
                        input.InjectKeyEvent(code, Input::InputAction::Released);
                    }
                }
            }

            // 静的変数の初期化
            bool WindowsWindow::s_classRegistered = false;

            WindowsWindow::WindowsWindow()
                : m_hWnd(nullptr), m_hInstance(GetModuleHandle(nullptr)), m_isActive(false), m_title(TEXT("NorvesLib Window")), m_width(800), m_height(600)
            {
            }

            WindowsWindow::~WindowsWindow()
            {
                // ウィンドウが破棄されていない場合は破棄する
                if (m_hWnd)
                {
                    Destroy();
                }
            }

            const TCHAR *WindowsWindow::GetWindowClassName()
            {
                return TEXT("NorvesLibWindowClass");
            }

            LRESULT CALLBACK WindowsWindow::WindowProc(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam)
            {
                // ウィンドウごとにインスタンスを取得
                WindowsWindow *pThis = nullptr;

                if (message == WM_NCCREATE)
                {
                    // ウィンドウ作成時にインスタンスを設定
                    CREATESTRUCT *createStruct = reinterpret_cast<CREATESTRUCT *>(lParam);
                    pThis = static_cast<WindowsWindow *>(createStruct->lpCreateParams);
                    pThis->m_hWnd = hWnd;

                    // ウィンドウにインスタンスを関連付け
                    SetWindowLongPtr(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(pThis));
                }
                else
                {
                    // 既に関連付けられたインスタンスを取得
                    pThis = reinterpret_cast<WindowsWindow *>(GetWindowLongPtr(hWnd, GWLP_USERDATA));
                }

                // InputSystemへの入力注入ヘルパー
                auto *inputSystem = [pThis]()
                    -> NorvesLib::Core::Input::InputSystem *
                {
                    if (NorvesLib::Core::Engine::GEngine &&
                        NorvesLib::Core::Engine::GEngine->GetMainWindow()==pThis)
                    {
                        return &NorvesLib::Core::Engine::GEngine->GetInputSystem();
                    }
                    return nullptr;
                }();

                // メッセージ処理
                switch (message)
                {
                case WM_ACTIVATE:
                    if (pThis)
                    {
                        pThis->m_isActive = (LOWORD(wParam) != WA_INACTIVE);
                        pThis->SetInputFocused(pThis->m_isActive && HIWORD(wParam)==0 && GetFocus()==hWnd);
                    }
                    break;

                case WM_SETFOCUS:
                    if(pThis) pThis->SetInputFocused(pThis->m_isActive && !IsIconic(hWnd));
                    return 0;
                case WM_KILLFOCUS:
                    if(pThis) pThis->SetInputFocused(false);
                    return 0;
                case WM_CLOSE:
                    if (pThis)
                    {
                        if (pThis->m_CloseRequestCount < UINT32_MAX)
                        {
                            ++pThis->m_CloseRequestCount;
                        }
                        return 0;
                    }
                    break;
                case WM_EXITSIZEMOVE:
                case WM_EXITMENULOOP:
                    // ループの間はフレームが止まるので、終わったことを GameThread へ伝える。
                    if (pThis && pThis->m_ModalLoopExitCount < UINT32_MAX)
                    {
                        ++pThis->m_ModalLoopExitCount;
                    }
                    break;
                case WM_NCDESTROY:
                    if(pThis)
                    {
                        pThis->SetInputFocused(false);
                        (void)pThis->SetCursorMode(ECursorMode::Normal);
                        (void)pThis->SetRawMouseEnabled(false);
                        pThis->m_bMinimized = false;
                        pThis->m_bBorderlessRefitPending = false;
                        pThis->m_bInputSuppressed = false;
                        pThis->m_CloseRequestCount = 0;
                        pThis->m_DisplayEnvironmentChangeCount = 0;
                        pThis->m_LastMonitor = nullptr;
                        pThis->m_isActive=false;pThis->m_hWnd=nullptr;
                        SetWindowLongPtr(hWnd,GWLP_USERDATA,0);
                    }
                    break;
                case WM_DESTROY:
                    if(pThis) pThis->SetInputFocused(false);
                    // ウィンドウの破棄
                    PostQuitMessage(0);
                    return 0;

                case WM_SETCURSOR:
                    if(pThis && reinterpret_cast<HWND>(wParam)==hWnd && pThis->HasNativeInputFocus() && LOWORD(lParam)==HTCLIENT &&
                        (pThis->m_EffectiveCursorMode==ECursorMode::Hidden || pThis->m_EffectiveCursorMode==ECursorMode::Locked))
                    {
                        SetCursor(nullptr);return TRUE;
                    }
                    break;
                case WM_GETMINMAXINFO:
                    if (pThis && pThis->m_WindowMode == Engine::WindowMode::Windowed)
                    {
                        int frameWidth = 0;
                        int frameHeight = 0;
                        pThis->GetFrameSize(GetDpiForWindow(hWnd), frameWidth, frameHeight);
                        auto* limits = reinterpret_cast<MINMAXINFO*>(lParam);
                        limits->ptMinTrackSize = {Engine::MinClientWidth + frameWidth, Engine::MinClientHeight + frameHeight};
                        return 0;
                    }
                    break;

                case WM_SYSCOMMAND:
                    if (pThis && pThis->m_WindowMode == Engine::WindowMode::Borderless)
                    {
                        const WPARAM command = wParam & 0xFFF0;
                        if (command == SC_SCREENSAVE || command == SC_MONITORPOWER)
                        {
                            return 0;
                        }
                    }
                    break;

                case WM_DPICHANGED:
                {
                    if (!pThis || !pThis->m_bIgnoreSuggestedDpiRect)
                    {
                        if (pThis && pThis->m_WindowMode == Engine::WindowMode::Borderless)
                        {
                            // DPI に応じた拡縮ではモニターの端が合わなくなる。
                            pThis->RequestBorderlessRefit();
                        }
                        else
                        {
                            const RECT& rect = *reinterpret_cast<const RECT*>(lParam);
                            SetWindowPos(hWnd, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                                         SWP_NOZORDER | SWP_NOACTIVATE);
                        }
                    }
                    if (pThis)
                    {
                        (void)pThis->ApplyCursorMode(true);
                        pThis->CheckMonitorChange();
                    }
                    return 0;
                }
                case WM_SIZE:
                    if (pThis)
                    {
                        if (wParam == SIZE_MINIMIZED)
                        {
                            pThis->SetMinimized(true);
                        }
                        else
                        {
                            pThis->m_width = LOWORD(lParam);
                            pThis->m_height = HIWORD(lParam);
                            if (wParam == SIZE_RESTORED || wParam == SIZE_MAXIMIZED)
                            {
                                pThis->SetMinimized(false);
                                if (pThis->m_bBorderlessRefitPending &&
                                    pThis->m_WindowMode == Engine::WindowMode::Borderless && !IsIconic(hWnd))
                                {
                                    // SetWindowPos から入れ子で届く WM_SIZE で再配置を繰り返さない。
                                    pThis->m_bBorderlessRefitPending = false;
                                    if (!pThis->SetWindowMode(Engine::WindowMode::Borderless))
                                    {
                                        LOG_WARNING("WINDOW_BORDERLESS_REFIT_FAILED 最小化からの復帰時に窓をモニター全体に合わせられませんでした");
                                    }
                                }
                            }
                        }
                    }
                    [[fallthrough]];
                case WM_MOVE:
                    if (pThis)
                    {
                        (void)pThis->ApplyCursorMode(true);
                        if (message == WM_MOVE)
                        {
                            pThis->CheckMonitorChange();
                        }
                    }
                    break;

                case WM_DISPLAYCHANGE:
                    if (pThis)
                    {
                        if (pThis->m_WindowMode == Engine::WindowMode::Borderless)
                        {
                            pThis->RequestBorderlessRefit();
                        }
                        (void)pThis->ApplyCursorMode(true);
                        if (pThis->m_DisplayEnvironmentChangeCount < UINT32_MAX)
                        {
                            ++pThis->m_DisplayEnvironmentChangeCount;
                        }
                        pThis->CheckMonitorChange();
                    }
                    break;

                case WM_INPUT:
                    if(inputSystem && pThis && pThis->AcceptsInput() && pThis->m_RawMouseEnabled)
                    {
                        try { pThis->HandleRawMouseInput(reinterpret_cast<HRAWINPUT>(lParam),*inputSystem); }
                        catch(...)
                        {
                            if(Engine::GEngine) Engine::GEngine->RequestExit(1);
                            try { NORVES_LOG_ERROR("WindowsWindow","Raw mouse配送に失敗したため終了を要求しました"); }
                            catch(...) {}
                        }
                    }
                    // foreground RIM_INPUTも必ず末尾のDefWindowProcでcleanupする。
                    break;
                case WM_INPUT_DEVICE_CHANGE:
                    if(pThis && wParam==GIDC_REMOVAL)
                        pThis->m_RawMouseTracker.Forget(static_cast<uintptr_t>(lParam));
                    break;

                // ========== キーボード入力 ==========
                case WM_KEYDOWN:
                case WM_SYSKEYDOWN:
                    if (inputSystem && pThis && pThis->AcceptsInput())
                    {
                        if (wParam >= 256) break;
                        const auto vk = static_cast<uint32_t>(ResolveWindowsSidedVirtualKey(wParam, lParam));
                        const bool bRepeat = IsWindowsKeyRepeat(wParam, vk, lParam, pThis->m_KeyRepeatGate);
                        if (!pThis->m_KeyRepeatGate.AcceptPress(vk, bRepeat)) break;
                        const auto keyCode = TranslateWindowsKeyCode(vk);
                        if (keyCode != Input::KeyCode::None)
                        {
                            // focus復帰後、押し続けた旧キーのrepeatだけで操作を再開しない。
                            if(bRepeat && !inputSystem->GetState().IsKeyDown(keyCode)) break;
                            inputSystem->InjectKeyEvent(
                                keyCode,
                                bRepeat ? Input::InputAction::Repeat : Input::InputAction::Pressed);
                        }
                    }
                    break;

                case WM_KEYUP:
                case WM_SYSKEYUP:
                    if (inputSystem && pThis && pThis->AcceptsInput())
                    {
                        if (wParam >= 256) break;
                        const auto vk = static_cast<uint32_t>(ResolveWindowsSidedVirtualKey(wParam, lParam));
                        if (wParam != VK_SHIFT)
                        {
                            ReleaseWindowsKey(vk, pThis->m_KeyRepeatGate, *inputSystem);
                            break;
                        }

                        // 左右の Shift を同時に押すと片側の解放通知が届かないことがあるので、通知前に両方の状態を読む。
                        const bool leftDown = (GetKeyState(VK_LSHIFT) & 0x8000) != 0;
                        const bool rightDown = (GetKeyState(VK_RSHIFT) & 0x8000) != 0;
                        if (!leftDown)
                        {
                            ReleaseWindowsKey(VK_LSHIFT, pThis->m_KeyRepeatGate, *inputSystem);
                        }
                        if (!rightDown)
                        {
                            ReleaseWindowsKey(VK_RSHIFT, pThis->m_KeyRepeatGate, *inputSystem);
                        }
                        if (leftDown && rightDown)
                        {
                            // 両方が押下中と報告された場合だけ、スキャンコードで解放する側を決める。
                            ReleaseWindowsKey(vk, pThis->m_KeyRepeatGate, *inputSystem);
                        }
                    }
                    break;

                // ========== 文字入力（IME 確定後の Unicode 文字） ==========
                case WM_CHAR:
                    if (inputSystem && pThis && pThis->AcceptsInput())
                    {
                        // wParam は UTF-16 コードユニット。BMP 範囲はそのままコードポイント。
                        // サロゲートペア（U+10000 以上）は 2 メッセージに分割されて届くが、
                        // ここでは BMP（日本語常用・ASCII を含む）のみ通し、上位/下位
                        // サロゲート（0xD800..0xDFFF）は捨てる（テキスト入力用途では十分）。
                        uint32_t codepoint = static_cast<uint32_t>(wParam);
                        bool bSurrogate = (codepoint >= 0xD800 && codepoint <= 0xDFFF);
                        if (codepoint != 0 && !bSurrogate)
                        {
                            inputSystem->InjectCharEvent(codepoint);
                        }
                    }
                    break;

                // ========== マウスボタン入力 ==========
                case WM_LBUTTONDOWN:
                    if (inputSystem && pThis && pThis->AcceptsInput())
                    {
                        float mx = static_cast<float>(GET_X_LPARAM(lParam));
                        float my = static_cast<float>(GET_Y_LPARAM(lParam));
                        inputSystem->InjectMouseButton(Input::MouseButton::Left, Input::InputAction::Pressed, mx, my);
                    }
                    break;

                case WM_LBUTTONUP:
                    if (inputSystem && pThis && pThis->AcceptsInput())
                    {
                        float mx = static_cast<float>(GET_X_LPARAM(lParam));
                        float my = static_cast<float>(GET_Y_LPARAM(lParam));
                        inputSystem->InjectMouseButton(Input::MouseButton::Left, Input::InputAction::Released, mx, my);
                    }
                    break;

                case WM_RBUTTONDOWN:
                    if (inputSystem && pThis && pThis->AcceptsInput())
                    {
                        float mx = static_cast<float>(GET_X_LPARAM(lParam));
                        float my = static_cast<float>(GET_Y_LPARAM(lParam));
                        inputSystem->InjectMouseButton(Input::MouseButton::Right, Input::InputAction::Pressed, mx, my);
                    }
                    break;

                case WM_RBUTTONUP:
                    if (inputSystem && pThis && pThis->AcceptsInput())
                    {
                        float mx = static_cast<float>(GET_X_LPARAM(lParam));
                        float my = static_cast<float>(GET_Y_LPARAM(lParam));
                        inputSystem->InjectMouseButton(Input::MouseButton::Right, Input::InputAction::Released, mx, my);
                    }
                    break;

                case WM_MBUTTONDOWN:
                    if (inputSystem && pThis && pThis->AcceptsInput())
                    {
                        float mx = static_cast<float>(GET_X_LPARAM(lParam));
                        float my = static_cast<float>(GET_Y_LPARAM(lParam));
                        inputSystem->InjectMouseButton(Input::MouseButton::Middle, Input::InputAction::Pressed, mx, my);
                    }
                    break;

                case WM_MBUTTONUP:
                    if (inputSystem && pThis && pThis->AcceptsInput())
                    {
                        float mx = static_cast<float>(GET_X_LPARAM(lParam));
                        float my = static_cast<float>(GET_Y_LPARAM(lParam));
                        inputSystem->InjectMouseButton(Input::MouseButton::Middle, Input::InputAction::Released, mx, my);
                    }
                    break;

                case WM_XBUTTONDOWN:
                case WM_XBUTTONUP:
                    if(inputSystem && pThis && pThis->AcceptsInput())
                    {
                        const auto nativeButton=GET_XBUTTON_WPARAM(wParam);
                        if(nativeButton!=XBUTTON1 && nativeButton!=XBUTTON2) break;
                        const auto button=nativeButton==XBUTTON1 ? Input::MouseButton::X1 : Input::MouseButton::X2;
                        inputSystem->InjectMouseButton(button,message==WM_XBUTTONDOWN ? Input::InputAction::Pressed : Input::InputAction::Released,
                            static_cast<float>(GET_X_LPARAM(lParam)),static_cast<float>(GET_Y_LPARAM(lParam)));
                    }
                    return TRUE;

                // ========== マウス移動 ==========
                case WM_MOUSEMOVE:
                    if (inputSystem && pThis && pThis->AcceptsInput())
                    {
                        float mx = static_cast<float>(GET_X_LPARAM(lParam));
                        float my = static_cast<float>(GET_Y_LPARAM(lParam));
                        inputSystem->InjectMouseMove(mx, my, pThis->m_EffectiveCursorMode!=ECursorMode::Locked);
                    }
                    break;

                // ========== マウススクロール ==========
                case WM_MOUSEHWHEEL:
                    if(inputSystem && pThis && pThis->AcceptsInput())
                    {
                        const float delta=static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam))/static_cast<float>(WHEEL_DELTA);
                        (void)inputSystem->InjectMouseScrollAxes(0,delta);
                    }
                    break;
                case WM_MOUSEWHEEL:
                    if (inputSystem && pThis && pThis->AcceptsInput())
                    {
                        float delta = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / static_cast<float>(WHEEL_DELTA);
                        inputSystem->InjectMouseScroll(delta);
                    }
                    break;
                }

                // 標準のウィンドウプロシージャを呼び出す
                return DefWindowProc(hWnd, message, wParam, lParam);
            }

            bool WindowsWindow::SetCursorMode(ECursorMode mode) noexcept
            {
                if(!IsValidCursorMode(mode)) return false;
                m_RequestedCursorMode=mode;
                return ApplyCursorMode();
            }

            bool WindowsWindow::HasNativeInputFocus() const noexcept
            {
                return m_hWnd && m_InputFocused && GetFocus()==m_hWnd && GetForegroundWindow()==m_hWnd;
            }

            bool WindowsWindow::ApplyCursorMode(bool forceClip) noexcept
            {
                // Clipは共有resource。外部変更された矩形を自分のものとして解除しない。
                if(m_OwnsCursorClip)
                {
                    RECT current{};
                    if(!GetClipCursor(&current)) return false;
                    if(!EqualRect(&current,&m_LastCursorClip)) m_OwnsCursorClip=false;
                }
                // message処理前の同期でも、別applicationが既にforegroundなら再獲得しない。
                auto mode=HasNativeInputFocus() && IsWindowVisible(m_hWnd) && !IsIconic(m_hWnd)
                    ? m_RequestedCursorMode : ECursorMode::Normal;
                RECT clip{};
                bool confine=mode==ECursorMode::Confined || mode==ECursorMode::Locked;
                if(confine)
                {
                    if(!GetClientRect(m_hWnd,&clip)) return false;
                    if(clip.right<=clip.left || clip.bottom<=clip.top) { mode=ECursorMode::Normal;confine=false; }
                    else
                    {
                        POINT topLeft{clip.left,clip.top},bottomRight{clip.right,clip.bottom};
                        if(!ClientToScreen(m_hWnd,&topLeft) || !ClientToScreen(m_hWnd,&bottomRight)) return false;
                        clip={topLeft.x,topLeft.y,bottomRight.x,bottomRight.y};
                    }
                }
                const bool geometryChanged=confine && (forceClip || !m_OwnsCursorClip || !EqualRect(&clip,&m_LastCursorClip));
                if(confine)
                {
                    if(geometryChanged && !ClipCursor(&clip)) return false;
                    m_OwnsCursorClip=true;m_LastCursorClip=clip;
                }
                else if(m_OwnsCursorClip)
                {
                    if(!ClipCursor(nullptr)) return false;
                    m_OwnsCursorClip=false;
                }
                const bool modeChanged=m_EffectiveCursorMode!=mode;
                m_EffectiveCursorMode=mode;
                if(modeChanged || geometryChanged)
                {
                    // Clipによる自動移動を次のlegacy入力で物理移動として扱わない。
                    if(Engine::GEngine && Engine::GEngine->GetMainWindow()==this)
                        Engine::GEngine->GetInputSystem().ResetAbsoluteMouseTracking();
                    UpdateCursorAppearance();
                }
                return true;
            }

            void WindowsWindow::UpdateCursorAppearance() noexcept
            {
                POINT screen{};
                if(!m_hWnd || !GetCursorPos(&screen) || WindowFromPoint(screen)!=m_hWnd) return;
                POINT client=screen;RECT bounds{};
                if(!ScreenToClient(m_hWnd,&client) || !GetClientRect(m_hWnd,&bounds) || !PtInRect(&bounds,client)) return;
                if(HasNativeInputFocus() && (m_EffectiveCursorMode==ECursorMode::Hidden || m_EffectiveCursorMode==ECursorMode::Locked))
                    SetCursor(nullptr);
                else
                {
                    auto cursor=reinterpret_cast<HCURSOR>(GetClassLongPtr(m_hWnd,GCLP_HCURSOR));
                    if(!cursor) cursor=LoadCursor(nullptr,IDC_ARROW);
                    SetCursor(cursor);
                }
            }

            bool WindowsWindow::SetRawMouseEnabled(bool enabled) noexcept
            {
                // OSの解除に失敗しても、disconnect後の入力配送は即座に止める。
                m_RawMouseEnabled=false;m_RawMouseTracker.Clear();
                if(!enabled && !m_OwnsRawMouseRegistration) return true;
                if(enabled && (!m_hWnd || !Engine::GEngine || Engine::GEngine->GetMainWindow()!=this)) return false;
                RAWINPUTDEVICE devices[256]{};
                UINT capacity=256;
                const UINT count=GetRegisteredRawInputDevices(devices,&capacity,sizeof(RAWINPUTDEVICE));
                if(count==static_cast<UINT>(-1) || count>256) return false;
                const RAWINPUTDEVICE* mouse=nullptr;
                bool pageWide=false;
                for(UINT i=0;i<count;++i)
                {
                    if(devices[i].usUsagePage!=1) continue;
                    if(devices[i].usUsage==2) mouse=&devices[i];
                    if(devices[i].usUsage==0 && (devices[i].dwFlags & RIDEV_PAGEONLY)!=0) pageWide=true;
                }
                const bool owns=mouse && m_OwnsRawMouseRegistration && mouse->hwndTarget==m_hWnd && mouse->dwFlags==RIDEV_DEVNOTIFY;
                if(!owns) m_OwnsRawMouseRegistration=false;
                if(!enabled)
                {
                    // page-wide/foreign登録には触れず、一致した自分のmouse entryだけ解除する。
                    if(owns)
                    {
                        RAWINPUTDEVICE remove{1,2,RIDEV_REMOVE,nullptr};
                        if(!RegisterRawInputDevices(&remove,1,sizeof(remove))) return false;
                    }
                    m_OwnsRawMouseRegistration=false;return true;
                }
                if(pageWide) return false; // PAGEONLYもmouse classを包含する。
                if(mouse)
                {
                    m_RawMouseEnabled=owns;return owns;
                }
                RAWINPUTDEVICE request{1,2,RIDEV_DEVNOTIFY,m_hWnd};
                if(!RegisterRawInputDevices(&request,1,sizeof(request))) return false;
                m_OwnsRawMouseRegistration=true;m_RawMouseEnabled=true;return true;
            }

            void WindowsWindow::HandleRawMouseInput(HRAWINPUT handle,Input::InputSystem& input)
            {
                RAWINPUT raw{};
                UINT size=sizeof(raw);
                const UINT read=GetRawInputData(handle,RID_INPUT,&raw,&size,sizeof(RAWINPUTHEADER));
                if(read==static_cast<UINT>(-1) || read>sizeof(raw) ||
                    read<offsetof(RAWINPUT,data)+sizeof(RAWMOUSE) || raw.header.dwSize!=read || raw.header.dwType!=RIM_TYPEMOUSE) return;
                const auto device=reinterpret_cast<uintptr_t>(raw.header.hDevice);
                RawMouseDelta delta;
                if((raw.data.mouse.usFlags & MOUSE_ATTRIBUTES_CHANGED)!=0) m_RawMouseTracker.Forget(device);
                if((raw.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)!=0)
                {
                    const bool virtualDesktop=(raw.data.mouse.usFlags & MOUSE_VIRTUAL_DESKTOP)!=0;
                    RawMouseDesktop desktop;
                    desktop.Virtual=virtualDesktop;
                    desktop.Left=virtualDesktop ? GetSystemMetrics(SM_XVIRTUALSCREEN) : 0;
                    desktop.Top=virtualDesktop ? GetSystemMetrics(SM_YVIRTUALSCREEN) : 0;
                    desktop.Width=GetSystemMetrics(virtualDesktop ? SM_CXVIRTUALSCREEN : SM_CXSCREEN);
                    desktop.Height=GetSystemMetrics(virtualDesktop ? SM_CYVIRTUALSCREEN : SM_CYSCREEN);
                    if(!m_RawMouseTracker.Absolute(device,raw.data.mouse.lLastX,raw.data.mouse.lLastY,desktop,delta))
                    {
                        m_RawMouseTracker.Forget(device);return;
                    }
                }
                else delta=m_RawMouseTracker.Relative(device,raw.data.mouse.lLastX,raw.data.mouse.lLastY);
                // button/wheelはlegacy messageで一度だけ供給する。
                if(delta.X!=0 || delta.Y!=0) (void)input.InjectRawMouseDelta(delta.X,delta.Y);
            }

            bool WindowsWindow::ShouldTranslateKeyMessage(WPARAM key,LPARAM flags) const
            {
                if(!AcceptsInput() || key>=256 || !Engine::GEngine || Engine::GEngine->GetMainWindow()!=this) return false;
                const auto vk = static_cast<uint32_t>(ResolveWindowsSidedVirtualKey(key, flags));
                const bool repeat = IsWindowsKeyRepeat(key, vk, flags, m_KeyRepeatGate);
                if (!m_KeyRepeatGate.CanTranslate(vk, repeat)) return false;
                const auto code = TranslateWindowsKeyCode(vk);
                return !repeat || code==Input::KeyCode::None || Engine::GEngine->GetInputSystem().GetState().IsKeyDown(code);
            }

            void WindowsWindow::SetInputSuppressed(bool suppressed) noexcept
            {
                if (m_bInputSuppressed == suppressed) return;
                m_bInputSuppressed = suppressed;
                m_KeyRepeatGate.Clear();
                m_RawMouseTracker.Clear();
            }

            void WindowsWindow::SetInputFocused(bool focused) noexcept
            {
                if(m_InputFocused==focused) return;
                m_InputFocused=focused;
                m_KeyRepeatGate.Clear();
                if (focused)
                {
                    constexpr int modifiers[] = {VK_LCONTROL, VK_RCONTROL, VK_LSHIFT, VK_RSHIFT, VK_LMENU, VK_RMENU};
                    for (int vk : modifiers)
                    {
                        if ((GetKeyState(vk) & 0x8000) != 0)
                        {
                            m_KeyRepeatGate.MarkHeldBeforeFocus(vk);
                        }
                    }
                }
                m_RawMouseTracker.Clear();
                (void)ApplyCursorMode();
                try { NotifyInputFocusChanged(focused); }
                catch(...)
                {
                    // 新しいfocus配送の例外をWin32のcallback境界から出さない。
                    if(Engine::GEngine) Engine::GEngine->RequestExit(1);
                    try { NORVES_LOG_ERROR("WindowsWindow","入力focus通知に失敗したため終了を要求しました"); }
                    catch(...) {}
                }
            }

            void WindowsWindow::SetMinimized(bool minimized) noexcept
            {
                if (m_bMinimized == minimized) return;
                m_bMinimized = minimized;
                try { NotifyMinimizedChanged(minimized); }
                catch (...)
                {
                    if (Engine::GEngine) Engine::GEngine->RequestExit(1);
                    try { NORVES_LOG_ERROR("WindowsWindow", "最小化状態の通知に失敗したため終了を要求しました"); }
                    catch (...) {}
                }
            }

            void WindowsWindow::CheckMonitorChange() noexcept
            {
                // 最小化に伴う画面外への移動では、最後の表示先を保つ。
                if (!m_hWnd || m_bMinimized || IsIconic(m_hWnd))
                {
                    return;
                }

                const HMONITOR monitor = MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTONEAREST);
                if (!monitor || monitor == m_LastMonitor)
                {
                    return;
                }
                if (m_LastMonitor && m_DisplayEnvironmentChangeCount < UINT32_MAX)
                {
                    ++m_DisplayEnvironmentChangeCount;
                }
                m_LastMonitor = monitor;
            }

            uint32_t WindowsWindow::ConsumeCloseRequests() noexcept
            {
                const uint32_t count = m_CloseRequestCount;
                m_CloseRequestCount = 0;
                return count;
            }

            uint32_t WindowsWindow::ConsumeModalLoopExits() noexcept
            {
                const uint32_t count = m_ModalLoopExitCount;
                m_ModalLoopExitCount = 0;
                return count;
            }

            uint32_t WindowsWindow::ConsumeDisplayEnvironmentChanges() noexcept
            {
                const uint32_t count = m_DisplayEnvironmentChangeCount;
                m_DisplayEnvironmentChangeCount = 0;
                return count;
            }

            bool WindowsWindow::RegisterWindowClass()
            {
                // ウィンドウクラスが既に登録されている場合は成功とする
                if (s_classRegistered)
                {
                    return true;
                }

                // ウィンドウクラスの設定
                WNDCLASSEX wcex = {};
                wcex.cbSize = sizeof(WNDCLASSEX);
                wcex.style = CS_HREDRAW | CS_VREDRAW;
                wcex.lpfnWndProc = WindowProc;
                wcex.cbClsExtra = 0;
                wcex.cbWndExtra = 0;
                wcex.hInstance = m_hInstance;
                wcex.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
                wcex.hCursor = LoadCursor(nullptr, IDC_ARROW);
                wcex.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
                wcex.lpszMenuName = nullptr;
                wcex.lpszClassName = GetWindowClassName();
                wcex.hIconSm = LoadIcon(nullptr, IDI_APPLICATION);

                // ウィンドウクラスの登録
                if (!RegisterClassEx(&wcex))
                {
                    // 登録失敗
                    return false;
                }

                // 登録成功
                s_classRegistered = true;
                return true;
            }

            bool WindowsWindow::AdjustWindowSize(DWORD style, DWORD exStyle, UINT dpi, int& width, int& height)
            {
                // クライアント領域が指定されたサイズになるようにウィンドウサイズを調整
                RECT rect = {0, 0, width, height};
                if (!AdjustWindowRectExForDpi(&rect, style, FALSE, exStyle, dpi))
                {
                    return false;
                }
                width = rect.right - rect.left;
                height = rect.bottom - rect.top;
                return true;
            }

            bool WindowsWindow::GetFrameSize(UINT dpi, int& width, int& height) const
            {
                DWORD style = 0;
                DWORD exStyle = 0;
                width = 0;
                height = 0;
                // 最大化中も、通常の大きさに戻したときの外枠を求める。
                return ReadWindowStyle(m_hWnd, GWL_STYLE, style) && ReadWindowStyle(m_hWnd, GWL_EXSTYLE, exStyle) &&
                       AdjustWindowSize(style & ~WS_MAXIMIZE, exStyle, dpi, width, height);
            }

            bool WindowsWindow::ReadMonitorInfo(HMONITOR monitor, Engine::MonitorInfo& info)
            {
                MONITORINFOEXW native{};
                native.cbSize = sizeof(native);
                if (!monitor || !GetMonitorInfoW(monitor, &native))
                {
                    return false;
                }

                const RECT& screen = native.rcMonitor;
                const RECT& work = native.rcWork;
                info.MonitorRect = {screen.left, screen.top, screen.right, screen.bottom};
                info.WorkRect = {work.left, work.top, work.right, work.bottom};
                info.bPrimary = (native.dwFlags & MONITORINFOF_PRIMARY) != 0;
                UINT dpiX = 0;
                UINT dpiY = 0;
                info.Dpi = SUCCEEDED(GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)) ? dpiX : 96;

                // UTF-8 に変換してから、末尾の文字が途中で切れない位置に終端を置く。
                char name[3 * CCHDEVICENAME]{};
                const int count = WideCharToMultiByte(CP_UTF8, 0, native.szDevice, -1, name, sizeof(name), nullptr, nullptr);
                size_t length = count > 0 ? static_cast<size_t>(count - 1) : 0;
                length = std::min(length, sizeof(info.DeviceName) - 1);
                while (length > 0 && (name[length] & 0xC0) == 0x80)
                {
                    --length;
                }
                std::copy_n(name, length, info.DeviceName);
                info.DeviceName[length] = '\0';
                return true;
            }

            HMONITOR WindowsWindow::FindMonitor(const char* deviceName, Engine::MonitorInfo& info)
            {
                if (!deviceName || !*deviceName)
                {
                    const HMONITOR primary = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
                    return ReadMonitorInfo(primary, info) ? primary : nullptr;
                }

                struct Search
                {
                    const char* DeviceName;
                    Engine::MonitorInfo& Info;
                    HMONITOR Result = nullptr;
                } search{deviceName, info};

                EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL
                {
                    auto& query = *reinterpret_cast<Search*>(data);
                    if (ReadMonitorInfo(monitor, query.Info) &&
                        Engine::Detail::IsSameMonitorDeviceName(query.Info.DeviceName, query.DeviceName))
                    {
                        query.Result = monitor;
                        return FALSE;
                    }
                    return TRUE;
                }, reinterpret_cast<LPARAM>(&search));
                return search.Result;
            }

            bool WindowsWindow::ReadClientSize(int& width, int& height) const
            {
                RECT client{};
                if (!GetClientRect(m_hWnd, &client))
                {
                    return false;
                }
                width = client.right - client.left;
                height = client.bottom - client.top;
                return true;
            }

            bool WindowsWindow::ApplyWindowRect(const Engine::DisplayRect& rect, HWND insertAfter, UINT flags)
            {
                // 移動先の物理 px で指定済みなので、途中の WM_DPICHANGED で矩形を変えさせない。
                const bool bPrevious = m_bIgnoreSuggestedDpiRect;
                m_bIgnoreSuggestedDpiRect = true;
                const BOOL bApplied = SetWindowPos(m_hWnd, insertAfter, rect.Left, rect.Top, rect.GetWidth(), rect.GetHeight(), flags);
                m_bIgnoreSuggestedDpiRect = bPrevious;
                return bApplied != FALSE;
            }

            void WindowsWindow::RequestBorderlessRefit()
            {
                m_bBorderlessRefitPending = IsIconic(m_hWnd) != FALSE;
                if (!m_bBorderlessRefitPending)
                {
                    SetWindowMode(Engine::WindowMode::Borderless);
                }
            }

            bool WindowsWindow::ApplyBorderlessRect(const Engine::MonitorInfo& monitor)
            {
                if (!ApplyWindowRect(Engine::Detail::ComputeBorderlessRect(monitor), HWND_TOP,
                                     SWP_FRAMECHANGED | SWP_NOOWNERZORDER | SWP_NOACTIVATE))
                {
                    LogWindowModeFailure("SetWindowPos", "モニター全体に窓を合わせられませんでした");
                    return false;
                }
                m_WindowMode = Engine::WindowMode::Borderless;
                if (!ReadClientSize(m_width, m_height))
                {
                    LogWindowModeFailure("GetClientRect", "窓の実寸を取得できませんでした");
                    return false;
                }
                return true;
            }

            bool WindowsWindow::RestoreWindowedPlacement()
            {
                // 作成直後に保存した窓でも、復元時点の表示・非表示を保つ。
                const bool bVisible = IsWindowVisible(m_hWnd) != FALSE;
                // 最大化済みの印があると SetWindowPlacement が最大化時の寸法を適用しない。
                // 最大化・最小化の状態は showCmd で復元する。
                const DWORD baseStyle = m_WindowedStyle & ~(WS_MAXIMIZE | WS_MINIMIZE);
                const DWORD style = bVisible ? baseStyle | WS_VISIBLE : baseStyle & ~WS_VISIBLE;
                WINDOWPLACEMENT placement = m_WindowedPlacement;
                if (!bVisible)
                {
                    placement.showCmd = SW_HIDE;
                }
                else if (placement.showCmd == SW_HIDE)
                {
                    placement.showCmd = SW_SHOWNORMAL;
                }

                if (!WriteWindowStyle(m_hWnd, GWL_STYLE, style) ||
                    !WriteWindowStyle(m_hWnd, GWL_EXSTYLE, m_WindowedExStyle))
                {
                    LogWindowModeFailure("SetWindowLong", "窓のスタイルを復元できませんでした");
                    return false;
                }

                // 保存したモニターに戻る途中でボーダレスの矩形を当て直さない。
                const bool bPrevious = m_bIgnoreSuggestedDpiRect;
                m_bIgnoreSuggestedDpiRect = true;
                const BOOL bPlaced = SetWindowPlacement(m_hWnd, &placement);
                const BOOL bApplied = bPlaced && SetWindowPos(m_hWnd, nullptr, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE);
                m_bIgnoreSuggestedDpiRect = bPrevious;
                if (!bApplied)
                {
                    LogWindowModeFailure(bPlaced ? "SetWindowPos" : "SetWindowPlacement", "窓の位置と外枠を復元できませんでした");
                    return false;
                }
                m_WindowMode = Engine::WindowMode::Windowed;
                m_bBorderlessRefitPending = false;
                if (!ReadClientSize(m_width, m_height))
                {
                    LogWindowModeFailure("GetClientRect", "窓の実寸を取得できませんでした");
                    return false;
                }
                return true;
            }

            bool WindowsWindow::SetWindowMode(Engine::WindowMode mode)
            {
                if (!m_hWnd || IsIconic(m_hWnd))
                {
                    return false;
                }
                if (mode == Engine::WindowMode::Windowed)
                {
                    return m_WindowMode == mode || RestoreWindowedPlacement();
                }

                Engine::MonitorInfo monitor;
                if (!ReadMonitorInfo(MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTONEAREST), monitor))
                {
                    LogWindowModeFailure("ReadMonitorInfo", "表示先のモニターを取得できませんでした");
                    return false;
                }
                if (m_WindowMode == Engine::WindowMode::Borderless)
                {
                    // モニター移動や解像度変更の後も、復元先を変えずに画面全体を覆う。
                    return ApplyBorderlessRect(monitor);
                }

                m_WindowedPlacement.length = sizeof(m_WindowedPlacement);
                if (!GetWindowPlacement(m_hWnd, &m_WindowedPlacement) ||
                    !ReadWindowStyle(m_hWnd, GWL_STYLE, m_WindowedStyle) ||
                    !ReadWindowStyle(m_hWnd, GWL_EXSTYLE, m_WindowedExStyle))
                {
                    LogWindowModeFailure("SavePlacement", "窓の位置とスタイルを保存できませんでした");
                    return false;
                }

                // 最大化の記録は復元用に残し、ボーダレスの窓自体は最大化しない。
                if (IsZoomed(m_hWnd))
                {
                    ShowWindow(m_hWnd, SW_RESTORE);
                }
                const DWORD style = (m_WindowedStyle & ~(WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZEBOX |
                                                          WS_MAXIMIZE | WS_MINIMIZE)) | WS_POPUP;
                const DWORD exStyle = m_WindowedExStyle & ~(WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_DLGMODALFRAME | WS_EX_STATICEDGE);
                if (!WriteWindowStyle(m_hWnd, GWL_STYLE, style) || !WriteWindowStyle(m_hWnd, GWL_EXSTYLE, exStyle))
                {
                    LogWindowModeFailure("SetWindowLong", "ボーダレスのスタイルを設定できませんでした");
                    RestoreWindowedPlacement();
                    return false;
                }
                if (!ApplyBorderlessRect(monitor))
                {
                    RestoreWindowedPlacement();
                    return false;
                }
                return true;
            }

            bool WindowsWindow::Create(const String &title, int width, int height)
            {
                // 3 引数の呼び出しでは従来どおり主画面全体の中央に指定寸法で作る。
                WindowCreateDesc desc;
                desc.ClientWidth = width;
                desc.ClientHeight = height;
                desc.bFitToWorkArea = false;
                return CreateInternal(title, desc, nullptr);
            }

            bool WindowsWindow::Create(const String& title, const WindowCreateDesc& desc)
            {
                Engine::MonitorInfo monitor;
                HMONITOR target = FindMonitor(desc.MonitorDeviceName, monitor);
                if (!target && desc.MonitorDeviceName[0])
                {
                    LOG_INFO("WINDOW_MONITOR_UNKNOWN monitor=%.*s 指定のモニターが見つからないため主モニターを使います",
                             static_cast<int>(sizeof(desc.MonitorDeviceName)), desc.MonitorDeviceName);
                    target = FindMonitor(nullptr, monitor);
                }
                return CreateInternal(title, desc, target ? &monitor : nullptr);
            }

            bool WindowsWindow::CreateInternal(const String& title, const WindowCreateDesc& desc,
                                               const Engine::MonitorInfo* monitor)
            {
                m_WindowMode = Engine::WindowMode::Windowed;
                m_title = title;
                if (!RegisterWindowClass())
                {
                    return false;
                }

                DWORD style = WS_OVERLAPPEDWINDOW;
                if (!desc.bResizable)
                {
                    style &= ~(WS_THICKFRAME | WS_MAXIMIZEBOX);
                }
                const DWORD exStyle = WS_EX_APPWINDOW | WS_EX_WINDOWEDGE;
                const UINT dpi = monitor ? monitor->Dpi : GetDpiForSystem();
                Engine::ClientSize size{desc.ClientWidth, desc.ClientHeight};
                if (monitor && desc.bFitToWorkArea)
                {
                    int frameWidth = 0;
                    int frameHeight = 0;
                    AdjustWindowSize(style, exStyle, dpi, frameWidth, frameHeight);
                    size = Engine::Detail::FitClientSizeToWorkArea(size, monitor->WorkRect, frameWidth, frameHeight);
                }
                m_width = size.Width;
                m_height = size.Height;
                int windowWidth = size.Width;
                int windowHeight = size.Height;
                AdjustWindowSize(style, exStyle, dpi, windowWidth, windowHeight);

                int posX;
                int posY;
                if (monitor)
                {
                    const auto rect = Engine::Detail::CenterRectInWorkArea(monitor->WorkRect, windowWidth, windowHeight);
                    posX = rect.Left;
                    posY = rect.Top;
                }
                else
                {
                    posX = (GetSystemMetrics(SM_CXSCREEN) - windowWidth) / 2;
                    posY = (GetSystemMetrics(SM_CYSCREEN) - windowHeight) / 2;
                }

                // ウィンドウの作成
                m_hWnd = CreateWindowEx(
                    exStyle,              // 拡張ウィンドウスタイル
                    GetWindowClassName(), // ウィンドウクラス名
                    m_title.c_str(),      // ウィンドウタイトル
                    style,                // ウィンドウスタイル
                    posX,                 // ウィンドウX座標
                    posY,                 // ウィンドウY座標
                    windowWidth,          // ウィンドウ幅
                    windowHeight,         // ウィンドウ高さ
                    nullptr,              // 親ウィンドウ
                    nullptr,              // メニュー
                    m_hInstance,          // インスタンスハンドル
                    this                  // ユーザーデータ（自身のポインタ）
                );

                // ウィンドウ作成チェック
                if (!m_hWnd)
                {
                    return false;
                }

                const UINT windowDpi = GetDpiForWindow(m_hWnd);
                if (windowDpi != dpi)
                {
                    windowWidth = size.Width;
                    windowHeight = size.Height;
                    AdjustWindowSize(style, exStyle, windowDpi, windowWidth, windowHeight);
                    SetWindowPos(m_hWnd, nullptr, 0, 0, windowWidth, windowHeight,
                                 SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
                }

                if (ReadClientSize(m_width, m_height))
                {
                    LOG_INFO("WindowsWindow dpi=%u client=%dx%d", windowDpi, m_width, m_height);
                }

                // 表示前に通常の窓の位置を保存し、切り替えに失敗しても作成済みの窓を使う。
                if (desc.Mode == Engine::WindowMode::Borderless && !SetWindowMode(desc.Mode))
                {
                    LOG_WARNING("WINDOW_BORDERLESS_CREATE_FAILED ボーダレスに切り替えられませんでした");
                }
                // 作成中の位置調整は数えず、調整後の表示先を基準にする。
                m_LastMonitor = MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTONEAREST);
                m_DisplayEnvironmentChangeCount = 0;
                return true;
            }

            void WindowsWindow::Destroy()
            {
                SetInputFocused(false);
                (void)SetCursorMode(ECursorMode::Normal);
                (void)SetRawMouseEnabled(false);
                // ウィンドウが存在する場合のみ
                if (m_hWnd)
                {
                    DestroyWindow(m_hWnd);
                    m_hWnd = nullptr;
                }
            }

            void WindowsWindow::Show()
            {
                if (m_hWnd)
                {
                    ShowWindow(m_hWnd, SW_SHOW);
                    UpdateWindow(m_hWnd);
                }
            }

            void WindowsWindow::ShowInBackground()
            {
                if (m_hWnd)
                {
                    // アクティブにせずに表示し、Z 順の最後へ回す（使っている人の作業を遮らない）。
                    // 最小化はしない（バックバッファの大きさが 0 になり、描画と撮影が止まる）。
                    ShowWindow(m_hWnd, SW_SHOWNOACTIVATE);
                    SetWindowPos(m_hWnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
                    UpdateWindow(m_hWnd);
                }
            }

            void WindowsWindow::Hide()
            {
                SetInputFocused(false);
                if (m_hWnd)
                {
                    ShowWindow(m_hWnd, SW_HIDE);
                }
            }

            void WindowsWindow::SetTitle(const String &title)
            {
                m_title = title;
                if (m_hWnd)
                {
                    SetWindowText(m_hWnd, m_title.c_str());
                }
            }

            void WindowsWindow::Resize(int width, int height)
            {
                m_width = width;
                m_height = height;

                if (m_hWnd)
                {
                    // クライアント領域のサイズを調整
                    DWORD style = static_cast<DWORD>(GetWindowLong(m_hWnd, GWL_STYLE));
                    DWORD exStyle = static_cast<DWORD>(GetWindowLong(m_hWnd, GWL_EXSTYLE));

                    // ウィンドウサイズの調整
                    int windowWidth = width;
                    int windowHeight = height;
                    AdjustWindowSize(style, exStyle, GetDpiForWindow(m_hWnd), windowWidth, windowHeight);

                    // ウィンドウサイズの変更
                    SetWindowPos(
                        m_hWnd,
                        nullptr,
                        0, 0, // 座標は変更しない
                        windowWidth, windowHeight,
                        SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
                }
            }

            Container::VariableArray<Engine::MonitorInfo> WindowsWindow::EnumerateMonitors() const
            {
                Container::VariableArray<Engine::MonitorInfo> monitors;
                const auto collect = [](HMONITOR monitor, HDC, LPRECT, LPARAM data) -> BOOL
                {
                    Engine::MonitorInfo info;
                    if (ReadMonitorInfo(monitor, info))
                    {
                        // Win32 のコールバックを越えて例外を伝えない。
                        try
                        {
                            reinterpret_cast<decltype(monitors)*>(data)->push_back(info);
                        }
                        catch (...)
                        {
                            return FALSE;
                        }
                    }
                    return TRUE;
                };
                if (!EnumDisplayMonitors(nullptr, nullptr, collect, reinterpret_cast<LPARAM>(&monitors)))
                {
                    monitors.clear();
                }
                return monitors;
            }

            float WindowsWindow::GetDpiScale() const
            {
                return Engine::Detail::DpiToScale(m_hWnd ? GetDpiForWindow(m_hWnd) : GetDpiForSystem());
            }

            Container::VariableArray<Engine::ClientSize> WindowsWindow::GetResolutionCandidates(
                Engine::WindowMode mode, const char* monitorDeviceName, Engine::ClientSize& current) const
            {
                const auto monitors = EnumerateMonitors();
                const int32_t index = Engine::Detail::ResolveMonitorIndex(monitors.data(), monitors.size(), monitorDeviceName);
                if (index < 0)
                {
                    return IWindow::GetResolutionCandidates(mode, monitorDeviceName, current);
                }

                const auto& monitor = monitors[index];
                if (mode == Engine::WindowMode::Borderless)
                {
                    current = {monitor.MonitorRect.GetWidth(), monitor.MonitorRect.GetHeight()};
                    return Engine::Detail::BuildResolutionCandidates(mode, monitor, 0, 0, current);
                }

                // 選択先の DPI で通常表示の外枠を求める。取得できなければ幅・高さは 0 のまま使う。
                int frameWidth = 0;
                int frameHeight = 0;
                if (m_hWnd && m_WindowMode == Engine::WindowMode::Windowed)
                {
                    GetFrameSize(monitor.Dpi, frameWidth, frameHeight);
                }
                else if (m_hWnd && m_WindowedStyle != 0)
                {
                    const DWORD style = m_WindowedStyle & ~(WS_MAXIMIZE | WS_MINIMIZE);
                    AdjustWindowSize(style, m_WindowedExStyle, monitor.Dpi, frameWidth, frameHeight);
                }
                else
                {
                    AdjustWindowSize(WS_OVERLAPPEDWINDOW, WS_EX_APPWINDOW | WS_EX_WINDOWEDGE,
                                     monitor.Dpi, frameWidth, frameHeight);
                }

                auto candidates = Engine::Detail::BuildResolutionCandidates(mode, monitor, frameWidth, frameHeight, current);
                current = Engine::Detail::FitClientSizeToWorkArea(current, monitor.WorkRect, frameWidth, frameHeight);
                return candidates;
            }

            RECT WindowsWindow::BuildNormalPosition(const Engine::MonitorInfo& monitor, Engine::ClientSize size,
                                                    const RECT* normalHint, DWORD exStyle) const
            {
                int frameWidth = 0;
                int frameHeight = 0;
                if (!GetFrameSize(monitor.Dpi, frameWidth, frameHeight))
                {
                    return {};
                }
                const auto& work = monitor.WorkRect;
                size = Engine::Detail::FitClientSizeToWorkArea(size, work, frameWidth, frameHeight);
                const int width = size.Width + frameWidth;
                const int height = size.Height + frameHeight;

                // 通常の窓の rcNormalPosition は作業領域の座標、ツールウィンドウは画面座標を使う。
                POINT offset{};
                if (!(exStyle & WS_EX_TOOLWINDOW))
                {
                    offset.x = work.Left - monitor.MonitorRect.Left;
                    offset.y = work.Top - monitor.MonitorRect.Top;
                }

                RECT rect{};
                if (normalHint && !IsRectEmpty(normalHint))
                {
                    const POINT position{normalHint->left + offset.x, normalHint->top + offset.y};
                    rect = FitWindowRectToWorkArea(work, width, height, position);
                }
                else
                {
                    const auto center = Engine::Detail::CenterRectInWorkArea(work, width, height);
                    rect = {center.Left, center.Top, center.Right, center.Bottom};
                }
                return {rect.left - offset.x, rect.top - offset.y, rect.right - offset.x, rect.bottom - offset.y};
            }

            bool WindowsWindow::ApplyMaximizedPlacement(WINDOWPLACEMENT& placement)
            {
                if (IsRectEmpty(&placement.rcNormalPosition))
                {
                    return false;
                }
                placement.showCmd = SW_SHOWMAXIMIZED;
                const bool bPrevious = m_bIgnoreSuggestedDpiRect;
                m_bIgnoreSuggestedDpiRect = true;
                const BOOL bPlaced = SetWindowPlacement(m_hWnd, &placement);
                m_bIgnoreSuggestedDpiRect = bPrevious;
                return bPlaced && IsZoomed(m_hWnd);
            }

            bool WindowsWindow::SetClientSize(int width, int height)
            {
                if (!m_hWnd)
                {
                    Resize(width, height);
                    return true;
                }
                if (m_WindowMode == Engine::WindowMode::Borderless || IsIconic(m_hWnd))
                {
                    return false;
                }
                if (IsZoomed(m_hWnd))
                {
                    ShowWindow(m_hWnd, SW_RESTORE);
                }

                Engine::MonitorInfo monitor;
                Engine::ClientSize current;
                RECT window{};
                if (!ReadClientSize(current.Width, current.Height) || !GetWindowRect(m_hWnd, &window) ||
                    !ReadMonitorInfo(MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTONEAREST), monitor))
                {
                    return false;
                }
                int frameWidth = 0;
                int frameHeight = 0;
                GetFrameSize(GetDpiForWindow(m_hWnd), frameWidth, frameHeight);
                const auto size = Engine::Detail::FitClientSizeToWorkArea(
                    {width, height}, monitor.WorkRect, frameWidth, frameHeight);
                if (size == current)
                {
                    return true;
                }
                window = FitWindowRectToWorkArea(monitor.WorkRect, size.Width + frameWidth, size.Height + frameHeight,
                                                 {window.left, window.top});
                return ApplyWindowRect({window.left, window.top, window.right, window.bottom}) &&
                       ReadClientSize(m_width, m_height);
            }

            bool WindowsWindow::SetClientSizeKeepMaximized(int width, int height)
            {
                if (!m_hWnd || !IsZoomed(m_hWnd))
                {
                    return SetClientSize(width, height);
                }
                if (m_WindowMode == Engine::WindowMode::Borderless || IsIconic(m_hWnd))
                {
                    return false;
                }

                Engine::MonitorInfo monitor;
                WINDOWPLACEMENT placement{};
                placement.length = sizeof(placement);
                DWORD exStyle = 0;
                if (!ReadMonitorInfo(MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTONEAREST), monitor) ||
                    !GetWindowPlacement(m_hWnd, &placement) || !ReadWindowStyle(m_hWnd, GWL_EXSTYLE, exStyle))
                {
                    return false;
                }

                placement.rcNormalPosition = BuildNormalPosition(
                    monitor, {width, height}, &placement.rcNormalPosition, exStyle);
                return ApplyMaximizedPlacement(placement);
            }

            bool WindowsWindow::MoveToMonitor(const char* deviceName)
            {
                Engine::MonitorInfo destination;
                const HMONITOR target = FindMonitor(deviceName, destination);
                if (!target || !m_hWnd)
                {
                    return false;
                }
                if (m_WindowMode == Engine::WindowMode::Borderless)
                {
                    // 最小化中は実寸を取得できないので、移動前に窓を戻す。
                    if (IsIconic(m_hWnd))
                    {
                        ShowWindow(m_hWnd, SW_RESTORE);
                    }
                    return ApplyBorderlessRect(destination);
                }
                if (target == MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTONEAREST))
                {
                    return true;
                }
                if (IsIconic(m_hWnd))
                {
                    ShowWindow(m_hWnd, SW_RESTORE);
                }
                else if (IsZoomed(m_hWnd))
                {
                    // 戻り先の外寸から移動前の枠を引き、クライアントの大きさを物理 px で引き継ぐ。
                    WINDOWPLACEMENT placement{};
                    placement.length = sizeof(placement);
                    DWORD exStyle = 0;
                    int frameWidth = 0;
                    int frameHeight = 0;
                    const UINT sourceDpi = GetDpiForWindow(m_hWnd);
                    if (!GetWindowPlacement(m_hWnd, &placement) || !ReadWindowStyle(m_hWnd, GWL_EXSTYLE, exStyle) ||
                        !sourceDpi || !GetFrameSize(sourceDpi, frameWidth, frameHeight))
                    {
                        return false;
                    }
                    const RECT& normal = placement.rcNormalPosition;
                    const Engine::ClientSize size{static_cast<int>(normal.right - normal.left) - frameWidth,
                                                  static_cast<int>(normal.bottom - normal.top) - frameHeight};
                    if (size.Width <= 0 || size.Height <= 0)
                    {
                        return false;
                    }

                    placement.rcNormalPosition = BuildNormalPosition(destination, size, nullptr, exStyle);
                    if (!ApplyMaximizedPlacement(placement))
                    {
                        return false;
                    }
                    if (MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTONEAREST) != target)
                    {
                        // 戻り先だけが更新された場合は、最大化中の窓も移動先の外枠に合わせる。
                        const int padding = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, destination.Dpi);
                        const int borderX = GetSystemMetricsForDpi(SM_CXSIZEFRAME, destination.Dpi) + padding;
                        const int borderY = GetSystemMetricsForDpi(SM_CYSIZEFRAME, destination.Dpi) + padding;
                        const auto& work = destination.WorkRect;
                        if (!ApplyWindowRect({work.Left - borderX, work.Top - borderY,
                                              work.Right + borderX, work.Bottom + borderY}) ||
                            MonitorFromWindow(m_hWnd, MONITOR_DEFAULTTONEAREST) != target || !IsZoomed(m_hWnd))
                        {
                            return false;
                        }
                    }
                    return ReadClientSize(m_width, m_height);
                }

                Engine::ClientSize current;
                if (!ReadClientSize(current.Width, current.Height))
                {
                    return false;
                }
                int frameWidth = 0;
                int frameHeight = 0;
                GetFrameSize(destination.Dpi, frameWidth, frameHeight);
                const auto& work = destination.WorkRect;
                const auto size = Engine::Detail::FitClientSizeToWorkArea(current, work, frameWidth, frameHeight);
                return ApplyWindowRect(Engine::Detail::CenterRectInWorkArea(
                    work, size.Width + frameWidth, size.Height + frameHeight)) &&
                       ReadClientSize(m_width, m_height);
            }

            bool WindowsWindow::IsActive() const
            {
                return m_isActive;
            }

            NativeWindowHandle WindowsWindow::GetNativeHandle() const
            {
                NativeWindowHandle handle;
                handle.WindowType = NativeWindowHandle::Type::Win32;
                handle.Handle1 = m_hWnd;
                handle.Handle2 = m_hInstance;
                return handle;
            }

            bool WindowsWindow::GetClientSize(int &width, int &height) const
            {
                if (!m_hWnd || m_width <= 0 || m_height <= 0)
                {
                    return false;
                }
                width = m_width;
                height = m_height;
                return true;
            }

            HWND WindowsWindow::GetHWND() const
            {
                return m_hWnd;
            }

        } // namespace Platform
    } // namespace Core
} // namespace NorvesLib
