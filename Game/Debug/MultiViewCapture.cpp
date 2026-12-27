#include "Debug/MultiViewCapture.h"

#include "Debug/CapturedFramePng.h"
#include "Scenes/SceneViewSwitch.h"

#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Rendering/FrameCaptureHdrWriter.h"
#include "Core/Public/Rendering/FrameCaptureTypes.h"
#include "Core/Public/Rendering/RenderWorld.h"

#if NORVES_BUILD_DEVELOPMENT
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/Math/HalfFloat.h"
#include "Core/Public/Platform/PlatformFile.h"
#include "Core/Public/Rendering/AutoExposure.h"
#include "Core/Public/Rendering/DebugDrawQueue.h"
#include "Core/Public/Rendering/ExrImageWriter.h"
#include "Core/Public/Rendering/PathTracingCamera.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#endif

namespace Game::Debug
{
    namespace
    {
        using NorvesLib::Core::Container::String;
        using NorvesLib::Core::Container::VariableArray;

        // 撮影を要求してから結果が戻るまで待つ描画フレーム数の上限（--capture-png と同じ）。
        constexpr uint64_t kResultTimeoutRenderedFrames = 120;
        // 視点の切り替えを頼んでから GameMode が受けるまで待つ描画フレーム数の上限
        constexpr uint64_t kSwitchTimeoutRenderedFrames = 120;

#if NORVES_BUILD_DEVELOPMENT
        namespace Rendering = NorvesLib::Core::Rendering;
        namespace Platform = NorvesLib::Core::Platform;

        constexpr uint64_t kSessionSourceCameraId = 0x4341505345535331ULL; // 「CAPSESS1」

        bool MoveSessionAovFile(const String& source, const String& destination)
        {
            if (source.empty())
            {
                return true;
            }

            if (!Platform::DeleteFileIfExists(destination).bSuccess ||
                !Platform::RenameFileNoReplace(source, destination).bSuccess)
            {
                LOG_ERROR("CAPTURE_SESSION AOV のファイル名を変更できません source=%s destination=%s",
                          source.c_str(), destination.c_str());
                return false;
            }
            return true;
        }
#endif
    } // namespace

    void MultiViewCapture::Configure(const VariableArray<String>& viewNames, const String& outputDirectory,
                                     uint64_t settledRenderedFrames, uint64_t viewSettleRenderedFrames,
                                     Game::Scenes::SceneViewSwitch* pViewSwitch)
    {
#if NORVES_BUILD_DEVELOPMENT
        RestoreDebugDraw();
        m_SessionStages.clear();
#endif
        m_ViewNames = viewNames;
        m_OutputDirectory = outputDirectory;
        m_Settle.Reset(settledRenderedFrames);
        m_ViewSettleRenderedFrames = viewSettleRenderedFrames;
        m_pViewSwitch = pViewSwitch;
        m_Phase = Phase::Settling;
        m_ViewIndex = 0;
        m_WaitStartRenderedFrame = 0;
    }

    bool MultiViewCapture::ConfigureSession(
        const NorvesLib::Core::Rendering::CaptureSessionPlan& plan, const String& sceneId, const String& sessionPath,
        const VariableArray<String>& arguments, Game::Scenes::SceneViewSwitch* pViewSwitch)
    {
#if NORVES_BUILD_DEVELOPMENT
        if (plan.Frames.empty())
        {
            LOG_ERROR("CAPTURE_SESSION 撮影するフレームがありません");
            return false;
        }
        const auto directory = Platform::CreateDirectories(plan.OutputDirectory);
        if (!directory.bSuccess)
        {
            LOG_ERROR("CAPTURE_SESSION 出力先を作成できません dir=%s error=%u",
                      plan.OutputDirectory.c_str(), directory.NativeError);
            return false;
        }

        Configure({}, plan.OutputDirectory, plan.SettleRenderedFrames, plan.ViewSettleRenderedFrames, pViewSwitch);
        // 読み込み中のフレームがなくても、最初に準備が整った描画を基準に待ち時間を数える。
        m_Settle.RestartAfterMove(0, 0);
        m_SessionPlan = plan;
        m_SessionInfo = {sceneId, sessionPath, arguments, "raster", {}};
        m_SessionAovExport = Rendering::MakeCaptureSessionAovExportOptions(plan);
        m_SessionRecords.clear();
        m_SessionStageIndex = 0;
        m_bSessionPoseChanged = plan.Frames.front().bHasPose;
        m_bSessionRequested = false;
        m_bWarnedAutoExposure = false;

        Rendering::FrameCaptureRequest request;
        request.SourceKind = Rendering::FrameCaptureSourceKind::BackBuffer;
        request.bIncludeAov = m_SessionAovExport.IsAnyRequested();
        m_SessionStages.push_back({request, &MultiViewCapture::SaveSessionMainResult});
        return true;
#else
        return false;
#endif
    }

#if NORVES_BUILD_DEVELOPMENT
    void MultiViewCapture::SetSessionPathTracing(Rendering::PathTracingDebugOutput debugOutput)
    {
        using Rendering::PathTracingDebugOutput;

        m_SessionPathTracingDebugOutput = debugOutput;
        m_SessionInfo.Renderer = "path-tracing";
        m_SessionStages.front().Request.MinimumPathTracingSamples = m_SessionPlan.MinimumPathTracingSamples;
        m_SessionStages.resize(1);
        m_SessionInfo.PathTracingDebugOutput.clear();
        if (debugOutput == PathTracingDebugOutput::HitDistance || debugOutput == PathTracingDebugOutput::ShadingNormal)
        {
            m_SessionInfo.PathTracingDebugOutput =
                debugOutput == PathTracingDebugOutput::HitDistance ? "hit-distance" : "shading-normal";
            Rendering::FrameCaptureRequest request;
            request.SourceKind = Rendering::FrameCaptureSourceKind::SceneColor;
            request.MinimumPathTracingSamples = m_SessionPlan.MinimumPathTracingSamples;
            m_SessionStages.push_back({request, &MultiViewCapture::SaveSessionPathTracingResult});
        }
    }
#endif

