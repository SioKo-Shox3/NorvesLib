// 入力の再生結果を比較するため、指定した Entity のワールド位置と回転を CSV に記録する。
#pragma once

#include "Input/InputReplayFile.h"

namespace NorvesLib::Core
{
    class World;
}

namespace NorvesLib::Core::Input
{
    // カンマで区切り、各要素の前後の空白を取り除く。空の要素は捨て、指定順を保つ。
    Container::VariableArray<Container::String> SplitStateTraceSelectors(Container::StringView list);

    // GameThread 専用。Release でもフレームごとに各選択を次の列順で 1 行ずつ書く（改行は LF）。
    // frame,entity,found,px,py,pz,qx,qy,qz,qw
    // entity は指定した文字列。対象があれば found は 1、なければ 0 とし、位置と回転の欄を空にする。
    class StateTraceWriter
    {
    public:
        StateTraceWriter() = default;
        ~StateTraceWriter();

        // ファイルを作り直して見出しを書く。パスや選択が空のときも含め、失敗時は outError に理由を返す。
        bool Open(const Container::String& path, const Container::VariableArray<Container::String>& selectors,
                  Container::String& outError);
        bool IsOpen() const;

        // 名前の完全一致で選ぶ。@active-camera は有効な主カメラを持つ Entity を選ぶ。
        // 破棄予約の部分木を飛ばし、ルート順、親から子の順に深さ優先で最初の一致を探す。
        // 前回の ObjectId が条件を満たす間は同じ対象を使う。書き込みに失敗したら一度だけエラーを記録して閉じる。
        void WriteFrame(World& world, uint32_t frame);
        void Close();

    private:
        struct Selection
        {
            Container::String Selector;
            Container::String CsvField;
            uint64_t ObjectId = 0;
        };

        TextFileWriter m_File;
        Container::VariableArray<Selection> m_Selections;
        Container::String m_FrameText;
    };
} // namespace NorvesLib::Core::Input
