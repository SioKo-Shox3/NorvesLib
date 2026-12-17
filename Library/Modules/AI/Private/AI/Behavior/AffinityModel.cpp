// 知覚による好感の変化と減衰を計算し、距離や表情を決める表を読み込んで補間する。
#include "AI/Behavior/AffinityModel.h"

#include "AI/Behavior/BehaviorJson.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <utility>

namespace NorvesLib::Modules::AI
{
    using Core::Container::String;
    using Core::Container::VariableArray;
    using Core::JsonValue;

    namespace
    {
        float Saturate(double value)
        {
            return std::isnan(value) ? 0.0f : static_cast<float>(std::clamp(value, 0.0, 1.0));
        }

        AffinityMapOutput Interpolate(const AffinityMapOutput& a, const AffinityMapOutput& b, float t)
        {
            AffinityMapOutput result;
            result.DistanceMin = std::lerp(a.DistanceMin, b.DistanceMin, t);
            result.DistanceMax = std::lerp(a.DistanceMax, b.DistanceMax, t);
            result.ApproachSpeedScale = std::lerp(a.ApproachSpeedScale, b.ApproachSpeedScale, t);
            result.GazeWeight = std::lerp(a.GazeWeight, b.GazeWeight, t);
            result.GazeHoldMin = std::lerp(a.GazeHoldMin, b.GazeHoldMin, t);
            result.GazeHoldMax = std::lerp(a.GazeHoldMax, b.GazeHoldMax, t);
            result.GazeAvertMin = std::lerp(a.GazeAvertMin, b.GazeAvertMin, t);
            result.GazeAvertMax = std::lerp(a.GazeAvertMax, b.GazeAvertMax, t);
            result.BodyAngle = std::lerp(a.BodyAngle, b.BodyAngle, t);
            result.TailPose = std::lerp(a.TailPose, b.TailPose, t);
            result.EarPose = std::lerp(a.EarPose, b.EarPose, t);
            result.HeadLowering = std::lerp(a.HeadLowering, b.HeadLowering, t);
            return result;
        }
    } // namespace

    void AffinityState::Reset(const AffinityValues& initial)
    {
        m_Values = {Saturate(initial.Trust), Saturate(initial.Fear),
                    Saturate(initial.Curiosity), Saturate(initial.Familiarity)};
    }

    void AffinityState::Update(const AffinityParams& params, const AffinityValues& baseline,
                               const AffinityObservation& observation, float dt)
    {
        if (!std::isfinite(dt) || dt <= 0.0f)
        {
            return;
        }

        // 大きな観測値でも減衰前に積があふれないよう、途中の値は倍精度で持つ。
        const auto& events = params.Events;
        const double seconds = dt;
        double trust = m_Values.Trust;
        double fear = m_Values.Fear;
        double curiosity = m_Values.Curiosity;
        double familiarity = m_Values.Familiarity;
        if (observation.bSubjectVisible)
        {
            if (std::isfinite(observation.ApproachSpeed) && observation.ApproachSpeed > events.ApproachSpeedThreshold)
            {
                const double excess = static_cast<double>(observation.ApproachSpeed) - events.ApproachSpeedThreshold;
                fear += events.ApproachFearGain * excess * seconds;
                trust -= events.ApproachTrustLoss * excess * seconds;
            }
            if (std::isfinite(observation.Distance))
            {
                if (observation.bInsideBand)
                {
                    trust += events.DwellTrustGain * seconds;
                    familiarity += events.DwellFamiliarityGain * seconds;
                }
                if (observation.bTooClose)
                {
                    fear += events.CloseFearGain * seconds;
                }
            }
        }
        if (std::isfinite(observation.NoiseStrength))
        {
            const double strength = Saturate(observation.NoiseStrength);
            fear += events.NoiseFearGain * strength * seconds;
            curiosity += events.NoiseCuriosityGain * strength * seconds;
        }

        // 半減期ごとに基準値との差が半分になる。範囲を制限するのは減衰後だけ。
        const auto decay = [seconds](double value, double target, double halfLife)
        {
            return Saturate(target + (value - target) * std::exp2(-seconds / halfLife));
        };
        const auto& halfLife = params.HalfLifeSeconds;
        m_Values = {decay(trust, baseline.Trust, halfLife.Trust),
                    decay(fear, baseline.Fear, halfLife.Fear),
                    decay(curiosity, baseline.Curiosity, halfLife.Curiosity),
                    decay(familiarity, baseline.Familiarity, halfLife.Familiarity)};
    }

