#pragma once

#include "IViewPass.h"
#include "SceneRenderer.h"
#include "DynamicUniformAllocator.h"
#include "Rendering/GBufferProgramRegistry.h"
#include "Rendering/RenderTypes.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"
#include "RHI/RHITypes.h"
#include "Container/Containers.h"
#include "Container/PointerTypes.h"
#include <cstdint>

using namespace NorvesLib::Core::Container;

namespace NorvesLib::RHI
{
    struct GraphicsPipelineDesc;
}

namespace NorvesLib::Core::Rendering
{
    /** @brief 第 2 頂点ストリームの入力を追加する。対応しない形式があれば false を返す。 */
    [[nodiscard]] bool AppendMeshVertexExtraInput(RHI::GraphicsPipelineDesc& desc);

    struct SkinnedRenderPathContractTestAccess;
    // 前方宣言
    class SceneView;
    class VisibilityResolvePass;

    /** @brief 頂点を動かす材質は解決で変位が消えるので、残像と同じく重ねて描く。 */
    inline bool RequiresGBufferOverlayDraw(const MaterialResourceData* material, float opacity = 1.0f)
    {
        return RequiresGBufferOverlay(material, opacity) || MaterialHasVertexAnimation(material);
    }

    /** @brief 毛の殻・LOD の遷移・材質に基づき、描画を重ね描きに回すか判定する。 */
    bool IsGBufferOverlayDrawCommand(const DrawCommand& command, const MaterialResourceData* material);

    /**
     * @brief GBufferパス設定
     */
    struct GBufferPassSettings
    {
        /** @brief GBufferの幅（0=スクリーン解像度と一致） */
        uint32_t Width = 0;

        /** @brief GBufferの高さ（0=スクリーン解像度と一致） */
        uint32_t Height = 0;

        /** @brief Albedoバッファのフォーマット */
        RHI::Format AlbedoFormat = RHI::Format::R8G8B8A8_UNORM;

        /** @brief Normalバッファのフォーマット */
        RHI::Format NormalFormat = RHI::Format::R16G16B16A16_FLOAT;

        /** @brief Metallic/Roughness/AOバッファのフォーマット */
        RHI::Format MaterialFormat = RHI::Format::R8G8B8A8_UNORM;

        /** @brief エミッシブバッファのフォーマット（HDR発光色） */
        RHI::Format EmissiveFormat = RHI::Format::R16G16B16A16_FLOAT;

        /** @brief 画面velocityバッファのフォーマット（currentUV - previousUV） */
        RHI::Format VelocityFormat = RHI::Format::R16G16_FLOAT;

        /** @brief Depthバッファのフォーマット */
        RHI::Format DepthFormat = RHI::Format::D32_FLOAT;
    };

    /**
     * @brief GBufferパス（ジオメトリ→GBuffer書き出し）
     *
     * 遅延レンダリングの最初のパス。
     * シーン内のメッシュをMRT（Multiple Render Targets）でGBufferに描画します。
     *
     * 出力GBuffer:
     * - RT0: Albedo (R8G8B8A8_UNORM)
     * - RT1: WorldNormal (R16G16B16A16_FLOAT)
     * - RT2: Metallic/Roughness/AO (R8G8B8A8_UNORM)
     * - RT3: Emissive (R16G16B16A16_FLOAT)
     * - RT4: Velocity (R16G16_FLOAT, currentUV - previousUV)
     * - DS:  Depth (D32_FLOAT)
     *
     * 標準経路では RenderGraph named resource として公開され、後続のLightingPassが参照します。
     * SharedResourceRegistry は legacy/fallback bridge の互換経路でのみ使用します。
     *
     * SharedResource登録名:
     * - "GBuffer_Albedo"
     * - "GBuffer_Normal"
     * - "GBuffer_Material"
     * - "GBuffer_Emissive"
     * - "GBuffer_Velocity"
     * - "GBuffer_Depth"
     */
    class GBufferPass : public IViewPass, public IRenderGraphPass
    {
    public:
        /**
         * @brief コンストラクタ
         * @param settings GBufferパス設定
         */
        explicit GBufferPass(const GBufferPassSettings& settings = GBufferPassSettings{});

        /**
         * @brief デストラクタ
         */
        ~GBufferPass() override;

        // ========================================
        // IViewPass実装
        // ========================================

        const char* GetName() const override { return "GBufferPass"; }

