// 固定ステップで嗅ぐ入力を扱い、匂いの痕跡に音と視線を結び付ける。
#include "Gameplay/Scent/ScentSniffComponent.h"

#include "AI/IAIModule.h"
#include "Audio/IAudioModule.h"
#include "Audio/ISoundSystem.h"
#include "Component/AnimatorComponent.h"
#include "Ecs/EcsTypes.h"
#include "Engine/Engine.h"
#include "Game/Input/GameInputActions.h"
#include "Gameplay/Scent/ScentWorldTerrainSource.h"
#include "Input/InputMapper.h"
#include "Object/Entity.h"
#include "Object/World.h"
#include <cmath>

namespace Game::Gameplay::Scent
{
    namespace Core = NorvesLib::Core;
    namespace Math = NorvesLib::Math;
    namespace Audio = NorvesLib::Modules::Audio;

    IMPLEMENT_CLASS(ScentSniffComponent, Core::Component::Component)

    namespace
    {
        // 操作感を調整するための仮値。探索距離と経路幅の単位はメートル。
        constexpr double FixedStep = 1.0 / 60.0;
        constexpr int MaxStepsPerFrame = 8;
        constexpr float MaxLateral = 20.0f;
        constexpr float NavTrailWidth = 1.0f;
        constexpr int32_t NosePriority = 10;
        constexpr double MaintenanceInterval = 0.5;

        void PlaySniffSound(const Core::Entity* owner, Audio::SoundId id)
        {
            auto* audio = Audio::FindAudioModule(Core::Module::GetModuleRegistry());
            if (!owner || !audio)
                return;
            Audio::SoundPlayParams params;
            params.Spatialization = Audio::AudioSpatialization::World3D;
            Audio::SoundInstanceHandle handle;
            (void)audio->GetSoundSystem().PlayAt(id, owner->GetWorldTransform().position, params, handle);
        }

        void MaintainTrails(Core::World& world, AI::ScentTrailService& trails)
        {
            // 削除によって後続の添字が詰まるので末尾から調べる。
            for (uint32_t i = trails.GetTrailCount(); i > 0; --i)
            {
                const auto* trail = trails.GetTrailAt(i - 1);
                if (!trail || !trail->SourceObjectId)
                    continue;
                const auto* source = world.FindEntityByObjectId(trail->SourceObjectId);
                if (!source || source->IsPendingDestroy())
                    trails.RemoveTrail(trail->Id);
            }
            if (trails.HasUnsnappedTrails() && Core::Engine::GEngine)
            {
                ScentWorldTerrainSource terrain(Core::Engine::GEngine->GetTerrainSystem());
                trails.ResnapUnsnapped(terrain);
            }
        }
    }

    ScentSniffComponent::ScentSniffComponent()
    {
        m_State.OnSniffStarted.Add(this, &ScentSniffComponent::OnSniffStarted);
        m_State.OnSniffEnded.Add(this, &ScentSniffComponent::OnSniffEnded);
    }

    void ScentSniffComponent::Initialize()
    {
        Super::Initialize();
        SetTickGroup(Core::Component::ETickGroup::Input);
    }

    void ScentSniffComponent::RegisterTick(Core::World& world)
    {
        using namespace Core::Component;
        ComponentTickRegistration registration;
        registration.Name = "Scent.Sniff";
        registration.bPrimaryGroupOnly = false;
        registration.Groups = TickGroupBit(ETickGroup::Input);
        registration.TimeChannel = Core::Engine::TimeChannel::World;
        registration.Run = [](Component& component, float dt)
        { static_cast<ScentSniffComponent&>(component).TickInputGroup(dt); };
        registration.Reads.push_back(Core::Ecs::EcsColumnInfoOf<Core::Ecs::EcsWorldTransform>().Type);
        world.RegisterComponentTick(StaticClass(), registration);
    }

