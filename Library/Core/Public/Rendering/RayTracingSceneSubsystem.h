#pragma once

#include "RHI/IAccelerationStructure.h"
#include "Rendering/FramePacket.h"
#include "Container/PointerTypes.h"
#include "Container/UnorderedMap.h"
#include "Debug/DebugConfig.h"

#include <cstdint>

namespace NorvesLib::RHI
{
    class ICommandList;
}

namespace NorvesLib::Core::Rendering
{
    class TextureResources;
    class MeshResources;
    class MaterialResources;
    class MegaGeometryResources;
    class MegaGeometryMirror;
    class SkinnedRtStore;
    class SkinnedMeshResources;
    class ShaderManager;

    /** @brief RenderThread でスキンの変形と BLAS の記録に使うサービス */
    struct RayTracingSkinnedBuildContext
    {
        SkinnedMeshResources* SkinnedMeshes = nullptr;
        ShaderManager* Shaders = nullptr;
        uint32_t InFlightFrameIndex = 0;
    };

    /** @brief スキンの BLAS の構築方針。既定では使うたびに作り直す */
    struct RayTracingSkinnedBlasPolicy
    {
        bool bRefit = false;
        // リフィットを使う場合も、同じ BLAS の使用回数がこの間隔に達するたびに構築する。
        uint32_t RebuildIntervalFrames = 8;
    };

    /**
     * @brief TLAS に入れるインスタンス（描画コマンドから作るメッシュと MegaGeometry の全部）を選ぶ規則
     *
     * カメラ（メインカメラの位置）からインスタンスの境界の球の表面までの距離が、その球の半径で決まる範囲
     * （RayTracingSelectRangeMeters）以内のものを、近い順に RayTracingSelectMaxInstances 本まで入れる。
     * メッシュと MegaGeometry を区別せずに同じ規則で選ぶ。
     * 共有の TLAS は RT の影・RTGI・DDGI・パストレーサーが使うので、外れたインスタンスはどれからも見えない。
     */
    inline constexpr float RayTracingSelectRadiusMeters = 120.0f;
    inline constexpr uint32_t RayTracingSelectMaxInstances = 65536u;
    /** @brief 大きな物を入れる距離の上限（RTGI の光線の最長。LightingPass の RTGI_RAY_MAXIMUM_DISTANCE と同じ 10 km） */
    inline constexpr float RayTracingSelectFarRadiusMeters = 10000.0f;
    /**
     * @brief 大きな物を入れる距離の、境界の球の半径に対する比
     *
     * 半径 r の球は r × 30 の距離で見込む角の半分が約 1.9° になる。地形の DEM の区画（500 m 四方、半径約 360 m）は
     * 光線の届く 10 km まで入り、岩（半径 10 m 程度）は 300 m まで入る。空の遮蔽と照り返しで効くのは見込む角の大きな物
     */
    inline constexpr float RayTracingSelectSizeRatio = 30.0f;

    /**
     * @brief 境界の球の半径から、TLAS に入れる距離（球の表面まで）を決める
     *
     * 小さな物は RayTracingSelectRadiusMeters まで、大きな物は半径 × RayTracingSelectSizeRatio
     * （RayTracingSelectFarRadiusMeters で頭打ち）まで。半径が有限でなければ RayTracingSelectRadiusMeters
     */
    inline float RayTracingSelectRangeMeters(float boundsRadius)
    {
        const float range = boundsRadius * RayTracingSelectSizeRatio;
        if (!(range > RayTracingSelectRadiusMeters))
        {
            return RayTracingSelectRadiusMeters;
        }
        return range < RayTracingSelectFarRadiusMeters ? range : RayTracingSelectFarRadiusMeters;
    }

    /**
     * @brief FramePacketの描画スナップショットから加速構造を管理
     *
     * GameThreadではDrawCommandからgeometryとtransformをコピーし、
     * RenderThreadではFramePacketだけを使ってBLAS/TLAS buildを記録します。
     */
    class RayTracingSceneSubsystem
    {
    public:
        RayTracingSceneSubsystem();
        ~RayTracingSceneSubsystem();

