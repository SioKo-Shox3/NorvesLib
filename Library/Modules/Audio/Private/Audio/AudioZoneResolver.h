// リスナーの位置が入る音のゾーンを選ぶ解決器と、ゾーンの登録口を定める。
#pragma once

#include "Audio/IAudioModule.h"
#include "Container/Span.h"
#include "Math/Vector3.h"

namespace NorvesLib::Modules::Audio
{
    class AudioZoneComponent;

    namespace Private
    {
        /// 音のゾーンの登録を受け付ける。GameThread 専用。再登録と未登録の解除は何もしない。
        class IAudioZoneHost
        {
        public:
            virtual ~IAudioZoneHost() = default;
            virtual void RegisterZone(AudioZoneComponent& zone) = 0;
            virtual void UnregisterZone(AudioZoneComponent& zone) = 0;
        };

        [[nodiscard]] inline IAudioZoneHost* FindAudioZoneHost(IAudioModule* module)
        {
            return dynamic_cast<IAudioZoneHost*>(module);
        }

        /// 持ち主のワールド位置・回転に置いた形の境界を含む。持ち主の欠落、非有限の点、非有限または負の寸法は偽。
        [[nodiscard]] bool IsPointInsideAudioZone(const AudioZoneComponent& zone, const Math::Vector3& point) noexcept;

        /// 点を含むゾーンのうち Priority が最大のものを返す。同値なら持ち主の ObjectId が小さい方、それも同じなら先の要素を選ぶ。
        /// nullptr の要素は飛ばし、該当するゾーンがなければ nullptr を返す。
        [[nodiscard]] AudioZoneComponent* SelectAudioZone(Core::Container::Span<AudioZoneComponent* const> zones,
                                                          const Math::Vector3& point) noexcept;
    }
}
