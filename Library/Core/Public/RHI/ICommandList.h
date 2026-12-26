#pragma once

#include "GPUTimestamp.h"
#include "IndirectCommands.h"
#include "RHITypes.h"
#include "IAccelerationStructure.h"
#include "Container/VariableArray.h"
#include <array>

namespace NorvesLib::RHI
{

    /**
     * @brief ビューポート定義
     */
    struct Viewport
    {
        float x = 0.0f;
        float y = 0.0f;
        float width = 0.0f;
        float height = 0.0f;
        float minDepth = 0.0f;
        float maxDepth = 1.0f;
    };

    /**
     * @brief シザー矩形定義
     */
    struct ScissorRect
    {
        int32_t left = 0;
        int32_t top = 0;
        int32_t right = 0;
        int32_t bottom = 0;
    };

    /**
     * @brief バッファとテクスチャの間でコピーする矩形（1ミップ・1配列レイヤー）
     *
     * 位置と大きさは texel 単位。ブロック圧縮の形式では、位置はブロックの倍数、大きさはブロックの倍数
     * （ミップの端まで届くときは端で切ってよい）にする。バッファ側は行を詰めて並べる。
     */
    struct TextureRegionCopy
    {
        uint32_t MipLevel = 0;
        uint32_t ArrayIndex = 0;
        uint32_t OffsetX = 0;
        uint32_t OffsetY = 0;
        uint32_t Width = 0;
        uint32_t Height = 0;
        uint64_t BufferOffset = 0;
    };

    /**
     * @brief テクスチャの layout（バックエンドの画像の layout を RHI の語で表したもの）
     *
     * 記録の前に layout を直列で計画するために使う。ResourceState から一意に決まる。
     */
    enum class TextureLayout : uint8_t
    {
        Undefined,
        General,
        ColorAttachment,
        DepthStencilAttachment,
        DepthStencilReadOnly,
        ShaderReadOnly,
        TransferSource,
        TransferDest,
        Present,
    };

    /**
     * @brief ResourceState をテクスチャの layout へ写す
     *
     * Vulkan のバリアが使う対応（ResourceBarrierTracker::ResourceStateToImageLayout）と同じ。
     */
    constexpr TextureLayout ResourceStateToTextureLayout(ResourceState state)
    {
        switch (state)
        {
        case ResourceState::Common:
        case ResourceState::UnorderedAccess:
        case ResourceState::RayTracingStorage:
            return TextureLayout::General;
        case ResourceState::RenderTarget:
            return TextureLayout::ColorAttachment;
        case ResourceState::DepthWrite:
            return TextureLayout::DepthStencilAttachment;
        case ResourceState::DepthRead:
            return TextureLayout::DepthStencilReadOnly;
        case ResourceState::ShaderResource:
            return TextureLayout::ShaderReadOnly;
        case ResourceState::CopySource:
            return TextureLayout::TransferSource;
        case ResourceState::CopyDest:
            return TextureLayout::TransferDest;
        case ResourceState::Present:
            return TextureLayout::Present;
        default:
            return TextureLayout::Undefined;
        }
    }

    /**
     * @brief old/new の layout を明示して張るテクスチャのバリア
     *
     * 共有の layout（Texture が持つ追跡値）を読まず、書き換えもしない。
     */
    struct ExplicitTextureBarrierDesc
    {
        ResourceState BeforeState = ResourceState::Undefined;
        ResourceState AfterState = ResourceState::Undefined;
        TextureLayout OldLayout = TextureLayout::Undefined;
        TextureLayout NewLayout = TextureLayout::Undefined;
        uint32_t MipLevel = 0;
        uint32_t ArrayIndex = 0;
        uint32_t MipCount = 0;   // 0 で残りのすべて
        uint32_t ArrayCount = 0; // 0 で残りのすべて
    };

