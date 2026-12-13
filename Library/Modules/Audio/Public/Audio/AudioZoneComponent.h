// リスナーの居場所で屋内度とリバーブを上書きする音のゾーンを定める。
#pragma once

#include "Component/Component.h"
#include "Math/Vector3.h"

#include <cstdint>

namespace NorvesLib::Modules::Audio
{
    enum class AudioZoneShape : uint8_t { Box, Sphere };

    /// リバーブのプリセットの上書き。None のときは屋内度と樹冠の密度から決める。
    enum class AudioZoneReverbOverride : uint8_t { None, Outdoor, Forest, Indoor };

    class IAudioModule;

    /**
     * @brief リスナーが箱または球に入ると屋内度とリバーブを上書きする。GameThread 専用。
     * 物理に依存せず、持ち主のワールド位置と回転で形を配置する。拡縮は適用しない。
     * 境界を含み、重なりでは Priority が大きい方、同値なら持ち主の ObjectId が小さい方、
     * それも同じなら登録リストで先にある方を選ぶ。
     */
    class AudioZoneComponent : public Core::Component::Component
    {
        REFLECTION_CLASS(AudioZoneComponent, Core::Component::Component)

    public:
        AudioZoneComponent();
        AudioZoneComponent(const AudioZoneComponent&) = delete;
        AudioZoneComponent& operator=(const AudioZoneComponent&) = delete;

        void Initialize() override;
        void Finalize() override;

        PROPERTY(AudioZoneShape, Shape)
        /// 箱の回転軸に沿った半分の大きさ（m）。
        PROPERTY(Math::Vector3, BoxHalfExtents)
        /// 球の半径（m）。
        PROPERTY(float, SphereRadius)
        /// 屋内度（0～1）。
        PROPERTY(float, Indoor)
        PROPERTY(AudioZoneReverbOverride, ReverbOverride)
        PROPERTY(int32_t, Priority)
        /// 屋内度とリバーブを目標値へ寄せる時定数（秒）。
        PROPERTY(float, TimeConstantSeconds)

    private:
        [[nodiscard]] IAudioModule* FindRegisteredModule() const;
        IAudioModule* m_AudioModule = nullptr;
    };
}
