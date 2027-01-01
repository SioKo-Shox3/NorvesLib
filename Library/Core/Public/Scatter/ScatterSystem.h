// 焼いた散布の要求・常駐予算・解放と、種ごとの描画経路を GameThread で管理する。
// セルからチャンクの常駐を固定・解除し、休眠を切り替える口を持つ。
// 常駐個体の空間照会と個体ごとの非表示、および非表示集合の保存・復元を提供する。
// 常駐個体の当たりをチャンク単位で登録・解除し、登録時に NVSCT の形か衝突形状の資産の論理パスを渡す。
// ScatterSystem は Engine::Engine が所有し、Entity は Load に渡した World の木が所有する。
// Unload で Entity を World に返し、CookedScatterData は共有参照で保持する。
// World が先に終了する場合は、その場で描画の結び付きを外し、散布の取っ手を残す。
// foliage はチャンクを FoliageCell とし、常駐の組が変わったときだけ種ごとの束を作り直す。
// mega に色味・個体差の種・RT の印を渡し、mega と foliage の影に NVSCT の印を反映する。
// foliage の影は結び付けと NVSCT の印に従い、無効なら束の ShadowDistance を 0 にする。
// 散布の読み込みと解放に合わせ、MegaMesh のインポスターを登録・解除する。
// 聞き手の周りを上から覆う樹冠の面積の割合を返す。
#pragma once

#include "Asset/CookedScatterFormat.h"
#include "Container/PointerTypes.h"
#include "Container/StringView.h"
#include "Math/Transform.h"
#include "Math/Vector3.h"
#include "Object/EntityHandle.h"
#include "Rendering/FoliageTypes.h"
#include "Rendering/LayerImpostor.h"
#include "Rendering/MegaGeometry/MegaGeometryTypes.h"
#include "Rendering/SkyOcclusion.h"

namespace NorvesLib::Core
{
    class Entity;
    class World;
}

namespace NorvesLib::Core::Component
{
    class MegaGeometryScatterComponent;
}

namespace NorvesLib::Core::Rendering
{
    class RenderWorld;
    class SceneView;
}

namespace NorvesLib::Core::Scatter
{
    /// NVSCT の種の名前に描画先と任意の衝突形状の資産を対応付ける。表にない種は描かない。
    struct ScatterSpeciesBinding
    {
        Container::AnsiString Name;
        Rendering::MegaGeometry::MegaMeshHandle MegaMesh;
        /// foliage 用の雛形。Instances と Cells は使わない。
        Rendering::FoliageBatch FoliageTemplate;
        bool bCastShadow = true;
        /// カメラからチャンクの箱までの常駐距離[m]。
        float ResidencyDistance = 128.0f;
        /// 小さいほど先に要求する。
        uint32_t Priority = 0;
        /// 任意のインポスター記述。有効な Mega の種だけ読み込み時に登録する。
        Rendering::MegaMeshImpostorDesc Impostor;
        /// 登録を解除するまでテクスチャを保持する共有参照。空の場合は呼び出し側が寿命を保証する。
        Container::TSharedPtr<const void> ImpostorResources;
        /// 任意の衝突形状の資産の論理パス。NVSCT に手で書いた形がある種に指定すると Load は失敗する。
        Container::AnsiString CollisionAsset;
    };

    struct ScatterBudget
    {
        uint32_t MaxResidentPerFrame = 8;
        /// 元のレコードのバイト上限。最初の候補は上限によらず常駐させる。
        uint64_t MaxBytesPerFrame = 256 * 1024;
        /// 常駐作業の時間上限[ms]。0 なら時間では切らない。
        float MaxMillisecondsPerFrame = 1.0f;
        float ReleaseHysteresisMeters = 16.0f;
    };

    struct ScatterResidencyStats
    {
        uint32_t ResidentUnits = 0;
        uint64_t ResidentBytes = 0;
        uint32_t PendingUnits = 0;
        uint32_t ResidentThisFrame = 0;
        uint64_t BytesThisFrame = 0;
        uint32_t ReleasedThisFrame = 0;
    };

    /// 常駐・解放を行った時点の Update の通し番号と、元データのチャンク・種の番号。
    struct ScatterResidencyEvent
    {
        uint32_t Frame = 0;
        uint32_t Chunk = 0;
        uint32_t Species = 0;
        bool bResident = true;
    };

    using ScatterHandle = uint32_t;
    inline constexpr ScatterHandle kInvalidScatterHandle = 0;
    /// 当たりの半径の仮の既定値[m]。
    inline constexpr float kDefaultScatterColliderRadiusMeters = 150.0f;