    /**
     * @brief 提出の側から見たコマンドリストの状態
     *
     * 複数のリストを 1 回で提出する経路（ISwapChain::EndFrame の複数リストの版・SubmitBatchAndWait）が使う。
     */
    enum class CommandListSubmissionState : uint8_t
    {
        Idle,      ///< 記録していない、または提出した中身の完了を通知された
        Recording, ///< 記録の開始の後、End の前
        Recorded,  ///< End の後で、まだ提出も中止もしていない（束で提出できるのはこの状態だけ）
        Pending,   ///< 束で提出した。完了の通知を待っている
        Aborted,   ///< 記録した中身を捨てた。次の記録の開始まで提出できない
    };


    /**
     * @brief コマンドリストインターフェース
     * GPUに送信するコマンドをバッチ処理するためのオブジェクトです。
     */
    class ICommandList
    {
    public:
        virtual ~ICommandList() = default;

        /**
         * @brief コマンドリストの記録を開始
         *
         * 内部フェンスの待機・リセットを含みます。
         * Submit()による送信と対で使用してください。
         */
        virtual void Begin() = 0;

        /**
         * @brief コマンドリストの記録を開始（フェンス管理なし）
         *
         * 外部で同期制御を行う場合（SwapChain::BeginFrame/EndFrame等）に使用します。
         * フェンスの待機・リセットを行わず、コマンドバッファのリセットと記録開始のみを行います。
         * 束で提出した slot は、完了の通知（NotifySubmissionCompleted）が届くまで記録し直しません（例外を投げます）。
         */
        virtual void BeginRecording()
        {
            Begin();
        }

        /**
         * @brief 使用するフレームインデックスを設定
         *
         * ダブル/トリプルバッファリング時に、フレームごとのコマンドバッファを
         * ローテーションするために使用します。BeginRecording()の前に呼び出してください。
         * @param frameIndex フレームインデックス（SwapChain::GetCurrentFrameIndex()の値）
         */
        virtual void SetFrameIndex(uint32_t frameIndex)
        {
            (void)frameIndex;
        }

        /**
         * @brief コマンドリストの記録を終了
         */
        virtual void End() = 0;

        /**
         * @brief 提出の側から見た状態を取得
         *
         * 状態を追わない実装は、End の後を表す Recorded を返す。
         */
        virtual CommandListSubmissionState GetSubmissionState() const
        {
            return CommandListSubmissionState::Recorded;
        }

        /**
         * @brief 最後に束で提出したときの提出番号（同じ束の全リストで同じ値）。未提出は 0
         */
        virtual uint64_t GetLastSubmissionSerial() const
        {
            return 0u;
        }

        /**
         * @brief 記録中・記録済みで未提出の中身を捨て、次の記録の開始まで提出を拒む
         *
         * 提出済み（Pending）と Idle・Aborted では何もしない。GPU タイムスタンプのフレームも中止する。
         */
        virtual void AbortSubmission() noexcept
        {
        }

        /**
         * @brief 提出番号 completedSubmissionSerial までの GPU の完了を通知する
         *
         * その番号以下で束として提出した slot だけが、記録し直せるようになる。
         */
        virtual void NotifySubmissionCompleted(uint64_t completedSubmissionSerial)
        {
            (void)completedSubmissionSerial;
        }

        /**
         * @brief 複数のリストを、このリストのフェンスで 1 回に提出し、GPU の完了まで待つ
         *
         * スワップチェーンを通さない道具・テスト用。並びの順に GPU が実行する（リストをまたぐ依存は記録したバリアで成り立たせる）。
         * 全リストへ同じ提出番号を配り、完了を通知する。拒否（Recorded でないリスト・重複・バックエンドの違い）と
         * 提出の失敗では何も実行せず、並びの全リストを中止する。
         * @param commandLists 提出するリストの並び（このリストを含めなくてもよい）
         * @param commandListCount 並びの数
         * @return 配った提出番号。拒否・失敗と、対応しない実装は 0
         */
        virtual uint64_t SubmitBatchAndWait(const CommandListPtr *commandLists, uint32_t commandListCount)
        {
            (void)commandLists;
            (void)commandListCount;
            return 0u;
        }

