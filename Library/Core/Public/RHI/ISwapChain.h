#pragma once

#include "ICommandList.h"
#include "PresentationSurfaceSelection.h"
#include "RHITypes.h"

namespace NorvesLib::RHI
{
    /** @brief フレームの開始前にまとめて反映する表示設定。幅と高さは 0 にした側の寸法を維持する。 */
    struct SwapChainDisplaySettings
    {
        uint32_t Width = 0;
        uint32_t Height = 0;
        bool bVSync = true;
        HdrMode Hdr = HdrMode::Off;
        float PeakNits = kDefaultPresentationPeakNits; ///< HDR10 の最大輝度と MaxCLL（nit）。
    };

    /** @brief スワップチェーンのフレーム開始結果。通常のフレームでは Success のときだけ画像を取得済み。 */
    enum class SwapChainBeginFrameStatus : uint8_t
    {
        Success,
        OutOfDate,
        NotReady,
        Fatal
    };

    /** @brief queue submission と presentation を分離したフレーム終了状態 */
    enum class SwapChainEndFrameStatus : uint8_t
    {
        Success,
        InvalidCommandList,
        SubmissionSerialExhausted,
        FenceResetFailed,
        SubmitFailed, // fence reset後の失敗。swapchainを再利用せずfatalとして扱う。
        PresentationFailed
    };

    struct SwapChainEndFrameResult
    {
        uint64_t SubmissionSerial = 0;
        SwapChainEndFrameStatus Status = SwapChainEndFrameStatus::InvalidCommandList;

        /**
         * @brief 提示の要求がスワップチェーンに受け付けられたか。
         * Vulkan では presentKHR が VK_SUCCESS または VK_SUBOPTIMAL_KHR を返したときだけ true。
         * 画面に出さないフレーム（EndOffscreenFrame）、提出・提示の失敗、OutOfDate で提示できなかった場合は false。
         */
        bool bPresented = false;

        [[nodiscard]] bool HasError() const
        {
            return Status != SwapChainEndFrameStatus::Success;
        }
    };

    /**
     * @brief スワップチェーンインターフェース
     * スワップチェーンはウィンドウ表示に使用するバックバッファを管理します。
     */
    class ISwapChain
    {
    public:
        virtual ~ISwapChain() = default;

        /**
         * @brief スワップチェーンの幅を取得
         * @return スワップチェーンの幅
         */
        virtual uint32_t GetWidth() const = 0;

        /**
         * @brief スワップチェーンの高さを取得
         * @return スワップチェーンの高さ
         */
        virtual uint32_t GetHeight() const = 0;

        /**
         * @brief スワップチェーンのフォーマットを取得
         * @return フォーマット
         */
        virtual Format GetFormat() const = 0;

        /**
         * @brief スワップチェーンの提示面の記述を取得
         *
         * 既定の実装は、形式に対応する SDR、scRGB、HDR10 のいずれかの提示面を返します。
         * 未対応の形式では空の記述を返します。
         */
        virtual PresentationSurfaceDesc GetPresentationSurfaceDesc() const
        {
            return DescribePresentationSurface(GetFormat());
        }

        /**
         * @brief 窓で使える提示面の候補を返す。未対応の場合や列挙に失敗した場合は空を返す。
         * 描画スレッドの動作中もゲームスレッドから呼び出せる。
         */
        virtual Core::Container::VariableArray<PresentationSurfaceCandidate> QueryPresentationSurfaces() const
        {
            return {};
        }

        /**
         * @brief 要求した表示形式をまだ使えていない場合に true を返す。
         * 描画スレッドの動作中もゲームスレッドから呼び出せる。
         */
        virtual bool IsRequestedSurfacePending() const
        {
            return false;
        }

        virtual bool ConsumePresentationDirty() = 0;

        /**
         * @brief バックバッファ数を取得
         * @return バックバッファ数
         */
        virtual uint32_t GetBufferCount() const = 0;

        /**
         * @brief 現在のバックバッファインデックスを取得
         * @return 現在のバックバッファインデックス
         */
        virtual uint32_t GetCurrentBackBufferIndex() const = 0;

        /**
         * @brief バックバッファを取得
         * @param index バッファインデックス
         * @return バックバッファテクスチャ
         */
        virtual TexturePtr GetBackBuffer(uint32_t index) const = 0;

        /**
         * @brief 現在のバックバッファを取得
         * @return 現在のバックバッファテクスチャ
         */
        virtual TexturePtr GetCurrentBackBuffer() const = 0;

        /**
         * @brief フレーム開始（次のバックバッファを取得）
         *
         * フェンス待機 → イメージ取得を行います。
         * @return image acquire の構造化結果。Success 以外では image は未取得。
         */
        virtual SwapChainBeginFrameStatus BeginFrame() = 0;

        /**
         * @brief フレーム終了（コマンドリストをサブミット＆プレゼント）
         *
         * セマフォを使用した同期付きでコマンドを送信し、Presentを実行します。
         * @param commandList 実行するコマンドリスト
         * @return submit成功時のserialとpresentationを含む結果。errorでもserialは失われない。
         *
         * SubmissionSerialExhausted はfence reset/submitより前に検出される。
         * SubmitFailed はreset済みfenceが未signalの可能性があるため、呼び出し側は
         * errorを伝播し、このswapchainをBeginFrameで再利用してはならない。
         */
        virtual SwapChainEndFrameResult EndFrame(CommandListPtr commandList) = 0;

