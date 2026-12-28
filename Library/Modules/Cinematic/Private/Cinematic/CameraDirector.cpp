// ショットを重ね、描画へ渡すカメラをゲームスレッドで一本化する。
#include "Cinematic/CameraDirector.h"

#include "Cinematic/CameraBlend.h"
#include "Cinematic/PostProcessLayers.h"
#include "Rendering/RenderWorld.h"
#include <algorithm>
#include <cmath>

#if NORVES_BUILD_DEVELOPMENT
#include "Logging/LogMacros.h"
#endif

namespace NorvesLib::Modules::Cinematic
{
    using Core::Rendering::CameraProxy;

#if NORVES_BUILD_DEVELOPMENT
    void CameraDirector::CheckExternalWrite(const Core::Rendering::RenderWorld& renderWorld, const char* order)
    {
        if (m_bExpectedValid && !m_bWarnedExternalWrite && renderWorld.GetMainCameraWriteCount() != m_ExpectedWriteCount)
        {
            NORVES_LOG_WARNING("Cinematic", "CINEMATIC_DIRECTOR external_set_main_camera=1 order=%s 同じフレームに Director の外からも SetMainCamera が呼ばれました。", order);
            m_bWarnedExternalWrite = true;
        }
    }

    void CameraDirector::RememberWriteCount(const Core::Rendering::RenderWorld& renderWorld)
    {
        m_ExpectedWriteCount = renderWorld.GetMainCameraWriteCount();
        m_bExpectedValid = true;
    }
#endif

    namespace
    {
        // RenderingCoordinator::SetMainCamera と同じ規則で、書き込む前に入力元を特定する。
        uint64_t ResolveSourceCameraId(uint64_t sourceCameraId, uint64_t cameraId)
        {
            return sourceCameraId != 0 ? sourceCameraId : cameraId;
        }

        Core::Rendering::PostProcessBlendCurve ToPostProcessCurve(BlendCurve curve)
        {
            using Core::Rendering::PostProcessBlendCurve;
            switch (curve)
            {
            case BlendCurve::Linear: return PostProcessBlendCurve::Linear;
            case BlendCurve::EaseIn: return PostProcessBlendCurve::EaseIn;
            case BlendCurve::EaseOut: return PostProcessBlendCurve::EaseOut;
            case BlendCurve::EaseInOut: return PostProcessBlendCurve::SmoothStep;
            }
            return PostProcessBlendCurve::Linear;
        }
    }

    void CameraDirector::SetPostProcessLayers(PostProcessLayers* layers)
    {
        m_PostProcessLayers = layers;
    }

    void CameraDirector::SyncShotOverride(const BlendSpec& spec, bool bExplicitSwitch)
    {
        if (!m_PostProcessLayers)
        {
            return;
        }
        const float seconds = spec.IsCut() ? 0.0f : spec.DurationSeconds;
        const auto curve = ToPostProcessCurve(spec.Curve);
        if (!m_Shots.empty() && m_Shots.back().State.bOverridePost)
        {
            m_PostProcessLayers->SetShotOverride(m_Shots.back().State.Post, seconds, curve, bExplicitSwitch);
        }
        else
        {
            m_PostProcessLayers->ClearShotOverride(seconds, curve);
        }
    }

    bool CameraDirector::IsHeldPost(uint64_t sourceCameraId, uint64_t cameraId, const Core::Rendering::PostProcessSettings& post) const
    {
        const uint64_t resolvedSourceId = ResolveSourceCameraId(sourceCameraId, cameraId);
        const bool bSameSource = resolvedSourceId == m_PostSourceCameraId
            || (m_PostSourceCameraId == 0 && sourceCameraId == 0 && m_PostMainCameraId != 0 && cameraId == m_PostMainCameraId);
        return m_bHasPostSource && bSameSource && m_AppliedPost.bValid && post == m_AppliedPost;
    }

    void CameraDirector::RestoreCameraInput(CameraProxy& camera) const
    {
        RestoreAppliedSample(camera);
        if (IsHeldPost(camera.SourceCameraId, camera.CameraId, camera.PostProcess))
        {
            camera.PostProcess = m_InputPost;
            if (m_PostSourceCameraId == 0)
            {
                camera.CameraId = 0;
            }
        }
    }

