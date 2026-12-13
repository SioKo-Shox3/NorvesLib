#pragma once

#include "Container/Containers.h"
#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    // 前方宣言
    struct ViewRenderContext;
    class ShaderReloadSet;

    /**
     * @brief Viewパスインターフェース
     *
     * Viewが所有する描画パスの基底クラス。
     * 各パス（GBuffer, Lighting, PostProcess等）はこれを継承して実装します。
     *
     * パスのライフサイクル:
     * 1. Initialize() - パス固有のRHIリソース作成
     * 2. 毎フレーム: Setup() → Execute()
     *    - Setup(): 一時リソースの取得・レンダーターゲット準備
     *    - Execute(): コマンドリストへの描画コマンド発行
     * 3. Shutdown() - リソース解放
     *
     * 設計意図:
     * - 各パスが独立したリソース宣言と描画ロジックを持つ
     * - View内でパスチェーンとして順次実行される
     * - TransientResourcePoolと連携し、一時リソースの効率的な管理を行う
     */
    class IViewPass
    {
    public:
        /**
         * @brief デストラクタ
         */
        virtual ~IViewPass() = default;

        // ========================================
        // 識別
        // ========================================

        /**
         * @brief パス名を取得
         * @return パスの識別名
         */
        virtual const char *GetName() const = 0;

        // ========================================
        // ライフサイクル
        // ========================================

        /**
         * @brief パスを初期化します
         *
         * パイプライン、シェーダー等の永続リソースを作成します。
         * @param context 描画コンテキスト（デバイス参照用）
         * @return 初期化成功時true
         */
        virtual bool Initialize(ViewRenderContext &context) = 0;

        /**
         * @brief パスの終了処理
         *
         * 永続リソースを解放します。
         */
        virtual void Shutdown() = 0;

        // ========================================
        // フレーム実行
        // ========================================

        /**
         * @brief パスのセットアップ（リソース準備フェーズ）
         *
         * TransientResourcePoolからレンダーターゲットを取得し、
         * レンダーパス・フレームバッファを準備します。
         * @param context 描画コンテキスト
         */
        virtual void Setup(ViewRenderContext &context) = 0;

        /**
         * @brief パスの実行（描画コマンド発行フェーズ）
         *
         * コマンドリストに対して実際の描画コマンドを発行します。
         * @param context 描画コンテキスト
         */
        virtual void Execute(ViewRenderContext &context) = 0;

        // ========================================
        // FramePacket スロット連動（overlay パス用・任意）
        // ========================================

        /**
         * @brief このパスを載せる書き込み中 FramePacket のスロット index を通知（GameThread）
         *
         * RenderingCoordinator::SetOverlayPassesForNextFrame が、書き込み中パケットへ
         * 本パスを登録する際に「そのパケットが占有する FramePacket プールのスロット
         * index」を渡す。GameThread 上で呼ばれ、当該パケットが Writing 状態である間
         * (=RenderThread が同スロットを読まないことをプールが保証する間)に発火する。
         *
         * overlay パスが FramePacket スロット寿命へ per-slot スナップショットを束ねる
         * ための拡張点。既定 no-op のため scene/post パス等は影響を受けない。
         *
         * @param slotIndex 書き込み中パケットのスロット index（0..FRAME_PACKET_BUFFER_COUNT-1）
         */
        virtual void OnAssignedToPacket(uint32_t /*slotIndex*/)
        {
        }

        // ========================================
        // シェーダーのリロード（任意）
        // ========================================

        /**
         * @brief このパスがシェーダーのリロードに対応しているかを返します。
         *
         * 対応するパスは true を返し、OnShadersReloaded を実装します。
         * 未対応のパスが読み込んだシェーダーが差し替わると、
         * SHADER_RELOAD_RESTART_REQUIRED pass=<名前> のログで再起動を促します。
         */
        virtual bool SupportsShaderReload() const { return false; }

        /**
         * @brief シェーダーの差し替えを RenderThread のフレーム境界で通知します。
         *
         * デバイスがアイドルになった後、そのフレームの記録を始める前に呼ばれます。
         * この時点では並列記録のワーカーは動いていません。
         *
         * @param shaders 再コンパイルに成功し、新しいシェーダーに差し替わったファイル名だけを含みます。
         * LoadShader に渡したのと同じファイル名を shaders.Contains で照合します。
         * コンパイルに失敗したシェーダーは含まれず、従来のパイプラインで描画を続けます。
         *
         * 通知時には、このパスが読み込んだシェーダーのうち、ファイル名が一致したものの
         * ShaderPtr と、それを使うパイプラインだけを手放します。
         * パスの Shutdown は呼びません。RHI 資源を破棄する時期はエンジンが決めます。
         * 通知の中ではシェーダーを取り直したり、パイプラインを作ったりしません。
         * 次の Declare、既存の遅延作成処理、または PrepareReloadedShaders で
         * LoadShader を呼んでシェーダーを取り直し、パイプラインを作り直します。
         */
        virtual void OnShadersReloaded(const ShaderReloadSet & /*shaders*/) {}

        /**
         * @brief ほかのパスが準備状況を調べる前に、シェーダーとパイプラインを作り直します。
         *
         * 開発ビルドでのみ、View が毎フレーム、RenderGraph の Compile（全パスの Declare）より前に
         * 有効な IRenderGraphPass だけに対して呼び出します。
         * 自分の Declare より先にほかのパスが準備状況を調べる場合は、
         * OnShadersReloaded で手放したシェーダーを取り直し、パイプラインを作り直します。
         * 毎フレームの負荷を抑えるため、作り直し待ちがなければすぐに戻ります。
         */
        virtual void PrepareReloadedShaders(ViewRenderContext & /*context*/) {}

        // ========================================
        // 状態管理
        // ========================================

        /**
         * @brief パスの有効/無効を設定
         * @param bEnabled 有効にする場合true
         */
        void SetEnabled(bool bEnabled) { m_bEnabled = bEnabled; }

        /**
         * @brief パスが有効かどうか
         * @return 有効な場合true
         */
        bool IsEnabled() const { return m_bEnabled; }

        /**
         * @brief パスが初期化済みかどうか
         * @return 初期化済みの場合true
         */
        bool IsInitialized() const { return m_bInitialized; }

    protected:
        bool m_bEnabled = true;
        bool m_bInitialized = false;
    };

} // namespace NorvesLib::Core::Rendering
