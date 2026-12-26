#if defined(NORVES_ENABLE_IMGUI)

#pragma once

#include "Core/Public/Debug/DebugConfig.h"
#include "Core/Public/Rendering/RenderingCoordinator.h"
#include "ImGuiModule/IImGuiView.h"

#if NORVES_ENABLE_STATS
#include "Core/Public/Container/Containers.h"
#include "Core/Public/Debug/FrameStatsHistory.h"
#include "Core/Public/Debug/PerfBudget.h"
#include "Core/Public/Input/IInputController.h"
#include "Core/Public/Input/InputRouter.h"
#endif

namespace Game::Debug
{

    /**
     * @brief 描画の統計とフレーム履歴を表示する ImGui ビュー
     *
     * 描画中の RenderGraph には触れず、エンジンが公開した統計の写しを使う。
     */
    class EngineStatsImGuiView final : public NorvesLib::Modules::Gui::IImGuiView
#if NORVES_ENABLE_STATS
                                   , public NorvesLib::Core::Input::IInputController
#endif
    {
    public:
#if NORVES_ENABLE_STATS
        EngineStatsImGuiView() = default;
        ~EngineStatsImGuiView() override;
        EngineStatsImGuiView(const EngineStatsImGuiView&) = delete;
        EngineStatsImGuiView& operator=(const EngineStatsImGuiView&) = delete;

        bool OnKey(const NorvesLib::Core::Input::KeyEvent& event) override;
        const char* DebugName() const override { return GetViewName(); }
#endif
        void SetRenderingCoordinator(NorvesLib::Core::Rendering::RenderingCoordinator* renderingCoordinator);
        void ClearRenderingCoordinator();

        void OnImGui() override;

        const char* GetViewName() const override
        {
            return "EngineStats";
        }

    private:
        void ResetCachedState();
        void RequestRenderGraphDump(double now);
#if NORVES_BUILD_DEVELOPMENT
        void DrawShaderReloadSection();

        uint64_t m_RequestedShaderReloadSerial = 0;
        bool m_bShaderReloadPending = false;
#endif
#if NORVES_ENABLE_STATS
        void SetWindowOpen(bool bOpen);
        void DrawFrameStats(double now);
        void DrawPassTimings(const NorvesLib::Debug::PerfBudgetChecker& checker);

        // 窓を閉じても F3 を受け取れるよう、入力の登録はビューを外すまで保つ。
        NorvesLib::Core::Input::InputRouter* m_pInputRouter = nullptr;
        bool m_bWindowOpen = true;
        bool m_bGPUTimingSubscribed = false;
        bool m_bShowAllPasses = false;
        double m_NextFrameStatsUpdateTime = 0.0;
        NorvesLib::Debug::FrameStatsHistorySnapshot m_FrameStats;

        // タイムライン(CPU の区間のリング)の見出しと、直近のフレームを Chrome trace へ書き出すボタン
        void DrawTimelineSection();
        void ExportRecentTimeline();

        // 最後に書き出したときの結果の 1 行
        NorvesLib::Core::Container::String m_LastPerfTraceMessage;

        // 「デバッグ表示」の欄: 名前つきテクスチャを選んで全画面に重ねる（名前・形・範囲）
        void DrawDebugOverlaySection();

        // 欄が開いている間に RenderThread から写した名前の一覧（名前の順に並べ替えて持つ）
        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String> m_DebugOverlayTextureNames;
        uint64_t m_DebugOverlayTextureNamesFrame = 0;
#endif

        // Engine/RenderWorld が所有する借用ポインタ。delete しない。
        NorvesLib::Core::Rendering::RenderingCoordinator* m_pRenderingCoordinator = nullptr;
        NorvesLib::Core::Rendering::RenderGraphDebugDumpSnapshot m_RenderGraphDump;
        uint64_t m_KnownDumpPublicationSequence = 0;
        double m_NextAutomaticDumpRequestTime = 0.0;
        bool m_bDumpRequestPending = false;
        bool m_bInitialDumpRequested = false;
        bool m_bFirstOnImGuiLogged = false;
        bool m_bFirstStatsSnapshotLogged = false;
        bool m_bFirstDumpSnapshotLogged = false;
    };

} // namespace Game::Debug

#endif // NORVES_ENABLE_IMGUI