        RayTracingSceneSubsystem(const RayTracingSceneSubsystem&) = delete;
        RayTracingSceneSubsystem& operator=(const RayTracingSceneSubsystem&) = delete;

        /**
         * @brief DrawスナップショットからFramePacketのレイトレーシングシーンを構築
         * @param meshResources DrawCommandのメッシュハンドルを解決するGPUメッシュリソース
         * @param packet 構築元および出力先のフレームスナップショット
         * @param materialResources DrawCommandのマテリアル値を解決するリソース
         * @param megaGeometryResources MegaGeometry（岩・小屋など）のLOD0を解決するリソース。nullなら含めない
         *        （差分の同期では RenderThread が AppendMegaGeometryInstancesFromMirror で足すので null を渡す）。
         *        null でなければ、メッシュと MegaGeometry の全部に TLAS に入れる規則を当てる。null なら規則を当てず、
         *        RenderThread の AppendMegaGeometryInstancesFromMirror がメッシュも含めて当てる
         * @param megaGeometryProxies MegaGeometry の proxy の配列。nullなら packet.Scene.MegaGeometryProxies を読む
         * @param meshProxies インスタンシング描画の物体IDの照合に使う MeshProxy の配列。nullなら packet.Scene.MeshProxies を読む
         *        （差分の同期ではパケットが全量を持たないので、GameThread の SceneView の配列を渡す）
         * @param bPathTracing 主ビューがパストレーサーなら true。主カメラの SequenceFrame が 0 以外のときだけ毛の平均色と粗さを使う。
         * @return 有効なスナップショットを構築できた場合true
         */
        bool BuildFrameSnapshot(const MeshResources* meshResources,
                                FramePacket& packet,
                                const MaterialResources* materialResources = nullptr,
                                const MegaGeometryResources* megaGeometryResources = nullptr,
                                const Container::VariableArray<MegaGeometryProxy>* megaGeometryProxies = nullptr,
                                const Container::VariableArray<MeshProxy>* meshProxies = nullptr,
                                bool bPathTracing = false);

        /**
         * @brief MegaGeometry（岩・小屋など）のインスタンスを、パケットのレイトレーシングシーンの末尾へ足す（全量の同期）
         * @param meshResources パケットにすでにあるメッシュのインスタンスの境界（ローカルの AABB）を引くリソース
         * @param megaGeometryResources LOD0 を解決するリソース。nullなら何もしない
         * @param megaProxies 足す proxy の配列（全量）
         * @param packet 足し先のフレームスナップショット
         * @param bPathTracing 主ビューがパストレーサーなら true。主カメラの SequenceFrame が 0 以外のときだけ毛の平均色と粗さを使う。
         *
         * 全量の配列を毎回読む経路（--mega-scene-full-sync）。すでにあるメッシュのインスタンスと MegaGeometry を合わせて、
         * AppendMegaGeometryInstancesFromMirror と同じ規則で選ぶ（外れたメッシュのインスタンスはパケットから除く）。
         */
        void AppendMegaGeometryInstances(const MeshResources* meshResources,
                                         const MegaGeometryResources* megaGeometryResources,
                                         const Container::VariableArray<MegaGeometryProxy>& megaProxies,
                                         FramePacket& packet,
                                         bool bPathTracing = false);

