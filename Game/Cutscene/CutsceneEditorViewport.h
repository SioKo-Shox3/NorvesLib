// カットシーン編集中の自由なカメラとアクターの操作、キーの取り込みを宣言する。
#include "Cutscene/CutsceneEditorConfig.h"
#if NORVES_CUTSCENE_EDITOR
#pragma once

#include "Cinematic/CameraDirector.h"
#include "Cinematic/Timeline.h"
#include "Core/Public/Container/String.h"
#include "Core/Public/Container/VariableArray.h"
#include "Core/Public/Input/FreeFlyCameraController.h"
#include "Input/CameraInputCollector.h"

namespace NorvesLib::Core::GameMode
{
    struct GameModeContext;
}

namespace Game::Cutscene
{
    struct CutsceneEditorState;
    class GameCutsceneBridge;

    class CutsceneEditorViewport
    {
    public:
        /// 編集を始めるときにアクターの論理名を集め、自由なカメラの入力を登録する。
        void Enter(NorvesLib::Core::GameMode::GameModeContext& ctx, GameCutsceneBridge& bridge);
        /// プレイヤーの反映後に毎フレーム呼ぶ。Seek か差し替えをしたフレームでは bSeekedThisFrame が true になる。
        void Tick(NorvesLib::Core::GameMode::GameModeContext& ctx, CutsceneEditorState& state, bool bSeekedThisFrame, float deltaTime);
        /// 編集を終えるときに自由なカメラのショットと入力の登録を外す。2 回呼んでもよい。
        void Leave(NorvesLib::Core::GameMode::GameModeContext& ctx);
        /// 右の区画の下に自由なカメラ、キーの取り込み、アクターの選択の操作を描く。
        void DrawImGui(CutsceneEditorState& state);

    private:
        struct CameraKeyTarget
        {
            int32_t Track = -1;
            int32_t Shot = -1;
            uint64_t Revision = 0;

            bool operator==(const CameraKeyTarget&) const = default;
        };

        static CameraKeyTarget FindCameraKeyTarget(const CutsceneEditorState& state, NorvesLib::Modules::Cinematic::TimelineTick tick);
        void DrawCameraKeyButton(const CutsceneEditorState& state);
        void WriteCameraKey(CutsceneEditorState& state);
        void InitializeCamera(const NorvesLib::Modules::Cinematic::CameraDirector& director);
        void ReleaseCamera();
        void TickCamera(CutsceneEditorState& state, bool bSeekedThisFrame, float deltaTime);
        void TickActor(NorvesLib::Core::GameMode::GameModeContext& ctx, CutsceneEditorState& state, bool bSeekedThisFrame);

        GameCutsceneBridge* m_Bridge = nullptr;
        Input::CameraInputCollector m_Collector;
        bool m_bRegistered = false;
        NorvesLib::Core::Input::FreeFlyCameraController m_Controller;
        NorvesLib::Modules::Cinematic::ShotHandle m_Shot;
        NorvesLib::Core::Rendering::CameraProxy m_Camera;
        CameraKeyTarget m_CameraKeyTarget;
        bool m_bRequestCameraKey = false;
        bool m_bReleaseTracking = false;

        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String> m_ActorNames;
        size_t m_SelectedActor = 0;
        uint64_t m_DisplayedActorId = 0;
        bool m_bActorHasParent = false;
        float m_Position[3]{};
        float m_RotationDegrees[3]{};
        bool m_bSetPosition = false;
        bool m_bSetRotation = false;
        bool m_bRequestActorKey = false;
    };
} // namespace Game::Cutscene

#endif
