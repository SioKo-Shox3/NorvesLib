// リバーブの既定値、環境による補間、欄ごとの変化量を求める。
#include "Audio/AudioReverb.h"

#include <algorithm>
#include <cmath>

namespace NorvesLib::Modules::Audio
{
    namespace
    {
        struct NamedPreset
        {
            const char* Name;
            AudioReverbPreset Values;
        };

        constexpr NamedPreset DefaultPresets[] = {
            {"outdoor", {100.0f, -1000.0f, -2000.0f, 0.0f, 1.49f, 0.50f, -2466.0f, 0.179f, -2514.0f, 0.100f, 21.0f, 100.0f, 5000.0f}},
            {"forest",  {100.0f, -1000.0f, -3300.0f, 0.0f, 1.49f, 0.54f, -2560.0f, 0.162f,  -613.0f, 0.088f, 79.0f, 100.0f, 5000.0f}},
            {"indoor",  {100.0f, -1000.0f,  -454.0f, 0.0f, 0.40f, 0.83f, -1646.0f, 0.002f,    53.0f, 0.003f, 100.0f, 100.0f, 5000.0f}},
        };
        static_assert(sizeof(DefaultPresets) / sizeof(DefaultPresets[0]) == kAudioReverbPresetCount);

        struct FieldRange
        {
            float AudioReverbPreset::*Member;
            float Min;
            float Max;
        };

        constexpr FieldRange FieldRanges[] = {
            {&AudioReverbPreset::WetDryMix,        0.0f,   100.0f},
            {&AudioReverbPreset::Room,        -10000.0f,     0.0f},
            {&AudioReverbPreset::RoomHF,      -10000.0f,     0.0f},
            {&AudioReverbPreset::RoomRolloffFactor, 0.0f,   10.0f},
            {&AudioReverbPreset::DecayTime,        0.1f,    20.0f},
            {&AudioReverbPreset::DecayHFRatio,     0.1f,     2.0f},
            {&AudioReverbPreset::Reflections, -10000.0f,  1000.0f},
            {&AudioReverbPreset::ReflectionsDelay, 0.0f,     0.3f},
            {&AudioReverbPreset::Reverb,      -10000.0f,  2000.0f},
            {&AudioReverbPreset::ReverbDelay,      0.0f,     0.1f},
            {&AudioReverbPreset::Diffusion,        0.0f,   100.0f},
            {&AudioReverbPreset::Density,          0.0f,   100.0f},
            {&AudioReverbPreset::HFReference,     20.0f, 20000.0f},
        };

        constexpr uint32_t PresetIndex(AudioReverbPresetId id) noexcept
        {
            return static_cast<uint32_t>(id);
        }

        float SanitizeUnitValue(float value) noexcept
        {
            return std::isfinite(value) ? std::clamp(value, 0.0f, 1.0f) : 0.0f;
        }
    }

    const char* GetAudioReverbPresetName(AudioReverbPresetId id) noexcept
    {
        const uint32_t index = PresetIndex(id);
        return index < kAudioReverbPresetCount ? DefaultPresets[index].Name : "";
    }

    bool TryParseAudioReverbPresetName(Core::Container::AnsiStringView name, AudioReverbPresetId& outId) noexcept
    {
        for (uint32_t index = 0; index < kAudioReverbPresetCount; ++index)
        {
            const Core::Container::AnsiStringView candidate(DefaultPresets[index].Name);
            if (name.size() == candidate.size() && name == candidate)
            {
                outId = static_cast<AudioReverbPresetId>(index);
                return true;
            }
        }
        return false;
    }

    AudioReverbPreset MakeDefaultAudioReverbPreset(AudioReverbPresetId id) noexcept
    {
        const uint32_t index = PresetIndex(id);
        return DefaultPresets[index < kAudioReverbPresetCount ? index : PresetIndex(AudioReverbPresetId::Outdoor)].Values;
    }

    bool IsValidAudioReverbPreset(const AudioReverbPreset& preset) noexcept
    {
        for (const auto& field : FieldRanges)
        {
            const float value = preset.*field.Member;
            if (!std::isfinite(value) || value < field.Min || value > field.Max)
            {
                return false;
            }
        }
        return true;
    }

    AudioReverbEnvironment SanitizeAudioReverbEnvironment(const AudioReverbEnvironment& environment) noexcept
    {
        return {SanitizeUnitValue(environment.Enclosure), SanitizeUnitValue(environment.CanopyDensity)};
    }

    AudioReverbPreset InterpolateAudioReverb(const AudioReverbPreset (&presets)[kAudioReverbPresetCount],
                                             const AudioReverbEnvironment& environment) noexcept
    {
        const AudioReverbEnvironment input = SanitizeAudioReverbEnvironment(environment);
        const auto& outdoor = presets[PresetIndex(AudioReverbPresetId::Outdoor)];
        const auto& forest = presets[PresetIndex(AudioReverbPresetId::Forest)];
        const auto& indoor = presets[PresetIndex(AudioReverbPresetId::Indoor)];
        AudioReverbPreset result = MakeDefaultAudioReverbPreset(AudioReverbPresetId::Outdoor);
        for (const auto& field : FieldRanges)
        {
            const auto member = field.Member;
            if (std::isfinite(outdoor.*member) && std::isfinite(forest.*member) && std::isfinite(indoor.*member))
            {
                const float open = std::lerp(outdoor.*member, forest.*member, input.CanopyDensity);
                const float value = std::lerp(open, indoor.*member, input.Enclosure);
                result.*member = std::clamp(value, field.Min, field.Max);
            }
        }
        return result;
    }

    float ComputeAudioReverbChange(const AudioReverbPreset& a, const AudioReverbPreset& b) noexcept
    {
        double maxChange = 0.0;
        for (const auto& field : FieldRanges)
        {
            const double first = a.*field.Member;
            const double second = b.*field.Member;
            if (!std::isfinite(first) || !std::isfinite(second))
            {
                return 1.0f;
            }
            const double width = static_cast<double>(field.Max) - field.Min;
            maxChange = std::max(maxChange, std::abs(first - second) / width);
        }
        return static_cast<float>(maxChange);
    }
}
