// ゲームカメラと演出ショットから描画用のカメラを確定する。
#pragma once

#include "Cinematic/CinematicTypes.h"
#include "Cinematic/FocusController.h"
#include "Cinematic/HandheldNoise.h"
#include "Container/VariableArray.h"
#include "Debug/DebugConfig.h"
#include "Rendering/SceneProxy.h"

namespace NorvesLib::Core::Rendering
{
    class RenderWorld;
}

namespace NorvesLib::Modules::Cinematic
{
    struct CameraShotState
    {
        /// 姿勢、レンズ、露出、レターボックスとフェードを含むショットの基準カメラ。
        Core::Rendering::CameraProxy Camera;
        /// 有効なら揺れを適用した位置と向きからピントを求める。
        bool bDriveFocus = false;
        FocusSettings Focus;
        HandheldSettings Handheld;
    };

    /// GameThread 専用。最後に押されたショットを評価し、フレームのカメラを確定する。
    class CameraDirector
    {
    public:
        /// このフレームに使うゲームカメラを渡す。複数回呼んだ場合は最後の値を使う。
        void SubmitGameCamera(const Core::Rendering::CameraProxy& proxy);
        ShotHandle PushShot(const CameraShotState& state, const BlendSpec& blendIn);
        /// ショットの時刻とピントの履歴を保ったまま設定を差し替える。
        bool UpdateShot(ShotHandle handle, const CameraShotState& state);
        bool ReleaseShot(ShotHandle handle, const BlendSpec& blendOut);
        void Cut();
        void SetFocusContext(const FocusContext& context) { m_FocusContext = context; }

        /// フレームの最後に一度呼ぶ。入力も遷移もないフレームでは描画側のカメラを保つ。
        void Commit(float unscaledDeltaSeconds, Core::Rendering::RenderWorld& renderWorld);
        void Reset();

        [[nodiscard]] bool HasOutput() const { return m_bHasOutput; }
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
        };

        struct Transition
        {
            Core::Rendering::CameraProxy From;
            BlendSpec Spec;
            double ElapsedSeconds = 0.0;
            bool bWaitingForGameCamera = false;
        };

        void BeginTransition(const BlendSpec& spec);
        Core::Rendering::CameraProxy EvaluateShot(Shot& shot, float dt);

        Core::Rendering::CameraProxy m_GameCamera;
        bool m_bGameCameraSubmitted = false;
        bool m_bHasGameCamera = false;
        Core::Container::VariableArray<Shot> m_Shots;
        uint32_t m_NextShotId = 1;
        Transition m_Transition;
        Core::Rendering::CameraProxy m_LastOutput;
        bool m_bHasOutput = false;
        uint32_t m_CutCount = 0;
        FocusContext m_FocusContext;

#if NORVES_BUILD_DEVELOPMENT
        Core::Rendering::CameraProxy m_CameraAfterWrite;
        bool m_bWrotePreviousCommit = false;
        bool m_bWarnedExternalWrite = false;
#endif
    };
}