    bool MultiViewCapture::IsSessionEnabled() const
    {
#if NORVES_BUILD_DEVELOPMENT
        return !m_SessionStages.empty();
#else
        return false;
#endif
    }

    bool MultiViewCapture::IsFreezingSimulation() const
    {
#if NORVES_BUILD_DEVELOPMENT
        return IsSessionEnabled() && m_bSessionRequested && m_Phase != Phase::Done && m_Phase != Phase::Failed;
#else
        return false;
#endif
    }

    void MultiViewCapture::Fail(const char* reason)
    {
#if NORVES_BUILD_DEVELOPMENT
        if (IsSessionEnabled())
        {
            LOG_ERROR("CAPTURE_SESSION failed frame=%u reason=%s", m_SessionPlan.Frames[m_ViewIndex].Frame, reason);
            RestoreDebugDraw();
        }
        else
#endif
        {
            const char* viewName = m_ViewIndex < m_ViewNames.size() ? m_ViewNames[m_ViewIndex].c_str() : "";
            LOG_ERROR_F("CAPTURE_VIEWS failed view=%s reason=%s", viewName, reason);
        }
        m_Phase = Phase::Failed;
        if (NorvesLib::Core::Engine::GEngine)
        {
            NorvesLib::Core::Engine::GEngine->RequestExit(1);
        }
    }

    void MultiViewCapture::OnPreRender(NorvesLib::Core::Rendering::RenderWorld& renderWorld, bool bOtherPending)
    {
#if NORVES_BUILD_DEVELOPMENT
        if (IsSessionEnabled() && m_Phase != Phase::Done && m_Phase != Phase::Failed && renderWorld.IsInitialized())
        {
            ApplySessionCamera(renderWorld);
        }
#endif
        if (!IsEnabled() || m_Phase != Phase::Settling || !renderWorld.IsInitialized())
        {
            return;
        }
        m_Settle.OnPreRender(renderWorld, bOtherPending);
    }

