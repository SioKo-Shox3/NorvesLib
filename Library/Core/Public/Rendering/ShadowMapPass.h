#pragma once

#include "IViewPass.h"
#include "SceneRenderer.h"
#include "DynamicUniformAllocator.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"
#include "Rendering/ShadowMethod.h"
#include "Rendering/VirtualShadowMapClipmap.h"
#include "RHI/RHITypes.h"
#include "Container/Containers.h"
#include "Container/PointerTypes.h"
#include <cstdint>

using namespace NorvesLib::Core::Container;

namespace NorvesLib::Core::Rendering
{
    class SceneView;
    class VirtualShadowMapPass;
    struct SkinnedRenderPathContractTestAccess;
    /** @brief CSM・点光源のキューブへ描く MegaGeometry の投影物の、席ごとの写し（ShadowMapPass.cpp が定義する） */
    struct ShadowMapMegaCasterCache;
    struct ShadowMapFramePlan;

    /**
     * @brief シャドウマップパス設定
     */
    struct ShadowMapPassSettings
    {
        /** @brief シャドウマップ解像度（正方形） */
        uint32_t Resolution = 2048;

        /** @brief 深度フォーマット */
        RHI::Format DepthFormat = RHI::Format::D32_FLOAT;

        /** @brief 正射影の半サイズ */
        float OrthoSize = 20.0f;

        /** @brief ライトカメラのニアプレーン */
        float NearPlane = 0.1f;

        /** @brief ライトカメラのファープレーン */
        float FarPlane = 50.0f;

        /**
         * @brief 方向光の影を受ける最大のビュー深度（m）
         *
         * CSMの4カスケードはカメラのnearからこの距離（カメラのfarの方が近ければfar）までを
         * 分割する。これより遠い面は影を受けず、最後のカスケードの奥の端で影を薄めて消す。
         * シーンが RenderWorld::SetSunShadowParameters の MaxDistance（または SetSunShadowMaxDistance）で指定した
         * フレームは、その値が優先する（VSM も同じ値）。0 はこの設定のまま。SplitLambda は CSM の分割へ別途反映する。
         */
        float MaxShadowDistance = 80.0f;

        /** @brief 点光源のキューブシャドウの1面の解像度（正方形） */
        uint32_t PointShadowResolution = 512;
    };

    /**
     * @brief シャドウマップパス（深度描画 - ライト視点）
     *
     * ディレクショナルライトの視点からシーンの深度のみを描画し、
     * シャドウマップテクスチャとして出力します。CSMの4カスケードへは影を落とす描画コマンドと、
     * 影を落とすMegaGeometry（LOD0。カスケードの影の地図にかかる物だけ）を描きます。
     *
     * GBufferPassの前に実行され、標準経路では RenderGraph named resource として公開した
     * シャドウマップをLightingPassが参照して影を計算します。
     * SharedResourceRegistry は legacy/fallback bridge の互換経路でのみ使用します。
     *
     * legacy bridge出力:
     * - "ShadowMap" : 4層の深度配列テクスチャ (D32_FLOAT)
     *
     * 影を落とす点光源（FramePacket::PointShadowsで選ばれた最大4灯）があるフレームだけ、
     * 各灯の6面へ光源からの線形距離（範囲で割った0〜1）を描いたキューブ配列の深度テクスチャを
     * RenderGraph named resource "PointShadowCubeMap" として公開する。点光源が無いフレームは
     * キューブへ何も描かず、公開もしない。
     */
    class ShadowMapPass : public IViewPass, public IRenderGraphPass
    {
    public:
        /**
         * @brief コンストラクタ
         * @param settings シャドウマップパス設定
         */
        explicit ShadowMapPass(const ShadowMapPassSettings &settings = ShadowMapPassSettings{});

        /**
         * @brief デストラクタ
         */
        ~ShadowMapPass() override;

        // ========================================
        // IViewPass実装
        // ========================================

        const char *GetName() const override { return "ShadowMapPass"; }

        bool Initialize(ViewRenderContext &context) override;
        void Shutdown() override;
        void Setup(ViewRenderContext &context) override;
        void Execute(ViewRenderContext &context) override;
        void Declare(RenderGraphBuilder &builder) override;
        void Execute(RenderGraphResources &resources, ViewRenderContext &context) override;
        bool DeclaresAllLayoutChanges() const override;
        RGRecordPolicy GetRecordPolicy() const override;
        void PrepareParallelRecord(RenderGraphResources &resources, ViewRenderContext &context) override;

