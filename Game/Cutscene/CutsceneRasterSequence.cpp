// 描画ごとに再生時刻と画素のずれを決め、次の描画で受け取った試料だけを平均する。
#include "CutsceneRasterSequence.h"

#if NORVES_BUILD_DEVELOPMENT
#include "CutsceneSequenceDriver.h"
#include "Cinematic/CameraDirector.h"
#include "Cinematic/CutscenePlayer.h"
#include "Core/Public/Debug/FrameTimeline.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Platform/PlatformFile.h"
#include "Core/Public/Rendering/IViewPass.h"
#include "Core/Public/Rendering/PathTracingExrOutput.h"
#include "Core/Public/Rendering/RenderingCoordinator.h"
#include "Core/Public/Rendering/RenderWorld.h"
#include "Core/Public/Rendering/SceneView.h"
#include <algorithm>

namespace Game::Cutscene
{
    namespace Cinematic = NorvesLib::Modules::Cinematic;
    namespace Engine = NorvesLib::Core::Engine;
    namespace Platform = NorvesLib::Core::Platform;
    namespace Rendering = NorvesLib::Core::Rendering;

    void CutsceneRasterSequence::DrivePlayer(CutsceneSequenceDriver& driver, Cinematic::CutscenePlayer& player,
                                              Cinematic::CameraDirector& director)
    {
        if (m_bStepReady)
        {
            return driver.Fail("render_skipped", "前の刻みの描画が終わる前に再生が進みました。");
        }

        auto& manifest = driver.m_Manifest;
        if (m_SequenceFrame == 0)
        {
            // 最初の試料を撮る前に、画素のずれを計算する基準の寸法を決める。
            if (manifest.Width == 0)
            {
                Engine::GEngine->GetRenderWorld().GetResolution(manifest.Width, manifest.Height);
            }
            if (!m_Accumulator.Initialize(manifest.Width, manifest.Height, manifest.RasterSamples))
            {
                return driver.Fail("accumulator_init_failed", "試料を合計する画像の寸法か枚数が不正です。");
            }
        }

        // 助走中は先行フレームに移動したまま、World とカメラの時間だけを進める。
        m_Jitter = {};
        m_bCaptureStep = false;
        if (m_Step != 0)
        {
            if (m_Step == 1 && driver.m_bKeepExistingFrames)
            {
                const auto path = Rendering::MakeSequenceExrFramePath(manifest.OutputDirectory.c_str(),
                    manifest.GetOutputName().c_str(), static_cast<uint32_t>(driver.m_Frame));
                Platform::FileInfo info;
                const auto result = Platform::GetFileInfo(path, info);
                if (!result.bSuccess && result.Kind != Platform::FileErrorKind::NotFound)
                {
                    return driver.Fail("exr_check_failed", "保存済みの EXR の大きさを確認できません。");
                }
                m_bReplayOnly = result.bSuccess && info.Size > 0;
            }

            const auto& plan = driver.m_RasterPlan;
            const auto tick = plan.GetStepTick(driver.m_Frame, m_Step, driver.m_Plan.IsCutFrame(driver.m_Frame));
            const auto target = std::clamp<Cinematic::TimelineTick>(tick, 0, driver.m_Plan.GetDuration());
            const bool bAdvanced = player.AdvanceTo(target);
            // 再生中の通知から Abort が呼ばれた場合は、最初の失敗理由を残す。
            if (driver.HasFailed())
            {
                return;
            }
            if (!bAdvanced || player.GetState() != Cinematic::CutscenePlayerState::Playing || player.GetTick() != target)
            {
                return driver.Fail("advance_failed", "指定した刻みの時刻まで再生できませんでした。");
            }
            uint32_t sampleIndex = 0;
            if (plan.TryGetSampleIndex(m_Step, sampleIndex))
            {
                // 保存済みのフレームも同じ時刻と画素のずれで描画し、次のフレームに履歴を引き継ぐ。
                m_bCaptureStep = !m_bReplayOnly;
                m_Jitter = plan.GetJitter(sampleIndex, manifest.Width, manifest.Height);
            }
        }
        director.SetSequenceFrame(++m_SequenceFrame, driver.m_FrameDuration);
        director.SetAccumulationSample(m_Jitter.NdcX, m_Jitter.NdcY);
        m_bStepReady = true;
    }