    void MultiViewCapture::OnPostRender(NorvesLib::Core::Rendering::RenderWorld& renderWorld, bool bOtherPending)
    {
        if (!IsEnabled() || m_Phase == Phase::Done || m_Phase == Phase::Failed || !renderWorld.IsInitialized())
        {
            return;
        }

        const uint64_t renderedFrameCount = renderWorld.GetRenderedFrameCount();
#if NORVES_BUILD_DEVELOPMENT
        if (IsSessionEnabled())
        {
            OnPostRenderSession(renderWorld, bOtherPending, renderedFrameCount);
            return;
        }
#endif
        const String& viewName = m_ViewNames[m_ViewIndex];

        if (m_Phase == Phase::WaitingSwitch)
        {
            if (m_pViewSwitch->GetState() == Game::Scenes::SceneViewSwitch::State::Failed)
            {
                Fail("view_switch_rejected");
                return;
            }
            if (m_pViewSwitch->GetState() != Game::Scenes::SceneViewSwitch::State::Applied)
            {
                if (renderedFrameCount - m_WaitStartRenderedFrame > kSwitchTimeoutRenderedFrames)
                {
                    Fail("view_switch_timeout");
                }
                return;
            }
            // 置き直した。ストリーミングが追いつくまで待ってから、基準を探し直す。
            m_Phase = Phase::Settling;
            m_Settle.RestartAfterMove(renderedFrameCount, m_ViewSettleRenderedFrames);
            LOG_INFO_F("CAPTURE_VIEWS view=%s switched rendered=%llu", viewName.c_str(),
                       static_cast<unsigned long long>(renderedFrameCount));
            return;
        }

        if (m_Phase == Phase::Settling)
        {
            if (!m_Settle.OnPostRender(renderWorld, bOtherPending, renderedFrameCount, "CAPTURE_VIEWS", viewName.c_str()))
            {
                return;
            }

            NorvesLib::Core::Rendering::FrameCaptureRequest request;
            request.SourceKind = NorvesLib::Core::Rendering::FrameCaptureSourceKind::BackBuffer;
            request.bIncludeSceneColor = m_bCaptureHdr;
            request.bIncludeAov = m_bCaptureAov;
            request.bIncludeAtmosphere = m_bCaptureAtmosphere;
            request.bIncludeClouds = m_bCaptureClouds;
            if (!renderWorld.RequestFrameCapture(request).IsAccepted())
            {
                Fail("capture_request_rejected");
                return;
            }
            m_Phase = Phase::WaitingResult;
            m_WaitStartRenderedFrame = renderedFrameCount;
            LOG_INFO_F("CAPTURE_VIEWS view=%s requested rendered=%llu", viewName.c_str(),
                       static_cast<unsigned long long>(renderedFrameCount));
            return;
        }

        // Phase::WaitingResult
        NorvesLib::Core::Rendering::CapturedFrame capturedFrame;
        if (!renderWorld.TryConsumeCapturedFrame(capturedFrame))
        {
            if (renderedFrameCount - m_WaitStartRenderedFrame > kResultTimeoutRenderedFrames)
            {
                Fail("no_capture_result");
            }
            return;
        }
        const String path = m_OutputDirectory + TEXT("/") + viewName + TEXT(".png");
        String writtenPath;
        if (!SaveCapturedFrameImage(capturedFrame, path, &writtenPath))
        {
            LOG_ERROR_F("CAPTURE_VIEWS save failed status=%u format=%u width=%u height=%u path=%s",
                        static_cast<unsigned int>(capturedFrame.Status), static_cast<unsigned int>(capturedFrame.Format),
                        capturedFrame.Width, capturedFrame.Height, writtenPath.c_str());
            Fail("save_failed");
            return;
        }
        LOG_INFO_F("CAPTURE_VIEWS view=%s saved frame=%llu width=%u height=%u path=%s", viewName.c_str(),
                   static_cast<unsigned long long>(capturedFrame.FrameNumber), capturedFrame.Width,
                   capturedFrame.Height, writtenPath.c_str());
        if (m_bCaptureHdr)
        {
            if (!NorvesLib::Core::Rendering::SaveCapturedSceneColorHdr(capturedFrame, path))
            {
                LOG_ERROR_F("CAPTURE_VIEWS view=%s hdr save failed scene_color=%d format=%u", viewName.c_str(),
                            capturedFrame.SceneColor.bValid ? 1 : 0,
                            static_cast<unsigned int>(capturedFrame.SceneColor.Format));
                Fail("hdr_save_failed");
                return;
            }
            LOG_INFO_F("CAPTURE_VIEWS view=%s hdr saved width=%u height=%u pre_exposure=%g", viewName.c_str(),
                       capturedFrame.SceneColor.Width, capturedFrame.SceneColor.Height,
                       static_cast<double>(capturedFrame.SceneColor.PreExposure));
        }
        if (m_bCaptureAov)
        {
            if (!NorvesLib::Core::Rendering::SaveCapturedAov(capturedFrame, path, &m_AovExport))
            {
                LOG_ERROR_F("CAPTURE_VIEWS view=%s aov save failed aov=%d", viewName.c_str(),
                            capturedFrame.Aov.bValid ? 1 : 0);
                Fail("aov_save_failed");
                return;
            }
            LOG_INFO_F("CAPTURE_VIEWS view=%s aov saved width=%u height=%u", viewName.c_str(),
                       capturedFrame.Aov.Surface.Width, capturedFrame.Aov.Surface.Height);
        }
        if (m_bCaptureAtmosphere)
        {
            if (!NorvesLib::Core::Rendering::SaveCapturedAtmosphere(capturedFrame, path))
            {
                LOG_ERROR_F("CAPTURE_VIEWS view=%s atmosphere save failed atmosphere=%d", viewName.c_str(),
                            capturedFrame.Atmosphere.bValid ? 1 : 0);
                Fail("atmosphere_save_failed");
                return;
            }
            LOG_INFO_F("CAPTURE_VIEWS view=%s atmosphere saved rays=%u", viewName.c_str(),
                       capturedFrame.Atmosphere.Info.RayCount);
        }
        if (m_bCaptureClouds)
        {
            if (!NorvesLib::Core::Rendering::SaveCapturedClouds(capturedFrame, path))
            {
                LOG_ERROR_F("CAPTURE_VIEWS view=%s cloud save failed clouds=%d", viewName.c_str(),
                            capturedFrame.Clouds.bValid ? 1 : 0);
                Fail("cloud_save_failed");
                return;
            }
            LOG_INFO_F("CAPTURE_VIEWS view=%s clouds saved rays=%u", viewName.c_str(), capturedFrame.Clouds.Info.RayCount);
            if (m_bCaptureCloudOpacity)
            {
                if (!NorvesLib::Core::Rendering::SaveCapturedCloudOpacity(capturedFrame, path))
                {
                    LOG_ERROR_F("CAPTURE_VIEWS view=%s cloud opacity save failed opacity=%d", viewName.c_str(),
                                capturedFrame.Clouds.bOpacityValid ? 1 : 0);
                    Fail("cloud_opacity_save_failed");
                    return;
                }
                LOG_INFO_F("CAPTURE_VIEWS view=%s cloud opacity saved width=%u height=%u", viewName.c_str(),
                           capturedFrame.Clouds.Opacity.Width, capturedFrame.Clouds.Opacity.Height);
            }
        }

        ++m_ViewIndex;
        if (m_ViewIndex >= m_ViewNames.size())
        {
            m_Phase = Phase::Done;
            LOG_INFO_F("CAPTURE_VIEWS done views=%zu", m_ViewNames.size());
            if (NorvesLib::Core::Engine::GEngine)
            {
                NorvesLib::Core::Engine::GEngine->RequestExit(0);
            }
            return;
        }
        if (m_pViewSwitch == nullptr)
        {
            Fail("view_switch_unavailable");
            return;
        }
        m_pViewSwitch->Request(m_ViewNames[m_ViewIndex]);
        m_Phase = Phase::WaitingSwitch;
        m_WaitStartRenderedFrame = renderedFrameCount;
        LOG_INFO_F("CAPTURE_VIEWS view=%s switch requested rendered=%llu", m_ViewNames[m_ViewIndex].c_str(),
                   static_cast<unsigned long long>(renderedFrameCount));
    }

#if NORVES_BUILD_DEVELOPMENT
    void MultiViewCapture::ApplySessionCamera(Rendering::RenderWorld& renderWorld)
    {
        const auto& current = renderWorld.GetRenderingCoordinator().GetMainCamera();
        if (current.SourceCameraId != kSessionSourceCameraId)
        {
            m_SessionSceneCamera = current;
        }

        auto proxy = m_SessionSceneCamera;
        const auto& frame = m_SessionPlan.Frames[m_ViewIndex];
        if (frame.bHasPose)
        {
            const auto& pose = frame.Pose;
            if (m_bSessionPoseChanged)
            {
                m_SessionCutSerial = std::max(m_SessionCutSerial, proxy.CutSerial) + 1u;
                m_bSessionPoseChanged = false;
            }
            proxy.PositionX = pose.Position[0];
            proxy.PositionY = pose.Position[1];
            proxy.PositionZ = pose.Position[2];
            proxy.ForwardX = pose.Forward[0];
            proxy.ForwardY = pose.Forward[1];
            proxy.ForwardZ = pose.Forward[2];
            proxy.UpX = pose.Up[0];
            proxy.UpY = pose.Up[1];
            proxy.UpZ = pose.Up[2];
            proxy.RightX = pose.Right[0];
            proxy.RightY = pose.Right[1];
            proxy.RightZ = pose.Right[2];
            proxy.CutSerial = m_SessionCutSerial;
            proxy.Projection = Rendering::ProjectionType::Perspective;
            proxy.FieldOfView = pose.FieldOfViewDegrees;
            proxy.NearPlane = pose.NearPlane;
            proxy.FarPlane = pose.FarPlane;
            // 焦点距離を既定の 0 に戻し、計画の垂直画角を使う。
            proxy.Cinematic.Lens = {};
            if (pose.bHasAperture)
            {
                proxy.Aperture = pose.Aperture;
            }
            if (pose.bHasFocus)
            {
                proxy.FocusDistance = pose.FocusDistance;
            }
        }

        if (m_SessionPlan.bHasExposureEv100)
        {
            proxy.EV100 = m_SessionPlan.ExposureEv100;
            proxy.Exposure = Rendering::AutoExposurePreExposureFromEV100(proxy.EV100);
            proxy.PreExposure = proxy.Exposure;
            proxy.InvPreExposure = 1.0f / proxy.PreExposure;
        }
        else if (proxy.ExposureMode == Rendering::CameraExposureMode::Auto && !m_bWarnedAutoExposure)
        {
            LOG_WARNING("CAPTURE_SESSION exposure=auto_to_manual ev100=%g", static_cast<double>(proxy.EV100));
            m_bWarnedAutoExposure = true;
        }
        proxy.AntiAliasing = Rendering::CameraAntiAliasingMode::FXAA;
        proxy.ExposureMode = Rendering::CameraExposureMode::Manual;
        proxy.SourceCameraId = kSessionSourceCameraId;
        renderWorld.SetMainCamera(proxy);

        auto& debugDraw = NorvesLib::Core::GEngine.GetDebugDraw();
        m_bRestoreDebugDraw |= !debugDraw.IsSuppressed();
        debugDraw.SetSuppressed(true);
    }