        /**
         * @brief GPUタイムスタンプ計測に対応しているか
         *
         * デバッグ/開発ビルドのプロファイル用任意機能です。
         * 未対応バックエンドでは既定で何もしません。
         */
        virtual bool SupportsGPUTimestamps() const
        {
            return false;
        }

        virtual uint32_t GetMaximumGPUTimestampScopesPerFrame() const
        {
            return 0u;
        }

        virtual void BeginGPUTimestampFrame(uint64_t frameNumber)
        {
            (void)frameNumber;
        }

        virtual GPUTimestampScopeHandle BeginGPUTimestampScope(const char* scopeName)
        {
            (void)scopeName;
            return {};
        }

        virtual void EndGPUTimestampScope(GPUTimestampScopeHandle handle)
        {
            (void)handle;
        }

        virtual void EndGPUTimestampFrame()
        {
        }

        /**
         * @brief このリストで GPU タイムスタンプの計測フレームが開いているかを返す。
         * BeginGPUTimestampFrame が受け付けられてから、EndGPUTimestampFrame で記録を終えるか、
         * 計測を中止するまでの間だけ真を返す。未対応の実装と統計を無効にしたビルドでは偽を返す。
         */
        virtual bool IsGPUTimestampFrameActive() const
        {
            return false;
        }

        virtual void CommitGPUTimestampSubmission(uint32_t frameSlotIndex,
                                                  uint64_t submissionSerial)
        {
            (void)frameSlotIndex;
            (void)submissionSerial;
        }

        virtual void AbortGPUTimestampFrame(uint32_t frameSlotIndex) noexcept
        {
            (void)frameSlotIndex;
        }

        virtual void NotifyGPUTimestampFrameSlotCompleted(
            uint32_t frameSlotIndex,
            uint64_t completedSubmissionSerial)
        {
            (void)frameSlotIndex;
            (void)completedSubmissionSerial;
        }

        virtual void ConsumeCompletedGPUTimestampResults(
            Core::Container::VariableArray<GPUTimestampResult>& outResults)
        {
            outResults.clear();
        }

        /**
         * @brief 最後に記録を終えたフレームで、実際に記録した GPU 計測の区間数を返す。
         * 次の記録を始めたときや、計測しなかった場合、記録を中止した場合は 0 を返す。
         */
        virtual uint32_t GetLastRecordedGPUTimestampScopeCount() const
        {
            return 0u;
        }

        /**
         * @brief 最後に記録を終えたフレームで、上限を超えて記録できなかった GPU 計測の区間数を返す。
         * GPU の完了を待たずに取得できる。次の記録を始めたときや、計測しなかった場合、記録を中止した場合は 0 を返す。
         */
        virtual uint32_t GetLastDroppedGPUTimestampScopeCount() const
        {
            return 0u;
        }

        /**
         * @brief GPUタイムスタンプ計測を開始
         * @param markerName 計測区間名（実装側で必要な場合のみ使用）
         */
        virtual void BeginGPUTimestamp(const char* markerName = nullptr)
        {
            (void)markerName;
        }

        /**
         * @brief GPUタイムスタンプ計測を終了
         */
        virtual void EndGPUTimestamp()
        {
        }

        /**
         * @brief 直近で取得できたGPU計測時間（ミリ秒）
         */
        virtual float GetLastGPUTimestampDurationMs() const
        {
            return 0.0f;
        }

        /**
         * @brief GPU debug marker scopeを開始
         */
        virtual void BeginDebugMarker(const char* name)
        {
            (void)name;
        }

        /**
         * @brief GPU debug marker scopeを終了
         */
        virtual void EndDebugMarker()
        {
        }

        /**
         * @brief GPU がこの位置に到達したことを示すチェックポイントを記録します。
         * レンダーパスの内外で呼び出せます。対応していないデバイスでは何もしません。
         * @param marker Diagnostics::RecordCrashPass が返す通し番号
         */
        virtual void SetCheckpoint(uint64_t marker)
        {
            (void)marker;
        }

