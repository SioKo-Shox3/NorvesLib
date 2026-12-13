// 世界地図で発見済みのセルを記録し、描画と保存に使う行単位のランを取り出す。
#pragma once

#include "Core/Public/Scene/MapTransform.h"
#include <cstdint>

namespace NorvesLib::Core
{
    class JsonValue;
    class JsonWriter;
}

namespace Game::UI::Map
{
    namespace Container = NorvesLib::Core::Container;
    namespace Scene = NorvesLib::Core::Scene;

    // 同じ行で左から右へ連続する発見済みのセル。
    struct DiscoveredGridRun
    {
        uint32_t Row = 0;
        uint32_t Start = 0;
        uint32_t Length = 0;
    };

    class DiscoveredGrid
    {
    public:
        static constexpr uint32_t DefaultWidth = 128;
        static constexpr uint32_t DefaultHeight = 128;
        static constexpr int64_t FormatVersion = 1;

        // 全セルを未発見に戻す。セル総数は件数の戻り値に収まる大きさとする。
        bool Initialize(const Scene::MapTransform& transform, uint32_t width = DefaultWidth,
                        uint32_t height = DefaultHeight, Container::String* outError = nullptr);
        bool IsInitialized() const { return !m_Words.empty(); }
        uint32_t GetWidth() const { return IsInitialized() ? m_Width : 0; }
        uint32_t GetHeight() const { return IsInitialized() ? m_Height : 0; }

        // セルの中心がワールド XZ 平面上の円の内側または円周上にあれば発見済みとする。
        // 新たに発見したセルの数を返す。
        uint32_t Reveal(double worldX, double worldZ, double radiusMeters);
        bool IsRevealed(uint32_t column, uint32_t row) const;
        uint32_t CountRevealed() const;
        void Clear();

        bool IsDirty() const { return m_bDirty; }
        void ClearDirty() { m_bDirty = false; }

        // 上の行から順に、各行のランを左から右へ格納して out を置き換える。
        void BuildRuns(Container::VariableArray<DiscoveredGridRun>& out) const;

        // 開いているオブジェクトに格子の版・寸法・ランを書き込む。
        void WriteJsonFields(NorvesLib::Core::JsonWriter& writer) const;
        Container::String ToJson() const;
        // 初期化時の格子寸法と一致する保存値を読む。失敗時は発見状態と変更フラグを保つ。
        bool ReadJson(const NorvesLib::Core::JsonValue& object, Container::String* outError = nullptr);
        bool FromJsonText(const Container::String& text, Container::String* outError = nullptr);

    private:
        Scene::MapTransform m_Transform;
        Container::VariableArray<uint64_t> m_Words;
        uint32_t m_Width = 0;
        uint32_t m_Height = 0;
        uint32_t m_WordsPerRow = 0;
        bool m_bDirty = false;
    };
}
