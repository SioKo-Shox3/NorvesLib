// コライダーの衝突通知を受け、力積に応じた音を接触点で再生する。
#include "ImpactSoundBinding.h"

#include "Delegate/Delegate.h"
#include "Object/Entity.h"
#include "Physics/ColliderComponent.h"

#include <utility>

namespace Game::Gameplay::Audio
{
    struct ImpactSoundBinding::HitSubscription
    {
        ImpactSoundBinding* Owner = nullptr;
    };

    ImpactSoundBinding::~ImpactSoundBinding()
    {
        Unbind();
    }

    bool ImpactSoundBinding::Configure(const ImpactSoundBindingSettings& settings)
    {
        if (!m_Map.Configure(settings.Map))
        {
            return false;
        }

        m_Spatial = settings.Spatial;
        m_OwnerKey = settings.OwnerKey;
        return true;
    }

    PhysicsModule::EPhysicsResult ImpactSoundBinding::Bind(PhysicsModule::ColliderComponent& collider,
                                                           AudioModule::ISoundSystem& soundSystem)
    {
        Unbind();

        auto subscription = NorvesLib::Core::Container::MakeShared<HitSubscription>();
        subscription->Owner = this;
        PhysicsModule::PhysicsCallbackHandle handle;
        const auto result = collider.AddOnHit(
            [subscription](const PhysicsModule::PhysicsContactEvent& event)
            {
                if (subscription->Owner)
                {
                    subscription->Owner->OnHit(event);
                }
            },
            handle);
        if (result != PhysicsModule::EPhysicsResult::Success)
        {
            subscription->Owner = nullptr;
            return result;
        }

        m_Subscription = std::move(subscription);
        m_Collider = &collider;
        m_SoundSystem = &soundSystem;
        m_HitHandle = handle;
        return result;
    }

    void ImpactSoundBinding::Unbind()
    {
        if (IsBound())
        {
            m_Subscription->Owner = nullptr;
            m_Subscription.reset();
            m_Collider->RemoveOnHit(m_HitHandle);
            m_Collider = nullptr;
            m_SoundSystem = nullptr;
            m_HitHandle = {};
        }
    }

    AudioModule::AudioResult ImpactSoundBinding::HandleHit(const PhysicsModule::PhysicsContactEvent& event)
    {
        ++m_Diagnostics.HitCount;
        if (!IsBound())
        {
            return AudioModule::AudioResult::InvalidState;
        }

        const auto impact = m_Map.Evaluate(event.NormalImpulse);
        if (!impact.bAudible)
        {
            ++m_Diagnostics.SilentCount;
            return AudioModule::AudioResult::Rejected;
        }

        AudioModule::SoundPlayParams params;
        params.Volume = impact.Volume;
        params.OwnerKey = m_OwnerKey;
        if (const auto* owner = m_Collider->GetOwner())
        {
            params.SourceEntity = owner->GetEntityHandle();
        }
        params.Spatialization = AudioModule::AudioSpatialization::World3D;
        params.Spatial = m_Spatial;

        AudioModule::SoundInstanceHandle handle;
        const auto result = m_SoundSystem->PlayAt(impact.Sound, event.Contact.Point, params, handle);
        if (result == AudioModule::AudioResult::Success)
        {
            ++m_Diagnostics.PlayedCount;
        }
        else
        {
            ++m_Diagnostics.PlayFailedCount;
        }
        return result;
    }

    void ImpactSoundBinding::OnHit(const PhysicsModule::PhysicsContactEvent& event)
    {
        (void)HandleHit(event);
    }

    const ImpactSoundBindingDiagnostics& ImpactSoundBinding::GetDiagnostics() const
    {
        return m_Diagnostics;
    }

    const AudioModule::ImpactSoundMap& ImpactSoundBinding::GetMap() const
    {
        return m_Map;
    }

    bool ImpactSoundBinding::IsBound() const
    {
        return m_Collider != nullptr;
    }
}
