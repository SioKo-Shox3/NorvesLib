// ファストトラベルのノードを登録し、解放条件と保存データから到達状況を管理する。
#pragma once

#include "FastTravelNode.h"
#include "Core/Public/Container/VariableArray.h"
#include "Save/ProgressSaveData.h"
#include <cstddef>

namespace Game::FastTravel
{
    class FastTravelRegistry
    {
    public:
        // 空または重複する識別子は登録しない。保持中の記録のうち、識別子と種類が一致するものを引き継ぐ。
        bool AddNode(const FastTravelNode& node);
        // 定義と到達記録をすべて消す。
        void Clear();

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
        size_t GetRetainedUnknownCount() const;

        // チェックポイントは重複も含めて残し、未登録の寝床・目印は識別子と種類ごとの先頭を元の順に残す。
        // 明示的な到達記録を登録順に書き、保持中の未知の記録のうち未出の組を末尾に足す。
        void WriteReached(Game::Save::ProgressSaveData& data) const;
        // 寝床・目印の識別子と種類で到達記録を復元し、一致するノードがない組は保持する。チェックポイントは読み飛ばす。
        void ReadReached(const Game::Save::ProgressSaveData& data);

    private:
        size_t FindNodeIndex(const Container::String& id) const;
        size_t FindWaypointNodeIndex(const Game::Save::WaypointRef& waypoint) const;
        bool IsReachedAt(size_t index) const;

        Container::VariableArray<FastTravelNode> m_Nodes;
        Container::VariableArray<uint8_t> m_ExplicitlyReached;

        // 一致するノードがない寝床・目印を、識別子と種類の組ごとに初出順で保持する。
        Container::VariableArray<Game::Save::WaypointRef> m_RetainedUnknown;
    };
} // 名前空間 Game::FastTravel