    void CutsceneRasterSequence::OnPreRender(CutsceneSequenceDriver& driver, Rendering::RenderWorld& renderWorld)
    {
        // エンジンにだけ適用し、利用者の設定ファイルには書き込まない。
        auto display = Engine::GEngine->GetDisplaySettings();
        if (display.FrameRateLimit != 0 || display.BackgroundFrameRateLimit != 0 || display.bPauseOnFocusLoss)
        {
            display.FrameRateLimit = 0;
            display.BackgroundFrameRateLimit = 0;
            display.bPauseOnFocusLoss = false;
            if (!Engine::GEngine->ApplyDisplaySettings(display))
            {
                return driver.Fail("display_settings_failed", "書き出し用の表示設定を窓に反映できませんでした。");
            }
        }
        auto& coordinator = renderWorld.GetRenderingCoordinator();
        auto view = coordinator.GetMainSceneView();
        if (!renderWorld.IsInitialized() || !view)
        {
            return driver.Fail("no_scene_view", "撮影する描画先を取得できません。");
        }
        renderWorld.SetRenderScale(1.0f);
        view->SetTemporalAAForced(false);
        view->SetPassEnabled("MotionBlurPass", false);
        m_RenderFrame = coordinator.GetNextFrameNumber();

        if (driver.m_Phase != CutsceneSequenceDriver::Phase::Raster)
        {
            // 読み込みとカメラの切り替えを合わせて、実時間で 10 分まで待つ。
            using NorvesLib::Debug::FrameTimeline;
            const int64_t now = FrameTimeline::NowTicks();
            if (m_PreparationDeadlineTicks == 0)
            {
                constexpr int64_t timeoutSeconds = 10 * 60;
                m_PreparationDeadlineTicks = now + timeoutSeconds * FrameTimeline::TicksPerSecond();
            }
            if (now >= m_PreparationDeadlineTicks)
            {
                return driver.Fail("prepare_timeout", "準備を始めてから 10 分以内に読み込みとカメラの切り替えが終わりませんでした。");
            }
            return;
        }
        if (!m_bStepReady)
        {
            return driver.Fail("playback_stopped", "次の描画までにカットシーンの再生が進みませんでした。");
        }
        // 最小化で World が止まると、描画の省略を確認する前にカメラの更新も止まる。
        if (Engine::GEngine->GetSimulationPauseState().GetRequestCount(Engine::EPauseReason::Minimized) != 0)
        {
            return driver.Fail("render_skipped", "窓が最小化されたため、描画を続けられません。");
        }
        const auto& camera = coordinator.GetMainCamera();
        if (camera.SequenceFrame != m_SequenceFrame || camera.ProjectionJitterNdcX != m_Jitter.NdcX ||
            camera.ProjectionJitterNdcY != m_Jitter.NdcY || camera.AntiAliasing != Rendering::CameraAntiAliasingMode::FXAA)
        {
            return driver.Fail("camera_mismatch", "この刻みの時刻と画素のずれが描画用のカメラに反映されていません。");
        }
        if (m_bCaptureStep)
        {
            // EndFrame がこの要求を今の描画に含める。描画後に要求すると次の刻みの画になる。
            m_RequestFrame = m_RenderFrame;
            driver.RequestCapture(renderWorld, 0);
        }
    }

    void CutsceneRasterSequence::ReadSample(CutsceneSequenceDriver& driver, Rendering::RenderWorld& renderWorld)
    {
        Rendering::CapturedFrame captured;
        if (m_RenderFrame != m_RequestFrame + 1 || !renderWorld.TryConsumeCapturedFrame(captured))
        {
            return driver.Fail("capture_timeout", "撮影した次の描画で SceneColor を受け取れませんでした。");
        }
        if (captured.RequestId != driver.m_RequestId || captured.FrameNumber != m_RequestFrame)
        {
            return driver.Fail("capture_mismatch", "撮影要求の番号または描画のフレーム番号が一致しません。");
        }
        driver.m_RequestId = 0;
        if (!captured.IsSuccess() || captured.SourceKind != Rendering::FrameCaptureSourceKind::SceneColor)
        {
            return driver.Fail("capture_failed", "SceneColor の読み戻しに失敗しました。");
        }
        if (captured.Width != driver.m_Manifest.Width || captured.Height != driver.m_Manifest.Height)
        {
            return driver.Fail("resolution_mismatch", "試料の寸法が画素のずれを計算したときの幅と高さに一致しません。");
        }
        size_t nonFinite = 0;
        if (!DecodeCapturedLinearRgba(captured, m_Pixels, &nonFinite))
        {
            return driver.Fail("invalid_scene_color", "SceneColor を線形 RGBA に変換できません。");
        }
        if (nonFinite != 0)
        {
            LOG_WARNING("CUTSCENE_SEQUENCE 非有限の画素成分を 0 に置き換えました。 frame=%lld step=%u components=%zu",
                        driver.m_Frame, m_Step - 1, nonFinite);
        }
        if (!m_Accumulator.AddSample(captured.Width, captured.Height, m_Pixels))
        {
            driver.Fail("invalid_sample", "試料の画素数または枚数が計画と一致しません。");
        }
    }

