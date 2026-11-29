#pragma once

#include "Application/IApplication.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Container/PointerTypes.h"
#include <Windows.h>

namespace NorvesLib
{
    namespace Core
    {
        namespace Platform
        {

            /**
             * @brief Windows向けのアプリケーション実装クラス
             *
             * IApplicationインターフェースを実装し、Windows環境での
             * アプリケーションライフサイクルを管理します。
             */
            class WindowsApplication : public NorvesLib::IApplication
            {
            public:
                /**
                 * @brief コンストラクタ
                 */
                WindowsApplication();

                /**
                 * @brief デストラクタ
                 */
                virtual ~WindowsApplication() override;

                // IApplicationインターフェースの実装
                virtual bool Initialize(const Core::Container::VariableArray<Core::Container::String> &args) override;
                virtual void Shutdown() override;
                virtual NorvesLib::IWindow *GetMainWindow() override;
                virtual void RegisterWindow(Core::Container::TSharedPtr<NorvesLib::IWindow> window) override;
                virtual void UnregisterWindow(Core::Container::TSharedPtr<NorvesLib::IWindow> window) override;
                virtual void PumpMessages() override;
                bool ConsumeCloseRequest(int64_t& outRequestedAtNanoseconds) noexcept override;
                virtual bool IsExitRequested() const override;
                virtual int GetExitCode() const override;

                /**
                 * @brief HINSTANCEの取得
                 * @return アプリケーションのインスタンスハンドル
                 */
                HINSTANCE GetInstance() const;

                /**
                 * @brief コマンドライン引数の取得
                 * @return コマンドライン引数の配列
                 */
                const Core::Container::VariableArray<Core::Container::String> &GetCommandLineArgs() const;

            private:
                struct CloseRequestHead
                {
                    bool bPending = false;              // 窓から取り出して、まだ返していない要求がある
                    int64_t RequestedAtNanoseconds = 0; // その要求の受信時刻
                };

                HINSTANCE m_hInstance;                                                                     // アプリケーションインスタンスハンドル
                Core::Container::VariableArray<Core::Container::TSharedPtr<NorvesLib::IWindow>> m_windows; // ウィンドウリスト
                Core::Container::VariableArray<CloseRequestHead> m_CloseRequestHeads;                      // m_windows と同じ添字に各窓の最古の要求を保持
                Core::Container::TSharedPtr<NorvesLib::IWindow> m_mainWindow;                              // メインウィンドウ
                bool m_isRunning;                                                                          // 実行中フラグ
                Core::Container::VariableArray<Core::Container::String> m_args;                            // コマンドライン引数
                bool m_bExitRequested;                                                                     // 終了要求フラグ
                int m_ExitCode;                                                                            // 終了コード
            };

        } // namespace Platform
    } // namespace Core
} // namespace NorvesLib
