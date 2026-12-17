// 知覚の処理とゲームが共有する騒音・知覚の記憶・ヒントの型を定義する。
#pragma once

#include "Container/VariableArray.h"
#include "Math/Vector3.h"
#include "Scene/AcousticTransmission.h"
#include "Scene/PhysicsHandles.h"
#include <cstdint>

namespace NorvesLib::Modules::AI
{
    struct NoiseEvent
    {
        Math::Vector3 Position; ///< 音源の位置（m）。
        float Loudness = 0.0f; ///< 無風・遮蔽なしで聞こえなくなる半径（m、正の有限値）。
        Core::Scene::ESoundClass Kind = Core::Scene::ESoundClass::Footstep;
        Core::Scene::ColliderHandle SourceCollider; ///< 発生源のコライダー。無ければ無効。
        float Lifetime = 0.0f; ///< 騒音が残る時間（s、正の有限値）。
    };

    class INoiseSink
    {
    public:
        virtual ~INoiseSink() = default;

        /// GameThread で呼ぶ。位置が非有限、または半径・寿命が正の有限値でない入力は捨てて false を返す。
        virtual bool Submit(const NoiseEvent& event) = 0;
    };

    enum class EPerceptionSense : uint8_t { Vision, Hearing, Smell };
    inline constexpr uint32_t kPerceptionSenseCount = 3;

    /// AI/Perception/AwarenessIntegrator.h の EAwarenessLevel と同じ並び。
    enum class EPerceptionAwareness : uint8_t { Unaware, Suspicious, Alert };

    /// 刺激の持ち主の ObjectId と代表のコライダー。騒音だけの源は ObjectId を 0 とし、
    /// Release で EntityHandle が無効になるため、コライダーで同定する。
    struct PerceptionTargetId
    {
        uint64_t ObjectId = 0;
        Core::Scene::ColliderHandle Collider;
    };

    constexpr bool operator==(const PerceptionTargetId& a, const PerceptionTargetId& b)
    {
        return a.ObjectId == b.ObjectId && a.Collider == b.Collider;
    }

    /// ObjectId、コライダーの Index、Generation の順に比較する。
    constexpr bool IsPerceptionTargetLess(const PerceptionTargetId& a, const PerceptionTargetId& b)
    {
        return a.ObjectId < b.ObjectId || (a.ObjectId == b.ObjectId && a.Collider < b.Collider);
    }

    struct PerceivedStimulus
    {
        PerceptionTargetId Target;
        EPerceptionSense Sense = EPerceptionSense::Vision;
        float Strength = 0.0f; ///< 刺激の強さ（0〜1）。
        Math::Vector3 LastKnownPos;
        bool bHasLastKnownPos = false;
        float SinceSeconds = 0.0f; ///< 最後に正の強さで感じてからの秒数。
        float DirUncertainty = 0.0f; ///< 方向の不確かさ（rad）。視覚と嗅覚は 0。
    };

    struct PerceivedTarget
    {
        PerceptionTargetId Target;
        float Awareness = 0.0f;
        EPerceptionAwareness Level = EPerceptionAwareness::Unaware;
        Math::Vector3 LastKnownPos;
        bool bHasLastKnownPos = false;
        float SinceSeconds = 0.0f;
    };

    struct PerceptionMemory
    {
        /// IsPerceptionTargetLess による Target の昇順。同じ対象の刺激は Sense の昇順。
        Core::Container::VariableArray<PerceivedStimulus> Stimuli;
        Core::Container::VariableArray<PerceivedTarget> Targets; ///< Target の昇順。
        float SinceUpdateSeconds = 0.0f; ///< 最後に更新を終えてからの秒数。
        uint32_t UpdateCount = 0; ///< 更新を終えた回数。
        Math::Vector3 ObserverPosition; ///< 最後に完了した知覚更新で使った観測者の目の位置（m）。
        bool bHasObserverPosition = false; ///< 観測者の位置が有効か。
        float SinceObservationSeconds = 0.0f; ///< 最後に完了した更新の開始時（ObserverPosition を取得した時点）からの秒数。

        /// 指定した対象と感覚の刺激を返す。無ければ nullptr。
        const PerceivedStimulus* Find(const PerceptionTargetId& target, EPerceptionSense sense) const
        {
            for (const auto& stimulus : Stimuli)
            {
                if (stimulus.Target == target && stimulus.Sense == sense)
                {
                    return &stimulus;
                }
                if (IsPerceptionTargetLess(target, stimulus.Target))
                {
                    break;
                }
            }
            return nullptr;
        }

        /// 指定した対象の記憶を返す。無ければ nullptr。
        const PerceivedTarget* FindTarget(const PerceptionTargetId& target) const
        {
            for (const auto& entry : Targets)
            {
                if (entry.Target == target)
                {
                    return &entry;
                }
                if (IsPerceptionTargetLess(target, entry.Target))
                {
                    break;
                }
            }
            return nullptr;
        }
    };

    enum class EHintKind : uint8_t { Sound, Scent };

    struct HintSample
    {
        EHintKind Kind = EHintKind::Sound;
        float BearingRad = 0.0f; ///< カメラの前方を 0、上から見て右回りを正とする (−π, π] の量子化した方位。
        float Strength = 0.0f; ///< 上限と段数で丸めた強さ（0〜1）。
        uint64_t SourceId = 0; ///< 持ち主の ObjectId。Entity の無い源は最上位ビットを立て、続く 31 ビットにコライダーの Index、下位 32 ビットに Generation を格納する。
    };
}
