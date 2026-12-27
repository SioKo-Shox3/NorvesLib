#include "Component/AnimatorComponent.h"
#include "Component/SkinnedMeshComponent.h"
#include "Object/Entity.h"
#include "Object/World.h"
#include "Math/MatrixUtils.h"
#include "Animation/FootIKModifier.h"
#include "Animation/SkeletonResource.h"
#include "Platform/PlatformFile.h"
#include "Logging/LogMacros.h"
#include <algorithm>
#include <cmath>
#include <limits>
namespace NorvesLib::Core::Animation
{
    int32_t PoseModifierContext::FindJointIndex(Identity name) const
    {
        return m_SkeletonAsset ? m_SkeletonAsset->FindJointIndex(name) : -1;
    }
} // namespace NorvesLib::Core::Animation
namespace NorvesLib::Core::Component
{
    IMPLEMENT_CLASS(AnimatorComponent, Component)
    AnimatorLookTarget AnimatorLookTarget::None()
    {
        return {};
    }
    AnimatorLookTarget AnimatorLookTarget::AtWorldPosition(const Math::Vector3& position)
    {
        AnimatorLookTarget target;
        target.Kind = AnimatorLookTargetKind::WorldPosition;
        target.WorldPosition = position;
        return target;
    }
    AnimatorLookTarget AnimatorLookTarget::AtEntity(uint64_t objectId)
    {
        AnimatorLookTarget target;
        target.Kind = AnimatorLookTargetKind::Entity;
        target.EntityObjectId = objectId;
        return target;
    }
    AnimatorComponent::AnimatorComponent()
    {
        SetTickGroup(ETickGroup::Animation);
        SetTickGroupMask(TickGroupBit(ETickGroup::Animation) | TickGroupBit(ETickGroup::PoseFinalize));
    }
    AnimatorComponent::AnimatorComponent(const FieldInitializer* f) : Component(f)
    {
        SetTickGroup(ETickGroup::Animation);
        SetTickGroupMask(TickGroupBit(ETickGroup::Animation) | TickGroupBit(ETickGroup::PoseFinalize));
    }
    AnimatorComponent::AnimatorComponent(const IUnknown* source) : Component(source)
    {
        SetTickGroup(ETickGroup::Animation);
        SetTickGroupMask(TickGroupBit(ETickGroup::Animation) | TickGroupBit(ETickGroup::PoseFinalize));
    }
    AnimatorComponent::~AnimatorComponent() = default;
    void AnimatorComponent::Initialize()
    {
        Component::Initialize();
    }
    SkinnedMeshComponent* AnimatorComponent::Mesh() const
    {
        return GetOwner() ? GetOwner()->GetComponent<SkinnedMeshComponent>() : nullptr;
    }
    void AnimatorComponent::Detach()
    {
        InvalidateRootMotionFrame(true);
        if (m_Graph)
        {
            if (auto* mesh = Mesh())
            {
                mesh->SetExternalAnimationDriven(false);
            }
        }
        m_Instance.Reset();
        m_BoundSkeleton.reset();
        m_BoundMesh.reset();
        m_BoundAsset.reset();
        m_Graph.reset();
        m_FinalPose.clear();
        m_ModifierModels.clear();
    }
    void AnimatorComponent::EndPlay()
    {
        Detach();
        m_GroundQuery = nullptr;
        if (m_bGroundQuerySet)
        {
            ShareGroundQuery();
        }
        ClearModifiers();
        m_bGroundQuerySet = false;
        OnEvent.Clear();
        Component::EndPlay();
    }
    void AnimatorComponent::Finalize()
    {
        Detach();
        m_GroundQuery = nullptr;
        if (m_bGroundQuerySet)
        {
            ShareGroundQuery();
        }
        ClearModifiers();
        m_bGroundQuerySet = false;
        OnEvent.Clear();
        Component::Finalize();
    }
    bool AnimatorComponent::SetGraph(const Container::TSharedPtr<AnimGraphResource>& graph)
    {
        if (m_bApplyingModifiers || m_Instance.Events().IsDispatching())
        {
            return false;
        }
        if (!graph)
        {
            Detach();
            return true;
        }
        auto* mesh = Mesh();
        if (!mesh || !GetOwner() || GetOwner()->GetComponent<AnimatorComponent>() != this || !graph->IsLoaded())
        {
            return false;
        }
        const auto& asset = mesh->GetSkeletalAsset();
        if (!asset || !asset->IsLoaded() || !asset->GetSkeleton() || !asset->GetMesh())
        {
            return false;
        }
        Animation::AnimGraphInstance instance;
        if (!instance.Initialize(*graph, *asset->GetSkeleton(), *asset->GetMesh(), mesh->GetMeshNodeGlobalTransform()))
        {
            return false;
        }
        m_Instance.Events().InterruptAll();
        m_Instance.Events().Dispatch();
        instance.Events().OnEvent.Add(this, &AnimatorComponent::ForwardEvent);
        m_Instance = std::move(instance);
        m_Graph = graph;
        m_BoundAsset = asset;
        m_BoundSkeleton = asset->GetSkeleton();
        m_BoundMesh = asset->GetMesh();
        const size_t count = m_Instance.GetLocalPose().size();
        m_FinalPose.resize(count);
        m_ModifierScratch.Resize(count);
        m_ModifierModels.resize(count);
        mesh->SetExternalAnimationDriven(true);
        m_LastDelta = 0;
        InvalidateRootMotionFrame(true);
        // 設定から作った modifier は古い骨格の関節の添字と古いグラフのパラメータを前提にしているので、
        // 付け替えのたびに解決し直す。解決の成否にかかわらず付け替え自体は成功とする。
        if (m_bHasPoseModifierConfig)
        {
            ReresolvePoseModifierConfig();
        }
        return true;
    }
    void AnimatorComponent::SetLookTarget(int32_t priority, const AnimatorLookTarget& target)
    {
        if (target.Kind == AnimatorLookTargetKind::WorldPosition &&
            (!std::isfinite(target.WorldPosition.x) || !std::isfinite(target.WorldPosition.y) ||
             !std::isfinite(target.WorldPosition.z)))
        {
            return;
        }
        auto entry = m_LookTargets.begin();
        while (entry != m_LookTargets.end() && entry->Priority > priority)
        {
            ++entry;
        }
        if (entry != m_LookTargets.end() && entry->Priority == priority)
        {
            entry->Target = target;
        }
        else
        {
            m_LookTargets.insert(entry, LookTargetEntry{priority, target});
        }
    }
    void AnimatorComponent::ClearLookTarget(int32_t priority)
    {
        for (auto entry = m_LookTargets.begin(); entry != m_LookTargets.end(); ++entry)
        {
            if (entry->Priority == priority)
            {
                m_LookTargets.erase(entry);
                return;
            }
        }
    }
    bool AnimatorComponent::TryResolveLookTarget(Math::Vector3& outWorldPosition) const
    {
        if (m_LookTargets.empty())
        {
            return false;
        }
        const auto& target = m_LookTargets.front().Target;
        if (target.Kind == AnimatorLookTargetKind::WorldPosition)
        {
            outWorldPosition = target.WorldPosition;
            return true;
        }
        if (target.Kind == AnimatorLookTargetKind::Entity)
        {
            const auto* owner = GetOwner();
            const auto* world = owner ? owner->GetWorld() : nullptr;
            const auto* entity = world ? world->FindEntityByObjectId(target.EntityObjectId) : nullptr;
            if (entity)
            {
                outWorldPosition = entity->GetWorldTransform().position;
                return true;
            }
        }
        return false;
    }
    bool AnimatorComponent::HasLookTarget(int32_t priority) const
    {
        for (const auto& entry : m_LookTargets)
        {
            if (entry.Priority == priority)
            {
                return true;
            }
        }
        return false;
    }
    uint32_t AnimatorComponent::FindSyncGroup(Identity name) const
    {
        return m_Instance.FindSyncGroup(name);
    }
    Animation::AnimParamHandle AnimatorComponent::FindParam(Identity name) const
    {
        return m_Instance.Parameters().Find(name);
    }
    bool AnimatorComponent::SetFloat(Animation::AnimParamHandle h, float value)
    {
        return m_Instance.Parameters().SetFloat(h, value);
    }
    bool AnimatorComponent::SetInt(Animation::AnimParamHandle h, int32_t value)
    {
        return m_Instance.Parameters().SetInt(h, value);
    }
    bool AnimatorComponent::GetInt(Animation::AnimParamHandle handle, int32_t& out) const
    {
        const auto& params = m_Instance.Parameters();
        const auto* definition = params.Definition(handle);
        const auto* value = params.Get(handle);
        if (!definition || !value || definition->Type != Animation::AnimParamType::Int)
            return false;
        out = value->Int;
        return true;
    }
    bool AnimatorComponent::SetBool(Animation::AnimParamHandle h, bool value)
    {
        return m_Instance.Parameters().SetBool(h, value);
    }
    bool AnimatorComponent::SetTrigger(Animation::AnimParamHandle h)
    {
        return m_Instance.Parameters().SetTrigger(h);
    }
    bool AnimatorComponent::SetDriveSignals(const Animation::AnimDriveSignals& value)
    {
        if (!m_Instance.Parameters().ApplyDriveSignals(value))
        {
            return false;
        }
        m_LastDriveSignals = value;
        m_bHasDriveSignals = true;
        return true;
    }
    bool AnimatorComponent::TryGetLastDriveSignals(Animation::AnimDriveSignals& out) const
    {
        if (!m_bHasDriveSignals)
        {
            return false;
        }
        out = m_LastDriveSignals;
        return true;
    }
    bool AnimatorComponent::RequestState(Identity machine, Identity state, float seconds)
    {
        return m_Instance.RequestState(machine, state, seconds);
    }
    bool AnimatorComponent::GetState(Identity machine, Animation::AnimStateStatus& out) const
    {
        return m_Instance.GetState(machine, out);
    }
    bool AnimatorComponent::AddModifier(const Container::TSharedPtr<Animation::IPoseModifier>& modifier)
    {
        if (m_bApplyingModifiers || !modifier)
        {
            return false;
        }
        for (const auto& item : m_Modifiers)
        {
            if (item == modifier)
            {
                return false;
            }
        }
        m_Modifiers.push_back(modifier);
        std::stable_sort(m_Modifiers.begin(), m_Modifiers.end(),
                         [](const auto& a, const auto& b) { return a->Order() < b->Order(); });
        if (m_bGroundQuerySet)
        {
            ShareGroundQuery(modifier.get());
        }
        return true;
    }
    void AnimatorComponent::ClearModifiers()
    {
        if (!m_bApplyingModifiers)
        {
            m_Modifiers.clear();
            // 消した後の付け替えで設定の modifier が戻らないように、設定の元も消す。
            m_ConfigModifiers.clear();
            m_PoseModifierConfigJson.clear();
            m_PoseModifierConfigTypes.clear();
            m_bHasPoseModifierConfig = false;
        }
    }
    Animation::IPoseModifier* AnimatorComponent::GetModifier(size_t index) const
    {
        return index < m_Modifiers.size() ? m_Modifiers[index].get() : nullptr;
    }
    bool AnimatorComponent::SetGroundQuery(const Animation::IGroundQuery* query)
    {
        if (m_bApplyingModifiers)
        {
            return false;
        }
        m_GroundQuery = query;
        m_bGroundQuerySet = true;
        ShareGroundQuery();
        return true;
    }
    void AnimatorComponent::ShareGroundQuery()
    {
        for (const auto& modifier : m_Modifiers)
        {
            ShareGroundQuery(modifier.get());
        }
    }
    void AnimatorComponent::ShareGroundQuery(Animation::IPoseModifier* modifier)
    {
        if (auto* footIK = Animation::FindFootIKModifier(modifier))
        {
            footIK->SetGroundQuery(m_GroundQuery);
        }
    }
    void AnimatorComponent::ReresolvePoseModifierConfig()
    {
        using namespace Animation::Procedural;
        // AddModifier で足した分は残し、設定から作った分だけを差し替える。
        Container::VariableArray<Container::TSharedPtr<Animation::IPoseModifier>> added;
        for (const auto& modifier : m_Modifiers)
        {
            if (std::find(m_ConfigModifiers.begin(), m_ConfigModifiers.end(), modifier) == m_ConfigModifiers.end())
            {
                added.push_back(modifier);
            }
        }
        const PoseModifierTypeTable types{
            Container::Span<const PoseModifierTypeEntry>(m_PoseModifierConfigTypes.data(), m_PoseModifierConfigTypes.size())};
        Container::VariableArray<Container::TSharedPtr<Animation::IPoseModifier>> candidate;
        PoseModifierConfigReport report;
        if (ParsePoseModifierConfig(m_PoseModifierConfigJson, *m_BoundSkeleton, &m_Instance.Parameters(), types,
                                    candidate, report))
        {
            m_ConfigModifiers = candidate;
            // 設定の分を先に並べて安定に整列し、同じ order では設定の分を AddModifier の分より先にする。
            for (auto& modifier : added)
            {
                candidate.push_back(std::move(modifier));
            }
            std::stable_sort(candidate.begin(), candidate.end(),
                             [](const auto& a, const auto& b) { return a->Order() < b->Order(); });
            m_Modifiers = std::move(candidate);
            if (m_bGroundQuerySet)
            {
                ShareGroundQuery();
            }
        }
        else
        {
            // 元は残し、次に解決できる骨格へ付け替えたときにまた付ける。
            m_ConfigModifiers.clear();
            m_Modifiers = std::move(added);
            NORVES_LOG_WARNING("Animation",
                               "グラフの付け替えで姿勢の後処理の設定を解決できないため、設定から作った modifier を外しました"
                               "（エラー %u、パス '%s'）。",
                               unsigned(report.Error), report.Path);
        }
        m_PoseModifierConfigReport = report;
    }
    bool AnimatorComponent::ApplyPoseModifiersJson(
        const Container::String& json, const Animation::Procedural::PoseModifierTypeTable& types,
        Animation::Procedural::PoseModifierConfigReport* report)
    {
        using namespace Animation::Procedural;
        PoseModifierConfigReport localReport;
        auto& result = report ? *report : localReport;
        result = {};
        // 成否にかかわらず、最後の解決の報告として残す。
        const auto finish = [&](bool bApplied) {
            m_PoseModifierConfigReport = result;
            return bApplied;
        };
        if (m_bApplyingModifiers)
        {
            result.Error = PoseModifierConfigError::Busy;
            return finish(false);
        }
        if (!m_BoundSkeleton)
        {
            result.Error = PoseModifierConfigError::NoSkeleton;
            return finish(false);
        }
        Container::VariableArray<Container::TSharedPtr<Animation::IPoseModifier>> candidate;
        if (!ParsePoseModifierConfig(json, *m_BoundSkeleton, m_Graph ? &m_Instance.Parameters() : nullptr,
                                     types, candidate, result))
        {
            return finish(false);
        }
        std::stable_sort(candidate.begin(), candidate.end(),
                         [](const auto& a, const auto& b) { return a->Order() < b->Order(); });
        m_Modifiers = std::move(candidate);
        if (m_bGroundQuerySet)
        {
            ShareGroundQuery();
        }
        m_ConfigModifiers = m_Modifiers;
        // 付け替えで解決し直すための元を写す。型の表は呼び出し側の配列の寿命に頼らず項目を値で持つ。
        m_PoseModifierConfigJson = json;
        m_PoseModifierConfigTypes.assign(types.Entries.begin(), types.Entries.end());
        m_bHasPoseModifierConfig = true;
        return finish(true);
    }
    bool AnimatorComponent::ApplyPoseModifiersJson(
        const Container::String& json, Animation::Procedural::PoseModifierConfigReport* report)
    {
        return ApplyPoseModifiersJson(json, Animation::Procedural::GetBuiltinPoseModifierTypes(), report);
    }
    bool AnimatorComponent::ApplyPoseModifiersFile(
        const Container::String& path, const Animation::Procedural::PoseModifierTypeTable& types,
        Animation::Procedural::PoseModifierConfigReport* report)
    {
        using namespace Animation::Procedural;
        PoseModifierConfigReport localReport;
        auto& result = report ? *report : localReport;
        result = {};
        // 解析の前の失敗も、最後の解決の報告として残す。成功の経路は JSON 側が残す。
        const auto reject = [&](PoseModifierConfigError error) {
            result.Error = error;
            m_PoseModifierConfigReport = result;
            return false;
        };
        if (m_bApplyingModifiers)
        {
            return reject(PoseModifierConfigError::Busy);
        }
        if (!m_BoundSkeleton)
        {
            return reject(PoseModifierConfigError::NoSkeleton);
        }
        Container::VariableArray<uint8_t> bytes;
        if (!Platform::ReadFileBytes(path, bytes).bSuccess)
        {
            result.Path = path;
            return reject(PoseModifierConfigError::FileReadFailed);
        }
        const size_t skip = bytes.size() >= 3 && bytes[0] == 0xef && bytes[1] == 0xbb && bytes[2] == 0xbf ? 3 : 0;
        Container::String json;
        if constexpr (sizeof(TCHAR) == 1)
        {
            // 厳密な UTF-8 の検証は JsonDocument::TryParse が行う。
            for (size_t i = skip; i < bytes.size(); ++i)
            {
                json.push_back(TCHAR(bytes[i]));
            }
        }
        else if (bytes.size() > skip)
        {
            const auto length = bytes.size() - skip;
            if (length > size_t(std::numeric_limits<int>::max()))
            {
                return reject(PoseModifierConfigError::InvalidJson);
            }
            const char* data = reinterpret_cast<const char*>(bytes.data() + skip);
            const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, int(length), nullptr, 0);
            Container::VariableArray<wchar_t> wide;
            if (count <= 0)
            {
                return reject(PoseModifierConfigError::InvalidJson);
            }
            wide.resize(size_t(count));
            if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, int(length), wide.data(), count) != count)
            {
                return reject(PoseModifierConfigError::InvalidJson);
            }
            for (const auto unit : wide)
            {
                json.push_back(TCHAR(unit));
            }
        }
        return ApplyPoseModifiersJson(json, types, &result);
    }
    bool AnimatorComponent::ApplyPoseModifiersFile(
        const Container::String& path, Animation::Procedural::PoseModifierConfigReport* report)
    {
        return ApplyPoseModifiersFile(path, Animation::Procedural::GetBuiltinPoseModifierTypes(), report);
    }
    bool AnimatorComponent::Step(float seconds)
    {
        if (!std::isfinite(seconds) || seconds < 0 || !std::isfinite(m_Step + seconds))
        {
            return false;
        }
        m_Step += seconds;
        return true;
    }
    void AnimatorComponent::InvalidateRootMotionFrame(bool sourceChanged)
    {
        if (sourceChanged && ++m_RootMotionFrame.SourceGeneration == 0)
            ++m_RootMotionFrame.SourceGeneration;
        m_RootMotionFrame.bValid = false;
        m_RootMotionFrame.bConsumed = true;
        m_RootMotionFrame.Delta = {};
        m_RootMotionFrame.UpdateSeconds = 0;
    }
    bool AnimatorComponent::HasValidRootMotionSource() const
    {
        auto* mesh = Mesh();
        return mesh && m_Graph && m_Graph->IsLoaded() && m_BoundAsset && mesh->GetSkeletalAsset() == m_BoundAsset &&
               m_BoundAsset->GetSkeleton() == m_BoundSkeleton && m_BoundAsset->GetMesh() == m_BoundMesh &&
               m_Graph->GetData() == m_Instance.GetGraph();
    }
    bool AnimatorComponent::TryConsumeRootMotionFrame(uint64_t serial, Animation::RootMotionDelta& out)
    {
        if (!HasValidRootMotionSource())
        {
            InvalidateRootMotionFrame(true);
            return false;
        }
        if (!m_RootMotionFrame.bValid || m_RootMotionFrame.bConsumed || serial != m_RootMotionFrame.UpdateSerial)
            return false;
        out = m_RootMotionFrame.Delta;
        m_RootMotionFrame.bConsumed = true;
        (void)m_Instance.ConsumeRootMotion();
        return true;
    }
    bool AnimatorComponent::UpdateAnimation(float dt)
    {
        // 出来事の配送中は、根の移動の記録・通し番号・溜めた時間（m_Step）を書き換えずに断る。
        // 配送中に通し番号が進むと、購読者が同じ更新の印を重複と判定できなくなる。
        if (m_Instance.Events().IsDispatching())
        {
            return false;
        }
        InvalidateRootMotionFrame(false);
        if (++m_RootMotionFrame.UpdateSerial == 0)
            ++m_RootMotionFrame.UpdateSerial;
        m_Instance.Events().MarkUpdateWithoutTime();
        auto* mesh = Mesh();
        if (!mesh || !m_Graph || !m_Graph->IsLoaded() || mesh->GetSkeletalAsset() != m_BoundAsset || !m_BoundAsset ||
            m_BoundAsset->GetSkeleton() != m_BoundSkeleton || m_BoundAsset->GetMesh() != m_BoundMesh ||
            m_Graph->GetData() != m_Instance.GetGraph() || !std::isfinite(dt) || dt < 0)
        {
            return false;
        }
        if (!m_Instance.SetMeshTransform(mesh->GetMeshNodeGlobalTransform()))
        {
            return false;
        }
        const float step = m_bFrozen ? m_Step : dt + m_Step;
        if (!std::isfinite(step) || !m_Instance.Update(step))
        {
            return false;
        }
        m_Step = 0;
        m_LastDelta = step;
        m_RootMotionFrame.Delta = m_Instance.GetLastRootMotionDelta();
        m_RootMotionFrame.UpdateSeconds = step;
        m_RootMotionFrame.bValid = true;
        m_RootMotionFrame.bConsumed = false;
        return true;
    }
    bool AnimatorComponent::EvaluateAnimation()
    {
        if (BeginEvaluateAnimation())
        {
            RunEvaluateAnimation();
        }
        if (!FinishEvaluateAnimation())
        {
            return false;
        }
        return GetPoseTargetMesh()->SubmitLocalPose(m_FinalPose);
    }
    bool AnimatorComponent::BeginEvaluateAnimation()
    {
        m_bEvaluationPending = false;
        m_bEvaluationSucceeded = false;
        auto* mesh = Mesh();
        if (!mesh || !m_Graph || !m_Graph->IsLoaded() || m_Graph->GetData() != m_Instance.GetGraph() ||
            mesh->GetSkeletalAsset() != m_BoundAsset || !m_BoundAsset ||
            m_BoundAsset->GetSkeleton() != m_BoundSkeleton || m_BoundAsset->GetMesh() != m_BoundMesh ||
            !m_Instance.SetMeshTransform(mesh->GetMeshNodeGlobalTransform()))
        {
            return false;
        }
        m_bEvaluationPending = true;
        return true;
    }
    void AnimatorComponent::RunEvaluateAnimation()
    {
        if (!m_bEvaluationPending)
        {
            return;
        }
        m_bEvaluationSucceeded = false;
        if (!m_Instance.Evaluate())
        {
            return;
        }
        m_FinalPose = m_Instance.GetLocalPose();
        if (!HasPoseModifiers())
        {
            m_bEvaluationSucceeded = true;
            return;
        }
        auto* mesh = GetPoseTargetMesh();
        Animation::PoseModifierContext context(m_BoundAsset->GetSkeleton()->GetPoseRuntime(), m_LastDelta,
                                               m_Instance.Parameters(), m_Instance, m_FinalPose, m_ModifierScratch,
                                               m_ModifierModels);
        context.SyncPhases = m_Instance.GetSyncPhases();
        context.PendingEvents = m_Instance.Events().PendingEvents();
        if (const auto* owner = mesh->GetOwner())
        {
            const auto& world = owner->GetWorldTransform();
            context.MeshToWorld = Math::MatrixUtils::CreateWorldRowVector(world.position, world.rotation, world.scale);
        }
        else
        {
            context.MeshToWorld = Math::Matrix4x4::Identity;
        }
        context.MeshNodeTransform = mesh->GetMeshNodeGlobalTransform();
        context.SetDriveSignals(m_bHasDriveSignals ? &m_LastDriveSignals : nullptr);
        context.SetOwner(GetOwner());
        context.SetSkeletonAsset(m_BoundSkeleton.get());
        m_bApplyingModifiers = true;
        m_bEvaluationSucceeded = true;
        for (size_t i = 0; i < m_Modifiers.size(); ++i)
        {
            const auto& modifier = m_Modifiers[i];
            context.Invalidate();
            if (!modifier->Apply(m_FinalPose, context))
            {
                // 成功から失敗に変わったフレームだけ警告し、失敗が続く間は出し直さない。
                if (!m_bModifierApplyFailing)
                {
                    NORVES_LOG_WARNING("Animation",
                                       "姿勢の後処理（添字 %zu、order %d）の適用に失敗したため、このフレームの姿勢を出しません。",
                                       i, int(modifier->Order()));
                    m_bModifierApplyFailing = true;
                }
                m_bEvaluationSucceeded = false;
                break;
            }
        }
        if (m_bEvaluationSucceeded)
        {
            m_bModifierApplyFailing = false;
        }
        m_bApplyingModifiers = false;
    }
    bool AnimatorComponent::FinishEvaluateAnimation()
    {
        const bool bSucceeded = m_bEvaluationPending && m_bEvaluationSucceeded;
        m_bEvaluationPending = false;
        m_bEvaluationSucceeded = false;
        return bSucceeded;
    }
    SkinnedMeshComponent* AnimatorComponent::GetPoseTargetMesh() const
    {
        return Mesh();
    }
    void AnimatorComponent::DispatchPendingEvents()
    {
        m_Instance.Events().Dispatch();
    }
    void AnimatorComponent::TickAnimationGroup(float dt)
    {
        (void)UpdateAnimation(dt);
    }
    void AnimatorComponent::TickPoseFinalizeGroup()
    {
        if (m_bEvaluate)
        {
            (void)EvaluateAnimation();
        }
        DispatchPendingEvents();
    }
    void AnimatorComponent::BuildDebugSnapshot(AnimatorDebugSnapshot& out) const
    {
        out.Parameters.clear();
        out.Nodes.clear();
        out.SyncGroups.clear();
        out.bFrozen = m_bFrozen;
        out.bReady = bool(m_Graph && m_Graph->IsLoaded());
        if (!m_Instance.GetGraph())
        {
            return;
        }
        const auto& params = m_Instance.Parameters();
        for (uint32_t i = 0; i < params.Size(); ++i)
        {
            out.Parameters.push_back({params.Definition(i)->Name, params.Definition(i)->Type, *params.Get(i)});
        }
        const auto& graph = *m_Instance.GetGraph();
        const auto& weights = m_Instance.GetNodeWeights();
        const auto phases = m_Instance.GetSyncPhases();
        for (size_t i = 0; i < graph.SyncGroups.size() && i < phases.size(); ++i)
            out.SyncGroups.push_back({graph.SyncGroups[i].Name, phases[i]});

        for (size_t i = 0; i < graph.Nodes.size(); ++i)
        {
            AnimatorDebugNode node;
            node.Name = graph.Nodes[i].Name;
            node.Weight = weights[i];
            node.bStateMachine = graph.Nodes[i].Kind == Animation::AnimNodeKind::StateMachine;
            if (node.bStateMachine)
            {
                (void)m_Instance.GetState(node.Name, node.State);
            }
            out.Nodes.push_back(node);
        }
    }
} // namespace NorvesLib::Core::Component
