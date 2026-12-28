// 持ち主の加速度に応じた毛の力と、雨・風・環境の乾きやすさ・身震いに応じた濡れ度を更新し、表面の動きと身震いから水滴の放出数を決める。
#include "Component/FurCoatComponent.h"

#include "Component/AnimatorComponent.h"
#include "Component/SkinnedMeshComponent.h"
#include "Container/VariableArray.h"
#include "Engine/Engine.h"
#include "Environment/EnvironmentSystem.h"
#include "Logging/LogMacros.h"
#include "Math/MatrixUtils.h"
#include "Object/World.h"
#include "Particle/ParticleSystem.h"
#include "Particle/VfxEffectSerialization.h"
#include "Particle/VfxSchema.h"
#include "Rendering/CoatDroplets.h"
#include "Rendering/OverheadHeightMapMath.h"
#include "Rendering/RenderResources.h"
#include "Rendering/SkinnedMeshTypes.h"
#include "Rendering/Wind.h"
#include "Resource/SkeletalLimits.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace NorvesLib::Core::Component
{
    namespace
    {
        SkinnedMeshComponent* FindSkin(Entity* owner)
        {
            if (!owner || owner->IsPendingDestroy())
            {
                return nullptr;
            }
            auto* skin = owner->GetComponent<SkinnedMeshComponent>();
            return skin && !skin->IsPendingDestroy() ? skin : nullptr;
        }

        double SanitizeWetness(double wetness)
        {
            return std::isfinite(wetness) ? std::clamp(wetness, 0.0, 1.0) : 0.0;
        }

        float SampleWindSpeed(const Entity* owner, const Rendering::RenderingCoordinator& coordinator,
                              const Rendering::WindParameters& wind)
        {
            if (!wind.bEnabled || !owner || owner->IsPendingDestroy())
            {
                return 0.0f;
            }

            const Math::Vector3 position = owner->EvaluateWorldTransform().position;
            // 風の計算で水平位置から求める格子の番号が整数の範囲を超えないようにする。
            constexpr float maxCoordinate = 1.0e7f;
            if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z) ||
                std::abs(position.x) > maxCoordinate || std::abs(position.z) > maxCoordinate)
            {
                return 0.0f;
            }

            const float time = Rendering::WindClockSeconds(coordinator.GetGameTimeSeconds());
            if (!std::isfinite(time))
            {
                return 0.0f;
            }
            const Math::Vector3 velocity = Rendering::EvaluateWind(wind, position, time);
            const float speed = std::hypot(velocity.x, velocity.z);
            return std::isfinite(speed) ? speed : 0.0f;
        }

        constexpr auto kFurCoatTickGroups = TickGroupBit(ETickGroup::Animation) | TickGroupBit(ETickGroup::PoseFinalize) |
                                            TickGroupBit(ETickGroup::PostPhysics);

        float FixedStepSeconds(const Engine::FixedStepFrameTiming& timing)
        {
            if (!timing.bScheduled || timing.Rate == 0)
            {
                return 0.0f;
            }
            return static_cast<float>(timing.Advance.ExecutedSteps) / static_cast<float>(timing.Rate);
        }
    }

    IMPLEMENT_CLASS(FurCoatComponent, Component)

    struct FurCoatComponent::ShakeSubscription
    {
        struct Event
        {
            uint64_t WindowToken;
            double UpdateFraction;
            bool bBegin;
        };

        FurCoatComponent& Coat;
        const uint64_t AnimatorId;
        Delegate<void, const Animation::AnimEventInfo&> Handler;
        Container::VariableArray<uint64_t> OpenWindows;
        Container::VariableArray<Event> Pending;
        uint64_t TickSerial = 0;
        uint64_t AnimationTickSerial = 0;
        double AnimationUpdateSeconds = 0.0;

        ShakeSubscription(FurCoatComponent& coat, uint64_t animatorId)
            : Coat(coat), AnimatorId(animatorId)
        {
        }

        void Apply(const Event& event)
        {
            if (event.bBegin)
            {
                OpenWindows.push_back(event.WindowToken);
                return;
            }

            // 中断も通常の終了と同じ。購読前に始まった窓の終了は無視する。
            const auto it = std::find(OpenWindows.begin(), OpenWindows.end(), event.WindowToken);
            if (it != OpenWindows.end())
            {
                OpenWindows.erase(it);
            }
        }

        void ApplyPreviousTick(const Entity* owner)
        {
            const auto* world = owner ? owner->GetWorld() : nullptr;
            const uint64_t current = world ? world->GetTickSerial() : 0;
            if (TickSerial != current)
            {
                // 更新を休んだ間や Tick の外で届いた印は、時間を進めずに反映する。
                for (const auto& event : Pending)
                {
                    Apply(event);
                }
                Pending.clear();
                TickSerial = current;
            }
        }

        void Receive(const Animation::AnimEventInfo& event)
        {
            if (event.Name != "Shake"_id || event.Kind == Animation::AnimEventKind::Point ||
                !Coat.IsActive() || Coat.IsPendingDestroy())
            {
                return;
            }
            ApplyPreviousTick(Coat.GetOwner());
            // 今回の更新前に届く中断の時刻は前回のものなので、今回の区間の始めに反映する。
            double fraction = 0.0;
            if (TickSerial != 0 && AnimationTickSerial == TickSerial && event.OffsetSeconds > 0.0)
            {
                fraction = AnimationUpdateSeconds > 0.0 ? std::min(event.OffsetSeconds / AnimationUpdateSeconds, 1.0) : 1.0;
            }
            Pending.push_back({event.WindowToken, fraction, event.Kind == Animation::AnimEventKind::Begin});
        }
    };

    struct FurCoatComponent::DropletState
    {
        struct SelectionKey
        {
            Rendering::SkinnedMeshHandle Mesh;
            Rendering::MaterialHandle Materials[Skeletal::MaximumMaterialSlotCount]{};
            uint64_t Revisions[Skeletal::MaximumMaterialSlotCount]{};
            uint32_t PointCount = 0;

            bool operator==(const SelectionKey&) const = default;
        };

        struct Emitter
        {
            uint32_t Index;
            double LogSize;
            double Lifetime;
            uint32_t Pending = 0;
        };

        SelectionKey Selection;
#if NORVES_ENABLE_LOGGING
        Rendering::SkinnedMeshHandle LastReportedMesh;
#endif
        Container::VariableArray<uint8_t> SlotMasks;
        Container::VariableArray<float> Susceptibility;
        Container::VariableArray<Rendering::CoatDropletSurfacePoint> Points;
        Container::VariableArray<Rendering::CoatDropletPointState> States;
        Container::VariableArray<Rendering::DropletEmitRequest> Requests;
        Math::Vector3 PreviousPosition;
        Math::Vector3 FixedVelocity;
        uint64_t PreviousTick = 0;

        Container::String Path;
        bool bEffectFailed = false;
        Engine::Engine* RegisteredEngine = nullptr;
        Particle::VfxEffectSystem* RegisteredSystem = nullptr;
        Particle::VfxEffectHandle Handle;
        Container::VariableArray<Emitter> Emitters;
        Rendering::CoatDropletLiveLedger Ledger;

        ~DropletState()
        {
            ReleaseInstance();
        }

        void ForgetPositions()
        {
            PreviousTick = 0;
            FixedVelocity = Math::Vector3::Zero;
            States.clear();
        }

        bool SelectPoints(const SkinnedMeshComponent& skin, uint32_t pointCount)
        {
            const auto& asset = skin.GetSkeletalAsset();
            if (!asset || !asset->GetMesh())
            {
                return false;
            }
            const auto& lease = asset->GetMesh()->GetRenderAssetLease();
            if (!lease || !lease->GetHandle().IsValid())
            {
                return false;
            }
            SelectionKey key;
            key.Mesh = lease->GetHandle();
            key.PointCount = pointCount;
            const auto& samples = lease->GetSurfaceSamples();
            if (samples.empty())
            {
#if NORVES_ENABLE_LOGGING
                // 部品ごとに、最後に知らせたメッシュと異なるときだけ知らせる。
                if (LastReportedMesh != key.Mesh)
                {
                    LOG_INFO("COAT_DROPLETS_NO_SAMPLES id=%llu generation=%llu 表面の標本がないため水滴を出しません",
                             key.Mesh.Id, key.Mesh.Generation);
                    LastReportedMesh = key.Mesh;
                }
#endif
                return false;
            }

            const Rendering::MaterialResourceData* materials[Skeletal::MaximumMaterialSlotCount]{};
            const auto& store = Engine::GEngine->GetRenderResources().Materials();
            const uint32_t count = skin.GetMaterialSlotCount();
            if (count > Skeletal::MaximumMaterialSlotCount)
            {
                return false;
            }
            bool bHasFur = false;
            for (uint32_t slot = 0; slot < count; ++slot)
            {
                const auto material = skin.GetMaterial(slot);
                key.Materials[slot] = material;
                materials[slot] = material.IsValid() ? store.GetData(material) : nullptr;
                key.Revisions[slot] = materials[slot] ? materials[slot]->Revision : 0;
                bHasFur = bHasFur || (materials[slot] && materials[slot]->Shading == Rendering::ShadingModel::Fur);
            }
            if (key == Selection)
            {
                return !Points.empty();
            }

            Selection = key;
            ForgetPositions();
            if (!bHasFur || pointCount == 0)
            {
                Points.clear();
                return false;
            }
            const auto& vertices = lease->GetVertices();
            const auto& indices = lease->GetIndices();
            const auto& parts = lease->GetSubMeshes();
            // サブメッシュの索引範囲は LOD0 だけを覆う。共有頂点には各スロットのビットを立てる。
            SlotMasks.assign(vertices.size(), parts.empty() ? 1u : 0u);
            for (const auto& part : parts)
            {
                const size_t end = size_t(part.IndexStart) + part.IndexCount;
                if (end > indices.size() || part.MaterialSlot >= count)
                {
                    continue;
                }
                for (size_t i = part.IndexStart; i < end; ++i)
                {
                    if (indices[i] < SlotMasks.size())
                    {
                        SlotMasks[indices[i]] |= static_cast<uint8_t>(1u << part.MaterialSlot);
                    }
                }
            }

            Susceptibility.assign(samples.size(), 0.0f);
            for (size_t i = 0; i < samples.size(); ++i)
            {
                uint32_t a, b, c;
                Skeletal::UnpackSurfaceSampleVertexIndices(samples[i], a, b, c);
                if (a >= SlotMasks.size() || b >= SlotMasks.size() || c >= SlotMasks.size())
                {
                    continue;
                }
                const unsigned common = SlotMasks[a] & SlotMasks[b] & SlotMasks[c];
                if (!common)
                {
                    continue;
                }
                const auto* data = materials[std::countr_zero(common)];
                if (!data || data->Shading != Rendering::ShadingModel::Fur)
                {
                    continue;
                }
                float wa, wb, wc;
                Skeletal::UnpackSurfaceSampleBarycentrics(samples[i], wa, wb, wc);
                const auto uv = [&](size_t axis)
                {
                    return wa * vertices[a].TexCoord[axis] + wb * vertices[b].TexCoord[axis] + wc * vertices[c].TexCoord[axis];
                };
                Susceptibility[i] = Rendering::EvaluateFurWetSusceptibility(data->Fur, data->FurRegionTexels.get(), uv(0), uv(1));
            }
            Rendering::SelectCoatDropletPoints(samples, vertices, Susceptibility, pointCount, Points);
            return !Points.empty();
        }

        Particle::VfxEffectSystem* GetLiveSystem() const
        {
            if (!RegisteredEngine || RegisteredEngine != Engine::GEngine || !RegisteredSystem ||
                RegisteredSystem != &RegisteredEngine->GetParticleSystem().GetVfxEffects())
            {
                return nullptr;
            }
            return RegisteredSystem->IsLiveInstance(Handle) ? RegisteredSystem : nullptr;
        }

        void ReleaseInstance()
        {
            if (auto* system = GetLiveSystem())
            {
                system->DestroyInstance(Handle);
            }
            RegisteredEngine = nullptr;
            RegisteredSystem = nullptr;
            Handle = {};
            Emitters.clear();
            Ledger.Clear();
        }

        void ReadEmitters(const Particle::VfxEffectAsset& asset)
        {
            const auto executor = Particle::FindVfxParameterIndex(Particle::GetVfxEmitterSchema(), "Executor");
            for (uint32_t i = 0; i < asset.Emitters.size(); ++i)
            {
                const auto& emitter = asset.Emitters[i];
                if (executor < 0 || static_cast<size_t>(executor) >= emitter.Properties.size() ||
                    emitter.Properties[executor].UInt != static_cast<uint32_t>(Particle::VfxExecutor::Gpu))
                {
                    continue;
                }

                // 読み込み時に検証済みの InitSize の幅と InitLifetime の両端を使う。
                float size = 0.0f;
                float lifetime = 0.0f;
                for (const auto& module : emitter.Modules)
                {
                    if (module.Type == Particle::VfxModuleType::InitSize)
                    {
                        size = module.Values[0].Vector.x;
                    }
                    else if (module.Type == Particle::VfxModuleType::InitLifetime)
                    {
                        lifetime = std::max(module.Values[0].Vector.x, module.Values[1].Vector.x);
                    }
                }
                if (size > 0.0f && lifetime > 0.0f)
                {
                    Emitters.push_back({i, std::log(double(size)), lifetime});
                }
            }
        }

        bool CreateInstance(const Math::Vector3& position)
        {
            Particle::VfxEffectAsset asset;
            Container::String error;
            if (Path.empty() || !Particle::LoadVfxEffectFile(Path, asset, error))
            {
                LOG_WARNING("COAT_DROPLETS_LOAD_FAILED path=%s reason=%s 水滴の効果を読み込めません", Path.c_str(), error.c_str());
                return false;
            }
            ReadEmitters(asset);
            if (Emitters.empty())
            {
                LOG_WARNING("COAT_DROPLETS_NO_EMITTER path=%s 大きさと寿命を指定した GPU エミッタがありません", Path.c_str());
                return false;
            }
            Particle::VfxInstanceDesc desc;
            desc.Position = position;
            auto& system = Engine::GEngine->GetParticleSystem().GetVfxEffects();
            Handle = system.CreateInstance(asset, desc, &error);
            if (!system.IsLiveInstance(Handle))
            {
                Emitters.clear();
                LOG_WARNING("COAT_DROPLETS_CREATE_FAILED path=%s reason=%s 水滴の効果を作れません", Path.c_str(), error.c_str());
                return false;
            }
            RegisteredEngine = Engine::GEngine;
            RegisteredSystem = &system;
            return true;
        }

        void UpdateInstance(const Container::String& path, const Entity* owner)
        {
            if (Path != path)
            {
                ReleaseInstance();
                Path = path;
                bEffectFailed = false;
            }
            if (auto* system = GetLiveSystem())
            {
                if (owner && !owner->IsPendingDestroy())
                {
                    system->SetInstancePosition(Handle, owner->GetRenderWorldTransform().position);
                }
                // 積んだ時点ではまだ生まれていない。次の更新で初めて寿命を数え始める。
                const double now = system->GetInstanceTime(Handle);
                Ledger.Expire(now);
                for (auto& emitter : Emitters)
                {
                    Ledger.Add(now + emitter.Lifetime, emitter.Pending);
                    emitter.Pending = 0;
                }
            }
            else if (Handle.IsValid())
            {
                ReleaseInstance();
                ForgetPositions();
            }
        }

        uint32_t LiveCount() const
        {
            uint32_t live = Ledger.GetLiveCount();
            for (const auto& emitter : Emitters)
            {
                live += emitter.Pending;
            }
            return live;
        }

        void Emit(Particle::VfxEffectSystem& system)
        {
            for (const auto& request : Requests)
            {
                // 大きさ 0 の要求も最小のエミッタに対応させる。
                const double logSize = std::log(std::max(double(request.Size), std::numeric_limits<double>::min()));
                auto closest = std::min_element(Emitters.begin(), Emitters.end(), [logSize](const Emitter& a, const Emitter& b)
                {
                    return std::abs(a.LogSize - logSize) < std::abs(b.LogSize - logSize);
                });
                if (system.RaiseGpuBurst(Handle, closest->Index, request.Position, request.Normal, request.Velocity, request.Count))
                {
                    closest->Pending += request.Count;
                }
            }
        }
    };

    FurCoatComponent::FurCoatComponent()
        : Component()
    {
        SetDefaults();
    }

    FurCoatComponent::FurCoatComponent(const FieldInitializer* initializer)
        : Component(initializer)
    {
        SetDefaults();
    }

    FurCoatComponent::FurCoatComponent(const IUnknown* sourceObject)
        : Component(sourceObject)
    {
        SetDefaults();
    }

    FurCoatComponent::~FurCoatComponent()
    {
        UnbindEvents();
    }

    void FurCoatComponent::SetDefaults()
    {
        const Rendering::CoatWetnessParams wetnessDefaults;
        getWetness() = 0.0;
        getDryTimeConstantSeconds() = wetnessDefaults.DryTimeConstantSeconds;
        getWindDryingScale() = wetnessDefaults.WindDryingScale;
        getShakeTimeConstantSeconds() = wetnessDefaults.ShakeTimeConstantSeconds;

        const Rendering::CoatDropletTuning droplets;
        bDropletsEnabled = true;
        DropletEffectPath = "Assets/Vfx/CoatDroplet.vfx.json";
        DropletPointCount = droplets.PointCount;
        DropletMaxPerFrame = droplets.MaxPerFrame;
        DropletMaxLive = droplets.MaxLive;
        DropletGain = droplets.Gain;
        DropletSpeedThreshold = droplets.SpeedThreshold;
        DropletSpeedExponent = droplets.SpeedExponent;
        DropletShakeRate = droplets.ShakeRate;
        DropletNormalSpeedMin = droplets.NormalSpeedMin;
        DropletNormalSpeedMax = droplets.NormalSpeedMax;
        DropletConeAngleDegrees = droplets.ConeAngleDegrees;
        DropletSizeMin = droplets.SizeMin;
        DropletSizeMax = droplets.SizeMax;

        const Rendering::FurCoatDynamicsParams defaults;
        getStiffness() = defaults.Stiffness;
        getGravityScale() = defaults.GravityScale;
        getInertiaScale() = defaults.InertiaScale;
        getFrequencyHz() = defaults.FrequencyHz;
        getDampingRatio() = defaults.DampingRatio;
        getMaxForce() = defaults.MaxForce;
        getGravity() = Math::Vector3(0.0f, -9.81f, 0.0f);
        getTeleportDistance() = 3.0f;
        bMovesPerFrameInPostPhysics = false;
        SetTickGroup(ETickGroup::PostPhysics);
        SetTickGroupMask(kFurCoatTickGroups);
        SetTickPriority(kTickPriority);
        SetTickEnabled(true);
    }

    void FurCoatComponent::SetRainRate(float rainRate)
    {
        if (std::isfinite(rainRate))
        {
            m_ManualRainRate = std::clamp(rainRate, 0.0f, 1.0f);
            m_bRainRateOverridden = true;
        }
    }

    void FurCoatComponent::ClearRainRateOverride()
    {
        m_bRainRateOverridden = false;
    }

    float FurCoatComponent::GetRainRate() const
    {
        if (m_bRainRateOverridden)
        {
            return m_ManualRainRate;
        }
        if (!Engine::GEngine)
        {
            return 0.0f;
        }
        const auto& environment = Engine::GEngine->GetEnvironment();
        return environment.IsEnabled() ? environment.GetState().RainIntensity : 0.0f;
    }

    void FurCoatComponent::SetRainExposure(float rainExposure)
    {
        if (std::isfinite(rainExposure))
        {
            m_WetnessEnvironment.RainExposure = std::clamp(rainExposure, 0.0f, 1.0f);
        }
    }

    float FurCoatComponent::GetRainExposure() const
    {
        return m_WetnessEnvironment.RainExposure;
    }

    float FurCoatComponent::GetOverheadRainExposure() const
    {
        return m_OverheadRainExposure;
    }

    void FurCoatComponent::SetWetness(float wetness)
    {
        if (std::isfinite(wetness))
        {
            Wetness = SanitizeWetness(wetness);
        }
    }

    float FurCoatComponent::GetWetness() const
    {
        return static_cast<float>(SanitizeWetness(Wetness.Get()));
    }

    void FurCoatComponent::SetWetnessFrozen(bool frozen)
    {
        m_bWetnessFrozen = frozen;
    }

    bool FurCoatComponent::IsWetnessFrozen() const
    {
        return m_bWetnessFrozen;
    }

    void FurCoatComponent::Shake(float durationSeconds, double delaySeconds)
    {
        if (!std::isfinite(durationSeconds) || durationSeconds <= 0.0f || !std::isfinite(delaySeconds) || delaySeconds < 0.0)
        {
            return;
        }
        if (delaySeconds > 0.0)
        {
            m_ShakeDelaySeconds = delaySeconds;
            m_ScheduledShakeDurationSeconds = durationSeconds;
            return;
        }
        m_ShakeAtIntervalEndSeconds = std::max(m_ShakeAtIntervalEndSeconds, static_cast<double>(durationSeconds));
    }

    double FurCoatComponent::GetShakeRemainingSeconds() const
    {
        if (m_ShakeSubscription && !m_ShakeSubscription->OpenWindows.empty())
        {
            return std::numeric_limits<double>::infinity();
        }
        return std::max(m_ShakeRemainingSeconds, m_ShakeAtIntervalEndSeconds);
    }

    void FurCoatComponent::BeginPlay()
    {
        // World に入る前に AddComponent で初期化済みでも、参加先の World に Tick を登録する。
        Component::BeginPlay();
        if (m_Droplets)
        {
            m_Droplets->bEffectFailed = false;
        }
        Entity* owner = GetOwner();
        World* world = owner && !owner->IsPendingDestroy() ? owner->GetWorld() : nullptr;
        if (world && !world->FindComponentTick(StaticClass()))
        {
            ComponentTickRegistration tick;
            tick.Name = "FurCoat.Update";
            tick.bPrimaryGroupOnly = false;
            tick.Groups = kFurCoatTickGroups;
            tick.GroupRuns[static_cast<size_t>(ETickGroup::Animation)] = [](Component& component, float)
            {
                auto& coat = static_cast<FurCoatComponent&>(component);
                if (const auto* animator = coat.BindEvents())
                {
                    // 配送中に別の購読者が Animator を止めると更新秒数が消えるため、先に記録する。
                    auto& subscription = *coat.m_ShakeSubscription;
                    subscription.AnimationUpdateSeconds = animator->GetRootMotionFrame().UpdateSeconds;
                    subscription.AnimationTickSerial = coat.GetOwner()->GetWorld()->GetTickSerial();
                }
            };
            tick.GroupRuns[static_cast<size_t>(ETickGroup::PoseFinalize)] = [](Component& component, float)
            {
                static_cast<FurCoatComponent&>(component).CapturePreStepPosition();
            };
            tick.GroupRuns[static_cast<size_t>(ETickGroup::PostPhysics)] = [](Component& component, float dt)
            {
                static_cast<FurCoatComponent&>(component).TickFurCoat(dt);
            };
            world->RegisterComponentTick(StaticClass(), tick);
        }
        BindEvents();
    }

    const AnimatorComponent* FurCoatComponent::BindEvents()
    {
        auto* owner = GetOwner();
        auto* animator = owner && owner->IsActiveInHierarchy() ? owner->GetComponent<AnimatorComponent>() : nullptr;
        if (!bBegunPlay || !IsActive() || IsPendingDestroy() ||
            !animator || !animator->IsActive() || animator->IsPendingDestroy())
        {
            UnbindEvents();
            return nullptr;
        }
        if (m_ShakeSubscription && m_ShakeSubscription->AnimatorId == animator->GetComponentId())
        {
            return animator;
        }

        UnbindEvents();
        m_ShakeSubscription = Container::MakeShared<ShakeSubscription>(*this, animator->GetComponentId());
        // Animator が配送前に複製した関数も、購読を外した後は部品に触れない。
        Container::TWeakPtr<ShakeSubscription> weak = m_ShakeSubscription;
        m_ShakeSubscription->Handler.Bind([weak](const Animation::AnimEventInfo& event)
        {
            if (auto subscription = weak.lock())
            {
                subscription->Receive(event);
            }
        });
        animator->OnEvent.Add(m_ShakeSubscription->Handler);
        return animator;
    }

    void FurCoatComponent::UnbindEvents()
    {
        if (!m_ShakeSubscription)
        {
            return;
        }
        // Animator が先に破棄されることがあるため、持ち主に残っている部品から番号で探す。
        if (auto* owner = GetOwner())
        {
            for (auto* inner : owner->GetInners())
            {
                auto* animator = CastTo<AnimatorComponent>(inner);
                if (animator && animator->GetComponentId() == m_ShakeSubscription->AnimatorId)
                {
                    animator->OnEvent.Remove(m_ShakeSubscription->Handler);
                    break;
                }
            }
        }
        m_ShakeSubscription.reset();
    }

    void FurCoatComponent::CapturePreStepPosition()
    {
        const Entity* owner = GetOwner();
        const World* world = owner && !owner->IsPendingDestroy() ? owner->GetWorld() : nullptr;
        if (world)
        {
            m_PreStepPosition = owner->EvaluateWorldTransform().position;
            m_PreStepTickSerial = world->GetTickSerial();
        }
    }

    bool FurCoatComponent::SampleAcceleration(const Entity& owner, float dt, MotionHistory& next,
                                              Math::Vector3& outAcceleration) const
    {
        const World* world = owner.GetWorld();
        const uint64_t tickSerial = world ? world->GetTickSerial() : 0;
        const Math::Vector3 position = owner.EvaluateWorldTransform().position;
        const float limit = TeleportDistance.Get();
        const bool bPerFrame = bMovesPerFrameInPostPhysics.Get();
        // 記録が途切れたときや測り方が変わったときは、今回の位置から測り直す。
        if (m_Motion.PreviousTickSerial == 0 || m_Motion.PreviousTickSerial + 1 != tickSerial ||
            m_Motion.bMovesPerFrameInPostPhysics != bPerFrame ||
            (!bPerFrame && m_PreStepTickSerial != tickSerial))
        {
            if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z) ||
                !std::isfinite(limit) || limit < 0.0f)
            {
                return false;
            }
            next = {};
            next.bMovesPerFrameInPostPhysics = bPerFrame;
            next.PreviousPosition = position;
            next.PreviousTickSerial = tickSerial;
            outAcceleration = Math::Vector3::Zero;
            return true;
        }

        next = m_Motion;
        next.PreviousPosition = position;
        next.PreviousTickSerial = tickSerial;
        if (bPerFrame)
        {
            next.FixedAcceleration = Math::Vector3::Zero;
            return Rendering::SampleFurCoatAcceleration(position - m_Motion.PreviousPosition, dt, limit,
                                                         next.FrameMotion, outAcceleration);
        }

        // 固定ステップの回数はフレームごとに変わる。等速の移動を加速と誤認しないよう、
        // 毎フレームの移動と固定ステップの移動を分け、それぞれが進んだ時間で速度を求める。
        const auto timing = Engine::GEngine ? Engine::GEngine->GetFixedStepFrameTiming()
                                            : Engine::FixedStepFrameTiming{};
        const float fixedSeconds = FixedStepSeconds(timing);
        Math::Vector3 frameDisplacement = m_PreStepPosition - m_Motion.PreviousPosition;
        Math::Vector3 fixedDisplacement = position - m_PreStepPosition;
        if (fixedSeconds == 0.0f)
        {
            frameDisplacement += fixedDisplacement;
            fixedDisplacement = Math::Vector3::Zero;
        }

        Math::Vector3 frameAcceleration;
        Math::Vector3 fixedAcceleration;
        if (!Rendering::SampleFurCoatAcceleration(frameDisplacement, dt, limit, next.FrameMotion, frameAcceleration) ||
            !Rendering::SampleFurCoatAcceleration(fixedDisplacement, fixedSeconds, limit, next.FixedMotion, fixedAcceleration))
        {
            return false;
        }
        if (timing.InputNanoseconds == 0)
        {
            next.FixedAcceleration = Math::Vector3::Zero;
        }
        else if (fixedSeconds > 0.0f)
        {
            next.FixedAcceleration = fixedAcceleration;
        }
        outAcceleration = frameAcceleration + next.FixedAcceleration;
        return true;
    }

    float FurCoatComponent::EvaluateOverheadRainExposure() const
    {
        const Entity* owner = GetOwner();
        if (!owner || owner->IsPendingDestroy() || !owner->GetWorld() || !Engine::GEngine)
        {
            return 1.0f;
        }

        const Math::Vector3 position = owner->EvaluateWorldTransform().position;
        Container::VariableArray<Rendering::SkyOccluderProxy> occluders;
        Engine::GEngine->GetRenderWorld().CollectRainOccluders(position.x, position.z, occluders);
        return Rendering::ComputeOverheadRainExposure(occluders, position.x, position.y, position.z);
    }

    void FurCoatComponent::UpdateWetness(const Entity* owner, float dt)
    {
        if (m_ShakeSubscription)
        {
            m_ShakeSubscription->ApplyPreviousTick(owner);
        }
        // シーンの読み込みなどで直接書かれた値も、固定や計算の前に整える。
        double wetness = SanitizeWetness(Wetness.Get());
        auto environment = m_WetnessEnvironment;
        environment.RainRate = GetRainRate();
        environment.RainExposure = std::min(environment.RainExposure, m_OverheadRainExposure);
        if (!m_bWetnessFrozen && Engine::GEngine)
        {
            const auto& coordinator = Engine::GEngine->GetRenderWorld().GetRenderingCoordinator();
            const auto& weather = Engine::GEngine->GetEnvironment();
            const auto wind = weather.IsEnabled() ? Rendering::SanitizeWindParameters(weather.Resolve().Wind)
                                                  : coordinator.GetWindParameters();
            environment.WindSpeed = SampleWindSpeed(owner, coordinator, wind);
            if (weather.IsEnabled())
            {
                // 気温や湿度の値がないため、地表が乾く時間の既定値と現在値の比を乾きやすさとする。
                environment.DryFactor = Environment::EnvironmentState{}.DryTimeConstantSeconds /
                                        weather.GetState().DryTimeConstantSeconds;
            }
        }

        const Rendering::CoatWetnessParams params
        {
            .DryTimeConstantSeconds = DryTimeConstantSeconds.Get(),
            .WindDryingScale = WindDryingScale.Get(),
            .ShakeTimeConstantSeconds = ShakeTimeConstantSeconds.Get()
        };
        bool bValid = true;
        m_FrameShakeSeconds = 0.0;
        const auto advance = [&](double seconds)
        {
            const bool bWindowOpen = m_ShakeSubscription && !m_ShakeSubscription->OpenWindows.empty();
            if (!m_bWetnessFrozen)
            {
                const double remaining = bWindowOpen ? std::numeric_limits<double>::infinity() : m_ShakeRemainingSeconds;
                Rendering::CoatWetnessState state{wetness, remaining};
                if (!Rendering::AdvanceCoatWetness(state, seconds, environment, params))
                {
                    bValid = false;
                }
                wetness = state.Wetness;
            }
            // 窓が開いている間も、Shake() で指定した時間は経過する。
            if (std::isfinite(seconds) && seconds > 0.0)
            {
                m_FrameShakeSeconds += bWindowOpen ? seconds : std::min(seconds, m_ShakeRemainingSeconds);
                m_ShakeRemainingSeconds = std::max(0.0, m_ShakeRemainingSeconds - seconds);
            }
        };

        const double end = std::isfinite(dt) && dt > 0.0f ? dt : 0.0;
        // dt の丸めで、区間の終わりに指定した予約が次の Tick にずれるのを防ぐ。
        if (end > 0.0 && m_ShakeDelaySeconds > end && m_ShakeDelaySeconds <= std::numeric_limits<float>::max() &&
            static_cast<float>(m_ShakeDelaySeconds) == dt)
        {
            m_ShakeDelaySeconds = end;
        }

        double elapsed = 0.0;
        const auto advanceTo = [&](double offset)
        {
            if (m_ShakeDelaySeconds > 0.0 && m_ShakeDelaySeconds <= offset && std::isfinite(offset))
            {
                advance(m_ShakeDelaySeconds - elapsed);
                elapsed = m_ShakeDelaySeconds;
                m_ShakeRemainingSeconds = std::max(m_ShakeRemainingSeconds, m_ScheduledShakeDurationSeconds);
                m_ShakeDelaySeconds = 0.0;
                m_ScheduledShakeDurationSeconds = 0.0;
            }
            advance(offset - elapsed);
            elapsed = offset;
        };

        if (m_ShakeSubscription)
        {
            auto& subscription = *m_ShakeSubscription;
            for (const auto& event : subscription.Pending)
            {
                advanceTo(std::clamp(event.UpdateFraction * end, elapsed, end));
                subscription.Apply(event);
            }
            subscription.Pending.clear();
        }
        advanceTo(dt);
        m_ShakeRemainingSeconds = std::max(m_ShakeRemainingSeconds, m_ShakeAtIntervalEndSeconds);
        m_ShakeAtIntervalEndSeconds = 0.0;
        if (m_ShakeDelaySeconds > 0.0)
        {
            m_ShakeDelaySeconds -= end;
        }
        Wetness = wetness;
        if (!bValid)
        {
            if (!m_bWarnedInvalidWetnessInput)
            {
                LOG_WARNING("COAT_WETNESS_INVALID_INPUT 毛の濡れ度の計算に無効な値があるため、現在の濡れ度を保ちます");
                m_bWarnedInvalidWetnessInput = true;
            }
            return;
        }
        m_bWarnedInvalidWetnessInput = false;
    }

    void FurCoatComponent::TickFurCoat(float dt)
    {
        m_OverheadRainExposure = EvaluateOverheadRainExposure();

        // スキンの有無や毛の力の計算に関係なく濡れ度と身震いの時間を更新する。
        Entity* owner = GetOwner();
        UpdateWetness(owner, dt);
        // 配送中に Animator が外れても、受け取った窓を反映してから購読を外す。
        BindEvents();
        auto* skin = FindSkin(owner);
        if (skin)
        {
            skin->SetFurWetness(GetWetness());
            UpdateFurForce(*owner, *skin, dt);
        }
        UpdateDroplets(owner, skin, dt);
    }

    void FurCoatComponent::UpdateFurForce(const Entity& owner, SkinnedMeshComponent& skin, float dt)
    {
        const Rendering::FurCoatDynamicsParams params
        {
            .Stiffness = Stiffness.Get(),
            .GravityScale = GravityScale.Get(),
            .InertiaScale = InertiaScale.Get(),
            .FrequencyHz = FrequencyHz.Get(),
            .DampingRatio = DampingRatio.Get(),
            .MaxForce = MaxForce.Get()
        };
        MotionHistory nextMotion;
        auto nextDynamics = m_Dynamics;
        Math::Vector3 acceleration;
        Math::Vector3 force;
        if (!SampleAcceleration(owner, dt, nextMotion, acceleration) ||
            !Rendering::StepFurCoatDynamics(params, acceleration, dt, nextDynamics) ||
            !Rendering::ComputeFurCoatForce(params, Gravity.Get(), nextDynamics, force))
        {
            if (!m_bWarnedInvalidInput)
            {
                LOG_WARNING("FUR_COAT_INVALID_INPUT 毛の設定または運動の値が無効なため、毛の力を 0 にします");
                m_bWarnedInvalidInput = true;
            }
            skin.SetFurForce(Math::Vector3::Zero);
            return;
        }
        m_Motion = nextMotion;
        m_Dynamics = nextDynamics;
        m_bWarnedInvalidInput = false;
        skin.SetFurForce(force);
    }

    void FurCoatComponent::UpdateDroplets(Entity* owner, const SkinnedMeshComponent* skin, float dt)
    {
        const float wetness = GetWetness();
        const auto* world = owner && !owner->IsPendingDestroy() ? owner->GetWorld() : nullptr;
        const bool bCanSample = wetness > 0.0f && bDropletsEnabled.Get() && IsActive() && !IsPendingDestroy() &&
                                world && owner->IsActiveInHierarchy() && skin && skin->IsActive() && Engine::GEngine &&
                                std::isfinite(dt) && dt >= 0.0f;
        if (!m_Droplets)
        {
            if (!bCanSample || dt == 0.0f)
            {
                return;
            }
            m_Droplets = Container::MakeUnique<DropletState>();
        }
        auto& state = *m_Droplets;
        state.UpdateInstance(DropletEffectPath.Get(), owner);
        if (!bCanSample)
        {
            state.ForgetPositions();
            return;
        }

        const uint64_t tick = world->GetTickSerial();
        if (dt == 0.0f)
        {
            // 時間の進まない Tick は位置を変えず、記録が連続している場合だけ番号を進める。
            if (state.PreviousTick != 0 && state.PreviousTick + 1 == tick)
            {
                state.PreviousTick = tick;
            }
            return;
        }

        Container::Span<const Math::Matrix4x4> palette;
        if (!state.SelectPoints(*skin, DropletPointCount.Get()) || state.bEffectFailed || !skin->TryGetBonePalette(palette))
        {
            state.ForgetPositions();
            return;
        }
        if (!state.Handle.IsValid() && !state.CreateInstance(owner->GetRenderWorldTransform().position))
        {
            state.bEffectFailed = true;
            state.ForgetPositions();
            return;
        }

        const auto transform = owner->EvaluateWorldTransform();
        const auto matrix = Math::MatrixUtils::CreateWorldRowVector(transform.position, transform.rotation, transform.scale);
        const bool bContinuous = state.PreviousTick != 0 && state.PreviousTick + 1 == tick &&
                                 (transform.position - state.PreviousPosition).Length() <= TeleportDistance.Get();
        if (!Rendering::EvaluateCoatDropletPoints(state.Points, palette, matrix, dt, bContinuous, state.States))
        {
            state.ForgetPositions();
            return;
        }
        state.PreviousTick = tick;
        state.PreviousPosition = transform.position;

        // 毛の力を更新できないときも、固定ステップで進んだ分だけを同じ測り方で補正する。
        const auto& timing = Engine::GEngine->GetFixedStepFrameTiming();
        if (!bContinuous || bMovesPerFrameInPostPhysics.Get() || m_PreStepTickSerial != tick)
        {
            state.FixedVelocity = Math::Vector3::Zero;
        }
        else if (timing.bScheduled && timing.Advance.Status == Engine::EFixedStepAdvanceStatus::Advanced &&
                 timing.InputNanoseconds > 0 && timing.Rate != 0)
        {
            const float fixedSeconds = FixedStepSeconds(timing);
            Math::Vector3 correction = state.FixedVelocity;
            if (fixedSeconds > 0.0f)
            {
                const auto displacement = transform.position - m_PreStepPosition;
                state.FixedVelocity = displacement / fixedSeconds;
                correction = state.FixedVelocity - displacement / dt;
            }
            for (auto& point : state.States)
            {
                point.Velocity += correction;
            }
        }

        const Rendering::CoatDropletTuning tuning
        {
            .PointCount = DropletPointCount.Get(),
            .MaxPerFrame = DropletMaxPerFrame.Get(),
            .MaxLive = DropletMaxLive.Get(),
            .Gain = DropletGain.Get(),
            .SpeedThreshold = DropletSpeedThreshold.Get(),
            .SpeedExponent = DropletSpeedExponent.Get(),
            .ShakeRate = DropletShakeRate.Get(),
            .NormalSpeedMin = DropletNormalSpeedMin.Get(),
            .NormalSpeedMax = DropletNormalSpeedMax.Get(),
            .ConeAngleDegrees = DropletConeAngleDegrees.Get(),
            .SizeMin = DropletSizeMin.Get(),
            .SizeMax = DropletSizeMax.Get()
        };
        const Rendering::CoatDropletPlanInput input
        {
            .States = state.States,
            .Points = state.Points,
            .Wetness = wetness,
            .DeltaSeconds = dt,
            .ShakeSeconds = m_FrameShakeSeconds,
            .LiveCount = state.LiveCount(),
            .ComponentId = GetComponentId(),
            .Frame = tick
        };
        Rendering::CoatDropletPlanner::Plan(tuning, input, state.Requests);
        if (auto* system = state.GetLiveSystem())
        {
            state.Emit(*system);
        }
    }

    void FurCoatComponent::ResetFurCoat()
    {
        UnbindEvents();
        if (m_Droplets)
        {
            m_Droplets->ForgetPositions();
        }
        m_ShakeRemainingSeconds = 0.0;
        m_ShakeAtIntervalEndSeconds = 0.0;
        m_ShakeDelaySeconds = 0.0;
        m_ScheduledShakeDurationSeconds = 0.0;
        m_bWarnedInvalidWetnessInput = false;
        m_Motion = {};
        m_Dynamics = {};
        m_PreStepPosition = Math::Vector3::Zero;
        m_PreStepTickSerial = 0;
        m_bWarnedInvalidInput = false;
        if (auto* skin = FindSkin(GetOwner()))
        {
            skin->SetFurForce(Math::Vector3::Zero);
            skin->SetFurWetness(-1.0f);
        }
    }

    void FurCoatComponent::OnEcsRowDetaching()
    {
        m_Droplets.reset();
        ResetFurCoat();
        m_WetnessEnvironment.RainExposure = 1.0f;
        m_OverheadRainExposure = 1.0f;
        Component::OnEcsRowDetaching();
    }

    void FurCoatComponent::OnRemovingFromOwnerOutsideWorld()
    {
        m_Droplets.reset();
        ResetFurCoat();
        m_WetnessEnvironment.RainExposure = 1.0f;
        m_OverheadRainExposure = 1.0f;
        Component::OnRemovingFromOwnerOutsideWorld();
    }

    void FurCoatComponent::OnDisabled()
    {
        Component::OnDisabled();
        ResetFurCoat();
    }

    void FurCoatComponent::OnOwnerDeactivated()
    {
        Component::OnOwnerDeactivated();
        ResetFurCoat();
    }

    void FurCoatComponent::EndPlay()
    {
        m_Droplets.reset();
        ResetFurCoat();
        m_WetnessEnvironment.RainExposure = 1.0f;
        m_OverheadRainExposure = 1.0f;
        Component::EndPlay();
    }
}
