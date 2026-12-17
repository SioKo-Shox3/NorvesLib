// 音の遮蔽判定からリスナー自身の剛体とコライダーを除く。
#pragma once

#include "Audio/IAudioOcclusion.h"

namespace Game::Gameplay::Audio
{
    namespace AudioModule = NorvesLib::Modules::Audio;

    class ListenerOcclusionFilter final : public AudioModule::IAudioListenerQueryFilterSource
    {
    public:
        void FillListenerQueryFilter(const NorvesLib::Core::Entity& listener,
                                     NorvesLib::Core::Scene::PhysicsQueryFilter& inOutFilter) const override;
    };
} // 名前空間 Game::Gameplay::Audio
