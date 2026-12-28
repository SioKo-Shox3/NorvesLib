// 持ち主の加速度に応じた毛の力と、雨・風・環境の乾きやすさ・身震いに応じた濡れ度を更新し、表面の動きと身震いから水滴の放出数を決める。
#include "Component/FurCoatComponent.h"

#include "Component/AnimatorComponent.h"
#include "Component/SkinnedMeshComponent.h"
#include "Container/VariableArray.h"
#include "Engine/Engine.h"
#include "Engine/NorvesEngine.h"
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

        struct SampleKey
        {
            uint64_t Triangle;
            size_t Index;
            bool bMatched = false;
        };

        struct Emitter
        {
            uint32_t Index;
            double LogSize;
            double Lifetime;
            uint32_t Capacity;
            Rendering::CoatDropletLiveLedger Ledger;
            uint32_t Pending = 0;

            uint32_t LiveCount() const
            {
                return Ledger.GetLiveCount() + Pending;
            }
        };

        SelectionKey Selection;
#if NORVES_ENABLE_LOGGING
        Rendering::SkinnedMeshHandle LastReportedMesh;
#endif
        Container::VariableArray<SampleKey> SampleKeys;
        Container::VariableArray<float> Susceptibility;
        Container::VariableArray<Rendering::CoatDropletSurfacePoint> Points;
        Container::VariableArray<Rendering::CoatDropletPointState> States;
        Container::VariableArray<Rendering::DropletEmitRequest> Requests;
        Math::Vector3 PreviousPosition;
        uint64_t PreviousTick = 0;

        Container::String Path;
        uint32_t RequestedMaxLive = 0;
        uint32_t MaxLive = 0;
        bool bEffectFailed = false;
        Engine::Engine* RegisteredEngine = nullptr;
        Particle::VfxEffectSystem* RegisteredSystem = nullptr;
        Particle::VfxEffectHandle Handle;
        Container::VariableArray<Emitter> Emitters;

        ~DropletState()
        {
            ReleaseInstance();
        }

        void ForgetPositions()
        {
            PreviousTick = 0;
            States.clear();
        }

        static uint64_t TriangleKey(const Skeletal::SurfaceSampleRecord& record)
        {
            return record.Words[0] | (uint64_t(record.Words[1] & 0x7fffffffu) << 32);
        }

        static float SampleSusceptibility(const Rendering::MaterialResourceData* material,
                                          const Skeletal::SurfaceSampleRecord& sample,
                                          const Rendering::SkinnedMeshVertex& a,
                                          const Rendering::SkinnedMeshVertex& b,
                                          const Rendering::SkinnedMeshVertex& c)
        {
            if (!material || material->Shading != Rendering::ShadingModel::Fur)
            {
                return 0.0f;
            }
            float wa, wb, wc;
            Skeletal::UnpackSurfaceSampleBarycentrics(sample, wa, wb, wc);
            const auto uv = [&](size_t axis)
            {
                return wa * a.TexCoord[axis] + wb * b.TexCoord[axis] + wc * c.TexCoord[axis];
            };
            return Rendering::EvaluateFurWetSusceptibility(material->Fur, material->FurRegionTexels.get(), uv(0), uv(1));
        }

        void MatchMaterials(const Rendering::SkinnedMeshAssetLease& mesh,
                            Container::Span<const Rendering::MaterialResourceData* const> materials)
        {
            const auto& samples = mesh.GetSurfaceSamples();
            SampleKeys.clear();
            SampleKeys.reserve(samples.size());
            for (size_t i = 0; i < samples.size(); ++i)
            {
                SampleKeys.push_back({TriangleKey(samples[i]), i});
            }
            std::ranges::sort(SampleKeys, {}, &SampleKey::Triangle);
            Susceptibility.assign(samples.size(), 0.0f);

            const auto& vertices = mesh.GetVertices();
            const auto& indices = mesh.GetIndices();
            const auto scan = [&](size_t start, size_t count, uint32_t slot)
            {
                const auto* data = slot < materials.size() ? materials[slot] : nullptr;
                const size_t end = start + count;
                if (end > indices.size())
                {
                    return;
                }
                for (size_t i = start; i + 2 < end; i += 3)
                {
                    const uint32_t a = indices[i], b = indices[i + 1], c = indices[i + 2];
                    // 上位ビットが落ちて別の三角形と一致するのを防ぐ。
                    if (a > Skeletal::SurfaceSampleMaxVertexIndex || b > Skeletal::SurfaceSampleMaxVertexIndex ||
                        c > Skeletal::SurfaceSampleMaxVertexIndex || a >= vertices.size() ||
                        b >= vertices.size() || c >= vertices.size())
                    {
                        continue;
                    }
                    const auto key = TriangleKey(Skeletal::PackSurfaceSampleRecord(a, b, c, 0, 0, 0));
                    auto it = std::ranges::lower_bound(SampleKeys, key, {}, &SampleKey::Triangle);
                    for (; it != SampleKeys.end() && it->Triangle == key; ++it)
                    {
                        const float value = SampleSusceptibility(data, samples[it->Index], vertices[a], vertices[b], vertices[c]);
                        // 同じ並びの三角形が複数の材質にあれば、最も濡れにくい方を使う。
                        auto& result = Susceptibility[it->Index];
                        result = it->bMatched ? std::min(result, value) : value;
                        it->bMatched = true;
                    }
                }
            };

            const auto& parts = mesh.GetSubMeshes();
            if (parts.empty())
            {
                scan(0, indices.size(), 0);
            }
            for (const auto& part : parts)
            {
                scan(part.IndexStart, part.IndexCount, part.MaterialSlot);
            }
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
            MatchMaterials(*lease, {materials, count});
            Rendering::SelectCoatDropletPoints(samples, lease->GetVertices(), Susceptibility, pointCount, Points);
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
            MaxLive = 0;
        }

        void ReadEmitters(Particle::VfxEffectAsset& asset)
        {
            const auto& schema = Particle::GetVfxEmitterSchema();
            const auto executor = Particle::FindVfxParameterIndex(schema, "Executor");
            const auto capacity = Particle::FindVfxParameterIndex(schema, "Capacity");
            const auto maxParticles = Particle::FindVfxParameterIndex(schema, "MaxParticles");
            if (executor < 0 || capacity < 0 || maxParticles < 0)
            {
                return;
            }

            uint64_t total = 0;
            for (uint32_t i = 0; i < asset.Emitters.size(); ++i)
            {
                const auto& emitter = asset.Emitters[i];
                if (emitter.Properties[executor].UInt != static_cast<uint32_t>(Particle::VfxExecutor::Gpu))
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
                    const uint32_t slots = emitter.Properties[capacity].UInt;
                    const uint32_t limit = slots != 0 ? slots : emitter.Properties[maxParticles].UInt;
                    Emitters.push_back({i, std::log(double(size)), lifetime, limit, {}});
                    total += limit;
                }
            }
            if (total == 0)
            {
                return;
            }

            MaxLive = static_cast<uint32_t>(std::min<uint64_t>(RequestedMaxLive, total));
            // 割り算の余りを次に足すと、累積容量を比例配分して切り捨てた値の差になる。
            uint64_t remainder = 0;
            for (auto& emitter : Emitters)
            {
                const uint64_t scaled = uint64_t(emitter.Capacity) * MaxLive + remainder;
                emitter.Capacity = static_cast<uint32_t>(scaled / total);
                remainder = scaled % total;
                // 0 は MaxParticles を意味する。割り当てがないものには 1 を書き、放出先から外す。
                asset.Emitters[emitter.Index].Properties[capacity].UInt = std::max(1u, emitter.Capacity);
            }
            Emitters.erase(std::remove_if(Emitters.begin(), Emitters.end(), [](const Emitter& emitter)
            {
                return emitter.Capacity == 0;
            }), Emitters.end());
        }

        bool CreateInstance(const Math::Vector3& position)
        {
            Particle::VfxEffectAsset asset;
            Container::String error;
            const auto resolvedPath = NorvesLib::Core::GEngine.GetRuntimePaths().ResolveAssetPath(Path);
            if (resolvedPath.empty() || !Particle::LoadVfxEffectFile(resolvedPath, asset, error))
            {
                LOG_WARNING("COAT_DROPLETS_LOAD_FAILED path=%s reason=%s 水滴の効果を読み込めません",
                            resolvedPath.c_str(), error.c_str());
                return false;
            }
            ReadEmitters(asset);
            if (Emitters.empty())
            {
                LOG_WARNING("COAT_DROPLETS_NO_EMITTER path=%s 大きさと寿命を指定した GPU エミッタがありません",
                            resolvedPath.c_str());
                return false;
            }
            Particle::VfxInstanceDesc desc;
            desc.Position = position;
            auto& system = Engine::GEngine->GetParticleSystem().GetVfxEffects();
            Handle = system.CreateInstance(asset, desc, &error);
            if (!system.IsLiveInstance(Handle))
            {
                ReleaseInstance();
                LOG_WARNING("COAT_DROPLETS_CREATE_FAILED path=%s reason=%s 水滴の効果を作れません",
                            resolvedPath.c_str(), error.c_str());
                return false;
            }
            RegisteredEngine = Engine::GEngine;
            RegisteredSystem = &system;
            return true;
        }

        void UpdateInstance(const Container::String& path, uint32_t maxLive, const Entity* owner)
        {
            const bool bPathChanged = Path != path;
            if (bPathChanged || RequestedMaxLive != maxLive)
            {
                ReleaseInstance();
                RequestedMaxLive = maxLive;
                if (bPathChanged)
                {
                    Path = path;
                    bEffectFailed = false;
                }
            }
            if (auto* system = GetLiveSystem())
            {
                if (owner && !owner->IsPendingDestroy())
                {
                    system->SetInstancePosition(Handle, owner->GetRenderWorldTransform().position);
                }
                // 積んだ時点ではまだ生まれていない。次の更新で初めて寿命を数え始める。
                const double now = system->GetInstanceTime(Handle);
                for (auto& emitter : Emitters)
                {
                    emitter.Ledger.Expire(now);
                    emitter.Ledger.Add(now + emitter.Lifetime, emitter.Pending);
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
            uint32_t live = 0;
            for (const auto& emitter : Emitters)
            {
                live += emitter.LiveCount();
            }
            return live;
        }

        void Emit(Particle::VfxEffectSystem& system)
        {
            for (const auto& request : Requests)
            {
                // 大きさ 0 の要求も最小のエミッタに対応させる。
                const double logSize = std::log(std::max(double(request.Size), std::numeric_limits<double>::min()));
                uint32_t remaining = request.Count;
                while (remaining > 0)
                {
                    Emitter* closest = nullptr;
                    double bestDistance = std::numeric_limits<double>::infinity();
                    for (auto& emitter : Emitters)
                    {
                        const double distance = std::abs(emitter.LogSize - logSize);
                        if (emitter.LiveCount() < emitter.Capacity && distance < bestDistance)
                        {
                            closest = &emitter;
                            bestDistance = distance;
                        }
                    }
                    if (!closest)
                    {
                        break;
                    }
                    const uint32_t count = std::min(remaining, closest->Capacity - closest->LiveCount());
                    if (!system.RaiseGpuBurst(Handle, closest->Index, request.Position, request.Normal, request.Velocity, count))
                    {
                        break;
                    }
                    closest->Pending += count;
                    remaining -= count;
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
        const uint32_t maxLive = DropletMaxLive.Get();
        const bool bCanSample = maxLive > 0 && wetness > 0.0f && bDropletsEnabled.Get() && IsActive() &&
                                !IsPendingDestroy() && world && owner->IsActiveInHierarchy() && skin && skin->IsActive() &&
                                Engine::GEngine && std::isfinite(dt) && dt >= 0.0f;
        if (!m_Droplets)
        {
            if (!bCanSample || dt == 0.0f)
            {
                return;
            }
            m_Droplets = Container::MakeUnique<DropletState>();
        }
        auto& state = *m_Droplets;
        state.UpdateInstance(DropletEffectPath.Get(), maxLive, owner);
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

        const Rendering::CoatDropletTuning tuning
        {
            .PointCount = DropletPointCount.Get(),
            .MaxPerFrame = DropletMaxPerFrame.Get(),
            .MaxLive = state.MaxLive,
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
