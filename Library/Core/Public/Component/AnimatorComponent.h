#pragma once
#include "Component/Component.h"
#include "Animation/AnimGraphInstance.h"
#include "Animation/PoseModifier.h"
#include "Animation/Procedural/PoseModifierConfig.h"
#include "Animation/SkeletalAssetResource.h"

namespace NorvesLib::Core::Animation
{
    class IGroundQuery;
}

namespace NorvesLib::Core::Component
{
    class SkinnedMeshComponent;
    // 視線の目標の指定方法。None も優先度を持つ目標として扱う。
    enum class AnimatorLookTargetKind : uint8_t
    {
        None,
        WorldPosition,
        Entity
    };
    // Entity は所有者と同じ World 内の ObjectId で指定し、解決のたびに検索する。
    struct AnimatorLookTarget
    {
        AnimatorLookTargetKind Kind = AnimatorLookTargetKind::None;
        Math::Vector3 WorldPosition = Math::Vector3::Zero;
        uint64_t EntityObjectId = 0;
        // 低い優先度の目標を抑える「目標なし」を返す。
        static AnimatorLookTarget None();
        // 指定したワールド位置を目標として返す。
        static AnimatorLookTarget AtWorldPosition(const Math::Vector3& position);
        // 指定した Entity の ObjectId を目標として返す。消失した場合は解決できない。
        static AnimatorLookTarget AtEntity(uint64_t objectId);
    };
    struct AnimatorDebugParam
    {
        Identity Name;
        Animation::AnimParamType Type = Animation::AnimParamType::Float;
        Animation::AnimParamValue Value;
    };
    struct AnimatorDebugNode
    {
        Identity Name;
        float Weight = 0;
        Animation::AnimStateStatus State;
        bool bStateMachine = false;
    };
    struct AnimatorDebugSync
    {
        Identity Name;
        float Phase = 0;
    };
    struct AnimatorDebugSnapshot
    {
        Container::VariableArray<AnimatorDebugParam> Parameters;
        Container::VariableArray<AnimatorDebugNode> Nodes;
        Container::VariableArray<AnimatorDebugSync> SyncGroups;
        bool bFrozen = false;
        bool bReady = false;
    };
    // 最新のUpdate一回分。累積Consumeと消費権を共有し、二重適用しない。
    struct AnimatorRootMotionFrame
    {
        Animation::RootMotionDelta Delta;
        uint64_t SourceGeneration = 1, UpdateSerial = 0;
        float UpdateSeconds = 0;
        bool bValid = false, bConsumed = true;
    };
    class AnimatorComponent : public Component
    {
        REFLECTION_CLASS(AnimatorComponent, Component)
      public:
        AnimatorComponent();
        explicit AnimatorComponent(const FieldInitializer*);
        explicit AnimatorComponent(const IUnknown*);
        ~AnimatorComponent() override;
        void Initialize() override;
        void Finalize() override;
        void EndPlay() override;
        /// Animation の群の本体（World の順序付きの系が呼ぶ）。グラフを dt だけ進める
        void TickAnimationGroup(float dt);
        /// PoseFinalize の群の本体。姿勢を評価してから、溜まったイベントを GameThread で配る
        void TickPoseFinalizeGroup();
        // 同じEntityのSkinnedMeshComponentと有効資産が先に必要。失敗時は前のgraphを維持する。
        [[nodiscard]] bool SetGraph(const Container::TSharedPtr<AnimGraphResource>&);
        MulticastDelegate<const Animation::AnimEventInfo&> OnEvent;
        const Container::TSharedPtr<AnimGraphResource>& GetGraph() const
        {
            return m_Graph;
        }
        // 大きい優先度を優先し、同じ優先度は置き換える。None も保持し、非有限の位置指定は無視する。
        void SetLookTarget(int32_t priority, const AnimatorLookTarget& target);
        // 指定した優先度の登録だけを消す。未登録なら何もしない。
        void ClearLookTarget(int32_t priority);
        // 最優先の一件だけを解決する。Entity は所有者の World から毎回検索する。
        // 未登録・None・World 不在・Entity 消失なら false を返して出力を保ち、低い優先度へは移らない。
        bool TryResolveLookTarget(Math::Vector3& outWorldPosition) const;
        // 指定した優先度に None を含む目標が登録されていれば true を返す。
        bool HasLookTarget(int32_t priority) const;
        // 同期グループの添字を返す。グラフ未設定・未検出時は Animation::InvalidAnimNode（UINT32_MAX）。
        // 添字は m_Instance.GetSyncPhases() と同じ順で、PoseModifierContext::SyncPhases の添字とも一致する。
        uint32_t FindSyncGroup(Identity name) const;
        Animation::AnimParamHandle FindParam(Identity) const;
        [[nodiscard]] bool SetFloat(Animation::AnimParamHandle, float);
        [[nodiscard]] bool SetInt(Animation::AnimParamHandle, int32_t);
        [[nodiscard]] bool GetInt(Animation::AnimParamHandle, int32_t&) const;
        [[nodiscard]] bool SetBool(Animation::AnimParamHandle, bool);
        [[nodiscard]] bool SetTrigger(Animation::AnimParamHandle);
        [[nodiscard]] bool SetDriveSignals(const Animation::AnimDriveSignals&);
        bool TryGetLastDriveSignals(Animation::AnimDriveSignals& out) const;
        [[nodiscard]] bool RequestState(Identity machine, Identity state, float seconds);
        [[nodiscard]] bool GetState(Identity machine, Animation::AnimStateStatus&) const;
        [[nodiscard]] bool AddModifier(const Container::TSharedPtr<Animation::IPoseModifier>&);
        void ClearModifiers();
        /// GameThread 専用。AddModifier で追加した分と設定から作った分を含む件数を返す。
        size_t GetModifierCount() const { return m_Modifiers.size(); }
        /// GameThread 専用。適用順（order の昇順）で index 番目の modifier を返す。範囲外なら nullptr。
        /// 所有権は渡さない。借用は ApplyPoseModifiersJson/File、ClearModifiers、SetGraph での解決し直しまで。
        Animation::IPoseModifier* GetModifier(size_t index) const;
        /// GameThread 専用。すべての足 IK に地面の問い合わせを渡す。nullptr ならすべてから外す。
        /// 登録した値（nullptr を含む）は ApplyPoseModifiersJson/File、AddModifier、SetGraph での解決し直しで入った足 IK にも渡す。
        /// 未登録の間は、新しく入る足 IK に直接設定された問い合わせを保持する。
        /// EndPlay と Finalize では登録済みなら現在の足 IK から問い合わせを外し、未登録に戻る。
        /// 問い合わせは借用で、使用中は呼び手が生存させる。modifier の適用中は拒否して false を返す。
        [[nodiscard]] bool SetGroundQuery(const Animation::IGroundQuery* query);
        /// GameThread 専用。Animator に登録されている地面の問い合わせを返す。
        const Animation::IGroundQuery* GetGroundQuery() const { return m_GroundQuery; }
        // 成功時は AddModifier 分も含めて全件を置き換え、同じ order は設定の記載順を保つ。
        // 失敗時は現在の modifier 群を保持する。適用中・骨格未設定時は拒否する。
        // 成功した設定の JSON と型の表の項目は値で写して持ち、SetGraph の成功のたびに新しい骨格とパラメータで解決し直す。
        // 型の表の項目の Name は、Create の関数ポインタと同じく静的な寿命の文字列を前提にする。
        [[nodiscard]] bool ApplyPoseModifiersJson(
            const Container::String& json, const Animation::Procedural::PoseModifierTypeTable& types,
            Animation::Procedural::PoseModifierConfigReport* report = nullptr);
        [[nodiscard]] bool ApplyPoseModifiersJson(
            const Container::String& json, Animation::Procedural::PoseModifierConfigReport* report = nullptr);
        // 指定パスの実行時サイドカーを読み、JSON と同じ全件置き換えを行う。
        [[nodiscard]] bool ApplyPoseModifiersFile(
            const Container::String& path, const Animation::Procedural::PoseModifierTypeTable& types,
            Animation::Procedural::PoseModifierConfigReport* report = nullptr);
        [[nodiscard]] bool ApplyPoseModifiersFile(
            const Container::String& path, Animation::Procedural::PoseModifierConfigReport* report = nullptr);
        // 最後の解決（ApplyPoseModifiersJson/File、または SetGraph での解決し直し）の報告を返す。
        const Animation::Procedural::PoseModifierConfigReport& GetPoseModifierConfigReport() const
        {
            return m_PoseModifierConfigReport;
        }
        void SetFrozen(bool frozen)
        {
            if (m_bFrozen != frozen)
                InvalidateRootMotionFrame(true);
            m_bFrozen = frozen;
        }
        [[nodiscard]] bool Step(float seconds);
        Animation::RootMotionDelta ConsumeRootMotion()
        {
            m_RootMotionFrame.bConsumed = true;
            return m_Instance.ConsumeRootMotion();
        }
        const AnimatorRootMotionFrame& GetRootMotionFrame() const
        {
            return m_RootMotionFrame;
        }
        // グラフ評価後（modifier 適用前）の姿勢を返し、作業配列の再確保を試験・診断する読み取り専用の口。
        const Animation::LocalPose& GetLocalPose() const { return m_Instance.GetLocalPose(); }
        // modifier 適用後に渡す姿勢を返し、作業配列の再確保を試験・診断する読み取り専用の口。
        const Animation::LocalPose& GetFinalPose() const { return m_FinalPose; }
        // modifier 用の作業領域を返し、作業配列の再確保を試験・診断する読み取り専用の口。
        const Animation::PoseScratch& GetModifierScratch() const { return m_ModifierScratch; }
        // modifier 用のモデル行列を返し、作業配列の再確保を試験・診断する読み取り専用の口。
        const Container::VariableArray<Math::Matrix4x4>& GetModifierModelMatrices() const { return m_ModifierModels; }
        // 取り逃した古い累積分は破棄し、指定した最新Updateだけを取得する。
        bool TryConsumeRootMotionFrame(uint64_t serial, Animation::RootMotionDelta& out);
        void SetEvaluationEnabled(bool enabled)
        {
            m_bEvaluate = enabled;
        }
        [[nodiscard]] bool UpdateAnimation(float dt);
        [[nodiscard]] bool EvaluateAnimation();
        /// GameThread 専用。評価を準備し、グラフの計算が必要なら true を返す。評価の有効設定は参照しない。
        /// Begin から Finish まで、本コンポーネント・提出先メッシュ・使用資源の変更や破棄を禁止する。
        /// 同じコンポーネントの評価を重ねず、各段のスレッド間の受け渡しは呼び手が同期する。
        [[nodiscard]] bool BeginEvaluateAnimation();
        /// 準備後に一度だけ呼ぶ。modifier がなければ任意のスレッド、あれば GameThread 専用。
        void RunEvaluateAnimation();
        /// GameThread 専用。Run の完了を同期してから呼び、成否を返して予約を下ろす。準備失敗時は false。
        [[nodiscard]] bool FinishEvaluateAnimation();
        /// GameThread 専用。同じ Entity の姿勢の提出先メッシュを返す。
        SkinnedMeshComponent* GetPoseTargetMesh() const;
        /// GameThread 専用。保留中のアニメーションイベントを配送する。
        void DispatchPendingEvents();
        /// 任意のスレッドから呼べる。modifier の追加・削除と同時には呼ばない。
        bool HasPoseModifiers() const { return !m_Modifiers.empty(); }
        /// 任意のスレッドから呼べる。評価の有効設定の変更と同時には呼ばない。
        bool IsEvaluationEnabled() const { return m_bEvaluate; }
        void BuildDebugSnapshot(AnimatorDebugSnapshot&) const;

