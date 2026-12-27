// 言語と UI 倍率に合わせて文字の atlas を更新し、描画中の旧 atlas の寿命を保つ。
#pragma once

#include "Asset/AssetFileReader.h"
#include "Container/PointerTypes.h"
#include "Rendering/RenderResourcesFwd.h"

namespace NorvesLib::Thread
{
    class JobSystem;
}

namespace NorvesLib::Core
{
    class StringTable;
}

namespace NorvesLib::Core::Rendering
{
    class RenderWorld;
}

namespace NorvesLib::Core::UI
{
    class UiTextStyles;
    struct UiFontServiceDesc;

    /// GameThread 専用。描画先と文字列表の寿命が尽きる前に Shutdown を呼ぶ。
    class UiFontService
    {
    public:
        /// 最後の言語・倍率の変化から焼き直しを始めるまでの既定の待ち時間。0.25 秒は根拠のない仮の値。
        /// 初期化時は UiSystemInitDesc::FontRebuildDebounceSeconds または UiFontServiceDesc::DebounceSeconds で、
        /// Bind 後は SetDebounceSeconds で変更できる。
        static constexpr float kDefaultDebounceSeconds = 0.25f;
        /// 旧 atlas の解放に必要な Tick 数と描画済みフレーム数（FRAME_PACKET_BUFFER_COUNT + 2）。
        /// 差し替え前に送ったパケットは待機中の FRAME_PACKET_BUFFER_COUNT 枚と描画中の 1 枚までで、
        /// RenderThread がそれを超える枚数を処理するまでに描画されるか、古いパケットとして捨てられる。
        static const uint32_t kRetireDelayFrames;

        UiFontService();
        ~UiFontService();
        UiFontService(const UiFontService&) = delete;
        UiFontService& operator=(const UiFontService&) = delete;

        /// 描画先に結び、登録先と描画済みフレーム数の取得元をそろえる。
        /// 結び付け済みの場合、描画先がない場合、スタイルの登録先が異なる場合は false を返す。
        /// 結び直すには先に Shutdown を呼ぶ。
        /// 文字列表があれば言語変更を購読し、現在の atlas を焼いた倍率として bakedUiScale を記録する。
        /// スタイル定義が空なら焼き直しを行わない。
        bool Bind(const UiFontServiceDesc& desc, UiTextStyles& styles, float bakedUiScale);
        /// 言語変更の購読を解除し、実行中の CPU 焼きを待って、到着済みで未反映のテクスチャと解放待ちの旧 atlas をすぐに手放す。
        /// Bind で結んだ登録先を使い、終了後に届いたハンドルは呼び戻し側で手放す。複数回呼び出せる。
        void Shutdown();
        /// GameThread で毎フレーム 1 回呼ぶ。差し替え後の Tick と描画の両方が進むまで旧 atlas を保持する。
        /// 描画済みフレーム数が巻き戻ったときはその値から数え直す。資源の消去を検出すると全スタイルを焼き直す。
        /// 最後の変化から待ち時間が経つと CPU 焼きを始め、焼き終わったスタイルのテクスチャを要求する。
        /// 呼び戻しでは結果を受け取り、すべての要求の成否が判明した次の Tick で成功分を差し替える。
        void Tick(float realDeltaSeconds, float currentUiScale);
        /// 焼き直しまでの待ち時間を秒で設定する。負の値は 0 秒として扱う。
        void SetDebounceSeconds(float seconds);
        /// デバウンス中、CPU 焼き中、またはテクスチャの要求から差し替えを処理するまでの待機中なら true を返す。
        bool IsRebuildPending() const;

    private:
        void HandleLanguageChanged(Container::AnsiStringView language);
        void StartBake();
        void QueueTextures();
        void ApplyTextures(uint64_t renderedFrames);

        struct State;
        Container::TUniquePtr<State> m_State;
    };

    struct UiFontServiceDesc
    {
        /// 焼き直しに使う読み込み元。値で保持するため、起動時の読み込み元が破棄された後も使える。
        Asset::AssetFileReader Reader;
        /// 描画先。テクスチャの登録先（GetRenderResources().Textures()）と旧 atlas の解放に使う描画済みフレーム数の取得元を兼ねる。
        /// Bind に必須で、Bind から Shutdown まで有効なものを渡す。
        Rendering::RenderWorld* RenderWorld = nullptr;
        /// 使用言語の変更を購読する文字列表。null のときは言語を監視せず、基本の文字で焼く。
        StringTable* Strings = nullptr;
        /// CPU 焼きのジョブの提出先。null や提出拒否では警告し、旧 atlas を使いながら待ち時間ごとに提出し直す。
        Thread::JobSystem* Jobs = nullptr;
        /// 最後に言語または倍率が変わってから焼き直しを始めるまでの待ち時間（秒）。
        float DebounceSeconds = UiFontService::kDefaultDebounceSeconds;
    };
}
