// 嗅ぐ操作に対応する経路要求と、その結果から登録した痕跡を管理する。
#pragma once

#include "AI/Navigation/NavTypes.h"
#include "AI/Scent/ScentTrail.h"

namespace NorvesLib::Modules::AI
{
    class INavigationService;
    class ScentTrailService;
}

namespace Game::Gameplay::Scent
{
    namespace AI = NorvesLib::Modules::AI;

    /// 嗅ぐ操作の開始時に一度だけ経路を要求し、GameThread で結果を痕跡にする。
    /// 同じサービスを使い、部品またはサービスを破棄する前に Reset を呼ぶこと。
    class ScentNavTrailRequest
    {
    public:
        /// 経路要求も登録済みの痕跡もない状態で初期化する。
        ScentNavTrailRequest() = default;
        /// 経路の解放と痕跡の削除を一つの部品が受け持つため、複製を禁止する。
        ScentNavTrailRequest(const ScentNavTrailRequest&) = delete;
        /// 管理中の経路や痕跡を上書きしないよう、コピー代入を禁止する。
        ScentNavTrailRequest& operator=(const ScentNavTrailRequest&) = delete;

        /// 前回の要求を取り消し、今回の嗅ぐ操作の経路を一度だけ要求する。受理されたら true を返す。
        bool Begin(AI::INavigationService& nav, const NorvesLib::Math::Vector3& start,
                   const NorvesLib::Math::Vector3& goal, const AI::NavAgentProfile& profile);

        /// 完了した経路または部分経路で前の痕跡を置き換え、新しい ID を一度だけ返す。
        /// 待機中、失敗時、または消費済みの要求には無効な ID を返す。
        AI::ScentTrailId Poll(AI::INavigationService& nav, AI::ScentTrailService& trails,
                              const AI::INavTerrainSource* terrain,
                              const NorvesLib::Core::Container::String& destinationKey, float width);

        /// サービスの破棄前に要求を取り消して解放し、登録した痕跡を削除する。null のサービスへの操作は省く。
        void Reset(AI::INavigationService* nav, AI::ScentTrailService* trails);

        /// まだ結果を受け取っていない要求があるかを返す。
        bool IsPending() const { return m_PathHandle.IsValid(); }

        /// この部品が登録した痕跡の ID を返す。未登録なら無効な ID を返す。
        AI::ScentTrailId GetTrailId() const { return m_TrailId; }

    private:
        /// 未消費の経路要求を取り消して解放し、ハンドルを無効化する。
        void CancelRequest(AI::INavigationService* nav);

        /// 次の Poll で状態を確認する経路要求。
        AI::PathHandle m_PathHandle{};
        /// 次の置き換えまたは Reset で削除する痕跡。
        AI::ScentTrailId m_TrailId = AI::kInvalidScentTrailId;
    };
}