      private:
        SkinnedMeshComponent* Mesh() const;
        void Detach();
        void InvalidateRootMotionFrame(bool sourceChanged);
        bool HasValidRootMotionSource() const;
        // 最後に成功した設定を今の骨格とパラメータで解決し直し、設定から作った modifier だけを差し替える。
        void ReresolvePoseModifierConfig();
        void ShareGroundQuery();
        void ShareGroundQuery(Animation::IPoseModifier* modifier);
        AnimatorRootMotionFrame m_RootMotionFrame;
        void ForwardEvent(const Animation::AnimEventInfo& info)
        {
            // 配送先が別のリスナーを解除しても反復を失効させない。
            const auto listeners = OnEvent;
            listeners.Broadcast(info);
        }
        Container::TSharedPtr<AnimGraphResource> m_Graph;
        Container::TSharedPtr<SkeletalAssetResource> m_BoundAsset;
        Container::TSharedPtr<SkeletonResource> m_BoundSkeleton;
        Container::TSharedPtr<SkinnedMeshResource> m_BoundMesh;
        Animation::AnimGraphInstance m_Instance;
        struct LookTargetEntry
        {
            int32_t Priority = 0;
            AnimatorLookTarget Target;
        };
        // 優先度の高い順に保持し、解決時は先頭だけを見る。
        Container::VariableArray<LookTargetEntry> m_LookTargets;
        Animation::AnimDriveSignals m_LastDriveSignals;
        bool m_bHasDriveSignals = false;
        Animation::LocalPose m_FinalPose;
        Animation::PoseScratch m_ModifierScratch;
        Container::VariableArray<Math::Matrix4x4> m_ModifierModels;
        Container::VariableArray<Container::TSharedPtr<Animation::IPoseModifier>> m_Modifiers;
        // 地面の問い合わせは借用する。
        const Animation::IGroundQuery* m_GroundQuery = nullptr;
        // SetGroundQuery で登録したかどうか。nullptr の登録も含む。
        bool m_bGroundQuerySet = false;
        // 最後に成功した ApplyPoseModifiersJson/File の設定の元。呼び出し側の Span の寿命に頼らず値で持つ。
        Container::String m_PoseModifierConfigJson;
        Container::VariableArray<Animation::Procedural::PoseModifierTypeEntry> m_PoseModifierConfigTypes;
        // 設定から作り、m_Modifiers に入っている modifier。付け替えではこれだけを差し替える。
        Container::VariableArray<Container::TSharedPtr<Animation::IPoseModifier>> m_ConfigModifiers;
        Animation::Procedural::PoseModifierConfigReport m_PoseModifierConfigReport;
        bool m_bHasPoseModifierConfig = false;
        // modifier の適用の失敗が続いている間 true。成功から失敗に変わったフレームだけ警告する。
        // false に戻すのは全件の適用が成功したフレームだけで、modifier 群を足す・消す・差し替えるときは戻さない。
        bool m_bModifierApplyFailing = false;
        float m_LastDelta = 0, m_Step = 0;
        bool m_bFrozen = false, m_bEvaluate = true;
        bool m_bApplyingModifiers = false;
        bool m_bEvaluationPending = false, m_bEvaluationSucceeded = false;
    };
} // namespace NorvesLib::Core::Component
