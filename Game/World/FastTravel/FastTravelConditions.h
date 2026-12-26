// ファストトラベルを禁止する条件と、その理由を表示するためのキーを定義する。
#pragma once

#include "IFastTravelCondition.h"
#include "Delegate/Delegate.h"

namespace NorvesLib::Core
{
    class World;
}

namespace NorvesLib::Modules::Gameplay::World
{
    class EncounterService;
}

namespace Game::FastTravel
{
    namespace FastTravelReasonKeys
    {
        inline constexpr const char* Cutscene = "fast_travel.blocked.cutscene";
        inline constexpr const char* Engaged = "fast_travel.blocked.engaged";
        inline constexpr const char* Clinging = "fast_travel.blocked.clinging";
        inline constexpr const char* NoPlayer = "fast_travel.blocked.no_player";
    }

    // 以下は GameThread 専用。問い合わせが true を返す間だけ、指定した理由で移動を禁止する。
    class FastTravelQueryCondition final : public IFastTravelCondition
    {
    public:
        explicit FastTravelQueryCondition(const char* reasonKey);

        // 未束縛の Delegate を渡すと問い合わせを外し、この条件では移動を許可する。
        void SetQuery(NorvesLib::Core::Delegate<bool> query);
        Container::String GetBlockReasonKey() const override;

    private:
        Container::String m_ReasonKey;
        NorvesLib::Core::Delegate<bool> m_Query;
    };

    bool IsFastTravelPlayerMissing(NorvesLib::Core::World& world);

    // プレイヤーの根か子孫のセンサーが一つでも交戦中なら true を返す。
    bool IsFastTravelPlayerEngaged(NorvesLib::Core::World& world,
                                   const NorvesLib::Modules::Gameplay::World::EncounterService& encounters);
} // namespace Game::FastTravel