        /**
         * @brief 差分の同期の MegaGeometry のインスタンスを、席ごとの配列から選んでパケットの末尾へ足す（RenderThread）
         * @param meshResources パケットにすでにあるメッシュのインスタンスの境界（ローカルの AABB）を引くリソース
         * @param megaGeometryResources LOD0 を解決するリソース。nullなら MegaGeometry は足さない（メッシュには規則を当てる）
         * @param mirror RenderThread の写し。NoteDrawn の後（前の変換が決まった後）に渡す
         * @param packet 足し先のフレームスナップショット（描くパケット）
         * @param bPathTracing 主ビューがパストレーサーなら true。主カメラの SequenceFrame が 0 以外のときだけ毛の平均色と粗さを使う。
         *
         * 席（SceneSlot）ごとの配列は、TLAS のインスタンスの入力（境界・変換・前の変換・マスク・物体 ID・メッシュ）を持ち、
         * 写しが前に見た版から数えた変わった席だけを直す（直せないときは作り直す）。変わらない席は写しを読まない。
         * GameThread が足したメッシュのインスタンスと合わせて規則（RayTracingSelectRadiusMeters・RayTracingSelectMaxInstances）
         * で選び、外れたメッシュのインスタンスはパケットから除き、選んだ席は席の入力とメッシュの GPU データからインスタンスを足す。
         * 連番のパストレーシングの前の値の持ち越しも、選んだ後のこの場所で当てる。BuildAccelerationStructures の前に呼ぶ。
         */
        void AppendMegaGeometryInstancesFromMirror(const MeshResources* meshResources,
                                                   const MegaGeometryResources* megaGeometryResources,
                                                   const MegaGeometryMirror& mirror,
                                                   FramePacket& packet,
                                                   bool bPathTracing = false);

        /**
         * @brief RenderThread でインスタンスの選別と並べ替えを終えた後、連番のパストレーサー用の草を足す。
         * 連番が終わったときや主ビューがパストレーサーでなくなったときも呼び、草のバッファとアトラスを手放す。
         */
        void AppendGrassPathTracingCards(RHI::IDevice& device, TextureResources& textures,
                                         FramePacket& packet, bool bPathTracing);

        /**
         * @brief FramePacket の幾何から BLAS を用意し、TLAS の Build・Update を RenderThread のコマンドリストへ記録する
         *
         * BLAS は幾何の鍵の表で共有し、その回に使わなかった BLAS は捨てる。まだ BLAS の無い幾何は、表が空の回
         * （起動直後・RT の物が無い回を挟んだシーンの切り替えの後）だけ全部を同期で作る。それ以外の回は、表に当たる物が
         * 1 つも無くても、連番の草を先頭に、ほかは出てきた順に予算（本数と三角形の数）に収まる分だけを記録して作り
         * （記録できなければ同期で作る）、残りの幾何を使うインスタンスはパケットから外して次の回へ回す
         * （残ったインスタンスの custom index は詰めた後の並びの番号）。
         * スキンはこの回の姿勢でワールド空間に変形し、BLAS の構築またはリフィットを記録する。
         * スキン用のサービスを使えない場合や記録に失敗した場合は、該当するスキンを TLAS から外す。
         * 記録した BLAS と TLAS は、提出できたフレームのものとして CommitRecordedFrame で確定するまで仮の扱いで、
         * 確定しないまま次の回に入るか AbortRecordedFrame を受けると取り消す（記録だけで GPU が作っていない物を使わない）。
         * @param device 加速構造を作成するRHIデバイス
         * @param commandList BLAS・TLAS の構築を記録するコマンドリスト
         * @param frameSlot FramePacketManagerのslot index
         * @param packet GameThreadが確定したシーンスナップショット
         * @param skinned スキン用のサービスと飛行中の枠。null の場合はスキンを外す
         * @return buildを記録できた場合true
         */
        bool BuildAccelerationStructures(RHI::DevicePtr device,
                                         RHI::ICommandList& commandList,
                                         uint32_t frameSlot,
                                         FramePacket& packet,
                                         const RayTracingSkinnedBuildContext* skinned = nullptr);

        /** @brief 次の記録に使うスキンの BLAS の構築方針を設定する（RenderThread） */
        void SetSkinnedBlasPolicy(const RayTracingSkinnedBlasPolicy& policy) { m_SkinnedBlasPolicy = policy; }
        [[nodiscard]] RayTracingSkinnedBlasPolicy GetSkinnedBlasPolicy() const { return m_SkinnedBlasPolicy; }