        bool Initialize(ViewRenderContext& context) override;
        void Shutdown() override;
        void Setup(ViewRenderContext& context) override;
        void Execute(ViewRenderContext& context) override;
        bool SupportsShaderReload() const override { return true; }
        void OnShadersReloaded(const ShaderReloadSet& shaders) override;

        // ========================================
        // IRenderGraphPass実装
        // ========================================

        void Declare(RenderGraphBuilder &builder) override;
        void Execute(RenderGraphResources& resources, ViewRenderContext& context) override;
        bool DeclaresAllLayoutChanges() const override;
        RGRecordPolicy GetRecordPolicy() const override;
        void PrepareParallelRecord(RenderGraphResources& resources, ViewRenderContext& context) override;

        // ========================================
        // SceneView連携
        // ========================================

        /**
         * @brief 描画対象のSceneViewを設定します
         * @param sceneView SceneView
         */
        void SetSceneView(SceneView* sceneView) { m_SceneView = sceneView; }

        /**
         * @brief SceneRendererを設定します
         * @param renderer SceneRenderer
         */
        void SetSceneRenderer(SceneRenderer* renderer) { m_SceneRenderer = renderer; }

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

        /**
         * @brief ビジビリティバッファの幾何の解決が GBuffer を書くか（既定は false）
         *
         * true のとき（--visibility-buffer=on）、不透明の描画を GBuffer へ描かず、GBuffer のクリアだけを行う。
         * Albedo・Normal・Velocity は解決のパス（VisibilityResolvePass）が storage image として書くので、Declare がこの 3 枚に
         * 書き込みの使い道（ShaderWrite）を足す。解決が実際に使えないとき（SetVisibilityResolvePass の相手の
         * GetFallbackReason が None 以外。装置の非対応・ID のラスタや解決のパイプラインが無い・計算スキニングのパイプラインが無い）は、true でも従来どおり描く。
         * 相手を渡していないときは、装置の機能（VisibilityResolveGeometry::IsSupported）だけで判定する。
         */
        void SetVisibilityResolveActive(bool bActive)
        {
            m_bVisibilityResolveActive = bActive;
        }
        bool IsVisibilityResolveActive() const { return m_bVisibilityResolveActive; }
        /** @brief 解決が使えるかの問い合わせ先（同じ View の VisibilityResolvePass。null なら装置の機能だけで判定） */
        void SetVisibilityResolvePass(const VisibilityResolvePass* pass) { m_ResolvePass = pass; }
        const VisibilityResolvePass* GetVisibilityResolvePass() const { return m_ResolvePass; }

        /** @brief このフレームの不透明描画に重ね描きの対象となる材質（プログラム・Masked・両面・頂点アニメ）があるか。 */
        bool HasOverlayDraws(const ViewRenderContext& context) const;
        /** @brief 解決が GBuffer を書くため、このパスの描画を止めているか。 */
        bool IsDrawingSkippedForVisibility(const ViewRenderContext& context) const;
        /** @brief 重ね描きのパイプラインと材質テクスチャを RenderThread で準備する。 */
        void PrepareProgramOverlay(const ViewRenderContext& context);
        /** @brief 準備済みの重ね描きの対象となる材質（プログラム・Masked・両面・頂点アニメ）を、指定された Load/Store の描画先へ積む。 */
        void RecordProgramOverlay(ViewRenderContext& context,
                                  const RHI::RenderPassPtr& renderPass,
                                  const RHI::FramebufferPtr& framebuffer);

        // ========================================
        // GBufferアクセス
        // ========================================

        RHI::ITexture* GetAlbedoTexture() const { return m_AlbedoTexture.get(); }
        RHI::ITexture* GetNormalTexture() const { return m_NormalTexture.get(); }
        RHI::ITexture* GetMaterialTexture() const { return m_MaterialTexture.get(); }
        RHI::ITexture* GetEmissiveTexture() const { return m_EmissiveTexture.get(); }
        RHI::ITexture* GetVelocityTexture() const { return m_VelocityTexture.get(); }
        const RHI::TexturePtr& GetVelocityTexturePtr() const { return m_VelocityTexture; }
        const RHI::TexturePtr& GetNormalTexturePtr() const { return m_NormalTexture; }
        const RHI::TexturePtr& GetMaterialTexturePtr() const { return m_MaterialTexture; }
        const RHI::TexturePtr& GetEmissiveTexturePtr() const { return m_EmissiveTexture; }
        RHI::ITexture* GetDepthTexture() const { return m_DepthTexture.get(); }

