// 知覚モデルと知覚の処理の調整値を既定値に重ねて読み込む。既定値と同梱 JSON の値はすべて仮の値。
#include "AI/Perception/PerceptionTuning.h"

#include "AI/Perception/StimulusEvaluation.h"
#include "Asset/AssetFileReader.h"
#include "Container/StringBuilder.h"
#include "Text/JsonDocument.h"
#include <cmath>
#include <initializer_list>
#include <limits>

namespace NorvesLib::Modules::AI::Perception
{
    namespace
    {
        enum class Range { Finite, NonNegative, Positive, Unit, PositiveUnit, AtLeastOne, FieldOfView, PositiveInteger, BearingSectors };

        const char* GetRangeError(double value, Range allowed);

        struct Field
        {
            const char* Key;

            Field(const char* key, float& output, Range allowed)
                : Key(key), FloatOutput(&output), Allowed(allowed) {}

            Field(const char* key, uint32_t& output, Range allowed = Range::PositiveInteger)
                : Key(key), Allowed(allowed), IntegerOutput(&output) {}

            const char* Assign(double value) const
            {
                if (const char* error = GetRangeError(value, Allowed))
                {
                    return error;
                }
                if (IntegerOutput)
                {
                    *IntegerOutput = static_cast<uint32_t>(value);
                }
                else
                {
                    *FloatOutput = static_cast<float>(value);
                }
                return nullptr;
            }

        private:
            float* FloatOutput = nullptr;
            Range Allowed = Range::Finite;
            uint32_t* IntegerOutput = nullptr;
        };

        struct Section
        {
            const char* Key;
            std::initializer_list<Field> Fields;
        };

        const char* GetRangeError(double value, Range allowed)
        {
            constexpr double limit = std::numeric_limits<float>::max();
            if (!std::isfinite(value) || value < -limit || value > limit)
            {
                return "float で表せる有限数を指定してください。";
            }
            // 正値が float への変換で零に丸まる場合も、正の下限を満たさない。
            const bool positive = static_cast<float>(value) > 0.0f;
            switch (allowed)
            {
            case Range::PositiveInteger:
                return value >= 1 && value <= std::numeric_limits<uint32_t>::max() && std::trunc(value) == value
                    ? nullptr : "1 以上で uint32_t に収まる整数を指定してください。";
            case Range::BearingSectors:
                return value >= 8 && value <= 16 && std::trunc(value) == value
                    ? nullptr : "8 以上 16 以下の整数を指定してください。";
            case Range::Finite:      return nullptr;
            case Range::NonNegative: return value >= 0.0 ? nullptr : "0 以上の値を指定してください。";
            case Range::Positive:    return positive ? nullptr : "正の値を指定してください。";
            case Range::Unit:        return value >= 0.0 && value <= 1.0 ? nullptr : "0 以上 1 以下の値を指定してください。";
            case Range::PositiveUnit: return positive && value <= 1.0 ? nullptr : "0 より大きく 1 以下の値を指定してください。";
            case Range::AtLeastOne:  return value >= 1.0 ? nullptr : "1 以上の値を指定してください。";
            case Range::FieldOfView: return positive && value <= 360.0 ? nullptr : "0 より大きく 360 以下の角度を指定してください。";
            }
            return "値の範囲が不明です。";
        }
    }

