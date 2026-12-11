// スキンの姿勢を標本化し、三角形の予算内で残像を表示する。
// 持ち主の SkinnedMeshComponent と同じ資産・材質を使うスキンを、段ごとに子 Entity として置く。
// 子は OF_Transient でシーンに保存されない。SetExternalAnimationDriven で外部駆動にし、SubmitLocalPose で姿勢を渡す。
// ClipTimes はクリップの指定時刻を標本化し、Scheduled は実行時の GhostPoseSet 配列で攻撃を予告する。
// History は PoseFinalize で局所姿勢とワールド変換を履歴に積み、PostPhysics で物理後の持ち主の変換に書き換える。
// Scheduled と History の段は持ち主の描画補間を継がず、PostPhysics で目標のワールド変換に置き直す。
// 各段のワールド位置は、固定ステップと PostPhysics の優先度 100 未満の処理による持ち主の移動の後に置き直す。
// これは SocketAttachmentComponent・HoldSlotComponent と同じ PostPhysics の規約に従う。
// 残像より後に走る PostPhysics の処理（優先度 100 以上）、Camera・PreRender、World::LateTick の後（Module の LateTick・Handler の OnLateUpdate）での移動は契約の外とする。
// そのフレームは残像も持ち主と一緒に動き、そのフレームに積む履歴の位置は移動前の値のままになる。
// Animation 群（優先度 100）で残像を更新し、本体と残像の三角形が TriangleBudget に収まるよう段数を抑え、
// 必要に応じて SetMinLod で各段に粗い LOD を割り当てる。
// bEnabled がどの書き込み経路で false になっても、子を回収し履歴を消去する。
// 持ち主の破棄、持ち主か祖先の SetActive(false)、無効な親への付け替えでも子を回収する。
// World の外では持ち主から子をその場で外し、所有権に従って破棄する。
// 資産の差し替えや、本体スキンの無効化・非表示を検出したときも既存の子を回収する。
#pragma once

#include "Animation/GhostPoseSet.h"
#include "Animation/SkeletalPoseBuilder.h"
#include "Component.h"
#include "Container/FixedArray.h"
#include "Container/Span.h"
#include "Math/Transform.h"
#include "Rendering/SkinnedMeshTypes.h"

#include <cstdint>

namespace NorvesLib::Core
{
    class SkeletalAssetResource;
    class World;
}

namespace NorvesLib::Core::Component
{
    class SkinnedMeshComponent;

    /// 各段へ渡す姿勢と変換の取得方式。
    /// Scheduled と History の位置は PostPhysics の置き直しまでの移動に追従する。それより後の移動は契約の外とする（冒頭のコメント参照）。
    enum class GhostPoseMode : uint8_t
    {
        /// 指定範囲の時刻でクリップを標本化し、持ち主に重ねる。
        ClipTimes,
        /// 実行時に設定した予告の各段を、指定したワールド変換で表示する。
        Scheduled,
        /// PoseFinalize で積んだ姿勢と、PostPhysics で確定したワールド変換を新しい順に表示する。
        History
    };

    /// 残像の段数、予告の保持件数、履歴の記録件数の上限。
    inline constexpr uint32_t kMaxGhostPoseStages = 16;

    /// 三角形予算から求めた残像の段数と、各段に割り当てる LOD の計画。
    struct GhostLodPlan
    {
        /// 計画に含まれる残像の段数。
        uint32_t StageCount = 0;
        /// 段ごとに SetMinLod に渡す LOD 番号。先頭の StageCount 件が有効。
        Container::FixedArray<uint32_t, kMaxGhostPoseStages> MinLods =
            Container::FixedArray<uint32_t, kMaxGhostPoseStages>(0);
        /// 本体と計画に含まれる全段の三角形数の見積もり。
        uint64_t TotalTriangles = 0;
        /// 予算から先に差し引く本体の三角形数の見積もり。
        uint64_t OwnerTriangles = 0;
        /// 段ごとの三角形数の見積もり。先頭の StageCount 件が有効。
        Container::FixedArray<uint64_t, kMaxGhostPoseStages> StageTriangles =
            Container::FixedArray<uint64_t, kMaxGhostPoseStages>(0);
    };

    class GhostPoseComponent : public Component
    {
        REFLECTION_CLASS(GhostPoseComponent, Component)

    public:
        GhostPoseComponent();
        explicit GhostPoseComponent(const FieldInitializer* initializer);
        explicit GhostPoseComponent(const IUnknown* sourceObject);
        ~GhostPoseComponent() override;

        void Initialize() override;
        void Finalize() override;
        void BeginPlay() override;
        void EndPlay() override;
        /// bEnabled がどの書き込み経路で true から false に変わっても、子を回収し履歴を消去する。
        void OnDisabled() override;
        /// 持ち主か祖先の SetActive(false) や無効な親への付け替えに応じて、子を回収し履歴を消去する。
        /// World の外では持ち主から子をその場で外し、所有権に従って破棄する。
        void OnOwnerDeactivated() override;
        void OnPropertyApplied(const ClassProperty& property) override;

