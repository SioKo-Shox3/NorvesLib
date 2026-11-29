// ワーカーでセルのナビタイルを準備し、ゲームスレッドで格子へ出し入れする。
#pragma once

#include "AI/Navigation/NavTile.h"
#include "Container/PointerTypes.h"
#include "Container/UnorderedMap.h"
#include "Container/UnorderedSet.h"
#include "Streaming/IStreamingPayloadHandler.h"
#include "Thread/Mutex.h"

namespace NorvesLib::Core::Asset
{
    class AssetSystem;
}

namespace NorvesLib::Modules::AI
{
    class NavigationService;

    class NavTilePayloadHandler final : public Core::Streaming::IStreamingPayloadHandler
    {
    public:
        explicit NavTilePayloadHandler(NavigationService& navigation);

        void SetAssetSystem(Core::Container::TSharedPtr<const Core::Asset::AssetSystem> assets);
        void SetAssetRoot(Core::Container::AnsiString root);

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
        struct PreparedTiles
        {
            Core::Container::VariableArray<NavTile> Tiles;
            uint64_t Bytes = 0;
        };

        struct LoadedTile
        {
            NavTileCoord Coord;
            uint32_t Generation;
            uint64_t Bytes;
        };

        struct PayloadState
        {
            PreparedTiles Pending;
            Core::Container::VariableArray<LoadedTile> Loaded;
        };

        struct PathHash
        {
            size_t operator()(const Core::Container::AnsiString& path) const noexcept;
        };

        struct NavAssetIndex;
        Core::Streaming::EStreamingPrepareResult PrepareFirstCell(const Core::Streaming::StreamingPayloadContext& context,
            const Core::Streaming::StreamingCancelToken& cancel,
            const Core::Container::TSharedPtr<const Core::Asset::AssetSystem>& assets, PreparedTiles& prepared);

        NavigationService& m_Navigation;
        Thread::Mutex m_IndexBuildMutex;
        mutable Thread::Mutex m_Mutex;
        Core::Container::TSharedPtr<const Core::Asset::AssetSystem> m_AssetSystem;
        Core::Container::TSharedPtr<const Core::Asset::AssetSystem> m_LooseAssets;
        Core::Container::UnorderedMap<Core::Container::AnsiString, Core::Container::TSharedPtr<const NavAssetIndex>, PathHash> m_AssetIndices;
        Core::Container::UnorderedSet<Core::Container::AnsiString, PathHash> m_WarnedPaths;
        Core::Container::UnorderedSet<Core::Container::AnsiString, PathHash> m_WarnedRangePaths;
        Core::Container::UnorderedMap<uint64_t, PreparedTiles> m_Prepared;
        Core::Container::UnorderedMap<uint64_t, PayloadState> m_States;
    };
}