        /**
         * @brief 直前の BuildAccelerationStructures が記録した BLAS・TLAS を確定する（RenderThread）
         *
         * そのコマンドリストを提出できた後に呼ぶ。以後の回は記録した BLAS を表から使い、スロットの TLAS を前回の入力と照合する。
         */
        void CommitRecordedFrame();

        /**
         * @brief 直前の BuildAccelerationStructures が記録した BLAS・TLAS を取り消す（RenderThread）
         *
         * 提出に届かなかった（例外で抜けた・提出に失敗した）フレームで呼ぶ。記録して作った BLAS を表から消し、
         * そのフレームのスロットの TLAS の記録を忘れる（次の回に作り直す）。同期で作った BLAS は GPU が作り終えているので残す。
         * 確定も取り消しも無いものが残っていれば、次の BuildAccelerationStructures の頭でも同じように取り消す。
         */
        void AbortRecordedFrame();

        /** @brief サブシステムが保持するGPU資源を解放 */
        void Shutdown();

    private:
        // RenderThread は SequenceFrame ごとに、草の場を含む最初のパケットから板を作る。
        // 同じ番号の間は、板が空の場合や作成に失敗した場合も結果を保つ。
        struct GrassPathTracingCache
        {
            Container::TSharedPtr<const GrassFieldRenderData> Field;
            uint64_t ContentRevision = 0;
            uint64_t SequenceFrame = 0;
            RayTracingSceneInstanceSnapshot Instance;
        };
        GrassPathTracingCache m_GrassCards;

        struct BottomLevelCacheEntry
        {
            MeshDataHandle MeshHandle;
            RHI::BufferPtr SourceVertexBuffer;
            RHI::BufferPtr SourceIndexBuffer;
            uint64_t VertexBufferOffsetBytes = 0;
            uint64_t IndexBufferOffsetBytes = 0;
            uint64_t MegaMeshId = 0;
            uint32_t IndexOffset = 0;
            uint32_t IndexCount = 0;
            uint32_t VertexOffset = 0;
            uint32_t VertexCount = 0;
            uint32_t VertexStride = 0;
            bool bGeometryOpaque = true;
            RHI::BufferPtr VertexBuffer;
            RHI::BufferPtr IndexBuffer;
            RHI::AccelerationStructurePtr Structure;
            /** @brief 最後に使った BuildAccelerationStructures の回の番号（その回に使わなかった項目を掃除する） */
            uint64_t LastUsedSerial = 0;
        };

        /**
         * @brief BLAS のキャッシュの鍵（幾何が同じかの比較と同じ欄。バッファは指す先で比べる）
         *
         * メッシュ・元の頂点とインデックスのバッファと、その中の範囲・頂点の間隔・不透明かが全部同じなら同じ BLAS を使う。
         * バッファの指す先はキャッシュの項目が参照を持つので、項目のある間は別のバッファと取り違えない。
         */
        struct BottomLevelGeometryKey
        {
            uint64_t MeshHandleId = 0;
            const RHI::IBuffer* SourceVertexBuffer = nullptr;
            const RHI::IBuffer* SourceIndexBuffer = nullptr;
            uint64_t VertexBufferOffsetBytes = 0;
            uint64_t IndexBufferOffsetBytes = 0;
            uint64_t MegaMeshId = 0;
            uint32_t IndexOffset = 0;
            uint32_t IndexCount = 0;
            uint32_t VertexOffset = 0;
            uint32_t VertexCount = 0;
            uint32_t VertexStride = 0;
            bool bGeometryOpaque = true;

            bool operator==(const BottomLevelGeometryKey& other) const = default;
        };

        /** @brief BottomLevelGeometryKey のハッシュ（全部の欄を混ぜる） */
        struct BottomLevelGeometryKeyHash
        {
            size_t operator()(const BottomLevelGeometryKey& key) const;
        };