        /// Animation 群で残像の子を作成・回収し、方式ごとの姿勢と表示を更新する。
        /// Scheduled と History の段は、PostPhysics で置き直すための目標も保持する。
        /// deltaTime はアニメーションの経過秒数で、履歴の記録間隔を数えるために使う。
        void TickGhosts(float deltaTime);

        /// 残像の方式を設定し、方式が変わったときは履歴を消去する。
        void SetMode(GhostPoseMode mode);
        /// 設定されている残像の方式を返す。
        GhostPoseMode GetMode() const { return Mode.Get(); }
        /// ClipTimes と History の希望段数を設定する。計画時に上限と予算を適用する。
        void SetStageCount(uint32_t count) { StageCount = count; }
        /// 設定されている希望段数を返す。
        uint32_t GetStageCount() const { return StageCount.Get(); }
        /// 本体と残像の LOD 計画に使う合計の三角形予算を設定する。
        void SetTriangleBudget(uint32_t budget) { TriangleBudget = budget; }
        /// 設定されている三角形予算を、三角形の個数で返す。
        uint32_t GetTriangleBudget() const { return TriangleBudget.Get(); }
        /// ClipTimes で標本化する開始・終了時刻を秒で設定する。
        /// 標本化時は各時刻をクリップ内に収め、負の endSeconds はクリップ末尾として扱う。
        void SetClipTimeRange(float startSeconds, float endSeconds);

        /// 予告の配列を先頭から上限までコピーして差し替え、標本化のキャッシュを消去する。
        void SetScheduledPoses(Container::Span<const Animation::GhostPoseSet> poses);
        /// 予告の配列と標本化のキャッシュを消去する。
        void ClearScheduledPoses();
        /// 現在保持している予告の配列を参照で返す。
        const Container::VariableArray<Animation::GhostPoseSet>& GetScheduledPoses() const { return m_ScheduledPoses; }
        /// 履歴の記録件数、書き込み位置、経過時間を初期化し、保留中の記録と変換の書き換えを取り消す。
        void ClearHistory();

        /// 残像の子を破棄し、履歴を消去する。有効な状態で次に Tick するときに必要な段を作り直す。
        void DestroyGhosts();
        /// 現存する残像の子 Entity を数える。非表示の子も含む。
        uint32_t GetActiveGhostCount() const;
        /// 現在の LOD 計画に含まれる本体と全段の三角形数の見積もりを返す。
        uint64_t GetPlannedTriangleCount() const { return m_LodPlan.TotalTriangles; }

        /// 予算内に収まる残像の段数を返す。
        uint32_t GetPlannedGhostCount() const { return m_LodPlan.StageCount; }
        /// 直前の TickGhosts で姿勢を渡して表示した残像の段数を返す。
        uint32_t GetVisibleGhostCount() const { return m_VisibleGhostCount; }
        /// 直前の TickGhosts で表示した残像と本体の三角形数の見積もりを返す。
        uint64_t GetVisibleTriangleCount() const { return m_VisibleTriangleCount; }

        /// 0 始まりの段番号から子 Entity のオブジェクト ID を返す。対象がなければ 0 を返す。
        uint64_t GetGhostEntityId(uint32_t index) const;
        /// 0 始まりの段番号から子のスキンを探す。対象がないか破棄待ちなら nullptr を返す。
        SkinnedMeshComponent* FindGhostMesh(uint32_t index) const;

        /// 本体分を差し引いた予算で段数を決め、後続段の最粗 LOD 分を確保しながら各段に収まる最細 LOD を選ぶ。
        /// @param ownerTriangles 本体の三角形数の見積もり。
        /// @param lodTriangles 各 LOD の三角形数。最も細かい LOD から最も粗い LOD の順。
        /// @param fallbackTriangles LOD 別の三角形数が空の場合に使う、残像一段あたりの三角形数。
        /// @param requestedStages 希望する残像の段数。kMaxGhostPoseStages を上限とする。
        /// @param budget 本体と残像に割り当てる三角形の合計予算。
        /// @return 採用した段数、各段の LOD と三角形数、および本体を含めた合計。合計には予算を超えた本体分も含む。
        static GhostLodPlan PlanGhostLods(uint64_t ownerTriangles, Container::Span<const uint32_t> lodTriangles,
                                          uint64_t fallbackTriangles, uint32_t requestedStages, uint64_t budget);

    protected:
        void OnEcsRowDetaching() override;
        void OnRemovingFromOwnerOutsideWorld() override;

