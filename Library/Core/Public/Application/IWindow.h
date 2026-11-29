#pragma once

#include <cstdint>
#include "Container/String.h"
#include "Platform/NativeWindowHandle.h"
#include "Application/CursorMode.h"
#include "Delegate/MulticastDelegate.h"

namespace NorvesLib {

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

    /// 最も古い閉じる要求を消し、受信時刻を std::chrono::steady_clock::now().time_since_epoch() のナノ秒で返す。
    /// 要求が無ければ引数を変更せず false を返す。
    virtual bool ConsumeCloseRequest(int64_t& outRequestedAtNanoseconds) noexcept { return false; }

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
