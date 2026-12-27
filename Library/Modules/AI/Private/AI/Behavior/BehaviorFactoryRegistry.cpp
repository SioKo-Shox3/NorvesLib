// 行動の生成関数を名前で登録し、指定された行動を生成する。
#include "AI/Behavior/BehaviorFactoryRegistry.h"

namespace NorvesLib::Modules::AI
{
    bool BehaviorFactoryRegistry::Register(Core::Identity name, BehaviorFactoryFn factory)
    {
        if (!name.IsValid() || !factory)
        {
            return false;
        }
        return m_Factories.try_emplace(name, factory).second;
    }

    bool BehaviorFactoryRegistry::Contains(Core::Identity name) const
    {
        return m_Factories.contains(name);
    }

    Core::Container::TUniquePtr<IBehavior> BehaviorFactoryRegistry::Create(Core::Identity name) const
    {
        const auto it = m_Factories.find(name);
        return it != m_Factories.end() ? it->second() : nullptr;
    }
}
