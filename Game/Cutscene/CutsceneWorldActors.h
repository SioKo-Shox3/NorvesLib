// カットシーンで使うアクターを World の配置階層から探す。
#pragma once

#include "Container/StringView.h"
#include "Object/Entity.h"
#include "Object/World.h"

namespace Game::Cutscene
{
    /// 根から親、子の順に深さ優先で訪ね、破棄予約済みの枝は除く。
    /// visitor が true を返したら列挙全体を打ち切り、true を返す。
    template <typename Visitor>
    bool VisitWorldActors(NorvesLib::Core::World& world, Visitor&& visitor)
    {
        using NorvesLib::Core::Entity;
        const auto visit = [&visitor](const auto& self, Entity& entity) -> bool
        {
            if (entity.IsPendingDestroy())
            {
                return false;
            }
            if (visitor(entity))
            {
                return true;
            }
            for (Entity* child : entity.GetChildEntities())
            {
                if (self(self, *child))
                {
                    return true;
                }
            }
            return false;
        };

        for (Entity* root : world.GetRootEntities())
        {
            if (visit(visit, *root))
            {
                return true;
            }
        }
        return false;
    }

    /// 空でない配置キーと完全に一致する Entity が一つだけある場合に返す。
    [[nodiscard]] NorvesLib::Core::Entity* FindPlacedActorByKey(
        NorvesLib::Core::World& world, NorvesLib::Core::Container::StringView key);
} // namespace Game::Cutscene