    /// 当たりを持つ個体 1 本。変換は描画と同じで、Index はチャンク内の通し番号。
    struct ScatterColliderInstance
    {
        Math::Transform Transform;
        uint32_t Index = 0;
    };

    /// 当たりを持つ種 1 種分。非表示の個体は除く。
    /// CollisionAsset が空なら種の局所座標で表した Shapes を使う。両方が入ることはない。
    struct ScatterColliderSpecies
    {
        uint32_t Species = 0;
        Container::Span<const Asset::CookedScatterCollisionShape> Shapes;
        Container::Span<const ScatterColliderInstance> Instances;
        Container::AnsiStringView CollisionAsset;
    };

    /// チャンクの当たりの出し入れ。解除時の Species は空で、ビューは呼び出し中だけ有効。
    struct ScatterColliderChunkEvent
    {
        ScatterHandle Scatter = kInvalidScatterHandle;
        uint32_t Chunk = 0;
        bool bRegister = true;
        Container::Span<const ScatterColliderSpecies> Species;
    };

    /// GameThread で通知を受ける。通知の中から ScatterSystem を操作しない。
    class IScatterColliderListener
    {
    public:
        virtual ~IScatterColliderListener() = default;
        virtual void OnScatterColliderChunk(const ScatterColliderChunkEvent& event) = 0;
        /// 散布を外すときだけ、その散布の全チャンクの解除を通知した後に 1 回呼ぶ。
        /// 受け手がいない間に外した散布については通知しない。
        virtual void OnScatterUnloaded(ScatterHandle scatter)
        {
            (void)scatter;
        }
        /// 受け手を外すか別の受け手に替えるとき、登録中の全チャンクの解除を通知した後に元の受け手に 1 回呼ぶ。
        /// 散布は読み込まれたままで、後で同じ受け手が戻ることがある。同じ受け手を付け直すときは呼ばない。
        virtual void OnColliderListenerDetached()
        {
        }
    };

    /// 散布の 1 本の識別子。Index は種の番号順に各種の範囲を続けて数えたチャンク内の通し番号。
    struct ScatterInstanceId
    {
        ScatterHandle Scatter = kInvalidScatterHandle;
        uint32_t Chunk = 0;
        uint32_t Index = 0;
    };

    /// Scatter が無効なら全散布。SpeciesMask は種の番号のビット（64 種まで）。
    struct ScatterQueryFilter
    {
        ScatterHandle Scatter = kInvalidScatterHandle;
        uint64_t SpeciesMask = ~0ull;
    };

    struct ScatterQueryHit
    {
        ScatterInstanceId Id;
        uint32_t Species = 0;
        Math::Vector3 Position;
        float YawRadians = 0.0f;
        float Scale = 1.0f;
    };

    /// すべての操作は GameThread の並列の段の外で行う。
    class ScatterSystem
    {
    public:
        ScatterSystem() = default;
        ScatterSystem(const ScatterSystem&) = delete;
        ScatterSystem& operator=(const ScatterSystem&) = delete;

