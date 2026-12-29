// アクターとシーンの状態を書いた後で、演出カメラの注視対象とショットを更新する。
#include "Cinematic/CutsceneFrameWriter.h"

#include "Cinematic/ActorBinding.h"
#include "Cinematic/CameraBlend.h"
#include "Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT
#include "Logging/LogMacros.h"
#endif

namespace NorvesLib::Modules::Cinematic
{
    void CutsceneFrameWriter::BeginPreparingFade(ICutsceneHost& host, const BlendSpec& fadeIn)
    {
        if (HasCameraShot())
        {
            return;
        }
        CameraShotState state;
        state.Camera = host.GetCurrentCamera();
        auto& framing = state.Camera.Cinematic.Framing;
        framing.FadeAmount = 1.0f;
        for (float& component : framing.FadeColor)
        {
            component = 0.0f;
        }
        m_Shot = host.PushShot(state, fadeIn);
        m_bPreparingFade = HasCameraShot();
        m_PreparingFade = fadeIn;
    }

    void CutsceneFrameWriter::Write(ICutsceneHost& host, const Timeline& timeline, const EvaluatedFrame& frame,
                                    const ActorBinding& actors, bool bDiscontinuity, bool bKeepShotWhenInactive)
    {
        m_ActorWriteOrder.clear();
        for (size_t i = 0; i < frame.Actors.size(); ++i)
        {
            const auto handle = actors.GetUsableHandle(static_cast<int32_t>(i));
            if (handle.IsValid())
            {
                m_ActorWriteOrder.push_back({i, handle, host.GetActorDepth(handle)});
            }
        }

        // 浅いアクターから書き、同じ深さではタイムラインの登録順を保つ。
        for (size_t i = 1; i < m_ActorWriteOrder.size(); ++i)
        {
            const auto entry = m_ActorWriteOrder[i];
            size_t position = i;
            while (position > 0 && m_ActorWriteOrder[position - 1].Depth > entry.Depth)
            {
                m_ActorWriteOrder[position] = m_ActorWriteOrder[position - 1];
                --position;
            }
            m_ActorWriteOrder[position] = entry;
        }
        for (const auto& entry : m_ActorWriteOrder)
        {
            host.ApplyActorFrame(entry.Handle, frame.Actors[entry.Index]);
        }
        host.OnActorFramesWritten();
        host.ApplyEnv(frame.Env);
        host.ApplyPost(timeline, frame.Post);
        host.ApplySubtitles(timeline, frame.Subtitles);
        host.ApplyVideo(timeline, frame.Video);

        const auto& camera = frame.Camera;
        if (!camera.bActive)
        {
            if (!bKeepShotWhenInactive)
            {
                ReleaseCamera(host, m_bPreparingFade ? m_PreparingFade : BlendSpec{});
            }
            return;
        }
        CameraShotState state = camera.Shot;
        host.ResolveCameraActors(camera, actors.GetUsableHandle(camera.LookAtActorIndex),
                                 actors.GetUsableHandle(camera.FocusActorIndex), state);
        if (camera.bBlendPending)
        {
            EvaluatedCamera from{};
            from.LookAtActorIndex = camera.BlendFromLookAtActorIndex;
            from.LookAtOffset = camera.BlendFromLookAtOffset;
            from.bLookAtPending = camera.bBlendFromLookAtPending;

            CameraShotState fromState{};
            fromState.Camera = camera.BlendFromCamera;
            host.ResolveCameraActors(from, actors.GetUsableHandle(from.LookAtActorIndex), {}, fromState);
            state.Camera = BlendCameraProxy(fromState.Camera, state.Camera, camera.BlendWeight);
        }
        if (!HasCameraShot())
        {
            BlendSpec blendIn;
            if (!bDiscontinuity && camera.BlendFromShotIndex < 0 && camera.BlendWeight < 1.0f)
            {
                const auto& blend = timeline.Tracks[camera.TrackIndex].Camera.Shots[camera.ShotIndex].BlendIn;
                blendIn.DurationSeconds = static_cast<float>(TimelineTicksToSeconds(blend.Duration));
                blendIn.Curve = blend.Curve;
            }
            m_Shot = host.PushShot(state, blendIn);
        }
        else
        {
            if (!host.UpdateShot(m_Shot, state))
            {
#if NORVES_BUILD_DEVELOPMENT
                NORVES_LOG_WARNING("Cinematic", "CUTSCENE_CAMERA shot_lost=1 id=%u カメラショットを失いました。", m_Shot.Id);
#endif
                Reset();
                return;
            }
            const bool bSameTrack = camera.TrackIndex == m_LastTrackIndex;
            const bool bChangedShot = !bSameTrack || camera.ShotIndex != m_LastShotIndex;
            const bool bBlendsFromLast = bSameTrack && camera.BlendFromShotIndex == m_LastShotIndex && camera.BlendWeight < 1.0f;
            if (m_bPreparingFade || bDiscontinuity || (bChangedShot && !bBlendsFromLast))
            {
                host.Cut();
            }
            m_bPreparingFade = false;
        }
        m_LastTrackIndex = camera.TrackIndex;
        m_LastShotIndex = camera.ShotIndex;
    }

    bool CutsceneFrameWriter::ReleaseCamera(ICutsceneHost& host, const BlendSpec& blendOut)
    {
        if (!HasCameraShot())
            return false;
        const bool released = host.ReleaseShot(m_Shot, blendOut);
        Reset();
        return released;
    }

    void CutsceneFrameWriter::Reset()
    {
        m_Shot = {};
        m_PreparingFade = {};
        m_bPreparingFade = false;
        m_LastTrackIndex = -1;
        m_LastShotIndex = -1;
    }
} // namespace NorvesLib::Modules::Cinematic