        // 姿勢と変換の取得方式。
        PROPERTY(GhostPoseMode, Mode)
        // ClipTimes と History の希望段数。Scheduled の希望段数は予告の件数で決まる。
        PROPERTY(uint32_t, StageCount)
        // ClipTimes で使うクリップ名。空欄または該当する名前がなければ本体のクリップを使う。
        PROPERTY(Container::String, ClipName)
        // ClipTimes の標本化開始時刻（秒）。
        PROPERTY(float, ClipStartSeconds)
        // ClipTimes の標本化終了時刻（秒）。負値はクリップ末尾を表す。
        PROPERTY(float, ClipEndSeconds)
        // ClipTimes で段間の時刻を配分する無次元の指数。1 は等間隔。
        PROPERTY(float, TimeDistributionExponent)
        // History の記録間隔（秒）。記録時は 1/240 秒を下限とする。
        PROPERTY(float, HistoryIntervalSeconds)
        // ClipTimes と History の先頭段の不透明度（0 が透明、1 が不透明）。
        PROPERTY(float, OpacityNear)
        // ClipTimes と History で複数段あるときの末尾段の不透明度（0 が透明、1 が不透明）。
        PROPERTY(float, OpacityFar)
        // ClipTimes と History で不透明度を補間する無次元の指数。1 は線形補間。
        PROPERTY(float, OpacityCurveExponent)
        // 本体と残像の LOD 計画に使う合計予算（三角形の個数）。
        PROPERTY(uint32_t, TriangleBudget)

    private:
        struct CachedPoseContext
        {
            Container::TSharedPtr<AnimationClipResource> Clip;
            Animation::SkeletalPoseContext Context;
        };

        struct HistorySample
        {
            Animation::LocalPose Pose;
            Math::Transform WorldTransform;
        };

        struct GhostStage
        {
            Entity* Child = nullptr;
            uint64_t ChildSerial = 0;
            uint64_t MeshComponentId = 0;
        };

        struct GhostPlacement
        {
            Math::Transform WorldTransform;
            bool bHasTarget = false;
        };

        void SetDefaults();
        Entity* FindGhostEntity(uint32_t index) const;
        void RemoveGhost(World* world, uint32_t index, Entity* detachedOwner = nullptr);
        SkinnedMeshComponent* CreateGhost(World& world, const SkinnedMeshComponent& source,
                                           Rendering::MaterialHandle material, uint32_t index);
        bool SamplePose(const Container::TSharedPtr<AnimationClipResource>& clip, float timeSeconds,
                        const SkeletonResource& skeleton, const SkinnedMeshResource& mesh,
                        const Math::Matrix4x4& meshTransform);

        /// PoseFinalize で持ち主の姿勢と、その時点のワールド変換を履歴に積む。
        void CaptureHistory();
        /// PostPhysics で残像を置き直し、今フレームに積んだ履歴を物理後の持ち主の変換に書き換える。
        void PlaceGhostsAfterMovement();

        // 子の番地と通し番号で Entity を引き、子の中でメッシュの Component ID を照合する。
        // 子のポインタは番地の比較にだけ使う。空の段ではポインタは null、番号と ID は 0。
        Container::FixedArray<GhostStage, kMaxGhostPoseStages> m_GhostStages{};
        Container::FixedArray<GhostPlacement, kMaxGhostPoseStages> m_GhostPlacements{};
        uint64_t m_PlacementTickSerial = 0;
        Container::TSharedPtr<SkeletalAssetResource> m_SkeletalAsset;
        Container::VariableArray<CachedPoseContext> m_PoseContexts;
        Animation::LocalPose m_LocalPose;
        Container::FixedArray<HistorySample, kMaxGhostPoseStages> m_History{};
        uint32_t m_NextHistoryIndex = 0;
        // 上限と同じ番号は、PostPhysics で書き換える枠がないことを表す。
        uint32_t m_CapturedHistoryIndex = kMaxGhostPoseStages;
        uint64_t m_CapturedHistoryTickSerial = 0;
        uint32_t m_HistoryCount = 0;
        uint32_t m_PreviousStageCount = 0;
        float m_HistoryElapsedSeconds = 0.0f;
        Container::VariableArray<Animation::GhostPoseSet> m_ScheduledPoses;
        GhostLodPlan m_LodPlan;
        uint32_t m_VisibleGhostCount = 0;
        uint64_t m_VisibleTriangleCount = 0;
        uint64_t m_PreviousTickSerial = 0;
        uint64_t m_HistoryTickSerial = 0;
        Container::VariableArray<Rendering::MaterialHandle> m_SourceMaterials;
        Container::FixedArray<float, Rendering::ShadingParamCount> m_SourceShadingParams =
            Container::FixedArray<float, Rendering::ShadingParamCount>(0.0f);
        Rendering::SkinnedMeshHandle m_MaterialMesh;
        GhostPoseMode m_AppliedMode = GhostPoseMode::ClipTimes;
        bool m_bPreviousTickSerialValid = false;
        bool m_bCaptureHistory = false;
        bool m_bUsedWorldTransforms = false;
        bool m_bWarnedHistoryPoseFailure = false;
        bool m_bWarnedCreateFailure = false;
        bool m_bWarnedMissingClip = false;
        bool m_bWarnedPoseFailure = false;
    };
} // namespace NorvesLib::Core::Component
