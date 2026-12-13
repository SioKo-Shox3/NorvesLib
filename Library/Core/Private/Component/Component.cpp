#include "Component/Component.h"
#include "Object/Entity.h"
#include "Object/World.h"
#include "Logging/LogMacros.h"

namespace NorvesLib::Core::Component
{
    IMPLEMENT_CLASS(Component, Object)

    // 静的カウンター初期化
    uint64_t Component::s_NextComponentId = 1;

    Component::Component()
        : Object()
    {
        ComponentId = s_NextComponentId++;
        InitializeEnabledProperty();
        getbTickEnabled().Set(true);
    }

    Component::Component(const FieldInitializer *initializer)
        : Object(initializer)
    {
        ComponentId = s_NextComponentId++;
        InitializeEnabledProperty();
        getbTickEnabled().Set(true);
    }

    Component::Component(const IUnknown *sourceObject)
        : Object(sourceObject)
    {
        ComponentId = s_NextComponentId++;
        InitializeEnabledProperty();
        getbTickEnabled().Set(true);
    }

    void Component::InitializeEnabledProperty()
    {
        // 最初の Component の構築時に、登録済みのプロパティへ観測を一度だけ付ける。
        static const auto* property = []
        {
            s_PropertyPtr_bEnabled->SetChangeObserver(&Component::OnEnabledChanged);
            return s_PropertyPtr_bEnabled;
        }();

        property->Write(this, true);
    }

    void Component::OnEnabledChanged(IUnknown* instance, const bool& previous, const bool& current)
    {
        if (previous && !current)
        {
            static_cast<Component*>(instance)->OnDisabled();
        }
    }

    Component::~Component()
    {
    }

    void Component::Initialize()
    {
        Object::Initialize();
    }

    void Component::Finalize()
    {
        if (bBegunPlay)
        {
            EndPlay();
        }

        Object::Finalize();
    }

    void Component::BeginPlay()
    {
        if (bBegunPlay)
        {
            return;
        }

        bBegunPlay = true;
    }

    void Component::EndPlay()
    {
        if (!bBegunPlay)
        {
            return;
        }

        bBegunPlay = false;
    }

    // ========================================
    // オーナー管理（Outer経由）
    // ========================================

    Entity *Component::GetOwner()
    {
        return CastTo<Entity>(GetOuter());
    }

    const Entity *Component::GetOwner() const
    {
        return CastTo<Entity>(GetOuter());
    }

    uint64_t Component::GetOwnerId() const
    {
        const auto *owner = GetOwner();
        return owner ? owner->GetObjectId() : 0;
    }

    Ecs::EcsRowRef Component::GetEcsRow() const
    {
        const Entity *owner = GetOwner();
        World *world = owner ? owner->GetWorld() : nullptr;
        if (!world || m_EcsEntity.IsNull())
        {
            return {};
        }
        return Ecs::EcsRowRef{&world->GetEcsWorld(), m_EcsEntity};
    }

    void Component::SetTickWhenPaused(bool bEnabled)
    {
        if (m_bTickWhenPaused == bEnabled)
        {
            return;
        }
        m_bTickWhenPaused = bEnabled;
        if (m_PausedTickWorld)
        {
            m_PausedTickWorld->RefreshPausedTickTarget(*this);
        }
    }

    TickGroupConfiguration Component::LoadTickConfiguration() const
    {
        Ecs::EcsTickConfig column{};
        if (!Ecs::EcsReadColumnPart(GetEcsRow(), Ecs::EcsColumnInfoOf<Ecs::EcsTickConfig>().Type, 0,
                                    static_cast<uint32_t>(sizeof(column)), &column))
        {
            return m_TickConfiguration;
        }
        // 列の値は検証済みの設定から写したものなので、群 → 優先度 → mask の順に戻せる
        TickGroupConfiguration configuration;
        configuration.SetGroup(static_cast<ETickGroup>(column.Group));
        configuration.SetPriority(column.Priority);
        configuration.SetMask(column.Mask);
        return configuration;
    }

    void Component::StoreTickConfiguration(const TickGroupConfiguration &configuration)
    {
        // World の木にいる間は、順序付きの系の呼び先（群・優先度・mask で決まる）を次の収集で付け直させる
        if (Entity *owner = GetOwner())
        {
            if (World *world = owner->GetWorld())
            {
                world->NoteComponentTickConfigurationChanged();
            }
        }
        const Ecs::EcsRowRef row = GetEcsRow();
        const TypeId type = Ecs::EcsColumnInfoOf<Ecs::EcsTickConfig>().Type;
        if (Ecs::EcsRowHasColumn(row, type))
        {
            Ecs::EcsTickConfig column{};
            column.Group = static_cast<uint8_t>(configuration.GetGroup());
            column.Priority = configuration.GetPriority();
            column.Mask = configuration.GetMask();
            Ecs::EcsWriteColumnPart(row, type, 0, static_cast<uint32_t>(sizeof(column)), &column);
            return;
        }
        m_TickConfiguration = configuration;
    }

    void Component::NotifyRenderStateDirty()
    {
        if (m_RenderLogWorld != nullptr)
        {
            m_RenderLogWorld->NoteComponentRenderDirty(m_EcsEntity);
        }
    }

    void Component::Enable()
    {
        if (getbEnabled().Get())
        {
            return;
        }

        getbEnabled().Set(true);
        MarkRenderStateDirty();
    }

    void Component::Disable()
    {
        if (!getbEnabled().Get())
        {
            return;
        }

        getbEnabled().Set(false);
        MarkRenderStateDirty();
    }

} // namespace NorvesLib::Core::Component