        /** @brief インスタンスの幾何から鍵を作る */
        static BottomLevelGeometryKey MakeBottomLevelGeometryKey(const RayTracingSceneInstanceSnapshot& instance);

        /**
         * @brief インスタンスの幾何の BLAS の項目（入力のバッファと空の加速構造）と、その構築の記述を作る
         * @return 入力のバッファか加速構造を作れなければ false
         */
        static bool PrepareBottomLevelBuild(RHI::IDevice& device,
                                            const RayTracingSceneInstanceSnapshot& instance,
                                            BottomLevelCacheEntry& outEntry,
                                            RHI::AccelerationStructureBuildDesc& outBuild);

        /** @brief 同じ BLAS を使う別の物体も区別する、フレームをまたぐインスタンスの鍵 */
        struct TopLevelInstanceKey
        {
            uint64_t ObjectId = 0;
            uint32_t ObjectInstanceIndex = 0;

            bool operator==(const TopLevelInstanceKey&) const = default;
        };

        /**
         * @brief フレームのスロットごとの TLAS と、最後に記録したインスタンスの入力
         *
         * Instances は最後に Build / Update を記録したときのインスタンス（選んだ集合と並び・変換・マスク・customIndex・
         * BLAS）。次にその slot で描くフレームの入力が全部一致すれば Update を記録しない。BLAS の参照を持つので、
         * 準備完了で増えた・交換で作り直した BLAS は別の参照になり、一致しない。
         * Keys は各席の物体を区別し、顔ぶれか並びが替わったら件数が同じでも Build にする。
         */
        struct TopLevelCacheEntry
        {
            RHI::AccelerationStructurePtr Structure;
            Container::VariableArray<TopLevelInstanceKey> Keys;
            Container::VariableArray<RHI::AccelerationStructureInstanceDesc> Instances;
        };

        /** @brief TLAS の記録の内訳（RT_SCENE update_skipped= に出す。出したら 0 に戻す） */
        struct TopLevelUpdateStats
        {
            uint32_t Frames = 0;
            uint32_t Skipped = 0; // 入力が slot の前回と一致して Update を記録しなかった
            uint32_t Updated = 0; // 同じ席の同じ物体の変換だけが変わり Update を記録した
            uint32_t Built = 0;   // 作り直して Build を記録した
            uint32_t LastInstances = 0;
        };

        /** @brief 2 つの TLAS のインスタンスの入力が一致するか（BLAS は参照、変換は指定時だけビットで比べる） */
        static bool SameTopLevelInstances(
            const Container::VariableArray<RHI::AccelerationStructureInstanceDesc>& lhs,
            const Container::VariableArray<RHI::AccelerationStructureInstanceDesc>& rhs,
            bool bCompareTransforms);

        /** @brief TLAS の記録の内訳を出す（最初と、120 フレームごと。bFlush なら出していない残りを出す） */
        void LogTopLevelUpdates(bool bFlush);

        /**
         * @brief 席ごとの MegaGeometry の TLAS のインスタンスの入力
         *
         * 席が変わったときだけ写しの proxy から作る。メッシュに属する値（頂点・インデックス・材質）は持たず、
         * フレームごとにメッシュの GPU データ（GPU への書き込みの完了で変わる）から足す。
         */
        struct MegaSlotEntry
        {
            /** @brief 境界の球（ワールド）の中心 xyz + 半径。境界が無い proxy は変換の並進と半径 0 */
            float BoundsSphere[4] = {};
            /** @brief TLAS のインスタンスの変換（3x4）と、前の変換（bHasPreviousTransform のときだけ使う） */
            float Transform[12] = {};
            float PreviousTransform[12] = {};
            uint64_t ObjectId = 0;
            MegaGeometry::MegaMeshHandle MegaMeshHandle;
            uint8_t Mask = 0;
            bool bHasPreviousTransform = false;
            /** @brief BoundsSphere がメッシュ全体の境界を写した球（false は proxy の境界の代わり。メッシュが届いたら直す） */
            bool bMeshBounds = false;
            /** @brief proxy があり、描けて（IsValid）、変換が有限 */
            bool bUsable = false;
        };

