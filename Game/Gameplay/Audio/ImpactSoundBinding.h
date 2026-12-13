// 衝突の力積を接触点の再生音へ結び付ける設定と通知の受け口を定義する。
#pragma once

#include "Audio/AudioSpatial.h"
#include "Audio/ImpactSoundMap.h"
#include "Audio/ISoundSystem.h"
#include "Container/PointerTypes.h"
#include "Physics/PhysicsTypes.h"

#include <cstdint>

namespace NorvesLib::Modules::Physics
{
    class ColliderComponent;
}

namespace Game::Gameplay::Audio
{
    namespace AudioModule = NorvesLib::Modules::Audio;
    namespace PhysicsModule = NorvesLib::Modules::Physics;

    struct ImpactSoundBindingSettings
    {
        AudioModule::ImpactSoundMapSettings Map;
        AudioModule::AudioEmitterSpatialSettings Spatial;
        uint64_t OwnerKey = 0; ///< 再生の持ち主と音の出来事の SourceObjectId に使うキー。
    };

    struct ImpactSoundBindingDiagnostics
    {
        uint64_t HitCount = 0; ///< 直接渡されたものを含む衝突通知の総数。
        uint64_t PlayedCount = 0; ///< 再生に成功した回数。
        uint64_t SilentCount = 0; ///< 力積の評価で無音になった回数。
        uint64_t PlayFailedCount = 0; ///< 再生を試みて失敗した回数。
    };

    /// GameThread 専用。コライダーと音声システムは借用する。
    /// 呼び手はコライダーの登録解除と音声モジュールの破棄に先立ち、Unbind するか本オブジェクトを破棄する。
    /// Bind ごとに購読の状態を作り、Unbind・付け替え・破棄で無効にする。
    /// Physics が配送前に複製した通知も、購読が無効なら結線に触れない。
    class ImpactSoundBinding
    {
    public:
        ImpactSoundBinding() = default;
        ~ImpactSoundBinding();
        ImpactSoundBinding(const ImpactSoundBinding&) = delete;
        ImpactSoundBinding& operator=(const ImpactSoundBinding&) = delete;
        ImpactSoundBinding(ImpactSoundBinding&&) = delete;
        ImpactSoundBinding& operator=(ImpactSoundBinding&&) = delete;

        /// 力積の設定が有効なら全設定を適用する。不正なら前の設定を保つ。
        bool Configure(const ImpactSoundBindingSettings& settings);
        PhysicsModule::EPhysicsResult Bind(PhysicsModule::ColliderComponent& collider, AudioModule::ISoundSystem& soundSystem);
        void Unbind();

        /// 通知ごとに接触点で最大 1 回再生する。相手のコライダーにも結線があれば、同じ接触で各受け手が 1 回ずつ再生できる。
        AudioModule::AudioResult HandleHit(const PhysicsModule::PhysicsContactEvent& event);

        [[nodiscard]] const ImpactSoundBindingDiagnostics& GetDiagnostics() const;
        [[nodiscard]] const AudioModule::ImpactSoundMap& GetMap() const;
        [[nodiscard]] bool IsBound() const;

    private:
        struct HitSubscription;

        void OnHit(const PhysicsModule::PhysicsContactEvent& event);

        AudioModule::ImpactSoundMap m_Map;
        AudioModule::AudioEmitterSpatialSettings m_Spatial;
        uint64_t m_OwnerKey = 0;
        PhysicsModule::ColliderComponent* m_Collider = nullptr;
        AudioModule::ISoundSystem* m_SoundSystem = nullptr;
        PhysicsModule::PhysicsCallbackHandle m_HitHandle;
        NorvesLib::Core::Container::TSharedPtr<HitSubscription> m_Subscription;
        ImpactSoundBindingDiagnostics m_Diagnostics;
    };
}
