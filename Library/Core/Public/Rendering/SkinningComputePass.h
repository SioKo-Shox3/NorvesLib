#pragma once

#include "Container/Containers.h"
#include "Rendering/DrawCommand.h"
#include "Rendering/FrameUseRing.h"
#include "Rendering/IViewPass.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"
#include "Rendering/RenderGraph/RenderGraphTypes.h"
#include "Rendering/SkinnedMeshTypes.h"
#include "RHI/RHITypes.h"

#include <cstdint>

namespace NorvesLib::RHI
{
    class IDevice;
    class ICommandList;
}

namespace NorvesLib::Core::Rendering
{
    class ShaderManager;
    class VisibilityResolvePass;
    struct ViewRenderContext;

    /**
     * @brief 計算シェーダーが書くスキニング済みの頂点（今・前のフレーム共通。ワールド空間）
     *
     * 出力バッファは詰めた float の列で、1 頂点が 32 バイト。シェーダー（skinning_compute.comp）の書き方と同じ並び。
     */
    struct SkinnedOutputVertex
    {
        float Position[3] = {};
        float Normal[3] = {};
        float TexCoord[2] = {};
    };

    static_assert(sizeof(SkinnedOutputVertex) == 32, "skinning_compute.comp の出力の並びと一致しなければならない");

    /**
     * @brief dispatch の 1 次元目・2 次元目のグループ数の上限
     *
     * Vulkan が保証する maxComputeWorkGroupCount の最小値。1 インスタンスのグループ数がこれを超えるときは
     * 2 次元目へ広げる。
     */
    constexpr uint32_t SKINNING_MAX_GROUP_COUNT = 65535;

    /**
     * @brief storage buffer 1 本の束縛の大きさの上限（バイト）
     *
     * Vulkan が保証する maxStorageBufferRange の最小値（2^27）。RHI は実機の値を公開していないので、保証された最小値で抑える。
     * 出力の今・前のバッファ（1 頂点 32 バイト）はこの範囲に収まる頂点数まで、入力の頂点（1 頂点 64 バイト）も同じ。
     */
    constexpr uint64_t SKINNING_MAX_BINDING_BYTES = 1ull << 27;

    /** @brief 出力のバッファ 1 本に詰められる頂点数の上限（Declare が合計を抑える値） */
    constexpr uint32_t SKINNING_MAX_OUTPUT_VERTICES =
        static_cast<uint32_t>(SKINNING_MAX_BINDING_BYTES / sizeof(SkinnedOutputVertex));

    /** @brief 計画へ渡す、検証済みのスキニングの 1 描画 */
    struct SkinningComputePlanDraw
    {
        uint32_t CommandIndex = 0;
        uint32_t FrameLeaseIndex = 0;
        uint64_t VertexCount = 0;
        uint32_t SourceFirstIndex = 0;
        uint32_t SourceIndexCount = 0;
        bool bCastShadow = true;
        bool bMainViewVisible = true;
        /** @brief VSM が送り先の段・面ごとに描く範囲を選ぶ影の元か */
        bool bShadowLodPerSlice = false;
        /** @brief 部位ごとの GBuffer の LOD を格納した列での先頭と要素数 */
        uint32_t ShadowPartLodOffset = 0;
        uint32_t ShadowPartLodCount = 0;
    };

    /** @brief コンポーネントの出力範囲を割り当てた 1 描画 */
    struct SkinningComputePlannedDraw
    {
        uint32_t CommandIndex = 0;
        uint32_t FrameLeaseIndex = 0;
        uint32_t ComponentIndex = 0;
        uint32_t VertexBase = 0;
        uint32_t VertexCount = 0;
        uint32_t SourceFirstIndex = 0;
        uint32_t SourceIndexCount = 0;
        bool bCastShadow = true;
        bool bMainViewVisible = true;
        /** @brief VSM が送り先の段・面ごとに描く範囲を選ぶ影の元か */
        bool bShadowLodPerSlice = false;
        /** @brief 部位ごとの GBuffer の LOD を格納した列での先頭と要素数 */
        uint32_t ShadowPartLodOffset = 0;
        uint32_t ShadowPartLodCount = 0;
    };

    /** @brief 1 回の変形と、それを共有する描画の範囲 */
    struct SkinningComputePlanComponent
    {
        uint32_t FrameLeaseIndex = 0;
        uint32_t VertexBase = 0;
        uint32_t VertexCount = 0;
        uint32_t FirstDraw = 0;
        uint32_t DrawCount = 0;
    };