        /**
         * @brief フレーム終了（複数のコマンドリストを 1 回でサブミット＆プレゼント）
         *
         * 並びの順に GPU が実行する（リストをまたぐ依存は記録したバリアで成り立たせる）。全リストへ同じ提出番号を配り、
         * このフレームのスロットの完了は、次にそのスロットを待つ BeginFrame または BeginOffscreenFrame で全リストへ通知する
         * （ICommandList::NotifySubmissionCompleted。それまでリストはその slot を記録し直さない）。
         * 拒否（Recorded でないリスト・重複）と提出の失敗では、並びの全リストを中止する（ICommandList::AbortSubmission）。
         * 結果の意味は単一リストの版と同じ。既定の実装は 1 本だけを受け付け、単一リストの版へ渡す。
         * @param commandLists 提出するリストの並び
         * @param commandListCount 並びの数
         */
        virtual SwapChainEndFrameResult EndFrame(const CommandListPtr *commandLists, uint32_t commandListCount)
        {
            if (commandLists != nullptr && commandListCount == 1u)
            {
                return EndFrame(commandLists[0]);
            }
            SwapChainEndFrameResult result;
            result.Status = SwapChainEndFrameStatus::InvalidCommandList;
            return result;
        }

        /**
         * @brief 画面に出さないフレームを開始する
         *
         * 画像の取得と提示は行わず、提出の通し番号・フェンス・スロットは通常のフレームと同じように進む。
         * GetCurrentBackBufferIndex と GetCurrentBackBuffer の値は直前の通常フレームのままなので、
         * このフレームの間はどちらも使わないこと。開始に成功したら EndOffscreenFrame で閉じる。
         * @return 開始結果。このフレームに対応しない実装では NotReady。
         */
        virtual SwapChainBeginFrameStatus BeginOffscreenFrame()
        {
            return SwapChainBeginFrameStatus::NotReady;
        }

        /**
         * @brief 画面に出さないフレームのコマンドリストをまとめて提出する
         *
         * BeginOffscreenFrame で開始したフレームを閉じる。BeginFrame と組み合わせてはならない。
         * 既定の実装は全リストを中止し、InvalidCommandList を返す。
         * @param commandLists 提出するリストの並び
         * @param commandListCount 並びの数
         */
        virtual SwapChainEndFrameResult EndOffscreenFrame(const CommandListPtr *commandLists, uint32_t commandListCount)
        {
            if (commandLists != nullptr)
            {
                for (uint32_t index = 0; index < commandListCount; ++index)
                {
                    if (commandLists[index])
                    {
                        commandLists[index]->AbortSubmission();
                    }
                }
            }
            SwapChainEndFrameResult result;
            result.Status = SwapChainEndFrameStatus::InvalidCommandList;
            return result;
        }

        /**
         * @brief フレーム開始時に GPU フェンスで完了を確認済みの提出の通し番号を取得
         */
        virtual uint64_t GetCompletedSubmissionSerial() const = 0;

        /**
         * @brief スワップチェーンのリサイズ
         * @param width 新しい幅
         * @param height 新しい高さ
         */
        virtual void Resize(uint32_t width, uint32_t height) = 0;

        /**
         * @brief 垂直同期（VSync）の有効・無効を切り替える。
         *
         * GPU の処理が完了し、RenderThread が停止している間だけ呼び出す。
         * 値が変わったときだけ現在のサイズでスワップチェーンを作り直し、
         * 次の ConsumePresentationDirty() が true を返すようにする。
         * 最小化中は設定だけを保存し、復帰時の Resize で反映する。
         * VSync に対応しないスワップチェーンのため、既定の実装は何もしない。
         */
        virtual void SetVSync(bool bEnabled)
        {
            (void)bEnabled;
        }

        /**
         * @brief GPU の処理が完了し、描画スレッドが停止している間に表示設定をまとめて反映する。
         * すぐに反映できなかった要求はスワップチェーンが保持し、後のフレームで反映する。
         * 呼び出し側が同じ要求を送り直す必要はない。
         * 既定の実装は寸法と垂直同期だけを扱う。
         */
        virtual void ApplyDisplaySettings(const SwapChainDisplaySettings& settings)
        {
            if (settings.Width != 0 || settings.Height != 0)
            {
                Resize(settings.Width != 0 ? settings.Width : GetWidth(),
                       settings.Height != 0 ? settings.Height : GetHeight());
            }
            SetVSync(settings.bVSync);
        }

        /**
         * @brief 現在のフレームインデックスを取得（フレーム同期用）
         *
         * ダブル/トリプルバッファリングにおけるフレームスロットのインデックスを返します。
         * コマンドバッファのローテーションに使用します。
         * @return 現在のフレームインデックス（0 ～ GetMaxFramesInFlight()-1）
         */
        virtual uint32_t GetCurrentFrameIndex() const = 0;

        /**
         * @brief 同時に処理可能な最大フレーム数を取得
         * @return 最大フレーム・イン・フライト数
         */
        virtual uint32_t GetMaxFramesInFlight() const = 0;
    };

} // namespace NorvesLib::RHI