        /**
         * @brief コマンドリストの実行
         * コマンドリストをGPUに送信して実行します。
         * @param waitForCompletion 完了を待つかどうか
         */
        virtual void Submit(bool waitForCompletion = false) = 0;

        /**
         * @brief レンダーパスの開始
         * @param renderPass レンダーパス
         * @param framebuffer フレームバッファ
         */
        virtual void BeginRenderPass(RenderPassPtr renderPass, FramebufferPtr framebuffer) = 0;

        /**
         * @brief レンダーパスの終了
         */
        virtual void EndRenderPass() = 0;

        /**
         * @brief ビューポートの設定
         * @param viewport ビューポート
         */
        virtual void SetViewport(const Viewport &viewport) = 0;

        /**
         * @brief シザー矩形の設定
         * @param scissor シザー矩形
         */
        virtual void SetScissor(const ScissorRect &scissor) = 0;

        /**
         * @brief パイプラインの設定
         * @param pipeline パイプラインオブジェクト
         */
        virtual void SetPipeline(PipelinePtr pipeline) = 0;

        /**
         * @brief 頂点バッファの設定
         * @param buffer 頂点バッファ
         * @param offset バッファ内のオフセット
         * @param slot 頂点バッファスロット
         */
        virtual void SetVertexBuffer(BufferPtr buffer, uint64_t offset = 0, uint32_t slot = 0) = 0;

        /**
         * @brief インデックスバッファの設定
         * @param buffer インデックスバッファ
         * @param offset バッファ内のオフセット
         * @param type インデックス要素型（既定は従来挙動の Uint32）
         */
        virtual void SetIndexBuffer(BufferPtr buffer, uint64_t offset = 0, IndexType type = IndexType::Uint32) = 0;

        /**
         * @brief 定数バッファの設定
         * @param buffer 定数バッファ
         * @param slot レジスタスロット
         * @param stage シェーダーステージ
         */
        virtual void SetConstantBuffer(BufferPtr buffer, uint32_t slot, ShaderStage stage) = 0;

        /**
         * @brief テクスチャリソースの設定
         * @param texture テクスチャ
         * @param slot レジスタスロット
         * @param stage シェーダーステージ
         */
        virtual void SetTexture(TexturePtr texture, uint32_t slot, ShaderStage stage) = 0;

        /**
         * @brief サンプラーの設定
         * @param sampler サンプラー
         * @param slot レジスタスロット
         * @param stage シェーダーステージ
         */
        virtual void SetSampler(SamplerPtr sampler, uint32_t slot, ShaderStage stage) = 0;

        /**
         * @brief ディスクリプタセットの設定
         * @param descriptorSet ディスクリプタセット
         * @param slot セットスロット
         */
        virtual void SetDescriptorSet(DescriptorSetPtr descriptorSet, uint32_t slot = 0) = 0;

        /**
         * @brief インデックス付き描画
         * @param indexCount インデックス数
         * @param startIndexLocation 開始インデックス
         * @param baseVertexLocation ベース頂点位置
         */
        virtual void DrawIndexed(uint32_t indexCount, uint32_t startIndexLocation = 0, int32_t baseVertexLocation = 0) = 0;

        /**
         * @brief インデックスなし描画
         * @param vertexCount 頂点数
         * @param startVertexLocation 開始頂点位置
         */
        virtual void Draw(uint32_t vertexCount, uint32_t startVertexLocation = 0) = 0;

        /**
         * @brief インスタンシング描画（インデックス付き）
         * @param indexCount インデックス数
         * @param instanceCount インスタンス数
         * @param startIndexLocation 開始インデックス
         * @param baseVertexLocation ベース頂点位置
         * @param startInstanceLocation 開始インスタンス位置
         */
        virtual void DrawIndexedInstanced(uint32_t indexCount, uint32_t instanceCount,
                                          uint32_t startIndexLocation = 0, int32_t baseVertexLocation = 0, uint32_t startInstanceLocation = 0) = 0;