    PerceptionTuningLoadResult ParsePerceptionTuningJson(const Core::Container::String& json, PerceptionTuning& outTuning)
    {
        Core::JsonDocument document;
        Core::Container::String parseError;
        if (!Core::JsonDocument::TryParse(json, document, &parseError))
        {
            return {false, "知覚設定の JSON を解析できません。" + parseError};
        }
        const auto root = document.GetRoot();
        if (!root.IsObject())
        {
            return {false, "知覚設定のルートには JSON オブジェクトを指定してください。"};
        }
        const auto version = root.FindMember("version");
        if (version.IsValid() && (!version.IsNumber() || version.AsNumber() != 1.0))
        {
            return {false, "version には数値の 1 を指定してください。"};
        }

        PerceptionTuning next{};
        const Section sections[] = {
            {"vision", {
                {"fieldOfViewDegrees", next.Vision.FieldOfViewDegrees, Range::FieldOfView},
                {"fieldOfViewEdgeDegrees", next.Vision.FieldOfViewEdgeDegrees, Range::Positive},
                {"fadeStartMeters", next.Vision.FadeStartMeters, Range::Positive},
                {"maxDistanceMeters", next.Vision.MaxDistanceMeters, Range::Positive},
                {"terrainClearanceMeters", next.Vision.TerrainClearanceMeters, Range::NonNegative},
            }},
            {"grass", {
                {"opacityScale", next.Vision.GrassOpacityScale, Range::NonNegative},
                {"stepMeters", next.Vision.GrassStepMeters, Range::Positive},
            }},
            {"hearing", {
                {"windCoefficient", next.Hearing.WindCoefficient, Range::NonNegative},
                {"windReferenceSpeed", next.Hearing.WindReferenceSpeed, Range::Positive},
                {"windFactorMin", next.Hearing.WindFactorMin, Range::PositiveUnit},
                {"windFactorMax", next.Hearing.WindFactorMax, Range::AtLeastOne},
                {"audibleLevelDb", next.Hearing.AudibleLevelDb, Range::Finite},
                {"directionErrorBaseRadians", next.Hearing.DirectionErrorBaseRadians, Range::NonNegative},
                {"directionErrorMinRadians", next.Hearing.DirectionErrorMinRadians, Range::NonNegative},
                {"directionErrorMaxRadians", next.Hearing.DirectionErrorMaxRadians, Range::NonNegative},
            }},
            {"smell", {
                {"downwindLengthMeters", next.Smell.DownwindLengthMeters, Range::Positive},
                {"upwindLengthMeters", next.Smell.UpwindLengthMeters, Range::Positive},
                {"upwindFactor", next.Smell.UpwindFactor, Range::Unit},
                {"crossSigmaBaseMeters", next.Smell.CrossSigmaBaseMeters, Range::Positive},
                {"crossSigmaSpreadPerMeter", next.Smell.CrossSigmaSpreadPerMeter, Range::NonNegative},
                {"calmWindSpeed", next.Smell.CalmWindSpeed, Range::NonNegative},
                {"fullWindSpeed", next.Smell.FullWindSpeed, Range::Positive},
                {"calmLengthMeters", next.Smell.CalmLengthMeters, Range::Positive},
                {"windFilterSeconds", next.Smell.WindFilterSeconds, Range::Positive},
            }},
            {"awareness", {
                {"gain", next.Awareness.Gain, Range::NonNegative},
                {"decay", next.Awareness.Decay, Range::NonNegative},
                {"suspiciousThreshold", next.Awareness.SuspiciousThreshold, Range::PositiveUnit},
                {"alertThreshold", next.Awareness.AlertThreshold, Range::PositiveUnit},
                {"hysteresis", next.Awareness.Hysteresis, Range::NonNegative},
                {"reactionDelaySeconds", next.Awareness.ReactionDelaySeconds, Range::Positive},
                {"reactionJitterSeconds", next.Awareness.ReactionJitterSeconds, Range::NonNegative},
                {"memorySeconds", next.Awareness.MemorySeconds, Range::NonNegative},
            }},
            {"service", {
                {"raysPerStep", next.Service.RaysPerStep},
                {"grassSamplesPerStep", next.Service.GrassSamplesPerStep},
                {"minUpdateHz", next.Service.MinUpdateHz, Range::Positive},
                {"maxUpdateHz", next.Service.MaxUpdateHz, Range::Positive},
            }},
            {"noise", {
                {"metersPerSpeed", next.Noise.MetersPerSpeed, Range::Positive},
                {"minSpeed", next.Noise.MinSpeed, Range::NonNegative},
                {"movementLifetimeSeconds", next.Noise.MovementLifetimeSeconds, Range::Positive},
                {"maxLoudnessMeters", next.Noise.MaxLoudnessMeters, Range::Positive},
            }},
            {"stimulus", {
                {"smellDetectionConcentration", next.Stimulus.SmellDetectionConcentration, Range::Positive},
                {"minSmellStrength", next.Stimulus.MinSmellStrength, Range::PositiveUnit},
                {"minHearingStrength", next.Stimulus.MinHearingStrength, Range::PositiveUnit},
                {"solidRayClearanceMeters", next.Stimulus.SolidRayClearanceMeters, Range::NonNegative},
            }},
            {"hint", {
                {"bearingSectors", next.Hint.BearingSectors, Range::BearingSectors},
                {"strengthMax", next.Hint.StrengthMax, Range::PositiveUnit},
                {"strengthLevels", next.Hint.StrengthLevels},
                {"smoothingSeconds", next.Hint.SmoothingSeconds, Range::NonNegative},
                {"minStrength", next.Hint.MinStrength, Range::Unit},
            }},
        };
        for (const auto& section : sections)
        {
            const auto object = root.FindMember(section.Key);
            if (!object.IsValid())
            {
                continue;
            }
            if (!object.IsObject())
            {
                return {false, Core::Container::String(section.Key) + " にはオブジェクトを指定してください。"};
            }
            for (const auto& field : section.Fields)
            {
                const auto member = object.FindMember(field.Key);
                if (!member.IsValid())
                {
                    continue;
                }
                const char* error = member.IsNumber() ? field.Assign(member.AsNumber())
                                                      : "数値を指定してください。";
                if (error)
                {
                    return {false, Core::Container::String(section.Key) + "." + field.Key + " には次の制約があります。" + error};
                }
            }
        }

        if (next.Vision.FadeStartMeters >= next.Vision.MaxDistanceMeters)
        {
            return {false, "vision.fadeStartMeters は vision.maxDistanceMeters より小さくしてください。"};
        }
        if (next.Hearing.DirectionErrorMinRadians > next.Hearing.DirectionErrorMaxRadians)
        {
            return {false, "hearing.directionErrorMinRadians は hearing.directionErrorMaxRadians 以下にしてください。"};
        }
        if (next.Smell.CalmWindSpeed >= next.Smell.FullWindSpeed)
        {
            return {false, "smell.calmWindSpeed は smell.fullWindSpeed より小さくしてください。"};
        }
        if (next.Awareness.SuspiciousThreshold >= next.Awareness.AlertThreshold)
        {
            return {false, "awareness.suspiciousThreshold は awareness.alertThreshold より小さくしてください。"};
        }
        if (next.Awareness.Hysteresis >= next.Awareness.SuspiciousThreshold)
        {
            return {false, "awareness.hysteresis は awareness.suspiciousThreshold より小さくしてください。"};
        }
        if (next.Service.MinUpdateHz > next.Service.MaxUpdateHz)
        {
            return {false, "service.minUpdateHz は service.maxUpdateHz 以下にしてください。"};
        }
        const auto required = GetMaxPerceptionPairCost(next.Vision);
        if (next.Service.RaysPerStep < required.Rays)
        {
            Core::Container::AnsiStringBuilder error;
            error.AppendFormat("service.raysPerStep は知覚の 1 組に必要な最大のレイ数 %u 本以上にしてください。", required.Rays);
            return {false, error.ToString()};
        }
        if (next.Service.GrassSamplesPerStep < required.GrassSamples)
        {
            Core::Container::AnsiStringBuilder error;
            error.AppendFormat("service.grassSamplesPerStep は知覚の 1 組に必要な最大の草の標本数 %u 以上にしてください。", required.GrassSamples);
            return {false, error.ToString()};
        }
        outTuning = next;
        return {true, {}};
    }

    PerceptionTuningLoadResult LoadPerceptionTuningFromAssetFile(Core::Container::AnsiStringView path, PerceptionTuning& outTuning)
    {
        Core::Asset::AssetReadRequest request;
        request.InputPath = Core::Container::AnsiString(path);
        request.bAllowAbsolutePath = false;
        const auto asset = Core::Asset::AssetFileReader().Read(request);
        if (!asset.Succeeded())
        {
            return {false, request.InputPath + " の知覚設定を読み込めません。" + asset.Reason};
        }
        Core::Container::String json;
        if (!asset.Blob.IsEmpty())
        {
            json.append(reinterpret_cast<const char*>(asset.Blob.GetData()), asset.Blob.GetSize());
        }
        return ParsePerceptionTuningJson(json, outTuning);
    }
}
