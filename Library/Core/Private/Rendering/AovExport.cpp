// 撮影の AOV の GBuffer の値とカメラから、メートルの深度・ビュー空間の法線・空のマスク・物の ID を作り、EXR と PNG と aov.json の export 節に書く。
#include "Rendering/AovExport.h"

#include "Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT
#include "Container/UnorderedMap.h"
#include "Engine/Engine.h"
#include "Object/Entity.h"
#include "Object/World.h"
#endif

#include "Logging/LogMacros.h"
#include "Math/VectorUtils.h"
#include "Rendering/ExrImageWriter.h"
#include "Rendering/FrameCaptureTypes.h"
#include "Rendering/PngWriter16.h"
#include "Rendering/SceneProxy.h"
#include "Text/JsonWriter.h"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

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

    void PackObjectIdRgba8(uint32_t id, uint8_t outRgba[4])
    {
        outRgba[0] = static_cast<uint8_t>(id & 0xFFu);
        outRgba[1] = static_cast<uint8_t>((id >> 8u) & 0xFFu);
        outRgba[2] = static_cast<uint8_t>((id >> 16u) & 0xFFu);
        outRgba[3] = 255u;
    }

    uint32_t UnpackObjectIdRgba8(const uint8_t rgba[4])
    {
        return static_cast<uint32_t>(rgba[0]) |
               (static_cast<uint32_t>(rgba[1]) << 8u) |
               (static_cast<uint32_t>(rgba[2]) << 16u);
    }

    void WriteAovObjectTableJson(JsonWriter& writer, const char* key,
                                 const Container::VariableArray<uint64_t>& objectIds,
                                 const Container::VariableArray<Container::String>& objectNames)
    {
        if (key)
        {
            writer.BeginArray(key);
        }
        else
        {
            writer.BeginArray();
        }
        for (size_t index = 0; index < objectIds.size(); ++index)
        {
            const uint64_t objectId = objectIds[index];
            writer.BeginObject();
            writer.WriteUInt64("id", index + 1u);
            writer.WriteUInt64("object_id", objectId);
            if (IsMegaScatterProxyKey(objectId))
            {
                const uint32_t batch = static_cast<uint32_t>((objectId >> 32u) & 0x3FFFFFFFu);
                const uint32_t input = static_cast<uint32_t>(objectId);
                writer.WriteNull("name");
                writer.BeginObject("scatter");
                writer.WriteUInt64("batch", batch);
                writer.WriteUInt64("input", input);
                writer.EndObject();
            }
            else if (index < objectNames.size() && !objectNames[index].empty())
            {
                writer.WriteString("name", objectNames[index]);
            }
            else
            {
                writer.WriteNull("name");
            }
            writer.EndObject();
        }
        writer.EndArray();
    }

