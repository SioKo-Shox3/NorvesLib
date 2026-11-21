// ショットを重ね、描画へ渡すカメラをゲームスレッドで一本化する。
#include "Cinematic/CameraDirector.h"

#include "Cinematic/CameraBlend.h"
#include "Rendering/RenderWorld.h"
#include <algorithm>
#include <cmath>

#if NORVES_BUILD_DEVELOPMENT
#include "Logging/LogMacros.h"
#include "Rendering/RenderingCoordinator.h"
#include <bit>
#endif

namespace NorvesLib::Modules::Cinematic
{
    using Core::Rendering::CameraProxy;

#if NORVES_BUILD_DEVELOPMENT
    namespace
    {
        bool SameCameraFields(const CameraProxy& a, const CameraProxy& b)
        {
            // 同じ NaN を保持しただけのフレームでも誤って警告しないよう、各値のビットを比べる。
            const auto same = [](float x, float y) { return std::bit_cast<uint32_t>(x) == std::bit_cast<uint32_t>(y); };
            return same(a.PositionX, b.PositionX) && same(a.PositionY, b.PositionY) && same(a.PositionZ, b.PositionZ)
                && same(a.ForwardX, b.ForwardX) && same(a.ForwardY, b.ForwardY) && same(a.ForwardZ, b.ForwardZ)
                && same(a.UpX, b.UpX) && same(a.UpY, b.UpY) && same(a.UpZ, b.UpZ)
                && same(a.FieldOfView, b.FieldOfView) && same(a.FocusDistance, b.FocusDistance)
                && a.CutSerial == b.CutSerial;
        }
    }
#endif

    void CameraDirector::SubmitGameCamera(const CameraProxy& proxy)
    {
        m_GameCamera = proxy;
        m_bGameCameraSubmitted = true;
        m_bHasGameCamera = true;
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
    }

    void CameraDirector::Cut()
    {
        m_Transition = {};
        ++m_CutCount;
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
        const bool hasTarget = !m_Shots.empty() || m_bGameCameraSubmitted;
        m_bGameCameraSubmitted = false;
        if (!hasTarget && !IsBlending())
        {
#if NORVES_BUILD_DEVELOPMENT
            m_bWrotePreviousCommit = false;
#endif
            return;
        }

        if (IsBlending() && m_Shots.empty())
        {
            // 復帰の途中でも、ゲームカメラが届かなかったフレームは直前の出力と経過時間を保つ。
            m_Transition.bWaitingForGameCamera = !hasTarget;
        }
        if (!m_Transition.bWaitingForGameCamera)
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
            camera.CutSerial = (m_bHasGameCamera ? m_GameCamera.CutSerial : 0u) + m_CutCount;
            m_LastOutput = camera;
        }

#if NORVES_BUILD_DEVELOPMENT
        const auto& coordinator = renderWorld.GetRenderingCoordinator();
        if (m_bWrotePreviousCommit && !m_bWarnedExternalWrite && !SameCameraFields(coordinator.GetMainCamera(), m_CameraAfterWrite))
        {
            NORVES_LOG_WARNING("Cinematic", "CINEMATIC_DIRECTOR external_set_main_camera=1 Director の外から SetMainCamera が呼ばれました。");
            m_bWarnedExternalWrite = true;
        }
#endif
        renderWorld.SetMainCamera(m_LastOutput);
#if NORVES_BUILD_DEVELOPMENT
        m_CameraAfterWrite = coordinator.GetMainCamera();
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
