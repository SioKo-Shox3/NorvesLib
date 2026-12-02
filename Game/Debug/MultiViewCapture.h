#pragma once

#include "Debug/CaptureSettle.h"

#include "Core/Public/Container/String.h"
#include "Core/Public/Container/VariableArray.h"
#include "Core/Public/Debug/DebugConfig.h"
#include "Core/Public/Rendering/AovExport.h"

#if NORVES_BUILD_DEVELOPMENT
#include "Core/Public/Input/FreeFlyCameraController.h"
#include "Core/Public/Rendering/CaptureSession.h"
#include "Core/Public/Rendering/FrameCaptureTypes.h"
#include "Core/Public/Rendering/PathTracingTransportScope.h"
#include "Core/Public/Rendering/SceneProxy.h"
#endif

#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    struct CaptureSessionPlan;
    class RenderWorld;
} // namespace NorvesLib::Core::Rendering

namespace Game::Scenes
{
    class SceneViewSwitch;
} // namespace Game::Scenes

namespace Game::Debug
{
    /**
     * @brief 1 回の起動で、シーンの複数の名前付き視点を順に撮って PNG に保存する（--capture-views）
     *
     * 視点ごとに Game を起動し直すと、重いシーン（荒野の地形の区画など）の読み込みを毎回やり直すので、
     * 組み立てを 1 回で済ませ、カメラだけを置き直して撮る。
     *
     * 1 つ目の視点は起動時の視点で、ApplicationProcessor の --capture-png と同じ数え方で撮る: 読み込み中
     * （非同期の資産・骨格の資産・SceneReady の前）を一度見た後、読み込み中でない最初の描画を基準にして
     * 決定的な撮影のエポック（時間・TAA・RTGI・自動露出の数え直し）を始め、そこから settledRenderedFrames
     * 描いたフレームを撮る。2 つ目からは、GameMode に視点の切り替えを頼み（Scenes/SceneViewSwitch.h）、
     * 置き直してから viewSettleRenderedFrames（既定 kDefaultViewSettleRenderedFrames）の間はストリーミング（仮想テクスチャ・ジオメトリのページ）が
     * 追いつくのを待ち、そこから 1 つ目と同じ手順でエポックを始め直して撮る。
     *
     * 撮り終えるまでは、ApplicationProcessor の --capture-png の撮影と終了を止めておく（IsHoldingEngineCapture を
     * GameApplicationHandler::HasPendingAssetConsumers が返す）。全部を撮ったら終了（0）を、失敗したら終了（1）を頼む。
     * 保存先は <outputDirectory>/<視点の名前>.png。
     */
    class MultiViewCapture
    {
    public:
        /// 視点を置き直してから、エポックを始める基準を探し始めるまでに待つ描画フレーム数の既定
        static constexpr uint64_t kDefaultViewSettleRenderedFrames = 120;

        /**
         * @brief 撮る視点と保存先を設定する
         * @param viewNames 撮る順の視点の名前（先頭は起動時の視点。"default" は先頭の既定の視点の別名）
         * @param outputDirectory PNG の保存先のフォルダ
         * @param settledRenderedFrames エポックの基準から撮るまでの描画フレーム数（--capture-png と同じ値）
         * @param viewSettleRenderedFrames 視点を置き直してから基準を探し始めるまでに待つ描画フレーム数
         * @param pViewSwitch 視点の切り替えを頼む窓口（非所有）。2 つ以上の視点を撮るときは必須
         */
        void Configure(const NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String>& viewNames,
                       const NorvesLib::Core::Container::String& outputDirectory, uint64_t settledRenderedFrames,
                       uint64_t viewSettleRenderedFrames, Game::Scenes::SceneViewSwitch* pViewSwitch);

