// 撮影した SceneColor を EXR 用の線形 RGBA に変換し、連番の撮影条件と累積試料数を記録する。
#include "CutsceneSequenceOutput.h"

#include "Core/Public/Container/StringBuilder.h"
#include "Core/Public/FileStream/FileStream.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Core/Public/Math/HalfFloat.h"
#include "Core/Public/Platform/PlatformFile.h"
#include "Core/Public/Rendering/FrameCaptureTypes.h"
#include <cmath>
#include <cstring>

namespace Game::Cutscene
{
    namespace Platform = NorvesLib::Core::Platform;
    using NorvesLib::Core::Container::String;
    using NorvesLib::Core::Container::StringBuilder;
    using NorvesLib::Core::Container::VariableArray;
    using NorvesLib::FileStream::FileMode;

    namespace
    {
        bool WriteSequenceText(const String& path, FileMode mode, const String& text)
        {
            auto stream = NorvesLib::FileStream::FileStream::CreateUnique(
                path, mode, NorvesLib::FileStream::FileAccess::Write, NorvesLib::FileStream::FileShare::None);
            if (!stream || stream->WriteString(text) != text.size())
            {
                LOG_WARNING("CUTSCENE_SEQUENCE 連番の記録を書き出せません path=%s", path.c_str());
                return false;
            }
            stream->Flush();
            if (stream->Tell() < 0)
            {
                LOG_WARNING("CUTSCENE_SEQUENCE 連番の記録を保存できません path=%s", path.c_str());
                return false;
            }
            return true;
        }
    } // namespace

    bool DecodeCapturedLinearRgba(const NorvesLib::Core::Rendering::CapturedFrame& frame,
                                  VariableArray<float>& outPixels, size_t* outNonFiniteComponents)
    {
        if (!frame.IsSuccess() || frame.Width == 0 || frame.Height == 0)
        {
            return false;
        }

        using NorvesLib::RHI::Format;
        constexpr size_t kRgbaComponents = 4;
        const bool bHalf = frame.Format == Format::R16G16B16A16_FLOAT;
        const size_t componentBytes = bHalf ? sizeof(uint16_t) : sizeof(float);
        const size_t pixelBytes = kRgbaComponents * componentBytes;
        const size_t rowPitch = frame.RowPitchBytes;
        if ((!bHalf && frame.Format != Format::R32G32B32A32_FLOAT) ||
            frame.BytesPerPixel != pixelBytes || rowPitch < frame.Width * pixelBytes ||
            frame.Pixels.size() < rowPitch * frame.Height)
        {
            return false;
        }

        const size_t rowComponents = frame.Width * kRgbaComponents;
        outPixels.resize(rowComponents * frame.Height);
        float* destination = outPixels.data();
        size_t nonFiniteComponents = 0;
        for (uint32_t y = 0; y < frame.Height; ++y)
        {
            const uint8_t* source = frame.Pixels.data() + y * rowPitch;
            for (size_t i = 0; i < rowComponents; ++i)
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
        if (outNonFiniteComponents)
        {
            *outNonFiniteComponents = nonFiniteComponents;
        }
        return true;
    }

    bool WriteCutsceneSequenceManifest(const CutsceneSequenceManifest& manifest, String* outPath)
    {
        StringBuilder fileName;
        fileName.AppendFormat("%s_manifest_frames%06lld-%06lld.txt", manifest.GetOutputName().c_str(),
                              manifest.FirstFrame, manifest.LastFrame);
        const String path = Platform::JoinPath(manifest.OutputDirectory, fileName.ToString());
        const uint64_t frameCount = static_cast<uint64_t>(manifest.LastFrame) -
                                    static_cast<uint64_t>(manifest.FirstFrame) + 1;

        StringBuilder text;
        text.AppendFormat("scene=%s\ncutscene=%s\n", manifest.SceneName.c_str(), manifest.CutsceneId.c_str());
        const bool bRaster = manifest.Mode == CutsceneSequenceMode::Raster;
        if (manifest.Mode != CutsceneSequenceMode::Legacy)
        {
            text.AppendFormat("renderer=%s\n", bRaster ? "raster" : "pt");
        }
        text.AppendFormat("width=%u\nheight=%u\n", manifest.Width, manifest.Height);
        if (bRaster)
        {
            text.AppendFormat("samples=%u\nsteps_per_frame=%u\n", manifest.RasterSamples, manifest.StepsPerFrame);
        }
        else
        {
            text.AppendFormat("spp=%u\nsamples_per_frame=%u\n", manifest.SamplesPerPixel, manifest.SamplesPerFrame);
        }
        text.AppendFormat("first_frame=%lld\nframe_count=%llu\n", manifest.FirstFrame, frameCount);
        if (!bRaster)
        {
            text.AppendFormat("seed=%u\n", manifest.Seed);
        }
        text.AppendFormat("frame_rate=%u\nframe_duration=1/%u\n", manifest.FrameRate, manifest.FrameRate);
        text.AppendFormat("shutter=%s\n", manifest.Shutter.c_str());
        if (!bRaster)
        {
            text.AppendFormat("aperture=%s\nfocus_distance=%s\n", manifest.Aperture.c_str(), manifest.FocusDistance.c_str());
        }
        text.AppendFormat("ticks_per_frame=%lld\ncut_frames=", manifest.TicksPerFrame);
        for (size_t i = 0; i < manifest.CutFrames.size(); ++i)
        {
            if (i != 0)
            {
                text.Append(',');
            }
            text.AppendFormat("%lld", manifest.CutFrames[i]);
        }
        text.Append('\n');
        const String contents = text.ToString();
        const NorvesLib::Core::Container::Span<const uint8_t> bytes{
            reinterpret_cast<const uint8_t*>(contents.data()), contents.size()};
        const auto result = Platform::WriteFileAtomic(path, bytes, false);
        if (!result.bSuccess)
        {
            LOG_WARNING("CUTSCENE_SEQUENCE 連番の撮影条件を保存できません。 path=%s %s", path.c_str(), result.Message.c_str());
            return false;
        }
        if (outPath)
        {
            *outPath = path;
        }
        return true;
    }

    bool AppendCutsceneSequenceFrameLog(const String& outputDirectory, const String& outputName,
                                        int64_t frame, uint32_t samples)
    {
        const String path = Platform::JoinPath(outputDirectory, outputName + "_frames.txt");
        StringBuilder line;
        line.AppendFormat("frame=%lld samples=%u\n", frame, samples);
        return WriteSequenceText(path, FileMode::Append, line.ToString());
    }
} // namespace Game::Cutscene
