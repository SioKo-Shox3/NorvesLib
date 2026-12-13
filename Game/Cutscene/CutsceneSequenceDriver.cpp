// タイムラインの整数時刻に合わせて再生し、指定した試料数の SceneColor を EXR の連番に保存する。
#include "CutsceneSequenceDriver.h"

#if NORVES_BUILD_DEVELOPMENT
#include "Cinematic/CutscenePlayer.h"
#include "Cinematic/ICinematicModule.h"
#include "Core/Public/Container/StringBuilder.h"
#include "Core/Public/Engine/DeterministicCapture.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Engine/NorvesEngine.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Object/World.h"
#include "Core/Public/Platform/PlatformFile.h"
#include "Core/Public/Platform/RuntimePaths.h"
#include "Core/Public/Rendering/PathTracingCamera.h"
#include "Core/Public/Rendering/PathTracingExrOutput.h"
#include "Core/Public/Rendering/RenderWorld.h"
#include "GameModes/CinematicShowcase/CinematicShowcaseScenes.h"
#include <charconv>
#include <cmath>
#include <limits>
#include <numeric>
#endif

namespace Game::Cutscene
{
    namespace Rendering = NorvesLib::Core::Rendering;
    namespace Cinematic = NorvesLib::Modules::Cinematic;
    using NorvesLib::Core::Container::String;
    using NorvesLib::Core::Container::VariableArray;
    using Result = CutsceneSequenceArgumentResult;

    namespace
    {
        bool IsSequenceArgument(const String& arg)
        {
            return arg == "--render-cutscene" || arg.find("--render-cutscene=") == 0 ||
                   arg.find("--render-cutscene-") == 0;
        }

#if NORVES_BUILD_DEVELOPMENT
        constexpr uint64_t kResultTimeoutRenderedFrames = 120;

        template <typename Integer>
        bool ParseUnsigned(const String& value, Integer& out)
        {
            if (value.empty() || value[0] < '0' || value[0] > '9')
                return false;
            const auto end = value.c_str() + value.size();
            const auto parsed = std::from_chars(value.c_str(), end, out);
            return parsed.ec == std::errc{} && parsed.ptr == end;
        }

        // 描画側と同じ順で小数を読み、刻みの照合には float に丸める前の分子と分母を使う。
        bool TryParsePathTracingValue(const String& value, bool bAllowZero,
                                      double* outNumerator = nullptr, double* outDenominator = nullptr)
        {
            const auto parsePart = [](const char* begin, const char* end, double& part)
            {
                if (begin == end || *begin < '0' || *begin > '9')
                    return false;
                part = 0.0;
                bool decimal = false;
                double scale = 1.0;
                for (auto p = begin; p != end; ++p)
                {
                    if (*p == '.' && !decimal)
                        decimal = true;
                    else if (*p < '0' || *p > '9')
                        return false;
                    else if (decimal)
                    {
                        scale *= 0.1;
                        part += scale * (*p - '0');
                    }
                    else
                        part = part * 10.0 + (*p - '0');
                }
                return true;
            };
            const auto slash = value.find('/');
            const char* begin = value.c_str();
            const char* end = begin + value.size();
            double numerator = 0.0;
            double denominator = 1.0;
            if (!parsePart(begin, slash == String::npos ? end : begin + slash, numerator) ||
                (slash != String::npos && !parsePart(begin + slash + 1, end, denominator)) || denominator <= 0.0)
                return false;
            const double ratio = numerator / denominator;
            if (!std::isfinite(ratio) || ratio > (std::numeric_limits<float>::max)() ||
                (!bAllowZero && static_cast<float>(ratio) <= 0.0f))
                return false;
            if (outNumerator)
                *outNumerator = numerator;
            if (outDenominator)
                *outDenominator = denominator;
            return true;
        }