        RGResourceHandle GetAlbedoHandle() const { return m_AlbedoHandle.ToResourceHandle(); }
        RGResourceHandle GetNormalHandle() const { return m_NormalHandle.ToResourceHandle(); }
        RGResourceHandle GetMaterialHandle() const { return m_MaterialHandle.ToResourceHandle(); }
        RGResourceHandle GetEmissiveHandle() const { return m_EmissiveHandle.ToResourceHandle(); }
        RGResourceHandle GetVelocityHandle() const { return m_VelocityHandle.ToResourceHandle(); }
        RGResourceHandle GetDepthHandle() const { return m_DepthHandle.ToResourceHandle(); }
        friend struct SkinnedRenderPathContractTestAccess;


    private:
        /**
         * @brief GBufferリソースを作成または更新します
         * @param width 幅
         * @param height 高さ
         * @param context 描画コンテキスト
         * @return 成功時true
         */
        bool CreateGBufferResources(uint32_t width, uint32_t height, ViewRenderContext& context);
        uint32_t ResolveGBufferWidth(const ViewRenderContext& context) const;
        uint32_t ResolveGBufferHeight(const ViewRenderContext& context) const;
        bool PrepareGBufferAttachments(uint32_t width,
                                       uint32_t height,
                                       const RHI::TexturePtr& albedo,
                                       const RHI::TexturePtr& normal,
                                       const RHI::TexturePtr& material,
                                       const RHI::TexturePtr& emissive,
                                       const RHI::TexturePtr& velocity,
                                       const RHI::TexturePtr& depth,
                                       bool bUseRenderGraphInitialStates);
        bool EnsureGBufferFramebuffer(uint32_t width,
                                      uint32_t height,
                                      const RHI::TexturePtr& albedo,
                                      const RHI::TexturePtr& normal,
                                      const RHI::TexturePtr& material,
                                      const RHI::TexturePtr& emissive,
                                      const RHI::TexturePtr& velocity,
                                      const RHI::TexturePtr& depth);
        bool AreGBufferResourcesReady() const;
        struct StandardShader;
        static const StandardShader s_StandardShaders[];
        bool LoadStandardShaders(const ViewRenderContext& context);
        void ReloadPendingShaders(const ViewRenderContext& context);
        void RefreshGBufferPrograms();
        bool PrepareProgramShaders(const ViewRenderContext& context, GBufferProgramId id,
                                   const MaterialResourceData* material);
        RHI::PipelinePtr GetGBufferPipeline(const ViewRenderContext& context,
                                            const MaterialResourceData* material,
                                            bool bSkinned, float opacity, bool bLodCrossfade, bool bVertexExtra,
                                            GBufferProgramId programOverride = kStandardGBufferProgramId,
                                            bool* outUsingProgramOverride = nullptr);
        RHI::PipelinePtr CreateGBufferPipeline(const GBufferPipelineKey& key);
        bool TryPrepareSkinnedCommand(ViewRenderContext& context,
                                      const DrawCommand& source,
                                      DrawCommand& outCommand);
        bool IsMaterialDescriptorCacheEnabled();
        RHI::TexturePtr GetOrCreateConstantGrayTexture(float value);
        // 描く不透明の材質が使う 1x1 の灰色テクスチャ（作成と転送を伴う）を、並列の記録の前に作る
        void PrepareConstantMaterialTextures(const ViewRenderContext& context, bool bOverlayOnly = false);
        enum class DrawSelection
        {
            StandardOnly,
            OverlayOnly,
            All
        };
        void ExecuteWithPuddleField(ViewRenderContext& context, const RHI::TexturePtr& puddleField);
        void RecordGBufferDraws(ViewRenderContext& context,
                                const RHI::RenderPassPtr& renderPass,
                                const RHI::FramebufferPtr& framebuffer,
                                DrawSelection selection,
                                const RHI::TexturePtr& puddleField);
        void EnqueueGBufferGeometryPass(ViewRenderContext& context,
                                        const RHI::RenderPassPtr& renderPass,
                                        const RHI::FramebufferPtr& framebuffer,
                                        Container::TSharedPtr<Container::VariableArray<DrawCommand>> drawCommands,
                                        const RHI::Viewport &viewport,
                                        const RHI::ScissorRect &scissor,
                                        MeshResources *meshes) const;
        bool TryEnqueueNativeClearPass(ViewRenderContext& context,
                                       const RHI::Viewport &viewport,
                                       const RHI::ScissorRect &scissor,
                                       MeshResources *meshes) const;

