// 散布の個体を編集する欄と、地形に重ねる修正の印。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if defined(NORVES_ENABLE_IMGUI) && NORVES_BUILD_DEVELOPMENT

#include "Gameplay/Level/ScatterEditSession.h"

namespace NorvesLib::Core::Engine
{
    class Engine;
} // namespace NorvesLib::Core::Engine

namespace Game::LevelEdit
{
    class ScatterEditPanel
    {
        using Text = NorvesLib::Core::Container::AnsiString;
        using Point = NorvesLib::Math::Vector3;
        using Engine = NorvesLib::Core::Engine::Engine;

    public:
        void OnImGui();
        bool NeedsGroundPoint() const;
        void Tick(Engine& engine, const Point* camera, const Point* ground);
        void ResetModeState();

    private:
        enum class Action
        {
            ChooseScatter, Open, DiscardAndOpen, Pick, SelectRecord, Move, Yaw, Scale, Height,
            Remove, Cancel, Add, Save
        };

        struct Command
        {
            Action Type;
            Text Name;
            Text Path;
            size_t Index = 0;
            double Value = 0.0;
            double Scale = 1.0;
        };

        struct Row
        {
            NorvesLib::Core::Scatter::ScatterEditRecord Record;
            bool bMatchesSettings = false;
            Point Origin;
            Point Target;
        };

        Command& Enqueue(Action type);
        void Execute(const Command& command, Engine& engine, const Point* ground);
        void RefreshRows();
        void RefreshSelection(bool bResetInputs);
        void DrawMarks(Engine& engine, const Point& camera) const;
        void ShowSelection();
        void ShowRecords();

        ScatterEditSession m_Session;
        NorvesLib::Core::Container::VariableArray<Command> m_Commands;

        // 開こうとしているファイルと、実際に保存するファイルを区別する。
        Text m_ChosenName;
        char m_Path[1024] = {};
        float m_Radius = 4.0f;
        double m_Yaw = 0.0;
        double m_Scale = 1.0;
        double m_Height = 0.0;
        uint32_t m_AddSpecies = 0;
        char m_AddName[129] = {};
        double m_AddYaw = 0.0;
        double m_AddScale = 1.0;
        bool m_bDrawMarks = true;
        float m_Distance = 100.0f;

        // 画面にはモードの更新時に写した値だけを渡す。
        NorvesLib::Core::Container::VariableArray<Text> m_Names;
        NorvesLib::Core::Container::VariableArray<Text> m_Species;
        NorvesLib::Core::Container::VariableArray<Row> m_Rows;
        Text m_OpenName;
        Text m_OpenPath;
        Text m_Result;
        bool m_bExpanded = false;
        bool m_bBound = false;
        bool m_bDirty = false;
        bool m_bSelected = false;
        ScatterEditSelection m_Selection;
        Point m_SelectedPoint;
    };
} // namespace Game::LevelEdit

#endif // NORVES_ENABLE_IMGUI && NORVES_BUILD_DEVELOPMENT