    void CutsceneRasterSequence::SaveFrame(CutsceneSequenceDriver& driver)
    {
        // 指定枚数と実際に足した枚数が一致したときだけ、平均と記録を書き出す。
        if (!m_Accumulator.TryGetAverage(m_Pixels))
        {
            return driver.Fail("incomplete_frame", "フレームの最後までに指定した枚数の試料がそろいませんでした。");
        }
        const auto& manifest = driver.m_Manifest;
        if (!driver.SaveFrame(m_Pixels, manifest.RasterSamples))
        {
            return;
        }
        LOG_INFO("CUTSCENE_SEQUENCE stage=frame frame=%lld samples=%u cut=%d",
                 driver.m_Frame, manifest.RasterSamples, driver.m_Plan.IsCutFrame(driver.m_Frame) ? 1 : 0);
    }

    void CutsceneRasterSequence::OnPostRender(CutsceneSequenceDriver& driver, Rendering::RenderWorld& renderWorld)
    {
        auto& coordinator = renderWorld.GetRenderingCoordinator();
        if (coordinator.GetNextFrameNumber() != m_RenderFrame + 1)
        {
            return driver.Fail("render_skipped", "描画が省略されました。窓を最小化していないか確認してください。");
        }
        if (driver.m_Phase != CutsceneSequenceDriver::Phase::Raster)
        {
            return;
        }
        // 描画を始めても画像を取得できずに戻ることがある。ラスタでも提出済みの番号はここで公開される。
        Rendering::RenderedRayTracingState submitted;
        if (!coordinator.TryGetRenderedRayTracingState(submitted) || submitted.FrameNumber != m_RenderFrame)
        {
            return driver.Fail("render_not_submitted", "この刻みの描画が GPU に提出されませんでした。");
        }
        // BeginFrame で品質設定が再適用された場合も、条件の違う画を混ぜない。
        const auto view = coordinator.GetMainSceneView();
        const auto* motionBlur = view ? view->FindPass("MotionBlurPass") : nullptr;
        if (!view || view->IsTemporalAAForced() || (motionBlur && motionBlur->IsEnabled()) ||
            coordinator.GetRenderScale() != 1.0f)
        {
            return driver.Fail("render_settings_changed", "描画中に動きぼけ、TAA または描画倍率の設定が変わりました。");
        }
        m_bStepReady = false;
        if (m_Step == 0)
        {
            if (m_SequenceFrame == 2ULL * driver.m_RasterPlan.GetStepsPerSecond())
            {
                m_Step = 1;
            }
            return;
        }

        // 最後の試料は N−1 で要求し、N で受け取る。待つための余分な描画は入れない。
        if (!m_bReplayOnly && !m_bCaptureStep && driver.m_RequestId != 0)
        {
            ReadSample(driver, renderWorld);
            if (driver.HasFailed())
            {
                return;
            }
        }
        if (m_Step < driver.m_Manifest.StepsPerFrame)
        {
            ++m_Step;
            return;
        }
        if (m_bReplayOnly)
        {
            LOG_INFO("CUTSCENE_SEQUENCE stage=replay frame=%lld cut=%d",
                     driver.m_Frame, driver.m_Plan.IsCutFrame(driver.m_Frame) ? 1 : 0);
        }
        else
        {
            SaveFrame(driver);
            if (driver.HasFailed())
            {
                return;
            }
        }
        if (driver.m_Frame == driver.m_Manifest.LastFrame)
        {
            driver.m_Phase = CutsceneSequenceDriver::Phase::Done;
            return;
        }
        if (!m_bReplayOnly)
        {
            m_Accumulator.Reset();
        }
        ++driver.m_Frame;
        m_Step = 1;
    }
} // namespace Game::Cutscene
#endif