        void SetRenderWorld(Rendering::RenderWorld* renderWorld);
        void SetBudget(const ScatterBudget& budget);
        const ScatterBudget& GetBudget() const;
        /// 借用する受け手を付け替え、登録中のチャンクを引き継ぐ。
        /// 受け手が変わるときは、元の受け手の OnColliderListenerDetached を呼ぶ。
        void SetColliderListener(IScatterColliderListener* listener);
        IScatterColliderListener* GetColliderListener() const;
        /// 負・非有限は受け付けず、0 なら次の照合で当たりをすべて解除する。
        bool SetColliderRadius(float meters);
        float GetColliderRadius() const;
        bool IsChunkColliderRegistered(ScatterHandle handle, uint32_t chunk) const;
        /// mega の種ごとに原点・単位変換の Entity と Component を作る。失敗時は 0。
        ScatterHandle Load(World& world, Container::TSharedPtr<const Asset::CookedScatterData> data,
                           Container::Span<const ScatterSpeciesBinding> bindings);
        void Unload(ScatterHandle handle);
        /// 散布に重複しない名前を付ける。空なら名前を外す。
        bool SetScatterName(ScatterHandle handle, Container::AnsiStringView name);
        ScatterHandle FindScatter(Container::AnsiStringView name) const;
        /// 名前のある散布を読み込んだ順に返す。
        void CollectScatterNames(Container::VariableArray<Container::AnsiString>& outNames) const;
        Container::TSharedPtr<const Asset::CookedScatterData> GetData(ScatterHandle handle) const;
        /// 距離による常駐を切り替える。無効にすると固定されていない単位を解放する。
        bool SetDistanceResidency(ScatterHandle handle, bool bEnabled);
        /// チャンクを予算によらず常駐させる。mega の行が未準備なら後の Update で常駐させる。
        bool PinChunk(ScatterHandle handle, uint32_t chunk);
        /// 固定と休眠を解除する。距離による常駐が無効ならその場で解放する。
        bool UnpinChunk(ScatterHandle handle, uint32_t chunk);
        bool IsChunkPinned(ScatterHandle handle, uint32_t chunk) const;
        /// データのある全種の単位が常駐しているか。対象の単位がなければ true。
        bool IsChunkResident(ScatterHandle handle, uint32_t chunk) const;
        /// 常駐を保ったままチャンクの表示を休眠・再開する。
        /// 毛の雨よけを調べる CollectRainOccluders は休眠中のチャンクを除く。
        /// PostTick が終わるまでの切り替えは同じフレームの PostPhysics の判定に反映する。
        /// その後の固定ステップや LateTick での切り替えは次のフレームに反映する。
        /// PinChunk、UnpinChunk、SetDistanceResidency による常駐の変更も同じ時期に反映する。
        bool SetChunkDormant(ScatterHandle handle, uint32_t chunk, bool bDormant);
        bool IsChunkDormant(ScatterHandle handle, uint32_t chunk) const;
        /// XZ の半開区間に格子の中心が入るチャンクを番号順に返す。
        void CollectChunksInBounds(ScatterHandle handle, const Math::Vector3& boundsMin, const Math::Vector3& boundsMax,
                                   Container::VariableArray<uint32_t>& outChunks) const;
        uint64_t GetChunkBytes(ScatterHandle handle, uint32_t chunk) const;
        void Update(const Math::Vector3& cameraPosition);
        /// GameThread 専用。遮蔽物の未公開の変更をまとめて公開する。変更がなければ何もしない。
        /// ApplicationProcessor が毎フレーム 1 回、ストリーミングの更新直後に呼ぶ。
        /// 全チャンクの遮蔽物の写しを作り直すため、チャンクを切り替えるたびには呼ばない。
        void PublishSkyOccluders();
        /// GameThread 専用。常駐中で非表示でも休眠中でもない樹冠が覆う面積の割合を返す。
        /// RenderingCoordinator が持つ手置きの SkyOccluderComponent は対象外。
        [[nodiscard]] float SampleCanopyDensity(const Math::Vector3& position,
                                                const Rendering::CanopyDensitySettings& settings = {}) const;
        /// この散布の距離内と固定の要求、および mega の行の作成がすべて済んだか。
        bool IsSettled(ScatterHandle handle) const;
        const ScatterResidencyStats& GetStats() const;
        /// 最後に作り直した foliage の一覧。
        const Rendering::FoliageScene& GetFoliageScene() const;
        /// foliage の一覧を作り直すたびに増える番号。
        uint64_t GetFoliageVersion() const;
        /// ビューは次の Update・固定や解放の操作・Unload・Clear まで有効。
        Container::Span<const ScatterResidencyEvent> GetResidencyLog(ScatterHandle handle) const;
        /// この部品で表示や影を直接変えても、ScatterSystem が公開する遮蔽物には反映されない。
        /// 個体を隠すには SetInstanceHidden、チャンクを休眠させるには SetChunkDormant を使う。
        Component::MegaGeometryScatterComponent* GetMegaComponent(ScatterHandle handle, uint32_t speciesIndex) const;
        /// 有効な記述を持つ種の MegaMesh が、その World の SceneView に登録されているかを返す。
        bool IsMegaImpostorRegistered(ScatterHandle handle, uint32_t speciesIndex) const;
        /// 範囲の単位は 64 行。該当しなければ first と count を 0 にする。
        void GetChunkRanges(ScatterHandle handle, uint32_t chunk, uint32_t species,
                            uint32_t& outFirst, uint32_t& outCount) const;
        bool IsResident(ScatterHandle handle, uint32_t chunk, uint32_t species) const;
        /// center から 3 次元の距離が radius 以下の常駐個体を渡す。隠した個体は渡さない。
        /// 球と交わるチャンクの対象の単位がすべて常駐なら true。負・非有限の radius は何も呼ばず true。
        template <typename TVisitor>
        bool ForEachInstanceInRadius(const Math::Vector3& center, float radius, const ScatterQueryFilter& filter,
                                     TVisitor&& visitor) const
        {
            auto callback = [&visitor](const ScatterQueryHit& hit)
            {
                visitor(hit);
            };
            return VisitInstancesInRadius(center, radius, filter, &callback,
                                          [](void* context, const ScatterQueryHit& hit)
            {
                (*static_cast<decltype(callback)*>(context))(hit);
            });
        }
        /// 範囲外の識別子は false。非表示の印はチャンクの解放後も保持する。
        bool SetInstanceHidden(const ScatterInstanceId& id, bool bHidden);
        bool IsInstanceHidden(const ScatterInstanceId& id) const;
        uint32_t GetHiddenInstanceCount(ScatterHandle handle) const;
        /// 非表示の集合をバイト列にする。失敗時は出力を変えない。
        bool SerializeHiddenInstances(ScatterHandle handle, Container::VariableArray<uint8_t>& outBytes) const;
        /// バイト列から非表示の集合を置き換える。失敗時は何も変えない。
        bool RestoreHiddenInstances(ScatterHandle handle, Container::Span<const uint8_t> bytes);
        void Clear();