        const GameModes::CinematicShowcaseSceneEntry* ResolveScene(const String& id, String& error)
        {
            if (const auto* scene = GameModes::FindCinematicShowcaseScene(id.c_str()))
                return scene;

            String names;
            for (size_t i = 0; i < GameModes::GetCinematicShowcaseSceneCount(); ++i)
            {
                const auto* scene = GameModes::GetCinematicShowcaseScene(i);
                if (id == scene->CutsceneName)
                    return scene;
                if (i != 0)
                    names += "、";
                names += scene->Name;
                names += "（";
                names += scene->CutsceneName;
                names += "）";
            }
            error = "--render-cutscene で指定できる場面は " + names + " です。";
            return nullptr;
        }
#endif
    } // namespace

    CutsceneSequenceArgumentResult ParseCutsceneSequenceArguments(
        const VariableArray<String>& args, CutsceneSequenceOptions& outOptions, String& outError)
    {
        outOptions = {};
        outError.clear();
        bool requested = false;
        for (const auto& arg : args)
        {
            if (IsSequenceArgument(arg))
            {
                requested = true;
                break;
            }
        }
        if (!requested)
            return Result::NotRequested;

#if !NORVES_BUILD_DEVELOPMENT
        outError = "連番の書き出しは開発ビルドだけで使えます。";
        return Result::Invalid;
#else
        const auto invalid = [&outError](const String& message)
        {
            outError = message;
            return Result::Invalid;
        };
        CutsceneSequenceOptions options;
        String id, frames, spp, seed, samples, renderer, renderThread, fixedDelta, duration;
        struct Argument
        {
            const char* Name;
            String& Value;
        };
        const Argument arguments[] = {
            {"--render-cutscene", id},
            {"--render-cutscene-frames", frames},
            {"--render-cutscene-spp", spp},
            {"--render-cutscene-out", options.OutputDirectory},
            {"--path-tracing-sample-batch", seed},
            {"--path-tracing-samples-per-frame", samples},
            {"--renderer", renderer},
            {"--render-thread", renderThread},
            {"--fixed-frame-dt", fixedDelta},
            {"--path-tracing-frame-duration", duration},
            {"--path-tracing-shutter", options.Shutter},
            {"--path-tracing-aperture", options.Aperture},
            {"--path-tracing-focus-distance", options.FocusDistance},
        };
        for (const auto& arg : args)
        {
            const auto equals = arg.find('=');
            const String name = arg.substr(0, equals);
            bool matched = false;
            for (const auto& entry : arguments)
            {
                if (name != entry.Name)
                    continue;
                if (!entry.Value.empty())
                    return invalid(name + " が重複しています。");
                if (equals == String::npos || equals + 1 == arg.size())
                    return invalid(name + " に値を指定してください。");
                entry.Value = arg.substr(equals + 1);
                matched = true;
                break;
            }
            if (!matched && IsSequenceArgument(arg))
                return invalid("連番の書き出しに使えない引数です。 " + name);
        }

        if (id.empty())
            return invalid("連番の書き出しには --render-cutscene=<場面名> が必要です。");
        const auto* scene = ResolveScene(id, outError);
        if (!scene)
            return Result::Invalid;
        options.SceneName = scene->Name;
        options.CutsceneId = scene->CutsceneName;
        if (options.OutputDirectory.empty())
            return invalid("--render-cutscene-out で出力先を指定してください。");
        if (!frames.empty())
        {
            const auto dash = frames.find('-');
            if (dash == String::npos || !ParseUnsigned(frames.substr(0, dash), options.FirstFrame) ||
                !ParseUnsigned(frames.substr(dash + 1), options.LastFrame) || options.FirstFrame > options.LastFrame)
                return invalid("--render-cutscene-frames は 0 以上の整数で開始番号-終了番号の順に指定してください。");
            options.bHasFrameRange = true;
        }
        if (!spp.empty() && (!ParseUnsigned(spp, options.SamplesPerPixel) ||
                             options.SamplesPerPixel == 0 || options.SamplesPerPixel > 65536))
            return invalid("--render-cutscene-spp には 1〜65536 の整数を指定してください。");

        // 描画側が無効な値を無視して既定値を使うと、記録した条件と実際の累積が異なる。
        if (!seed.empty() && (seed.size() > 3 || !ParseUnsigned(seed, options.Seed) || options.Seed > 255))
            return invalid("--path-tracing-sample-batch には 0〜255 の整数を 3 桁以内で指定してください。");
        if (!samples.empty() && (samples.size() > 4 || !ParseUnsigned(samples, options.SamplesPerFrame) ||
                                 options.SamplesPerFrame == 0 || options.SamplesPerFrame > 1024))
            return invalid("--path-tracing-samples-per-frame には 1〜1024 の整数を 4 桁以内で指定してください。");
        if (options.SamplesPerPixel % options.SamplesPerFrame != 0)
            return invalid("--render-cutscene-spp は --path-tracing-samples-per-frame の倍数にしてください。");
        if (renderer != "path-tracing")
            return invalid("パストレーサーで書き出すには --renderer=path-tracing が必要です。");
        if (renderThread != "st")
            return invalid("連番の書き出しには --render-thread=st が必要です。複数スレッドで描画すると、"
                           "指定した試料数に達したフレームを撮影できないことがあります。");
        auto& timing = options.Timing;
        if (!NorvesLib::Core::Engine::TryParseFixedFrameDelta(fixedDelta.c_str(), fixedDelta.size(),
                timing.FixedDeltaNumeratorNanoseconds, timing.FixedDeltaDenominator))
            return invalid("--fixed-frame-dt で時計の刻みを正の秒数で指定してください。");
        if (!TryParsePathTracingValue(duration, false, &timing.FrameDurationNumerator, &timing.FrameDurationDenominator))
            return invalid("フレームごとに累積を区切るには --path-tracing-frame-duration に正の秒数が必要です。");
        if (options.Shutter.empty())
        {
            NorvesLib::Core::Container::StringBuilder shutter;
            shutter.AppendFormat("%.9g", Rendering::PathTracingSequenceFrameSettings{}.ShutterDuration);
            options.Shutter = shutter.ToString();
        }
        else if (!TryParsePathTracingValue(options.Shutter, true))
            return invalid("--path-tracing-shutter には 0 以上の秒数を指定してください。");
        if (options.Aperture.empty())
            options.Aperture = "camera";
        else if (!TryParsePathTracingValue(options.Aperture, false))
            return invalid("--path-tracing-aperture には正の絞り値を指定してください。");
        if (options.FocusDistance.empty())
            options.FocusDistance = "camera";
        else if (!TryParsePathTracingValue(options.FocusDistance, true))
            return invalid("--path-tracing-focus-distance には 0 以上の距離をメートルで指定してください。");

        outOptions = options;
        return Result::Requested;
#endif
    }

#if NORVES_BUILD_DEVELOPMENT
    namespace Engine = NorvesLib::Core::Engine;
    namespace Platform = NorvesLib::Core::Platform;

