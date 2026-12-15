// 動物の体や行動の設定と、ゲームスレッドで共有するキャッシュを定義する。
#pragma once

#include "AI/Behavior/AffinityModel.h"
#include "AI/Behavior/BehaviorMachineDefinition.h"
#include "AI/Behavior/StanceToClipTable.h"
#include "AI/Steering/FlockSettings.h"
#include "Container/PointerTypes.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/StringView.h"
#include "Container/VariableArray.h"
#include "Locomotion/QuadrupedLocomotionParams.h"
#include "Math/Vector4.h"
#include "Text/IdentityPool.h"
#include <cstdint>

namespace NorvesLib::Modules::AI
{
    class SteeringAgentComponent;

    /// 脳が操舵の部品に渡す設定を、部品の公開プロパティに加えずに更新する。
    struct BrainSteeringAccess
    {
        static void ClearFlockOverride(SteeringAgentComponent& agent);
        static void SetMotorParams(SteeringAgentComponent& agent, const Core::Locomotion::QuadrupedLocomotionParams& params);
    };

    /// 体を表すカプセルの寸法（m）。
    struct AnimalBodyParams
    {
        float Radius = 0.3f;
        float Height = 0.6f;
    };

    struct AnimalMotionParams
    {
        Core::Container::String LocomotionProfile; ///< 運動のプロファイルの論理パス。
        bool bHasLocomotionParams = false;
        Core::Locomotion::QuadrupedLocomotionParams LocomotionParams;
        float StrideScale = 1.0f; ///< 歩幅の倍率。
    };

    /// 指定した項目だけを操舵の部品に反映する。
    struct AnimalSteeringParams
    {
        bool bHasMaxSpeed = false;
        float MaxSpeed = 0.0f;
        bool bHasMaxAcceleration = false;
        float MaxAcceleration = 0.0f;
        bool bHasTurnRate = false;
        Math::Vector4 TurnRateBySpeed;
        Core::Container::String NavProfile;
        bool bHasFlock = false;
        Steering::FlockSettings Flock;
    };

    /// 感度や目の高さは 0 の指定と省略を区別する。
    struct AnimalSenseParams
    {
        bool bHasEyeHeight = false;
        float EyeHeight = 0.0f;
        bool bHasFieldOfView = false;
        float FieldOfViewDegrees = 0.0f;
        bool bHasVision = false;
        float Vision = 0.0f;
        bool bHasHearing = false;
        float Hearing = 0.0f;
        bool bHasSmell = false;
        float Smell = 0.0f;
        bool bHasUpdateHz = false;
        float UpdateHz = 0.0f;
    };

    struct AnimalArchetype
    {
        Core::Container::String Name;
        AnimalBodyParams Body;
        AnimalMotionParams Motion;
        AnimalSteeringParams Steering;
        AnimalSenseParams Senses;
        AffinityParams Affinity;
        AffinityBehaviorMap AffinityMap;
        StanceToClipTable Stances;
        int32_t LookPriority = 10;
        Core::Container::String BehaviorPath; ///< 行動の定義の論理パス。
        Core::Identity AffinitySubject; ///< 好感を変化させる対象のスロット名。空なら先頭の対象を使う。
        Core::Container::TSharedPtr<const BehaviorMachineDefinition> Behavior;
    };

    /// 行動の定義と運動プロファイルはパスだけを読む。失敗時は out を変えない。
    bool ParseAnimalArchetypeJson(Core::Container::Span<const uint8_t> json, AnimalArchetype& out,
                                  Core::Container::String& error);

    /// ゲームスレッド専用。読み直しや Clear の後も、取得済みの設定は共有ポインタを手放すまで有効。
    class AnimalArchetypeCache
    {
    public:
        /// 名前ごとに初回だけ読み込む。失敗した名前には次の読み直しまで nullptr を返す。
        Core::Container::TSharedPtr<const AnimalArchetype> Find(Core::Container::AnsiStringView name);

        /// 失敗した項目も含めて全件を読み直し、失敗したファイルの数を返す。失敗時は前の設定と世代を保つ。
        uint32_t ReloadAll();

        /// 初回の成功で 1 になり、差し替えるたびに増える。まだ成功していない名前には 0 を返す。
        uint32_t GetGeneration(Core::Container::AnsiStringView name) const;
        const Core::Container::String& GetLastError() const { return m_LastError; }
        void Clear();

    private:
        struct Entry
        {
            Core::Container::String Name;
            Core::Container::TSharedPtr<const AnimalArchetype> Archetype;
            uint32_t Generation = 0;
            Core::Container::String Error;
        };

        struct BehaviorEntry
        {
            void Read();

            Core::Container::String Path;
            Core::Container::TSharedPtr<const BehaviorMachineDefinition> Definition;
            Core::Container::String Error;
        };

        const Entry* FindEntry(Core::Container::AnsiStringView name) const;
        const BehaviorEntry& FindBehavior(const Core::Container::String& path);
        Core::Container::String Load(Entry& entry);

        Core::Container::VariableArray<Entry> m_Entries;
        Core::Container::VariableArray<BehaviorEntry> m_Behaviors;
        Core::Container::String m_LastError;
    };
} // namespace NorvesLib::Modules::AI
