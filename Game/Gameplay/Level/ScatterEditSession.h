// 開発中に散布の個体を選び、手作業の修正を JSON に保存する。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Container/PointerTypes.h"
#include "Core/Public/Math/Vector3.h"
#include "Core/Public/Scatter/ScatterEdits.h"

namespace NorvesLib::Core::Asset
{
    struct CookedScatterData;
}

namespace NorvesLib::Core::Scatter
{
    class ScatterSystem;
}

namespace Game::LevelEdit
{
    /// 焼いた個体の世界座標と姿勢。回転は YawRadians と同じ向き。
    struct ScatterEditInstance
    {
        double PositionX = 0.0;
        double PositionY = 0.0;
        double PositionZ = 0.0;
        double YawDegrees = 0.0;
        double Scale = 1.0;
    };

    struct ScatterEditSelection
    {
        NorvesLib::Core::Container::AnsiString Id;
        NorvesLib::Core::Container::AnsiString Species;
        bool bHasInstance = false;
        ScatterEditInstance Instance;
        bool bHasRecord = false;
        NorvesLib::Core::Scatter::ScatterEditRecord Record;
        /// 種の名前、乱数の種、最小間隔が現在の設定と一致するか。
        bool bMatchesSettings = false;
    };

    /// ゲームスレッドで使う。結び付け先の ScatterSystem はセッションより長く保つ。
    /// 記録に位置の Y は持たず、焼くときに地形の高さに地表からの差を足す。
    /// 保存しても、焼き直すまで世界の中の見た目は変わらない。
    class ScatterEditSession
    {
        using Text = NorvesLib::Core::Container::AnsiString;
        using Record = NorvesLib::Core::Scatter::ScatterEditRecord;
        using EditSet = NorvesLib::Core::Scatter::ScatterEditSet;
        using System = NorvesLib::Core::Scatter::ScatterSystem;

    public:
        bool Bind(const System& system, const Text& scatterName, const Text& path, Text& message,
                  bool bDiscardUnsaved = false);
        bool CheckBinding(Text& message) const;
        bool SelectInstance(const NorvesLib::Math::Vector3& point, float radius, Text& message);
        bool SelectRecord(size_t index, Text& message);
        bool GetSelection(ScatterEditSelection& out, Text& message) const;

        bool SetPosition(double x, double z, Text& message);
        bool SetHeightOffset(double meters, Text& message);
        bool SetYawDegrees(double degrees, Text& message);
        bool SetScale(double scale, Text& message);
        bool Remove(Text& message);
        bool CancelEdit(Text& message);
        /// 名前が空なら空いている名前を付け、成功時は追加した記録を選ぶ。
        bool Add(uint32_t speciesIndex, const Text& name, double x, double z, double yawDegrees,
                 double scale, Text& message);
        /// 散布が外れていても、開いたときのファイルに保存する。
        bool Save(Text& message);

        /// 自動配置では元のセルの位置、追加では記録の位置を返す。設定が合わないときは false。
        bool TryGetMarkOrigin(const Record& record, NorvesLib::Math::Vector3& out) const;

        /// 以下は手元の控え。散布が外れても未保存の内容を参照できる。
        bool HasUnsavedChanges() const;
        const Text& GetScatterName() const;
        NorvesLib::Core::Container::Span<const Text> GetSpeciesNames() const;
        size_t GetRecordCount() const;
        /// 範囲外なら nullptr。次の編集または結び付けまで有効。
        const Record* GetRecord(size_t index) const;

    private:
        enum class Change
        {
            Position,
            HeightOffset,
            Yaw,
            Scale,
            Remove,
            Cancel
        };

        bool MatchesSettings(const Record& record) const;
        bool Apply(Change change, Text& message, double value = 0.0, double z = 0.0);
        bool CommitEdits(EditSet&& edits, Text& message);
        void SelectId(const Record& id, const ScatterEditInstance* instance);

        const System* m_pSystem = nullptr;
        uint32_t m_Handle = 0;
        NorvesLib::Core::Container::TSharedPtr<const NorvesLib::Core::Asset::CookedScatterData> m_Data;
        Text m_ScatterName;
        NorvesLib::Core::Container::VariableArray<Text> m_SpeciesNames;
        // 種表と同じ順で、スペックから求めた丸め前の間隔を持つ。
        NorvesLib::Core::Container::VariableArray<double> m_MinSpacings;
        Text m_Path;
        bool m_bFileExisted = false;
        NorvesLib::Core::Container::VariableArray<uint8_t> m_SavedBytes;
        EditSet m_Edits;
        bool m_bDirty = false;
        bool m_bHasSelection = false;
        Record m_SelectedId;
        bool m_bHasInstance = false;
        ScatterEditInstance m_Instance;
    };
} // namespace Game::LevelEdit

#endif // NORVES_BUILD_DEVELOPMENT
