// 匂いのゲームプレイで使う Tick をワールドに登録する。
#pragma once

namespace NorvesLib::Core
{
    class World;
}

namespace Game::Gameplay::Scent
{
    void RegisterScentTicks(NorvesLib::Core::World& world);
}
