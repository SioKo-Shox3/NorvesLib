#pragma once

#include "RHITypes.h"
#include "PresentationSurfaceSelection.h"
#include "RHIErrors.h"
#include "DeviceCapabilities.h"
#include "IGPUResourceAllocator.h"
#include "ITexture.h"
#include "IDescriptorSet.h"
#include "IPipeline.h"
#include "IAccelerationStructure.h"
#include "Container/Containers.h"
#include "Math/Matrix4x4.h"
#include "Platform/NativeWindowHandle.h"

namespace NorvesLib::RHI
{
    class FrameResourceWriteTracker;

    /** @brief パイプラインの作成の呼び出しの数（開発ビルドの診断。Release では 0） */
    struct PipelineCreationCounts
    {
        uint64_t Graphics = 0;
        uint64_t Compute = 0;
        uint64_t RayTracing = 0;
    };

    /**
     * @brief サンプラー作成情報
     */
    struct SamplerDesc
    {
        FilterMode filterMin = FilterMode::Point;
        FilterMode filterMag = FilterMode::Point;
        FilterMode filterMip = FilterMode::Point;
        TextureAddressMode addressU = TextureAddressMode::Wrap;
        TextureAddressMode addressV = TextureAddressMode::Wrap;
        TextureAddressMode addressW = TextureAddressMode::Wrap;
        float mipLODBias = 0.0f;
        uint32_t maxAnisotropy = 1;
        CompareFunc compareFunc = CompareFunc::Never;
        float borderColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        float minLOD = 0.0f;
        float maxLOD = FLT_MAX;
    };

    /**
     * @brief シェーダー作成情報
     */
    struct ShaderDesc
    {
        ShaderStage stage = ShaderStage::None;
        NorvesLib::Core::Container::String entryPoint = "main";
        NorvesLib::Core::Container::VariableArray<uint8_t> byteCode;
        NorvesLib::Core::Container::String sourceCode; // ソースコード（コンパイル済みでない場合）
    };

    /**
     * @brief スワップチェーン作成情報
     */
    struct SwapChainDesc
    {
        Core::Platform::NativeWindowHandle windowHandle;
        uint32_t width = 0;
        uint32_t height = 0;
        Format format = Format::R8G8B8A8_UNORM;
        uint32_t bufferCount = 2;
        bool vsync = true;
        HdrMode hdrMode = HdrMode::Off; // 希望する HDR 表示方式。既定では SDR のみを使う。
        float peakNits = kDefaultPresentationPeakNits; // HDR10 の最大輝度と MaxCLL（nit）。
    };

    /**
     * @brief レンダーターゲット設定
     */
    struct RenderTargetBlendDesc
    {
        bool blendEnable = false;
        BlendFactor srcBlend = BlendFactor::One;
        BlendFactor dstBlend = BlendFactor::Zero;
        BlendOp blendOp = BlendOp::Add;
        BlendFactor srcBlendAlpha = BlendFactor::One;
        BlendFactor dstBlendAlpha = BlendFactor::Zero;
        BlendOp blendOpAlpha = BlendOp::Add;
        uint8_t renderTargetWriteMask = 0xF; // R|G|B|A
    };

    /**
     * @brief グラフィックパイプライン作成情報
     *
     * デバイスはこの記述子の全部を鍵にしてパイプラインを持ち続ける（IDevice::CreateGraphicsPipeline）。
     * フィールドを足したら、VulkanDevice の鍵（AppendGraphicsPipelineKey）にも足す。
     */
    struct GraphicsPipelineDesc
    {
        // シェーダー
        ShaderPtr vertexShader;
        ShaderPtr pixelShader;
        ShaderPtr geometryShader;
        ShaderPtr hullShader;   // Vulkan: tessControlShader
        ShaderPtr domainShader; // Vulkan: tessEvalShader

        // 頂点入力
        Core::Container::VariableArray<VertexBindingDesc> vertexBindings;
        Core::Container::VariableArray<VertexAttributeDesc> vertexAttributes;