    void ScentSniffComponent::BindInput(Core::Input::InputMapper* mapper)
    {
        if (m_Input == mapper)
            return;
        if (m_Input)
            m_Input->SetFixedButtonEventCapture(InputActions::Sniff, false);
        m_Input = mapper;
        if (m_Input && IsEnabled())
            m_Input->SetFixedButtonEventCapture(InputActions::Sniff, true);
    }

    void ScentSniffComponent::SetNoseSource(Core::Entity* pose)
    {
        SetNoseTarget(nullptr);
        m_NoseSourceId = pose ? pose->GetObjectId() : 0;
    }

    void ScentSniffComponent::SetNavDestination(const Math::Vector3& goal, const Core::Container::String& destinationKey)
    {
        ClearNavDestination();
        m_Goal = goal;
        m_DestinationKey = destinationKey;
        m_HasDestination = true;
    }

    void ScentSniffComponent::ClearNavDestination()
    {
        ResetNavRequest();
        m_DestinationKey.clear();
        m_HasDestination = false;
    }

    bool ScentSniffComponent::RequestSniff()
    {
        return m_State.RequestStart();
    }

    void ScentSniffComponent::OnSniffStarted()
    {
        auto* owner = GetOwner();
        PlaySniffSound(owner, Core::Identity("Foley.SniffStart"));
        m_LastQuery = {};
        if (!owner || !m_HasDestination)
            return;
        if (auto* ai = AI::FindAIModule(Core::Module::GetModuleRegistry()))
        {
            auto& nav = ai->GetNavigation();
            if (const auto* profile = nav.FindProfile("Medium"))
                m_NavRequest.Begin(nav, owner->GetWorldTransform().position, m_Goal, *profile);
        }
    }

    void ScentSniffComponent::OnSniffEnded()
    {
        ClearScentDisplay();
        PlaySniffSound(GetOwner(), Core::Identity("Foley.SniffEnd"));
        SetNoseTarget(nullptr);
    }

    void ScentSniffComponent::TickInputGroup(float dt)
    {
        AdvanceSniff(dt);
        if (!m_State.IsSniffing() || !m_LastQuery.bValid)
        {
            ClearScentDisplay();
            return;
        }
        if (auto* ai = AI::FindAIModule(Core::Module::GetModuleRegistry()))
        {
            ai->SubmitScentDisplay(GetComponentId(),
                                   {m_LastQuery.TrailId, m_LastQuery.S, GetDisplayIntensity(), m_LastQuery.Strength});
            m_HasSubmittedDisplay = true;
        }
    }

    void ScentSniffComponent::ClearScentDisplay()
    {
        if (!m_HasSubmittedDisplay)
            return;
        if (auto* ai = AI::FindAIModule(Core::Module::GetModuleRegistry()))
            ai->ClearScentDisplay(GetComponentId());
        m_HasSubmittedDisplay = false;
    }

    void ScentSniffComponent::AdvanceSniff(float dt)
    {
        auto* owner = GetOwner();
        if (!owner || !std::isfinite(dt) || dt <= 0.0f)
            return;

        m_MaintenanceElapsed += dt;
        if (m_MaintenanceElapsed >= MaintenanceInterval)
        {
            m_MaintenanceElapsed = std::fmod(m_MaintenanceElapsed, MaintenanceInterval);
            auto* world = owner->GetWorld();
            auto* ai = AI::FindAIModule(Core::Module::GetModuleRegistry());
            if (world && ai)
                MaintainTrails(*world, ai->GetScentTrails());
        }

        m_FixedRemainder += dt;
        if (m_FixedRemainder < FixedStep)
            return;
        if (m_Input)
        {
            const bool gameplay = m_Input->GetActiveContext() == InputActions::GameplayContext;
            Core::Input::InputButtonEvent event;
            while (m_Input->ConsumeFixedButtonEvent(InputActions::Sniff, event))
                if (gameplay && event.Type == Core::Input::EInputButtonEventType::Pressed)
                    RequestSniff();
        }
        for (int i = 0; i < MaxStepsPerFrame && m_FixedRemainder >= FixedStep; ++i)
        {
            m_FixedRemainder -= FixedStep;
            m_State.AdvanceFixed(static_cast<float>(FixedStep));
            if (m_State.IsSniffing())
                QueryTrail();
        }
        // 長いフレームで上限を超えた整数歩は捨て、表示補間に使う端数を残す。
        if (m_FixedRemainder >= FixedStep)
            m_FixedRemainder = std::fmod(m_FixedRemainder, FixedStep);
    }