    bool AffinityBehaviorMap::Configure(VariableArray<AffinityMapRow> rows, const AffinityMapOutput& fearRow,
                                        float fearThreshold, float fearFull, String& error)
    {
        using namespace BehaviorJson;
        error.clear();
        if (rows.size() < 2)
        {
            return Fail(error, "map", "には 2 行以上が必要です");
        }
        for (size_t i = 0; i < rows.size(); ++i)
        {
            const float trust = rows[i].Trust;
            if (!std::isfinite(trust) || trust < 0.0f || trust > 1.0f)
            {
                return Fail(error, Join(Index("map", i), "trust"), "は 0〜1 の有限の数値にしてください");
            }
            if (i > 0 && trust <= rows[i - 1].Trust)
            {
                return Fail(error, Join(Index("map", i), "trust"), "は前の行より大きくしてください");
            }
        }
        if (rows.front().Trust != 0.0f)
        {
            return Fail(error, "map[0].trust", "は 0 にしてください");
        }
        if (rows.back().Trust != 1.0f)
        {
            return Fail(error, Join(Index("map", rows.size() - 1), "trust"), "は 1 にしてください");
        }
        if (!std::isfinite(fearThreshold) || fearThreshold < 0.0f || fearThreshold > 1.0f)
        {
            return Fail(error, "fear.threshold", "は 0〜1 の有限の数値にしてください");
        }
        if (!std::isfinite(fearFull) || fearFull <= fearThreshold || fearFull > 1.0f)
        {
            return Fail(error, "fear.full", "は threshold より大きく 1 以下にしてください");
        }

        m_Rows = std::move(rows);
        m_FearRow = fearRow;
        m_FearThreshold = fearThreshold;
        m_FearFull = fearFull;
        return true;
    }

    AffinityMapOutput AffinityBehaviorMap::Evaluate(const AffinityValues& values) const
    {
        const float fear = Saturate(values.Fear);
        if (fear >= m_FearFull)
        {
            return m_FearRow;
        }

        const float trust = Saturate(values.Trust);
        const auto upper = std::lower_bound(m_Rows.begin() + 1, m_Rows.end(), trust,
            [](const AffinityMapRow& row, float value) { return row.Trust < value; });
        const auto& lower = *(upper - 1);
        const float t = (trust - lower.Trust) / (upper->Trust - lower.Trust);
        const auto output = Interpolate(lower.Output, upper->Output, t);
        if (fear <= m_FearThreshold)
        {
            return output;
        }

        const float f = (fear - m_FearThreshold) / (m_FearFull - m_FearThreshold);
        return Interpolate(output, m_FearRow, f * f * (3.0f - 2.0f * f));
    }

    namespace
    {
        using namespace BehaviorJson;

        constexpr float MaxFloat = std::numeric_limits<float>::max();
        constexpr float MinPositive = std::numeric_limits<float>::denorm_min();

        bool ReadValues(JsonValue object, const String& path, AffinityValues& values,
                        float minValue, float maxValue, String& error)
        {
            if (!object.IsValid())
            {
                return true;
            }
            return CheckKeys(object, path, {"trust", "fear", "curiosity", "familiarity"}, error) &&
                   ReadFloat(object, "trust", path, values.Trust, false, minValue, maxValue, error) &&
                   ReadFloat(object, "fear", path, values.Fear, false, minValue, maxValue, error) &&
                   ReadFloat(object, "curiosity", path, values.Curiosity, false, minValue, maxValue, error) &&
                   ReadFloat(object, "familiarity", path, values.Familiarity, false, minValue, maxValue, error);
        }

        bool ReadEvents(JsonValue object, const String& path, AffinityEventParams& events, String& error)
        {
            if (!object.IsValid())
            {
                return true;
            }
            const auto read = [&](const char* key, float& value)
            {
                return ReadFloat(object, key, path, value, false, 0.0f, MaxFloat, error);
            };
            return CheckKeys(object, path, {"approachSpeedThreshold", "approachFearGain", "approachTrustLoss",
                                            "dwellTrustGain", "dwellFamiliarityGain", "closeFearGain",
                                            "noiseFearGain", "noiseCuriosityGain"}, error) &&
                   read("approachSpeedThreshold", events.ApproachSpeedThreshold) &&
                   read("approachFearGain", events.ApproachFearGain) &&
                   read("approachTrustLoss", events.ApproachTrustLoss) &&
                   read("dwellTrustGain", events.DwellTrustGain) &&
                   read("dwellFamiliarityGain", events.DwellFamiliarityGain) &&
                   read("closeFearGain", events.CloseFearGain) &&
                   read("noiseFearGain", events.NoiseFearGain) &&
                   read("noiseCuriosityGain", events.NoiseCuriosityGain);
        }

