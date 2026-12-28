#include "MaterialImport.h"
#include "TextureCooker.h"
#include <algorithm>
#include <utility>
#include <limits>
namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        bool ValidRange(const void* data, size_t bytes) noexcept
        {
            return bytes == 0 || (data != nullptr && bytes <= std::numeric_limits<uintptr_t>::max() - reinterpret_cast<uintptr_t>(data));
        }
        bool Overlap(const void* first, size_t firstBytes, const void* second, size_t secondBytes) noexcept
        {
            if (firstBytes == 0 || secondBytes == 0)
            {
                return false;
            }
            if (!ValidRange(first, firstBytes) || !ValidRange(second, secondBytes))
            {
                return true;
            }
            const auto a = reinterpret_cast<uintptr_t>(first);
            const auto b = reinterpret_cast<uintptr_t>(second);
            return a < b + secondBytes && b < a + firstBytes;
        }
        bool ValidImage(const ArmImageView& image) noexcept
        {
            if (!image.Present)
            {
                return image.Width == 0 && image.Height == 0 && image.Pixels.empty();
            }
            const uint64_t count = uint64_t(image.Width) * image.Height;
            return count != 0 && count <= std::numeric_limits<size_t>::max() / 4 &&
                image.Pixels.size() == static_cast<size_t>(count) * 4 && ValidRange(image.Pixels.data(), image.Pixels.size());
        }
        bool FitsOutput(uint64_t pixelCount) noexcept
        {
            return pixelCount <= MaximumMaterialImageDecodedBytes / 4 && pixelCount <= std::numeric_limits<size_t>::max() / 4;
        }
        // 出力画素の中心に最も近い元画像の画素を選ぶ。
        uint32_t NearestCoordinate(uint32_t position, uint32_t sourceSize, uint32_t outputSize) noexcept
        {
            if (sourceSize == outputSize)
            {
                return position;
            }
            return static_cast<uint32_t>((uint64_t(2) * position + 1) * sourceSize / (uint64_t(2) * outputSize));
        }
        bool OverlapsInputs(const void* data, size_t bytes, const ArmImageInputs& images,
            const Core::AssetImport::ArmImportPolicy& policy, const double (&factors)[3]) noexcept
        {
            return Overlap(data, bytes, &images, sizeof(images)) || Overlap(data, bytes, &policy, sizeof(policy)) ||
                Overlap(data, bytes, factors, sizeof(factors)) ||
                Overlap(data, bytes, images.Occlusion.Pixels.data(), images.Occlusion.Pixels.size()) ||
                Overlap(data, bytes, images.MetallicRoughness.Pixels.data(), images.MetallicRoughness.Pixels.size());
        }
    } // namespace
    bool PackGltfOrmRgba8(const ArmImageView& occlusion, const ArmImageView& metallicRoughness,
        Core::Container::VariableArray<uint8_t>& outPixels, uint32_t& outWidth, uint32_t& outHeight,
        Core::Container::AnsiString& error)
    {
        if (!occlusion.Present || !metallicRoughness.Present || !ValidImage(occlusion) ||
            !ValidImage(metallicRoughness) || occlusion.Pixels.size() > MaximumMaterialImageDecodedBytes ||
            metallicRoughness.Pixels.size() > MaximumMaterialImageDecodedBytes)
        {
            error = "ORM の入力画像が不正か上限を超えています";
            return false;
        }
        const uint32_t width = std::max(occlusion.Width, metallicRoughness.Width);
        const uint32_t height = std::max(occlusion.Height, metallicRoughness.Height);
        const uint64_t count = uint64_t(width) * height;
        if (!FitsOutput(count))
        {
            error = "ORM の出力画像が上限を超えています";
            return false;
        }
        Core::Container::VariableArray<uint8_t> pixels(static_cast<size_t>(count) * 4);
        // 各方向の大きい寸法に合わせ、画素中心に最も近い元画素を選ぶ。
        for (uint32_t y = 0; y < height; ++y)
        {
            const auto aoY = NearestCoordinate(y, occlusion.Height, height);
            const auto mrY = NearestCoordinate(y, metallicRoughness.Height, height);
            for (uint32_t x = 0; x < width; ++x)
            {
                const auto aoX = NearestCoordinate(x, occlusion.Width, width);
                const auto mrX = NearestCoordinate(x, metallicRoughness.Width, width);
                const size_t ao = (size_t(aoY) * occlusion.Width + aoX) * 4;
                const size_t mr = (size_t(mrY) * metallicRoughness.Width + mrX) * 4;
                const size_t dst = (size_t(y) * width + x) * 4;
                pixels[dst] = occlusion.Pixels[ao];
                pixels[dst + 1] = metallicRoughness.Pixels[mr + 1];
                pixels[dst + 2] = metallicRoughness.Pixels[mr + 2];
                pixels[dst + 3] = 255;
            }
        }
        outPixels = std::move(pixels);
        outWidth = width;
        outHeight = height;
        return true;
    }
    ArmImageStatus AnalyzeArmImages(const ArmImageInputs& images, const Core::AssetImport::ArmImportPolicy& policy,
        const double (&factors)[3], ArmImagePlan& out) noexcept
    {
        if (!ValidImage(images.Occlusion) || !ValidImage(images.MetallicRoughness))
        {
            return ArmImageStatus::InvalidImage;
        }
        if (OverlapsInputs(&out, sizeof(out), images, policy, factors))
        {
            return ArmImageStatus::OverlappingStorage;
        }
        uint64_t bins[3][256]{};
        if (images.Occlusion.Present)
        {
            for (size_t offset = 0; offset < images.Occlusion.Pixels.size(); offset += 4)
            {
                ++bins[0][images.Occlusion.Pixels[offset]];
            }
        }
        else
        {
            bins[0][255] = 1;
        }
        if (images.MetallicRoughness.Present)
        {
            for (size_t offset = 0; offset < images.MetallicRoughness.Pixels.size(); offset += 4)
            {
                ++bins[1][images.MetallicRoughness.Pixels[offset + 1]];
                ++bins[2][images.MetallicRoughness.Pixels[offset + 2]];
            }
        }
        else
        {
            bins[1][255] = bins[2][255] = 1;
        }
        ArmImagePlan result;
        result.HasSourceImage[0] = images.Occlusion.Present;
        result.HasSourceImage[1] = result.HasSourceImage[2] = images.MetallicRoughness.Present;
        for (size_t channel = 0; channel < 3; ++channel)
        {
            if (Core::AssetImport::AnalyzeArmHistogram(bins[channel], static_cast<Core::AssetImport::ArmChannel>(channel),
                policy.Channels[channel], factors[channel], result.Channels[channel]) != Core::AssetImport::MaterialPolicyStatus::Success)
            {
                return ArmImageStatus::InvalidPolicy;
            }
            // 画像がなければ、テクスチャを指定されても glTF の既定値から求めた定数を使う。
            result.Channels[channel].UseTexture = result.Channels[channel].UseTexture && result.HasSourceImage[channel];
            if (result.Channels[channel].UseTexture)
            {
                result.TextureMask |= static_cast<uint8_t>(1u << channel);
                const auto& image = channel == 0 ? images.Occlusion : images.MetallicRoughness;
                result.Width = std::max(result.Width, image.Width);
                result.Height = std::max(result.Height, image.Height);
            }
        }
        const uint64_t count = uint64_t(result.Width) * result.Height;
        if (!FitsOutput(count))
        {
            return ArmImageStatus::OutputLimit;
        }
        result.ByteCount = static_cast<size_t>(count) * 4;
        out = result;
        return ArmImageStatus::Success;
    }
    ArmImageStatus BakeArmImages(const ArmImageInputs& images, const Core::AssetImport::ArmImportPolicy& policy,
        const double (&factors)[3], Core::Container::Span<uint8_t> pixels, ArmImagePlan& out) noexcept
    {
        if (!ValidRange(pixels.data(), pixels.size()))
        {
            return ArmImageStatus::InvalidOutput;
        }
        if (OverlapsInputs(pixels.data(), pixels.size(), images, policy, factors) ||
            OverlapsInputs(&out, sizeof(out), images, policy, factors) ||
            Overlap(pixels.data(), pixels.size(), &out, sizeof(out)))
        {
            return ArmImageStatus::OverlappingStorage;
        }
        ArmImagePlan result;
        const auto status = AnalyzeArmImages(images, policy, factors, result);
        if (status != ArmImageStatus::Success)
        {
            return status;
        }
        if (pixels.size() < result.ByteCount)
        {
            return ArmImageStatus::InvalidOutput;
        }
        uint8_t lookup[3][256]{};
        uint8_t constants[3]{};
        for (size_t channel = 0; channel < 3; ++channel)
        {
            constants[channel] = result.Channels[channel].QuantizedScalar;
            for (size_t value = 0; value < 256; ++value)
            {
                if (Core::AssetImport::BakeArmByte(static_cast<uint8_t>(value), static_cast<Core::AssetImport::ArmChannel>(channel),
                    factors[channel], lookup[channel][value]) != Core::AssetImport::MaterialPolicyStatus::Success)
                {
                    return ArmImageStatus::InvalidPolicy;
                }
            }
        }
        const auto& occlusion = images.Occlusion;
        const auto& metallicRoughness = images.MetallicRoughness;
        const bool bUseAo = result.Channels[0].UseTexture;
        const bool bUseMr = result.Channels[1].UseTexture || result.Channels[2].UseTexture;
        for (uint32_t y = 0; y < result.Height; ++y)
        {
            const auto aoY = bUseAo ? NearestCoordinate(y, occlusion.Height, result.Height) : 0;
            const auto mrY = bUseMr ? NearestCoordinate(y, metallicRoughness.Height, result.Height) : 0;
            for (uint32_t x = 0; x < result.Width; ++x)
            {
                const auto aoX = bUseAo ? NearestCoordinate(x, occlusion.Width, result.Width) : 0;
                const auto mrX = bUseMr ? NearestCoordinate(x, metallicRoughness.Width, result.Width) : 0;
                const size_t ao = (size_t(aoY) * occlusion.Width + aoX) * 4;
                const size_t mr = (size_t(mrY) * metallicRoughness.Width + mrX) * 4;
                const size_t dst = (size_t(y) * result.Width + x) * 4;
                pixels[dst] = bUseAo ? lookup[0][occlusion.Pixels[ao]] : constants[0];
                pixels[dst + 1] = result.Channels[1].UseTexture ? lookup[1][metallicRoughness.Pixels[mr + 1]] : constants[1];
                pixels[dst + 2] = result.Channels[2].UseTexture ? lookup[2][metallicRoughness.Pixels[mr + 2]] : constants[2];
                pixels[dst + 3] = bUseMr ? metallicRoughness.Pixels[mr + 3] : occlusion.Pixels[ao + 3];
            }
        }
        out = result;
        return ArmImageStatus::Success;
    }
} // namespace NorvesLib::Tools::AssetCook
