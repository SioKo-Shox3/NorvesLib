#pragma once

#include "IViewPass.h"
#include "Rendering/RenderGraph/IRenderGraphPass.h"
#include "RHI/IDescriptorSet.h"
#include "RHI/RHITypes.h"
#include "Container/Containers.h"
#include "Container/PointerTypes.h"
#include "Rendering/FrameCaptureTypes.h"
#include <cstdint>

using namespace NorvesLib::Core::Container;

namespace NorvesLib::Core::Rendering
{
    class BloomPass;
    struct CameraProxy;

    /**
     * @brief トーンマッピングアルゴリズムの選択
     */
    enum class ToneMappingOperator : uint8_t
    {
        /** Reinhard トーンマッピング */
        Reinhard,

        /** ACES Filmic トーンマッピング（映画品質） */
        ACES,

        /** Uncharted2 トーンマッピング */
        Uncharted2,

        /** 露出ベースの単純なクランプ */
        Exposure,

        /**
         * ACES 2.0 の 3D LUT。表示に合わせて SDR と HDR を切り替える。
         *
         * 表示変換そのものなので、既定のカラーグレーディングは掛けない。
         */
        Aces20Lut,

        /**
         * 中間調まで線形で、明部だけを Khronos PBR Neutral と同じ式で色相を保って1へ圧縮する
         *
         * 参照実装の足元（暗部を2次で縮める差し引き）は使わず、最大の成分が 0.8 未満の色は入力の比のまま返す
         * ので、ACES Filmic のように影の中を縮めない。カメラの CameraToneMapCurve::NeutralLinear でも選べる。
         */
        NeutralLinear,

        /** ACES 2.0 HDR 1000 nit Rec.2020 の 3D LUT。SDR 表示では SDR の LUT を使う。 */
        Aces20HdrLut = 6
    };

    /**
     * @brief ACES 2.0 SDR LUT の既定のアセットパス（`Assets/` 相対）
     */
    inline constexpr const char* Aces20SdrLutAssetPath = "ColorManagement/Aces20SdrRec709.lut3d";

    inline constexpr const char* Aces20HdrLutAssetPath = "ColorManagement/Aces20HdrRec2020Peak1000.lut3d";

    /**
     * @brief トーンマッピングパス設定
     */
    struct ToneMappingSettings
    {
        /** @brief 使用するトーンマッピングアルゴリズム */
        ToneMappingOperator Operator = ToneMappingOperator::ACES;

        // ========================================
        // Vignette（周辺減光）
        // ========================================

        /** @brief ビネット強度（0=無効、0.3=微妙、0.6=強め） */
        float VignetteIntensity = 0.3f;

        /** @brief ビネット内側半径 */
        float VignetteRadius = 0.8f;

        /** @brief ビネットのフォールオフ柔らかさ */
        float VignetteSoftness = 0.5f;

        // ========================================
        // Color Grading
        // ========================================

        /** @brief カラーフィルター（RGB） */
        float ColorFilter[3] = {1.0f, 1.0f, 1.0f};

        /** @brief カラーフィルター強度 */
        float ColorFilterIntensity = 1.0f;

        /** @brief コントラスト（1.0=デフォルト） */
        float Contrast = 1.05f;

        /** @brief 彩度（1.0=デフォルト） */
        float Saturation = 1.1f;

        /** @brief 明度オフセット */
        float Brightness = 0.0f;

        /** @brief 色温度シフト（-1〜+1、0=ニュートラル） */
        float Temperature = 0.0f;

        /** @brief フィルムグレインの強さ（sRGBの符号化値での標準偏差。0でオフ） */
        float FilmGrainStrength = 0.0f;

        /** @brief フィルムグレインの模様のseed（フレーム番号と合わせてフレームごとの模様を決める） */
        uint32_t FilmGrainSeed = 0u;

        /**
         * @brief HDR LUT の出力上限（nit）。0 なら表示のピークを使う。
         * 出力は常に表示のピークと 1000 nit のうち低い方を超えないようにする。
         */
        float OutputPeakNits = 0.0f;