    /** @brief コンポーネントごとの変形と描画の計画。作業領域もフレーム間で再利用する */
    struct SkinningComputePlan
    {
        Container::VariableArray<SkinningComputePlanComponent> Components;
        Container::VariableArray<SkinningComputePlannedDraw> Draws;
        uint64_t TotalVertices = 0;
        uint32_t DroppedComponentCount = 0;

        /** @brief 計画の内容を消し、作業領域の容量を再利用できる状態にする */
        void Clear()
        {
            Components.clear();
            Draws.clear();
            TotalVertices = 0;
            DroppedComponentCount = 0;
            ComponentByLease.clear();
            NextDraw.clear();
        }

        Container::UnorderedMap<uint32_t, uint32_t> ComponentByLease;
        Container::VariableArray<uint32_t> NextDraw;
    };

    /**
     * @brief リースが同じ描画をまとめ、コンポーネントごとに出力範囲を割り当てる
     *
     * 同じリースの描画は同じ頂点数を持つ。影だけを対象にするときは影を落とす描画だけを含める。
     * 上限に収まらないコンポーネントは描画の数にかかわらず 1 個として数える。
     */
    void BuildSkinningComputePlan(const SkinningComputePlanDraw* draws,
                                  uint32_t drawCount,
                                  bool bShadowCastersOnly,
                                  uint32_t maxOutputVertices,
                                  SkinningComputePlan& outPlan);

    /** @brief 1 回の dispatch（1 コンポーネントぶん）の入力と出力の範囲 */
    struct SkinningComputeDispatch
    {
        /** @brief 入力の頂点（SkinnedMeshVertex の列） */
        RHI::BufferPtr SkinVertices;
        /** @brief 今のフレームの変換とパレット（SkinnedMeshGpuStore の PaletteBuffer） */
        RHI::BufferPtr Palette;
        /** @brief 直前のフレームの変換とパレット（SkinnedMeshGpuStore の PreviousPaletteBuffer） */
        RHI::BufferPtr PreviousPalette;
        /** @brief 今のフレームの頂点の書き込み先（storage） */
        RHI::BufferPtr CurrentVertices;
        /** @brief 直前のフレームの頂点の書き込み先（storage） */
        RHI::BufferPtr PreviousVertices;
        uint32_t VertexCount = 0;
        /** @brief 出力バッファの中で、このコンポーネントが書き始める頂点の番号 */
        uint32_t OutputVertexBase = 0;
        /** @brief dispatch の 1 次元目のグループ数の上限（実機では SKINNING_MAX_GROUP_COUNT。小さくして 2 次元目へ広げる動きを試せる） */
        uint32_t GroupCountXLimit = SKINNING_MAX_GROUP_COUNT;
        /** @brief 入力の拡張頂点（MeshVertexExtra の列）。入出力がそろったときだけ使う */
        RHI::BufferPtr SourceExtras;
        /** @brief 今のフレームの拡張頂点の書き込み先。先頭の頂点番号は CurrentVertices と同じ */
        RHI::BufferPtr ExtraVertices;
    };

    /**
     * @brief スキニングの頂点を計算シェーダーで変形する本体（RenderGraph にも GPU のテストにも使う）
     *
     * 1 dispatch ごとに UBO とディスクリプタセットを使う。資源は FrameUseRing が持ち、BeginFrame で
     * 飛行中のフレームの番号の枠を選ぶ。Record を呼ぶたびに枠の次の資源を使い、足りなければ増やす。
     * 使用済みの位置が戻るのはフレームの通し番号が変わったときだけなので、1 フレームに何回 Record しても
     * （同じパスが複数のビューポートで何回 Execute されても）、提出前の資源を上書きしない。
     */
    class SkinningCompute final
    {
    public:
        static constexpr uint32_t ThreadsPerGroup = 64;

        SkinningCompute();
        ~SkinningCompute();

        SkinningCompute(const SkinningCompute&) = delete;
        SkinningCompute& operator=(const SkinningCompute&) = delete;

        /** @brief 通常のパイプラインを作れなければ false。拡張用だけ作れなければ通常の変形を続ける */
        bool Initialize(RHI::IDevice* device, ShaderManager* shaderManager);
        void Shutdown();
        bool IsReady() const { return m_Pipeline != nullptr; }
        bool IsExtraReady() const { return m_ExtraPipeline != nullptr; }

        /**
         * @brief 飛行中のフレームの番号の枠を選ぶ。フレームの通し番号が前回と違えば、その枠の使用済みの位置を戻す
         * @param inFlightIndex ViewRenderContext::FrameIndex
         * @param frameSerial ViewRenderContext::ResolveRenderFrameSerial()（同じフレームの間は同じ値）
         */
        void BeginFrame(uint32_t inFlightIndex, uint64_t frameSerial);

