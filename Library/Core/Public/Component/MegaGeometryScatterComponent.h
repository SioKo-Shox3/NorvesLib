#pragma once

/**
 * @file MegaGeometryScatterComponent.h
 * @brief MegaGeometry の散布の Object と軽い実体の行（設計 1.11）
 *
 * - 散布は 1 つの Component（Object）で、個々の実体は Object を持たない軽い行（EcsMegaInstanceColumns）にする。
 *   Entity の数は本数によらない。エディタと保存に見えるのは、メッシュ・種・本数などの引数だけで、個々の値は保存しない。
 * - 入力の番号 i を安定した識別子とする。入力の番号 → 行の表を持ち、UpdateInstances は入力の番号を指す（格納の順とは独立）。
 * - 行は既定では入力の位置の Morton 順に作り、席は連続した範囲の組（塊）から先頭の順に取る。範囲が空間的にまとまる。
 *   Input 順を指定すると行は入力の順になり、呼び手が連続した入力と範囲の対応を決められる。
 * - 作成・所有者の変換とメッシュの反映・解放は、EcsWorld の仕事の列（EcsMassWork.h）が 1 フレームの行数と時間の予算で
 *   範囲（またはチャンク）ごとに分けて進める。列は World の LateTick の段の系（LateTick.MassWork）が毎フレーム回す。
 *   - 作成: SetInstances は席の塊とチャンクの組を予約するだけで、行は範囲ごとに作る。範囲の全行を作って書いてから、その範囲を公開する。
 *   - 反映: 所有者のワールド変換や輪郭のタグ、メッシュ、影が変わると版を進め、範囲ごとに全行を書き直してから公開し直す。
 *     範囲ごとに行を書いたときの輪郭のタグを記録する。書き直しを待つ間は、1 本だけ再表示しても範囲全体を再公開しても、
 *     タグを含めて前の版の値で描く。
 *     メッシュの表も版ごとに持ち、範囲は書いたときの表を指す（書き直すまでは前の表のメッシュで描き、どの範囲も指さなくなった表を捨てる）。
 *   - 解放: 破棄（World の木から外れる）と入力の与え直しでは、公開中の proxy をすぐ全部取り下げ（持ち主がこの直後にメッシュを
 *     返しても描画が古いメッシュを読まない）、行の削除はチャンク 1 つずつ予算で分ける。全行を消したら塊とチャンクの組を返す。
 *     行の削除の後始末は列が持つので、Component が先に消えても続く。
 *     散布の番号（proxy の鍵）は席を予約するたびに列から新しく取るので、与え直した入力の proxy と解放中の前の行は鍵で区別できる。
 * - Active と可視は範囲の印で切り替える（印を変えた範囲だけを公開・取り下げる）。
 * - 入力ごとの色味（RGBA8）と個体差の種を行と proxy に運ぶ。種が 0 なら散布の種と入力の番号から決める。
 * - 1 本の非表示は入力の値と別の印で持ち、対象の行と proxy だけを変える（範囲の全行は書き直さない）。
 *   作成待ちや書き直し待ちでも印を保持し、範囲を公開し直した後も隠したままにする。
 * - 行は散布ごとのチャンクの組（EcsWorld::AcquireChunkGroup）のアーキタイプに入れ、ほかの散布や行とチャンクを共有しない。
 * - メッシュは表で持ち、入力ごとに表の番号（MeshIndex）を選ぶ。1 つの散布に種類の違うメッシュを混ぜられる。
 * - 検査 MASS_RANGES: 公開中の範囲は全行がそろっている（行が生きていて、描ける全行の proxy が行と範囲の値に一致する）、
 *   公開していない範囲・解放した範囲の proxy は無い、を毎フレーム（仕事の無いフレームは 60 回に 1 回）突き合わせる。
 *
 * GameThread の並列の段の外で触る。行の作成は World の木に付いている間だけ行い、付く前に与えた入力は付いたときに作る。
 * SceneView の付け替えは、まだ自動では反映しない（入力を与え直すと反映される）。
 */

#include "Component/Component.h"
#include "Container/Containers.h"
#include "Ecs/EcsMassWork.h"
#include "Ecs/EcsTypes.h"
#include "Math/Quaternion.h"
#include "Math/Transform.h"
#include "Math/Vector3.h"
#include "Rendering/HighlightTag.h"
#include "Rendering/MegaGeometry/MegaGeometryTypes.h"
#include "Rendering/SceneProxy.h"

#include <cstdint>

namespace NorvesLib::Core
{
    class World;
}

