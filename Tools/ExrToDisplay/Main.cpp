// 線形 RGB の EXR 連番を ACES 2.0 SDR と sRGB で変換し、標準出力に rgb48le で書き出す。
#include "Logging/Logger.h"
#include "Platform/PlatformFile.h"
#include "Platform/PlatformString.h"
#include "Rendering/AcesOutputLut.h"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <fcntl.h>
#include <io.h>
#include <iterator>

namespace
{
    using namespace NorvesLib::Core;
    using Container::String;
    using Container::VariableArray;

    struct Options
    {
        String InputDir;
        String Name;
        String LutPath;
        uint32_t First = 0;
        uint32_t Count = 0;
        uint32_t Width = 0;
        uint32_t Height = 0;
        float Exposure = 1.0f;
    };

    template <typename T>
    bool ParseNumber(const String& text, T& value)
    {
        if (text.empty())
        {
            return false;
        }
        const char* end = text.data() + text.size();
        const auto result = std::from_chars(text.data(), end, value);
        return result.ec == std::errc{} && result.ptr == end;
    }

    bool ParseArguments(int argc, wchar_t** argv, Options& options)
    {
        String first, count, width, height, exposure;
        struct Argument
        {
            const wchar_t* Key;
            String& Value;
        };
        Argument arguments[] = {
            {L"--input-dir", options.InputDir}, {L"--name", options.Name},
            {L"--first", first}, {L"--count", count}, {L"--width", width}, {L"--height", height},
            {L"--lut", options.LutPath}, {L"--exposure", exposure}};

        for (int i = 1; i < argc; i += 2)
        {
            auto* argument = std::find_if(std::begin(arguments), std::end(arguments), [&](const Argument& item)
            {
                return std::wcscmp(item.Key, argv[i]) == 0;
            });
            if (argument == std::end(arguments) || !argument->Value.empty() || i + 1 == argc)
            {
                return false;
            }
            const wchar_t* value = argv[i + 1];
            if (!*value || std::wcsncmp(value, L"--", 2) == 0 ||
                !Platform::WideToUtf8(value, std::wcslen(value), argument->Value))
            {
                return false;
            }
        }

        // 最後の番号が uint32_t に収まり、Core が RGBA の配列を確保できる寸法に限る。
        return !options.InputDir.empty() && !options.Name.empty() && !options.LutPath.empty() &&
               !std::strpbrk(options.Name.c_str(), "\\/:*?\"<>|") &&
               ParseNumber(first, options.First) && ParseNumber(count, options.Count) &&
               options.Count > 0 && options.Count - 1 <= UINT32_MAX - options.First &&
               ParseNumber(width, options.Width) && options.Width > 0 && options.Width <= INT32_MAX &&
               ParseNumber(height, options.Height) && options.Height > 0 && options.Height <= INT32_MAX &&
               options.Width <= SIZE_MAX / sizeof(float) / 4 / options.Height &&
               (exposure.empty() || ParseNumber(exposure, options.Exposure)) &&
               std::isfinite(options.Exposure) && options.Exposure > 0.0f;
    }

    String FramePath(const Options& options, uint32_t frame)
    {
        char suffix[32];
        std::snprintf(suffix, sizeof(suffix), "_frame%06u.exr", frame);
        return Platform::JoinPath(options.InputDir, options.Name + suffix);
    }

