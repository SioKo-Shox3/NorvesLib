// 自動散布を作り直しても残す手作業の修正と、その JSON 形式を定義する。
#pragma once

#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"

#include <cstdint>

namespace NorvesLib::Core::Scatter
{
    /// 自動配置した個体の削除・変更、または名前を付けた個体の追加。
    enum class ScatterEditOperation : uint8_t
    {
        Remove,
        Modify,
        Add
    };

    /// 1 個体への修正。名前は UTF-8。指定しない項目の値は初期値のままにする。
    struct ScatterEditRecord
    {
        Container::AnsiString Species;
        uint64_t Seed = 0;
        double MinSpacingMeters = 0.0;
        ScatterEditOperation Operation = ScatterEditOperation::Remove;

        // 自動配置は元のセルで、追加はファイル全体で一意な名前で識別する。
        int64_t CellX = 0;
        int64_t CellZ = 0;
        Container::AnsiString Name;

        // 位置は世界座標、高さは地表からの差。
        bool bHasPosition = false;
        double PositionX = 0.0;
        double PositionZ = 0.0;
        bool bHasHeightOffset = false;
        double HeightOffsetMeters = 0.0;
        bool bHasYaw = false;
        double YawDegrees = 0.0;
        bool bHasScale = false;
        double Scale = 1.0;
    };

    /// 散布 1 件に対する修正の一覧。以前の設定で記録した修正も含む。
    struct ScatterEditSet
    {
        Container::VariableArray<ScatterEditRecord> Records;
    };

    /// 現在の散布で修正の対象が見つからなかった理由。
    enum class ScatterEditMissReason : uint8_t
    {
        UnknownSpecies,
        SeedChanged,
        SpacingChanged,
        CellNotPlaced
    };

    /// 対象が見つからなかった修正とその理由。
    struct ScatterEditMiss
    {
        ScatterEditRecord Record;
        ScatterEditMissReason Reason = ScatterEditMissReason::UnknownSpecies;
        // 最小間隔が変わった場合だけ、現在の配置に使う値を入れる。
        double CurrentMinSpacingMeters = 0.0;
    };

    /// 理由を日本語で返す。未定義の値には理由が不明な旨を返す。
    const char* DescribeScatterEditMissReason(ScatterEditMissReason reason);

    /// 自動配置を追加より先に並べ、a が先なら負、同じ ID なら 0、後なら正を返す。
    int CompareScatterEditId(const ScatterEditRecord& a, const ScatterEditRecord& b);

    /// 自動配置の設定とセル、または追加名と種の名前を UTF-8 で返す。
    Container::AnsiString FormatScatterEditId(const ScatterEditRecord& record);

    /// 先頭から同じ ID を探し、一覧内の記録へのポインタを返す。なければ nullptr。
    const ScatterEditRecord* FindScatterEdit(const ScatterEditSet& set, const ScatterEditRecord& id);

    /// 値と ID の重複を検査する。不正なら error に理由を入れ、false を返す。
    bool ValidateScatterEdits(const ScatterEditSet& set, Container::AnsiString& error);

    /// UTF-8 の JSON を読み、ID 順に返す。失敗時は out を空にし、error に理由を入れて false を返す。
    bool ParseScatterEdits(Container::Span<const uint8_t> utf8Bytes, ScatterEditSet& out, Container::AnsiString& error);

    /// 一覧を変更せず、種の設定ごとに BOM なしの UTF-8 で書く。失敗時は出力を空にし、error に理由を入れて false を返す。
    bool SerializeScatterEdits(const ScatterEditSet& set, Container::VariableArray<uint8_t>& outUtf8,
                               Container::AnsiString& error);
} // namespace NorvesLib::Core::Scatter
