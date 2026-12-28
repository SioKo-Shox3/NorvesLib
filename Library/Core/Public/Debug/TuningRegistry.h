// GameThread 専用。Assets/Tuning の JSON は登録簿が読み込み、変更を監視する。
// 機能が読む JSON には、前回の読み込みか保存から編集した成分だけを丸めずに書き戻す。
// Vector3 と Color の元の値が 3 要素の配列でないときは、編集した項目の全成分を書き戻す。
#pragma once

#include "Container/PointerTypes.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Delegate/Delegate.h"
#include "Math/Vector3.h"
#include <cstdint>

namespace NorvesLib::Core
{
    class JsonDocument;
    namespace Asset
    {
        class FileChangeWatcher;
    }
}

namespace NorvesLib::Debug
{
    struct TuningSource
    {
        // 機能が読み込んだファイルをそのまま開けるパス。
        Core::Container::String Path;
        // 保存前に BOM を除いた全文を検査する。省略時は登録簿の検査だけを行う。
        Core::Delegate<bool, Core::Container::Span<const uint8_t>> Validate;
        // 機能側で読み直し、借用先を更新する。省略時は画面から再読込できない。
        Core::Delegate<bool> Reload;
        // 読み込み時の上限を BOM を含むバイト数で指定する。0 は上限なし。
        size_t MaximumBytes = 0;
    };

    enum class TuningType : uint8_t
    {
        Float,
        Int,
        Bool,
        Vector3,
        Color
    };

    template<typename T>
    struct TuningBinding
    {
        T* Value = nullptr;
        T DefaultValue{}; // 登録時に決めた値。再読込や保存では変えない。
    };

    // Type に対応する借用先だけが有効。Vector3 と Color（線形 RGB）は Vector を使う。
    struct TuningItem
    {
        Core::Container::String Name;
        Core::Container::String Label;
        TuningType Type;
        double Min;
        double Max;
        Core::Container::String Unit;
        TuningBinding<float> Float;
        TuningBinding<int32_t> Int;
        TuningBinding<bool> Bool;
        TuningBinding<Math::Vector3> Vector;
        Core::Container::String SourceKey;
        bool bHasKey = false;

        // 専用の JSON では、借用先の精度にそろえた値を成分ごとに比較する。
        struct SourceValues
        {
            double Components[3]{};
            bool operator==(const SourceValues&) const = default;
        };
        SourceValues SourceBaseline;
    };

    class TuningRegistry;

    class TuningGroup final
    {
        using String = Core::Container::String;

    public:
        ~TuningGroup();

        TuningGroup& Float(const String& name, float* value, float min, float max, const String& unit = {},
                           const String& label = {});
        TuningGroup& Int(const String& name, int32_t* value, int32_t min, int32_t max, const String& unit = {},
                         const String& label = {});
        TuningGroup& Bool(const String& name, bool* value, const String& label = {});
        TuningGroup& Vector3(const String& name, Math::Vector3* value, float min, float max,
                             const String& unit = {}, const String& label = {});
        TuningGroup& Color(const String& name, Math::Vector3* value, const String& label = {});

        // 配列から名前で要素を選ぶ [キー=名前] を作る。
        static String MakeSelector(const String& key, const String& name);

        // 直前の項目の場所をメンバー名、[添字]、[キー=値] で指定する。省略時は項目名をルートのキーにする。
        // 値の中の \ と ] の前には \ を付ける。名前を埋め込むときは MakeSelector を使う。
        TuningGroup& Key(const String& path);
        // 登録の最後に設定する。反映できないときは処理側で借用先を戻して false を返す。
        void SetChangedHandler(Core::Delegate<bool> handler);
        void NotifyChanged();
        // 機能側で専用の JSON を読み直したら、今の値を次の保存の基準にする。
        void MarkLoaded();

        const String& GetPath() const { return HasSource() ? m_Source.Path : m_Path; }
        bool HasSource() const { return !m_Source.Path.empty(); }
        bool CanReload() const { return !HasSource() || m_Source.Reload.IsBound(); }
        const String& GetName() const { return m_Name; }
        void SetLabel(const String& label) { m_Label = label; }
        const String& GetLabel() const { return m_Label; }
        size_t GetItemCount() const { return m_Items.size(); }
        // 項目の参照は次の項目登録またはグループの解除まで有効。
        const TuningItem& GetItem(size_t index) const { return m_Items[index]; }
        // 名前で項目を探し、見つからなければ nullptr を返す。返したポインタの有効期間は GetItem の参照と同じ。
        const TuningItem* FindItem(const String& name) const;
        const String& GetLastResult() const { return m_LastResult; }

        // 画面の入力を操作範囲に丸め、範囲外の値をログに残す。
        double ClampInput(const TuningItem& item, double value) const;
        void ResetToDefaults();
        bool Save();
        bool Reload();

    private:
        friend class TuningRegistry;
        TuningGroup(TuningRegistry* pRegistry, const String& name, const String& directory);

        TuningGroup& Add(TuningItem item);
        bool Apply(const TuningItem& item);
        bool SaveSource();
        bool ParseDocument(Core::Container::Span<const uint8_t> text, Core::JsonDocument& document);
        bool Load(bool bOnlyIfChanged, bool bAllowMissing);
        bool Fail(const char* message);

        TuningRegistry* m_pRegistry; // このグループを所有する登録簿を借りる。
        String m_Name;
        String m_Label;
        String m_Directory;
        String m_Path;
        String m_LastResult;
        TuningSource m_Source;
        Core::Delegate<bool> m_ChangedHandler;
        bool m_bCanSetKey = false;
        bool m_bPendingChange = false;
        Core::Container::VariableArray<TuningItem> m_Items;
        Core::Container::TUniquePtr<Core::JsonDocument> m_Document;
        uint64_t m_ContentHash = 0;
    };

    class TuningRegistry final
    {
    public:
        TuningRegistry();
        ~TuningRegistry();

        // 登録前に指定する。省略時は Assets/Tuning を使う。
        void SetDirectory(const Core::Container::String& directory);
        // 登録側は借用先が生きている間に解除する。解除と同時にグループのポインタも失効する。
        TuningGroup* RegisterGroup(const Core::Container::String& name);
        TuningGroup* RegisterGroup(const Core::Container::String& name, TuningSource source);
        TuningGroup* FindGroup(const Core::Container::String& name);
        void UnregisterGroup(TuningGroup* group);
        // グループを登録または解除するたびに進む通し番号。
        uint64_t GetGroupListRevision() const { return m_GroupListRevision; }
        size_t GetGroupCount() const { return m_Groups.size(); }
        TuningGroup* GetGroup(size_t index) { return m_Groups[index].get(); }
        const TuningGroup* GetGroup(size_t index) const { return m_Groups[index].get(); }

        void Poll(double elapsedSeconds);

    private:
        friend class TuningGroup;
        TuningGroup* RegisterGroupImpl(const Core::Container::String& name, TuningSource source);
        void Watch(const TuningGroup& group);
        void RefreshWatchBaseline();

        Core::Container::String m_Directory;
        Core::Container::VariableArray<Core::Container::TUniquePtr<TuningGroup>> m_Groups;
        uint64_t m_GroupListRevision = 0;
        Core::Container::TUniquePtr<Core::Asset::FileChangeWatcher> m_Watcher;
    };
} // 名前空間 NorvesLib::Debug