        /**
         * @brief HDR LUT の前で 3D 映像の露出を決める基準白（nit）。0 なら表示の設定に従う。
         * UI の白と出力の 1.0 には常に表示の基準白を使う。
         */
        float PaperWhiteNits = 0.0f;
    };

    /**
     * @brief トーンマッピングパス（ポストプロセス）
     *
     * HDRシーンカラーをdisplay-linear Rec.709へ変換します。
     * PostProcessStackに追加して使用するポストプロセスパスです。
     *
     * 標準経路では RenderGraph named resource から入力を読み取り、
     * "ToneMappedColor" graph output として後段へ渡します。
     * SharedResourceRegistry は legacy/fallback bridge の互換経路でのみ使用します。
     *
     * 入力:
     * - "SceneColor" : HDRライティング結果 (R16G16B16A16_FLOAT)
     *
     * 出力:
     * - "ToneMappedColor" : display-linear変換後のカラー (R16G16B16A16_FLOAT)
     *
     * サポートするトーンマッピングアルゴリズム:
     * - Reinhard: シンプルで高速
     * - ACES Filmic: 映画品質、最もバランスが良い（デフォルト）
     * - Uncharted2: ゲームで広く使用
     * - Exposure: 露出ベースの単純なクランプ
     * - Aces20Lut・Aces20HdrLut: 表示に合わせて選ぶ ACES 2.0 の 3D LUT
     * - NeutralLinear: 中間調まで線形（Khronos PBR Neutral の明部の圧縮）
     *
     * カメラが見た目の3D LUT（CameraProxy::LookLut）を指定していれば、グレーディングの後・ビネットの前に掛ける
     * （ACES 2.0 の両演算子には掛けない）。
     * CameraProxy::PostProcess.bValid が真のときは、プロファイルの値で見た目を決める。
     * 全演算子でトーンマップ前に Grade を掛け、変換後に Look の LUT A・B を混ぜる。
     * ビネット、グレイン、ディザ、色覚補正の順に掛け、HDR の LUT では最後に表示のピークに合わせる。
     */
    class ToneMappingPass : public IViewPass, public IRenderGraphPass
    {
    public:
        /**
         * @brief コンストラクタ
         * @param settings トーンマッピング設定
         */
        explicit ToneMappingPass(const ToneMappingSettings& settings = ToneMappingSettings{});

        /**
         * @brief デストラクタ
         */
        ~ToneMappingPass() override;

        // ========================================
        // IViewPass実装
        // ========================================

        const char* GetName() const override { return "ToneMappingPass"; }

        bool Initialize(ViewRenderContext& context) override;
        void Shutdown() override;
        bool SupportsShaderReload() const override { return true; }
        void OnShadersReloaded(const ShaderReloadSet &shaders) override;
        void Setup(ViewRenderContext& context) override;
        void Execute(ViewRenderContext& context) override;

        void Declare(RenderGraphBuilder &builder) override;
        void Execute(RenderGraphResources& resources, ViewRenderContext& context) override;
        // 監査済み: Execute は全画面のパスを積むだけで自分でバリアを張らず、出力は render pass の finalState
        // （宣言の最終の状態 ShaderResource）へ移る。準備が整ったフレームだけ、計画した区間で Parallel に記録する。
        bool DeclaresAllLayoutChanges() const override;
        RGRecordPolicy GetRecordPolicy() const override;
        // 区間ごとの記録の前に、render pass・framebuffer・パイプラインの作り直しと 3D LUT の作成・転送を直列で済ませる。
        void PrepareParallelRecord(RenderGraphResources& resources, ViewRenderContext& context) override;

        // ========================================
        // パラメータ調整
        // ========================================

        /**
         * @brief Legacy bridge fallback 用の入力パス参照を設定
         *
         * RenderGraph named resource が主経路です。未移行 bridge / fallback でのみ使用します。
         */
        void SetInputPass(const BloomPass* inputPass) { m_InputPass = inputPass; }
        RGResourceHandle GetToneMappedColorHandle() const { return m_OutputHandle; }

        /**
         * @brief トーンマッピングアルゴリズムを変更
         * @param op 新しいアルゴリズム
         */
        void SetOperator(ToneMappingOperator op) { m_Settings.Operator = op; }