        /**
         * @brief インスタンシング描画（インデックスなし）
         * @param vertexCount 頂点数
         * @param instanceCount インスタンス数
         * @param startVertexLocation 開始頂点位置
         * @param startInstanceLocation 開始インスタンス位置
         */
        virtual void DrawInstanced(uint32_t vertexCount, uint32_t instanceCount,
                                   uint32_t startVertexLocation = 0, uint32_t startInstanceLocation = 0) = 0;

        /**
         * @brief 間接描画（インデックス付き）
         *
         * GPU側バッファからDrawIndexedIndirectCommandを読み取って描画します。
         * @param indirectBuffer 間接引数バッファ（VkDrawIndexedIndirectCommand配列）
         * @param offset バッファ内のオフセット（バイト）
         * @param drawCount 描画コマンド数
         * @param stride コマンド間のストライド（バイト）
         */
        virtual void DrawIndexedIndirect(BufferPtr indirectBuffer, uint64_t offset,
                                         uint32_t drawCount, uint32_t stride) = 0;

        /**
         * @brief 間接描画（インデックス付き、GPU側カウント参照）
         *
         * GPU側バッファから実際のドローコール数を読み取り、
         * 必要な分だけDrawIndexedIndirectCommandを実行します。
         * Vulkan 1.2コア機能（vkCmdDrawIndexedIndirectCount）に対応。
         *
         * @param indirectBuffer 間接引数バッファ（VkDrawIndexedIndirectCommand配列）
         * @param indirectOffset 間接バッファ内のオフセット（バイト）
         * @param countBuffer ドローコール数を格納するバッファ（uint32_t）
         * @param countOffset カウントバッファ内のオフセット（バイト）
         * @param maxDrawCount 最大ドローコール数（安全上限）
         * @param stride コマンド間のストライド（バイト）
         */
        virtual void DrawIndexedIndirectCount(BufferPtr indirectBuffer, uint64_t indirectOffset,
                                              BufferPtr countBuffer, uint64_t countOffset,
                                              uint32_t maxDrawCount, uint32_t stride) = 0;

        /**
         * @brief バッファを指定値でフィル
         *
         * Indirect Drawのカウンタリセット等に使用します。
         * @param buffer 対象バッファ
         * @param offset オフセット（バイト）
         * @param size サイズ（バイト）
         * @param value フィル値（32bit）
         */
        virtual void FillBuffer(BufferPtr buffer, uint64_t offset, uint64_t size, uint32_t value) = 0;

        /**
         * @brief コンピュートシェーダーディスパッチ
         * @param threadGroupCountX Xスレッドグループ数
         * @param threadGroupCountY Yスレッドグループ数
         * @param threadGroupCountZ Zスレッドグループ数
         */
        virtual void Dispatch(uint32_t threadGroupCountX, uint32_t threadGroupCountY, uint32_t threadGroupCountZ) = 0;

        /**
         * @brief インデックスを使わない間接描画を記録する
         *
         * 引数は DrawIndirectCommand の配列で、バッファは ResourceUsage::IndirectBuffer を付けて作る。
         * 計算シェーダーで引数を書いた後、BufferBarrier で UnorderedAccess から IndirectArgument に遷移し、
         * render pass の中で描画する。次に書く前には IndirectArgument から UnorderedAccess に戻す。
         * drawCount が 1 より大きい場合は bMultiDrawIndirect が必要。
         * FirstInstance を非 0 にする場合は bDrawIndirectFirstInstance が必要。GPU が詰めた中身は CPU から検査できない。
         * 呼び側は戻り値を必ず見ること。false の場合、この呼び出しでは何も描かれない。
         *
         * @param indirectBuffer 間接引数の配列を格納したバッファ
         * @param offset 最初の引数のバイト位置（4 の倍数）
         * @param drawCount 描画コマンド数（0 なら引数を読まない）
         * @param stride コマンド間のバイト数（drawCount が 2 以上なら 4 の倍数かつ引数の大きさ以上）
         * @return 記録したら true。未対応、バッファが無効か用途が不正、オフセットかストライドが不正、
         *         必要な多重描画機能が無効、描画数がデバイスの上限超過、または引数の範囲外なら false。
         */
        virtual bool DrawIndirect(BufferPtr indirectBuffer, uint64_t offset, uint32_t drawCount, uint32_t stride)
        {
            (void)indirectBuffer;
            (void)offset;
            (void)drawCount;
            (void)stride;
            return false;
        }