    void MultiViewCapture::RestoreDebugDraw()
    {
        if (m_bRestoreDebugDraw)
        {
            NorvesLib::Core::GEngine.GetDebugDraw().SetSuppressed(false);
            m_bRestoreDebugDraw = false;
        }
    }

    void MultiViewCapture::OnPostRenderSession(Rendering::RenderWorld& renderWorld, bool bOtherPending,
                                               uint64_t renderedFrameCount)
    {
        const auto& frame = m_SessionPlan.Frames[m_ViewIndex];
        if (m_Phase == Phase::WaitingSwitch)
        {
            const auto state = m_pViewSwitch->GetState();
            if (state == Game::Scenes::SceneViewSwitch::State::Applied)
            {
                m_Phase = Phase::Settling;
                m_Settle.RestartAfterMove(renderedFrameCount, m_ViewSettleRenderedFrames);
            }
            else if (state == Game::Scenes::SceneViewSwitch::State::Failed)
            {
                Fail("view_switch_rejected");
            }
            else if (renderedFrameCount - m_WaitStartRenderedFrame > kSwitchTimeoutRenderedFrames)
            {
                Fail("view_switch_timeout");
            }
            return;
        }

        if (m_Phase == Phase::Settling)
        {
            const String stem = Rendering::FormatCaptureSessionFrameStem(frame.Frame);
            if (!m_Settle.OnPostRender(renderWorld, bOtherPending, renderedFrameCount, "CAPTURE_SESSION", stem.c_str()))
            {
                return;
            }
            m_Phase = Phase::RequestingSessionStage;
        }
        if (m_Phase == Phase::RequestingSessionStage)
        {
            RequestSessionStage(renderWorld, renderedFrameCount);
            return;
        }

        const auto& stage = m_SessionStages[m_SessionStageIndex];
        Rendering::CapturedFrame capturedFrame;
        if (!renderWorld.TryConsumeCapturedFrame(capturedFrame))
        {
            // 1 描画につき 1 試料から累積する場合も、読み戻しには従来と同じ余裕を残す。
            const uint64_t timeout = stage.Request.MinimumPathTracingSamples + kResultTimeoutRenderedFrames;
            if (renderedFrameCount - m_WaitStartRenderedFrame > timeout)
            {
                Fail("no_capture_result");
            }
            return;
        }
        if (!(this->*stage.SaveResult)(capturedFrame))
        {
            return;
        }
        if (stage.Request.MinimumPathTracingSamples != 0)
        {
            m_SessionRecord.PathTracingSamples = capturedFrame.PathTracingSampleCount;
        }

        ++m_SessionStageIndex;
        if (m_SessionStageIndex < m_SessionStages.size())
        {
            m_Phase = Phase::RequestingSessionStage;
            return;
        }

        LOG_INFO("CAPTURE_SESSION frame=%u stem=%s saved width=%u height=%u files=%zu",
                 frame.Frame, m_SessionRecord.Stem.c_str(), m_SessionRecord.Width, m_SessionRecord.Height,
                 m_SessionRecord.Files.size());
        m_SessionRecords.push_back(std::move(m_SessionRecord));
        AdvanceSessionFrame(renderedFrameCount);
    }

