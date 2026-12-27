// 地図の画面が要求中または読み込み済みのタイルを保持し、描画に使えるものを返す。
#pragma once

#include "Container/Map.h"
#include "Container/PointerTypes.h"
#include "Container/Set.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Rendering/RenderResourcesFwd.h"
#include "UI/Map/MapFogBoards.h"
#include <cstdint>

namespace Game::UI::Map
{
    class MapTilePyramid;

    struct MapTileSettings
    {
        uint32_t MaxResidentTiles = 64;   // 要求中と読み込み済みを合わせた上限。既定値は暫定。
        uint32_t MaxRequestsPerUpdate = 8; // 1 回の更新で新しく出す要求の上限。
    };

    struct MapTileDrawItem
    {
        uint32_t TileIndex = 0; // 全段を通したタイルの番号。
        MapBoardTexture Texture;
    };

    // GameThread 専用。目録とテクスチャの読み込み先は Bind で借りる。
    class MapTileCache
    {
    public:
        MapTileCache() = default;
        ~MapTileCache();
        MapTileCache(const MapTileCache&) = delete;
        MapTileCache& operator=(const MapTileCache&) = delete;

        void Configure(const MapTileSettings& settings);
        // タイルを外すときに縮小版と小地図が使うテクスチャを手放さないよう、縮小版のハンドルを受け取る。
        // 参照先が替わるときは、切り替え前と切り替え後の両方の縮小版のハンドルを手放さない。
        void Bind(NorvesLib::Core::Rendering::TextureResources* textures, const MapTilePyramid* tiles,
                  NorvesLib::Core::Rendering::TextureHandle overviewTexture);
        // 設定と参照先は維持し、失敗を含むすべての記録を捨てる。目録を同じ場所に読み直したときも呼ぶ。
        // 要求中の読み込みを取り消し、読み込み済みのテクスチャを手放す。
        // 描画に渡したテクスチャは、そのフレームが使い終わるまでエンジンが保持する。
        void Reset();

        // CollectVisibleTiles が返した中心に近い順に、範囲外・失敗済み・重複を除いて上限枚数までを優先する。
        // 枠が足りないときだけ、表示範囲外の記録、次いで優先対象外の表示中の記録を遠い方から手放す。
        // 上限が 0 なら全タイルを外し、失敗の記録は残す。
        void Update(Container::Span<const uint32_t> visibleTiles);
        // 表示中で読み込み済みのタイルだけを、渡された順で out に上書きする。
        void CollectReady(Container::Span<const uint32_t> visibleTiles,
                          Container::VariableArray<MapTileDrawItem>& out) const;

        // 動作確認用。失敗したタイルはどの数にも含めない。
        uint32_t GetResidentCount() const { return static_cast<uint32_t>(m_Residents.size()); }
        uint32_t GetPendingCount() const { return GetResidentCount() - GetReadyCount(); }
        uint32_t GetReadyCount() const;

    private:
        struct Lifetime
        {
            MapTileCache* Owner = nullptr;
            uint64_t Generation = 0;
        };

        struct Entry
        {
            uint64_t LastUsed = 0;
            uint64_t RequestSerial = 0;
            uint64_t CancelSerial = 0;
            Container::String LogicalPath;
            MapBoardTexture Texture;
            uint32_t LoadRequestId = 0; // エンジンが返す読み込みの要求 ID。

            bool IsReady() const { return Texture.Texture.IsValid(); }
        };

        using ResidentMap = Container::Map<uint32_t, Entry>;

        struct EvictionCandidate
        {
            uint32_t TileIndex;
            double DistanceSquared;
            uint64_t LastUsed;
        };

        void ReleaseAll();
        void ReleaseTile(const Entry& entry);
        ResidentMap::iterator Evict(ResidentMap::iterator it);
        void DiscardStale();
        void SelectVisible(Container::Span<const uint32_t> visibleTiles);
        void CollectHiddenCandidates();
        bool TrimTo(uint32_t limit);
        bool RequestTile(uint32_t index);

        MapTileSettings m_Settings;
        NorvesLib::Core::Rendering::TextureResources* m_Textures = nullptr;
        const MapTilePyramid* m_Tiles = nullptr;
        NorvesLib::Core::Rendering::TextureHandle m_OverviewTexture = NorvesLib::Core::Rendering::TextureHandle::Invalid();
        Container::TSharedPtr<Lifetime> m_Lifetime = Container::MakeShared<Lifetime>();
        uint64_t m_RequestSerial = 0;
        uint64_t m_UpdateSerial = 0;
        Scene::MapUV m_Center{0.5, 0.5};
        ResidentMap m_Residents;
        Container::Set<uint32_t> m_Failed;
        Container::VariableArray<uint32_t> m_ToRequest;
        Container::VariableArray<uint32_t> m_VisibleOverflow;
        Container::VariableArray<EvictionCandidate> m_HiddenCandidates;
    };
} // namespace Game::UI::Map