#if NORVES_BUILD_DEVELOPMENT
    struct AovObjectNameSnapshot
    {
        Container::UnorderedMap<uint64_t, Container::String> NamesById;
    };

    namespace
    {
        using Container::String;
        using Container::VariableArray;

        // World の ObjectId 検索と同じく、破棄待ちの Entity とその子は対象から外す。
        void CollectAovObjectNames(const Entity* entity, AovObjectNameSnapshot& snapshot)
        {
            if (!entity || entity->IsPendingDestroy())
            {
                return;
            }

            const uint64_t objectId = entity->GetObjectId();
            const String& name = *entity->getName();
            if (objectId != 0u && !name.empty())
            {
                snapshot.NamesById.emplace(objectId, name);
            }

            for (const Entity* child : entity->GetChildEntities())
            {
                CollectAovObjectNames(child, snapshot);
            }
        }

        struct Double3
        {
            double x;
            double y;
            double z;
        };

        // シェーダーと同じ列順の行列で、NDC の点をカメラ相対のワールド座標へ戻す。
        bool UnprojectAovPoint(const float* matrix, double ndcX, double ndcY, double ndcZ, Double3& out)
        {
            const auto transformRow = [matrix, ndcX, ndcY, ndcZ](size_t row)
            {
                return matrix[row] * ndcX + matrix[4u + row] * ndcY + matrix[8u + row] * ndcZ + matrix[12u + row];
            };
            const double w = transformRow(3u);
            if (!std::isfinite(w) || std::abs(w) <= 1.0e-12)
            {
                return false;
            }
            const double inverseW = 1.0 / w;
            out = {transformRow(0u) * inverseW, transformRow(1u) * inverseW, transformRow(2u) * inverseW};
            return true;
        }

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
                else if (matches("object_id"))
                {
                    options.bObjectId = true;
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
                                     "--aov-export の項目が不正です: \"%.*s\"（depth_z・depth_dist・normal_view・mask・object_id・all のどれか）",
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

        // UTF-8 のバイトは保ち、JSON の引用符・逆斜線と制御文字をエスケープする。
        void AppendQuotedJsonString(VariableArray<char>& out, const char* text, size_t length)
        {
            out.push_back('"');
            for (size_t index = 0; index < length; ++index)
            {
                const char byte = text[index];
                const unsigned char ch = static_cast<unsigned char>(byte);
                if (ch == '"' || ch == '\\')
                {
                    out.push_back('\\');
                    out.push_back(byte);
                }
                else if (ch < 0x20u || ch == 0x7Fu)
                {
                    AppendFormat(out, "\\u%04X", static_cast<unsigned int>(ch));
                }
                else
                {
                    out.push_back(byte);
                }
            }
            out.push_back('"');
        }

        // パスの末尾のファイル名だけを JSON の文字列として足す。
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
            AppendQuotedJsonString(out, path.c_str() + start, path.size() - start);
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
        const CapturedImage& ids = aov.Ids;
        const FrameCaptureAovCamera& camera = aov.Camera;
        if (!aov.bValid || !camera.bValid || !camera.bHasCameraRelativeInverseViewProjection ||
            geometry.Format != RHI::Format::R32G32B32A32_FLOAT ||
            geometry.BytesPerPixel != 16u || geometry.Width == 0u || geometry.Height == 0u ||
            ids.Format != RHI::Format::R32G32B32A32_FLOAT || ids.BytesPerPixel != 16u ||
            ids.Width != geometry.Width || ids.Height != geometry.Height)
        {
            return false;
        }
        const uint64_t tightRowPitch = static_cast<uint64_t>(geometry.Width) * geometry.BytesPerPixel;
        if (geometry.RowPitchBytes < tightRowPitch ||
            geometry.Pixels.size() < static_cast<size_t>(geometry.RowPitchBytes) * geometry.Height ||
            ids.RowPitchBytes < tightRowPitch ||
            ids.Pixels.size() < static_cast<size_t>(ids.RowPitchBytes) * ids.Height)
        {
            return false;
        }
        const Double3 forward = {camera.Forward[0], camera.Forward[1], camera.Forward[2]};
        const Double3 up = {camera.Up[0], camera.Up[1], camera.Up[2]};
        const Double3 backward = {-forward.x, -forward.y, -forward.z};
        // 外積を先に取ると、平行な入力に正規化の丸め誤差が入らない。正規化後の x 軸の向きは CreateLookAt と同じ。
        const Double3 right = Math::VectorUtils::Cross(up, backward);
        const double zLength = Math::VectorUtils::Length(backward);
        const double xLength = Math::VectorUtils::Length(right);
        if (!std::isfinite(zLength) || zLength == 0.0 || !std::isfinite(xLength) || xLength == 0.0)
        {
            return false;
        }
        const Double3 zAxis = {backward.x / zLength, backward.y / zLength, backward.z / zLength};
        const Double3 xAxis = {right.x / xLength, right.y / xLength, right.z / xLength};
        const Double3 yAxis = Math::VectorUtils::Cross(zAxis, xAxis);

        const uint32_t width = geometry.Width;
        const uint32_t height = geometry.Height;
        const size_t pixelCount = static_cast<size_t>(width) * height;
        outImages.Width = width;
        outImages.Height = height;
        outImages.DepthZ.assign(pixelCount, 0.0f);
        outImages.DepthDistance.assign(pixelCount, 0.0f);
        outImages.Mask.assign(pixelCount, 0.0f);
        outImages.NormalView.assign(pixelCount * 3u, 0.0f);

        const float* inverseViewProjection = camera.CameraRelativeInverseViewProjection;
        for (uint32_t y = 0u; y < height; ++y)
        {
            const uint8_t* geometryRow = geometry.Pixels.data() + static_cast<size_t>(geometry.RowPitchBytes) * y;
            const uint8_t* idsRow = ids.Pixels.data() + static_cast<size_t>(ids.RowPitchBytes) * y;
            // gbuffer_aov.frag と同じ画素中心の NDC（行 0 が画像の上）。
            const double ndcY = (static_cast<double>(y) + 0.5) / height * 2.0 - 1.0;
            for (uint32_t x = 0u; x < width; ++x)
            {
                const size_t texelOffset = static_cast<size_t>(x) * 16u;
                float idsTexel[4];
                std::memcpy(idsTexel, idsRow + texelOffset, sizeof(idsTexel));
                if (!(idsTexel[2] >= 0.5f))
                {
                    // 空の画素の深度・マスク・法線は初期値の 0 のままにする。
                    continue;
                }

                const double deviceDepth = idsTexel[3];
                const double ndcX = (static_cast<double>(x) + 0.5) / width * 2.0 - 1.0;
                Double3 point;
                double depthZ = 0.0;
                double depthDistance = 0.0;
                if (std::isfinite(deviceDepth) &&
                    UnprojectAovPoint(inverseViewProjection, ndcX, ndcY, deviceDepth, point))
                {
                    depthZ = Math::VectorUtils::Dot(point, forward);
                    depthDistance = Math::VectorUtils::Length(point);
                }
                constexpr double maxDepth = std::numeric_limits<float>::max();
                if (!(depthZ > 0.0 && depthZ <= maxDepth &&
                      depthDistance > 0.0 && depthDistance <= maxDepth))
                {
                    NORVES_LOG_ERROR("AovExport", "画素（x=%u, y=%u）の距離を復元できません", x, y);
                    outImages = AovExportImages{};
                    return false;
                }

                const size_t index = static_cast<size_t>(y) * width + x;
                outImages.DepthZ[index] = static_cast<float>(depthZ);
                outImages.DepthDistance[index] = static_cast<float>(depthDistance);
                outImages.Mask[index] = 1.0f;

                float normalTexel[3];
                std::memcpy(normalTexel, geometryRow + texelOffset, sizeof(normalTexel));
                const Double3 normal = {normalTexel[0], normalTexel[1], normalTexel[2]};
                const double lengthSquared = Math::VectorUtils::LengthSquared(normal);
                if (!std::isfinite(lengthSquared) || !(lengthSquared > 1.0e-16))
                {
                    continue;
                }
                const double inverseLength = 1.0 / std::sqrt(lengthSquared);
                const Double3 unit = {normal.x * inverseLength, normal.y * inverseLength, normal.z * inverseLength};
                const double view[3] = {
                    Math::VectorUtils::Dot(unit, xAxis),
                    Math::VectorUtils::Dot(unit, yAxis),
                    Math::VectorUtils::Dot(unit, zAxis)};
                for (uint32_t axis = 0u; axis < 3u; ++axis)
                {
                    const float component = static_cast<float>(view[axis]);
                    outImages.NormalView[index * 3u + axis] = std::isfinite(component) ? component : 0.0f;
                }
            }
        }
        return true;
    }

    bool BuildAovObjectIdImage(const CapturedAov& aov, Container::VariableArray<uint32_t>& outIds)
    {
        outIds.clear();
        const CapturedImage& ids = aov.Ids;
        constexpr uint32_t texelBytes = 4u * sizeof(float);
        if (!aov.bValid || ids.Format != RHI::Format::R32G32B32A32_FLOAT ||
            ids.BytesPerPixel != texelBytes || ids.Width == 0u || ids.Height == 0u ||
            ids.RowPitchBytes < static_cast<uint64_t>(ids.Width) * texelBytes ||
            ids.Pixels.size() < static_cast<uint64_t>(ids.RowPitchBytes) * ids.Height)
        {
            return false;
        }

        outIds.assign(static_cast<size_t>(ids.Width) * ids.Height, 0u);
        // 読み戻しの行順をそのまま使う。BuildAovExportImages と同じく行 0 が上。
        for (uint32_t y = 0u; y < ids.Height; ++y)
        {
            const uint8_t* row = ids.Pixels.data() + static_cast<size_t>(ids.RowPitchBytes) * y;
            for (uint32_t x = 0u; x < ids.Width; ++x)
            {
                float texel[4];
                std::memcpy(texel, row + static_cast<size_t>(x) * texelBytes, sizeof(texel));
                const float id = texel[1];
                if (texel[2] == 1.0f && std::isfinite(id) &&
                    id >= 1.0f && id <= static_cast<float>(AOV_OBJECT_ID_MAX) && std::trunc(id) == id)
                {
                    outIds[static_cast<size_t>(y) * ids.Width + x] = static_cast<uint32_t>(id);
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
        if (options.bDepthZ &&
            !(std::isfinite(nearMeters) && std::isfinite(farMeters) && nearMeters > 0.0f && nearMeters < farMeters))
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
        if ((options.bDepthZ || options.bDepthDistance || options.bNormalView || options.bMask) &&
            !BuildAovExportImages(aov, images))
        {
            NORVES_LOG_ERROR("AovExport", "AOV から深度と法線の画像を作れなかったため、書き出しに失敗しました");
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
        if (options.bObjectId)
        {
            VariableArray<uint32_t> ids;
            if (!BuildAovObjectIdImage(aov, ids))
            {
                NORVES_LOG_ERROR("AovExport", "AOV から物の ID の画像を作れません");
                return false;
            }
            VariableArray<uint8_t> rgba(ids.size() * 4u);
            for (size_t index = 0; index < ids.size(); ++index)
            {
                PackObjectIdRgba8(ids[index], rgba.data() + index * 4u);
            }
            const String path = basePath + ".export.object_id.png";
            if (!WritePng8(path, aov.Ids.Width, aov.Ids.Height, PngColorType::Rgba, rgba.data(), rgba.size()))
            {
                NORVES_LOG_ERROR("AovExport", "物の ID の PNG を書けません: %s", path.c_str());
                return false;
            }
            outFiles.ObjectIdPng = path;
        }
        return true;
    }

    Container::TSharedPtr<const AovObjectNameSnapshot> BuildAovObjectNameSnapshot()
    {
        auto snapshot = Container::MakeShared<AovObjectNameSnapshot>();
        if (Engine::GEngine)
        {
            for (const Entity* root : Engine::GEngine->GetWorld().GetRootEntities())
            {
                CollectAovObjectNames(root, *snapshot);
            }
        }
        return snapshot;
    }

    void ApplyAovObjectNameSnapshot(const AovObjectNameSnapshot& snapshot, FrameCaptureAovCamera& camera)
    {
        camera.ObjectNames.clear();
        camera.ObjectNames.resize(camera.ObjectIds.size());
        for (size_t index = 0; index < camera.ObjectIds.size(); ++index)
        {
            const auto name = snapshot.NamesById.find(camera.ObjectIds[index]);
            if (name != snapshot.NamesById.end())
            {
                camera.ObjectNames[index] = name->second;
            }
        }
    }

    void AppendAovObjectTableJson(const FrameCaptureAovCamera& camera, Container::VariableArray<char>& outJson)
    {
        JsonWriter writer;
        WriteAovObjectTableJson(writer, nullptr, camera.ObjectIds, camera.ObjectNames);
        const String json = writer.ToString();
        outJson.insert(outJson.end(), json.begin(), json.end());
    }

    void AppendAovExportJson(const CapturedAov& aov, const AovExportOptions& options, const AovExportFiles& files,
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
                     {options.bMask, "mask"},
                     {options.bObjectId, "object_id"}};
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
            AppendFormat(outJson,
                         "    \"depth_z\": {\"meaning\": \"view_axis_distance\", \"units\": \"m\", "
                         "\"source\": \"device_depth_unprojected\"},\n");
        }
        if (options.bDepthDistance)
        {
            AppendFormat(outJson,
                         "    \"depth_dist\": {\"meaning\": \"euclidean_distance_from_camera_along_pixel_center_ray\", "
                         "\"units\": \"m\", "
                         "\"reconstruction\": \"length(unproject(camera_relative_inverse_view_projection, pixel_center_ndc, device_depth))\", "
                         "\"includes\": [\"taa_jitter\", \"orthographic_offset\"]},\n");
        }
        if (options.bNormalView)
        {
            AppendFormat(outJson,
                         "    \"normal_view\": {\"meaning\": \"unit_world_normal_rotated_to_view\", "
                         "\"axes\": \"x_right_y_up_z_toward_camera\", \"x_axis\": \"normalize(cross(forward, up))\", "
                         "\"y_axis\": \"cross(z_axis, x_axis)\", \"z_axis\": \"normalize(-forward)\", \"facing_camera\": [0, 0, 1], "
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
        if (options.bObjectId)
        {
            AppendFormat(outJson,
                         "    \"object_id\": {\"meaning\": \"per_pixel_object_id\", "
                         "\"encoding\": \"%s\", \"empty_value\": 0, \"max_id\": %u, "
                         "\"source\": \"capture_aov_ids_green\", \"count\": %zu, \"objects\": ",
                         AOV_OBJECT_ID_ENCODING, AOV_OBJECT_ID_MAX, aov.Camera.ObjectIds.size());
            AppendAovObjectTableJson(aov.Camera, outJson);
            AppendFormat(outJson, "},\n");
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
        appendFile(files.ObjectIdPng, "png_rgba8", "\"content\": \"object_id_rgba8\"");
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

    bool BuildAovObjectIdImage(const CapturedAov&, Container::VariableArray<uint32_t>&)
    {
        return false;
    }

    bool WriteAovExportFiles(const CapturedAov&, const Container::String&, const AovExportOptions&, AovExportFiles&)
    {
        return false;
    }

    Container::TSharedPtr<const AovObjectNameSnapshot> BuildAovObjectNameSnapshot()
    {
        return {};
    }

    void ApplyAovObjectNameSnapshot(const AovObjectNameSnapshot&, FrameCaptureAovCamera&)
    {
    }

    void AppendAovObjectTableJson(const FrameCaptureAovCamera&, Container::VariableArray<char>&)
    {
    }

    void AppendAovExportJson(const CapturedAov&, const AovExportOptions&, const AovExportFiles&, Container::VariableArray<char>&)
    {
    }
#endif
}
