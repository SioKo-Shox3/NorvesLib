#pragma once

#include "AI/Navigation/NavDynamicOverlay.h"
#include "AI/Navigation/NavGridQueries.h"
#include "Math/PolylinePath.h"

namespace NorvesLib::Modules::AI
{
    /// 固定ステップ当たりの既定展開数。未計測の仮の値。
    inline constexpr uint32_t kDefaultNavExpansionBudget = 1500;

    /// ゲームから格子と経路を利用する窓口。スレッド安全ではなく、すべて GameThread からだけ呼ぶ。
    class INavigationService
    {
    public:
        virtual ~INavigationService() = default;

        virtual ENavTileResult LoadTile(NavTile&& tile) = 0;
        virtual bool UnloadTile(NavTileCoord coord) = 0;
        virtual const NavGrid& GetGrid() const = 0;
        virtual const NavDynamicOverlay& GetDynamicOverlay() const = 0;

        /// 地表で経路を探す。始点が静的な地形を通れなければ半径 2 m 内の通行可能なセルに寄せる。候補がなければ Failed の枠を返す。
        /// 登りか下りに上限があれば、向きによって通れる急斜面からも出発できる。一歩ごとに進む向きの上限を調べる。
        /// 非有限の座標・重み・半径、または負の半径には無効なハンドルを返す。
        virtual PathHandle RequestPath(const Math::Vector3& start, const Math::Vector3& goal,
                                       const NavAgentProfile& profile, float epsilon = 1.2f) = 0;
        /// 実行方法と始点・終点の層を指定する。始点の補正と探索は始点の層の中だけで行う。
        /// World が無い場合や受付拒否時、Async は Component 所有なら Cancelled になり、サービス所有なら予算実行へ移る。
        virtual PathHandle RequestPath(const Math::Vector3& start, const Math::Vector3& goal,
                                       const NavAgentProfile& profile, float epsilon, const NavPathRequestOptions& options) = 0;
        virtual ENavPathStatus GetPathStatus(PathHandle handle) const = 0;
        /// Partial・Failed の理由を返す。Succeeded・Pending・Cancelled と無効なハンドルでは None。
        virtual ENavPathReason GetPathReason(PathHandle handle) const = 0;
        /// Succeeded・Partial の平滑化した点列を貸し出す。他の状態では空。解放またはサービス終了まで有効。
        /// 両状態で同じ傾きの条件を使い、要求位置への差し替えで上限を超える端点はセル中心に残す。
        virtual Core::Container::Span<const Math::Vector3> GetPath(PathHandle handle) const = 0;
        /// GetPath の各点の層番号を同じ順に貸し出す。点列と要素数も有効期間も同じで、点列が空なら空を返す。
        virtual Core::Container::Span<const uint16_t> GetPathLayers(PathHandle handle) const = 0;
        /// 点列を折れ線に写す。点がなければ false を返す。
        virtual bool BuildPathPolyline(PathHandle handle, Math::PolylinePath& outPath) const = 0;
        /// Pending の要求を取り消す。取り消した枠は ReleasePath で返す。
        virtual bool CancelPath(PathHandle handle) = 0;
        /// 状態を問わず枠を返す。解放したハンドルの状態は Invalid。
        virtual bool ReleasePath(PathHandle handle) = 0;
        /// 経路が通るタイルの置き換え・解放、またはそのタイルの動的な押印の変化で真を返す。
        virtual bool IsPathStale(PathHandle handle) const = 0;

        /// 地表で IsWalkable の条件を満たす最寄りのセル中心を探す。
        virtual bool FindNearestWalkable(const Math::Vector3& position, const NavAgentProfile& profile,
                                         float searchRadius, Math::Vector3& outPosition) const = 0;
        /// 地表のセルを調べる。登りか下りに上限があれば向きによって通れる急斜面も含め、進む向きは問わない。
        virtual bool IsWalkable(const Math::Vector3& position, const NavAgentProfile& profile) const = 0;
        /// 地表で線分が最初に通行を阻まれる位置を調べる。傾きの上限を超えた区間では、その始まりを返す。
        virtual NavRaycastResult NavRaycast(const Math::Vector3& from, const Math::Vector3& to,
                                            const NavAgentProfile& profile) const = 0;
        /// 地表の指定位置のセルに直進で入るコストを返す。向きが決まらないので、傾きや折り返しの割増は含めない。
        virtual uint32_t SampleCost(const Math::Vector3& position, const NavAgentProfile& profile) const = 0;

        virtual const NavAgentProfile* FindProfile(const char* name) const = 0;
        /// 固定ステップ 1 歩で全要求に割り当てる展開数。0 で探索を休止する。
        virtual void SetExpansionBudget(uint32_t expansionsPerStep) = 0;
        virtual uint32_t GetExpansionBudget() const = 0;
    };
} // namespace NorvesLib::Modules::AI