    namespace
    {
        Cinematic::CameraDirector* FindDirector()
        {
            auto* module = Cinematic::FindCinematicModule(NorvesLib::Core::Module::GetModuleRegistry());
            return module ? &module->GetCameraDirector() : nullptr;
        }
    }

    void CutsceneSequenceDriver::Configure(const CutsceneSequenceOptions& options)
    {
        *this = CutsceneSequenceDriver{};
        m_Manifest.SceneName = options.SceneName;
        m_Manifest.CutsceneId = options.CutsceneId;
        m_Manifest.OutputDirectory = options.OutputDirectory;
        m_Manifest.SamplesPerPixel = options.SamplesPerPixel;
        m_Manifest.SamplesPerFrame = options.SamplesPerFrame;
        m_Manifest.Shutter = options.Shutter;
        m_Manifest.Aperture = options.Aperture;
        m_Manifest.FocusDistance = options.FocusDistance;
        m_Timing = options.Timing;
        m_Manifest.Seed = options.Seed;
        m_bHasFrameRange = options.bHasFrameRange;
        m_Manifest.FirstFrame = options.FirstFrame;
        m_Manifest.LastFrame = options.LastFrame;
        m_Phase = Phase::Start;
    }

    bool CutsceneSequenceDriver::IsEnabled() const { return m_Phase != Phase::Disabled; }
    bool CutsceneSequenceDriver::HasFailed() const { return m_Phase == Phase::Failed; }