        /// 撮影のセッションを設定する（--capture-session）。設定できたら true。開発ビルドでないときは false
        bool ConfigureSession(const NorvesLib::Core::Rendering::CaptureSessionPlan& plan,
                              const NorvesLib::Core::Container::String& sceneId,
                              const NorvesLib::Core::Container::String& sessionPath,
                              const NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String>& arguments,
                              Game::Scenes::SceneViewSwitch* pViewSwitch);

#if NORVES_BUILD_DEVELOPMENT
        /// 設定済みのセッションをパストレーシングで撮影する。
        void SetSessionPathTracing(NorvesLib::Core::Rendering::PathTracingDebugOutput debugOutput);
#endif

        bool IsSessionEnabled() const;

        /// セッションの最初の撮影要求から、シミュレーションを止めておくか
        bool IsFreezingSimulation() const;

        bool IsEnabled() const { return !m_ViewNames.empty() || IsSessionEnabled(); }

        /**
         * @brief 視点ごとの PNG の横へ、同じフレームのブルーム前のシーンの色を HDR として書くか（--capture-hdr）
         *
         * 書き出しの形式は Core の SaveCapturedSceneColorHdr（<視点>.hdr.pfm と <視点>.hdr.json）。書けなければ撮影の失敗にする。
         */
        void SetCaptureHdr(bool bCaptureHdr) { m_bCaptureHdr = bCaptureHdr; }

        /**
         * @brief 視点ごとの PNG の横へ、同じフレームの GBuffer の生の値（アルベド・法線・粗さ・深度）を書くか（--capture-aov）
         *
         * 書き出しの形式は Core の SaveCapturedAov（<視点>.aov.*.pfm と <視点>.aov.json）。書けなければ撮影の失敗にする。
         */
        void SetCaptureAov(bool bCaptureAov) { m_bCaptureAov = bCaptureAov; }

        /**
         * @brief --capture-aov と併せたときの AOV の書き出しの設定（--aov-export= など）
         *
         * 頼んだ項目があれば、視点ごとに <視点>.export.* の EXR と PNG を書き、<視点>.aov.json に export 節を足す。
         */
        void SetAovExport(const NorvesLib::Core::Rendering::AovExportOptions& options) { m_AovExport = options; }

        /**
         * @brief 視点ごとの PNG の横へ、同じフレームの空と霞の値を書くか（--atmosphere-dump）
         *
         * 書き出しの形式は Core の SaveCapturedAtmosphere（<視点>.atmos.json と <視点>.atmos.*.f32）。書けなければ撮影の失敗にする。
         */
        void SetCaptureAtmosphere(bool bCaptureAtmosphere) { m_bCaptureAtmosphere = bCaptureAtmosphere; }

        /**
         * @brief 視点ごとの PNG の横へ、同じフレームの雲の密度場と照明の入力・決めた画素の視線の雲を書くか（--cloud-dump）
         *
         * 書き出しの形式は Core の SaveCapturedClouds（<視点>.cloud.json と <視点>.cloud.*）。書けなければ撮影の失敗にする。
         */
        void SetCaptureClouds(bool bCaptureClouds) { m_bCaptureClouds = bCaptureClouds; }

        /**
         * @brief 雲の書き出しの横へ、同じフレームの全画素の雲の不透明度の画像も書くか（--wasteland-cloud-opacity。--cloud-dump と併せる）
         *
         * 書き出しの形式は Core の SaveCapturedCloudOpacity（<視点>.cloud.opacity.json と .f32）。書けなければ撮影の失敗にする。
         */
        void SetCaptureCloudOpacity(bool bCaptureCloudOpacity) { m_bCaptureCloudOpacity = bCaptureCloudOpacity; }

        /// ApplicationProcessor の --capture-png の撮影と終了を止めておくか（有効な間は撮り終えた後も止める）
        bool IsHoldingEngineCapture() const { return IsEnabled(); }

        /**
         * @brief 描画の前に呼ぶ（読み込み中を見たら基準を外す）
         * @param bOtherPending ほかに読み込みの反映を待っているものがあるか（GameApplicationHandler の待ち）
         */
        void OnPreRender(NorvesLib::Core::Rendering::RenderWorld& renderWorld, bool bOtherPending);