        // プリミティブトポロジー
        PrimitiveTopology primitiveTopology = PrimitiveTopology::TriangleList;
        uint32_t patchControlPoints = 3; // テッセレーション用

        // ラスタライザステート
        RasterState rasterState;

        // デプスステンシルステート
        DepthStencilState depthStencilState;

        // ブレンドステート
        BlendState blendState;

        // レンダーパス
        RenderPassPtr renderPass;

        // ディスクリプタセットレイアウト（パイプラインレイアウト用）
        Core::Container::VariableArray<DescriptorSetDesc> descriptorSetLayouts;
    };

    /**
     * @brief コンピュートパイプライン作成情報
     *
     * デバイスはこの記述子の全部を鍵にしてパイプラインを持ち続ける。フィールドを足したら VulkanDevice の鍵にも足す。
     */
    struct ComputePipelineDesc
    {
        ShaderPtr computeShader;

        // ディスクリプタセットレイアウト（パイプラインレイアウト用）
        Core::Container::VariableArray<DescriptorSetDesc> descriptorSetLayouts;
    };

    /**
     * @brief アタッチメント記述子
     */
    struct AttachmentDesc
    {
        Format format = Format::UNKNOWN;
        bool isDepthStencil = false;
        bool clear = true;
        float clearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        /** @brief 整数形式（IsUnsignedIntegerFormat）の添付のクリア値。浮動小数の clearColor は使わない */
        uint32_t clearColorUint[4] = {0u, 0u, 0u, 0u};
        float clearDepth = 1.0f;
        uint32_t clearStencil = 0;
        AttachmentLoadOp loadOp = AttachmentLoadOp::Clear;
        AttachmentStoreOp storeOp = AttachmentStoreOp::Store;
        ResourceState initialState = ResourceState::Undefined;
        ResourceState finalState = ResourceState::Present;
    };

    /**
     * @brief レンダーパス作成情報
     *
     * デバイスはこの記述子の全部（AttachmentDesc の全フィールド）を鍵にしてレンダーパスを持ち続ける。
     * フィールドを足したら、VulkanDevice の鍵（AppendRenderPassKey）にも足す。
     */
    struct RenderPassDesc
    {
        NorvesLib::Core::Container::VariableArray<AttachmentDesc> colorAttachments;
        AttachmentDesc depthStencilAttachment;
        bool hasDepthStencil = false;
    };

    /**
     * @brief フレームバッファ作成情報
     *
     * デバイスはレンダーパスと attachment の view の組（テクスチャの ID と layer）・大きさを鍵にして持ち続ける。
     */
    struct FramebufferDesc
    {
        NorvesLib::Core::Container::VariableArray<TexturePtr> colorTargets;
        TexturePtr depthStencilTarget;
        RenderPassPtr renderPass;
        uint32_t width = 0;
        uint32_t height = 0;
        /** @brief 配列デプスアタッチメントで使用する0-based layer（キューブ配列はキューブの番号 * 6 + 面） */
        uint32_t depthStencilArrayLayer = 0;
    };

    /**
     * @brief 鍵で持ち続けるレンダーパス・フレームバッファ・パイプラインの数（累計）
     *
     * Created は実際に作った数（鍵に合う物が無かった）、Reused は持っていた物を返した数。
     */
    struct ObjectCacheStats
    {
        uint64_t CreatedFramebuffers = 0;
        uint64_t CreatedRenderPasses = 0;
        uint64_t CreatedPipelines = 0;
        uint64_t ReusedFramebuffers = 0;
        uint64_t ReusedRenderPasses = 0;
        uint64_t ReusedPipelines = 0;
        uint64_t Evicted = 0; ///< 見えなくなって手放した数
        uint64_t Entries = 0; ///< 今持っている数
    };