    void CutsceneSequenceDriver::Abort(const char* reason, const char* message)
    {
        if (m_Phase == Phase::Disabled || m_Phase == Phase::Done || m_Phase == Phase::Failed)
            return;
        Fail(reason, message);
    }

    void CutsceneSequenceDriver::Fail(const char* reason, const char* message)
    {
        m_Phase = Phase::Failed;
        LOG_ERROR("CUTSCENE_SEQUENCE stage=failed reason=%s frame=%lld %s", reason, m_Frame, message);
        if (Engine::GEngine)
            Engine::GEngine->RequestExit(1);
    }

    void CutsceneSequenceDriver::Start(const Cinematic::CutscenePlayer& player)
    {
        if (!Engine::GEngine)
            return Fail("no_engine", "エンジンを取得できません。");
        Engine::GEngine->GetWorld().SetRenderInterpolationAllowed(false);

        String error;
        if (!Cinematic::CutsceneSequencePlan::TryCreate(player.GetTimeline(), 0, m_Plan, &error))
            return Fail("invalid_timeline", error.c_str());
        if (m_Plan.GetFrameCount() == 0)
            return Fail("empty_timeline", "タイムラインに書き出せるフレームがありません。");
        auto range = m_Plan.GetFullRange();
        if (m_bHasFrameRange && !m_Plan.TrySliceRange(m_Manifest.FirstFrame, m_Manifest.LastFrame, range))
            return Fail("invalid_range", "指定したフレーム範囲がタイムラインの外にあります。");
        if (range.Last > UINT32_MAX)
            return Fail("frame_overflow", "フレーム番号が EXR に書き出せる上限を超えています。");

        const uint32_t fps = m_Plan.GetFrameRate();
        const auto failMismatch = [this, fps](const char* option)
        {
            NorvesLib::Core::Container::StringBuilder message;
            message.AppendFormat("%s の値がタイムラインの %u fps と合いません。%s=1/%u を指定してください。",
                                 option, fps, option, fps);
            Fail("frame_duration_mismatch", message.ToString().c_str());
        };
        // 時計の刻みはナノ秒単位。両方の分数を約分し、掛け算であふれないように比べる。
        constexpr int64_t nanosecondsPerSecond = 1'000'000'000;
        const auto numerator = m_Timing.FixedDeltaNumeratorNanoseconds;
        const auto denominator = m_Timing.FixedDeltaDenominator;
        const auto clockDivisor = std::gcd(numerator, denominator);
        const auto frameDivisor = std::gcd(nanosecondsPerSecond, fps);
        if (numerator / clockDivisor != nanosecondsPerSecond / frameDivisor ||
            denominator / clockDivisor != fps / frameDivisor)
            return failMismatch("--fixed-frame-dt");
        const double duration = m_Timing.FrameDurationNumerator / m_Timing.FrameDurationDenominator;
        if (std::abs(duration * fps - 1.0) > 1.0e-9)
            return failMismatch("--path-tracing-frame-duration");

        auto& directory = m_Manifest.OutputDirectory;
        if (!Platform::IsAbsolutePath(directory))
            directory = NorvesLib::Core::GEngine.GetRuntimePaths().ResolveContentPath(directory);
        const auto created = Platform::CreateDirectories(directory);
        if (!created.bSuccess)
            return Fail("create_directory", ("出力先を作成できません。 " + directory + " " + created.Message).c_str());

        m_Manifest.FirstFrame = range.First;
        m_Manifest.LastFrame = range.Last;
        m_Manifest.FrameRate = fps;
        m_Manifest.TicksPerFrame = m_Plan.GetTicksPerFrame();
        m_Plan.CollectCutFrames(range, m_Manifest.CutFrames);
        m_Frame = m_Plan.GetPrerollFrame(range);
        m_FrameDuration = 1.0f / static_cast<float>(m_Manifest.FrameRate);
        const auto delta = Engine::GEngine->GetTimeSystem().GetFrameTimes().Unscaled;
        if (std::abs(delta - m_FrameDuration) > 1.0e-7)
        {
            LOG_WARNING("CUTSCENE_SEQUENCE 時計の刻みがタイムラインの 1 フレームと異なります。 dt=%g fps=%u",
                        delta, m_Manifest.FrameRate);
        }
        NorvesLib::Core::Container::StringBuilder cuts;
        for (const auto frame : m_Manifest.CutFrames)
            cuts.AppendFormat("%s%lld", frame == m_Manifest.CutFrames.front() ? "" : ",", frame);
        LOG_INFO("CUTSCENE_SEQUENCE stage=plan scene=%s cutscene=%s fps=%u ticks_per_frame=%lld frames=%lld-%lld cut_frames=%s",
                 m_Manifest.SceneName.c_str(), m_Manifest.CutsceneId.c_str(), m_Manifest.FrameRate,
                 m_Manifest.TicksPerFrame, range.First, range.Last, cuts.ToString().c_str());
        m_Phase = Phase::Preparing;
    }