    bool CameraDirector::CaptureInputPost(uint64_t sourceCameraId, uint64_t cameraId, const Core::Rendering::PostProcessSettings& post)
    {
        if (IsHeldPost(sourceCameraId, cameraId, post))
        {
            return true;
        }
        m_InputPost = post;
        m_PostSourceCameraId = ResolveSourceCameraId(sourceCameraId, cameraId);
        m_PostMainCameraId = 0;
        m_bHasPostSource = true;
        return false;
    }

    bool CameraDirector::WriteCamera(CameraProxy camera, Core::Rendering::RenderWorld& renderWorld)
    {
        const bool bHeld = CaptureInputPost(camera.SourceCameraId, camera.CameraId, camera.PostProcess);
        camera.CutSerial = m_CutSerial;
        const auto* post = m_PostProcessLayers ? &m_PostProcessLayers->GetOutput() : nullptr;
        if (post && post->bValid)
        {
            camera.PostProcess = *post;
            m_AppliedPost = *post;
        }
        else
        {
            m_AppliedPost.bValid = false;
            if (bHeld)
            {
                camera.PostProcess = m_InputPost;
            }
        }
        m_PostMainCameraId = PublishCamera(camera, renderWorld);
        return bHeld;
    }

    bool CameraDirector::RestoreAppliedSample(CameraProxy& camera) const
    {
        if (m_AppliedSample.MainCameraId == 0 || camera.CameraId != m_AppliedSample.MainCameraId
            || camera.SourceCameraId != m_AppliedSample.SourceCameraId
            || camera.ProjectionJitterNdcX != m_AppliedSample.JitterNdcX
            || camera.ProjectionJitterNdcY != m_AppliedSample.JitterNdcY)
        {
            return false;
        }
        camera.ProjectionJitterNdcX = 0.0f;
        camera.ProjectionJitterNdcY = 0.0f;
        if (camera.AntiAliasing == Core::Rendering::CameraAntiAliasingMode::FXAA)
        {
            camera.AntiAliasing = m_AppliedSample.InputAntiAliasing;
        }
        return true;
    }

    uint64_t CameraDirector::PublishCamera(CameraProxy& camera, Core::Rendering::RenderWorld& renderWorld)
    {
        const auto inputAntiAliasing = camera.AntiAliasing;
        if (m_bAccumulationSampleEnabled)
        {
            camera.ProjectionJitterNdcX = m_SampleJitterNdcX;
            camera.ProjectionJitterNdcY = m_SampleJitterNdcY;
            camera.AntiAliasing = Core::Rendering::CameraAntiAliasingMode::FXAA;
        }
        else if (m_AppliedSample.MainCameraId != 0)
        {
            camera.ProjectionJitterNdcX = 0.0f;
            camera.ProjectionJitterNdcY = 0.0f;
            m_AppliedSample = {};
        }

        renderWorld.SetMainCamera(camera);
        const auto& main = renderWorld.GetRenderingCoordinator().GetMainCamera();
        if (m_bAccumulationSampleEnabled)
        {
            m_AppliedSample = {main.CameraId, main.SourceCameraId, m_SampleJitterNdcX, m_SampleJitterNdcY, inputAntiAliasing};
        }
        return main.CameraId;
    }

    const Core::Rendering::PostProcessSettings* CameraDirector::ResolveMainCameraPost(const CameraProxy& current)
    {
        if (!m_PostProcessLayers)
        {
            return nullptr;
        }
        // 主カメラの SourceCameraId は解決済みなので、0 でも登録 ID で補わない。
        const bool bHeld = CaptureInputPost(current.SourceCameraId, 0, current.PostProcess);
        const auto& post = m_PostProcessLayers->GetOutput();
        if (post.bValid)
        {
            m_AppliedPost = post;
            return current.PostProcess == post ? nullptr : &post;
        }
        m_AppliedPost.bValid = false;
        return bHeld ? &m_InputPost : nullptr;
    }

