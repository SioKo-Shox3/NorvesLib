// カットシーンの文書とプレビューを管理し、編集画面からの依頼を処理する。
#include "Cutscene/CutsceneEditorConfig.h"
#if NORVES_CUTSCENE_EDITOR
#pragma once

#include "Cinematic/CutscenePlayer.h"
#include "Core/Public/Asset/TextAssetReloadTracker.h"
#include "Core/Public/Container/PointerTypes.h"
#include "Core/Public/GameMode/ISubRoutine.h"
#include "Cutscene/CutsceneEditorState.h"
#include "Cutscene/CutsceneEditorView.h"
#include "Cutscene/CutsceneEditorViewport.h"

namespace Game::Cutscene
{
    class GameCutsceneBridge;
    class GameCutsceneHost;

    /// 編集中はプレイヤーを一時停止し、再生ヘッドの位置を Seek で反映する。
    class CutsceneEditorSubRoutine final : public NorvesLib::Core::GameMode::ISubRoutine
    {
    public:
        CutsceneEditorSubRoutine(GameCutsceneBridge& bridge, NorvesLib::Core::Container::String filePath);
        ~CutsceneEditorSubRoutine() override;
        void Enter(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
        void Tick(NorvesLib::Core::GameMode::GameModeContext& ctx, float deltaTime) override;
        void Leave(NorvesLib::Core::GameMode::GameModeContext& ctx) override;
        const char* DebugName() const override { return "CutsceneEditorSubRoutine"; }

        /// 道具を閉じ、アクターを戻し終えたら true。
        [[nodiscard]] bool IsClosed() const;

    private:
        void LoadDocument();
        void PollDocument(float deltaTime);
        void ReconcileDocument(const NorvesLib::Core::Asset::AssetBlob& blob);
        [[nodiscard]] bool Save(bool bOverwriteConfirmed);
        [[nodiscard]] NorvesLib::Modules::Cinematic::Timeline BuildPreview();
        void RestartPlayer();
        void AdvancePlayhead(float deltaTime);
        void PreparePlayer();
        [[nodiscard]] bool ApplyPreview(bool& bSeeked);
        void Close(NorvesLib::Core::GameMode::GameModeContext& ctx);

        struct ViewRegistration
        {
            ~ViewRegistration();
            void Reset();
            CutsceneEditorView* View = nullptr;
        };

        GameCutsceneBridge& m_Bridge;
        CutsceneEditorState m_State;
        CutsceneEditorViewport m_Viewport;
        CutsceneEditorView m_View;
        // プレイヤーがアクターを返し終わるまでホストを保持する。
        NorvesLib::Core::Container::TUniquePtr<GameCutsceneHost> m_Host;
        // Leave を通らない場合もプレイヤーの破棄後に登録を外す。
        ViewRegistration m_Registration;
        NorvesLib::Modules::Cinematic::CutscenePlayer m_Player;
        NorvesLib::Core::Asset::TextAssetReloadTracker m_ReloadTracker;
        // 文書の基になったファイルを BOM も含めて保持する。
        NorvesLib::Core::Container::String m_DiskBytes;
        double m_LargeFileElapsed = 0.0;
        bool m_bEditHeld = false; // 前の Tick で編集中のため外部更新の取り込みを保留したか
        uint64_t m_AppliedRevision = 0;
        uint32_t m_AppliedTrackFlagsSerial = 0;
        NorvesLib::Modules::Cinematic::TimelineTick m_AppliedPlayhead = -1;
        double m_TickRemainder = 0.0;
        bool m_bClosed = false;
    };
} // namespace Game::Cutscene

#endif