    void CutsceneSequenceDriver::DrivePlayer(Cinematic::CutscenePlayer& player, float deltaTime)
    {
        using State = Cinematic::CutscenePlayerState;
        if (m_Phase == Phase::Start)
            Start(player);
        if (m_Phase == Phase::Disabled || m_Phase == Phase::Done || m_Phase == Phase::Failed)
            return;

        if (m_Phase == Phase::Preparing)
        {
            if (player.GetState() == State::Preparing)
                player.Tick(deltaTime);
            if (HasFailed() || player.GetState() == State::Preparing)
                return;
            if (player.GetState() != State::Playing)
                return Fail("prepare_failed", "カットシーンの再生を開始できません。");

            // 読み込み済みの場面でも、準備完了後の描画を基準に非同期の反映を待つ。
            m_Settle.Reset(1);
            m_Settle.RestartAfterMove(Engine::GEngine->GetRenderWorld().GetRenderedFrameCount(), 0);
            m_Phase = Phase::Settling;
            return;
        }
        if (player.GetState() != State::Playing &&
            !(m_Phase == Phase::Capturing && player.GetState() == State::Finished))
            return Fail("playback_stopped", "書き出し中にカットシーンの再生が止まりました。");
        if (m_Phase != Phase::Settling && m_Phase != Phase::Advance)
            return;

        auto* director = FindDirector();
        if (!director)
            return Fail("no_director", "カメラの制御機能を取得できません。");

        // この後のカメラの確定と World の同期で、同じパケットにカメラとアクターの姿勢が入る。
        if (m_Phase == Phase::Settling)
        {
            if (!m_bSettled || director->IsBlending())
                return;
            const bool sought = player.Seek(m_Plan.GetPlayerTick(m_Frame));
            if (HasFailed())
                return;
            if (!sought || player.GetState() != State::Playing)
                return Fail("seek_failed", "先行フレームへ移動できません。");
            director->SetSequenceFrame(1, m_FrameDuration);
            m_Phase = Phase::Preroll;
        }
        else
        {
            const bool advanced = player.AdvanceTo(m_Plan.GetPlayerTick(m_Frame));
            // AdvanceTo の途中で再生終了の通知を受けた場合は、失敗の状態を上書きしない。
            if (HasFailed())
                return;
            const auto state = player.GetState();
            if (!advanced || (state != State::Playing && state != State::Finished))
                return Fail("advance_failed", "指定したフレームまで再生できません。");
            director->SetSequenceFrame(static_cast<uint64_t>(m_Frame - m_Manifest.FirstFrame) + 2, m_FrameDuration);
            m_Phase = Phase::Capturing;
        }
        m_StampRenderedFrame = Engine::GEngine->GetRenderWorld().GetRenderedFrameCount();
    }

