#pragma once

#include "RenderTypes.h"
#include "Container/Containers.h"
#include "Container/PointerTypes.h"
#include "Math/Matrix4x4.h"
#include "RHI/RHITypes.h"
#include "Rendering/DepthConvention.h"
#include "Rendering/FrameCaptureTypes.h"
#include <cstdint>

// 前方宣言
namespace NorvesLib::RHI
{
    class IRenderTarget;
    class ITexture2D;
}

namespace NorvesLib::Core::Rendering
{
    // 前方宣言
    class Viewport;
    class IViewPass;
    class PostProcessStack;
    struct ViewRenderContext;

    /**
     * @brief Viewの種類
     */
    enum class ViewType : uint8_t
    {
        Scene, // 3Dシーン描画
        UI,    // UI描画
        Debug, // デバッグ描画
        Custom // カスタム描画
    };

    /**
     * @brief View設定
     */
    struct ViewSettings
    {
        ViewType Type = ViewType::Scene;
        uint32_t Width = 1280;
        uint32_t Height = 720;
        bool bClearColor = true;
        float ClearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        bool bClearDepth = true;
        float ClearDepth = DepthConvention::ClearDepth();
    };

    /**
     * @brief View基底クラス
     *
     * 描画を実行する単位。複数のViewportを持ち、それぞれにカメラを設定できます。
     * Viewportの描画結果を合成して出力します。
     */
    class View
    {
    public:
        /**
         * @brief デフォルトコンストラクタ
         */
        View();

        /**
         * @brief デストラクタ
         */
        virtual ~View();

        // コピー・ムーブ禁止
        View(const View &) = delete;
        View &operator=(const View &) = delete;

        // ========================================
        // ライフサイクル
        // ========================================

        /**
         * @brief 初期化
         * @param settings View設定
         * @return 初期化成功時true
         */
        virtual bool Initialize(const ViewSettings &settings);

        /**
         * @brief 終了処理
         */
        virtual void Shutdown();

        /**
         * @brief 初期化済みかどうか
         */
        bool IsInitialized() const { return m_bInitialized; }

        // ========================================
        // Viewport管理
        // ========================================

        /**
         * @brief Viewportを追加
         * @param viewport 追加するViewport
         * @return 追加されたViewportのインデックス
         */
        uint32_t AddViewport(Container::TSharedPtr<Viewport> viewport);

        /**
         * @brief Viewportを削除
         * @param index 削除するViewportのインデックス
         */
        void RemoveViewport(uint32_t index);

        /**
         * @brief Viewportを取得
         * @param index Viewportのインデックス
         * @return Viewport
         */
        Container::TSharedPtr<Viewport> GetViewport(uint32_t index) const;

        /**
         * @brief Viewport数を取得
         */
        uint32_t GetViewportCount() const { return static_cast<uint32_t>(m_Viewports.size()); }

        /**
         * @brief メインViewportを取得（インデックス0）
         */
        Container::TSharedPtr<Viewport> GetMainViewport() const;

        // ========================================
        // 描画
        // ========================================

        /**
         * @brief Viewの描画を実行（レガシー）
         *
         * 全Viewportを描画し、結果を合成して出力します。
         * ViewRenderContextを使用する新しいRenderに移行してください。
         */
        virtual void Render();

        /**
         * @brief Viewの描画を実行（パスチェーン対応）
         *
         * パスチェーンに登録されたIViewPassを順次実行します。
         * パスが未登録の場合はレガシーRender()にフォールバックします。
         * @param context 描画コンテキスト
         */
        virtual void Render(ViewRenderContext &context);

        /**
         * @brief View出力を合成
         *
         * 全Viewportの描画結果を合成します。
         */
        virtual void CompositeViewports();

        // ========================================
        // パスチェーン管理
        // ========================================

        /**
         * @brief パスを追加
         * @param pass 追加するパス（所有権を移譲）
         */
        void AddPass(Container::TUniquePtr<IViewPass> pass);

        /**
         * @brief パスを挿入
         * @param index 挿入位置
         * @param pass 挿入するパス（所有権を移譲）
         */
        void InsertPass(uint32_t index, Container::TUniquePtr<IViewPass> pass);