namespace NorvesLib::Core::Rendering
{
    class SceneView;
}

namespace NorvesLib::Core::Component
{
    /// 散布の 1 個の入力（所有者の Entity からの局所の変換と、メッシュの表の番号）
    struct MegaScatterInstance
    {
        Math::Vector3 Position;
        Math::Quaternion Rotation;
        Math::Vector3 Scale;
        uint32_t MeshIndex = 0;
        /// 色味（RGBA8。R が下位 8 bit、G・B・A の順。GLSL の unpackUnorm4x8 と同じ並び）。白は色を変えない
        uint32_t Tint = 0xFFFFFFFFu;
        /// 個体差の種。0 なら散布の種と入力の番号から既定の種を決める
        uint32_t VariationSeed = 0;
    };

    /// 入力から行を作る順
    enum class MegaScatterRowOrder : uint8_t
    {
        Morton,
        Input
    };

    /// SetInstances の行の並べ方と範囲の初期の印
    struct MegaScatterLayout
    {
        MegaScatterRowOrder Order = MegaScatterRowOrder::Morton;
        /// 席を予約したときの範囲の Active の印（false なら SetRangeActive で立てるまで描かない）
        bool bRangesStartActive = true;
    };

    class MegaGeometryScatterComponent : public Component
    {
        REFLECTION_CLASS(MegaGeometryScatterComponent, Component)

    public:
        /// 1 つの範囲の行（席）の数
        static constexpr uint32_t kRangeRows = 64;
        static constexpr uint32_t kInvalidIndex = 0xFFFFFFFFu;
        /// 散布の仕事の列を回す系の名前（World の LateTick の段）
        static constexpr const char *kMassWorkSystemName = "LateTick.MassWork";

        MegaGeometryScatterComponent();
        explicit MegaGeometryScatterComponent(const FieldInitializer *initializer);
        explicit MegaGeometryScatterComponent(const IUnknown *sourceObject);
        virtual ~MegaGeometryScatterComponent();

        void Finalize() override;
        void Enable() override;
        void Disable() override;

        /// メッシュを 1 つにする（全入力が表の 0 番を使う）
        void SetMegaMeshHandle(Rendering::MegaGeometry::MegaMeshHandle handle);
        /// メッシュの表を与え直す。入力の MeshIndex が表の外・無効なメッシュの行は描かない
        void SetMegaMeshHandles(Container::Span<const Rendering::MegaGeometry::MegaMeshHandle> handles);
        Rendering::MegaGeometry::MegaMeshHandle GetMegaMeshHandle() const { return MegaMeshHandleValue.Get(); }
        void SetCastShadow(bool bCastShadow);
        void SetSkyMapProxy(bool bSkyMapProxy);
        void SetVisible(bool bVisible);
        bool IsVisible() const { return bVisible.Get(); }
        /// 配置の種（保存する引数。値は使う側が決める）
        void SetSeed(uint32_t seed);
        uint32_t GetSeed() const { return Seed.Get(); }
        /// 散布の種と入力の番号から決定的な個体差の種を作る
        static uint32_t DefaultVariationSeed(uint32_t scatterSeed, uint32_t inputIndex);
        /// 入力の色味（入力の外は白）
        uint32_t GetInstanceTint(uint32_t inputIndex) const;
        /// 入力の個体差の種（0 の指定は既定の種に解決する。入力の外は 0）
        uint32_t GetInstanceVariationSeed(uint32_t inputIndex) const;
        /// 入力の値を変えずに 1 本を隠す。GameThread の並列の段の外で呼ぶ（入力の外は false）
        bool SetInstanceHidden(uint32_t inputIndex, bool bHidden);
        /// 1 本の非表示の印（入力の外は false）
        bool IsInstanceHidden(uint32_t inputIndex) const;

        /**
         * @brief 入力を与え直す。前の行と範囲は解放し（行の削除は予算で分ける）、入力の Morton 順に席の塊を予約する。
         *        行は仕事の列が範囲ごとに作り、範囲の全行を作ってから公開する
         * @return 予約できた（または World の木に付く前で、付いたときに作る）なら true
         */
        bool SetInstances(Container::Span<const MegaScatterInstance> instances);

        /// 指定した行順で席の塊を予約し、範囲の Active の印を初期化する。World の木に付く前の指定も保持する
        bool SetInstances(Container::Span<const MegaScatterInstance> instances, const MegaScatterLayout &layout);