    void CutsceneSequenceDriver::OnPreRender(Rendering::RenderWorld& renderWorld)
    {
        if (m_Phase == Phase::Settling && renderWorld.IsInitialized())
            m_Settle.OnPreRender(renderWorld, false);
    }

    void CutsceneSequenceDriver::RequestCapture(Rendering::RenderWorld& renderWorld, uint32_t minimumSamples)
    {
        Rendering::FrameCaptureRequest request;
        request.SourceKind = Rendering::FrameCaptureSourceKind::SceneColor;
        request.MinimumPathTracingSamples = minimumSamples;
        const auto result = renderWorld.RequestFrameCapture(request);
        if (!result.IsAccepted())
            return Fail("capture_request_rejected", "SceneColor の撮影要求が受け付けられませんでした。");
        m_RequestId = result.RequestId;
    }

    bool CutsceneSequenceDriver::WriteFrame(const Rendering::CapturedFrame& frame)
    {
        VariableArray<float> pixels;
        size_t nonFinite = 0;
        if (!DecodeCapturedLinearRgba(frame, pixels, &nonFinite))
        {
            Fail("invalid_scene_color", "SceneColor を線形 RGBA に変換できません。");
            return false;
        }
        if (nonFinite != 0)
        {
            LOG_WARNING("CUTSCENE_SEQUENCE 非有限の画素成分を 0 に置き換えました。 frame=%lld components=%zu",
                        m_Frame, nonFinite);
        }
        const bool first = m_Frame == m_Manifest.FirstFrame;
        if (first)
        {
            m_Manifest.Width = frame.Width;
            m_Manifest.Height = frame.Height;
        }
        else if (frame.Width != m_Manifest.Width || frame.Height != m_Manifest.Height)
        {
            Fail("resolution_mismatch", "画像の寸法が最初のフレームと異なります。");
            return false;
        }

        const auto& directory = m_Manifest.OutputDirectory;
        const auto& scene = m_Manifest.SceneName;
        String path;
        if (!Rendering::WritePathTracingExrFrame(directory.c_str(), scene.c_str(), m_Manifest.Seed,
                                                 m_Manifest.SamplesPerPixel, static_cast<uint32_t>(m_Frame),
                                                 frame.Width, frame.Height, pixels.data(), pixels.size(), &path))
        {
            Fail("exr_save_failed", "EXR を保存できません。");
            return false;
        }
        if (!AppendCutsceneSequenceFrameLog(directory, scene, m_Frame, frame.PathTracingSampleCount))
        {
            Fail("frame_log_failed", "フレームの累積試料数を記録できません。");
            return false;
        }
        if (first && !WriteCutsceneSequenceManifest(m_Manifest))
        {
            Fail("manifest_save_failed", "連番の撮影条件を保存できません。");
            return false;
        }
        return true;
    }

