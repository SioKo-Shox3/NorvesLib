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
        template <size_t Size>
        bool IsSequenceArgument(const String& arg, const char (&prefix)[Size])
        {
            constexpr size_t length = Size - 1;
            return arg.find(prefix) == 0 &&
                   (arg.size() == length || arg[length] == '=' || arg[length] == '-');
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

        bool MatchesWindowSize(const String& argument, uint32_t width, uint32_t height)
        {
            const auto equals = argument.find('=');
            if (equals == String::npos)
            {
                return false;
            }
            const String value = argument.substr(equals + 1);
            // Core と同じく、区切りは x と X の両方を受け付ける。
            auto separator = value.find('x');
            if (separator == String::npos)
            {
                separator = value.find('X');
            }
            uint32_t windowWidth = 0;
            uint32_t windowHeight = 0;
            return separator != String::npos && ParseUnsigned(value.substr(0, separator), windowWidth) &&
                   ParseUnsigned(value.substr(separator + 1), windowHeight) &&
                   windowWidth == width && windowHeight == height;
        }

        bool ParseRasterShutter(const String& value, CutsceneSequenceTiming& timing)
        {
            const auto slash = value.find('/');
            return ParseUnsigned(value.substr(0, slash), timing.RasterShutterNumerator) &&
                   (slash == String::npos || ParseUnsigned(value.substr(slash + 1), timing.RasterShutterDenominator)) &&
                   timing.RasterShutterNumerator > 0 && timing.RasterShutterDenominator > 0;
        }

        struct ExportArguments
        {
            String Renderer;
            String Existing;
            String Width;
            String Height;
            String WindowSize;
            String Samples;
            String Shutter;
            String FramesInFlight;
            String PathTracingArgument;
        };

        bool ApplyExportArguments(const ExportArguments& args, const String& renderer, const String& spp,
                                  CutsceneSequenceOptions& options, String& error)
        {
            const auto invalid = [&error](const String& message)
            {
                error = message;
                return false;
            };
            if (!args.Renderer.empty() && args.Renderer != "pt" && args.Renderer != "raster")
            {
                return invalid("--cutscene-export-renderer は pt または raster にしてください。");
            }
            options.Mode = args.Renderer == "raster" ? CutsceneSequenceMode::Raster : CutsceneSequenceMode::PathTracing;
            if (!args.Width.empty() || !args.Height.empty())
            {
                if (!ParseUnsigned(args.Width, options.Width) || options.Width < 64 || options.Width > 7680 ||
                    !ParseUnsigned(args.Height, options.Height) || options.Height < 64 || options.Height > 4320)
                {
                    return invalid("--cutscene-export-width（64〜7680）と --cutscene-export-height（64〜4320）は"
                                   "両方とも整数で指定してください。");
                }
                if (!MatchesWindowSize(args.WindowSize, options.Width, options.Height))
                {
                    NorvesLib::Core::Container::StringBuilder message;
                    message.AppendFormat("書き出す画像の寸法に合わせて --window-size=%ux%u を指定してください。",
                                         options.Width, options.Height);
                    return invalid(message.ToString());
                }
            }
            if (options.Mode == CutsceneSequenceMode::PathTracing)
            {
                if (!args.Existing.empty())
                {
                    return invalid("--cutscene-export-existing はラスタ描画専用です。パストレーサーでは "
                                   "--cutscene-export-frames で欠けたフレームの番号を指定してください。");
                }
                if (!args.Samples.empty() || !args.Shutter.empty())
                {
                    return invalid("--cutscene-export-samples と --cutscene-export-shutter はラスタ描画専用です。");
                }
                return true;
            }

            if (!args.Existing.empty() && args.Existing != "keep" && args.Existing != "overwrite")
            {
                return invalid("--cutscene-export-existing は keep または overwrite にしてください。");
            }
            options.bKeepExistingFrames = args.Existing == "keep";
            if (!spp.empty() || !args.PathTracingArgument.empty())
            {
                const String name = !spp.empty() ? String("--cutscene-export-spp") : args.PathTracingArgument;
                return invalid(name + " はラスタ描画では使えません。");
            }
            if (!renderer.empty() && renderer != "raster")
            {
                return invalid("ラスタ描画で書き出すには --renderer=raster を指定するか、--renderer を省いてください。");
            }
            if (args.FramesInFlight != "1")
            {
                return invalid("次の描画の直後に画像を受け取るため、--frames-in-flight=1 を指定してください。");
            }
            if (!args.Samples.empty() && (!ParseUnsigned(args.Samples, options.RasterSamples) ||
                                          options.RasterSamples == 0 || options.RasterSamples > 256))
            {
                return invalid("--cutscene-export-samples には 1〜256 の整数を指定してください。");
            }
            if (!args.Shutter.empty() && !ParseRasterShutter(args.Shutter, options.Timing))
            {
                return invalid("--cutscene-export-shutter には秒数を正の整数か分数（a/b）で指定してください。");
            }
            options.Shutter = args.Shutter;
            return true;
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

        const GameModes::CinematicShowcaseSceneEntry* ResolveScene(const String& id, const String& entry, String& error)
        {
            if (const auto* scene = GameModes::FindCinematicShowcaseScene(id.c_str()))
                return scene;

            String names;
            for (size_t i = 0; i < GameModes::GetCinematicShowcaseSceneCount(); ++i)
            {
                const auto* scene = GameModes::GetCinematicShowcaseScene(i);
                if (!scene->CutsceneName)
                    continue;
                if (id == scene->CutsceneName)
                    return scene;
                if (!names.empty())
                    names += "、";
                names += scene->Name;
                names += "（";
                names += scene->CutsceneName;
                names += "）";
            }
            error = entry + " で指定できる場面は " + names + " です。";
            return nullptr;
        }
#endif
    } // namespace

    CutsceneSequenceArgumentResult ParseCutsceneSequenceArguments(
        const VariableArray<String>& args, CutsceneSequenceOptions& outOptions, String& outError)
    {
        outOptions = {};
        outError.clear();
        bool bLegacy = false;
        bool bExport = false;
        for (const auto& arg : args)
        {
            bLegacy |= IsSequenceArgument(arg, "--render-cutscene");
            bExport |= IsSequenceArgument(arg, "--cutscene-export");
        }
        if (!bLegacy && !bExport)
        {
            return Result::NotRequested;
        }
        if (bLegacy && bExport)
        {
            outError = "--render-cutscene と --cutscene-export の引数は併用できません。";
            return Result::Invalid;
        }
        const String entryName = bExport ? "--cutscene-export" : "--render-cutscene";

#if !NORVES_BUILD_DEVELOPMENT
        outError = entryName + " は開発ビルドだけで使えます。";
        return Result::Invalid;
#else
        const auto invalid = [&outError](const String& message)
        {
            outError = message;
            return Result::Invalid;
        };
        CutsceneSequenceOptions options;
        String id, frames, spp, seed, samples, renderer, renderThread, fixedDelta, duration;
        ExportArguments exportArgs;
        struct Argument
        {
            const char* Name;
            String& Value;
            bool bEnabled = true;
        };
        const Argument arguments[] = {
            {"--render-cutscene", id},
            {"--render-cutscene-frames", frames},
            {"--render-cutscene-spp", spp},
            {"--render-cutscene-out", options.OutputDirectory},
            {"--cutscene-export", id},
            {"--cutscene-export-frames", frames},
            {"--cutscene-export-spp", spp},
            {"--cutscene-export-out", options.OutputDirectory},
            {"--cutscene-export-renderer", exportArgs.Renderer},
            {"--cutscene-export-existing", exportArgs.Existing},
            {"--cutscene-export-width", exportArgs.Width},
            {"--cutscene-export-height", exportArgs.Height},
            {"--cutscene-export-samples", exportArgs.Samples},
            {"--cutscene-export-shutter", exportArgs.Shutter},
            {"--frames-in-flight", exportArgs.FramesInFlight, bExport},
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
            if (bExport && name == "--window-size")
            {
                // 値がないときも幅と高さを読んだ後に、必要な引数を具体的に示す。
                if (!exportArgs.WindowSize.empty())
                {
                    return invalid("--window-size が重複しています。");
                }
                exportArgs.WindowSize = arg;
                continue;
            }
            if (bExport && name.find("--path-tracing-") == 0)
            {
                exportArgs.PathTracingArgument = name;
            }
            bool bMatched = false;
            for (const auto& entry : arguments)
            {
                if (!entry.bEnabled || name != entry.Name)
                {
                    continue;
                }
                if (!entry.Value.empty())
                {
                    return invalid(name + " が重複しています。");
                }
                if (equals == String::npos || equals + 1 == arg.size())
                {
                    return invalid(name + " に値を指定してください。");
                }
                entry.Value = arg.substr(equals + 1);
                bMatched = true;
                break;
            }
            if (!bMatched && (IsSequenceArgument(arg, "--render-cutscene") ||
                              IsSequenceArgument(arg, "--cutscene-export")))
            {
                return invalid("連番の書き出しに使えない引数です。 " + name);
            }
        }

        if (id.empty())
        {
            return invalid("連番の書き出しには " + entryName + "=<場面名> が必要です。");
        }
        const auto* scene = ResolveScene(id, entryName, outError);
        if (!scene)
        {
            return Result::Invalid;
        }
        if (!scene->CutsceneName)
        {
            return invalid(entryName + " では動画の場面を連番に書き出せません。");
        }
        options.SceneName = scene->Name;
        options.CutsceneId = scene->CutsceneName;
        if (options.OutputDirectory.empty())
        {
            return invalid(entryName + "-out で出力先を指定してください。");
        }
        if (!frames.empty())
        {
            const auto dash = frames.find('-');
            if (dash == String::npos || !ParseUnsigned(frames.substr(0, dash), options.FirstFrame) ||
                !ParseUnsigned(frames.substr(dash + 1), options.LastFrame) || options.FirstFrame > options.LastFrame)
            {
                return invalid(entryName + "-frames は 0 以上の整数で開始番号-終了番号の順に指定してください。");
            }
            options.bHasFrameRange = true;
        }
        if (bExport && !ApplyExportArguments(exportArgs, renderer, spp, options, outError))
        {
            return Result::Invalid;
        }

        auto& timing = options.Timing;
        const bool bRaster = options.Mode == CutsceneSequenceMode::Raster;
        if (!bRaster)
        {
            if (!spp.empty() && (!ParseUnsigned(spp, options.SamplesPerPixel) ||
                                 options.SamplesPerPixel == 0 || options.SamplesPerPixel > 65536))
            {
                return invalid(entryName + "-spp には 1〜65536 の整数を指定してください。");
            }

            // 描画側が無効な値を無視して既定値を使うと、記録した条件と実際の累積が異なる。
            if (!seed.empty() && (seed.size() > 3 || !ParseUnsigned(seed, options.Seed) || options.Seed > 255))
            {
                return invalid("--path-tracing-sample-batch には 0〜255 の整数を 3 桁以内で指定してください。");
            }
            if (!samples.empty() && (samples.size() > 4 || !ParseUnsigned(samples, options.SamplesPerFrame) ||
                                     options.SamplesPerFrame == 0 || options.SamplesPerFrame > 1024))
            {
                return invalid("--path-tracing-samples-per-frame には 1〜1024 の整数を 4 桁以内で指定してください。");
            }
            if (options.SamplesPerPixel % options.SamplesPerFrame != 0)
            {
                return invalid(entryName + "-spp は --path-tracing-samples-per-frame の倍数にしてください。");
            }
            if (renderer != "path-tracing")
            {
                return invalid("パストレーサーで書き出すには --renderer=path-tracing が必要です。");
            }
        }
        if (renderThread != "st")
        {
            return invalid("連番の書き出しには --render-thread=st が必要です。複数スレッドで描画すると、"
                           "指定した試料数に達したフレームを撮影できないことがあります。");
        }
        if (!NorvesLib::Core::Engine::TryParseFixedFrameDelta(fixedDelta.c_str(), fixedDelta.size(),
                timing.FixedDeltaNumeratorNanoseconds, timing.FixedDeltaDenominator))
        {
            return invalid("--fixed-frame-dt で時計の刻みを正の秒数で指定してください。");
        }
        if (bRaster)
        {
            outOptions = options;
            return Result::Requested;
        }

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
        m_Manifest.Mode = options.Mode;
        m_Manifest.Width = options.Width;
        m_Manifest.Height = options.Height;
        m_Manifest.RasterSamples = options.RasterSamples;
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
        m_bKeepExistingFrames = options.bKeepExistingFrames;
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
        if (m_Phase == Phase::Raster)
        {
            if (auto* director = FindDirector())
            {
                director->ClearAccumulationSample();
            }
        }
        m_Phase = Phase::Failed;
        LOG_ERROR("CUTSCENE_SEQUENCE stage=failed reason=%s frame=%lld %s", reason, m_Frame, message);
        if (Engine::GEngine)
            Engine::GEngine->RequestExit(1);
    }

    void CutsceneSequenceDriver::Start(const Cinematic::CutscenePlayer& player)
    {
        if (!Engine::GEngine)
            return Fail("no_engine", "エンジンを取得できません。");
        const bool bRaster = m_Manifest.Mode == CutsceneSequenceMode::Raster;
        Engine::GEngine->GetWorld().SetRenderInterpolationAllowed(bRaster);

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
        if (bRaster)
        {
            if (m_Manifest.Shutter.empty())
            {
                m_Timing.RasterShutterDenominator = 2 * fps;
                NorvesLib::Core::Container::StringBuilder shutter;
                shutter.AppendFormat("1/%u", 2 * fps);
                m_Manifest.Shutter = shutter.ToString();
            }
            if (!Cinematic::RasterAccumulationPlan::TryCreate(fps, m_Manifest.RasterSamples,
                    m_Timing.RasterShutterNumerator, m_Timing.RasterShutterDenominator, m_RasterPlan, &error))
            {
                return Fail("invalid_raster_plan", error.c_str());
            }
            m_Manifest.StepsPerFrame = m_RasterPlan.GetStepsPerFrame();
        }

        const uint32_t stepsPerSecond = bRaster ? m_RasterPlan.GetStepsPerSecond() : fps;
        const auto failMismatch = [this, fps, stepsPerSecond](const char* option)
        {
            NorvesLib::Core::Container::StringBuilder message;
            if (m_Manifest.Mode == CutsceneSequenceMode::Raster)
            {
                message.AppendFormat("%u fps で 1 フレームを %u 回に分けて描画するには、--fixed-frame-dt=1/%u を指定してください。",
                                     fps, m_Manifest.StepsPerFrame, stepsPerSecond);
            }
            else
            {
                message.AppendFormat("%s の値がタイムラインの %u fps と合いません。%s=1/%u を指定してください。",
                                     option, fps, option, fps);
            }
            Fail("frame_duration_mismatch", message.ToString().c_str());
        };
        // 時計の刻みはナノ秒単位。両方の分数を約分し、掛け算であふれないように比べる。
        constexpr int64_t nanosecondsPerSecond = 1'000'000'000;
        const auto numerator = m_Timing.FixedDeltaNumeratorNanoseconds;
        const auto denominator = m_Timing.FixedDeltaDenominator;
        const auto clockDivisor = std::gcd(numerator, denominator);
        const auto stepDivisor = std::gcd(nanosecondsPerSecond, stepsPerSecond);
        if (numerator / clockDivisor != nanosecondsPerSecond / stepDivisor ||
            denominator / clockDivisor != stepsPerSecond / stepDivisor)
        {
            return failMismatch("--fixed-frame-dt");
        }
        if (!bRaster)
        {
            const double duration = m_Timing.FrameDurationNumerator / m_Timing.FrameDurationDenominator;
            if (std::abs(duration * fps - 1.0) > 1.0e-9)
            {
                return failMismatch("--path-tracing-frame-duration");
            }
        }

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
        m_FrameDuration = 1.0f / static_cast<float>(stepsPerSecond);
        const auto delta = Engine::GEngine->GetTimeSystem().GetFrameTimes().Unscaled;
        if (std::abs(delta - m_FrameDuration) > 1.0e-7)
        {
            if (bRaster)
            {
                LOG_WARNING("CUTSCENE_SEQUENCE 時計の刻みが描画 1 回の長さと異なります。 dt=%g steps_per_second=%u",
                            delta, stepsPerSecond);
            }
            else
            {
                LOG_WARNING("CUTSCENE_SEQUENCE 時計の刻みがタイムラインの 1 フレームと異なります。 dt=%g fps=%u",
                            delta, m_Manifest.FrameRate);
            }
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
        if (m_Phase != Phase::Settling && m_Phase != Phase::Advance && m_Phase != Phase::Raster)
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
            if (m_Manifest.Mode == CutsceneSequenceMode::Raster)
            {
                m_Phase = Phase::Raster;
                m_Frame = m_Manifest.FirstFrame;
                return m_Raster.DrivePlayer(*this, player, *director);
            }
            director->SetSequenceFrame(1, m_FrameDuration);
            m_Phase = Phase::Preroll;
        }
        else if (m_Phase == Phase::Raster)
        {
            return m_Raster.DrivePlayer(*this, player, *director);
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
        if (m_Manifest.Mode == CutsceneSequenceMode::Raster && m_Phase != Phase::Failed && m_Phase != Phase::Done)
        {
            m_Raster.OnPreRender(*this, renderWorld);
        }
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
        const bool bFirst = m_Frame == m_Manifest.FirstFrame;
        // 寸法を指定しなかったときは、最初の画像の寸法を残りのフレームにも使う。
        if (bFirst && m_Manifest.Width == 0)
        {
            m_Manifest.Width = frame.Width;
            m_Manifest.Height = frame.Height;
        }
        else if (frame.Width != m_Manifest.Width || frame.Height != m_Manifest.Height)
        {
            Fail("resolution_mismatch", bFirst ? "撮影した画像の寸法が指定した幅と高さに一致しません。"
                                               : "画像の寸法が最初のフレームと異なります。");
            return false;
        }

        return SaveFrame(pixels, frame.PathTracingSampleCount);
    }

    bool CutsceneSequenceDriver::SaveFrame(const VariableArray<float>& pixels, uint32_t samples)
    {
        // ラスタでは範囲の先頭が保存済みのことがある。最初に保存する画像の寸法が決まってから記録する。
        if (!m_bManifestSaved)
        {
            if (!WriteCutsceneSequenceManifest(m_Manifest))
            {
                Fail("manifest_save_failed", "連番の撮影条件を保存できません。");
                return false;
            }
            m_bManifestSaved = true;
        }

        const auto& directory = m_Manifest.OutputDirectory;
        const auto& name = m_Manifest.GetOutputName();
        const auto index = static_cast<uint32_t>(m_Frame);
        const bool bSaved = m_Manifest.Mode == CutsceneSequenceMode::Legacy
            ? Rendering::WritePathTracingExrFrame(directory.c_str(), name.c_str(), m_Manifest.Seed,
                                                  m_Manifest.SamplesPerPixel, index, m_Manifest.Width, m_Manifest.Height,
                                                  pixels.data(), pixels.size())
            : Rendering::WriteSequenceExrFrame(directory.c_str(), name.c_str(), index, m_Manifest.Width, m_Manifest.Height,
                                               pixels.data(), pixels.size());
        if (!bSaved)
        {
            Fail("exr_save_failed", "EXR を保存できません。");
            return false;
        }
        if (!AppendCutsceneSequenceFrameLog(directory, name, m_Frame, samples))
        {
            Fail("frame_log_failed", "フレームの累積試料数を記録できません。");
            return false;
        }
        return true;
    }

    void CutsceneSequenceDriver::OnPostRender(Rendering::RenderWorld& renderWorld)
    {
        if (m_Manifest.Mode == CutsceneSequenceMode::Raster && m_Phase != Phase::Failed && m_Phase != Phase::Done)
        {
            m_Raster.OnPostRender(*this, renderWorld);
            if (m_Phase == Phase::Done)
            {
                if (auto* director = FindDirector())
                {
                    director->ClearAccumulationSample();
                }
                LOG_INFO("CUTSCENE_SEQUENCE stage=done frames=%lld out=%s",
                         m_Manifest.LastFrame - m_Manifest.FirstFrame + 1, m_Manifest.OutputDirectory.c_str());
                Engine::GEngine->RequestExit(0);
                return;
            }
        }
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