        bool ReadRow(JsonValue row, const String& path, AffinityMapOutput& out, float* trust, String& error)
        {
            // 恐れで上書きする行には信頼の値を指定できない。
            static constexpr const char* keys[] = {"trust", "distance", "approachScale", "gazeWeight", "gazeHold",
                                                   "gazeAvert", "bodyAngle", "tail", "ear", "headLowering"};
            const Core::Container::Span<const char* const> allowed(keys);
            if (!CheckKeys(row, path, trust ? allowed : allowed.subspan(1), error) ||
                (trust && !ReadFloat(row, "trust", path, *trust, true, 0.0f, 1.0f, error)))
            {
                return false;
            }

            float distance[2];
            if (!ReadFloatArray(row, "distance", path, distance, 2, true, 0.0f, MaxFloat, error))
            {
                return false;
            }
            if (distance[0] >= distance[1])
            {
                return Fail(error, Join(path, "distance"), "の最小値が最大値以上です（矛盾する距離帯）");
            }
            out.DistanceMin = distance[0];
            out.DistanceMax = distance[1];
            if (!ReadFloat(row, "bodyAngle", path, out.BodyAngle, true, 0.0f, std::numbers::pi_v<float>, error))
            {
                return false;
            }
            // float の π は真の値より少し大きいので、丸める前の数値でも上限を調べる。
            if (row.FindMember("bodyAngle").AsNumber() > std::numbers::pi)
            {
                return Fail(error, Join(path, "bodyAngle"), "は π 以下にしてください");
            }
            return ReadFloat(row, "approachScale", path, out.ApproachSpeedScale, true, MinPositive, 4.0f, error) &&
                   ReadFloat(row, "gazeWeight", path, out.GazeWeight, true, 0.0f, 1.0f, error) &&
                   ReadFloatPair(row, "gazeHold", path, out.GazeHoldMin, out.GazeHoldMax, true, MinPositive, 30.0f, error) &&
                   ReadFloatPair(row, "gazeAvert", path, out.GazeAvertMin, out.GazeAvertMax, true, MinPositive, 30.0f, error) &&
                   ReadFloat(row, "tail", path, out.TailPose, true, -1.0f, 1.0f, error) &&
                   ReadFloat(row, "ear", path, out.EarPose, true, -1.0f, 1.0f, error) &&
                   ReadFloat(row, "headLowering", path, out.HeadLowering, true, 0.0f, 1.0f, error);
        }
    } // namespace

    bool ParseAffinityJson(const JsonValue& affinity, const String& path, AffinityParams& params,
                           AffinityBehaviorMap& map, String& error)
    {
        using namespace BehaviorJson;
        AffinityParams parsed;
        if (!CheckKeys(affinity, path, {"baseline", "halfLifeSeconds", "events", "map", "fear"}, error) ||
            !ReadValues(affinity.FindMember("baseline"), Join(path, "baseline"), parsed.Baseline, 0.0f, 1.0f, error) ||
            !ReadValues(affinity.FindMember("halfLifeSeconds"), Join(path, "halfLifeSeconds"),
                        parsed.HalfLifeSeconds, MinPositive, MaxFloat, error) ||
            !ReadEvents(affinity.FindMember("events"), Join(path, "events"), parsed.Events, error))
        {
            return false;
        }

        const auto array = affinity.FindMember("map");
        const String mapPath = Join(path, "map");
        if (!array.IsArray())
        {
            return Fail(error, mapPath, "には信頼の値と行動を並べた配列が必要です");
        }
        VariableArray<AffinityMapRow> rows;
        rows.reserve(array.GetArraySize());
        for (size_t i = 0; i < array.GetArraySize(); ++i)
        {
            auto& row = rows.emplace_back();
            const auto element = array.GetArrayElement(i);
            const String rowPath = Index(mapPath, i);
            if (!ReadRow(element, rowPath, row.Output, &row.Trust, error))
            {
                return false;
            }
            // 1 未満の入力が float への変換で 1 に丸められても、末尾の行には使えない。
            if (i + 1 == array.GetArraySize() && element.FindMember("trust").AsNumber() != 1.0)
            {
                return Fail(error, Join(rowPath, "trust"), "は 1 にしてください");
            }
        }

        const auto fear = affinity.FindMember("fear");
        const String fearPath = Join(path, "fear");
        float threshold = 0.0f;
        float full = 0.0f;
        AffinityMapOutput fearRow;
        if (!CheckKeys(fear, fearPath, {"threshold", "full", "row"}, error) ||
            !ReadFloat(fear, "threshold", fearPath, threshold, true, 0.0f, 1.0f, error) ||
            !ReadFloat(fear, "full", fearPath, full, true, 0.0f, 1.0f, error) ||
            !ReadRow(fear.FindMember("row"), Join(fearPath, "row"), fearRow, nullptr, error))
        {
            return false;
        }

        // 表の検査が最後まで通ってから、個体の設定も差し替える。
        if (!map.Configure(std::move(rows), fearRow, threshold, full, error))
        {
            error = Join(path, error.c_str());
            return false;
        }
        params = parsed;
        return true;
    }
} // namespace NorvesLib::Modules::AI