    /**
     * @brief 形式の対応を調べる用途
     */
    enum class FormatUsage : uint8_t
    {
        Sampled,
        RenderTarget,
        Storage,
        LinearMipGeneration,
        SampledLinear
    };

    /**
     * @brief パイプラインキャッシュを保存する条件
     */
    enum class PipelineCacheSavePolicy : uint8_t
    {
        Always,     ///< 大きさにかかわらず現在のデータを保存する。
        OnlyIfGrown ///< 前回の保存時または読み込み時より大きくなったときだけ保存する。
    };

    /**
     * @brief デバイスインターフェース
     */
    class IDevice
    {
    public:
        virtual ~IDevice() = default;

        /**
         * @brief 指定した形式が用途に対応しているかを返す
         * @note Vulkan では物理デバイスの optimal tiling の形式特性を照会する。
         *       LinearMipGeneration は GenerateMipmaps を呼べるかを示す。
         *       SampledLinear はシェーダーから線形補間で読めるかを示す。
         */
        virtual bool IsFormatSupported(Format format, FormatUsage) const
        {
            return format != Format::UNKNOWN;
        }

        /**
         * @brief この記述の画像を作れるかを返す
         * @note 次元・形式・用途の組み合わせへの対応と、幅・高さ・深さ・ミップ数・配列数・大きさの上限をまとめて調べる。
         *       メモリの空きは調べない。
         */
        virtual bool IsTextureSupported(const TextureDesc& desc) const
        {
            return desc.TextureFormat != Format::UNKNOWN;
        }

        /**
         * @brief バッファを作成
         * @param desc バッファ記述子
         * @return 作成されたバッファオブジェクト
         */
        virtual BufferPtr CreateBuffer(const BufferDesc &desc) = 0;

        /**
         * @brief 加速構造リソースを作成
         * @return 基底の未対応実装はnullptrを返す。対応バックエンドはoverrideする。
         */
        virtual AccelerationStructurePtr CreateAccelerationStructure(const AccelerationStructureDesc &)
        {
            return {};
        }

        /**
         * @brief テクスチャを作成
         * @param desc テクスチャ記述子
         * @return 作成されたテクスチャオブジェクト
         */
        virtual TexturePtr CreateTexture(const TextureDesc &desc) = 0;

        /**
         * @brief サンプラーを作成
         * @param desc サンプラー記述子
         * @return 作成されたサンプラーオブジェクト
         */
        virtual SamplerPtr CreateSampler(const SamplerDesc &desc) = 0;

        /**
         * @brief シェーダーを作成
         * @param desc シェーダー記述子
         * @return 作成されたシェーダーオブジェクト
         */
        virtual ShaderPtr CreateShader(const ShaderDesc &desc) = 0;

        /**
         * @brief コマンドリストを作成
         * @return 作成されたコマンドリストオブジェクト
         */
        virtual CommandListPtr CreateCommandList() = 0;

        /**
         * @brief スワップチェーンを作成
         * @param desc スワップチェーン記述子
         * @return 作成されたスワップチェーンオブジェクト
         */
        virtual SwapChainPtr CreateSwapChain(const SwapChainDesc &desc) = 0;

        /**
         * @brief レンダーパスを作成
         *
         * 記述子が同じ物を前に作っていればそれを返す（互換の条件で持ち続ける）。返した物は書き換えない。
         * @param desc レンダーパス記述子
         * @return 作成されたレンダーパスオブジェクト
         */
        virtual RenderPassPtr CreateRenderPass(const RenderPassDesc &desc) = 0;

        /**
         * @brief フレームバッファを作成
         *
         * レンダーパス・attachment の view の組・大きさが同じ物を前に作っていればそれを返す。
         * 一時の描画先がフレームごとに替わっても、組ごとに 1 つ作って持ち続ける。
         * @param desc フレームバッファ記述子
         * @return 作成されたフレームバッファオブジェクト
         */
        virtual FramebufferPtr CreateFramebuffer(const FramebufferDesc &desc) = 0;