    void CameraDirector::ApplyLayersToMainCamera(Core::Rendering::RenderWorld& renderWorld)
    {
        const bool bUpdateSample = m_bAccumulationSampleEnabled || m_AppliedSample.MainCameraId != 0;
        if (!m_PostProcessLayers && !bUpdateSample)
        {
            return;
        }
        const auto& current = renderWorld.GetRenderingCoordinator().GetMainCamera();
        const bool bSameSource = m_bHasPostSource && current.SourceCameraId == m_PostSourceCameraId;
        if (current.CameraId == 0 && current.SourceCameraId == 0 && !bSameSource)
        {
            return;
        }

        const auto* replacement = ResolveMainCameraPost(current);
        if (!replacement && !bUpdateSample)
        {
            return;
        }
        CameraProxy camera = current;
        const bool bRestored = RestoreAppliedSample(camera);
        if (!replacement && !m_bAccumulationSampleEnabled && !bRestored)
        {
            m_AppliedSample = {};
            return;
        }
        // CameraId を 0 にして SourceCameraId を保ち、TAA の履歴を切らない。
        camera.CameraId = 0;
        if (replacement)
        {
            camera.PostProcess = *replacement;
        }
        const auto mainCameraId = PublishCamera(camera, renderWorld);
        if (replacement)
        {
            m_PostMainCameraId = mainCameraId;
        }
    }

    void CameraDirector::BeginFrame([[maybe_unused]] Core::Rendering::RenderWorld& renderWorld)
    {
#if NORVES_BUILD_DEVELOPMENT
        if (m_bWrotePreviousCommit)
        {
            CheckExternalWrite(renderWorld, "after_commit");
        }
        m_bWarnedExternalWrite = false;
        RememberWriteCount(renderWorld);
        m_bWrotePreviousCommit = false;
#endif
    }

    void CameraDirector::SubmitGameCamera(const CameraProxy& proxy)
    {
        CameraProxy camera = proxy;
        // 据え置きの再提出は、受け取った時点で控えた入力に戻す。
        // 補間の目標、遷移の起点、次の起点となる m_LastOutput に Director が書いた値を持ち込まない。
        RestoreCameraInput(camera);
        m_GameCamera = camera;
        m_bGameCameraSubmitted = true;
        m_bHasGameCamera = true;
    }

    void CameraDirector::SubmitGameCameraImmediate(const CameraProxy& proxy, Core::Rendering::RenderWorld& renderWorld)
    {
        SubmitGameCamera(proxy);
        if (!m_Shots.empty() || IsBlending())
        {
            return;
        }
        ConsumeInputCutSerial(proxy.CutSerial);
        CameraProxy camera = m_GameCamera;
        camera.SequenceFrame = m_SequenceFrame;
#if NORVES_BUILD_DEVELOPMENT
        CheckExternalWrite(renderWorld, "before_immediate");
#endif
        WriteCamera(camera, renderWorld);
#if NORVES_BUILD_DEVELOPMENT
        RememberWriteCount(renderWorld);
#endif
    }

    ShotHandle CameraDirector::PushShot(const CameraShotState& state, const BlendSpec& blendIn)
    {
        // 採番が一周しても、無効値と使用中のハンドルを避ける。
        while (m_NextShotId == 0 || std::ranges::find(m_Shots, ShotHandle{m_NextShotId}, &Shot::Handle) != m_Shots.end())
        {
            ++m_NextShotId;
        }
        const bool bFromPassThrough = m_Shots.empty() && !IsBlending();
        CameraShotState shotState = state;
        RestoreCameraInput(shotState.Camera);
        Shot& shot = m_Shots.emplace_back();
        shot.Handle.Id = m_NextShotId++;
        shot.State = shotState;
        shot.Focus.Reset();
        BeginTransition(blendIn, bFromPassThrough);
        SyncShotOverride(blendIn, true);
        return shot.Handle;
    }

    bool CameraDirector::UpdateShot(ShotHandle handle, const CameraShotState& state)
    {
        const auto shot = std::ranges::find(m_Shots, handle, &Shot::Handle);
        if (shot == m_Shots.end())
        {
            return false;
        }
        const bool hadOverride = shot->State.bOverridePost;
        CameraShotState shotState = state;
        RestoreCameraInput(shotState.Camera);
        shot->State = shotState;
        // 上書きなしのままなら、ショット切り替えで始めた解除を続ける。
        if (shot->Handle == m_Shots.back().Handle && (hadOverride || state.bOverridePost))
        {
            SyncShotOverride({}, false);
        }
        return true;
    }

    bool CameraDirector::ReleaseShot(ShotHandle handle, const BlendSpec& blendOut)
    {
        const auto shot = std::ranges::find(m_Shots, handle, &Shot::Handle);
        if (shot == m_Shots.end())
        {
            return false;
        }
        const auto next = m_Shots.erase(shot);
        if (next == m_Shots.end())
        {
            BeginTransition(blendOut);
            SyncShotOverride(blendOut, true);
        }
        return true;
    }

