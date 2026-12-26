// 開発構成で派生データをディスクに保存し、次回の起動でも利用する。
// 環境変数 NORVES_DDC_DIR で保存先を指定できる。相対パスの基準は実行ファイルのディレクトリ。
// 未指定なら実行ファイルの隣の DerivedData を使い、最初に保存するときに作成する。
#pragma once

#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Diagnostics/BuildInfo.h"
#include "Thread/Mutex.h"
#include <cstdint>

namespace NorvesLib::Core::Asset
{
    struct DerivedDataKey
    {
        /** @brief ファイル名に使う種別。半角の英小文字、数字、下線だけで 1 文字以上。 */
        Container::String Kind;
        Container::String Fingerprint;
        uint32_t AlgorithmVersion = 0;
        Container::String BuildConfiguration = Diagnostics::GetBuildInfo().Config;
    };

    struct DerivedDataCacheSettings
    {
        /** @brief 空なら環境変数または既定の保存先を使う。 */
        Container::String Directory;

        /** @brief 種別ごとに残す世代数。4 は根拠のない仮の値。0 は 1 として扱う。 */
        uint32_t MaxGenerationsPerKind = 4;
    };

    /** @brief 複数のスレッドから利用できる派生データのキャッシュ。Release では読み書きしない。 */
    class DerivedDataCache
    {
    public:
        DerivedDataCache();

        void ApplySettings(const DerivedDataCacheSettings& settings);
        DerivedDataCacheSettings GetSettings() const;
        bool IsEnabled() const;

        /**
         * @brief 鍵と内容の検査に成功したときだけ outBytes を置き換える。
         * 2 GiB を超えるファイルは削除して false を返す。例外時は削除せずに false を返す。
         */
        bool TryRead(const DerivedDataKey& key, Container::VariableArray<uint8_t>& outBytes);

        /**
         * @brief ファイルを置き換え、同じ種別の古い世代を上限まで整理する。
         * 見出しと鍵を含めて 2 GiB を超える場合は書き込まずに false を返す。例外時も false を返す。
         */
        bool Store(const DerivedDataKey& key, Container::Span<const uint8_t> bytes);

    private:
        mutable Thread::Mutex m_Mutex;
        DerivedDataCacheSettings m_Settings;
    };
} // namespace NorvesLib::Core::Asset
