// 地図の表示範囲に合わせてタイルを非同期で要求し、表示範囲から遠い記録から手放す。
#include "UI/Map/MapTileCache.h"

#include "Rendering/RenderResources.h"
#include "UI/Map/MapTilePyramid.h"
#include <algorithm>

namespace Game::UI::Map
{
    namespace Rendering = NorvesLib::Core::Rendering;

    MapTileCache::~MapTileCache()
    {
        Reset();
    }

    void MapTileCache::Configure(const MapTileSettings& settings)
    {
        m_Settings = settings;
    }

    void MapTileCache::Bind(Rendering::TextureResources* textures, const MapTilePyramid* tiles)
    {
        if (textures != m_Textures || tiles != m_Tiles)
        {
            Reset();
            m_Textures = textures;
            m_Tiles = tiles;
        }
    }

    void MapTileCache::Reset()
    {
        m_Lifetime->Owner = nullptr;
        ++m_Lifetime->Generation;
        m_Residents.clear();
        m_Failed.clear();
        m_Candidates.clear();
        m_Center = {0.5, 0.5};
        m_UpdateSerial = 0;
    }

    void MapTileCache::DiscardStale()
    {
        const uint64_t cancelSerial = m_Textures->GetAsyncTextureCancelSerial();
        const uint64_t clearSerial = m_Textures->GetTextureClearSerial();
        for (auto it = m_Residents.begin(); it != m_Residents.end();)
        {
            const auto& entry = it->second;
            const bool bStale = entry.IsReady() ? entry.Texture.TextureClearSerial != clearSerial
                                                : entry.CancelSerial != cancelSerial;
            if (bStale || it->first >= m_Tiles->GetTiles().size())
            {
                it = m_Residents.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    void MapTileCache::MarkVisible(Container::Span<const uint32_t> visibleTiles)
    {
        ++m_UpdateSerial;
        const auto& tiles = m_Tiles->GetTiles();
        MapUVRect bounds{1.0, 1.0, 0.0, 0.0};
        for (const uint32_t index : visibleTiles)
        {
            if (index >= tiles.size())
            {
                continue;
            }
            const auto& uv = tiles[index].UV;
            bounds.MinU = std::min(bounds.MinU, uv.MinU);
            bounds.MinV = std::min(bounds.MinV, uv.MinV);
            bounds.MaxU = std::max(bounds.MaxU, uv.MaxU);
            bounds.MaxV = std::max(bounds.MaxV, uv.MaxV);
            if (auto it = m_Residents.find(index); it != m_Residents.end())
            {
                it->second.LastUsed = m_UpdateSerial;
            }
        }
        if (bounds.MinU < bounds.MaxU)
        {
            m_Center = {(bounds.MinU + bounds.MaxU) * 0.5, (bounds.MinV + bounds.MaxV) * 0.5};
        }
    }

    bool MapTileCache::TrimTo(uint32_t limit)
    {
        // この更新で追加するのは表示中のタイルだけなので、候補の順序は更新中に変わらない。
        if (m_Residents.size() > limit && m_Candidates.empty())
        {
            for (const auto& [index, entry] : m_Residents)
            {
                if (entry.LastUsed == m_UpdateSerial)
                {
                    continue;
                }
                const auto& uv = m_Tiles->GetTiles()[index].UV;
                const double du = (uv.MinU + uv.MaxU) * 0.5 - m_Center.U;
                const double dv = (uv.MinV + uv.MaxV) * 0.5 - m_Center.V;
                m_Candidates.push_back({index, du * du + dv * dv, entry.LastUsed});
            }
            // 末尾から、遠いものを先に、同じ距離なら最後に使ったのが古いものを先に取り出す。
            std::sort(m_Candidates.begin(), m_Candidates.end(), [](const auto& a, const auto& b)
            {
                return a.DistanceSquared == b.DistanceSquared ? a.LastUsed > b.LastUsed
                                                              : a.DistanceSquared < b.DistanceSquared;
            });
        }
        while (m_Residents.size() > limit && !m_Candidates.empty())
        {
            // GPU メモリはエンジンのキャッシュが保持する。画面側では記録だけを手放す。
            m_Residents.erase(m_Candidates.back().TileIndex);
            m_Candidates.pop_back();
        }
        return m_Residents.size() <= limit;
    }

    bool MapTileCache::RequestTile(uint32_t index)
    {
        // キャッシュ済みなら呼び出し中に完了するので、先に要求を記録する。
        const uint64_t serial = ++m_RequestSerial;
        m_Residents.emplace(index, Entry{m_UpdateSerial, serial, m_Textures->GetAsyncTextureCancelSerial(), {}});
        m_Lifetime->Owner = this;
        const auto onReady = [life = m_Lifetime, generation = m_Lifetime->Generation, index, serial]
                             (Rendering::TextureHandle handle)
        {
            auto* owner = life->Owner;
            if (!owner || life->Generation != generation)
            {
                return;
            }
            auto it = owner->m_Residents.find(index);
            if (it == owner->m_Residents.end() || it->second.RequestSerial != serial || it->second.IsReady())
            {
                return;
            }
            auto& entry = it->second;
            if (entry.CancelSerial != owner->m_Textures->GetAsyncTextureCancelSerial())
            {
                owner->m_Residents.erase(it);
                return;
            }
            if (!handle.IsValid())
            {
                owner->m_Failed.insert(index);
                owner->m_Residents.erase(it);
                return;
            }
            entry.Texture = {handle, owner->m_Textures->GetTextureClearSerial()};
        };

        const auto& tile = m_Tiles->GetTiles()[index];
        const auto id = m_Textures->LoadTextureAsync(tile.LogicalPath, onReady, Rendering::TextureColorEncoding::Srgb);
        if (id == 0)
        {
            // 即時完了と受付拒否は同じ戻り値なので、まだ要求中のときだけ受付拒否とみなす。
            auto it = m_Residents.find(index);
            if (it != m_Residents.end() && it->second.RequestSerial == serial && !it->second.IsReady())
            {
                m_Residents.erase(it);
                return false;
            }
        }
        return true;
    }

    void MapTileCache::Update(Container::Span<const uint32_t> visibleTiles)
    {
        if (!m_Textures || !m_Tiles)
        {
            return;
        }

        DiscardStale();
        MarkVisible(visibleTiles);
        m_Candidates.clear();
        const uint32_t limit = m_Settings.MaxResidentTiles;
        const size_t count = std::min<size_t>(limit, visibleTiles.size());
        uint32_t requests = 0;
        for (size_t i = 0; i < count && requests < m_Settings.MaxRequestsPerUpdate; ++i)
        {
            const uint32_t index = visibleTiles[i];
            if (index >= m_Tiles->GetTiles().size() || m_Residents.contains(index) || m_Failed.contains(index))
            {
                continue;
            }
            if (!TrimTo(limit - 1) || !RequestTile(index))
            {
                break;
            }
            ++requests;
        }
        TrimTo(limit);
    }

    void MapTileCache::CollectReady(Container::Span<const uint32_t> visibleTiles,
                                    Container::VariableArray<MapTileDrawItem>& out) const
    {
        out.clear();
        if (!m_Textures || !m_Tiles)
        {
            return;
        }
        const uint64_t clearSerial = m_Textures->GetTextureClearSerial();
        for (const uint32_t index : visibleTiles)
        {
            const auto it = m_Residents.find(index);
            if (it != m_Residents.end() && it->second.IsReady() && it->second.Texture.TextureClearSerial == clearSerial)
            {
                out.push_back({index, it->second.Texture});
            }
        }
    }

    uint32_t MapTileCache::GetReadyCount() const
    {
        return static_cast<uint32_t>(std::count_if(m_Residents.begin(), m_Residents.end(), [](const auto& item)
        {
            return item.second.IsReady();
        }));
    }
} // namespace Game::UI::Map
