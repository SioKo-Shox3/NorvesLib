// ショットを重ね、描画へ渡すカメラをゲームスレッドで一本化する。
#include "Cinematic/CameraDirector.h"

#include "Cinematic/CameraBlend.h"
#include "Rendering/RenderWorld.h"
#include <algorithm>
#include <cmath>

#if NORVES_BUILD_DEVELOPMENT
#include "Logging/LogMacros.h"
#include "Rendering/RenderingCoordinator.h"
#include <cstring>
#include <type_traits>
#endif

namespace NorvesLib::Modules::Cinematic
{
    using Core::Rendering::CameraProxy;

#if NORVES_BUILD_DEVELOPMENT
    static_assert(std::is_trivially_copyable_v<CameraProxy>);

    void CameraDirector::CheckExternalWrite(const CameraProxy& mainCamera, const char* order)
    {
        if (m_bExpectedValid && !m_bWarnedExternalWrite && std::memcmp(m_ExpectedMainCamera, &mainCamera, sizeof(mainCamera)) != 0)
        {
            NORVES_LOG_WARNING("Cinematic", "CINEMATIC_DIRECTOR external_set_main_camera=1 order=%s 同じフレームに Director の外からも SetMainCamera が呼ばれました。", order);
            m_bWarnedExternalWrite = true;
        }
    }

    void CameraDirector::RememberMainCamera(const CameraProxy& mainCamera)
    {
        std::memcpy(m_ExpectedMainCamera, &mainCamera, sizeof(mainCamera));
        m_bExpectedValid = true;
    }
#endif

    void CameraDirector::BeginFrame([[maybe_unused]] Core::Rendering::RenderWorld& renderWorld)
    {
#if NORVES_BUILD_DEVELOPMENT
        const auto& mainCamera = renderWorld.GetRenderingCoordinator().GetMainCamera();
        if (m_bWrotePreviousCommit)
        {
            CheckExternalWrite(mainCamera, "after_commit");
        }
        RememberMainCamera(mainCamera);
        m_bWrotePreviousCommit = false;
#endif
    }

    void CameraDirector::SubmitGameCamera(const CameraProxy& proxy)
    {
        m_GameCamera = proxy;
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
#if NORVES_BUILD_DEVELOPMENT
        CheckExternalWrite(renderWorld.GetRenderingCoordinator().GetMainCamera(), "before_immediate");
#endif
        renderWorld.SetMainCamera(proxy);
#if NORVES_BUILD_DEVELOPMENT
        RememberMainCamera(renderWorld.GetRenderingCoordinator().GetMainCamera());
#endif
    }

    ShotHandle CameraDirector::PushShot(const CameraShotState& state, const BlendSpec& blendIn)
    {
        // 採番が一周しても、無効値と使用中のハンドルを避ける。
        while (m_NextShotId == 0 || std::ranges::find(m_Shots, ShotHandle{m_NextShotId}, &Shot::Handle) != m_Shots.end())
        {
            ++m_NextShotId;
        }
        Shot& shot = m_Shots.emplace_back();
        shot.Handle.Id = m_NextShotId++;
        shot.State = state;
        shot.Focus.Reset();
        BeginTransition(blendIn);
        return shot.Handle;
    }

    bool CameraDirector::UpdateShot(ShotHandle handle, const CameraShotState& state)
    {
        const auto shot = std::ranges::find(m_Shots, handle, &Shot::Handle);
        if (shot == m_Shots.end())
        {
            return false;
        }
        shot->State = state;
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
        }
        return true;
    }

    void CameraDirector::BeginTransition(const BlendSpec& spec)
    {
        if (spec.IsCut())
        {
            Cut();
        }
        else if (m_bHasOutput)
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
        ++m_CutSerial;
        m_bCutSerialInitialized = true;
    }

    CameraProxy CameraDirector::EvaluateShot(Shot& shot, float dt)
    {
        const auto& state = shot.State;
        CameraProxy camera = state.Camera;
        if (IsHandheldEnabled(state.Handheld))
        {
            ApplyHandheldOffset(camera, EvaluateHandheldNoise(state.Handheld, shot.TimeSeconds));
        }
        if (state.bDriveFocus)
        {
            camera.FocusDistance = shot.Focus.Update(state.Focus, m_FocusContext, camera, dt);
        }
        shot.TimeSeconds += dt;
        return camera;
    }

    void CameraDirector::Commit(float unscaledDeltaSeconds, Core::Rendering::RenderWorld& renderWorld)
    {
        if (m_bGameCameraSubmitted)
        {
            const uint32_t input = m_GameCamera.CutSerial;
            if (!m_bCutSerialInitialized)
            {
                m_CutSerial = input;
            }
            else if (m_bInputCutSerialKnown && input != m_LastInputCutSerial)
            {
                ++m_CutSerial;
            }
            m_LastInputCutSerial = input;
            m_bInputCutSerialKnown = true;
        }
        if (IsBlending() && m_Transition.bFromGameCamera)
        {
            if (m_bHasGameCamera)
            {
                m_Transition.From = m_GameCamera;
                m_Transition.bFromGameCamera = false;
            }
            else
            {
                m_Transition = {};
            }
        }

        const bool hasTarget = !m_Shots.empty() || m_bGameCameraSubmitted;
        m_bGameCameraSubmitted = false;
        if (!hasTarget && !IsBlending())
        {
#if NORVES_BUILD_DEVELOPMENT
            m_bWrotePreviousCommit = false;
            m_bExpectedValid = false;
#endif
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
            const float dt = std::isfinite(unscaledDeltaSeconds) && unscaledDeltaSeconds > 0.0f ? unscaledDeltaSeconds : 0.0f;
            CameraProxy camera = m_Shots.empty() ? m_GameCamera : EvaluateShot(m_Shots.back(), dt);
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

#if NORVES_BUILD_DEVELOPMENT
        const auto& coordinator = renderWorld.GetRenderingCoordinator();
        CheckExternalWrite(coordinator.GetMainCamera(), "before_commit");
#endif
        m_LastOutput.CutSerial = m_CutSerial;
        renderWorld.SetMainCamera(m_LastOutput);
        m_bCutSerialInitialized = true;
#if NORVES_BUILD_DEVELOPMENT
        RememberMainCamera(coordinator.GetMainCamera());
        m_bWrotePreviousCommit = true;
#endif
        m_bHasOutput = true;
    }

    void CameraDirector::Reset()
    {
        // リセット前に渡したハンドルが直後のショットを指さないよう、採番は引き継ぐ。
        const uint32_t nextId = m_NextShotId;
        *this = CameraDirector{};
        m_NextShotId = nextId;
    }
}
