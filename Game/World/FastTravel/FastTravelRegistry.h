// ファストトラベルのノードを登録し、解放条件と保存データから到達状況を管理する。
#pragma once

#include "FastTravelNode.h"
#include "Core/Public/Container/Set.h"
#include "Core/Public/Container/VariableArray.h"
#include "Save/ProgressSaveData.h"
#include <cstddef>

namespace Game::FastTravel
{
    class FastTravelRegistry
    {
    public:
        // 地域がある場面では、保存した定義から未読み込みの行き先を復元する。
        void BeginScene(const Container::String& mapRegion);
        // 場面の行き先と配置の確認結果を消し、すべての地域の到達記録と定義を残す。
        void EndScene();

        // 配置を優先し、種類が変わっても到達を引き継ぐ。空の ID と確認済みの同じ配置は無視する。
        bool SetNode(const FastTravelNode& node);
        // 行き先を外し、今の地域に定義があれば最新の配置と移動不可の設定を反映する。
        // 行き先を外したときか、定義が変わったときだけ真を返す。
        bool RemoveNode(const FastTravelNode& node);

        const FastTravelNode* FindNode(const Container::String& id) const;
        const Container::VariableArray<FastTravelNode>& GetNodes() const;

        // 常時解放を含む。未登録のノードは到達先に含めない。
        bool IsReached(const Container::String& id) const;
        // 登録済みの行き先が新たに到達済みになったときだけ真を返す。
        bool MarkReached(const Container::String& id);
        // 訪問は訪問条件を、睡眠は訪問条件と睡眠条件を満たす。
        bool NotifyUnlockEvent(const Container::String& id, EFastTravelUnlockEvent unlockEvent);

        // 出力を到達済みの行き先で置き換える。常時解放を含み、ノードの登録順に並べる。
        void GetReachedNodeIds(Container::VariableArray<Container::String>& out) const;

        // 保存先の寝床・目印から、登録表の記録と重なるものと、行き先の表にある地点の古い記録を除く。
        // 登録表と重ならない別地域の定義、種類の違う定義なしの記録、表にない地点の記録は残す。
        // 保存先の記録どうしは比べず、重なっていてもまとめずに残す。
        // チェックポイントは順序も重複もそのまま残す。
        void WriteReached(Game::Save::ProgressSaveData& data) const;
        // 同じ到達記録は先頭の 1 件だけを読み、今の場面で確認した移動可否と配置を優先して行き先を復元する。
        void ReadReached(const Game::Save::ProgressSaveData& data);

    private:
        size_t FindNodeIndex(const Container::String& id) const;
        void EraseNodeAt(size_t index);
        void RestoreNodes();
        // 同じ ID で記録と場面の両方に地域があれば地域を、それ以外は種類を照合する。
        bool HasReachedRecord(const FastTravelNode& node) const;
        bool IsRecordOfCurrentNode(const Game::Save::WaypointRef& record) const;
        void RecordReached(const FastTravelNode& node);
        bool IsReachedAt(size_t index) const;

        Container::String m_Region;
        Container::VariableArray<FastTravelNode> m_Nodes;
        // m_Nodes と同じ順で、保存した定義から復元し、まだ配置を確認していない地点を示す。
        Container::VariableArray<uint8_t> m_FromSave;

        // 区画の解放後も、この場面で移動先にできないと確認した ID を覚えておく。
        Container::Set<Container::String> m_DisabledNodeIds;

        // 移動先にできない地点も含め、定義ありは ID と地域、定義なしは ID と種類の組ごとに 1 件。
        Container::VariableArray<Game::Save::WaypointRef> m_Reached;
    };
} // 名前空間 Game::FastTravel