    float ScentSniffComponent::GetDisplayIntensity() const
    {
        return m_State.GetDisplayIntensity(static_cast<float>(m_FixedRemainder / FixedStep));
    }

    void ScentSniffComponent::QueryTrail()
    {
        auto* ai = AI::FindAIModule(Core::Module::GetModuleRegistry());
        if (!ai)
        {
            m_LastQuery = {};
            SetNoseTarget(nullptr);
            return;
        }
        auto& trails = ai->GetScentTrails();
        if (m_NavRequest.IsPending())
        {
            auto& nav = ai->GetNavigation();
            if (Core::Engine::GEngine)
            {
                ScentWorldTerrainSource terrain(Core::Engine::GEngine->GetTerrainSystem());
                m_NavRequest.Poll(nav, trails, &terrain, m_DestinationKey, NavTrailWidth);
            }
            else
                m_NavRequest.Poll(nav, trails, nullptr, m_DestinationKey, NavTrailWidth);
        }
        const auto position = GetOwner()->GetWorldTransform().position;
        if (m_LastQuery.bValid)
            m_LastQuery = trails.Query(m_LastQuery.TrailId, position, m_LastQuery.S, MaxLateral);
        if (!m_LastQuery.bValid)
            m_LastQuery = trails.QueryNearestAny(position, MaxLateral);
        SetNoseTarget(m_LastQuery.bValid ? &m_LastQuery.NearestPoint : nullptr);
    }

    void ScentSniffComponent::SetNoseTarget(const Math::Vector3* position)
    {
        auto* owner = GetOwner();
        auto* world = owner ? owner->GetWorld() : nullptr;
        auto* pose = world && m_NoseSourceId ? world->FindEntityByObjectId(m_NoseSourceId) : nullptr;
        if (!pose || pose->IsPendingDestroy())
            return;
        auto* animator = pose->GetComponent<Core::Component::AnimatorComponent>();
        if (!animator || animator->IsPendingDestroy())
            return;
        if (position)
            animator->SetLookTarget(NosePriority, Core::Component::AnimatorLookTarget::AtWorldPosition(*position));
        else
            animator->ClearLookTarget(NosePriority);
    }

    void ScentSniffComponent::ResetNavRequest()
    {
        auto* ai = AI::FindAIModule(Core::Module::GetModuleRegistry());
        m_NavRequest.Reset(ai ? &ai->GetNavigation() : nullptr, ai ? &ai->GetScentTrails() : nullptr);
    }

    void ScentSniffComponent::ResetSniff()
    {
        ClearScentDisplay();
        m_State.Reset();
        SetNoseTarget(nullptr);
        ResetNavRequest();
        m_LastQuery = {};
        m_FixedRemainder = 0.0;
        m_MaintenanceElapsed = 0.0;
    }

    void ScentSniffComponent::Enable()
    {
        Super::Enable();
        if (m_Input && IsEnabled())
            m_Input->SetFixedButtonEventCapture(InputActions::Sniff, true);
    }

    void ScentSniffComponent::Disable()
    {
        if (m_Input)
            m_Input->SetFixedButtonEventCapture(InputActions::Sniff, false);
        ResetSniff();
        Super::Disable();
    }

    void ScentSniffComponent::EndPlay()
    {
        BindInput(nullptr);
        ResetSniff();
        Super::EndPlay();
    }

    void ScentSniffComponent::OnEcsRowDetaching()
    {
        // 所有者から外れると鼻の Entity を引けなくなるため、その前に視線を外す。
        SetNoseTarget(nullptr);
    }

    void ScentSniffComponent::Finalize()
    {
        BindInput(nullptr);
        ResetSniff();
        Super::Finalize();
    }
}
