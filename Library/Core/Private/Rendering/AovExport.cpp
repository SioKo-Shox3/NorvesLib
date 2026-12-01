// 撮影の AOV の GBuffer の値とカメラから、メートルの深度・ビュー空間の法線・空のマスクを作り、EXR と PNG と aov.json の export 節に書く。
#include "Rendering/AovExport.h"

#include "Debug/DebugConfig.h"
#include "Logging/LogMacros.h"
#include "Rendering/ExrImageWriter.h"
#include "Rendering/FrameCaptureTypes.h"
#include "Rendering/PngWriter16.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace NorvesLib::Core::Rendering
{
    const char* GetAovDepthPngMappingName(AovDepthPngMapping mapping)
    {
        switch (mapping)
        {
        case AovDepthPngMapping::Inverse:
            return "inverse";
        case AovDepthPngMapping::Linear:
            return "linear";
        case AovDepthPngMapping::Log:
        default:
            return "log";
        }
    }

    float MapDepthToPng(float depthZMeters, AovDepthPngMapping mapping, float nearMeters, float farMeters)
    {
        if (!(std::isfinite(depthZMeters) && depthZMeters > 0.0f))
        {
            return 0.0f;
        }
        const double z = depthZMeters;
        const double zn = nearMeters;
        const double zf = farMeters;
        double d = 0.0;
        switch (mapping)
        {
        case AovDepthPngMapping::Inverse:
            d = (1.0 / z - 1.0 / zf) / (1.0 / zn - 1.0 / zf);
            break;
        case AovDepthPngMapping::Linear:
            d = 1.0 - (z - zn) / (zf - zn);
            break;
        case AovDepthPngMapping::Log:
        default:
            d = 1.0 - std::log(z / zn) / std::log(zf / zn);
            break;
        }
        if (!std::isfinite(d))
        {
            return 0.0f;
        }
        return static_cast<float>(std::clamp(d, 0.0, 1.0));
    }

#if NORVES_BUILD_DEVELOPMENT
    namespace
    {
        using Container::String;
        using Container::VariableArray;

        constexpr double Pi = 3.14159265358979323846;

        // argument が prefix で始まれば、prefix の後ろの値の先頭を返す。始まらなければ nullptr。
        const char* GetOptionValue(const String& argument, const char* prefix)
        {
            const size_t length = std::strlen(prefix);
            if (argument.size() < length || std::strncmp(argument.c_str(), prefix, length) != 0)
            {
                return nullptr;
            }
            return argument.c_str() + length;
        }

        // 有限の正の数（m）を末尾まで読めたら true。
        bool ParsePositiveMeters(const char* text, float& outValue)
        {
            if (!text || text[0] == '\0' || text[0] == ' ' || text[0] == '\t')
            {
                return false;
            }
            char* end = nullptr;
            errno = 0;
            const float value = std::strtof(text, &end);
            if (end == text || *end != '\0' || errno == ERANGE || !std::isfinite(value) || !(value > 0.0f))
            {
                return false;
            }
            outValue = value;
            return true;
        }

        // --aov-export= のカンマ区切りの一覧を足し合わせる。空の項目・知らない名前があれば false。
        bool ParseExportItems(const char* list, AovExportOptions& options)
        {
            bool bOk = true;
            const char* current = list;
            while (true)
            {
                const char* comma = std::strchr(current, ',');
                const size_t length = comma ? static_cast<size_t>(comma - current) : std::strlen(current);
                const auto matches = [current, length](const char* name)
                {
                    return std::strlen(name) == length && std::strncmp(current, name, length) == 0;
                };
                if (matches("depth_z"))
                {
                    options.bDepthZ = true;
                }
                else if (matches("depth_dist"))
                {
                    options.bDepthDistance = true;
                }
                else if (matches("normal_view"))
                {
                    options.bNormalView = true;
                }
                else if (matches("mask"))
                {
                    options.bMask = true;
                }
                else if (matches("all"))
                {
                    options.bDepthZ = true;
                    options.bDepthDistance = true;
                    options.bNormalView = true;
                    options.bMask = true;
                }
                else
                {
                    NORVES_LOG_ERROR("AovExport",
                                     "--aov-export の項目が不正です: \"%.*s\"（depth_z・depth_dist・normal_view・mask・all のどれか）",
                                     static_cast<int>(length), current);
                    bOk = false;
                }
                if (!comma)
                {
                    break;
                }
                current = comma + 1;
            }
            return bOk;
        }

        // printf の書式で JSON の文字列を後ろへ足す（長さは事前に測るので切れない）。
        void AppendFormat(VariableArray<char>& out, const char* format, ...)
        {
            va_list arguments;
            va_start(arguments, format);
            va_list measure;
            va_copy(measure, arguments);
            const int length = std::vsnprintf(nullptr, 0, format, measure);
            va_end(measure);
            if (length > 0)
            {
                const size_t offset = out.size();
                out.resize(offset + static_cast<size_t>(length) + 1u);
                std::vsnprintf(out.data() + offset, static_cast<size_t>(length) + 1u, format, arguments);
                out.resize(offset + static_cast<size_t>(length));
            }
            va_end(arguments);
        }

        // パスの末尾の名前（区切りの後）を JSON に書ける ASCII で引用符つきで足す（ASCII でない文字・制御文字・引用符は '_'）。
        void AppendQuotedFileName(VariableArray<char>& out, const String& path)
        {
            size_t start = 0;
            for (size_t index = 0; index < path.size(); ++index)
            {
                if (path[index] == '\\' || path[index] == '/')
                {
                    start = index + 1;
                }
            }
            out.push_back('"');
            for (size_t index = start; index < path.size(); ++index)
            {
                const unsigned char ch = static_cast<unsigned char>(path[index]);
                const bool bPlain = ch >= 0x20u && ch < 0x7Fu && ch != '"' && ch != '\\';
                out.push_back(bPlain ? static_cast<char>(ch) : '_');
            }
            out.push_back('"');
        }

        const char* GetDepthMappingFormula(AovDepthPngMapping mapping)
        {
            switch (mapping)
            {
            case AovDepthPngMapping::Inverse:
                return "d = (1/z - 1/far) / (1/near - 1/far)";
            case AovDepthPngMapping::Linear:
                return "d = 1 - (z - near) / (far - near)";
            case AovDepthPngMapping::Log:
            default:
                return "d = 1 - log(z / near) / log(far / near)";
            }
        }

        uint8_t ToUnorm8(double value)
        {
            return static_cast<uint8_t>(std::lround(std::clamp(value, 0.0, 1.0) * 255.0));
        }
    }

    bool TryParseAovExportArgument(const Container::String& argument, AovExportOptions& options)
    {
        if (const char* value = GetOptionValue(argument, "--aov-export="))
        {
            if (!ParseExportItems(value, options))
            {
                options.bValid = false;
            }
            return true;
        }
        if (const char* value = GetOptionValue(argument, "--depth-png-mapping="))
        {
            if (std::strcmp(value, "log") == 0)
            {
                options.DepthPngMapping = AovDepthPngMapping::Log;
            }
            else if (std::strcmp(value, "inverse") == 0)
            {
                options.DepthPngMapping = AovDepthPngMapping::Inverse;
            }
            else if (std::strcmp(value, "linear") == 0)
            {
                options.DepthPngMapping = AovDepthPngMapping::Linear;
            }
            else
            {
                NORVES_LOG_ERROR("AovExport", "--depth-png-mapping の値が不正です: \"%s\"（log・inverse・linear のどれか）", value);
                options.bValid = false;
            }
            return true;
        }
        if (const char* value = GetOptionValue(argument, "--depth-near="))
        {
            if (!ParsePositiveMeters(value, options.DepthNearMeters))
            {
                NORVES_LOG_ERROR("AovExport", "--depth-near の値が不正です: \"%s\"（有限の正の数 m）", value);
                options.bValid = false;
            }
            return true;
        }
        if (const char* value = GetOptionValue(argument, "--depth-far="))
        {
            if (!ParsePositiveMeters(value, options.DepthFarMeters))
            {
                NORVES_LOG_ERROR("AovExport", "--depth-far の値が不正です: \"%s\"（有限の正の数 m）", value);
                options.bValid = false;
            }
            return true;
        }
        return false;
    }

    bool BuildAovExportImages(const CapturedAov& aov, AovExportImages& outImages)
    {
        outImages = AovExportImages{};
        const CapturedImage& geometry = aov.Geometry;
        const FrameCaptureAovCamera& camera = aov.Camera;
        if (!aov.bValid || !camera.bValid || geometry.Format != RHI::Format::R32G32B32A32_FLOAT ||
            geometry.BytesPerPixel != 16u || geometry.Width == 0u || geometry.Height == 0u)
        {
            return false;
        }
        const uint64_t tightRowPitch = static_cast<uint64_t>(geometry.Width) * geometry.BytesPerPixel;
        if (geometry.RowPitchBytes < tightRowPitch ||
            geometry.Pixels.size() < static_cast<size_t>(geometry.RowPitchBytes) * geometry.Height)
        {
            return false;
        }
        const double verticalFov = camera.VerticalFieldOfViewDegrees;
        const double aspectRatio = camera.AspectRatio;
        if (!camera.bOrthographic &&
            !(std::isfinite(verticalFov) && verticalFov > 0.0 && verticalFov < 180.0 &&
              std::isfinite(aspectRatio) && aspectRatio > 0.0))
        {
            return false;
        }

        const uint32_t width = geometry.Width;
        const uint32_t height = geometry.Height;
        const size_t pixelCount = static_cast<size_t>(width) * height;
        outImages.Width = width;
        outImages.Height = height;
        outImages.DepthZ.assign(pixelCount, 0.0f);
        outImages.DepthDistance.assign(pixelCount, 0.0f);
        outImages.Mask.assign(pixelCount, 0.0f);
        outImages.NormalView.assign(pixelCount * 3u, 0.0f);

        const double tanHalfFov = camera.bOrthographic ? 0.0 : std::tan(verticalFov * Pi / 180.0 * 0.5);
        const double right[3] = {camera.Right[0], camera.Right[1], camera.Right[2]};
        const double up[3] = {camera.Up[0], camera.Up[1], camera.Up[2]};
        const double forward[3] = {camera.Forward[0], camera.Forward[1], camera.Forward[2]};
        for (uint32_t y = 0u; y < height; ++y)
        {
            const uint8_t* sourceRow = geometry.Pixels.data() + static_cast<size_t>(geometry.RowPitchBytes) * y;
            // 画素の中心の視線の、前方向 1 m あたりの上向きの成分（行 0 が画像の上）
            const double sy = (1.0 - 2.0 * (static_cast<double>(y) + 0.5) / height) * tanHalfFov;
            for (uint32_t x = 0u; x < width; ++x)
            {
                float texel[4] = {};
                std::memcpy(texel, sourceRow + static_cast<size_t>(x) * 16u, sizeof(texel));
                const float depth = texel[3];
                if (!(std::isfinite(depth) && depth > 0.0f))
                {
                    // 空: 深度 0・マスク 0・法線 (0,0,0) のまま
                    continue;
                }
                const size_t index = static_cast<size_t>(y) * width + x;
                outImages.DepthZ[index] = depth;
                outImages.Mask[index] = 1.0f;

                double distance = depth;
                if (!camera.bOrthographic)
                {
                    const double sx = (2.0 * (static_cast<double>(x) + 0.5) / width - 1.0) * tanHalfFov * aspectRatio;
                    distance = static_cast<double>(depth) * std::sqrt(1.0 + sx * sx + sy * sy);
                }
                const float distanceValue = static_cast<float>(distance);
                outImages.DepthDistance[index] = std::isfinite(distanceValue) ? distanceValue : 0.0f;

                const double normal[3] = {texel[0], texel[1], texel[2]};
                const double lengthSquared = normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2];
                if (!std::isfinite(lengthSquared) || !(lengthSquared > 1.0e-16))
                {
                    continue;
                }
                const double inverseLength = 1.0 / std::sqrt(lengthSquared);
                const double unit[3] = {normal[0] * inverseLength, normal[1] * inverseLength, normal[2] * inverseLength};
                const double view[3] = {
                    unit[0] * right[0] + unit[1] * right[1] + unit[2] * right[2],
                    unit[0] * up[0] + unit[1] * up[1] + unit[2] * up[2],
                    -(unit[0] * forward[0] + unit[1] * forward[1] + unit[2] * forward[2])};
                for (uint32_t axis = 0u; axis < 3u; ++axis)
                {
                    const float component = static_cast<float>(view[axis]);
                    outImages.NormalView[index * 3u + axis] = std::isfinite(component) ? component : 0.0f;
                }
            }
        }
        return true;
    }

    bool WriteAovExportFiles(const CapturedAov& aov, const Container::String& basePath,
                             const AovExportOptions& options, AovExportFiles& outFiles)
    {
        outFiles = AovExportFiles{};
        if (!options.bValid)
        {
            NORVES_LOG_ERROR("AovExport", "AOV の書き出しの引数が不正なので書き出しません");
            return false;
        }
        const float nearMeters = options.DepthNearMeters;
        const float farMeters = options.DepthFarMeters;
        if (!(std::isfinite(nearMeters) && std::isfinite(farMeters) && nearMeters > 0.0f && nearMeters < farMeters))
        {
            NORVES_LOG_ERROR("AovExport", "深度の PNG の近遠が不正です: near=%.9g far=%.9g（0 < near < far）",
                             static_cast<double>(nearMeters), static_cast<double>(farMeters));
            return false;
        }
        if (!options.IsAnyRequested())
        {
            return true;
        }
        AovExportImages images;
        if (!BuildAovExportImages(aov, images))
        {
            NORVES_LOG_ERROR("AovExport", "AOV から深度と法線を作れません（AOV の形かカメラが無効）");
            return false;
        }
        const uint32_t width = images.Width;
        const uint32_t height = images.Height;
        const size_t pixelCount = static_cast<size_t>(width) * height;

        if (options.bDepthZ || options.bDepthDistance || options.bMask)
        {
            ExrImageChannel channels[3] = {};
            uint32_t channelCount = 0u;
            if (options.bDepthZ)
            {
                channels[channelCount++] = {"Z", ExrPixelType::Float32, images.DepthZ.data(), 1u};
            }
            if (options.bDepthDistance)
            {
                channels[channelCount++] = {"distance", ExrPixelType::Float32, images.DepthDistance.data(), 1u};
            }
            if (options.bMask)
            {
                channels[channelCount++] = {"mask", ExrPixelType::Float32, images.Mask.data(), 1u};
            }
            const String path = basePath + ".export.depth.exr";
            if (!WriteExrImage(path, width, height, channels, channelCount))
            {
                NORVES_LOG_ERROR("AovExport", "深度の EXR を書けません: %s", path.c_str());
                return false;
            }
            outFiles.DepthExr = path;
        }

        if (options.bDepthZ)
        {
            VariableArray<uint16_t> depth16(pixelCount);
            VariableArray<uint8_t> depth8(pixelCount);
            for (size_t index = 0u; index < pixelCount; ++index)
            {
                const double d = MapDepthToPng(images.DepthZ[index], options.DepthPngMapping, nearMeters, farMeters);
                depth16[index] = static_cast<uint16_t>(std::lround(d * 65535.0));
                depth8[index] = static_cast<uint8_t>(std::lround(d * 255.0));
            }
            const String path16 = basePath + ".export.depth16.png";
            if (!WritePng16(path16, width, height, PngColorType::Gray, depth16.data(), depth16.size()))
            {
                NORVES_LOG_ERROR("AovExport", "深度の 16bit の PNG を書けません: %s", path16.c_str());
                return false;
            }
            outFiles.Depth16Png = path16;
            const String path8 = basePath + ".export.depth8.png";
            if (!WritePng8(path8, width, height, PngColorType::Gray, depth8.data(), depth8.size()))
            {
                NORVES_LOG_ERROR("AovExport", "深度の 8bit の PNG を書けません: %s", path8.c_str());
                return false;
            }
            outFiles.Depth8Png = path8;
        }

        if (options.bNormalView)
        {
            const float* normal = images.NormalView.data();
            const ExrImageChannel channels[3] = {
                {"R", ExrPixelType::Float32, normal, 3u},
                {"G", ExrPixelType::Float32, normal + 1, 3u},
                {"B", ExrPixelType::Float32, normal + 2, 3u}};
            const String exrPath = basePath + ".export.normal.exr";
            if (!WriteExrImage(exrPath, width, height, channels, 3u))
            {
                NORVES_LOG_ERROR("AovExport", "法線の EXR を書けません: %s", exrPath.c_str());
                return false;
            }
            outFiles.NormalExr = exrPath;

            VariableArray<uint8_t> normal8(pixelCount * 3u);
            for (size_t index = 0u; index < pixelCount * 3u; ++index)
            {
                normal8[index] = ToUnorm8(static_cast<double>(normal[index]) * 0.5 + 0.5);
            }
            const String pngPath = basePath + ".export.normal8.png";
            if (!WritePng8(pngPath, width, height, PngColorType::Rgb, normal8.data(), normal8.size()))
            {
                NORVES_LOG_ERROR("AovExport", "法線の 8bit の PNG を書けません: %s", pngPath.c_str());
                return false;
            }
            outFiles.Normal8Png = pngPath;
        }
        return true;
    }

    void AppendAovExportJson(const AovExportOptions& options, const AovExportFiles& files,
                             Container::VariableArray<char>& outJson)
    {
        AppendFormat(outJson, ",\n  \"export\": {\n    \"items\": [");
        const char* separator = "";
        const struct
        {
            bool bRequested;
            const char* Name;
        } items[] = {{options.bDepthZ, "depth_z"},
                     {options.bDepthDistance, "depth_dist"},
                     {options.bNormalView, "normal_view"},
                     {options.bMask, "mask"}};
        for (const auto& item : items)
        {
            if (item.bRequested)
            {
                AppendFormat(outJson, "%s\"%s\"", separator, item.Name);
                separator = ", ";
            }
        }
        AppendFormat(outJson, "],\n    \"sky_value\": 0,\n");
        if (options.bDepthZ)
        {
            AppendFormat(outJson, "    \"depth_z\": {\"meaning\": \"view_axis_distance\", \"units\": \"m\"},\n");
        }
        if (options.bDepthDistance)
        {
            AppendFormat(outJson,
                         "    \"depth_dist\": {\"meaning\": \"euclidean_distance_from_camera_along_pixel_center_ray\", "
                         "\"units\": \"m\", \"orthographic\": \"equals_depth_z\"},\n");
        }
        if (options.bNormalView)
        {
            AppendFormat(outJson,
                         "    \"normal_view\": {\"meaning\": \"unit_world_normal_rotated_to_view\", "
                         "\"axes\": \"x_right_y_up_z_toward_camera\", \"facing_camera\": [0, 0, 1], "
                         "\"png8\": \"round(clamp(n * 0.5 + 0.5, 0, 1) * 255)\"},\n");
        }
        if (options.bMask)
        {
            AppendFormat(outJson, "    \"mask\": {\"meaning\": \"object_mask\", \"values\": {\"sky\": 0, \"object\": 1}},\n");
        }
        if (options.bDepthZ)
        {
            AppendFormat(outJson,
                         "    \"depth_png\": {\"source\": \"depth_z\", \"mapping\": \"%s\", \"near_m\": %.9g, \"far_m\": %.9g, "
                         "\"formula\": \"%s\", \"clamp\": [0, 1], \"near_is_white\": true, \"sky_value\": 0, "
                         "\"png16\": \"round(d * 65535)\", \"png8\": \"round(d * 255)\"},\n",
                         GetAovDepthPngMappingName(options.DepthPngMapping),
                         static_cast<double>(options.DepthNearMeters),
                         static_cast<double>(options.DepthFarMeters),
                         GetDepthMappingFormula(options.DepthPngMapping));
        }
        AppendFormat(outJson, "    \"files\": [");
        separator = "\n";
        const auto appendFile = [&outJson, &separator](const String& path, const char* format, const char* details)
        {
            if (path.empty())
            {
                return;
            }
            AppendFormat(outJson, "%s      {\"file\": ", separator);
            AppendQuotedFileName(outJson, path);
            AppendFormat(outJson, ", \"format\": \"%s\", %s}", format, details);
            separator = ",\n";
        };
        VariableArray<char> depthChannels;
        AppendFormat(depthChannels, "\"channels\": [");
        const char* channelSeparator = "";
        if (options.bDepthZ)
        {
            AppendFormat(depthChannels, "%s\"Z\"", channelSeparator);
            channelSeparator = ", ";
        }
        if (options.bDepthDistance)
        {
            AppendFormat(depthChannels, "%s\"distance\"", channelSeparator);
            channelSeparator = ", ";
        }
        if (options.bMask)
        {
            AppendFormat(depthChannels, "%s\"mask\"", channelSeparator);
        }
        AppendFormat(depthChannels, "]");
        depthChannels.push_back('\0');
        appendFile(files.DepthExr, "exr_f32_zip", depthChannels.data());
        appendFile(files.Depth16Png, "png_gray16", "\"content\": \"depth_png\"");
        appendFile(files.Depth8Png, "png_gray8", "\"content\": \"depth_png\"");
        appendFile(files.NormalExr, "exr_f32_zip", "\"channels\": [\"R\", \"G\", \"B\"], \"content\": \"normal_view_xyz\"");
        appendFile(files.Normal8Png, "png_rgb8", "\"content\": \"normal_view_png8\"");
        AppendFormat(outJson, "\n    ]\n  }");
    }
#else
    bool TryParseAovExportArgument(const Container::String&, AovExportOptions&)
    {
        return false;
    }

    bool BuildAovExportImages(const CapturedAov&, AovExportImages&)
    {
        return false;
    }

    bool WriteAovExportFiles(const CapturedAov&, const Container::String&, const AovExportOptions&, AovExportFiles&)
    {
        return false;
    }

    void AppendAovExportJson(const AovExportOptions&, const AovExportFiles&, Container::VariableArray<char>&)
    {
    }
#endif
}