        /**
         * @brief 頂点数から dispatch のグループ数（x, y）を求める
         *
         * グループ数 g = ceil(vertexCount / ThreadsPerGroup) が groupCountXLimit に収まれば x = g、y = 1。
         * 収まらなければ x = groupCountXLimit、y = ceil(g / x) に広げる（シェーダーは y * (x * 64) + x 方向の番号で頂点を求める）。
         * @param groupCountXLimit 1 次元目の上限。SKINNING_MAX_GROUP_COUNT を超える値は SKINNING_MAX_GROUP_COUNT に抑える
         * @return 求められたら true。頂点数が 0、上限が 0、y が SKINNING_MAX_GROUP_COUNT を超えるときは false
         */
        static bool ComputeGroupCounts(uint32_t vertexCount, uint32_t groupCountXLimit, uint32_t& outX, uint32_t& outY);

        /**
         * @brief 1 インスタンスぶんの変形を記録する
         * @return 記録できたら true。入力・出力が足りない、範囲が出力バッファに収まらない、束縛が SKINNING_MAX_BINDING_BYTES を
         *         超える、グループ数が dispatch の上限を超えるときは false
         */
        bool Record(RHI::ICommandList* commandList, const SkinningComputeDispatch& dispatch);

    private:
        struct Use
        {
            RHI::BufferPtr Uniform;
            RHI::DescriptorSetPtr DescriptorSet;
        };

        RHI::IDevice* m_Device = nullptr;
        RHI::ShaderPtr m_Shader;
        RHI::PipelinePtr m_Pipeline;
        FrameUseRing<Use> m_Uses;
        RHI::ShaderPtr m_ExtraShader;
        RHI::PipelinePtr m_ExtraPipeline;
        FrameUseRing<Use> m_ExtraUses;
    };

    /** @brief 計算シェーダーでスキニングした描画 1 つぶんの結果（後のパスが読む） */
    struct SkinningComputeInstance
    {
        SkinnedMeshHandle MeshHandle;
        uint64_t ObjectId = 0;
        uint64_t SourceMeshComponentId = 0;
        /** @brief 元の描画（DrawParams）の材質の番号 */
        uint32_t MaterialIndex = 0;
        /** @brief 元の描画（DrawParams）の材質のハンドル（ビジビリティバッファの材質の表が実物の材質を引く） */
        MaterialHandle Material;
        /** @brief 元の描画のシェーディングの値。負の成分は材質の値を使う */
        float ShadingParams[4] = {-1.0f, -1.0f, -1.0f, -1.0f};
        /** @brief 元の描画の不透明度。1 未満は残像 */
        float Opacity = 1.0f;
        /** @brief 元の描画が不透明の一覧にあったか。ビジビリティバッファのラスタは不透明の描画だけを描く（半透明の一覧のものは影のためだけ） */
        bool bOpaque = true;
        /** @brief 主カメラ向けにこの範囲を描くか */
        bool bMainViewVisible = true;
        /** @brief このインスタンスを影の描画に使うか */
        bool bCastShadow = true;
        /** @brief VSM が送り先の段・面ごとに描く範囲を選ぶ影の元か */
        bool bShadowLodPerSlice = false;
        /** @brief 元の描画の資産を参照するフレーム内のリース番号 */
        uint32_t FrameLeaseIndex = UINT32_MAX;
        /** @brief 元の描画のサブメッシュ番号 */
        uint32_t SubMeshIndex = 0;
        /** @brief 元の描画で許容する最小の LOD 番号 */
        uint32_t MinLod = 0;
        /** @brief 元の描画で指定した固定 LOD。負の値なら自動選択 */
        int32_t ForcedLod = -1;
        /** @brief LOD の誤差をワールド空間に換算するための最大スケール */
        float MaxWorldScale = 1.0f;
        /** @brief 部位ごとの GBuffer の LOD を格納した列での先頭 */
        uint32_t ShadowPartLodOffset = 0;
        /** @brief 部位ごとの GBuffer の LOD を格納した列での要素数 */
        uint32_t ShadowPartLodCount = 0;
        /** @brief 出力バッファの先頭の頂点番号と頂点数。今・前で同じで、同じコンポーネントの描画は範囲を共有する */
        uint32_t VertexBase = 0;
        uint32_t VertexCount = 0;
        uint32_t IndexCount = 0;
        /**
         * @brief インデックスの範囲（先頭と数）。数が 0 ならメッシュ全体
         *
         * 影の元（bShadowLodPerSlice）ではサブメッシュの範囲を持ち、実際に描く範囲は VSM が選ぶ。
         */
        uint32_t SourceFirstIndex = 0;
        uint32_t SourceIndexCount = 0;
        /** @brief 入力のインデックスのバッファ（頂点番号は出力の先頭からの相対） */
        RHI::BufferPtr IndexBuffer;
        /** @brief 出力バッファの先頭のアドレスを含む、このインスタンスの先頭頂点のアドレス（BDA が無いときは 0） */
        uint64_t CurrentVertexAddress = 0;
        uint64_t PreviousVertexAddress = 0;
        /** @brief 入力の SkinnedMeshVertex の先頭アドレス（BDA が無いときは 0） */
        uint64_t SourceVertexAddress = 0;
        /** @brief 今のフレームに拡張頂点を出力したか。16B/頂点、接線はワールド空間の half4、色・UV1 は入力のまま */
        bool bHasVertexExtra = false;
        /** @brief このインスタンスの先頭頂点の拡張出力アドレス（拡張出力または BDA が無いときは 0） */
        uint64_t ExtraVertexAddress = 0;
    };

