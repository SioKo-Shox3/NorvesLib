// 地図の表示範囲に合わせてタイルを非同期で要求し、表示範囲から遠い記録から手放す。
#include "UI/Map/MapTileCache.h"

#include "Engine/Engine.h"
#include "Rendering/RenderResources.h"
#include "UI/Map/MapTilePyramid.h"
#include "UI/UiFontService.h"
#include <algorithm>
#include <utility>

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
        for (const auto& [index, entry] : m_Residents)
        {
            if (entry.IsReady())
            {
                ReleaseTile(entry.LogicalPath, entry.Texture.TextureClearSerial);
            }
        }
        for (const auto& [index, tile] : m_Retired)
        {
            ReleaseTile(tile.LogicalPath, tile.TextureClearSerial);
        }
        m_Retired.clear();
        m_Residents.clear();
        m_Failed.clear();
        m_ToRequest.clear();
        m_VisibleOverflow.clear();
        m_HiddenCandidates.clear();
        m_Center = {0.5, 0.5};
        m_UpdateSerial = 0;
    }

    void MapTileCache::ReleaseTile(const Container::String& logicalPath, uint64_t textureClearSerial)
    {
        if (m_Textures && textureClearSerial == m_Textures->GetTextureClearSerial())
        {
            m_Textures->ReleaseCachedTexture(logicalPath, Rendering::TextureColorEncoding::Srgb);
        }
    }

    MapTileCache::ResidentMap::iterator MapTileCache::Evict(ResidentMap::iterator it)
    {
        auto& entry = it->second;
        if (entry.IsReady())
        {
            const uint64_t renderedFrames = NorvesLib::Core::Engine::GEngine->GetRenderWorld().GetRenderedFrameCount();
            m_Retired.emplace(it->first, RetiredTile{std::move(entry.LogicalPath), entry.Texture.TextureClearSerial,
                                                     renderedFrames});
        }
        return m_Residents.erase(it);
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
                it = Evict(it);
            }
            else
            {
                ++it;
            }
        }
    }

    void MapTileCache::SelectVisible(Container::Span<const uint32_t> visibleTiles)
    {
        ++m_UpdateSerial;
        m_ToRequest.clear();
        m_VisibleOverflow.clear();
        Container::Set<uint32_t> missing;
        uint32_t kept = 0;
        const uint32_t limit = m_Settings.MaxResidentTiles;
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
                // 同じ番号が繰り返されたときは、最初に現れた位置を使う。
                if (it->second.LastUsed == m_UpdateSerial)
                {
                    continue;
                }
                it->second.LastUsed = m_UpdateSerial;
                if (kept < limit)
                {
                    ++kept;
                }
                else
                {
                    m_VisibleOverflow.push_back(index);
                }
            }
            else if (kept < limit && !m_Failed.contains(index) && missing.insert(index).second)
            {
                // 今回要求できない分も、中心からの順番を決める枚数には含める。
                ++kept;
                if (m_ToRequest.size() < m_Settings.MaxRequestsPerUpdate)
                {
                    m_ToRequest.push_back(index);
                }
            }
        }
        if (bounds.MinU < bounds.MaxU)
        {
            m_Center = {(bounds.MinU + bounds.MaxU) * 0.5, (bounds.MinV + bounds.MaxV) * 0.5};
        }
    }

    void MapTileCache::CollectHiddenCandidates()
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
            m_HiddenCandidates.push_back({index, du * du + dv * dv, entry.LastUsed});
        }
        // 末尾から、遠いものを先に、同じ距離なら最後に使ったのが古いものを先に取り出す。
        std::sort(m_HiddenCandidates.begin(), m_HiddenCandidates.end(), [](const auto& a, const auto& b)
        {
            return a.DistanceSquared == b.DistanceSquared ? a.LastUsed > b.LastUsed
                                                          : a.DistanceSquared < b.DistanceSquared;
        });
    }

    bool MapTileCache::TrimTo(uint32_t limit)
    {
        // 読み込み済みのタイルは解放待ちに移し、要求中のタイルは記録だけを外す。
        while (m_Residents.size() > limit && !m_HiddenCandidates.empty())
        {
            Evict(m_Residents.find(m_HiddenCandidates.back().TileIndex));
            m_HiddenCandidates.pop_back();
        }
        // 表示範囲外の記録だけでは足りないときは、渡された順の後ろから手放す。
        while (m_Residents.size() > limit && !m_VisibleOverflow.empty())
        {
            Evict(m_Residents.find(m_VisibleOverflow.back()));
            m_VisibleOverflow.pop_back();
        }
        if (!m_Retired.empty())
        {
            const uint64_t renderedFrames = NorvesLib::Core::Engine::GEngine->GetRenderWorld().GetRenderedFrameCount();
            const uint32_t delay = NorvesLib::Core::UI::UiFontService::kRetireDelayFrames;
            for (auto it = m_Retired.begin(); it != m_Retired.end();)
            {
                const auto& tile = it->second;
                if (renderedFrames - tile.RenderedFramesAtRetirement < delay)
                {
                    ++it;
                    continue;
                }
                ReleaseTile(tile.LogicalPath, tile.TextureClearSerial);
                it = m_Retired.erase(it);
            }
        }
        return m_Residents.size() <= limit;
    }

    bool MapTileCache::RequestTile(uint32_t index)
    {
        // キャッシュ済みなら呼び出し中に完了するので、先に要求を記録する。
        const uint64_t serial = ++m_RequestSerial;
        const auto& tile = m_Tiles->GetTiles()[index];
        const uint64_t cancelSerial = m_Textures->GetAsyncTextureCancelSerial();
        const auto resident = m_Residents.emplace(index, Entry{m_UpdateSerial, serial, cancelSerial, tile.LogicalPath, {}}).first;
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

        // 再び使うタイルは、キャッシュのハンドルを受け取る前に解放待ちから外す。
        auto retired = m_Retired.extract(index);
        const auto id = m_Textures->LoadTextureAsync(resident->second.LogicalPath, onReady,
                                                      Rendering::TextureColorEncoding::Srgb);
        if (id == 0)
        {
            // 即時完了と受付拒否は同じ戻り値なので、まだ要求中のときだけ受付拒否とみなす。
            auto it = m_Residents.find(index);
            if (it != m_Residents.end() && it->second.RequestSerial == serial && !it->second.IsReady())
            {
                m_Residents.erase(it);
                m_Retired.insert(std::move(retired));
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

        const uint32_t limit = m_Settings.MaxResidentTiles;
        if (limit == 0)
        {
            m_Residents.clear();
            return;
        }

        DiscardStale();
        SelectVisible(visibleTiles);
        m_HiddenCandidates.clear();
        if (m_Residents.size() + m_ToRequest.size() > limit)
        {
            CollectHiddenCandidates();
        }

        // 受付を断られたら後続の要求は出さないので、空ける枠は毎回 1 枚分だけにする。
        for (const uint32_t index : m_ToRequest)
        {
            if (!TrimTo(limit - 1) || !RequestTile(index))
            {
                break;
            }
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
