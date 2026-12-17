// 実績の内部 ID とストアの API 名を対応付ける。
#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"

namespace NorvesLib::Modules::Store
{
    /** @brief GameThread 専用の実績対応表の一項目。 */
    struct StoreAchievementEntry
    {
        Core::Container::String InternalId;
        Core::Container::String ApiName;
    };

    /** @brief GameThread 専用。内部 ID と API 名はそれぞれ表の中で一意とする。 */
    class StoreAchievementTable
    {
    public:
        /** @brief JSON から表を読み直す。失敗時は表を空にし、outError に理由を入れて false を返す。 */
        bool LoadFromJson(const Core::Container::String& text, Core::Container::String& outError);

        /** @brief 内部 ID に対応する API 名を返す。未登録なら nullptr。戻り値は表の変更・破棄まで有効。 */
        [[nodiscard]] const Core::Container::String* FindApiName(Core::Container::StringView internalId) const;

        /** @brief 登録した実績の件数を返す。 */
        [[nodiscard]] size_t GetCount() const;

        /** @brief JSON に並んでいた順に全項目を参照する。 */
        [[nodiscard]] const Core::Container::VariableArray<StoreAchievementEntry>& GetEntries() const;

        /** @brief 全項目を削除する。 */
        void Clear();

    private:
        Core::Container::VariableArray<StoreAchievementEntry> m_Entries;
    };
}