        struct AttachmentSignature
        {
            RGAttachmentKind Kind = RGAttachmentKind::Color;
            RHI::Format Format = RHI::Format::UNKNOWN;
            RHI::AttachmentLoadOp LoadOp = RHI::AttachmentLoadOp::DontCare;
            RHI::AttachmentStoreOp StoreOp = RHI::AttachmentStoreOp::Store;
            RHI::ResourceState InitialState = RHI::ResourceState::Undefined;
            RHI::ResourceState FinalState = RHI::ResourceState::Undefined;
            RHI::ITexture* Target = nullptr;
            uint32_t Width = 0;
            uint32_t Height = 0;
            bool bDepthReadOnly = false;
        };

        struct RenderPassSignature
        {
            AttachmentSignature Albedo;
            AttachmentSignature Normal;
            AttachmentSignature Material;
            AttachmentSignature Emissive;
            AttachmentSignature Velocity;
            AttachmentSignature Depth;
            bool bValid = false;
        };

        bool AttachmentSignatureEquals(const AttachmentSignature& lhs,
                                       const AttachmentSignature& rhs) const;
        bool RenderPassSignatureEquals(const RenderPassSignature& lhs,
                                       const RenderPassSignature& rhs) const;
        bool EnsureGBufferRenderPass(const RenderPassSignature& signature);
        RenderPassSignature CreateGBufferRenderPassSignature(uint32_t width,
                                                             uint32_t height,
                                                             const RHI::TexturePtr& albedo,
                                                             const RHI::TexturePtr& normal,
                                                             const RHI::TexturePtr& material,
                                                             const RHI::TexturePtr& emissive,
                                                             const RHI::TexturePtr& velocity,
                                                             const RHI::TexturePtr& depth,
                                                             bool bUseRenderGraphInitialStates) const;

        // ビジビリティバッファの解決が GBuffer を書く構成で、このパスが描画を止めるか（解決が実際に使えるときだけ。
        // mode は今のビューポートの表示。ワイヤーフレームで ID のラスタが線を描けないときは止めない）
        bool ShouldSkipDraws(const RHI::IDevice* device, DebugViewMode mode) const;

        // 設定
        GBufferPassSettings m_Settings;

        // SceneView参照（外部所有）
        SceneView* m_SceneView = nullptr;
        SceneRenderer* m_SceneRenderer = nullptr;

        // GBufferテクスチャ（Device::CreateTextureで作成、自己所有）
        RHI::TexturePtr m_AlbedoTexture;
        RHI::TexturePtr m_NormalTexture;
        RHI::TexturePtr m_MaterialTexture;
        RHI::TexturePtr m_EmissiveTexture;
        RHI::TexturePtr m_VelocityTexture;
        RHI::TexturePtr m_DepthTexture;

        RGTextureHandle m_AlbedoHandle;
        RGTextureHandle m_NormalHandle;
        RGTextureHandle m_MaterialHandle;
        RGTextureHandle m_EmissiveHandle;
        RGTextureHandle m_VelocityHandle;
        RGTextureHandle m_DepthHandle;
        RGTextureHandle m_PuddleFieldHandle;
        // 同じ描画グラフの重ね描きが使う、このフレームの水たまりの層。
        RHI::TexturePtr m_PuddleFieldTexture;

        // GBuffer用レンダーパス・フレームバッファ
        RHI::RenderPassPtr m_GBufferRenderPass;
        RHI::FramebufferPtr m_GBufferFramebuffer;

