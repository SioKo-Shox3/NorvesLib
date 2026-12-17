// postprocess-weather.v1 の仮の天候表から、環境の状態に最初に合う行を選ぶ。
#pragma once

#include "Container/PointerTypes.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/StringView.h"
#include "Container/VariableArray.h"
#include <cstdint>

namespace NorvesLib::Core::Asset
{
    class TextAssetReloadTracker;
}

namespace NorvesLib::Core::Environment
{
    struct EnvironmentState;
}

namespace NorvesLib::Modules::Cinematic
{
    /** @brief 天候表が参照する雨量、雲量、基準の高さでの霧の密度、時刻。 */
    struct PostProcessWeatherInputs
    {
        float RainIntensity = 0.0f;
        float CloudCover = 0.0f;
        float FogDensity = 0.0f;
        float TimeOfDayHours = 12.0f;
    };

    /** @brief 共有の環境状態から天候表の入力を取り出す。 */
    [[nodiscard]] PostProcessWeatherInputs MakePostProcessWeatherInputs(const Core::Environment::EnvironmentState& state);

    /** @brief 行の重みを補間する軸。 */
    enum class PostProcessWeatherAxis : uint8_t { Rain, Cloud, Fog };

    /** @brief 両端を含む区間。省略した欄は行の選択を制限しない。 */
    struct PostProcessWeatherRange
    {
        float Min = 0.0f;
        float Max = 0.0f;
        bool bSet = false;
    };

    /** @brief プロファイル名、同時に満たす区間、補間軸とその両端の重み。時刻は日をまたげる。 */
    struct PostProcessWeatherEntry
    {
        Core::Container::AnsiString Profile;
        PostProcessWeatherRange Rain, Cloud, Fog, Hours;
        PostProcessWeatherAxis Axis = PostProcessWeatherAxis::Rain;
        float WeightAtMin = 1.0f;
        float WeightAtMax = 1.0f;
    };

    /** @brief 遷移時間と優先順に並ぶ最大 32 行の表。同梱する表とプロファイルの値は仮。 */
    struct PostProcessWeatherMap
    {
        float BlendSeconds = 4.0f;
        Core::Container::VariableArray<PostProcessWeatherEntry> Entries;
    };

    /** @brief 選んだ名前は表から借りる。表の変更、再読み込み、破棄でビューは失効する。 */
    struct PostProcessWeatherChoice
    {
        bool bFound = false;
        Core::Container::AnsiStringView Profile;
        float Weight = 0.0f;
    };

    /** @brief postprocess-weather.v1 を読み、成功時だけ表を更新する。失敗時は欄の位置と理由を返す。 */
    bool ParsePostProcessWeatherMapJson(Core::Container::Span<const uint8_t> bytes, PostProcessWeatherMap& outMap,
        Core::Container::String& outError);

    /** @brief 上から最初に合う行を選び、軸の区間内の位置に応じて重みを線形補間する。 */
    [[nodiscard]] PostProcessWeatherChoice EvaluatePostProcessWeatherMap(const PostProcessWeatherMap& map,
        const PostProcessWeatherInputs& inputs);

    /** @brief 主スレッドでファイルを追跡し、最後に正常に読めた天候表を保持する。 */
    class PostProcessWeatherMapSource
    {
    public:
        PostProcessWeatherMapSource();
        ~PostProcessWeatherMapSource();
        PostProcessWeatherMapSource(PostProcessWeatherMapSource&&) noexcept;
        PostProcessWeatherMapSource& operator=(PostProcessWeatherMapSource&&) noexcept;
        PostProcessWeatherMapSource(const PostProcessWeatherMapSource&) = delete;
        PostProcessWeatherMapSource& operator=(const PostProcessWeatherMapSource&) = delete;

        /** @brief 保持値を初期化し、Assets からの相対パスを追跡する。 */
        bool SetSource(const Core::Container::AnsiString& assetRoot, Core::Container::AnsiStringView path);
        /** @brief 前フレームからの秒数で変更を調べ、新しい正常な表を採ったときだけ true を返す。 */
        bool Poll(double deltaSeconds);
        /** @brief 追跡開始後に正常な表を採ったかを返す。 */
        bool HasMap() const { return m_bHasMap; }
        /** @brief 最後に採った表を返す。初回の読み込み前は既定の空の表を返す。 */
        const PostProcessWeatherMap& GetMap() const { return m_Map; }
        /** @brief 最後の読み込みで発生したエラーを返す。正常時は空。 */
        const Core::Container::String& GetLastError() const { return m_LastError; }

    private:
        Core::Container::TUniquePtr<Core::Asset::TextAssetReloadTracker> m_Tracker;
        PostProcessWeatherMap m_Map;
        Core::Container::String m_LastError;
        bool m_bHasMap = false;
        bool m_bReadFailed = false;
    };
}
