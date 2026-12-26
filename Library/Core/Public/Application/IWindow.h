#pragma once

#include <algorithm>
#include <cstdint>
#include <iterator>
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Engine/DisplaySettings.h"
#include "Platform/NativeWindowHandle.h"
#include "Application/CursorMode.h"
#include "Delegate/MulticastDelegate.h"

namespace NorvesLib {

/// ウィンドウ作成時の設定。クライアント領域の幅と高さは物理 px で指定する。
struct WindowCreateDesc
{
    int32_t ClientWidth = Core::Engine::DefaultClientWidth;
    int32_t ClientHeight = Core::Engine::DefaultClientHeight;
    Core::Engine::WindowMode Mode = Core::Engine::WindowMode::Windowed;
    bool bResizable = true;
    char MonitorDeviceName[Core::Engine::MonitorDeviceNameCapacity] = {}; ///< 空なら主モニターを使う。
    /// true ならクライアントの大きさをモニターの作業領域に収まるよう縮める。起動引数や撮影で大きさを指定したときは false にして、指定どおりの大きさで作る。
    bool bFitToWorkArea = true;
};

/**
 * @brief ウィンドウ抽象インターフェース
 *
 * プラットフォーム固有のウィンドウ実装を抽象化する
 * インターフェースクラスです。
 */
class IWindow
{
public:
    /**
     * @brief 仮想デストラクタ
     */
    virtual ~IWindow() = default;

    /**
     * @brief ウィンドウの作成
     * @param title ウィンドウタイトル
     * @param width ウィンドウ幅
     * @param height ウィンドウ高さ
     * @return 作成の成否
     */
    virtual bool Create(const Core::Container::String& title, int width, int height) = 0;

    /// GameThread からウィンドウを作成する。既定ではタイトルとクライアント領域の幅と高さ（物理 px）
    /// だけを 3 引数の Create に渡し、表示方式、サイズ変更の可否、表示先は反映しない。
    virtual bool Create(const Core::Container::String& title, const WindowCreateDesc& desc)
    {
        return Create(title, desc.ClientWidth, desc.ClientHeight);
    }

    /**
     * @brief ウィンドウの破棄
     */
    virtual void Destroy() = 0;

    /**
     * @brief ウィンドウの表示
     */
    virtual void Show() = 0;

    /**
     * @brief 前面に出さず、入力のフォーカスも奪わずにウィンドウを表示する（自動の検証で起動するとき用）
     *
     * 既定は Show() と同じ。対応するプラットフォームは、アクティブにせずに他のウィンドウの後ろへ表示する。
     */
    virtual void ShowInBackground() { Show(); }

    /**
     * @brief ウィンドウの非表示
     */
    virtual void Hide() = 0;

    /**
     * @brief ウィンドウタイトルの設定
     * @param title 新しいウィンドウタイトル
     */
    virtual void SetTitle(const Core::Container::String& title) = 0;

    /**
     * @brief ウィンドウサイズの変更
     * @param width 新しい幅
     * @param height 新しい高さ
     */
    virtual void Resize(int width, int height) = 0;

    /// GameThread から表示方式を変更する。既定ではウィンドウ表示の指定だけが成功する。
    virtual bool SetWindowMode(Core::Engine::WindowMode mode)
    {
        return mode == Core::Engine::WindowMode::Windowed;
    }

    /// GameThread から現在の表示方式を取得する。既定はウィンドウ表示。
    virtual Core::Engine::WindowMode GetWindowMode() const
    {
        return Core::Engine::WindowMode::Windowed;
    }

    /// GameThread からクライアント領域の幅と高さを物理 px で指定する。既定では Resize を呼んで true を返す。
    virtual bool SetClientSize(int width, int height)
    {
        Resize(width, height);
        return true;
    }

    /// GameThread からクライアント領域の幅と高さを物理 px で指定する。
    /// 最大化中はその状態を保ち、元に戻したときの位置と大きさだけを調整する。
    /// 戻り先の窓は外枠を含めて現在のモニターの作業領域に収める。
    /// 最大化していないときと既定の実装では SetClientSize を呼ぶ。
    virtual bool SetClientSizeKeepMaximized(int width, int height)
    {
        return SetClientSize(width, height);
    }

    /// GameThread からモニターの一覧を取得する。矩形の座標は物理 px で、既定では空の一覧を返す。
    virtual Core::Container::VariableArray<Core::Engine::MonitorInfo> EnumerateMonitors() const
    {
        return {};
    }

    /// GameThread から指定のモニターへ窓を移す。最大化した窓は最大化のまま移し、
    /// 元に戻したときの窓が移動先のモニターの作業領域に収まるようにする。
    /// 既定では主モニターの指定（nullptr または空文字列）だけが成功する。
    virtual bool MoveToMonitor(const char* deviceName)
    {
        return !deviceName || deviceName[0] == '\0';
    }

    /// GameThread から 96 DPI を基準とした物理 px への換算倍率を取得する。既定は 1 倍。
    virtual float GetDpiScale() const
    {
        return 1.0f;
    }