        /**
         * @brief インデックスを使わず、GPU 側の件数を参照する間接描画を記録する
         *
         * 引数は DrawIndirectCommand の配列で、引数と件数のバッファは共に ResourceUsage::IndirectBuffer を付けて作る。
         * 計算シェーダーで引数と件数を書いた後、BufferBarrier で UnorderedAccess から IndirectArgument に遷移し、
         * render pass の中で描画する。次に書く前には IndirectArgument から UnorderedAccess に戻す。
         * bDrawIndirectCount が必要。maxDrawCount が 1 より大きい場合も bMultiDrawIndirect は不要。
         * FirstInstance を非 0 にする場合は bDrawIndirectFirstInstance が必要。
         * GPU が書く件数はデバイスの maxDrawIndirectCount 以下にすること。CPU から引数や件数の中身は検査できない。
         * 呼び側は戻り値を必ず見ること。false の場合、この呼び出しでは何も描かれない。
         *
         * @param indirectBuffer 間接引数の配列を格納したバッファ
         * @param indirectOffset 最初の引数のバイト位置（4 の倍数）
         * @param countBuffer 実際の描画件数を uint32_t で格納したバッファ
         * @param countOffset 件数のバイト位置（4 の倍数）
         * @param maxDrawCount 描画するコマンドの最大数（0 なら引数を読まない）
         * @param stride コマンド間のバイト数（4 の倍数かつ引数の大きさ以上）
         * @return 記録したら true。未対応、機能が無効、バッファが無効か用途が不正、オフセットかストライドが不正、
         *         または引数か件数の範囲外なら false。
         */
        virtual bool DrawIndirectCount(BufferPtr indirectBuffer, uint64_t indirectOffset,
                                       BufferPtr countBuffer, uint64_t countOffset,
                                       uint32_t maxDrawCount, uint32_t stride)
        {
            (void)indirectBuffer;
            (void)indirectOffset;
            (void)countBuffer;
            (void)countOffset;
            (void)maxDrawCount;
            (void)stride;
            return false;
        }

        /**
         * @brief コンピュートシェーダーの間接ディスパッチ
         *
         * GPU 側のバッファから VkDispatchIndirectCommand（x・y・z のスレッドグループ数。3 つの uint32_t）を読んで
         * ディスパッチします。引数のバッファは ResourceUsage::IndirectBuffer で作り、書き込んだ後は
         * ResourceState::IndirectArgument か GenericRead（どちらも間接引数の読み取りの段とアクセスを含む）へ遷移させてください。
         * 引数の各成分は maxComputeWorkGroupCount を超えてはいけません（x は保証される最小値 65535 まで）。
         * 対応しないコマンドリスト（既定の実装）は何も記録せず false を返します。
         *
         * @param indirectBuffer 間接引数バッファ
         * @param offset バッファ内のオフセット（バイト。4 の倍数。引数 12 バイトがバッファに収まること）
         * @return 記録したら true。引数が不正（バッファが無い・ResourceUsage::IndirectBuffer が無い・オフセットが 4 の倍数でない・範囲外）か未対応なら false で何も記録しない
         */
        virtual bool DispatchIndirect(BufferPtr indirectBuffer, uint64_t offset)
        {
            (void)indirectBuffer;
            (void)offset;
            return false;
        }

        /**
         * @brief TLAS・BLAS の Build を記録する
         *
         * 一時作業領域はコマンドリストの枠ごとの輪から取り、入力のバッファと構築の先は枠の完了まで保つ。
         * @param desc 構築内容
         * @return RT未対応、入力不正、または記録失敗時はfalse
         */
        virtual bool BuildAccelerationStructure(const AccelerationStructureBuildDesc& desc)
        {
            (void)desc;
            return false;
        }

