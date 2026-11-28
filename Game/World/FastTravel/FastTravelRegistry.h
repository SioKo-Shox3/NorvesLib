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
        // 空または重複する識別子は登録しない。保存から保持していた到達記録は引き継ぐ。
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

        // 明示的な到達記録を書き出す。他の仕組みのチェックポイントは元の順に残す。
        void WriteReached(Game::Save::ProgressSaveData& data) const;
        // 現在の到達記録を保存データで置き換える。
        void ReadReached(const Game::Save::ProgressSaveData& data);

    private:
        size_t FindNodeIndex(const Container::String& id) const;
        bool IsReachedAt(size_t index) const;

        Container::VariableArray<FastTravelNode> m_Nodes;
        Container::VariableArray<uint8_t> m_ExplicitlyReached;

        // 別のシーンや後から登録するノードの到達記録を、保存し直す際に失わないように保持する。
        // 登録されるまでは行き先に含めない。
        Container::VariableArray<Game::Save::WaypointRef> m_RetainedUnknown;
    };
} // 名前空間 Game::FastTravel