    private:
        struct ChunkUnit
        {
            uint32_t FirstRange = 0;
            uint32_t RangeCount = 0;
            uint64_t Bytes = 0;
            bool bResident = false;
            bool bRequested = false;
            bool bDistanceRequested = false;
            bool bWarnedUnsortedRank = false;
            /// このチャンク・種だけが持つ常駐配列。解放時は容量ごと返す。
            Container::VariableArray<Rendering::FoliageInstance> FoliageInstances;
            Rendering::FoliageCell FoliageBounds;
        };

        enum class ImpostorRole : uint8_t
        {
            None,
            Described,
            Undescribed,
            Invalid
        };

        struct SpeciesState
        {
            Asset::ScatterRenderPath RenderPath = Asset::ScatterRenderPath::Mega;
            EntityHandle OwnerHandle;
            uint64_t ObjectId = 0;
            uint64_t ComponentId = 0;
            float ResidencyDistance = 0.0f;
            uint32_t Priority = 0;
            Rendering::FoliageBatch FoliageTemplate;
            bool bCastShadow = true;
            bool bRayTracingExcluded = false;
            ImpostorRole Impostor = ImpostorRole::None;
            uint64_t ImpostorMegaMeshId = 0;
            Rendering::SkyOccluderSpeciesDesc SkyOccluderDesc;
            Container::VariableArray<ChunkUnit> Chunks;
            Container::AnsiString CollisionAsset;
        };

        struct MegaImpostorRegistration
        {
            const World* WorldPtr;
            uint64_t MegaMeshId;
            uint64_t DescribedSpecies = 0;
            uint64_t UndescribedSpecies = 0;
            Rendering::MegaMeshImpostorDesc Desc;
            Container::TSharedPtr<const void> Resources;
            bool bRegistered = false;
        };

        struct RetiredMegaImpostor
        {
            // 退役元の World。null でない間は対応する見張りを保持する。
            World* WorldPtr;
            // 描画先と、退役時の提出数・EndFrame の回数。
            // null は描画先がないときに外した項目で、Clear か破棄まで保持する。
            const Rendering::RenderWorld* RenderWorld;
            uint64_t GameFramesAtRetire;
            uint64_t EndedFramesAtRetire;
            // 作成中かもしれない 1 個を含めて待つ、描画完了と破棄の合計数。
            uint64_t CompletedFramesUntilSafe;
            uint64_t RenderFramesUntilSafe;
            Container::TSharedPtr<const void> Resources;
        };

        class WorldWatch;

        struct ChunkState
        {
            bool bPinned = false;
            bool bDormant = false;
            bool bColliderRegistered = false;
            uint64_t ColliderSpeciesMask = 0;
        };

        struct SkyOccluderChunk
        {
            uint32_t ChunkIndex = 0;
            uint64_t Key = 0;
            uint64_t Revision = 0;
            bool bCanopyDataValid = true;
            Container::VariableArray<Rendering::SkyOccluderProxy> Occluders;
        };

        struct ScatterState
        {
            ScatterHandle Handle = kInvalidScatterHandle;
            World* WorldPtr = nullptr;
            Container::TSharedPtr<const Asset::CookedScatterData> Data;
            Container::AnsiString Name;
            bool bDistanceResidency = true;
            /// 先頭 64 種のうち、NVSCT に当たりの形がある種と衝突形状の資産を指定した種を記憶する。
            uint64_t ColliderSpeciesMask = 0;
            Container::VariableArray<ChunkState> Chunks;
            Container::VariableArray<SpeciesState> Species;
            /// 描画用の常駐配列とは独立した、チャンク内の番号の昇順集合。
            Container::VariableArray<Container::VariableArray<uint32_t>> HiddenInstances;
            Container::VariableArray<ScatterResidencyEvent> Log;
            bool bSkyOccluderKeysValid = true;
            Container::VariableArray<SkyOccluderChunk> SkyOccluderChunks;
        };