        /**
         * @brief パスを名前で削除
         * @param name 削除するパスの名前
         * @return 削除成功時true
         */
        bool RemovePass(const char *name);

        /**
         * @brief パスを名前で検索
         * @param name パス名
         * @return 見つかったパス（見つからない場合nullptr）
         */
        IViewPass *FindPass(const char *name) const;

        /**
         * @brief パスの有効/無効を切替
         * @param name パス名
         * @param bEnabled 有効にする場合true
         */
        void SetPassEnabled(const char *name, bool bEnabled);

        /**
         * @brief 登録パス数を取得
         */
        uint32_t GetPassCount() const { return static_cast<uint32_t>(m_Passes.size()); }

        /**
         * @brief 登録順（グラフでの並び）の番号でパスを取得
         * @return 範囲外なら nullptr
         */
        IViewPass *GetPassAt(uint32_t index) const { return index < m_Passes.size() ? m_Passes[index].get() : nullptr; }

        /**
         * @brief ポストプロセススタックを設定
         * @param stack ポストプロセススタック（所有権を移譲）
         */
        void SetPostProcessStack(Container::TUniquePtr<PostProcessStack> stack);

        /**
         * @brief ポストプロセススタックを取得
         * @return ポストプロセススタック（未設定時nullptr）
         */
        PostProcessStack *GetPostProcessStack() const { return m_PostProcessStack.get(); }

        // ========================================
        // 出力
        // ========================================

        /**
         * @brief 出力レンダーターゲットを取得
         */
        Container::TSharedPtr<RHI::IRenderTarget> GetOutputRenderTarget() const { return m_OutputRenderTarget; }

        /**
         * @brief 出力テクスチャを取得
         */
        Container::TSharedPtr<RHI::ITexture2D> GetOutputTexture() const { return m_OutputTexture; }

        /**
         * @brief フレーム単位の物理出力テクスチャをリセット
         */
        void ResetFrameOutput();

        /**
         * @brief フレーム単位の物理出力テクスチャを設定
         * @param texture RenderGraphからexportされた物理テクスチャ
         */
        void SetFrameOutputTexture(RHI::TexturePtr texture);

        /**
         * @brief フレーム単位の物理出力テクスチャを取得
         */
        RHI::TexturePtr GetFrameOutputTexture() const { return m_FrameOutputTexture; }

        /**
         * @brief 直近の Render(ViewRenderContext&) で描画の記録に失敗したかを返す。
         * 描画グラフのコンパイルや実行、パスや後段スタックの初期化に失敗した場合と、
         * パスの描画に必要な描画グラフが渡されなかった場合を含む。
         * 旧形式のパスや後段スタックを包むアダプターでの初期化失敗も含む。
         * 有効なパスが 0 件で描画を見送った場合は false。Render の入口で失敗状態を解除する。
         */
        bool HasLastRenderRecordFailed() const { return m_bLastRenderRecordFailed; }

        /**
         * @brief Render の呼び出し側が描画前に呼び、記録失敗フラグを解除する。
         * 派生クラスの Render が View::Render を通らずに戻っても、前回の失敗状態が残らないようにする。
         */
        void ResetLastRenderRecordFailed() { m_bLastRenderRecordFailed = false; }

        /** @brief RenderThread-only executor seam for the exported SceneColor texture. */
        const RHI::TexturePtr& GetFrameSceneColorTexture() const;

        /** @brief GetFrameSceneColorTexture の画素に掛かっているプリエクスポージャ（シーンの色が無いフレームは 0） */
        float GetFrameSceneColorPreExposure() const { return m_FrameSceneColorPreExposure; }

        /** @brief GetFrameSceneColorTexture を描いたカメラの表示変換の差し替え */
        const FrameCaptureDisplayInfo& GetFrameSceneColorDisplay() const { return m_FrameSceneColorDisplay; }

        /**
         * @brief このフレームに GBufferAovPass（--capture-aov）が書いた AOV の 4 枚（0 = 表面、1 = 幾何、2 = 照明、3 = 印）。
         * 書いていなければ空
         */
        const RHI::TexturePtr& GetFrameAovTexture(uint32_t index) const { return m_FrameAovTextures[index < 4u ? index : 0u]; }