    void CameraDirector::BeginTransition(const BlendSpec& spec, bool bFromPassThrough)
    {
        if (spec.IsCut())
        {
            Cut();
        }
        else if (m_bHasOutput && !bFromPassThrough)
        {
            m_Transition = {m_LastOutput, spec, 0.0, m_Shots.empty()};
        }
        else
        {
            m_Transition = {{}, spec, 0.0, m_Shots.empty(), true};
        }
    }

    void CameraDirector::Cut()
    {
        m_Transition = {};
        if (m_bCutSerialInitialized)
        {
            ++m_CutSerial;
        }
        else
        {
            ++m_PendingCutCount;
        }
    }

    void CameraDirector::SetSequenceFrame(uint64_t frame, float frameDurationSeconds)
    {
        m_SequenceFrame = frame;
        m_SequenceFrameDurationSeconds = frameDurationSeconds;
    }

    void CameraDirector::SetAccumulationSample(float projectionJitterNdcX, float projectionJitterNdcY)
    {
        m_SampleJitterNdcX = projectionJitterNdcX;
        m_SampleJitterNdcY = projectionJitterNdcY;
        m_bAccumulationSampleEnabled = true;
    }

    void CameraDirector::ClearAccumulationSample()
    {
        m_bAccumulationSampleEnabled = false;
    }

    CameraProxy CameraDirector::EvaluateShot(Shot& shot, float dt, bool bRepeatSequenceFrame)
    {
        const auto& state = shot.State;
        CameraProxy camera = state.Camera;
        // 手ぶれを評価した後に時刻を進めるため、累積中は初回の評価時刻を使い続ける。
        if (!bRepeatSequenceFrame)
        {
            shot.HandheldSampleSeconds = shot.TimeSeconds;
        }
        if (IsHandheldEnabled(state.Handheld))
        {
            ApplyHandheldOffset(camera, EvaluateHandheldNoise(state.Handheld, shot.HandheldSampleSeconds));
        }
        if (state.bDriveFocus)
        {
            camera.FocusDistance = shot.Focus.Update(state.Focus, m_FocusContext, camera, dt);
        }
        shot.TimeSeconds += dt;
        return camera;
    }

    void CameraDirector::ConsumeInputCutSerial(uint32_t input)
    {
        if (!m_bCutSerialInitialized)
        {
            m_CutSerial = input + m_PendingCutCount;
            m_PendingCutCount = 0;
            m_bCutSerialInitialized = true;
        }
        else if (m_bInputCutSerialKnown && input != m_LastInputCutSerial)
        {
            ++m_CutSerial;
        }
        m_LastInputCutSerial = input;
        m_bInputCutSerialKnown = true;
    }