        ScatterState* Find(ScatterHandle handle);
        const ScatterState* Find(ScatterHandle handle) const;
        Entity* ResolveOwner(const ScatterState& scatter, const SpeciesState& species) const;
        Component::MegaGeometryScatterComponent* ResolveMega(const ScatterState& scatter, const SpeciesState& species) const;
        size_t FindMegaImpostorRegistration(const World* world, uint64_t meshId) const;
        void AddMegaImpostorSpecies(World& world, SpeciesState& species, const ScatterSpeciesBinding& binding,
                                    const char* speciesName);
        void RefreshMegaImpostorRegistration(MegaImpostorRegistration& entry, Rendering::SceneView* sceneView,
                                             const char* speciesName, bool bAllowRegistration);
        void RetireMegaImpostor(World* world, Container::TSharedPtr<const void> resources);
        void EraseRetiredMegaImpostors(const auto& shouldErase);
        void CollectRetiredMegaImpostors();
        void DrainRetiredMegaImpostors();
        bool WatchWorld(World& world);
        void UnwatchUnusedWorld(World* world);
        static void OnWorldEntityRemoved(void* user, Entity& entity);
        void DetachFinalizingWorld(World& world);
        void ReleaseEntities(ScatterState& scatter, bool bRestoreImpostors = true);
        void RecountStats();
        void RecordEvent(ScatterState& scatter, uint32_t chunk, uint32_t species, bool bResident);
        void NotifyColliderChunk(const ScatterState& scatter, uint32_t chunk, bool bRegister);
        void UnregisterColliderChunk(ScatterState& scatter, uint32_t chunk);
        void ReconcileColliderChunk(ScatterState& scatter, uint32_t chunk);
        void RefreshColliderChunk(const ScatterState& scatter, uint32_t chunk);
        bool ReleaseChunkUnits(ScatterState& scatter, uint32_t chunk);
        bool MakeFoliageResident(ScatterState& scatter, uint32_t chunk, uint32_t species);
        bool BuildFoliageUnit(const ScatterState& scatter, uint32_t chunk, uint32_t species,
                              const Container::VariableArray<uint32_t>& hidden, ChunkUnit& outUnit) const;
        bool ResolveInstanceIndex(const ScatterState& scatter, uint32_t chunk, uint32_t index,
                                  uint32_t& outSpecies, uint32_t& outLocalIndex) const;
        void ApplyMegaHiddenInstances(const ScatterState& scatter, uint32_t chunk, uint32_t species) const;
        bool VisitInstancesInRadius(const Math::Vector3& center, float radius, const ScatterQueryFilter& filter,
                                    void* context, void (*visitor)(void*, const ScatterQueryHit&)) const;
        void RebuildFoliageScene();
        void RebuildSkyOccluderChunk(ScatterState& scatter, uint32_t chunk);
        void UpdateCanopyGroup(const ScatterState& scatter, const SkyOccluderChunk& chunk);

        Container::VariableArray<ScatterState> m_Scatters;
        Container::VariableArray<MegaImpostorRegistration> m_MegaImpostorRegistrations;
        Container::VariableArray<RetiredMegaImpostor> m_RetiredMegaImpostors;
        Container::VariableArray<WorldWatch*> m_WorldWatches;
        ScatterBudget m_Budget;
        ScatterResidencyStats m_Stats;
        IScatterColliderListener* m_ColliderListener = nullptr;
        float m_ColliderRadius = kDefaultScatterColliderRadiusMeters;
        Math::Vector3 m_ColliderFocus;
        bool m_bHasColliderFocus = false;
        Container::VariableArray<ScatterColliderSpecies> m_ColliderSpecies;
        Container::VariableArray<ScatterColliderInstance> m_ColliderInstances;
        Container::VariableArray<size_t> m_ColliderInstanceOffsets;
        Rendering::FoliageScene m_FoliageScene;
        uint64_t m_FoliageVersion = 0;
        Rendering::CanopyDensityIndex m_CanopyDensity;
        uint64_t m_SkyOccluderRevision = 0;
        bool m_bSkyOccludersDirty = false;
        /// foliage の描画先の借用参照。初期化済みの間だけ一覧を渡す。
        Rendering::RenderWorld* m_RenderWorld = nullptr;
        ScatterHandle m_NextHandle = 1;
        uint32_t m_Frame = 0;
    };
} // namespace NorvesLib::Core::Scatter