        // ========================================
        // SceneView連携
        // ========================================

        /**
         * @brief 描画対象のSceneViewを設定します
         * @param sceneView SceneView
         */
        void SetSceneView(SceneView *sceneView) { m_SceneView = sceneView; }

        /**
         * @brief SceneRendererを設定します
         * @param renderer SceneRenderer
         */
        void SetSceneRenderer(SceneRenderer *renderer) { m_SceneRenderer = renderer; }

        /**
         * @brief legacy/fallback bridge としてSharedResourceRegistryへ登録するか
         *
         * 既定は互換のためtrue。production deferred pipelineでは RenderGraph named resource
         * を主経路にするためfalseにします。
         */
        void SetRegisterLegacyBridge(bool bRegister)
        {
            m_bRegisterLegacyBridge = bRegister;
        }

        // ========================================
        // シャドウマップアクセス
        // ========================================

        /**
         * @brief 方向光の影を受ける最大のビュー深度（m）を設定します
         * @param distance 0より大きい有限値。それ以外はCSMを無効にする
         */
        void SetMaxShadowDistance(float distance) { m_Settings.MaxShadowDistance = distance; }
        float GetMaxShadowDistance() const { return m_Settings.MaxShadowDistance; }

        /**
         * @brief CSM の各層の一辺を 256～8192 ピクセルの範囲に収めて設定します。
         * @note GameThread と描画スレッドが止まっているフレームの境目に呼びます。
         */
        void SetResolution(uint32_t resolution);

        /** @brief CSM の各層に設定した一辺のピクセル数を返します。 */
        uint32_t GetResolution() const { return m_Settings.Resolution; }

        /// 指定した解像度で CSM の深度配列と各層のフレームバッファを再利用できるかを返します。
        /// 品質を切り替えるときは、フレームの境目で描画スレッドと GPU の完了を待ってから呼びます。
        bool HasShadowMapTargetsFor(uint32_t resolution) const;

        /**
         * @brief 点光源の影のキューブの各面の一辺を 64～4096 ピクセルの範囲に収めて設定します。
         * @note GameThread と描画スレッドが止まっているフレームの境目に呼びます。
         */
        void SetPointShadowResolution(uint32_t resolution);

        /** @brief 点光源の影のキューブの各面に設定した一辺のピクセル数を返します。 */
        uint32_t GetPointShadowResolution() const { return m_Settings.PointShadowResolution; }

        /// 指定した解像度のキューブ配列と各面のフレームバッファに加え、不透明用とスキニング用のパイプラインがあるかを返します。
        /// 品質を切り替えるときは、フレームの境目で描画スレッドと GPU の完了を待ってから呼びます。
        bool HasPointShadowResourcesFor(uint32_t resolution) const;

        /**
         * @brief 太陽の影の到達距離の上限（m）を設定します。
         * シーンが距離を指定したときはその距離に、指定しないときはパスの既定の距離（SetMaxShadowDistance）に掛けます。
         * CSM と VSM の両方に同じ距離を使います。
         * @param limit 0 以下または非有限なら上限を解除します。
         * @note GameThread と描画スレッドが止まっているフレームの境目に呼びます。
         */
        void SetMaxDistanceLimit(float limit);

        /** @brief 太陽の影の到達距離の上限（m）を返します。0 は上限なしです。 */
        float GetMaxDistanceLimit() const { return m_MaxDistanceLimit; }

        /** @brief 太陽の影の方式。Vsm のとき、CSM の行列と同じ場所で太陽のクリップマップを毎フレーム作って公開する（描画は CSM のまま） */
        void SetShadowMethod(ShadowMethod method) { m_ShadowMethod = method; }
        ShadowMethod GetShadowMethod() const { return m_ShadowMethod; }

        /**
         * @brief 太陽の影を物理ページ（VSM）で描くパス（外部所有。nullptr なら CSM に MegaGeometry を常に描く）
         *
         * 太陽の影を VSM が受け持つ間（パスが有効で、半透明・ボリュームのフォグ・検証表示・影の測定のように CSM を読む物が無いとき）は、
         * CSM へ MegaGeometry を描かない。MegaGeometry のインスタンス数 × 根の段の三角形数 × カスケード数の描画を省くため。
         */
        void SetSunVsmPass(const VirtualShadowMapPass* pass) { m_pSunVsmPass = pass; }