        /**
         * @brief TLAS・BLAS の Update を記録する
         *
         * TLAS は source の直近の構築とインスタンスの数が同じときだけ Update として記録する。
         * BLAS は source の直近の構築と幾何の形（種類・頂点の形式・インデックスの型・最大頂点・三角形の数）が
         * 同じなら Update、違えば destination の Build として記録する。
         * BLAS と TLAS はどちらも、source の構築の履歴が無ければ destination の Build として記録する。
         * @param desc 更新内容
         * @return RT未対応、入力不正、または記録失敗時はfalse
         */
        virtual bool UpdateAccelerationStructure(const AccelerationStructureBuildDesc& desc)
        {
            (void)desc;
            return false;
        }

        /**
         * @brief ray tracing pipelineを実行
         * @param width trace領域の幅
         * @param height trace領域の高さ
         * @param depth trace領域の深さ
         * @return traceを記録できた場合true
         */
        virtual bool TraceRays(uint32_t width, uint32_t height, uint32_t depth)
        {
            (void)width;
            (void)height;
            (void)depth;
            return false;
        }

        /**
         * @brief バッファコピー
         * @param src コピー元バッファ
         * @param dst コピー先バッファ
         * @param size コピーサイズ。0の場合はsrcのサイズ
         * @param srcOffset コピー元オフセット
         * @param dstOffset コピー先オフセット
         */
        virtual void CopyBuffer(BufferPtr src, BufferPtr dst, uint64_t size = 0,
                                uint64_t srcOffset = 0, uint64_t dstOffset = 0) = 0;

        /**
         * @brief バッファからテクスチャへのコピー
         * @param src コピー元バッファ
         * @param dst コピー先テクスチャ
         * @param width コピー幅
         * @param height コピー高さ
         * @param bufferOffset バッファ内のオフセット
         * @param mipLevel コピー先のミップレベル
         * @param arrayIndex コピー先の配列インデックス
         */
        virtual void CopyBufferToTexture(BufferPtr src, TexturePtr dst,
                                         uint32_t width, uint32_t height, uint64_t bufferOffset = 0,
                                         uint32_t mipLevel = 0, uint32_t arrayIndex = 0) = 0;

        /**
         * @brief バッファからテクスチャの矩形へのコピー（タイルなどの部分書き込み用）
         *
         * 記録時点でテクスチャが TransferDst の状態であることが前提（呼び出し側が TextureBarrier で遷移する）。
         * @param src コピー元バッファ（領域は BufferOffset から行を詰めて並ぶ）
         * @param dst コピー先テクスチャ
         * @param region コピー先の矩形とバッファ内のオフセット
         * @return 記録できたら true。未対応の実装は false
         */
        virtual bool CopyBufferToTextureRegion(BufferPtr src, TexturePtr dst, const TextureRegionCopy& region)
        {
            (void)src;
            (void)dst;
            (void)region;
            return false;
        }

        /**
         * @brief テクスチャの矩形からバッファへのコピー（部分書き込みの読み戻し用）
         *
         * 記録時点でテクスチャが TransferSrc の状態であることが前提。
         * @return 記録できたら true。未対応の実装は false
         */
        virtual bool CopyTextureRegionToBuffer(TexturePtr src, BufferPtr dst, const TextureRegionCopy& region)
        {
            (void)src;
            (void)dst;
            (void)region;
            return false;
        }

        /**
         * @brief テクスチャからバッファへのコピー
         * @param src コピー元テクスチャ
         * @param dst コピー先バッファ
         * @param width コピー幅
         * @param height コピー高さ
         * @param bufferOffset バッファ内のオフセット
         * @param mipLevel コピー元のミップレベル
         * @param arrayIndex コピー元の配列インデックス
         */
        virtual void CopyTextureToBuffer(TexturePtr src, BufferPtr dst,
                                         uint32_t width, uint32_t height, uint64_t bufferOffset = 0,
                                         uint32_t mipLevel = 0, uint32_t arrayIndex = 0) = 0;