        // パイプラインと材質プログラムのシェーダーは描画スレッドで準備する。
        struct ProgramShaders
        {
            Container::String Name;
            RHI::ShaderPtr Vertex;
            RHI::ShaderPtr Fragment;
            RHI::ShaderPtr SkinnedVertex;
            RHI::ShaderPtr ExtraVertex;
            RHI::ShaderPtr SkinnedExtraVertex;
            bool bValid = false;
        };
        GBufferPipelineTable m_Pipelines;
        Container::UnorderedMap<GBufferProgramId, ProgramShaders> m_ProgramShaders;
        Container::UnorderedMap<GBufferProgramId, bool> m_WarnedPrograms;
        const GBufferProgramRegistry* m_ProgramRegistry = nullptr;
        uint64_t m_ProgramRegistryRevision = 0;
        RHI::ShaderPtr m_SkinnedGBufferVertexShader;
        RHI::ShaderPtr m_GBufferVertexShader;
        RHI::ShaderPtr m_GBufferFragmentShader;
        RHI::ShaderPtr m_GBufferAlphaClipFragmentShader;
        RHI::ShaderPtr m_GBufferCrossfadeFragmentShader;
        RHI::ShaderPtr m_GBufferExtraVertexShader;
        RHI::ShaderPtr m_SkinnedGBufferExtraVertexShader;
        RHI::ShaderPtr m_GBufferExtraFragmentShader;
        RHI::ShaderPtr m_GBufferAlphaClipExtraFragmentShader;
        RHI::ShaderPtr m_GBufferCrossfadeExtraFragmentShader;
        // 初期化時に読み込めなかった任意のシェーダーと、差し替え待ちのものを区別する。
        uint32_t m_PendingShaderMask = 0;
        bool m_bPipelinesPrepared = false;
        bool m_bParallelAttachmentsReady = false;
        // 重ね描きの表はグラフの宣言段で準備し、記録中は読むだけにする。
        bool m_bProgramOverlayPrepared = false;

        // デバイス参照
        RHI::IDevice* m_Device = nullptr;

        // 現在のGBufferサイズ
        uint32_t m_CurrentWidth = 0;
        uint32_t m_CurrentHeight = 0;
        bool m_bRegisterLegacyBridge = true;
        bool m_bVisibilityResolveActive = false;
        const VisibilityResolvePass* m_ResolvePass = nullptr;
        bool m_bUsingRenderGraphResources = false;
        bool m_bRenderPassUsesRenderGraphInitialStates = false;
        RHI::ITexture* m_FramebufferAlbedoTexture = nullptr;
        RHI::ITexture* m_FramebufferNormalTexture = nullptr;
        RHI::ITexture* m_FramebufferMaterialTexture = nullptr;
        RHI::ITexture* m_FramebufferEmissiveTexture = nullptr;
        RHI::ITexture* m_FramebufferVelocityTexture = nullptr;
        RHI::ITexture* m_FramebufferDepthTexture = nullptr;
        uint32_t m_FramebufferWidth = 0;
        uint32_t m_FramebufferHeight = 0;
        RenderPassSignature m_RenderPassSignature;

        // PerObject UBOアロケータ
        DynamicUniformAllocator m_UniformAllocator;
        // 同じ記述子配置で、ファーの材質と殻の描画定数を後置した UBO を借りる。
        DynamicUniformAllocator m_FurUniformAllocator;
        // フレームの環境定数を借りられない文脈用。初期化時に一度だけ書く。
        RHI::BufferPtr m_DefaultEnvironmentBuffer;
        RHI::BufferPtr m_DefaultPuddleSurfaceBuffer;
        int8_t m_MaterialDescriptorCacheState = -1;

        // デフォルトテクスチャ・サンプラー（テクスチャ未設定オブジェクト用）
        RHI::TexturePtr m_DefaultWhiteTexture;      // 1x1 白 (255,255,255,255) — アルベド/AOデフォルト
        RHI::TexturePtr m_DefaultFlatNormalTexture; // 1x1 フラット法線 (128,128,255,255) — ノーマルマップデフォルト
        RHI::TexturePtr m_DefaultBlackTexture;      // 1x1 黒 (0,0,0,255) — メタリックデフォルト
        RHI::TexturePtr m_DefaultMidGrayTexture;    // 1x1 中間灰 (128,128,128,255) — ラフネスデフォルト
        RHI::SamplerPtr m_DefaultLinearSampler;
        RHI::SamplerPtr m_PuddleFieldSampler;
        // 材質のスカラー値（金属度・粗さ）を表す 1x1 の灰色テクスチャ。8bit の値ごとに初回だけ作る。
        Container::UnorderedMap<uint32_t, RHI::TexturePtr> m_ConstantGrayTextures;
        // 準備段が灰色テクスチャを作ったフレーム（Execute は作らず、無ければ既定のテクスチャを使う）
        bool m_bConstantTexturesPrepared = false;
        // このフレームの不透明の描画にスキンの描画があるか（共有のパレットの記録を書くので、あるフレームは直列で記録する）
        bool m_bHasSkinnedDraws = false;
    };

} // namespace NorvesLib::Core::Rendering
