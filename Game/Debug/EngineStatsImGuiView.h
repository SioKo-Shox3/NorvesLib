#if defined(NORVES_ENABLE_IMGUI)

#pragma once

#include "Core/Public/Debug/DebugConfig.h"
#include "Core/Public/Rendering/RenderingCoordinator.h"
#include "ImGuiModule/IImGuiView.h"

#if NORVES_ENABLE_STATS
#include "Core/Public/Container/Containers.h"
#endif

namespace Game::Debug
{

    /**
     * @brief RenderingCoordinator の公開済み診断スナップショットを表示する ImGui ビュー
     *
     * RenderingCoordinator は Engine が所有し、このビューは登録側から借用したポインタを
     * 保持するだけである。RenderGraph の live object には触れず、RenderThread が公開した
     * 値コピーの mailbox だけをポーリングする。
     */
    class EngineStatsImGuiView final : public NorvesLib::Modules::Gui::IImGuiView
    {
    public:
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
