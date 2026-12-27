// 行動を名前で登録し、個体ごとに生成するための登録表を定義する。
#pragma once

#include "AI/Behavior/BehaviorTypes.h"
#include "Container/PointerTypes.h"
#include "Container/UnorderedMap.h"
#include "Text/IdentityPool.h"
#include <cstddef>

namespace NorvesLib::Modules::AI
{
    using BehaviorFactoryFn = Core::Container::TUniquePtr<IBehavior> (*)();

    /// AIModule が所有する行動の登録表。登録・参照・生成はすべて GameThread 専用。
    class BehaviorFactoryRegistry
    {
    public:
        /// 名前が空、生成関数が nullptr、または登録済みなら表を変更せず false を返す。
        bool Register(Core::Identity name, BehaviorFactoryFn factory);
        bool Contains(Core::Identity name) const;

        /// 登録した生成関数を呼び、行動の所有権を呼び出し元に渡す。未登録なら nullptr。
        Core::Container::TUniquePtr<IBehavior> Create(Core::Identity name) const;
        size_t Size() const { return m_Factories.size(); }

    private:
        Core::Container::UnorderedMap<Core::Identity, BehaviorFactoryFn, Core::Identity::Hasher> m_Factories;
    };
}