        /** @brief GetFrameAovTexture を描いたカメラ（AOV が無いフレームは bValid が false） */
        const FrameCaptureAovCamera& GetFrameAovCamera() const { return m_FrameAovCamera; }

        /** @brief このフレームに AtmosphereProbePass（--atmosphere-dump）が書いた大気の書き出しの 1 枚。書いていなければ空 */
        const RHI::TexturePtr& GetFrameAtmosphereProbeTexture() const { return m_FrameAtmosphereProbeTexture; }

        /** @brief GetFrameAtmosphereProbeTexture の評価に使った値（書いていないフレームは bValid が false） */
        const FrameCaptureAtmosphereInfo& GetFrameAtmosphereInfo() const { return m_FrameAtmosphereInfo; }

        /** @brief このフレームに CloudProbePass（--cloud-dump）が書いた雲の書き出しの 1 枚。書いていなければ空 */
        const RHI::TexturePtr& GetFrameCloudProbeTexture() const { return m_FrameCloudProbeTexture; }

        /** @brief GetFrameCloudProbeTexture の評価に使った値（書いていないフレームは bValid が false） */
        const FrameCaptureCloudInfo& GetFrameCloudInfo() const { return m_FrameCloudInfo; }

        /** @brief このフレームに CloudProbePass が書いた全画素の雲の不透明度の画像（--wasteland-cloud-opacity）。書いていなければ空 */
        const RHI::TexturePtr& GetFrameCloudOpacityTexture() const { return m_FrameCloudOpacityTexture; }

        // ========================================
        // 設定
        // ========================================

        /**
         * @brief Viewタイプを取得
         */
        ViewType GetViewType() const { return m_ViewType; }

        /**
         * @brief 解像度を変更
         * @param width 新しい幅
         * @param height 新しい高さ
         */
        virtual void Resize(uint32_t width, uint32_t height);

        /**
         * @brief 幅を取得
         */
        uint32_t GetWidth() const { return m_Width; }

        /**
         * @brief 高さを取得
         */
        uint32_t GetHeight() const { return m_Height; }

        /**
         * @brief 有効/無効を設定
         */
        void SetEnabled(bool bEnabled) { m_bEnabled = bEnabled; }
        bool IsEnabled() const { return m_bEnabled; }

    protected:
        // Viewport管理
        Container::VariableArray<Container::TSharedPtr<Viewport>> m_Viewports;

        // パスチェーン
        Container::VariableArray<Container::TUniquePtr<IViewPass>> m_Passes;

        // ポストプロセススタック
        Container::TUniquePtr<PostProcessStack> m_PostProcessStack;

        // 出力リソース
        Container::TSharedPtr<RHI::IRenderTarget> m_OutputRenderTarget;
        Container::TSharedPtr<RHI::ITexture2D> m_OutputTexture;
        RHI::TexturePtr m_FrameOutputTexture;
        bool m_bLastRenderRecordFailed = false;
        RHI::TexturePtr m_FrameSceneColorTexture;
        float m_FrameSceneColorPreExposure = 0.0f;
        RHI::TexturePtr m_FrameAovTextures[4];
        FrameCaptureAovCamera m_FrameAovCamera;
        RHI::TexturePtr m_FrameAtmosphereProbeTexture;
        FrameCaptureAtmosphereInfo m_FrameAtmosphereInfo;
        RHI::TexturePtr m_FrameCloudProbeTexture;
        FrameCaptureCloudInfo m_FrameCloudInfo;
        RHI::TexturePtr m_FrameCloudOpacityTexture;
        FrameCaptureDisplayInfo m_FrameSceneColorDisplay;

        // 設定
        ViewType m_ViewType = ViewType::Scene;
        uint32_t m_Width = 1280;
        uint32_t m_Height = 720;
        float m_ClearColor[4] = {0.0f, 0.0f, 0.0f, 1.0f};
        float m_ClearDepth = DepthConvention::ClearDepth();
        bool m_bClearColor = true;
        bool m_bClearDepth = true;
        bool m_bEnabled = true;

        // 状態
        bool m_bInitialized = false;
    };

} // namespace NorvesLib::Core::Rendering
