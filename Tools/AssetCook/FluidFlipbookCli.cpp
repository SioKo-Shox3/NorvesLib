// 煙の記述を読み、連番画像と粒の定義に加える JSON を書き出す。
#include "FluidFlipbookCli.h"

#include "FluidFlipbookBaker.h"
#include "NativeCookArguments.h"
#include "Platform/PlatformFile.h"
#include "Rendering/PngWriter16.h"
#include "Text/JsonWriter.h"
#include "Thread/JobSystem.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <Windows.h>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        namespace Platform = Core::Platform;
        using Core::Container::AnsiString;
        using Core::Container::VariableArray;
        using Core::Container::WideString;

        constexpr char Prefix[] = "fluid-flipbook:";
        constexpr char InlinePrefix[] = "--generate=fluid-flipbook:";

        struct Options
        {
            AnsiString Input;
            AnsiString Directory;
            uint32_t Threads = 0;
        };

        bool IsFluidCommand(int argc, char** argv)
        {
            // 既存のコマンドには引数の再解釈や個数制限を加えない。
            for (int i = 1; argv && i < argc; ++i)
            {
                if (argv[i] && (std::strncmp(argv[i], InlinePrefix, sizeof(InlinePrefix) - 1) == 0 ||
                    (std::strcmp(argv[i], "--generate") == 0 && i + 1 < argc && argv[i + 1] &&
                     std::strncmp(argv[i + 1], Prefix, sizeof(Prefix) - 1) == 0)))
                {
                    return true;
                }
            }
            return false;
        }

        bool ParseOptions(const VariableArray<AnsiString>& args, Options& options)
        {
            for (size_t i = 1; i < args.size(); ++i)
            {
                const auto& key = args[i];
                if (key.find(InlinePrefix) == 0 && options.Input.empty())
                {
                    options.Input = key.substr(sizeof(InlinePrefix) - 1);
                    if (options.Input.empty())
                    {
                        return false;
                    }
                    continue;
                }
                if (++i == args.size() || args[i].empty() || args[i].find("--") == 0)
                {
                    return false;
                }
                const auto& value = args[i];
                if (key == "--generate" && options.Input.empty() && value.find(Prefix) == 0 && value.size() >= sizeof(Prefix))
                {
                    options.Input = value.substr(sizeof(Prefix) - 1);
                }
                else if (key == "--out" && options.Directory.empty())
                {
                    options.Directory = value;
                }
                else if (key == "--threads" && options.Threads == 0)
                {
                    const char* end = value.data() + value.size();
                    const auto parsed = std::from_chars(value.data(), end, options.Threads);
                    if (parsed.ec != std::errc{} || parsed.ptr != end || options.Threads < 1 || options.Threads > 64)
                    {
                        return false;
                    }
                }
                else
                {
                    return false;
                }
            }
            if (options.Threads == 0)
            {
                options.Threads = std::clamp(Thread::Thread::GetHardwareConcurrency(), 1u, 64u);
            }
            return !options.Input.empty();
        }

        bool CheckDestination(const WideString& input, const AnsiString& path)
        {
            WideString output;
            if (Platform::ToNativePath(path, output) != 0)
            {
                std::fprintf(stderr, "出力先のパス「%s」が不正です。\n", path.c_str());
                return false;
            }
            // 絶対パスの表記に加え、既存の別名やハードリンクも照合する。
            std::error_code error;
            if (CompareStringOrdinal(input.c_str(), -1, output.c_str(), -1, TRUE) == CSTR_EQUAL ||
                std::filesystem::equivalent(input.c_str(), output.c_str(), error))
            {
                std::fprintf(stderr, "出力先「%s」が煙の記述ファイルと同じです。\n", path.c_str());
                return false;
            }
            if (error && error != std::errc::no_such_file_or_directory)
            {
                std::fprintf(stderr, "出力先「%s」を確認できません。\n", path.c_str());
                return false;
            }
            return true;
        }

        bool WriteOutput(const AnsiString& path, Core::Container::Span<const uint8_t> bytes)
        {
            const auto written = Platform::WriteFileAtomic(path, bytes, false);
            if (!written.bSuccess)
            {
                std::fprintf(stderr, "「%s」に書き込めません。%s\n", path.c_str(), written.Message.c_str());
            }
            return written.bSuccess;
        }

        bool WriteImage(const AnsiString& path, const FluidFlipbookImage& image)
        {
            VariableArray<uint8_t> png;
            if (!Core::Rendering::EncodePng8(image.Width, image.Height, Core::Rendering::PngColorType::Rgb,
                                             image.Rgb.data(), image.Rgb.size(), png))
            {
                std::fprintf(stderr, "「%s」の PNG を作れません。\n", path.c_str());
                return false;
            }
            return WriteOutput(path, png);
        }

        bool WriteFlipbook(const AnsiString& path, const AnsiString& texture, const AnsiString& motion,
                           const FluidFlipbookSpec& spec, const FluidFlipbookResult& result)
        {
            Core::JsonWriter json(true);
            json.BeginObject();
            json.WriteString("name", spec.Name);
            json.WriteString("texture", texture);
            json.WriteString("motion_texture", motion);
            json.WriteUInt64("columns", spec.Atlas.Columns);
            json.WriteUInt64("rows", spec.Atlas.Rows);
            json.WriteUInt64("frame_count", spec.Atlas.FrameCount);
            json.WriteNumber("frames_per_second", result.FramesPerSecond);
            json.WriteUInt64("start_frame", 0);
            json.WriteBool("loop", spec.Loop.bEnabled);
            json.WriteString("content", "DensityTemperature");
            json.BeginArray("motion_scale");
            json.WriteNumberElement(result.MotionScaleX);
            json.WriteNumberElement(result.MotionScaleY);
            json.EndArray();
            json.EndObject();
            if (!json.IsComplete())
            {
                std::fputs("連番画像の JSON を作れません。\n", stderr);
                return false;
            }
            const auto text = json.ToString() + '\n';
            return WriteOutput(path, {reinterpret_cast<const uint8_t*>(text.data()), text.size()});
        }

        bool Bake(const FluidFlipbookSpec& spec, uint32_t threads, FluidFlipbookResult& result, AnsiString& error)
        {
            if (threads == 1)
            {
                return BakeFluidFlipbook(spec, nullptr, result, error);
            }

            struct Workers
            {
                Thread::JobSystem& Jobs = Thread::JobSystem::Get();

                ~Workers()
                {
                    Jobs.Shutdown();
                }
            } workers;
            workers.Jobs.Initialize(threads - 1);
            return BakeFluidFlipbook(spec, &workers.Jobs, result, error);
        }

        void Report(const FluidFlipbookSpec& spec, const FluidFlipbookResult& result, uint32_t threads, uint64_t ms)
        {
            const auto& atlas = spec.Atlas;
            if (!std::has_single_bit(atlas.FrameWidth) || !std::has_single_bit(atlas.FrameHeight))
            {
                std::fputs("注意: コマの幅と高さをそれぞれ 2 の累乗にすると、縮小時のちらつきを抑えられます。\n", stderr);
            }
            if (result.ClippedDensity || result.ClippedTemperature || result.ClippedMotion)
            {
                std::fputs("注意: 記録範囲を超えた画素があります。密度、温度の上限と動きの倍率を確認してください。\n", stderr);
            }
            std::printf("FLUID_FLIPBOOK name=%s frames=%u atlas=%ux%u grid=%ux%u steps=%llu pressure_iterations=%u "
                        "density_max=%.17g temperature_max=%.17g motion_scale=%.9g,%.9g "
                        "clipped_density=%llu clipped_temperature=%llu clipped_motion=%llu threads=%u ms=%llu\n",
                        spec.Name.c_str(), atlas.FrameCount, result.DensityTemperature.Width, result.DensityTemperature.Height,
                        atlas.FrameWidth * atlas.CellsPerPixel, atlas.FrameHeight * atlas.CellsPerPixel,
                        result.Steps, result.MaxPressureIterations, result.DensityMax, result.TemperatureMax,
                        result.MotionScaleX, result.MotionScaleY, result.ClippedDensity, result.ClippedTemperature,
                        result.ClippedMotion, threads, ms);
        }

        bool Generate(const Options& options)
        {
            const auto start = GetTickCount64();
            VariableArray<uint8_t> bytes;
            const auto read = Platform::ReadFileBytes(options.Input, bytes);
            if (!read.bSuccess)
            {
                std::fprintf(stderr, "煙の記述「%s」を読み取れません。%s\n", options.Input.c_str(), read.Message.c_str());
                return false;
            }
            FluidFlipbookSpec spec;
            AnsiString error;
            if (!ParseFluidFlipbookSpec(bytes, spec, error))
            {
                std::fprintf(stderr, "煙の記述「%s」に誤りがあります。%s\n", options.Input.c_str(), error.c_str());
                return false;
            }

            WideString input;
            AnsiString absolute;
            if (Platform::ToNativePath(options.Input, input) != 0 ||
                Platform::GetAbsolutePath(options.Directory.empty() ? options.Input : options.Directory, absolute) != 0)
            {
                std::fputs("煙の記述または出力先の絶対パスを取得できません。\n", stderr);
                return false;
            }
            const auto directory = options.Directory.empty() ? Platform::GetParentPath(absolute) : absolute;
            const auto textureName = spec.Name + "_density_temperature.png";
            const auto motionName = spec.Name + "_motion.png";
            const auto texture = Platform::JoinPath(directory, textureName);
            const auto motion = Platform::JoinPath(directory, motionName);
            const auto json = Platform::JoinPath(directory, spec.Name + ".flipbook.json");
            if (!CheckDestination(input, texture) || !CheckDestination(input, motion) || !CheckDestination(input, json))
            {
                return false;
            }
            const auto created = Platform::CreateDirectories(directory);
            if (!created.bSuccess)
            {
                std::fprintf(stderr, "出力先「%s」を作成できません。%s\n", directory.c_str(), created.Message.c_str());
                return false;
            }

            FluidFlipbookResult result;
            if (!Bake(spec, options.Threads, result, error))
            {
                std::fprintf(stderr, "煙の連番画像を生成できません。%s\n", error.c_str());
                return false;
            }

            const auto folder = Platform::NormalizePathLexically(directory, '/') + '/';
            constexpr char root[] = "/Assets/";
            const auto pos = folder.FindLast(root);
            AnsiString relative;
            if (pos == AnsiString::npos)
            {
                std::fputs("注意: 出力先が Assets の下にないため、JSON には画像のファイル名だけを書きます。\n", stderr);
            }
            else
            {
                relative = folder.substr(pos + sizeof(root) - 1);
            }

            // 参照先の画像が両方そろってから粒の定義を公開する。
            if (!WriteImage(texture, result.DensityTemperature) || !WriteImage(motion, result.Motion) ||
                !WriteFlipbook(json, relative + textureName, relative + motionName, spec, result))
            {
                return false;
            }
            Report(spec, result, options.Threads, GetTickCount64() - start);
            return true;
        }
    }

    bool RunFluidFlipbookCommand(int argc, char** argv, int& outExitCode)
    {
        if (!IsFluidCommand(argc, argv))
        {
            return false;
        }
        outExitCode = 1;
        try
        {
            VariableArray<AnsiString> args;
            AnsiString error;
            Options options;
            if (!Detail::CollectNativeCookArguments(argc, argv, args, error) || !ParseOptions(args, options))
            {
                std::fputs("使い方: AssetCook --generate fluid-flipbook:<記述のパス> [--out <フォルダ>] [--threads <1～64>]\n", stderr);
                outExitCode = 2;
                return true;
            }
            outExitCode = Generate(options) ? 0 : 1;
        }
        catch (...)
        {
            std::fputs("煙の連番画像の生成を完了できませんでした。\n", stderr);
        }
        return true;
    }
}