    bool WriteFrame(const Options& options, const Rendering::AcesOutputLut& lut, uint32_t frame,
                    VariableArray<uint16_t>& rgb)
    {
        Rendering::RgbaFloatImage image;
        const String path = FramePath(options, frame);
        if (!Rendering::ReadExrRgba(path.c_str(), image))
        {
            std::fprintf(stderr, "フレーム %u の EXR「%s」を読み込めません。\n", frame, path.c_str());
            return false;
        }
        if (image.Width != options.Width || image.Height != options.Height)
        {
            std::fprintf(stderr, "フレーム %u の寸法は %u×%u です。指定した %u×%u と一致しません。\n",
                         frame, image.Width, image.Height, options.Width, options.Height);
            return false;
        }

        // 途中で不正な値が見つかっても、そのフレームの一部だけが出力されないようにする。
        rgb.resize(image.Values.size() / 4 * 3);
        size_t output = 0;
        for (size_t i = 0; i < image.Values.size(); i += 4)
        {
            const float* pixel = image.Values.data() + i;
            const float exposed[3] = {pixel[0] * options.Exposure, pixel[1] * options.Exposure,
                                      pixel[2] * options.Exposure};
            if (!std::isfinite(exposed[0]) || !std::isfinite(exposed[1]) ||
                !std::isfinite(exposed[2]) || !std::isfinite(pixel[3]))
            {
                std::fprintf(stderr, "フレーム %u の画素に NaN または無限大が含まれています（露出適用後）。\n", frame);
                return false;
            }
            float display[3];
            Rendering::ApplyAcesOutputLut(lut, exposed, display);
            for (float channel : display)
            {
                rgb[output++] = static_cast<uint16_t>(std::lround(Rendering::EncodeSrgb(channel) * 65535.0));
            }
        }

        static_assert(std::endian::native == std::endian::little);
        if (std::fwrite(rgb.data(), sizeof(uint16_t), rgb.size(), stdout) != rgb.size() ||
            std::fflush(stdout) != 0 || std::ferror(stdout))
        {
            std::fprintf(stderr, "フレーム %u を標準出力に書き込めませんでした。\n", frame);
            return false;
        }
        return true;
    }

    bool ConvertSequence(const Options& options)
    {
        for (uint32_t i = 0; i < options.Count; ++i)
        {
            const uint32_t frame = options.First + i;
            const String path = FramePath(options, frame);
            if (!Platform::FileExists(path))
            {
                std::fprintf(stderr, "フレーム %u の EXR「%s」が見つかりません。\n", frame, path.c_str());
                return false;
            }
        }

        Rendering::AcesOutputLut lut;
        if (!Rendering::LoadAcesOutputLut(options.LutPath.c_str(), lut))
        {
            std::fprintf(stderr, "LUT「%s」を読み込めません。\n", options.LutPath.c_str());
            return false;
        }

        VariableArray<uint16_t> rgb;
        for (uint32_t i = 0; i < options.Count; ++i)
        {
            const uint32_t frame = options.First + i;
            try
            {
                if (!WriteFrame(options, lut, frame, rgb))
                {
                    return false;
                }
            }
            catch (...)
            {
                std::fprintf(stderr, "フレーム %u の変換中に例外が発生しました。\n", frame);
                return false;
            }
            std::fprintf(stderr, "フレーム %u を出力しました（%u/%u 枚）。\n", frame, i + 1, options.Count);
        }
        return true;
    }
} // namespace

int wmain(int argc, wchar_t** argv)
{
    try
    {
        Options options;
        if (!ParseArguments(argc, argv, options))
        {
            std::fputs("使い方  ExrToDisplay --input-dir <フォルダ> --name <連番の名前> --first <開始番号> "
                       "--count <枚数> --width <幅> --height <高さ> --lut <LUT のパス> [--exposure <倍率>]\n"
                       "開始番号は 0 以上、枚数と幅と高さは 1 以上の整数、倍率は正の有限値で指定してください。\n",
                       stderr);
            return 2;
        }
        if (_setmode(_fileno(stdout), _O_BINARY) == -1)
        {
            std::fputs("標準出力をバイナリモードに切り替えられません。\n", stderr);
            return 1;
        }
#if NORVES_ENABLE_LOGGING
        // Core はエラー以上を標準エラーに、それより低いレベルを標準出力に送る。
        Logging::LogConfig config;
        config.outputType = Logging::LogOutput::Console;
        config.consoleMinLevel = Logging::LogLevel::Error;
        config.bAsyncLogging = false;
        if (!Logging::Logger::GetInstance().Initialize(config))
        {
            std::fputs("ログの出力先を設定できません。\n", stderr);
            return 1;
        }
#endif
        return ConvertSequence(options) ? 0 : 1;
    }
    catch (...)
    {
        std::fputs("変換の準備中に例外が発生しました。\n", stderr);
        return 1;
    }
}