    void MultiViewCapture::RequestSessionStage(Rendering::RenderWorld& renderWorld, uint64_t renderedFrameCount)
    {
        if (!renderWorld.RequestFrameCapture(m_SessionStages[m_SessionStageIndex].Request).IsAccepted())
        {
            Fail("capture_request_rejected");
            return;
        }

        if (m_SessionStageIndex == 0)
        {
            const auto& frame = m_SessionPlan.Frames[m_ViewIndex];
            const auto& coordinator = renderWorld.GetRenderingCoordinator();
            Rendering::CameraProxy camera;
            Rendering::ViewportRect pixelRect;
            uint32_t renderWidth = 0;
            uint32_t renderHeight = 0;
            // 描画と同じ主ビューポートの画素矩形で投影を確定したカメラを取得する。
            if (!coordinator.ResolvePrimarySceneViewport(nullptr, camera, pixelRect, renderWidth, renderHeight))
            {
                // 描画可能なシーンビューポートがなければ、主カメラを計画の縦横比で解決する。
                camera = coordinator.GetMainCamera();
                camera.AspectRatio = static_cast<float>(m_SessionPlan.Width) / static_cast<float>(m_SessionPlan.Height);
                Rendering::ResolveCameraLens(camera, camera.AspectRatio);
            }
            m_SessionRecord = {
                .Frame = frame.Frame,
                .Stem = Rendering::FormatCaptureSessionFrameStem(frame.Frame),
                .ViewName = frame.ViewName,
                .Position = {camera.PositionX, camera.PositionY, camera.PositionZ},
                .Forward = {camera.ForwardX, camera.ForwardY, camera.ForwardZ},
                .Up = {camera.UpX, camera.UpY, camera.UpZ},
                .Right = {camera.RightX, camera.RightY, camera.RightZ},
                .FieldOfViewDegrees = camera.FieldOfView,
                .AspectRatio = camera.AspectRatio,
                .NearPlane = camera.NearPlane,
                .FarPlane = camera.FarPlane,
                .Aperture = camera.Aperture,
                .FocusDistance = camera.FocusDistance,
                .EV100 = camera.EV100,
            };
        }
        m_bSessionRequested = true;
        m_Phase = Phase::WaitingResult;
        m_WaitStartRenderedFrame = renderedFrameCount;
    }