    /// GameThread から、表示方式とモニター（nullptr か空文字列なら主モニター）を指定したときの解像度の候補を、幅・高さの昇順で返す。
    /// ウィンドウ表示の候補には、既定の寸法を外枠込みで作業領域に収めた値が常に入る。
    /// current には指定の寸法を渡す。戻ると、ウィンドウ表示では外枠を含めて作業領域に収めた補正後の寸法、ボーダレスではモニターの大きさになる。
    /// 既定ではモニターの情報が無いので current を変えず、ウィンドウ表示では ResolutionPresets に current を加えた一覧、ボーダレスでは current だけを返す。
    virtual Core::Container::VariableArray<Core::Engine::ClientSize> GetResolutionCandidates(
        Core::Engine::WindowMode mode, const char* monitorDeviceName, Core::Engine::ClientSize& current) const
    {
        (void)monitorDeviceName;
        if (mode == Core::Engine::WindowMode::Borderless)
        {
            return {current};
        }

        using Core::Engine::ClientSize;
        using Core::Engine::ResolutionPresets;
        Core::Container::VariableArray<ClientSize> candidates(std::begin(ResolutionPresets), std::end(ResolutionPresets));
        const auto position = std::lower_bound(candidates.begin(), candidates.end(), current,
            [](ClientSize a, ClientSize b)
            {
                return a.Width == b.Width ? a.Height < b.Height : a.Width < b.Width;
            });
        if (position == candidates.end() || *position != current)
        {
            candidates.insert(position, current);
        }
        return candidates;
    }

    /**
     * @brief ウィンドウがアクティブかどうかを確認
     * @return アクティブかどうか
     */
    virtual bool IsActive() const = 0;

    /// ゲーム入力を受け付けるkeyboard focus。既存実装はactive状態を既定とする。
    virtual bool IsInputFocused() const { return IsActive(); }
    /// GameThreadでmain windowのRaw mouseを明示登録する。別の登録操作も同threadへ直列化する。
    /// 非対応/所有競合/OS失敗はfalse。
    /// disableはOS解除の成否によらず論理配送を止め、解除失敗なら所有情報を再試行まで残す。
    virtual bool SetRawMouseEnabled(bool enabled) noexcept { return !enabled; }
    virtual bool IsRawMouseEnabled() const noexcept { return false; }
    /// GameThread専用。他の同processのcursor操作も直列化する。
    /// 対応するvalid要求を保持し、環境に応じた有効modeを適用する。
    /// native失敗や非対応要求はfalse。非focus中も要求は保持する。
    virtual bool SetCursorMode(ECursorMode mode) noexcept { return mode==ECursorMode::Normal; }
    virtual ECursorMode GetRequestedCursorMode() const noexcept { return ECursorMode::Normal; }
    /// 最後に適用成功したmode。SetCursorModeがfalseなら新しい要求の成功を意味しない。
    virtual ECursorMode GetCursorMode() const noexcept { return ECursorMode::Normal; }
    /// OS処理内の通知。購読側はwindow表示/activation/破棄、Engine破棄、
    /// 購読変更、再入配送、例外送出を行わない。一般処理はApplicationHandlerへ遅延する。
    Core::MulticastDelegate<bool>& OnInputFocusChanged() { return m_InputFocusChanged; }

    /// ウィンドウが最小化されていれば true を返す。
    virtual bool IsMinimized() const { return false; }
    /// OS のメッセージ処理中に、変化後の最小化状態を通知する。
    /// 購読側ではウィンドウの表示・アクティブ化・破棄、エンジンの破棄、購読の変更、再入配送、例外送出を行わない。
    /// 一般の処理は ApplicationHandler に遅延する。
    Core::MulticastDelegate<bool>& OnMinimizedChanged() { return m_MinimizedChanged; }

    /// 前回の取り出しから届いた閉じる要求の回数を返し、回数を 0 に戻す。
    virtual uint32_t ConsumeCloseRequests() noexcept { return 0; }

    /// 前回の取り出しから、窓の移動・大きさの変更のモーダルのループと、メニューのモーダルのループが終わった回数を返し、回数を 0 に戻す。
    /// ループの間はフレームが止まるので、GameThread はメッセージの処理から戻った後に呼び、止まっていた時間を経過時間に入れない。
    virtual uint32_t ConsumeModalLoopExits() noexcept { return 0; }

    /// 前回の取り出しから表示環境が変わった回数を返し、回数を 0 に戻す。
    /// OS から画面構成の変更通知が届くたびに 1 回、窓の表示先が別のモニターに移るたびに 1 回と数える。
    virtual uint32_t ConsumeDisplayEnvironmentChanges() noexcept { return 0; }

    /// 開発用にフォーカス喪失を再現する間、実際のフォーカスがあっても
    /// OS のキー・文字・マウス・ホイール・raw mouse 入力を入力系へ渡さないようにする。
    virtual void SetInputSuppressed(bool suppressed) noexcept { (void)suppressed; }

    /**
     * @brief ウィンドウハンドルの取得
     * @return プラットフォーム固有のウィンドウハンドル
     */
    virtual Core::Platform::NativeWindowHandle GetNativeHandle() const = 0;

    /**
     * @brief クライアント領域の幅と高さを物理 px で返す。最小化中は最後の寸法を返す。
     * @return ウィンドウが無い場合や寸法が 0 の場合は false を返し、引数は変更しない。
     */
    virtual bool GetClientSize(int& width, int& height) const
    {
        (void)width;
        (void)height;
        return false;
    }

protected:
    void NotifyInputFocusChanged(bool focused) { m_InputFocusChanged.Broadcast(focused); }
    void NotifyMinimizedChanged(bool minimized) { m_MinimizedChanged.Broadcast(minimized); }

private:
    Core::MulticastDelegate<bool> m_InputFocusChanged;
    Core::MulticastDelegate<bool> m_MinimizedChanged;
};

} // namespace NorvesLib