        /**
         * @brief フィルムグレインを設定（出力変換の後、display空間で足す）
         * @param strength sRGBの符号化値での標準偏差（0でオフ）
         * @param seed 模様のseed
         */
        void SetFilmGrain(float strength, uint32_t seed)
        {
            m_Settings.FilmGrainStrength = strength;
            m_Settings.FilmGrainSeed = seed;
        }

        /**
         * @brief 現在の設定を取得
         * @return トーンマッピング設定の参照
         */
        const ToneMappingSettings& GetSettings() const { return m_Settings; }

        /**
         * @brief 入力をシーンの色の代わりに表示変換の照合の色の階段にする（開発ビルドの撮影の検査だけ）
         *
         * 出力を横 kDisplayRampColumns × 縦 kDisplayRampRows の区画に分け、列 i の明るさを 2^(i − 8)、行を
         * R・G・B・C・M・Y・灰（各成分は 0 か明るさ）にした RGBA16F の画像を出力の大きさで作って結ぶ
         * （値は半精度で正確に表せる。Scripts/Terrain/DisplayTransform.py の display_ramp と同じ並び）。
         * トーンマップ以降（グレーディング・ビネット・sRGB の出力）はシーンの色のときと同じ経路を通る。
         * Release では何もしない。最初の FramePacket が RenderThread へ渡る前にだけ呼ぶ。
         */
        void SetDisplayRampInput(bool bEnabled);
        static constexpr uint32_t kDisplayRampColumns = 12;
        static constexpr uint32_t kDisplayRampRows = 7;

        /**
         * @brief 直近の記録で使った値（撮影の HDR の表示変換の記録。Declare ごとに消す）
         *
         * RenderGraph の実行が終わった後に、同じスレッドから読む。
         */
        const FrameCaptureDisplayInfo::ToneMapRecord& GetLastCaptureRecord() const { return m_LastCaptureRecord; }

    private:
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
            AttachmentSignature Output;
            bool bValid = false;
        };

        bool AttachmentSignatureEquals(const AttachmentSignature& lhs,
                                       const AttachmentSignature& rhs) const;
        bool RenderPassSignatureEquals(const RenderPassSignature& lhs,
                                       const RenderPassSignature& rhs) const;
        RenderPassSignature CreateToneMappingRenderPassSignature(uint32_t width,
                                                                 uint32_t height,
                                                                 const RHI::TexturePtr& outputTexture,
                                                                 bool bUseRenderGraphInitialState) const;
        void ReloadPendingShaders(const ViewRenderContext &context);
        bool PrepareResources(uint32_t width,
                              uint32_t height,
                              const RHI::TexturePtr& outputTexture,
                              bool bUseRenderGraphInitialState);
        // bLutsPrepared が true のときは PrepareParallelRecord が用意した LUT を使い、作成・転送をしない
        void ExecuteWithInput(ViewRenderContext& context,
                              const RHI::TexturePtr& sceneColorPtr,
                              bool bRegisterLegacyBridge,
                              bool bLutsPrepared);
        bool EnqueueEmptyNativePass(ViewRenderContext& context) const;

        /**
         * @brief binding 2 に結ぶ3D LUTを用意する
         *
         * LUT演算子のときはアセットのLUTを一度だけ読み込み、それ以外は 1×1×1 の代替を結ぶ。
         * HDR の LUT を読めなければ SDR の LUT を使い、SDR の LUT も読めなければ ACES Filmic を使う。
         * @return シェーダへ渡す演算子の番号
         */
        uint32_t PrepareColorLut(const CameraProxy* camera, bool bHdr);
        RHI::TexturePtr LoadAces20Lut(bool bHdr);
        float ComputeHdrLutExposure(float paperWhiteNits) const;

        struct LookLutSlot
        {
            RHI::TexturePtr Texture;
            Container::String Path;
            bool bLoadFailed = false;
        };

