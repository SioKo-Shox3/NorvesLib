// ゲームカメラと演出ショットから描画用のカメラを確定する。
#pragma once

#include "Cinematic/CinematicTypes.h"
#include "Cinematic/FocusController.h"
#include "Cinematic/HandheldNoise.h"
#include "Container/VariableArray.h"
#include "Debug/DebugConfig.h"
#include "Rendering/PostProcessProfile.h"
#include "Rendering/SceneProxy.h"

namespace NorvesLib::Core::Rendering
{
    class RenderWorld;
}

namespace NorvesLib::Modules::Cinematic
{
    class PostProcessLayers;

    struct CameraShotState
    {
        /// 姿勢、レンズ、露出、レターボックスとフェードを含むショットの基準カメラ。
        Core::Rendering::CameraProxy Camera;
        /// 有効なら揺れを適用した位置と向きからピントを求める。
        bool bDriveFocus = false;
        FocusSettings Focus;
        HandheldSettings Handheld;
        /// 有効ならショットのレイヤー（最上段）にこのプロファイルを置く。
        bool bOverridePost = false;
        Core::Rendering::PostProcessProfile Post;
    };

    /// GameThread 専用。最後に押されたショットを評価し、フレームのカメラを確定する。
    /// 描画へ渡すカメラには有効な重ね合わせだけを書き、どのレイヤーも空なら入力の PostProcess を保つ。
    /// SourceCameraId が同じで PostProcess が Director の最後に書いた値と等しければ、主カメラは据え置きとみなす。
    /// ゲームカメラの通常・即時の提出、ショット、直接書き込まれた主カメラへの重ね合わせで同じ判定を使う。
    /// 据え置きの提出では控えを上書きせず、再提出と最後のレイヤーの解除が同じフレームでも控えた入力に戻す。
    /// SourceCameraId が替わったら、新しい主カメラの入力を控え直す。
    /// 最後のレイヤーが外れたとき、主カメラが据え置きなら、上書き前の入力の PostProcess に戻す。
    /// 既定のカメラは bValid=false に、固有の設定を持つカメラはその設定に戻る。
    /// ゲームカメラをそのまま出力するときも、CutSerial と SequenceFrame には Director の値を書く。
    /// CutSerial は Cut()、時間 0 の PushShot / ReleaseShot によるショットの切り替え、取り込んだ入力の CutSerial が前回と異なる場合に、それぞれ 1 増える。
    /// 描画側が見るのは前フレームからの変化だけなので、出力の番号は入力の値と一致しなくてもよい。
    class CameraDirector
    {
    public:
        /// フレームの先頭でゲームの更新より前に一度呼ぶ。開発ビルドでは主カメラの書き込み回数を控え、
        /// 値にかかわらず外からの書き込みを検知し、競合したフレームごとに 1 回警告する。Release では何もしない。
        void BeginFrame(Core::Rendering::RenderWorld& renderWorld);
        /// このフレームに使うゲームカメラを渡す。複数回呼んだ場合は最後の値を使う。
        /// 据え置きの提出は受け取った時点で控えた入力の PostProcess に戻し、Director が書いた値をカメラの補間に使わない。
        void SubmitGameCamera(const Core::Rendering::CameraProxy& proxy);
        /// GameMode の Enter で確定前に主カメラが必要なときに使う。ゲームカメラを提出し、
        /// ショットもブレンドもなければ Director の書き込みとして描画側へすぐ渡す。
        /// CutSerial には Commit と同じ Director の通し番号を使い、同じ入力で二度増やさない。
        void SubmitGameCameraImmediate(const Core::Rendering::CameraProxy& proxy, Core::Rendering::RenderWorld& renderWorld);
        /// 重ね合わせに使う束を借りる。nullptr なら入力の PostProcess をそのまま渡す。
        void SetPostProcessLayers(PostProcessLayers* layers);
        /// ショットを追加する。カメラの PostProcess が据え置きなら、保存前に控えた入力に戻し、
        /// Director が書いた値をカメラの補間に使わない。
        ShotHandle PushShot(const CameraShotState& state, const BlendSpec& blendIn);
        /// ショットの時刻とピントの履歴を保ったまま設定を差し替える。
        /// カメラの PostProcess が据え置きなら、保存前に控えた入力に戻し、Director が書いた値をカメラの補間に使わない。
        bool UpdateShot(ShotHandle handle, const CameraShotState& state);
        bool ReleaseShot(ShotHandle handle, const BlendSpec& blendOut);
        /// Director の初出力にゲームカメラの入力があれば、最初の入力の CutSerial にそれまでの Cut() とショットのカットの回数を足して始める。
        /// 例えば初回に 7 を提出し、同じフレームで Cut() を 1 回呼んで Commit すると 8 を出力する。
        void Cut();
        void SetFocusContext(const FocusContext& context) { m_FocusContext = context; }
        /// パストレーサーの連番(CameraProxy::SequenceFrame)。同じ値の間は描画側が同じフレームとして累積する。
        /// 番号が変わった Commit でだけ frameDurationSeconds 秒進める。0 を指定すると通常の時間に戻る。
        /// 連番中にショットもゲームカメラの提出もないときは、保持しているゲームカメラを確定する。
        /// ゲームカメラを一度も受け取っていなければ、前の出力があるときに限り、その出力を使う。
        void SetSequenceFrame(uint64_t frame, float frameDurationSeconds);
        /// 現在の連番を返す。連番を使わないときは 0。
        [[nodiscard]] uint64_t GetSequenceFrame() const { return m_SequenceFrame; }