    bool MultiViewCapture::SaveSessionMainResult(const Rendering::CapturedFrame& capturedFrame)
    {
        if (!capturedFrame.IsSuccess())
        {
            LOG_ERROR("CAPTURE_SESSION 撮影結果を取得できません status=%u",
                      static_cast<unsigned int>(capturedFrame.Status));
            Fail("capture_failed");
            return false;
        }

        const auto& plan = m_SessionPlan;
        auto& record = m_SessionRecord;
        const uint32_t width = capturedFrame.Width;
        const uint32_t height = capturedFrame.Height;
        if (width != plan.Width || height != plan.Height)
        {
            LOG_ERROR("CAPTURE_SESSION 撮影した画像の寸法が計画と異なります width=%u height=%u expected_width=%u expected_height=%u",
                      width, height, plan.Width, plan.Height);
            Fail("resolution_mismatch");
            return false;
        }

        const auto& aov = capturedFrame.Aov;
        if (m_SessionAovExport.IsAnyRequested() && aov.bValid &&
            (aov.Geometry.Width != plan.Width || aov.Geometry.Height != plan.Height))
        {
            LOG_ERROR("CAPTURE_SESSION AOV の寸法が計画と異なります width=%u height=%u expected_width=%u expected_height=%u",
                      aov.Geometry.Width, aov.Geometry.Height, plan.Width, plan.Height);
            Fail("resolution_mismatch");
            return false;
        }

        if (aov.bValid && aov.Camera.bValid)
        {
            // AOV が持つ、そのフレームの描画に使われたカメラの値を記録する。
            const auto& camera = aov.Camera;
            std::copy_n(camera.Position, 3, record.Position);
            std::copy_n(camera.Forward, 3, record.Forward);
            std::copy_n(camera.Up, 3, record.Up);
            std::copy_n(camera.Right, 3, record.Right);
            record.FieldOfViewDegrees = camera.VerticalFieldOfViewDegrees;
            record.AspectRatio = camera.AspectRatio;
            record.NearPlane = camera.NearPlane;
            record.FarPlane = camera.FarPlane;
        }

        record.Width = width;
        record.Height = height;
        const auto addFile = [&record](Rendering::CaptureSessionPass pass, const char* suffix, const char* channel = "")
        {
            record.Files.push_back({Rendering::GetCaptureSessionPassName(pass), record.Stem + suffix, channel});
        };

        const String basePath = Platform::JoinPath(m_OutputDirectory, record.Stem);
        using Rendering::CaptureSessionPass;
        if (Rendering::HasCaptureSessionPass(plan, CaptureSessionPass::Color))
        {
            const String colorPath = basePath + ".color.png";
            String writtenPath;
            if (!SaveCapturedFrameImage(capturedFrame, colorPath, &writtenPath))
            {
                LOG_ERROR("CAPTURE_SESSION 色の %s を保存できません path=%s",
                          writtenPath == colorPath ? "PNG" : "EXR", writtenPath.c_str());
                Fail("save_failed");
                return false;
            }
            addFile(CaptureSessionPass::Color, writtenPath.c_str() + basePath.size());
        }

        const auto& options = m_SessionAovExport;
        if (options.IsAnyRequested())
        {
            Rendering::AovExportFiles files;
            if (!Rendering::WriteAovExportFiles(aov, basePath, options, files) ||
                !MoveSessionAovFile(files.DepthExr, basePath + ".depth.exr") ||
                !MoveSessionAovFile(files.Depth16Png, basePath + ".depth16.png") ||
                !MoveSessionAovFile(files.Depth8Png, basePath + ".depth8.png") ||
                !MoveSessionAovFile(files.NormalExr, basePath + ".normal.exr") ||
                !MoveSessionAovFile(files.Normal8Png, basePath + ".normal8.png") ||
                !MoveSessionAovFile(files.ObjectIdPng, basePath + ".object_id.png"))
            {
                Fail("aov_save_failed");
                return false;
            }
            if (options.bDepthZ)
            {
                addFile(CaptureSessionPass::DepthZ, ".depth.exr", "Z");
                addFile(CaptureSessionPass::DepthZ, ".depth16.png");
                addFile(CaptureSessionPass::DepthZ, ".depth8.png");
            }
            if (options.bDepthDistance)
            {
                addFile(CaptureSessionPass::DepthDistance, ".depth.exr", "distance");
            }
            if (options.bMask)
            {
                addFile(CaptureSessionPass::Mask, ".depth.exr", "mask");
            }
            if (options.bNormalView)
            {
                addFile(CaptureSessionPass::NormalView, ".normal.exr");
                addFile(CaptureSessionPass::NormalView, ".normal8.png");
            }
            if (options.bObjectId)
            {
                addFile(CaptureSessionPass::ObjectId, ".object_id.png");
                record.bHasObjectTable = true;
                record.ObjectIds = aov.Camera.ObjectIds;
                record.ObjectNames = aov.Camera.ObjectNames;
            }
        }
        return true;
    }

