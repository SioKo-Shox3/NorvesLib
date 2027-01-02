// セルに属する NVNAV タイルを復元し、格子へ載せた世代を記録する。
#include "AI/Navigation/NavTilePayloadHandler.h"

#include "AI/Navigation/NavCookedTiles.h"
#include "AI/Navigation/NavTilePayload.h"
#include "AI/Navigation/NavigationService.h"
#include "Asset/AssetPath.h"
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
                + tile.ClearanceQ.size() + tile.GrassQ.size() + tile.Region.size() * sizeof(uint16_t)
                + tile.DirectionalClearanceQ.size() + tile.DirectionalRegion.size() * sizeof(uint16_t);
        }
    }

    struct NavTilePayloadHandler::NavAssetIndex
    {
        Core::Asset::CookedNavData Nav;
        Core::Container::TSharedPtr<const Core::Asset::AssetSystem> Assets;
        Core::Asset::AssetReadRequest Request;
        uint64_t BaseOffset = 0;

        EStreamingPrepareResult PrepareCellTiles(const StreamingPayloadContext& context,
            const StreamingCancelToken& cancel, PreparedTiles& prepared) const
        {
            const auto& path = context.Desc->LogicalPath;
            const double tileWidth = static_cast<double>(Nav.TileCells) * Nav.CellSize;
            // 初回は全量のバイト列から復元する。公開済みの索引には見出しとタイル表だけが残る。
            const bool useRange = !Nav.SourceBlob.IsValid();
            Core::Asset::CookedNavData view;
            if (useRange)
            {
                view.OriginX = Nav.OriginX;
                view.OriginZ = Nav.OriginZ;
                view.CellSize = Nav.CellSize;
                view.TileCells = Nav.TileCells;
                view.bHasDirectionalSlope = Nav.bHasDirectionalSlope;
                view.Tiles.resize(1);
            }
            for (uint32_t i = 0; i < Nav.Tiles.size(); ++i)
            {
                if (cancel.IsCancelled())
                {
                    return EStreamingPrepareResult::Cancelled;
                }
                const auto& record = Nav.Tiles[i];
                const float x = static_cast<float>(Nav.OriginX + (record.TileX + 0.5) * tileWidth);
                const float z = static_cast<float>(Nav.OriginZ + (record.TileZ + 0.5) * tileWidth);
                // 中心を XZ の半開区間で振り分け、隣接セルが境界のタイルを二重に持つのを防ぐ。
                if (!ContainsHorizontalPoint(context.CellDesc->Bounds, x, z))
                {
                    continue;
                }
                if (useRange)
                {
                    // ハッシュ・旗・領域は初回の ParseCookedNav で全体を検証済み。対象タイルのバイト列だけを読む。
                    auto read = Assets->GetCookedFileReader().ReadRange(Request, BaseOffset + record.DataOffset,
                        static_cast<size_t>(record.DataSize));
                    if (!read.Succeeded() || read.BytesRead != record.DataSize)
                    {
                        NORVES_LOG_WARNING("AI", "NAV_TILE_RANGE_READ_FAILED path=%s index=%u タイルの範囲を読み込めません",
                            path.c_str(), i);
                        return EStreamingPrepareResult::Failed;
                    }
                    view.SourceBlob = std::move(read.Blob);
                    view.Tiles[0] = record;
                    view.Tiles[0].DataOffset = 0;
                }
                NavTile tile;
                if (!ReadNavTileFromCookedNav(useRange ? view : Nav, useRange ? 0 : i, tile))
                {
                    NORVES_LOG_WARNING("AI", "NAV_TILE_DECODE_FAILED path=%s index=%u タイルを復元できません",
                        path.c_str(), i);
                    return EStreamingPrepareResult::Failed;
                }
                prepared.Bytes += GetTileBytes(tile);
                prepared.Tiles.push_back(std::move(tile));
            }
            return EStreamingPrepareResult::Success;
        }
    };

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
            m_AssetIndices.clear();
        }
    }

    void NavTilePayloadHandler::SetAssetRoot(Core::Container::AnsiString root)
    {
        auto assets = root.empty() ? Core::Container::MakeShared<Core::Asset::AssetSystem>()
                                   : Core::Container::MakeShared<Core::Asset::AssetSystem>(root);
        Thread::ScopedLock lock(m_Mutex);
        m_LooseAssets = std::move(assets);
        m_AssetIndices.clear();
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

        PreparedTiles prepared;
        Core::Container::TSharedPtr<const NavAssetIndex> index;
        {
            // 初回の解決から索引の公開までを直列化する。範囲読みはこの錠を解いてから行う。
            Thread::ScopedLock buildLock(m_IndexBuildMutex);
            Core::Container::TSharedPtr<const Core::Asset::AssetSystem> assets;
            {
                Thread::ScopedLock lock(m_Mutex);
                const auto found = m_AssetIndices.find(context.Desc->LogicalPath);
                if (found != m_AssetIndices.end())
                {
                    index = found->second;
                }
                assets = m_AssetSystem ? m_AssetSystem : m_LooseAssets;
            }
            if (cancel.IsCancelled())
            {
                return EStreamingPrepareResult::Cancelled;
            }
            if (!index)
            {
                const auto result = PrepareFirstCell(context, cancel, assets, prepared);
                if (result != EStreamingPrepareResult::Success)
                {
                    return result;
                }
            }
        }
        if (index)
        {
            const auto result = index->PrepareCellTiles(context, cancel, prepared);
            if (result != EStreamingPrepareResult::Success)
            {
                return result;
            }
        }

        Thread::ScopedLock lock(m_Mutex);
        if (cancel.IsCancelled())
        {
            return EStreamingPrepareResult::Cancelled;
        }
        const auto key = StateKey(context);
        if (m_States.contains(key) || !m_Prepared.emplace(key, std::move(prepared)).second)
        {
            return EStreamingPrepareResult::Failed;
        }
        return EStreamingPrepareResult::Success;
    }

    EStreamingPrepareResult NavTilePayloadHandler::PrepareFirstCell(const StreamingPayloadContext& context,
        const StreamingCancelToken& cancel, const Core::Container::TSharedPtr<const Core::Asset::AssetSystem>& assets,
        PreparedTiles& prepared)
    {
        const auto& path = context.Desc->LogicalPath;
        auto resolved = assets->ResolveAsset(path, Core::Asset::AssetKind::World);
        if (cancel.IsCancelled())
        {
            return EStreamingPrepareResult::Cancelled;
        }
        if (!resolved.Succeeded())
        {
            if (resolved.Status != Core::Asset::AssetResolveStatus::LooseReadFailed ||
                resolved.LooseReadStatus != Core::Asset::AssetReadStatus::FileNotFound)
            {
                NORVES_LOG_WARNING("AI", "NAV_TILE_RESOLVE_FAILED path=%s reason=%s ナビ資産を読み込めません",
                    path.c_str(), resolved.Reason.c_str());
                return EStreamingPrepareResult::Failed;
            }
            // ナビ資産が無いセルはタイル 0 枚で準備を終え、次のセルで再び解決する。
            Thread::ScopedLock lock(m_Mutex);
            if (cancel.IsCancelled())
            {
                return EStreamingPrepareResult::Cancelled;
            }
            if (m_WarnedPaths.insert(path).second)
            {
                NORVES_LOG_WARNING("AI", "NAV_TILE_ASSET_MISSING path=%s ナビ資産が見つかりません", path.c_str());
            }
            return EStreamingPrepareResult::Success;
        }

        auto parsed = Core::Asset::ParseCookedNav(resolved.Blob);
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

        auto index = Core::Container::MakeShared<NavAssetIndex>();
        index->Nav = std::move(parsed.Nav);
        index->Assets = assets;
        const auto result = index->PrepareCellTiles(context, cancel, prepared);
        if (result != EStreamingPrepareResult::Success)
        {
            return result;
        }

        Core::Asset::AssetCookedRange range;
        if (resolved.UsedLoose())
        {
            // 相対パスはパッケージ用の読み手が別のルートと結合し得るため、初回に開いた絶対パスだけを控える。
            const auto loosePath = Core::Asset::AssetPath::Normalize(resolved.LoosePath.GetResolvedPath());
            if (loosePath.IsValid() && loosePath.IsAbsolute())
            {
                index->Request.InputPath = loosePath.GetResolvedPath();
                index->Request.bAllowAbsolutePath = true;
            }
        }
        else if (Core::Asset::AssetSystem::TryMakeCookedRange(resolved, range))
        {
            index->Request = std::move(range.Request);
            index->BaseOffset = range.BaseOffset;
        }
        if (index->Request.InputPath.empty())
        {
            Thread::ScopedLock lock(m_Mutex);
            if (m_WarnedRangePaths.insert(path).second)
            {
                NORVES_LOG_WARNING("AI", "NAV_TILE_RANGE_UNAVAILABLE path=%s 範囲読みできないため毎回ナビ資産全体を読み込みます",
                    path.c_str());
            }
            return EStreamingPrepareResult::Success;
        }

        index->Nav.SourceBlob = {};
        Thread::ScopedLock lock(m_Mutex);
        if (assets == (m_AssetSystem ? m_AssetSystem : m_LooseAssets))
        {
            m_AssetIndices.emplace(path, std::move(index));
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
            NORVES_LOG_WARNING("AI", "NAV_TILE_LOAD_FAILED cell=%u x=%d z=%d layer=%u reason=%s タイルを格子に登録できません",
                context.Cell, coord.X, coord.Z, static_cast<unsigned>(coord.Layer),
                result == ENavTileResult::Mismatch ? "Mismatch" : "InvalidTile");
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