        /** @brief 規則で選んだ結果（RT_SCENE に出す） */
        struct SelectionStats
        {
            uint32_t Instances = 0;    // TLAS に入れたインスタンスの合計
            uint32_t MeshInstances = 0;
            uint32_t MegaInstances = 0;
            uint32_t Candidates = 0;   // 選ぶ対象のインスタンスの数（メッシュと MegaGeometry）
            uint32_t OutOfRange = 0;   // 距離で外れた数
            uint32_t Far = 0;          // 距離が RayTracingSelectRadiusMeters を超えるが大きさで入る候補の数
            float FarthestMeters = 0.0f; // 入る候補の中で最も遠い距離（球の表面まで）
            uint32_t OverLimit = 0;    // 上限で外れた数
            uint32_t NotReady = 0;     // 選んだがメッシュの GPU データがまだ使えない数
            uint32_t PatchedSlots = 0; // 席ごとの配列を直した席の数（作り直したときは全部）
            bool bRebuilt = false;
        };

        /** @brief 選ぶ候補（境界の球の表面までの距離と、並びの番号） */
        struct SelectCandidate
        {
            float Distance = 0.0f;
            uint32_t Index = 0;
        };

        /**
         * @brief 候補から規則で選ぶ
         * @param candidates 距離が半径以内の候補。近い順に budget 個（同じ距離は番号の小さい方）を、番号の昇順で残す
         * @param budget 入れられる数
         * @return 上限で外れた数
         */
        static uint32_t SelectNearest(Container::VariableArray<SelectCandidate>& candidates, uint32_t budget);

        /** @brief 境界の球の表面までの距離が半径以内なら候補に入れる（外れたら OutOfRange を数える） */
        static void ConsiderCandidate(const float origin[3],
                                      bool bHasOrigin,
                                      const float sphere[4],
                                      uint32_t index,
                                      Container::VariableArray<SelectCandidate>& candidates,
                                      SelectionStats& stats);

        /** @brief パケットの先頭 meshCount 個（メッシュのインスタンス）を候補に入れる。番号はパケットの並び */
        static void CollectMeshCandidates(const MeshResources* meshResources,
                                          const FramePacket& packet,
                                          uint32_t meshCount,
                                          const float origin[3],
                                          bool bHasOrigin,
                                          Container::VariableArray<SelectCandidate>& candidates,
                                          SelectionStats& stats);

        /**
         * @brief 選んだメッシュのインスタンスだけをパケットの先頭に詰めて残す（並びを保ち、customIndex を振り直す）
         * @param candidates SelectNearest の結果（番号の昇順）。meshCount 未満の番号がメッシュ
         */
        static void KeepSelectedMeshInstances(FramePacket& packet,
                                              const Container::VariableArray<SelectCandidate>& candidates,
                                              uint32_t meshCount);

        /**
         * @brief proxy から席の入力を作る（使えない proxy は bUsable が false）
         * @param localBounds proxy のメッシュ全体の境界の球（ローカル）。null なら proxy の WorldBounds で選ぶ範囲を測る
         */
        static void MakeMegaSlotEntry(const MegaGeometryProxy* proxy,
                                      const BoundingSphere* localBounds,
                                      MegaSlotEntry& entry);

        /** @brief 席の入力とメッシュの GPU データから、インスタンスをパケットの末尾へ足す */
        static void AppendMegaInstance(const MegaGeometry::MegaMeshGPUData& gpuData,
                                       const MegaSlotEntry& entry,
                                       FramePacket& packet,
                                       bool bPathTracing);

