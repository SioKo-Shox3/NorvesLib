#pragma once

// 名前つきテクスチャのデバッグ表示の選択の型
//
// 描画のグラフ（RenderGraph）に名前で公開されたテクスチャを 1 枚選び、最後の出力の前に全画面で
// RGB・1 チャンネルのヒートマップ・2 成分のベクトルの色相のどれかで重ねて見るための、選択の値と
// 起動引数 --debug-overlay= の値の解析、RenderThread が書いた名前の一覧を GameThread が読む板を置く。
// 描くのは DebugOverlayPass（SceneView の後段の束）。名前の約束は Docs/Architecture/RenderingFlow.md。
// 統計が有効な構成（NORVES_ENABLE_STATS。Debug・RelWithDebInfo）だけに存在し、Release には入らない。

#include "Debug/DebugConfig.h"

#if NORVES_ENABLE_STATS

#include "Container/Containers.h"
#include "Thread/Mutex.h"

#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    /** @brief デバッグ表示の形 */
    enum class DebugOverlayMode : uint8_t
    {
        /** @brief rgb をそのまま（範囲で 0〜1 に正規化）表示用の線形の色として出す */
        Rgb = 0,
        /** @brief 1 チャンネル（r）を範囲で 0〜1 にしてヒートマップの色にする */
        Heat = 1,
        /** @brief 2 成分（xy）の向きを色相、長さを範囲で 0〜1 にした明るさにする */
        Vector = 2
    };

    /** @brief 形の名前（"rgb"・"heat"・"vector"。起動引数・ログ・ImGui の表記） */
    const char* DebugOverlayModeToString(DebugOverlayMode mode);

    /** @brief デバッグ表示の選択（名前が空なら選ばない） */
    struct DebugOverlaySelection
    {
        /** @brief 描画のグラフに公開されたテクスチャの名前（例: "GBuffer.Velocity"）。空なら選ばない */
        Container::String Name;
        /** @brief 表示の形 */
        DebugOverlayMode Mode = DebugOverlayMode::Rgb;
        /** @brief 値の範囲の最小（この値が 0 になる） */
        float RangeMin = 0.0f;
        /** @brief 値の範囲の最大（この値が 1 になる。RangeMin より大きい） */
        float RangeMax = 1.0f;

        /** @brief 何かを選んでいるか */
        bool IsActive() const { return !Name.empty(); }

        bool operator==(const DebugOverlaySelection& other) const
        {
            return Name == other.Name && Mode == other.Mode && RangeMin == other.RangeMin &&
                   RangeMax == other.RangeMax;
        }

        bool operator!=(const DebugOverlaySelection& other) const { return !(*this == other); }
    };

    /**
     * @brief 起動引数 --debug-overlay= の値 `<名前>[:rgb|heat|vector][:最小,最大]` を読む（純関数）
     *
     * 名前は空・空白を含むと不正。形は rgb・heat・vector（小文字の完全一致）だけ。範囲はカンマ 1 つで区切った
     * 有限の小数 2 つで、最小 < 最大。形と範囲を省いたときは Rgb・0・1。
     * `<名前>:最小,最大` と書くと、形だけを省いて Rgb で表示する。
     * ログ・大域の状態には触らない。
     *
     * @param spec `=` より後ろの値
     * @param outSelection 読めたときだけ書き換える
     * @param outError 不正のとき理由を入れる（null なら入れない）
     * @return 読めたら true。不正なら false で outSelection は変えない
     */
    bool ParseDebugOverlaySpec(const Container::String& spec,
                               DebugOverlaySelection& outSelection,
                               Container::String* outError = nullptr);

    /**
     * @brief 描画のグラフの名前と選んだ名前が合うか（純関数）
     *
     * 完全一致のほか、`.` を除いて同じなら合うとみなす（"GBufferVelocity" は "GBuffer.Velocity" に合う）。
     */
    bool DebugOverlayNameMatches(Container::StringView graphName, Container::StringView selectedName);

    /**
     * @brief 同じフレームの全ビューが公開したテクスチャの名前の一覧（RenderThread が書き、GameThread が読む）
     *
     * 排他つき。ImGui の選択の欄が開いている間だけ名前を重複なく集め、次の収集フレームで名前順に公開する。
     */
    class DebugOverlayTextureNameBoard
    {
    public:
        /** @brief このビューの名前を現在のフレームの一覧に足す（RenderThread） */
        void AddFrameNames(Container::VariableArray<Container::String>&& names, uint64_t frameNumber);

        /**
         * @brief 公開済みの一覧を写す（GameThread）。公開前は空の一覧を返す。
         * @return 一覧を集めたフレームの番号。公開前は 0。
         */
        uint64_t CopyTo(Container::VariableArray<Container::String>& outNames) const;

    private:
        mutable Thread::Mutex m_Mutex;
        Container::VariableArray<Container::String> m_CollectingNames;
        uint64_t m_CollectingFrameNumber = 0;
        bool m_bCollecting = false;
        Container::VariableArray<Container::String> m_PublishedNames;
        uint64_t m_PublishedFrameNumber = 0;
    };

} // namespace NorvesLib::Core::Rendering

#endif // NORVES_ENABLE_STATS