        /**
         * @brief binding 3 または 4 に結ぶ見た目の3D LUTを用意する
         *
         * カメラが指定したパスのLUTを読み込み、同じパスの間は使い回す。読み込みに失敗したパスは
         * パスが変わるまで読み直さない。
         * @return 掛けるLUT。掛けない（指定なし・読み込み失敗）ときは nullptr
         */
        RHI::TexturePtr PrepareLookLut(LookLutSlot& slot, const char* assetPath);
        RHI::TexturePtr LoadLookLut(const char* assetPath) const;
        // 色の階段の入力（SetDisplayRampInput）を出力の大きさで用意する。作成・転送は直列の段でだけ呼ぶ
        void PrepareDisplayRamp();

        // 設定
        ToneMappingSettings m_Settings;

        // 出力テクスチャ（Device::CreateTextureで作成、自己所有）
        RHI::TexturePtr m_OutputTexture;
        RGResourceHandle m_OutputHandle;
        RGResourceHandle m_InputSceneColorHandle;

        // パイプラインリソース
        bool m_bShaderReloadPending = false;
        RHI::RenderPassPtr m_ToneMappingRenderPass;
        RHI::FramebufferPtr m_ToneMappingFramebuffer;
        RHI::PipelinePtr m_ToneMappingPipeline;
        RHI::ShaderPtr m_ToneMappingVertexShader;
        RHI::ShaderPtr m_ToneMappingFragmentShader;
        RHI::SamplerPtr m_SceneColorSampler;
        // 共有の記述子セットのレイアウト（定数と記述子セットは Execute ごとにフレームの持ち主から借りる）
        RHI::DescriptorSetLayoutPtr m_ToneMappingDescriptorSetLayout;
        // 持ち主の無い文脈（RenderingCoordinator を通さない検査）で作った使い回さない定数と記述子セット。
        // 提出の完了を知る手段が無いので、パスを手放すまで持つ
        Container::VariableArray<RHI::BufferPtr> m_UnownedBuffers;
        Container::VariableArray<RHI::DescriptorSetPtr> m_UnownedDescriptorSets;

        // 表示変換の3D LUT（binding 2）。LUT演算子以外では 1×1×1 の代替を結ぶ
        RHI::TexturePtr m_ColorLutTexture;
        RHI::TexturePtr m_HdrColorLutTexture;
        static constexpr uint32_t HdrLutSize = 65u;
        float m_HdrGrayNits[HdrLutSize] = {};
        RHI::TexturePtr m_ColorLutFallbackTexture;
        RHI::SamplerPtr m_ColorLutSampler;
        bool m_bColorLutLoadFailed = false;
        bool m_bHdrColorLutLoadFailed = false;

        // 見た目の3D LUT（binding 3・4）。掛けない側には 1×1×1 の代替を結ぶ
        LookLutSlot m_LookLutA;
        LookLutSlot m_LookLutB;

        // PrepareParallelRecord が直列で用意した、そのフレームの演算子と見た目の LUT（次の Execute が 1 回だけ使う）
        uint32_t m_PreparedOperatorType = 0;
        RHI::TexturePtr m_PreparedLookLut;
        RHI::TexturePtr m_PreparedLookLutB;
        bool m_bLutsPreparedForRecord = false;

        // 表示変換の照合の色の階段（SetDisplayRampInput）。出力の大きさが変わったら作り直す
        bool m_bDisplayRampInput = false;
        RHI::TexturePtr m_DisplayRampTexture;
        uint32_t m_DisplayRampWidth = 0;
        uint32_t m_DisplayRampHeight = 0;

        // 直近の記録で使った値（撮影の HDR の表示変換の記録）
        FrameCaptureDisplayInfo::ToneMapRecord m_LastCaptureRecord;

        // デバイス参照
        RHI::IDevice *m_Device = nullptr;
        const BloomPass* m_InputPass = nullptr;

        // 現在のサイズ
        uint32_t m_CurrentWidth = 0;
        uint32_t m_CurrentHeight = 0;
        bool m_bLegacyInputFallbackActive = false;
        bool m_bRenderPassUsesRenderGraphInitialState = false;
        RHI::ITexture* m_FramebufferOutputTexture = nullptr;
        RenderPassSignature m_RenderPassSignature;
    };

} // namespace NorvesLib::Core::Rendering
