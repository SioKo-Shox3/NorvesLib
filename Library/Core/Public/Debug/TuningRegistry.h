// GameThread 専用。各システムが所有する調整値をグループごとに読み書きする。
#pragma once

#include "Container/PointerTypes.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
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
        T DefaultValue{};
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

        const String& GetName() const { return m_Name; }
        void SetLabel(const String& label) { m_Label = label; }
        const String& GetLabel() const { return m_Label; }
        size_t GetItemCount() const { return m_Items.size(); }
        // 項目の参照は次の項目登録またはグループの解除まで有効。
        const TuningItem& GetItem(size_t index) const { return m_Items[index]; }
        // 名前で項目を探し、見つからなければ nullptr を返す。返したポインタの有効期間は GetItem の参照と同じ。
        const TuningItem* FindItem(const String& name) const;
        const String& GetLastResult() const { return m_LastResult; }

        // 画面などからの入力を登録簿と同じ規則で丸め、範囲外の値をログに残す。
        double ClampInput(const TuningItem& item, double value) const;
        void ResetToDefaults();
        bool Save();
        bool Reload();

    private:
        friend class TuningRegistry;
        TuningGroup(TuningRegistry* pRegistry, const String& name, const String& directory);

        TuningGroup& Add(TuningItem item);
        void Apply(const TuningItem& item);
        bool ParseDocument(Core::Container::Span<const uint8_t> text, Core::JsonDocument& document);
        bool Load(bool bOnlyIfChanged, bool bAllowMissing);
        bool Fail(const char* message);

        TuningRegistry* m_pRegistry; // このグループを所有する登録簿を借りる。
        String m_Name;
        String m_Label;
        String m_Directory;
        String m_Path;
        String m_LastResult;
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
        void UnregisterGroup(TuningGroup* group);
        size_t GetGroupCount() const { return m_Groups.size(); }
        TuningGroup* GetGroup(size_t index) { return m_Groups[index].get(); }
        const TuningGroup* GetGroup(size_t index) const { return m_Groups[index].get(); }

        void Poll(double elapsedSeconds);

    private:
        friend class TuningGroup;
        void Watch(const TuningGroup& group);
        void RefreshWatchBaseline();

        Core::Container::String m_Directory;
        Core::Container::VariableArray<Core::Container::TUniquePtr<TuningGroup>> m_Groups;
        Core::Container::TUniquePtr<Core::Asset::FileChangeWatcher> m_Watcher;
    };
} // 名前空間 NorvesLib::Debug