    /**
     * @brief スキニングのコンポーネントごとに、今と前のフレームの頂点を計算シェーダーで作る RenderGraph のパス
     *
     * 主カメラに見えるスキニング描画と、影の出力を読むときは影を落とす描画を集め、頂点を詰めた 2 本の
     * フレームごとのバッファ（今・前。storage・BDA）を RenderGraph の資源として宣言して書く。
     * 拡張頂点を持つコンポーネントがあり、拡張用のパイプラインが使えるときは、今のフレームの拡張頂点も
     * 同じ頂点番号で SkinningExtraVertices に書く。後のビジビリティバッファの
     * ラスタと材質の解決は、名前付きの資源（SkinningCurrentVertices・SkinningPreviousVertices）を Read して
     * GetInstances() の範囲を読む。今の GBuffer の経路は頂点シェーダーのスキニングのままで、このパスには依存しない。
     *
     * 既定は無効（SetEnabled(false)）。ビジビリティバッファを使うときだけ有効にする。
     */
    class SkinningComputePass final : public IViewPass, public IRenderGraphPass
    {
    public:
        SkinningComputePass();
        ~SkinningComputePass() override;

        const char* GetName() const override { return "SkinningComputePass"; }

        bool Initialize(ViewRenderContext& context) override;
        void Shutdown() override;
        void Setup(ViewRenderContext& context) override;
        void Execute(ViewRenderContext& context) override;

        void Declare(RenderGraphBuilder& builder) override;
        void Execute(RenderGraphResources& resources, ViewRenderContext& context) override;

        /**
         * @brief 出力バッファに詰める頂点の合計の上限（既定は SKINNING_MAX_OUTPUT_VERTICES。小さくして溢れた動きを試せる）
         *
         * 同じコンポーネントの描画は頂点の範囲を共有し、上限はコンポーネントごとに判定する。
         * 指定値は SKINNING_MAX_OUTPUT_VERTICES 以下に抑える。
         */
        void SetMaxOutputVertices(uint32_t maxOutputVertices);

        /**
         * @brief 最後の Declare が、頂点の合計か束縛の大きさの上限のために計算スキニングから外したコンポーネントの数
         *
         * 同じコンポーネントに複数の描画があっても 1 回数える。外したコンポーネントの描画は GetInstances() にも入らない。
         * 毎回の Declare で数え直す
         * （累計ではない）。統計へ渡る数ではない（1 つの SceneView が複数のビューポートを描くときは最後の Declare の数だけに
         * なる）。統計は GetDroppedInstanceCountForFrame の合算を RenderingCoordinator が
         * RenderingStats::SkinningComputeDroppedInstances へ設定する。ログはパスの寿命で初めて外したときに 1 回だけ出す。
         */
        uint32_t GetDroppedInstanceCount() const { return m_DroppedInstanceCount; }

        /**
         * @brief フレームの通し番号 frameSerial の Declare で外したコンポーネントの数の合計
         *
         * 各 Declare は同じコンポーネントの複数の描画を 1 回数える。1 つの SceneView が複数のビューポートを描くとき
         * Declare はビューポートごとに呼ばれるので、同じ通し番号の数は足し合わせる。
         * 通し番号が違う（このフレームに Declare が呼ばれなかった。ビューが無効・描ける大きさが無い・描画の失敗）ときは 0 を返し、
         * 古い数を足し続けない。
         */
        uint32_t GetDroppedInstanceCountForFrame(uint64_t frameSerial) const
        {
            return m_FrameDroppedSerial == frameSerial ? m_FrameDroppedInstanceCount : 0;
        }

