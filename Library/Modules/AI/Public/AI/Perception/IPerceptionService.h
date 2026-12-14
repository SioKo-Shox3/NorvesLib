// ゲームが騒音を届け、知覚者の記憶を参照するための窓口を定義する。
#pragma once

#include "AI/Perception/PerceptionTypes.h"
#include "AI/Ports/IGrassFieldSource.h"
#include "AI/Ports/IWindSource.h"

namespace NorvesLib::Modules::AI
{
    class PlayerHintSink;

    /// 知覚の処理の公開の窓口。GameThread 専用。騒音は INoiseSink::Submit で受ける。
    class IPerceptionService : public INoiseSink
    {
    public:
        /// 知覚者（所有 Entity の ObjectId）の記憶を借りる。未登録・初回の更新前は nullptr。次の固定ステップまで有効。
        virtual const PerceptionMemory* FindMemory(uint64_t perceiverObjectId) const = 0;
        /// 草の場のポートを差し替える。寿命は呼び出し側が保証する。nullptr でエンジンの植生に戻す。
        virtual void SetGrassFieldSource(const IGrassFieldSource* source) = 0;
        /// 風のポートを差し替える。寿命は呼び出し側が保証する。nullptr でエンジンの環境に戻す。
        virtual void SetWindSource(const IWindSource* source) = 0;
        /// ゲーム所有のヒントの出力先を借りる。呼び出し側は破棄の前に nullptr で外す。
        virtual void SetPlayerHintSink(PlayerHintSink* sink) = 0;
        virtual uint32_t GetPerceiverCount() const = 0;
        virtual uint32_t GetEmitterCount() const = 0;
    };
}