    bool MultiViewCapture::SaveSessionPathTracingResult(const Rendering::CapturedFrame& capturedFrame)
    {
        if (!capturedFrame.IsSuccess())
        {
            LOG_ERROR("CAPTURE_SESSION パストレーサーの SceneColor を取得できません status=%u",
                      static_cast<unsigned int>(capturedFrame.Status));
            Fail("capture_failed");
            return false;
        }

        const uint32_t width = capturedFrame.Width;
        const uint32_t height = capturedFrame.Height;
        if (width != m_SessionPlan.Width || height != m_SessionPlan.Height)
        {
            LOG_ERROR("CAPTURE_SESSION SceneColor の寸法が計画と異なります width=%u height=%u expected_width=%u expected_height=%u",
                      width, height, m_SessionPlan.Width, m_SessionPlan.Height);
            Fail("resolution_mismatch");
            return false;
        }

        using NorvesLib::RHI::Format;
        constexpr size_t kRgbaComponents = 4;
        const bool bHalf = capturedFrame.Format == Format::R16G16B16A16_FLOAT;
        const size_t componentBytes = bHalf ? sizeof(uint16_t) : sizeof(float);
        const size_t pixelBytes = kRgbaComponents * componentBytes;
        const size_t rowPitch = capturedFrame.RowPitchBytes;
        if ((!bHalf && capturedFrame.Format != Format::R32G32B32A32_FLOAT) ||
            capturedFrame.BytesPerPixel != pixelBytes || rowPitch < width * pixelBytes ||
            capturedFrame.Pixels.size() < rowPitch * height)
        {
            LOG_ERROR("CAPTURE_SESSION SceneColor の画素形式または行の配置が不正です format=%u bytes_per_pixel=%u row_pitch=%u",
                      static_cast<unsigned int>(capturedFrame.Format), capturedFrame.BytesPerPixel,
                      capturedFrame.RowPitchBytes);
            Fail("invalid_scene_color");
            return false;
        }

        // 距離と法線はシェーダーがプリエクスポージャや範囲の詰め替えをせずに累積する。未命中の試料は 0。
        VariableArray<float> pixels(static_cast<size_t>(width) * height * kRgbaComponents);
        float* destination = pixels.data();
        size_t nonFiniteComponents = 0;
        for (uint32_t y = 0; y < height; ++y)
        {
            const uint8_t* source = capturedFrame.Pixels.data() + y * rowPitch;
            for (size_t i = 0; i < width * kRgbaComponents; ++i)
            {
                float value;
                if (bHalf)
                {
                    uint16_t half;
                    std::memcpy(&half, source, sizeof(half));
                    value = NorvesLib::Math::HalfToFloat(half);
                }
                else
                {
                    std::memcpy(&value, source, sizeof(value));
                }
                if (!std::isfinite(value))
                {
                    value = 0.0f;
                    ++nonFiniteComponents;
                }
                *destination++ = value;
                source += componentBytes;
            }
        }

        auto& record = m_SessionRecord;
        const bool bDistance = m_SessionPathTracingDebugOutput == Rendering::PathTracingDebugOutput::HitDistance;
        const char* pass = bDistance ? "pt_distance" : "pt_normal";
        const String file = record.Stem + "." + pass + ".exr";
        const String path = Platform::JoinPath(m_OutputDirectory, file);
        using Rendering::ExrPixelType;
        const Rendering::ExrImageChannel channels[] = {
            {bDistance ? "distance" : "R", ExrPixelType::Float32, pixels.data(), kRgbaComponents},
            {"G", ExrPixelType::Float32, pixels.data() + 1, kRgbaComponents},
            {"B", ExrPixelType::Float32, pixels.data() + 2, kRgbaComponents},
        };
        if (nonFiniteComponents != 0)
        {
            LOG_WARNING("CAPTURE_SESSION SceneColor の非有限成分を 0 に置き換えました frame=%u pt_output=%s non_finite_components=%zu",
                        record.Frame, m_SessionInfo.PathTracingDebugOutput.c_str(), nonFiniteComponents);
        }
        if (!Rendering::WriteExrImage(path, width, height, channels, bDistance ? 1u : 3u))
        {
            LOG_ERROR("CAPTURE_SESSION パストレーサーの EXR を保存できません path=%s", path.c_str());
            Fail("save_failed");
            return false;
        }
        record.Files.push_back({pass, file, bDistance ? "distance" : ""});
        LOG_INFO("CAPTURE_SESSION frame=%u pt_output=%s samples=%u saved path=%s",
                 record.Frame, m_SessionInfo.PathTracingDebugOutput.c_str(),
                 capturedFrame.PathTracingSampleCount, path.c_str());
        return true;
    }