        /** @brief 描画の後に呼ぶ（基準とエポック・撮影の要求・保存・視点の切り替え） */
        void OnPostRender(NorvesLib::Core::Rendering::RenderWorld& renderWorld, bool bOtherPending);

    private:
        enum class Phase : uint8_t
        {
            /// 読み込みが落ち着くのを待ち、基準からのフレームを数える
            Settling,
            /// 撮影の結果を待つ
            WaitingResult,
            /// GameMode が視点を置き直すのを待つ
            WaitingSwitch,
            Done,
            Failed,
#if NORVES_BUILD_DEVELOPMENT
            /// 同じフレームの次の撮影を要求できる描画を待つ
            RequestingSessionStage,
#endif
        };

        void Fail(const char* reason);

        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String> m_ViewNames;
        NorvesLib::Core::Container::String m_OutputDirectory;
        uint64_t m_ViewSettleRenderedFrames = kDefaultViewSettleRenderedFrames;
        CaptureSettle m_Settle;
        Game::Scenes::SceneViewSwitch* m_pViewSwitch = nullptr;
        bool m_bCaptureHdr = false;
        bool m_bCaptureAov = false;
        NorvesLib::Core::Rendering::AovExportOptions m_AovExport;
        bool m_bCaptureAtmosphere = false;
        bool m_bCaptureClouds = false;
        bool m_bCaptureCloudOpacity = false;

        Phase m_Phase = Phase::Settling;
        size_t m_ViewIndex = 0;
        /// 撮影の要求・視点の切り替えの依頼を出したときの描画フレーム数（待ちの上限を数える）
        uint64_t m_WaitStartRenderedFrame = 0;

#if NORVES_BUILD_DEVELOPMENT
        struct SessionStage
        {
            NorvesLib::Core::Rendering::FrameCaptureRequest Request;
            bool (MultiViewCapture::*SaveResult)(const NorvesLib::Core::Rendering::CapturedFrame&);
        };

        void ApplySessionCamera(NorvesLib::Core::Rendering::RenderWorld& renderWorld);
        void RestoreDebugDraw();
        void OnPostRenderSession(NorvesLib::Core::Rendering::RenderWorld& renderWorld, bool bOtherPending,
                                 uint64_t renderedFrameCount);
        void RequestSessionStage(NorvesLib::Core::Rendering::RenderWorld& renderWorld, uint64_t renderedFrameCount);
        bool SaveSessionMainResult(const NorvesLib::Core::Rendering::CapturedFrame& capturedFrame);
        bool SaveSessionPathTracingResult(const NorvesLib::Core::Rendering::CapturedFrame& capturedFrame);
        void AdvanceSessionFrame(uint64_t renderedFrameCount);

        NorvesLib::Core::Rendering::CaptureSessionPlan m_SessionPlan;
        NorvesLib::Core::Rendering::CaptureSessionManifestInfo m_SessionInfo;
        NorvesLib::Core::Rendering::AovExportOptions m_SessionAovExport;
        NorvesLib::Core::Rendering::PathTracingDebugOutput m_SessionPathTracingDebugOutput =
            NorvesLib::Core::Rendering::PathTracingDebugOutput::None;
        NorvesLib::Core::Container::VariableArray<SessionStage> m_SessionStages;
        size_t m_SessionStageIndex = 0;
        NorvesLib::Core::Rendering::CaptureSessionFrameRecord m_SessionRecord;
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Rendering::CaptureSessionFrameRecord> m_SessionRecords;
        NorvesLib::Core::Rendering::CameraProxy m_SessionSceneCamera;
        NorvesLib::Core::Input::FreeFlyCameraController m_SessionCameraController;
        uint32_t m_SessionCutSerial = 0;
        bool m_bSessionPoseChanged = false;
        bool m_bSessionRequested = false;
        bool m_bWarnedAutoExposure = false;
        bool m_bRestoreDebugDraw = false;
#endif
    };
} // namespace Game::Debug
