// セルに属する NVNAV タイルを復元し、格子へ載せた世代を記録する。
#include "AI/Navigation/NavTilePayloadHandler.h"

#include "AI/Navigation/NavCookedTiles.h"
#include "AI/Navigation/NavTilePayload.h"
#include "AI/Navigation/NavigationService.h"
#include "Asset/AssetSystem.h"
#include "Asset/CookedNavFormat.h"
#include "Logging/LogMacros.h"
#include "Text/IdentityPool.h"

#include <utility>

namespace NorvesLib::Modules::AI
{
    using namespace Core::Streaming;

    namespace
    {
        uint64_t StateKey(const StreamingPayloadContext& context)
        {
            return (uint64_t(context.Cell) << 32) | context.PayloadIndex;
        }

        uint64_t GetTileBytes(const NavTile& tile)
        {
            return tile.Height.size() * sizeof(float) + tile.Flags.size() + tile.SlopeQ.size()
                + tile.ClearanceQ.size() + tile.GrassQ.size() + tile.Region.size() * sizeof(uint16_t);
        }
    }

    size_t NavTilePayloadHandler::PathHash::operator()(const Core::Container::AnsiString& path) const noexcept
    {
        return static_cast<size_t>(Core::Fnv1aRaw(path.data(), path.size()));
    }

    NavTilePayloadHandler::NavTilePayloadHandler(NavigationService& navigation)
        : m_Navigation(navigation), m_LooseAssets(Core::Container::MakeShared<Core::Asset::AssetSystem>())
    {
    }

    void NavTilePayloadHandler::SetAssetSystem(Core::Container::TSharedPtr<const Core::Asset::AssetSystem> assets)
    {
        Thread::ScopedLock lock(m_Mutex);
        if (m_AssetSystem != assets)
        {
            m_AssetSystem = std::move(assets);
        }
    }

    void NavTilePayloadHandler::SetAssetRoot(Core::Container::AnsiString root)
    {
        auto assets = root.empty() ? Core::Container::MakeShared<Core::Asset::AssetSystem>()
                                   : Core::Container::MakeShared<Core::Asset::AssetSystem>(root);
        Thread::ScopedLock lock(m_Mutex);
        m_LooseAssets = std::move(assets);
    }

    const char* NavTilePayloadHandler::GetKind() const
    {
        return kNavTilePayloadKind;
    }

    EStreamingPrepareResult NavTilePayloadHandler::Prepare(const StreamingPayloadContext& context,
        const StreamingCancelToken& cancel)
    {
        if (cancel.IsCancelled())
        {
            return EStreamingPrepareResult::Cancelled;
        }
        if (!context.Desc || !context.CellDesc)
        {
            return EStreamingPrepareResult::Failed;
        }

        Core::Container::TSharedPtr<const Core::Asset::AssetSystem> assets;
        {
            Thread::ScopedLock lock(m_Mutex);
            assets = m_AssetSystem ? m_AssetSystem : m_LooseAssets;
        }
        const auto& path = context.Desc->LogicalPath;
        const auto resolved = assets->ResolveAsset(path, Core::Asset::AssetKind::World);
        if (cancel.IsCancelled())
        {
            return EStreamingPrepareResult::Cancelled;
        }

        PreparedTiles prepared;
        if (resolved.Succeeded())
        {
            const auto parsed = Core::Asset::ParseCookedNav(resolved.Blob);
            if (cancel.IsCancelled())
            {
                return EStreamingPrepareResult::Cancelled;
            }
            if (!parsed.Succeeded())
            {
                NORVES_LOG_WARNING("AI", "NAV_TILE_PARSE_FAILED path=%s status=%s ナビ資産を解析できません",
                    path.c_str(), Core::Asset::GetCookedNavParseStatusName(parsed.Status));
                return EStreamingPrepareResult::Failed;
            }
            const auto& nav = parsed.Nav;
            const double tileWidth = static_cast<double>(nav.TileCells) * nav.CellSize;
            for (uint32_t i = 0; i < nav.Tiles.size(); ++i)
            {
                if (cancel.IsCancelled())
                {
                    return EStreamingPrepareResult::Cancelled;
                }
                const auto& record = nav.Tiles[i];
                const float x = static_cast<float>(nav.OriginX + (record.TileX + 0.5) * tileWidth);
                const float z = static_cast<float>(nav.OriginZ + (record.TileZ + 0.5) * tileWidth);
                // 中心を XZ の半開区間で振り分け、隣接セルが境界のタイルを二重に持つのを防ぐ。
                if (!ContainsHorizontalPoint(context.CellDesc->Bounds, x, z))
                {
                    continue;
                }
                NavTile tile;
                if (!ReadNavTileFromCookedNav(nav, i, tile))
                {
                    NORVES_LOG_WARNING("AI", "NAV_TILE_DECODE_FAILED path=%s index=%u タイルを復元できません",
                        path.c_str(), i);
                    return EStreamingPrepareResult::Failed;
                }
                prepared.Bytes += GetTileBytes(tile);
                prepared.Tiles.push_back(std::move(tile));
            }
        }
        else if (resolved.Status != Core::Asset::AssetResolveStatus::LooseReadFailed ||
                 resolved.LooseReadStatus != Core::Asset::AssetReadStatus::FileNotFound)
        {
            NORVES_LOG_WARNING("AI", "NAV_TILE_RESOLVE_FAILED path=%s reason=%s ナビ資産を読み込めません",
                path.c_str(), resolved.Reason.c_str());
            return EStreamingPrepareResult::Failed;
        }

        Thread::ScopedLock lock(m_Mutex);
        if (cancel.IsCancelled())
        {
            return EStreamingPrepareResult::Cancelled;
        }
        // ナビ資産が無いセルでも地形・散布・当たりを載せられるよう、タイル 0 枚で準備を終える。
        if (!resolved.Succeeded() && m_WarnedPaths.insert(path).second)
        {
            NORVES_LOG_WARNING("AI", "NAV_TILE_ASSET_MISSING path=%s ナビ資産が見つかりません", path.c_str());
        }
        const auto key = StateKey(context);
        if (m_States.contains(key) || !m_Prepared.emplace(key, std::move(prepared)).second)
        {
            return EStreamingPrepareResult::Failed;
        }
        return EStreamingPrepareResult::Success;
    }