        /** @brief 写しの変わった席で席ごとの配列を直す（直せないときは作り直す）。直した席の数を返す */
        uint32_t SyncMegaSlots(const MegaGeometryMirror& mirror,
                               const MegaGeometryResources* megaGeometryResources,
                               bool& outRebuilt);

        /** @brief 選んだ結果を RT_SCENE に出す（最初と、120 回ごと） */
        static void LogSelection(const char* path, const SelectionStats& stats, uint32_t& counter);

        /** @brief 幾何の鍵ごとの BLAS。BuildAccelerationStructures の回ごとに、その回に使わなかった項目を消す */
        Container::UnorderedMap<BottomLevelGeometryKey, BottomLevelCacheEntry, BottomLevelGeometryKeyHash> m_BottomLevelCache;
        /** @brief BuildAccelerationStructures の回の番号（LastUsedSerial と比べて掃除する） */
        uint64_t m_BottomLevelUseSerial = 0;
        /** @brief 最後に RT_BLAS に出した、予算で次の回へ回した BLAS の数（変わったときにも出す） */
        uint32_t m_LastLoggedPendingBottomLevels = 0;
        /** @brief 提出の確定を待つ、直前の回にコマンドリストへ記録して作った BLAS の鍵（取り消すときに表から消す） */
        Container::VariableArray<BottomLevelGeometryKey> m_UncommittedBottomLevelKeys;
        /** @brief 提出の確定を待つ TLAS の Build・Update を記録したスロット（m_bTopLevelRecordUncommitted のときだけ使う） */
        uint32_t m_UncommittedTopLevelSlot = 0;
        bool m_bTopLevelRecordUncommitted = false;
        Container::FixedArray<TopLevelCacheEntry, FRAME_PACKET_BUFFER_COUNT> m_TopLevelCache;
        TopLevelUpdateStats m_TopLevelUpdateStats;
        uint32_t m_TopLevelLogCounter = 0;
        Container::TUniquePtr<SkinnedRtStore> m_SkinnedRt;
        RayTracingSkinnedBlasPolicy m_SkinnedBlasPolicy;

#if NORVES_ENABLE_STATS
        struct SkinnedBuildStats
        {
            uint32_t Components = 0;
            uint32_t Instances = 0;
            uint32_t Kept = 0;
            uint32_t Failures = 0;
            bool bRefit = false;
            uint32_t Interval = 0;

            bool operator==(const SkinnedBuildStats& other) const = default;
        };

        void LogSkinnedBuild(uint32_t components, uint32_t instances, uint32_t kept, uint32_t failures);
        SkinnedBuildStats m_LastLoggedSkinnedBuild;
#endif

        // ここから下は RenderThread だけが触る（AppendMegaGeometryInstancesFromMirror）
        /** @brief 席（SceneSlot の値。0 は使わない）ごとの入力 */
        Container::VariableArray<MegaSlotEntry> m_MegaSlots;
        /** @brief 席を持たない proxy の入力（写しの中で変わると全部が変わったものとして扱われるので、作り直すときだけ集める） */
        Container::VariableArray<MegaSlotEntry> m_UnslottedMegaEntries;
        const MegaGeometryMirror* m_MegaSlotSource = nullptr;
        uint64_t m_MegaSlotRevision = 0;
        uint64_t m_MegaSlotGeneration = 0;
        bool m_bMegaSlotsValid = false;
        /** @brief 選ぶ候補の作業配列（フレームごとに確保し直さない） */
        Container::VariableArray<SelectCandidate> m_MegaSelectCandidates;
        /** @brief 連番のパストレーシングの前の値の持ち越し（描くパケットごとに RenderThread が当てる） */
        PathTracingSequenceCarry m_RenderThreadSequenceCarry;
        uint32_t m_MirrorSelectionLogCounter = 0;
        // 全量の同期の経路（GameThread の BuildFrameSnapshot から呼ぶ）だけが触る
        uint32_t m_FullSelectionLogCounter = 0;
    };

} // namespace NorvesLib::Core::Rendering