        RHI::ITexture* GetShadowMapTexture() const { return m_ShadowMapTexture.get(); }
        RGResourceHandle GetShadowMapHandle() const { return m_ShadowMapHandle; }
        RHI::ITexture* GetPointShadowCubeTexture() const { return m_PointShadowCubeTexture.get(); }
        RGResourceHandle GetPointShadowCubeHandle() const { return m_PointShadowCubeHandle; }

    private:
        friend struct SkinnedRenderPathContractTestAccess;

        bool TryPrepareSkinnedCommand(ViewRenderContext& context,
                                      const DrawCommand& source,
                                      DrawCommand& outCommand) const;

        /** @brief 初期化時と解像度の変更後に CSM の深度配列と各層のフレームバッファを作ります。 */
        bool EnsureShadowMapTargets();

        /** @brief 点光源の影のキューブ配列と各面のフレームバッファが指定の解像度でそろっているかを返します。 */
        bool HasPointShadowTargetsFor(uint32_t resolution) const;

        /** @brief 解像度を変えても使い回せる不透明とスキニング用のパイプラインが両方あるかを返します。 */
        bool HasPointShadowPipelines() const;

        /** @brief 点光源の影が必要なときにキューブ配列と各面のフレームバッファを用意します。 */
        bool EnsurePointShadowResources(const ViewRenderContext& context);

        /** @brief 点光源のマスク用資源だけを解放します */
        void ReleasePointShadowAlphaClipResources();

        /** @brief 選ばれた点光源ごとにキューブの6面を描きます */
        void ExecutePointShadows(ViewRenderContext& context);

        /** @brief 影を描く資源（render pass・framebuffer・パイプライン）が揃っているか */
        bool AreShadowResourcesReady() const;

        /**
         * @brief カスケードの行列と、照明・VSM が読む影の公開（PhysicalLighting）を作ります
         *
         * 並列の記録では準備段（RenderThread）で写す前の context へ公開し、Execute は作った行列で描く。
         * 1 本の記録では Execute の中で呼ぶ。
         */
        void PlanShadowFrame(ViewRenderContext& context);

        // 設定
        ShadowMapPassSettings m_Settings;
        float m_MaxDistanceLimit = 0.0f;

        // SceneView参照（外部所有）
        SceneView *m_SceneView = nullptr;
        SceneRenderer *m_SceneRenderer = nullptr;

        // シャドウマップ深度テクスチャ
        RHI::TexturePtr m_ShadowMapTexture;
        RHI::SamplerPtr m_ShadowSampler;
        RGResourceHandle m_ShadowMapHandle;

        // レンダーパス・フレームバッファ
        RHI::RenderPassPtr m_ShadowRenderPass;
        Container::VariableArray<RHI::FramebufferPtr> m_ShadowFramebuffers;
        bool m_bShadowMapTargetsFailed = false;

        RHI::PipelinePtr m_SkinnedShadowPipeline;
        // パイプライン・シェーダー
        RHI::ShaderPtr m_SkinnedShadowVertexShader;
        RHI::PipelinePtr m_ShadowPipeline;
        RHI::ShaderPtr m_ShadowVertexShader;
        RHI::ShaderPtr m_ShadowFragmentShader;
        RHI::PipelinePtr m_ShadowExtraPipeline;
        RHI::PipelinePtr m_SkinnedShadowExtraPipeline;
        RHI::ShaderPtr m_ShadowExtraVertexShader;
        RHI::ShaderPtr m_SkinnedShadowExtraVertexShader;
        RHI::PipelinePtr m_AlphaClipPipeline;
        RHI::PipelinePtr m_SkinnedAlphaClipPipeline;
        RHI::ShaderPtr m_AlphaClipVertexShader;
        RHI::ShaderPtr m_SkinnedAlphaClipVertexShader;
        RHI::ShaderPtr m_AlphaClipFragmentShader;
        RHI::SamplerPtr m_AlphaClipSampler;
        // 太陽の CSM に被覆で切り抜いたインポスターの板を描く。
        RHI::ShaderPtr m_ImpostorShadowVertexShader;
        RHI::ShaderPtr m_ImpostorShadowFragmentShader;
        RHI::PipelinePtr m_ImpostorShadowPipeline;
        DynamicUniformAllocator m_ImpostorShadowUniformAllocator;
        RHI::TexturePtr m_DefaultWhiteTexture;

        // デバイス参照
        RHI::IDevice *m_Device = nullptr;

        bool m_bRegisterLegacyBridge = true;

