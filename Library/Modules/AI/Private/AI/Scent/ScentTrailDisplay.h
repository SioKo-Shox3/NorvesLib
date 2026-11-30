#pragma once

#include "AI/Scent/ScentDisplayRequest.h"
#include "Container/VariableArray.h"
#include "Rendering/ScentTrailRenderData.h"

namespace NorvesLib::Core::Rendering
{
    class RenderWorld;
}

namespace NorvesLib::Modules::AI
{
    class ScentTrailService;

    /// GameThread で出し手ごとの要求を保持し、そのフレームに描く帯を選ぶ。
    class ScentTrailDisplay
    {
    public:
        void Submit(uint64_t requesterId, const ScentDisplayRequest& request);
        void Clear(uint64_t requesterId);
        void ClearAll();
        void Update(const ScentTrailService& trails, Core::Rendering::RenderWorld& world);
        bool Get(Core::Rendering::ScentTrailRenderData& outData) const;
        void Shutdown(Core::Rendering::RenderWorld& world);

    private:
        void Disable(Core::Rendering::RenderWorld& world);

        struct Entry
        {
            uint64_t RequesterId;
            ScentDisplayRequest Request;
        };

        Core::Container::VariableArray<Entry> m_Requests;
        Core::Rendering::ScentTrailRenderData m_Data;
        bool m_bEnabled = false;
    };
}