        /**
         * @brief Declare が外した数をフレームの通し番号へ足す（別の通し番号なら数え直す）
         *
         * 本番の呼び出しは Declare だけ。public なのは、描画の装置（Vulkan）を持たない検査が Declare を通さずに
         * 通し番号ごとの状態を作るため（Declare から呼ばれる配線は RenderGraphCompileTest が確かめる）。
         */
        void AccumulateFrameDroppedInstances(uint64_t frameSerial, uint32_t count);

        /** @brief 最後の Execute で変形を記録した描画（同じコンポーネントの描画は頂点の範囲を共有する） */
        const Container::VariableArray<SkinningComputeInstance>& GetInstances() const { return m_Instances; }
        /** @brief 部位表と同じ添字の GBuffer の LOD。取得した範囲は次の Declare まで参照できる */
        Container::Span<const uint8_t> GetShadowPartLods(const SkinningComputeInstance& instance) const;
        /** @brief 計算スキニングのパイプラインが作れているか（false のとき Declare は何も宣言せず、スキニングの頂点は作られない） */
        bool IsComputeReady() const { return m_Compute.IsReady(); }
        /**
         * @brief 解決が使えるかの問い合わせ先（同じ View の VisibilityResolvePass。null なら問い合わせない）
         *
         * 渡すと、解決が使えず予備の GBuffer の描画へ戻るフレームは Declare が何も宣言しない。予備の GBuffer の描画は頂点シェーダーで
         * スキニングし、この結果の頂点を誰も読まないので、変形の dispatch とパレットのアップロードを省く。
         * （解決の「使えるか」の判定は IsComputeReady() だけを見るので、Declare の結果に依らず循環しない）
         */
        void SetResolvePass(const VisibilityResolvePass* pass) { m_ResolvePass = pass; }
        const VisibilityResolvePass* GetResolvePass() const { return m_ResolvePass; }
        /**
         * @brief 変形した頂点を影の描画（VSM）が読むか
         *
         * true のとき、(1) 解決が使えず予備の GBuffer の描画へ戻るフレームも、影を落とす描画だけを変形する（影の描画が読む）、
         * (2) 変形の対象を不透明の一覧だけでなく、影の描画（CSM）と同じ全描画の一覧から選ぶ（半透明の一覧のスキニングも影を落とす）。
         * false（既定）なら、解決が使えないフレームは何も宣言せず、対象は不透明の一覧のスキニングだけ。
         */
        void SetShadowCasterOutput(bool bEnabled) { m_bShadowCasterOutput = bEnabled; }
        bool IsShadowCasterOutput() const { return m_bShadowCasterOutput; }
        RGResourceHandle GetCurrentVerticesHandle() const { return m_CurrentHandle.ToResourceHandle(); }
        RGResourceHandle GetPreviousVerticesHandle() const { return m_PreviousHandle.ToResourceHandle(); }

    private:
        void RecordInstances(ViewRenderContext& context,
                             const RHI::BufferPtr& currentVertices,
                             const RHI::BufferPtr& previousVertices,
                             const RHI::BufferPtr& extraVertices);
        SkinningCompute m_Compute;
        const VisibilityResolvePass* m_ResolvePass = nullptr;
        bool m_bShadowCasterOutput = false;
        uint32_t m_MaxOutputVertices = SKINNING_MAX_OUTPUT_VERTICES;
        uint32_t m_DroppedInstanceCount = 0;
        uint64_t m_FrameDroppedSerial = 0;
        uint32_t m_FrameDroppedInstanceCount = 0;
        bool m_bLoggedDrop = false;
        RGBufferHandle m_CurrentHandle;
        RGBufferHandle m_PreviousHandle;
        RGBufferHandle m_ExtraHandle;
        Container::VariableArray<SkinningComputePlanDraw> m_PlanDraws;
        SkinningComputePlan m_Plan;
        Container::VariableArray<SkinningComputeInstance> m_Instances;
        Container::VariableArray<uint8_t> m_ShadowPartLods;
        Container::VariableArray<SkinnedPartDraw> m_DeclareParts;
        Container::VariableArray<uint8_t> m_DeclarePartLods;
        Container::VariableArray<uint8_t> m_DeclarePartVisible;
    };

} // namespace NorvesLib::Core::Rendering