        ShadowMethod m_ShadowMethod = ShadowMethod::Csm;
        // 太陽の影を受け持つ VSM のパス（外部所有）。SetSunVsmPass を参照
        const VirtualShadowMapPass* m_pSunVsmPass = nullptr;
        // MegaGeometry の投影物の席ごとの写しと範囲の AABB（RenderThread の写しの変わった席だけ直す）
        Container::TUniquePtr<ShadowMapMegaCasterCache> m_MegaCasters;
        // PlanShadowFrame が作ったフレームの行列（次の Execute が 1 回だけ読む）
        Container::TUniquePtr<ShadowMapFramePlan> m_FramePlan;
        // このフレームの描画にスキンの影の描画があるか（共有のパレットの記録を書くので、あるフレームは直列で記録する）
        bool m_bHasSkinnedCasters = false;
        // CSM_MEGA_SKIPPED を出したか（省いた間は 1 回だけ出し、描き戻したら出し直す）
        bool m_bLoggedCsmMegaSkipped = false;
        // CSM_MEGA_FOG_BUDGET で最後に出した、上限で省いた投影物の数（変わったときだけ出す）
        uint32_t m_LoggedCsmFogBudgetDropped = 0;
        // VSM_CLIPMAP / VSM_TEXEL を出したか（起動後に 1 回だけ出す）
        bool m_bLoggedVsmClipmap = false;

        // 最後に記録したCSMの分割の奥（m）。変わったときだけ分割を記録する。
        float m_LoggedCascadeSplitFar = -1.0f;
        // 最後に記録した太陽の影の到達距離（m）。シーンが変えたときだけ記録する。
        float m_LoggedMaxShadowDistance = -1.0f;
        // 最後に記録したカスケードごとのMegaGeometryの描画数と三角形数。変わったときだけ記録する。
        uint32_t m_LoggedCsmMegaDraws[4] = {~0u, ~0u, ~0u, ~0u};
        uint32_t m_LoggedCsmMegaTriangles[4] = {~0u, ~0u, ~0u, ~0u};
        uint32_t m_LoggedCsmMegaOmitted[4] = {~0u, ~0u, ~0u, ~0u};
        // 最後に記録したカスケードごとのMegaGeometryの段（メッシュ名:段/三角形数）。変わったときだけ記録する。
        Container::String m_LoggedCsmMegaLevels;
        // 最後に記録した点光源のキューブの面ごとのMegaGeometryの段。変わったときだけ記録する。
        Container::String m_LoggedPointMegaLevels;

        // PerObject UBOアロケータ
        DynamicUniformAllocator m_UniformAllocator;
        // 記述子の形と定数の確保数を不透明の描画から分ける。
        DynamicUniformAllocator m_AlphaClipUniformAllocator;

        // 点光源のキューブシャドウ（最初に影を落とす点光源が現れたフレームで作る）
        RHI::TexturePtr m_PointShadowCubeTexture;
        RGResourceHandle m_PointShadowCubeHandle;
        Container::VariableArray<RHI::FramebufferPtr> m_PointShadowFramebuffers;
        RHI::ShaderPtr m_PointShadowVertexShader;
        RHI::ShaderPtr m_SkinnedPointShadowVertexShader;
        RHI::ShaderPtr m_PointShadowFragmentShader;
        RHI::PipelinePtr m_PointShadowPipeline;
        RHI::PipelinePtr m_SkinnedPointShadowPipeline;
        // 面ごとのUBO（非スキンの描画は面ごとに1つを共有し、スキンの描画はcomponentごと・面ごとに共有する）
        DynamicUniformAllocator m_PointShadowUniformAllocator;
        RHI::ShaderPtr m_PointShadowAlphaClipVertexShader;
        RHI::ShaderPtr m_SkinnedPointShadowAlphaClipVertexShader;
        RHI::ShaderPtr m_PointShadowAlphaClipFragmentShader;
        RHI::PipelinePtr m_PointShadowAlphaClipPipeline;
        RHI::PipelinePtr m_SkinnedPointShadowAlphaClipPipeline;
        DynamicUniformAllocator m_PointShadowAlphaClipUniformAllocator;
        bool m_bLoggedPointShadowAlphaClipFailure = false;
        bool m_bPointShadowResourcesFailed = false;
        // 最後に記録したキューブシャドウの灯の数。変わったときだけ記録する。
        uint32_t m_LoggedPointShadowLightCount = 0;
    };

} // namespace NorvesLib::Core::Rendering