        /**
         * @brief グラフィックパイプラインを作成
         *
         * 記述子（シェーダー・状態・レンダーパス・レイアウト）が同じ物を前に作っていればそれを返す。
         * @param desc パイプライン記述子
         * @return 作成されたパイプラインオブジェクト
         */
        virtual PipelinePtr CreateGraphicsPipeline(const GraphicsPipelineDesc &desc) = 0;

        /**
         * @brief コンピュートパイプラインを作成
         *
         * 記述子が同じ物を前に作っていればそれを返す。
         * @param desc パイプライン記述子
         * @return 作成されたパイプラインオブジェクト
         */
        virtual PipelinePtr CreateComputePipeline(const ComputePipelineDesc &desc) = 0;

        /**
         * @brief 鍵で持ち続ける物のフレームを進め、見えなくなった鍵を手放す（RenderThread がフレームの提出の後に 1 回呼ぶ）
         *
         * 数フレーム求められず、デバイスのほかに持ち手が無い物を手放す。破棄は提出の完了まで遅れる。
         */
        virtual void AdvanceObjectCacheFrame() {}

        /**
         * @brief 鍵で持ち続ける物を全部手放す（終了の前。WaitIdle の後に呼ぶ）
         */
        virtual void ReleaseObjectCache() {}

        /**
         * @brief 鍵で持ち続ける物の作成数・使い回した数
         */
        virtual ObjectCacheStats GetObjectCacheStats() const { return {}; }

        /**
         * @brief レイトレーシングパイプラインを作成
         * @return 未対応の描画バックエンドではnullptrを返す
         */
        virtual PipelinePtr CreateRayTracingPipeline(const RayTracingPipelineDesc&)
        {
            return {};
        }

        /**
         * @brief ディスクリプタセットを作成
         * @param desc ディスクリプタセット記述子
         * @return 作成されたディスクリプタセットオブジェクト
         */
        virtual DescriptorSetPtr CreateDescriptorSet(const DescriptorSetDesc &desc) = 0;

        /**
         * @brief 共有のディスクリプタセットレイアウトを引く（無ければ作る）
         *
         * 同じ束縛の形には 1 つだけ作り、デバイスが生きている間は使い回す。どのスレッドから呼んでもよい。
         * @return レイアウト。未対応の描画バックエンドや作れない形では nullptr
         */
        virtual DescriptorSetLayoutPtr GetOrCreateDescriptorSetLayout(const DescriptorSetDesc &desc)
        {
            (void)desc;
            return nullptr;
        }

        /**
         * @brief フレームごとにまとめた記述子の pool を作る（フレームの持ち主が飛行中のスロットごとに 1 つ持つ）
         * @param capacity pool 1 つの容量
         * @return 未対応の描画バックエンドでは nullptr
         */
        virtual FrameDescriptorAllocatorPtr CreateFrameDescriptorAllocator(const FrameDescriptorPoolCapacity &capacity)
        {
            (void)capacity;
            return nullptr;
        }

        /**
         * @brief 守られていない上書きの見張り（開発ビルドだけ。デバイスが持ち、デバイスの資源が報告する）
         * @return Release・未対応の描画バックエンドでは nullptr
         */
        virtual FrameResourceWriteTracker *GetFrameResourceWriteTracker() { return nullptr; }

        /**
         * @brief シェーダーコンパイラを作成
         * @return 対応するRHI用シェーダーコンパイラ
         */
        virtual ShaderCompilerPtr CreateShaderCompiler() = 0;

        /**
         * @brief Slangシェーダーコンパイラを作成
         * @return 対応するRHI用Slangコンパイラ。未対応の場合はnullptr
         */
        virtual ShaderCompilerPtr CreateSlangShaderCompiler() { return nullptr; }

        /**
         * @brief GPUリソースアロケーターを取得
         * @return GPUリソースアロケーター。未対応の場合はnullptr
         */
        virtual IGPUResourceAllocator* GetResourceAllocator() = 0;

