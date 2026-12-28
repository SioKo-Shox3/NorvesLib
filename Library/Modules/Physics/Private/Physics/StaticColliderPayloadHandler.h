// セルの静的コライダーを準備し、物理への登録・休眠・解放を管理する。
// 散布では種ごとに手で指定した形か衝突形状の資産を使い、チャンクごとに当たりを登録・解除する。
// JSON は format: "norves.static-colliders.v1" と、省略可能な colliders / scatter の配列を持つ。
// colliders は形状と変換、scatter は散布名・種名と球またはカプセルの寸法を指定する。
#pragma once

#include "Container/PointerTypes.h"
#include "Container/UnorderedMap.h"
#include "Container/UnorderedSet.h"
#include "Physics/IPhysicsModule.h"
#include "Scatter/ScatterSystem.h"
#include "Streaming/IStreamingPayloadHandler.h"
#include "Thread/Mutex.h"

namespace NorvesLib::Core::Asset
{
    class CollisionAssetResource;
} // namespace NorvesLib::Core::Asset

namespace NorvesLib::Core::Scatter
{
    class ScatterSystem;
}

namespace NorvesLib::Modules::Physics
{
    inline constexpr uint64_t kStreamingColliderKeyTag = 0x01;
    inline constexpr uint64_t kScatterColliderKeyTag = 0x02;

    class ScatterColliderBinding final : public Core::Scatter::IScatterColliderListener
    {
    public:
        explicit ScatterColliderBinding(IPhysicsModule& physics);
        void SetEngine(Core::Engine::Engine* engine);
        static bool MakeChunkKey(Core::Scatter::ScatterHandle scatter, uint32_t chunk, StaticColliderChunkKey& outKey);
        void OnScatterColliderChunk(const Core::Scatter::ScatterColliderChunkEvent& event) override;
        void OnScatterUnloaded(Core::Scatter::ScatterHandle scatter) override;
        void OnColliderListenerDetached() override;
        void Reset();

    private:
        struct SpeciesAsset
        {
            Core::Container::TSharedPtr<Core::Asset::CollisionAssetResource> Asset;
            bool bFailed = false;
        };

        const Core::Asset::CollisionAssetResource* ResolveCollisionAsset(Core::Scatter::ScatterHandle scatter,
            const Core::Scatter::ScatterColliderSpecies& species);

        IPhysicsModule& m_Physics;
        Core::Engine::Engine* m_Engine = nullptr;
        Core::Container::UnorderedMap<uint64_t, SpeciesAsset> m_SpeciesAssets;
        Core::Container::UnorderedSet<uint64_t> m_RegisteredKeys;
        Core::Container::VariableArray<StaticColliderDesc> m_Colliders;
    };

    /// Assets/ からの論理パスにある次の JSON を読む（各配列は省略可能）。
    /// {"format":"norves.static-colliders.v1","colliders":[
    ///   {"shape":"sphere","position":[0,0,0],"radius":1,"surface":3},
    ///   {"shape":"box","position":[0,0,0],"halfExtents":[1,1,1],"rotation":[0,0,0,1]},
    ///   {"shape":"capsule","position":[0,0,0],"radius":0.5,"halfHeight":1,"scale":[1,1,1],"surface":"Rock"}],
    ///  "scatter":[{"name":"grassland","species":"rock","shape":"sphere","radius":1,"centerHeight":0.5}]}
    /// rotation は単位回転、scale は 1、centerHeight は 0 が既定。
    /// "surface":"Rock" は登録簿の表面の名前。"surface":3 は結果の SurfaceId に写す従来の層番号。
    /// 層番号は登録簿の表面には入れない。surface を省略すると両方とも指定なし。
    class StaticColliderPayloadHandler final : public Core::Streaming::IStreamingPayloadHandler
    {
    public:
        explicit StaticColliderPayloadHandler(IPhysicsModule& physics);
        /// 散布の参照先を借りる。設定とコミット・解放は GameThread で行う。
        void SetScatterSystem(Core::Scatter::ScatterSystem* pScatterSystem);
        /// 読み込み先の試験用設定。空なら既定の Assets/ を使う。
        void SetAssetRoot(Core::Container::AnsiString root);
        /// 上位 8 ビットは鍵の出どころ。0x01 はセルのストリーミング。
        /// 0x02 は散布のチャンクの当たり。
        static StaticColliderChunkKey MakeChunkKey(Core::Streaming::StreamingCellId cell, uint32_t payloadIndex);

        const char* GetKind() const override;
        Core::Streaming::EStreamingPrepareResult Prepare(const Core::Streaming::StreamingPayloadContext& context,
            const Core::Streaming::StreamingCancelToken& cancel) override;
        Core::Streaming::EStreamingStepResult CommitStep(const Core::Streaming::StreamingPayloadContext& context,
            Core::Streaming::StreamingStepCursor& cursor, uint64_t& outCommittedBytes) override;
        void SetDormant(const Core::Streaming::StreamingPayloadContext& context, bool bDormant) override;
        Core::Streaming::EStreamingStepResult UnloadStep(const Core::Streaming::StreamingPayloadContext& context,
            Core::Streaming::StreamingStepCursor& cursor) override;
        void DiscardPrepared(const Core::Streaming::StreamingPayloadContext& context) override;
        Core::Streaming::StreamingPayloadBytes GetResidentBytes(
            const Core::Streaming::StreamingPayloadContext& context) const override;

    private:
        struct ScatterEntry
        {
            Core::Container::AnsiString Name;
            Core::Container::AnsiString Species;
            EStaticColliderShape Shape = EStaticColliderShape::Sphere;
            float Radius = 1.0f;
            float HalfHeight = 1.0f;
            float CenterHeight = 0.0f;
        };

        struct PayloadState
        {
            Core::Container::VariableArray<StaticColliderDesc> Colliders;
            Core::Container::VariableArray<ScatterEntry> Scatter;
            bool bScatterResolved = false;
            bool bRegistered = false;
        };

        bool AppendScatter(const Core::Streaming::StreamingPayloadContext& context, const PayloadState& state,
            Core::Container::VariableArray<StaticColliderDesc>& outColliders) const;
        bool Register(const Core::Streaming::StreamingPayloadContext& context, PayloadState& state);
        bool Unregister(const Core::Streaming::StreamingPayloadContext& context, PayloadState& state);

        IPhysicsModule& m_Physics;
        Core::Scatter::ScatterSystem* m_pScatterSystem = nullptr;
        Core::Container::AnsiString m_AssetRoot;
        // 表へのアクセスと状態の使用を同じロックで守り、ワーカーへ表内の参照を渡さない。
        mutable Thread::Mutex m_Mutex;
        Core::Container::UnorderedMap<uint64_t, PayloadState> m_States;
    };
} // namespace NorvesLib::Modules::Physics