    void CameraDirector::Commit(float unscaledDeltaSeconds, Core::Rendering::RenderWorld& renderWorld)
    {
        const bool bRepeatSequenceFrame = m_SequenceFrame != 0 && m_SequenceFrame == m_LastCommittedSequenceFrame;
        if (m_SequenceFrame != 0)
        {
            unscaledDeltaSeconds = bRepeatSequenceFrame ? 0.0f : m_SequenceFrameDurationSeconds;
            if (m_Shots.empty() && !m_bGameCameraSubmitted && m_bHasGameCamera)
            {
                m_bGameCameraSubmitted = true;
            }
        }
        m_LastCommittedSequenceFrame = m_SequenceFrame;

        // 連番中はレイヤーの遷移もカメラと同じ時間で進める。同じ番号の間は進めない。
        const float dt = std::isfinite(unscaledDeltaSeconds) && unscaledDeltaSeconds > 0.0f ? unscaledDeltaSeconds : 0.0f;
        if (m_PostProcessLayers)
        {
            m_PostProcessLayers->Advance(dt);
        }
        if (m_bGameCameraSubmitted)
        {
            ConsumeInputCutSerial(m_GameCamera.CutSerial);
        }
        if (IsBlending() && m_Transition.bFromGameCamera)
        {
            m_Transition.bFromGameCamera = false;
            if (m_bGameCameraSubmitted)
            {
                m_Transition.From = m_GameCamera;
            }
            else if (m_bHasOutput)
            {
                m_Transition.From = m_LastOutput;
            }
            else if (m_bHasGameCamera)
            {
                m_Transition.From = m_GameCamera;
            }
            else
            {
                m_Transition = {};
            }
        }

        const bool hasTarget = !m_Shots.empty() || m_bGameCameraSubmitted;
        m_bGameCameraSubmitted = false;
        const bool bCanReuseLastOutput = m_SequenceFrame != 0 && !m_bHasGameCamera && m_bHasOutput;
        if (!hasTarget && !IsBlending() && !bCanReuseLastOutput)
        {
#if NORVES_BUILD_DEVELOPMENT
            m_bWrotePreviousCommit = false;
            m_bExpectedValid = false;
#endif
            ApplyLayersToMainCamera(renderWorld);
            return;
        }

        if (IsBlending() && m_Shots.empty())
        {
            if (hasTarget)
            {
                m_Transition.bWaitingForGameCamera = false;
            }
            else if (!m_Transition.bWaitingForGameCamera)
            {
                // 提出が途切れたら、次の目標へは保持した出力から残り時間を使って復帰する。
                const float remaining = static_cast<float>(m_Transition.Spec.DurationSeconds - m_Transition.ElapsedSeconds);
                if (remaining > 0.0f)
                {
                    m_Transition.From = m_LastOutput;
                    m_Transition.Spec.DurationSeconds = remaining;
                    m_Transition.ElapsedSeconds = 0.0;
                    m_Transition.bWaitingForGameCamera = true;
                }
                else
                {
                    m_Transition = {};
                }
            }
        }
        if (hasTarget)
        {
            CameraProxy camera = m_Shots.empty() ? m_GameCamera : EvaluateShot(m_Shots.back(), dt, bRepeatSequenceFrame);
            const auto sourceId = m_bHasGameCamera ? m_GameCamera.SourceCameraId : camera.SourceCameraId;
            if (IsBlending())
            {
                m_Transition.ElapsedSeconds += dt;
                const auto& spec = m_Transition.Spec;
                if (m_Transition.ElapsedSeconds >= spec.DurationSeconds)
                {
                    m_Transition = {};
                }
                else
                {
                    const float t = static_cast<float>(m_Transition.ElapsedSeconds / spec.DurationSeconds);
                    camera = BlendCameraProxy(m_Transition.From, camera, EvaluateBlendCurve(spec.Curve, t));
                }
            }
            camera.SourceCameraId = sourceId;
            m_LastOutput = camera;
        }

        if (!m_bCutSerialInitialized)
        {
            m_CutSerial = m_PendingCutCount;
            m_PendingCutCount = 0;
            m_bCutSerialInitialized = true;
        }
        m_LastOutput.CutSerial = m_CutSerial;
        m_LastOutput.SequenceFrame = m_SequenceFrame;
#if NORVES_BUILD_DEVELOPMENT
        CheckExternalWrite(renderWorld, "before_commit");
#endif
        WriteCamera(m_LastOutput, renderWorld);
#if NORVES_BUILD_DEVELOPMENT
        RememberWriteCount(renderWorld);
        m_bWrotePreviousCommit = true;
#endif
        m_bHasOutput = true;
    }

    void CameraDirector::Reset()
    {
        // リセット前に渡したハンドルが直後のショットを指さないよう、採番は引き継ぐ。
        const uint32_t nextId = m_NextShotId;
        auto* layers = m_PostProcessLayers;
        const auto inputPost = m_InputPost;
        const auto appliedPost = m_AppliedPost;
        const auto postSourceCameraId = m_PostSourceCameraId;
        const auto postMainCameraId = m_PostMainCameraId;
        const bool bHasPostSource = m_bHasPostSource;
        // 主カメラを次の Commit で元に戻すため、書き込み済みの試料だけを引き継ぐ。
        const auto appliedSample = m_AppliedSample;
        *this = CameraDirector{};
        m_AppliedSample = appliedSample;
        m_NextShotId = nextId;
        m_PostProcessLayers = layers;
        m_InputPost = inputPost;
        m_AppliedPost = appliedPost;
        m_PostSourceCameraId = postSourceCameraId;
        m_PostMainCameraId = postMainCameraId;
        m_bHasPostSource = bHasPostSource;
        if (layers)
        {
            layers->ClearShotOverride(0.0f, Core::Rendering::PostProcessBlendCurve::Linear);
        }
    }
}
