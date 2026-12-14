// 飛行・群れの設定、止まり木の候補、知覚者の目の高さを論理パスから取得する。
#pragma once

#include "AI/Flight/FlightController.h"
#include "AI/Steering/FlockSettings.h"
#include "Container/PointerTypes.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/StringView.h"
#include "Container/VariableArray.h"

namespace NorvesLib::Modules::AI
{
    struct SteeringArchetype
    {
        bool bHasFlight = false;
        Flight::FlightParams Flight;
        bool bHasFlock = false;
        Steering::FlockSettings Flock;
        Core::Container::VariableArray<Math::Vector3> Perches; // ワールド座標での掃引球の中心
        bool bHasEyeHeight = false;
        float EyeHeight = 0.0f; // 所有 Entity の原点からの目の高さ（m）
    };

    /// 失敗時は out を既定値に戻し、error に不正な箇所と理由を返す。
    bool ParseSteeringArchetypeJson(Core::Container::Span<const uint8_t> json, SteeringArchetype& out,
                                    Core::Container::String& error);

    /// ゲームスレッド専用。読み込みの成否を論理パスごとに記憶する。
    class SteeringArchetypeCache
    {
    public:
        /// 空パス・読み込み失敗は nullptr。取得した設定は Clear まで有効。
        const SteeringArchetype* Find(Core::Container::AnsiStringView logicalPath);
        void Clear() { m_Entries.clear(); }

    private:
        struct Entry
        {
            Core::Container::String Path;
            Core::Container::TUniquePtr<SteeringArchetype> Archetype;
        };
        Core::Container::VariableArray<Entry> m_Entries;
    };
}