        /// GameThread 専用。次の Commit または即時提出から、描画用の写しに正規化デバイス座標で
        /// 投影のずれを設定し、TAA を使わないように FXAA を指定する。同じ連番でも毎回反映する。
        void SetAccumulationSample(float projectionJitterNdcX, float projectionJitterNdcY);
        /// GameThread 専用。次の Commit または即時提出でずれを 0 にし、元のアンチエイリアス方式に戻す。
        /// Reset でも解除する。新しい入力がなくても、次の Commit で主カメラに反映する。
        void ClearAccumulationSample();

        /// フレームの最後に一度呼ぶ。通常再生で入力も遷移もなければ、主カメラにレイヤーと試料の指定・解除を反映する。
        /// 連番中はレイヤーの遷移もカメラと同じ時間で進め、同じ番号の間は進めない。
        /// 同じフレームに SubmitGameCamera を複数回呼んだ場合は最後の提出だけを取り込み、上書きされた提出は数えない。
        /// SubmitGameCameraImmediate で即時に書いた入力はその時点で取り込み、同じ入力を Commit で二度数えない。
        /// ゲームカメラの提出前にショットだけで初出力するときは、0 にそれまでの Cut() とショットのカットの回数を足して始める。
        /// 後から来た最初の入力は通し番号を変えず、その CutSerial を以後の入力の変化を見る基準にする。
        void Commit(float unscaledDeltaSeconds, Core::Rendering::RenderWorld& renderWorld);
        void Reset();

        [[nodiscard]] bool HasOutput() const { return m_bHasOutput; }
        /// 重ね合わせを掛ける前の、次のカメラブレンドの起点を返す。
        [[nodiscard]] const Core::Rendering::CameraProxy& GetLastOutput() const { return m_LastOutput; }
        [[nodiscard]] bool IsBlending() const { return !m_Transition.Spec.IsCut(); }
        [[nodiscard]] size_t GetShotCount() const { return m_Shots.size(); }

    private:
        struct Shot
        {
            ShotHandle Handle;
            CameraShotState State;
            FocusController Focus;
            double TimeSeconds = 0.0;
            double HandheldSampleSeconds = 0.0;
        };

        struct Transition
        {
            Core::Rendering::CameraProxy From;
            BlendSpec Spec;
            double ElapsedSeconds = 0.0;
            bool bWaitingForGameCamera = false;
            bool bFromGameCamera = false;
        };

        struct AppliedSample
        {
            uint64_t MainCameraId = 0;
            uint64_t SourceCameraId = 0;
            float JitterNdcX = 0.0f;
            float JitterNdcY = 0.0f;
            Core::Rendering::CameraAntiAliasingMode InputAntiAliasing = Core::Rendering::CameraAntiAliasingMode::FXAA;
        };