        /**
         * @brief sparse テクスチャへ結ぶ物理メモリの塊を作成（DeviceLocal）
         * @param sizeBytes 大きさ（SparsePageSizeBytes の倍数）
         * @param debugName デバッグ名
         * @return 作成した塊。sparse に対応しないバックエンドや確保に失敗したときは nullptr
         */
        virtual SparseMemoryBlockPtr CreateSparseMemoryBlock(uint64_t sizeBytes, const char *debugName = nullptr)
        {
            (void)sizeBytes;
            (void)debugName;
            return nullptr;
        }

        /**
         * @brief sparse テクスチャのタイル・ミップテイルへのページの結び付け・外しを1回の提出で出す
         *
         * 結び付けはグラフィックスのキューとセマフォで順序付けられ、次にグラフィックスのキューへ送る提出は
         * この結び付けが終わってから始まる（結んだタイルを読む描画より前に結び付けが終わる）。
         * 要求は全部が有効なときだけ提出し、1つでも不正なら何も変えずに false を返す。
         * コマンドの送信・プレゼントと同じ呼び出し側の直列化の下で呼ぶ（キューへの外部同期）。
         * タイルを結び直す・外すときは、そのタイルを読む提出中のフレームが無いことを呼び出し側が保証する
         * （外したページの再利用は、使った提出の serial の完了まで GpuRetireQueue が止める）。
         * @param request 結び付け・外しの集合
         * @return 提出できたら true（空の要求も true）
         */
        virtual bool BindSparse(const SparseBindRequest &request)
        {
            (void)request;
            return false;
        }

        /**
         * @brief コマンドキューを待機
         */
        virtual void WaitIdle() = 0;

        /// @brief デバイスまたは描画サーフェスの喪失を記録していれば true を返す。
        virtual bool IsDeviceLost() const { return false; }

        /// @brief 最初に受けた致命的な結果の種別を返す。途中の catch に例外が飲まれても後から取り出せる。記録が無ければ false を返す。
        virtual bool TryGetFatalResultKind(DeviceLostKind& outKind) const { (void)outKind; return false; }

        /**
         * @brief 使用しているAPIを取得
         * @return 使用中のRHI API
         */
        virtual API GetAPI() const = 0;

        /**
         * @brief デバイスの能力情報を取得
         * @return DeviceCapabilities への const 参照
         */
        virtual const DeviceCapabilities &GetCapabilities() const = 0;

        /**
         * @brief DeviceLocal ヒープの予算と使用量を取得
         * @return 取得できないバックエンドでは bValid が false の値を返す
         */
        virtual VideoMemoryBudget GetVideoMemoryBudget() const { return {}; }

        /**
         * @brief 保存先が指定されていれば、パイプラインキャッシュをディスクへ保存する
         * @param policy キャッシュの大きさが増えたときだけ保存するか、常に保存するかを指定する
         */
        virtual void SavePipelineCache(PipelineCacheSavePolicy policy) { (void)policy; }

        /** @brief このデバイスでパイプライン作成を呼び出した累計を取得する */
        virtual PipelineCreationCounts GetPipelineCreationCounts() const { return {}; }

        /**
         * @brief 描画API固有のクリップ空間に合わせてプロジェクション行列を補正
         *
         * 右手系座標のプロジェクション行列を現在の描画APIのクリップ空間に変換します。
         * Y軸反転（Vulkan等）や深度範囲の調整をAPI側で吸収します。
         *
         * @param projection 補正前のプロジェクション行列
         * @param bApplyYFlip Y軸反転を適用するか（シャドウマップではfalse）
         * @return 補正済みのプロジェクション行列
         */
        virtual Math::Matrix4x4 AdjustProjectionForClipSpace(
            const Math::Matrix4x4 &projection, bool bApplyYFlip = true) const = 0;
    };

} // namespace NorvesLib::RHI