    void CutsceneSequenceDriver::OnPostRender(Rendering::RenderWorld& renderWorld)
    {
        if (m_Phase == Phase::Settling && renderWorld.IsInitialized())
        {
            m_bSettled = m_Settle.OnPostRender(renderWorld, false, renderWorld.GetRenderedFrameCount(),
                                               "CUTSCENE_SEQUENCE", m_Manifest.SceneName.c_str());
            return;
        }
        if (m_Phase == Phase::Advance)
        {
            if (renderWorld.GetRenderedFrameCount() - m_StampRenderedFrame > kResultTimeoutRenderedFrames)
                return Fail("advance_timeout", "描画回数が上限に達するまでに次のフレームへ再生を進められませんでした。");
            return;
        }
        if (m_Phase != Phase::Preroll && m_Phase != Phase::Capturing)
            return;

        const uint64_t timeout = m_Manifest.SamplesPerPixel + kResultTimeoutRenderedFrames;
        if (renderWorld.GetRenderedFrameCount() - m_StampRenderedFrame > timeout)
            return Fail("capture_timeout", "制限描画回数内に指定試料数の画像を取得できませんでした。");

        // 先行フレームは刻印後の要求を一度受け取り、実際に描画されてから次へ進む。
        if (m_Phase == Phase::Preroll && m_RequestId == 0)
            return RequestCapture(renderWorld, 1);

        Rendering::CapturedFrame captured;
        if (!renderWorld.TryConsumeCapturedFrame(captured) || captured.RequestId != m_RequestId)
            return;
        m_RequestId = 0;
        if (!captured.IsSuccess())
            return Fail("capture_failed", "SceneColor の読み戻しに失敗しました。");
        if (m_Phase == Phase::Capturing)
        {
            if (captured.PathTracingSampleCount > m_Manifest.SamplesPerPixel)
                return Fail("sample_overshoot", "撮影したフレームの累積試料数が指定した試料数を超えました。");
            if (captured.PathTracingSampleCount < m_Manifest.SamplesPerPixel)
                return RequestCapture(renderWorld, m_Manifest.SamplesPerPixel);
        }

        const auto* director = FindDirector();
        if (!director)
            return Fail("no_director", "カメラの制御機能を取得できません。");
        const uint32_t serial = director->GetLastOutput().CutSerial;
        if (m_Phase == Phase::Capturing)
        {
            if (!WriteFrame(captured))
                return;
            const bool cut = m_Plan.IsCutFrame(m_Frame);
            LOG_INFO("CUTSCENE_SEQUENCE stage=frame frame=%lld samples=%u cut=%d cut_serial=%u",
                     m_Frame, captured.PathTracingSampleCount, cut ? 1 : 0, serial);
            if (cut != (serial != m_PreviousCutSerial))
            {
                LOG_WARNING("CUTSCENE_SEQUENCE カットの位置が計画と異なります。 frame=%lld cut=%d previous_serial=%u cut_serial=%u",
                            m_Frame, cut ? 1 : 0, m_PreviousCutSerial, serial);
            }
            if (m_Frame == m_Manifest.LastFrame)
            {
                m_Phase = Phase::Done;
                LOG_INFO("CUTSCENE_SEQUENCE stage=done frames=%lld out=%s",
                         m_Manifest.LastFrame - m_Manifest.FirstFrame + 1, m_Manifest.OutputDirectory.c_str());
                Engine::GEngine->RequestExit(0);
                return;
            }
        }

        // EndFrame で要求がパケットに入る。次の 1 描画だけで指定試料数に届く場合も最初のパケットから取得する。
        m_PreviousCutSerial = serial;
        ++m_Frame;
        m_Phase = Phase::Advance;
        m_StampRenderedFrame = renderWorld.GetRenderedFrameCount();
        RequestCapture(renderWorld, m_Manifest.SamplesPerPixel);
    }
#else
    void CutsceneSequenceDriver::Configure(const CutsceneSequenceOptions&) {}
    void CutsceneSequenceDriver::Abort(const char*, const char*) {}
    bool CutsceneSequenceDriver::IsEnabled() const { return false; }
    bool CutsceneSequenceDriver::HasFailed() const { return false; }
    void CutsceneSequenceDriver::DrivePlayer(Cinematic::CutscenePlayer&, float) {}
    void CutsceneSequenceDriver::OnPreRender(Rendering::RenderWorld&) {}
    void CutsceneSequenceDriver::OnPostRender(Rendering::RenderWorld&) {}
#endif
} // namespace Game::Cutscene