        /// 描画用の主カメラを読み戻したときだけ、前の試料の指定を取り除く。
        bool RestoreAppliedSample(Core::Rendering::CameraProxy& camera) const;
        /// 描画用の写しに試料の指定を反映し、書き込んだ主カメラの登録 ID を返す。
        uint64_t PublishCamera(Core::Rendering::CameraProxy& camera, Core::Rendering::RenderWorld& renderWorld);
        void SyncShotOverride(const BlendSpec& spec, bool bExplicitSwitch);
        /// Director が最後に書いた有効な PostProcess が同じ入力元で据え置かれているかを返す。
        /// 控えた入力元の ID と提出時の SourceCameraId がともに 0 のときだけ、
        /// CameraId が主カメラの登録 ID と一致する再提出も同じ入力元とみなす。
        bool IsHeldPost(uint64_t sourceCameraId, uint64_t cameraId, const Core::Rendering::PostProcessSettings& post) const;
        /// 描画用の試料の指定を取り除き、PostProcess が据え置きなら控えた入力に戻す。
        /// そのとき、控えた入力元の ID が 0 なら、主カメラの登録 ID を入力元として
        /// 控え直さないように CameraId も 0 に戻す。
        /// SubmitGameCamera・PushShot・UpdateShot はカメラを保存する前に必ずこの関数を呼ぶ。
        void RestoreCameraInput(Core::Rendering::CameraProxy& camera) const;
        /// 据え置きなら true を返す。それ以外は 2 つの ID から入力元を決め、
        /// 入力元の ID と PostProcess を控え直して、主カメラの登録 ID の控えを消す。
        bool CaptureInputPost(uint64_t sourceCameraId, uint64_t cameraId, const Core::Rendering::PostProcessSettings& post);
        /// 主カメラに書き込み、提出された PostProcess が据え置きだったかを返す。
        bool WriteCamera(Core::Rendering::CameraProxy camera, Core::Rendering::RenderWorld& renderWorld);
        /// 主カメラの PostProcess を変更する必要がなければ nullptr を返す。
        const Core::Rendering::PostProcessSettings* ResolveMainCameraPost(const Core::Rendering::CameraProxy& current);
        void ApplyLayersToMainCamera(Core::Rendering::RenderWorld& renderWorld);
        void ConsumeInputCutSerial(uint32_t input);
        void BeginTransition(const BlendSpec& spec, bool bFromPassThrough = false);
        Core::Rendering::CameraProxy EvaluateShot(Shot& shot, float dt, bool bRepeatSequenceFrame);

        PostProcessLayers* m_PostProcessLayers = nullptr;
        /// Director が上書きする前の入力の PostProcess。
        Core::Rendering::PostProcessSettings m_InputPost;
        Core::Rendering::PostProcessSettings m_AppliedPost;
        /// m_InputPost と m_AppliedPost が属する主カメラの、描画側が解決した SourceCameraId。
        uint64_t m_PostSourceCameraId = 0;
        /// Director が書いた主カメラの登録 ID（GetMainCamera().CameraId）。
        /// 入力を控え直してから主カメラに書き込むまでは 0。
        uint64_t m_PostMainCameraId = 0;
        bool m_bHasPostSource = false;
        Core::Rendering::CameraProxy m_GameCamera;
        bool m_bGameCameraSubmitted = false;
        bool m_bHasGameCamera = false;
        Core::Container::VariableArray<Shot> m_Shots;
        uint32_t m_NextShotId = 1;
        Transition m_Transition;
        Core::Rendering::CameraProxy m_LastOutput;
        bool m_bHasOutput = false;
        uint64_t m_SequenceFrame = 0;
        uint64_t m_LastCommittedSequenceFrame = 0;
        float m_SequenceFrameDurationSeconds = 0.0f;
        float m_SampleJitterNdcX = 0.0f;
        float m_SampleJitterNdcY = 0.0f;
        bool m_bAccumulationSampleEnabled = false;
        /// 次の試料の指定や解除の後も、主カメラには直前に書いた試料が残る。
        AppliedSample m_AppliedSample;
        uint32_t m_CutSerial = 0;
        uint32_t m_PendingCutCount = 0;
        uint32_t m_LastInputCutSerial = 0;
        bool m_bInputCutSerialKnown = false;
        bool m_bCutSerialInitialized = false;
        FocusContext m_FocusContext;

#if NORVES_BUILD_DEVELOPMENT
        void CheckExternalWrite(const Core::Rendering::RenderWorld& renderWorld, const char* order);
        void RememberWriteCount(const Core::Rendering::RenderWorld& renderWorld);
        uint64_t m_ExpectedWriteCount = 0;
        bool m_bExpectedValid = false;
        bool m_bWrotePreviousCommit = false;
        bool m_bWarnedExternalWrite = false;
#endif
    };
}