        /**
         * @brief 入力の番号 first から values の数だけ値を書き換え、書いた行を含む範囲を範囲ごとに公開し直す
         *        （書き直しを待っている範囲は、範囲の全行を今の版で書き直してから公開する）。まだ作っていない行は作るときに使う
         * @return 範囲が入力の外なら false で、何もしない
         */
        bool UpdateInstances(uint32_t first, Container::Span<const MegaScatterInstance> values);

        /// 範囲の Active の印。外した範囲は描かない
        bool SetRangeActive(uint32_t range, bool bActive);
        /// 範囲の可視の印。外した範囲は描かない
        bool SetRangeVisible(uint32_t range, bool bVisible);
        /// 範囲の Active の印（範囲の外は false）
        bool IsRangeActive(uint32_t range) const;
        /// 範囲の可視の印（範囲の外は false）
        bool IsRangeVisible(uint32_t range) const;
        /// 範囲を公開しているか（範囲の外は false）
        bool IsRangePublished(uint32_t range) const;

        /// 入力の数
        uint32_t GetInstanceCount() const { return static_cast<uint32_t>(m_Instances.size()); }
        /// 作った行の数（作成の途中は入力の数より少ない）
        uint32_t GetRowCount() const { return m_CreatedRows; }
        /// 範囲の数（席の塊を予約した時点で決まる）
        uint32_t GetRangeCount() const { return static_cast<uint32_t>(m_Ranges.size()); }
        /// 公開している範囲の数
        uint32_t GetPublishedRangeCount() const;
        /// 作成か書き直しが残っているか（false なら、全範囲が今の入力・所有者・メッシュの値で公開の状態にある）
        bool HasPendingWork() const;
        /// 入力の番号の行（行が無ければ null）
        Ecs::EcsEntity GetInstanceRow(uint32_t inputIndex) const;
        /// 入力の番号の行が属する範囲（行が無ければ kInvalidIndex）
        uint32_t GetInstanceRange(uint32_t inputIndex) const;
        /// proxy の鍵に使う散布の番号（席を予約したときに決まる）
        uint32_t GetBatchId() const { return m_BatchId; }
        /// 行を入れたチャンクの組（行が無ければ 0）
        uint32_t GetChunkGroup() const { return m_ChunkGroup; }

    protected:
        void OnEcsRowAttached() override;
        void OnEcsRowDetaching() override;

        PROPERTY(Rendering::MegaGeometry::MegaMeshHandle, MegaMeshHandleValue)
        PROPERTY(bool, bCastShadow)
        PROPERTY(bool, bSkyMapProxy)
        PROPERTY(bool, bVisible)
        PROPERTY(uint32_t, Seed)
        /// 本数（保存する引数）
        PROPERTY(uint32_t, InstanceCount)

    private:
        /// メッシュの表の 1 つの版（入力の MeshIndex が指す）
        struct MeshTable
        {
            uint32_t Generation = 0;
            /// この表を指している範囲の数
            uint32_t Ranges = 0;
            Container::VariableArray<Rendering::MegaGeometry::MegaMeshHandle> Handles;
        };

        /// 散布の範囲（席の表の範囲 1 つと、格納の順で連続した行）
        struct ScatterRange
        {
            uint32_t TableRange = 0;
            uint32_t FirstRow = 0;
            uint32_t RowCount = 0;
            /// 行に書いた値の版（m_ContentVersion と違えば書き直しを待っている）
            uint32_t WrittenVersion = 0;
            /// 行を書いたときのメッシュの表の世代（作っていない範囲は 0）
            uint32_t MeshGeneration = 0;
            /// 範囲の全行を書いたときの所有者の輪郭のタグ
            Rendering::HighlightTag Highlight = Rendering::HighlightTag::None;
            bool bCreated = false;
            bool bActive = true;
            bool bVisible = true;
            bool bPublished = false;
        };

        /// 仕事の列の項目（Component の寿命の間だけ列に載る）
        class MassWork final : public Ecs::IEcsMassWork
        {
        public:
            explicit MassWork(MegaGeometryScatterComponent &owner) : m_Owner(owner) {}
            void PollMassWork() override;
            bool HasMassWork() const override;
            void StepMassWork(Ecs::EcsMassBudgetCursor &cursor) override;
            void AuditMassWork(Ecs::EcsMassAudit &audit) const override;

        private:
            MegaGeometryScatterComponent &m_Owner;
        };