    EStreamingStepResult NavTilePayloadHandler::CommitStep(const StreamingPayloadContext& context,
        StreamingStepCursor& cursor, uint64_t& outCommittedBytes)
    {
        outCommittedBytes = 0;
        Thread::ScopedLock lock(m_Mutex);
        const auto key = StateKey(context);
        if (cursor.Step == 0)
        {
            const auto prepared = m_Prepared.find(key);
            if (prepared == m_Prepared.end())
            {
                return EStreamingStepResult::Failed;
            }
            auto& state = m_States[key];
            state.Pending = std::move(prepared->second);
            m_Prepared.erase(prepared);
        }
        const auto found = m_States.find(key);
        if (found == m_States.end())
        {
            return EStreamingStepResult::Failed;
        }
        auto& state = found->second;
        if (state.Pending.Tiles.empty())
        {
            return EStreamingStepResult::Done;
        }
        auto& tile = state.Pending.Tiles[cursor.Step];
        const auto coord = tile.Coord;
        const auto bytes = GetTileBytes(tile);
        const auto result = m_Navigation.LoadTile(std::move(tile));
        if (result != ENavTileResult::Ok)
        {
            NORVES_LOG_WARNING("AI", "NAV_TILE_LOAD_FAILED cell=%u x=%d z=%d reason=%s タイルを格子に登録できません",
                context.Cell, coord.X, coord.Z, result == ENavTileResult::Mismatch ? "Mismatch" : "InvalidTile");
            return EStreamingStepResult::Failed;
        }
        state.Loaded.push_back({coord, m_Navigation.GetGrid().GetTileGeneration(coord), bytes});
        state.Pending.Bytes -= bytes;
        outCommittedBytes = bytes;
        if (++cursor.Step < state.Pending.Tiles.size())
        {
            return EStreamingStepResult::InProgress;
        }
        state.Pending = {};
        return EStreamingStepResult::Done;
    }

    void NavTilePayloadHandler::SetDormant(const StreamingPayloadContext&, bool)
    {
        // 休眠セルを横切る経路も引き続き使うため、タイルはアンロードまで格子に残す。
    }

    EStreamingStepResult NavTilePayloadHandler::UnloadStep(const StreamingPayloadContext& context, StreamingStepCursor&)
    {
        Thread::ScopedLock lock(m_Mutex);
        const auto found = m_States.find(StateKey(context));
        if (found == m_States.end())
        {
            return EStreamingStepResult::Done;
        }
        auto& loaded = found->second.Loaded;
        if (!loaded.empty())
        {
            const auto& tile = loaded.back();
            if (m_Navigation.GetGrid().GetTileGeneration(tile.Coord) == tile.Generation)
            {
                // 解放したタイルを通る経路は世代の不一致で IsPathStale が真になる。
                // RunBudget は格子の版の変化を検出し、待機中の要求を探索し直す。
                m_Navigation.UnloadTile(tile.Coord);
            }
            loaded.pop_back();
        }
        if (!loaded.empty())
        {
            return EStreamingStepResult::InProgress;
        }
        m_States.erase(found);
        return EStreamingStepResult::Done;
    }

    void NavTilePayloadHandler::DiscardPrepared(const StreamingPayloadContext& context)
    {
        Thread::ScopedLock lock(m_Mutex);
        m_Prepared.erase(StateKey(context));
    }

    StreamingPayloadBytes NavTilePayloadHandler::GetResidentBytes(const StreamingPayloadContext& context) const
    {
        Thread::ScopedLock lock(m_Mutex);
        const auto key = StateKey(context);
        StreamingPayloadBytes bytes;
        const auto prepared = m_Prepared.find(key);
        if (prepared != m_Prepared.end())
        {
            bytes.Cpu += prepared->second.Bytes;
        }
        const auto found = m_States.find(key);
        if (found != m_States.end())
        {
            bytes.Cpu += found->second.Pending.Bytes;
            for (const auto& tile : found->second.Loaded)
            {
                if (m_Navigation.GetGrid().GetTileGeneration(tile.Coord) == tile.Generation)
                {
                    bytes.Cpu += tile.Bytes;
                }
            }
        }
        return bytes;
    }
}