    void MultiViewCapture::AdvanceSessionFrame(uint64_t renderedFrameCount)
    {
        if (m_ViewIndex + 1 == m_SessionPlan.Frames.size())
        {
            String error;
            const String path = Platform::JoinPath(m_OutputDirectory, "manifest.json");
            if (!Rendering::WriteCaptureSessionManifest(path, m_SessionPlan, m_SessionInfo, m_SessionRecords, error))
            {
                LOG_ERROR("CAPTURE_SESSION manifest を保存できません path=%s error=%s", path.c_str(), error.c_str());
                Fail("manifest_save_failed");
                return;
            }
            m_Phase = Phase::Done;
            RestoreDebugDraw();
            LOG_INFO("CAPTURE_SESSION done frames=%zu dir=%s", m_SessionRecords.size(), m_OutputDirectory.c_str());
            if (NorvesLib::Core::Engine::GEngine)
            {
                NorvesLib::Core::Engine::GEngine->RequestExit(0);
            }
            return;
        }

        ++m_ViewIndex;
        m_SessionStageIndex = 0;
        const auto& frame = m_SessionPlan.Frames[m_ViewIndex];
        if (frame.bHasPose)
        {
            m_bSessionPoseChanged = true;
            m_Phase = Phase::Settling;
            m_Settle.RestartAfterMove(renderedFrameCount, m_ViewSettleRenderedFrames);
            return;
        }

        if (m_pViewSwitch == nullptr)
        {
            Fail("view_switch_unavailable");
            return;
        }
        m_pViewSwitch->Request(frame.ViewName);
        m_Phase = Phase::WaitingSwitch;
        m_WaitStartRenderedFrame = renderedFrameCount;
    }
#endif
} // namespace Game::Debug