        World *ResolveWorld() const;
        bool BeginRows(World &world);
        void ReleaseRows();
        void CreateNextRange(Ecs::EcsMassBudgetCursor &cursor);
        void RewriteNextStaleRange(Ecs::EcsMassBudgetCursor &cursor);
        /// 範囲の全行を今の版で書き直す（公開はしない）
        void RewriteRange(uint32_t range);
        void BumpContentVersion();
        void WriteRow(Ecs::EcsWorld &ecs, uint32_t row);
        /// 行の proxy を、範囲が指すメッシュの表（meshes。null なら描けない）で作る
        bool BuildProxy(const Ecs::EcsWorld &ecs, uint32_t row, const MeshTable *meshes,
                        Rendering::MegaGeometryProxy &outProxy) const;
        /// 世代のメッシュの表（無ければ null）
        const MeshTable *FindMeshTable(uint32_t generation) const;
        /// 今のメッシュの表に描けるメッシュがあるか
        bool HasCurrentMeshes() const;
        /// 範囲が今のメッシュの表を指すようにし、どの範囲も指さなくなった前の表を捨てる
        void BindRangeMeshTable(ScatterRange &range);
        /// 範囲を全部捨てた後に、今の表だけを残す
        void ResetMeshTables();
        bool ShouldPublish(const ScatterRange &range) const;
        /// 印と状態に合わせて範囲を公開・取り下げる。bRepublish なら公開中の範囲も公開し直す。作っていない範囲は何もしない
        void ReflectRange(uint32_t range, bool bRepublish);
        /// 1 行を範囲が指すメッシュの表で公開し、描けなければ前の proxy も外す
        void PublishRowProxy(Rendering::SceneView& view, Ecs::EcsWorld& ecs, uint32_t row,
                             const MeshTable* meshes, bool bFullSync);
        void ReflectAllRanges(bool bRepublish);
        void Audit(Ecs::EcsMassAudit &audit) const;

        /// 入力（入力の番号の順）
        Container::VariableArray<MegaScatterInstance> m_Instances;
        /// 入力の番号ごとの非表示の印（入力を与え直すと全て外す）
        Container::VariableArray<uint8_t> m_InputHidden;
        /// 行の並べ方と範囲の初期の印（World の木に付いたときも使う）
        MegaScatterLayout m_Layout;
        /// メッシュの表の版（末尾が今の表。前の表は、書き直しを待つ範囲が指している間だけ残る）
        Container::VariableArray<MeshTable> m_MeshTables;
        uint32_t m_NextMeshGeneration = 1;
        /// 行（格納の順 = 指定した行順 = 席の順）。作っていない行は null
        Container::VariableArray<Ecs::EcsEntity> m_Rows;
        /// 格納の順 → 入力の番号
        Container::VariableArray<uint32_t> m_RowToInput;
        /// 入力の番号 → 格納の順
        Container::VariableArray<uint32_t> m_InputToRow;
        Container::VariableArray<ScatterRange> m_Ranges;
        /// 行を作る World（行を消すまで持つ）
        World *m_pRowWorld = nullptr;
        /// 席の表の塊
        uint32_t m_Block = 0xFFFFFFFFu;
        uint32_t m_BatchId = 0;
        /// 行のチャンクの組とアーキタイプ（この散布の行だけが入る）
        uint32_t m_ChunkGroup = 0;
        Ecs::EcsArchetypeId m_Archetype = Ecs::kInvalidEcsArchetype;
        /// 作った範囲・行の数（範囲は先頭から順に作る）
        uint32_t m_CreatedRanges = 0;
        uint32_t m_CreatedRows = 0;
        /// 作成に失敗した（残りの範囲は作らない）
        bool m_bCreateFailed = false;
        /// 予約した範囲の外の席を持つ行の数（作成の後にまとめて警告する）
        uint32_t m_RangeMismatches = 0;
        /// 席を予約したときの列の Run の回数（作成にかかったフレームの数をログに出す）
        uint64_t m_CreateStartRun = 0;
        /// 行に書く値の版と、書き直しを待っている作った範囲の数、次に探す範囲
        uint32_t m_ContentVersion = 1;
        uint32_t m_StaleRanges = 0;
        uint32_t m_RewriteCursor = 0;
        /// 行に書いている所有者のワールドの変換（Poll が変化を見つけたら替えて版を進める）
        Math::Transform m_OwnerWorld;
        /// 範囲を作成・書き直すときに使う所有者の最新の輪郭のタグ。公開時は範囲に記録したタグを使う
        Rendering::HighlightTag m_OwnerHighlight = Rendering::HighlightTag::None;
        MassWork m_MassWork{*this};
        /// 仕事の列に載っているか
        bool m_bMassWorkRegistered = false;
    };

} // namespace NorvesLib::Core::Component