        /**
         * @brief テクスチャからテクスチャへのコピー
         * @param src コピー元テクスチャ
         * @param dst コピー先テクスチャ
         * @param width コピー幅
         * @param height コピー高さ
         * @param srcMipLevel コピー元のミップレベル
         * @param srcArrayIndex コピー元の配列インデックス
         * @param dstMipLevel コピー先のミップレベル
         * @param dstArrayIndex コピー先の配列インデックス
         */
        virtual void CopyTexture(TexturePtr src, TexturePtr dst,
                                 uint32_t width, uint32_t height,
                                 uint32_t srcMipLevel = 0, uint32_t srcArrayIndex = 0,
                                 uint32_t dstMipLevel = 0, uint32_t dstArrayIndex = 0) = 0;

        /**
         * @brief テクスチャのミップチェーンを生成
         * @param texture 対象テクスチャ
         */
        virtual void GenerateMipmaps(TexturePtr texture) = 0;

        /**
         * @brief バッファのリソースバリア（状態遷移）
         * @param buffer バッファ
         * @param beforeState 遷移前の状態
         * @param afterState 遷移後の状態
         * @param offset バッファ内のオフセット
         * @param size 対象のサイズ
         */
        virtual void BufferBarrier(BufferPtr buffer, ResourceState beforeState, ResourceState afterState,
                                   uint64_t offset = 0, uint64_t size = 0) = 0;

        /**
         * @brief テクスチャのリソースバリア（状態遷移）
         * @param texture テクスチャ
         * @param beforeState 遷移前の状態
         * @param afterState 遷移後の状態
         * @param mipLevel 対象のミップレベル
         * @param arrayIndex 対象の配列インデックス
         * @param mipCount 対象のミップレベル数（0で全て）
         * @param arrayCount 対象の配列数（0で全て）
         */
        virtual void TextureBarrier(TexturePtr texture, ResourceState beforeState, ResourceState afterState,
                                    uint32_t mipLevel = 0, uint32_t arrayIndex = 0, uint32_t mipCount = 0, uint32_t arrayCount = 0) = 0;

        /**
         * @brief 全体のメモリバリアを張る（全ステージの全書き込み → 全ステージの読み書き）
         *
         * 同じキューで提出の順に前にある全コマンドの書き込みを、このバリアより後の全コマンドが待つ。
         * 資源を名指しせず layout も変えない。render pass の外で記録する。
         * 同期を持たないバックエンドは何もしない。
         */
        virtual void GlobalMemoryBarrier()
        {
        }

        /**
         * @brief old/new の layout を明示してテクスチャのバリアを張る
         *
         * 共有の layout を読まず、書き換えもしない（最終の layout は記録の後に CommitTextureLayout で書き戻す）。
         * layout を追跡しないバックエンドは状態だけの TextureBarrier に委ねる。
         */
        virtual void TextureBarrierExplicit(TexturePtr texture, const ExplicitTextureBarrierDesc &desc)
        {
            TextureBarrier(texture, desc.BeforeState, desc.AfterState,
                           desc.MipLevel, desc.ArrayIndex, desc.MipCount, desc.ArrayCount);
        }

        /**
         * @brief テクスチャの共有の layout を読む（記録の前の計画の起点と、Serial の区間の記録の後の確定に使う）
         */
        virtual TextureLayout GetTextureLayout(const ITexture *texture) const
        {
            (void)texture;
            return TextureLayout::Undefined;
        }

        /**
         * @brief 計画した最終の layout をテクスチャの共有の layout へ書き戻す
         */
        virtual void CommitTextureLayout(ITexture *texture, TextureLayout layout)
        {
            (void)texture;
            (void)layout;
        }

        /**
         * @brief このリストの記録が共有の layout を書き換えるかを切り替える
         *
         * false の間は EndRenderPass・TextureBarrier などが共有の layout を更新しない。
         * layout を計画した区間を記録するときに使い、区間の後に CommitTextureLayout で書き戻す。
         */
        virtual void SetSharedTextureLayoutWrites(bool bEnabled)
        {
            (void)bEnabled;
        }
    };

} // namespace NorvesLib::RHI
