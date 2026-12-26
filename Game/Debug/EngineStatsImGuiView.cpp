#if defined(NORVES_ENABLE_IMGUI)

#include "EngineStatsImGuiView.h"

#include "Core/Public/Logging/LogMacros.h"

#if NORVES_ENABLE_STATS
#include "Core/Public/Debug/ChromeTraceWriter.h"
#include "Core/Public/Debug/Stats.h"
#include "Core/Public/Engine/Engine.h"

#include <cstdio>
#include <ctime>
#include <filesystem>
#include <system_error>
#endif

#include "imgui.h"

#if NORVES_ENABLE_STATS
#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#endif

namespace Game::Debug
{

#if NORVES_ENABLE_STATS
    EngineStatsImGuiView::~EngineStatsImGuiView()
    {
        ClearRenderingCoordinator();
    }

    bool EngineStatsImGuiView::OnKey(const NorvesLib::Core::Input::KeyEvent& event)
    {
        using namespace NorvesLib::Core::Input;

        if (event.Code != KeyCode::F3)
        {
            return false;
        }
        if (event.Action == InputAction::Pressed)
        {
            SetWindowOpen(!m_bWindowOpen);
        }
        // 長押しとキーを離したときも、下位の操作に F3 を渡さない。
        return true;
    }

    void EngineStatsImGuiView::SetWindowOpen(bool bOpen)
    {
        m_bWindowOpen = bOpen;
        if (!m_pRenderingCoordinator || m_bGPUTimingSubscribed == bOpen)
        {
            return;
        }
        if (bOpen)
        {
            m_pRenderingCoordinator->AddGPUTimingSubscriber();
        }
        else
        {
            m_pRenderingCoordinator->SetDebugOverlayTextureNamesRequested(false);
            m_pRenderingCoordinator->RemoveGPUTimingSubscriber();
        }
        m_bGPUTimingSubscribed = bOpen;
    }
#endif

    void EngineStatsImGuiView::SetRenderingCoordinator(
        NorvesLib::Core::Rendering::RenderingCoordinator* renderingCoordinator)
    {
#if NORVES_ENABLE_STATS
        if (m_pRenderingCoordinator == renderingCoordinator && m_pInputRouter)
        {
            return;
        }
        ClearRenderingCoordinator();
        m_pRenderingCoordinator = renderingCoordinator;
        if (m_pRenderingCoordinator)
        {
            if (auto* engine = NorvesLib::Core::Engine::GEngine)
            {
                m_pInputRouter = &engine->GetInputRouter();
                m_pInputRouter->RegisterController(this, NorvesLib::Core::Input::InputRouter::PriorityOverlay + 1);
            }
            SetWindowOpen(true);
        }
#else
        m_pRenderingCoordinator = renderingCoordinator;
        ResetCachedState();
#endif
    }

    void EngineStatsImGuiView::ClearRenderingCoordinator()
    {
#if NORVES_ENABLE_STATS
        if (m_pInputRouter)
        {
            m_pInputRouter->UnregisterController(this);
            m_pInputRouter = nullptr;
        }
        SetWindowOpen(false);
#endif
        m_pRenderingCoordinator = nullptr;
        ResetCachedState();
    }

    void EngineStatsImGuiView::OnImGui()
    {
#if NORVES_ENABLE_STATS
        if (!m_bWindowOpen)
        {
            return;
        }
        ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 40.0f, 0.0f), ImGuiCond_FirstUseEver);
        bool bOpen = true;
        const bool bWindowVisible = ImGui::Begin("Engine Statistics", &bOpen);
        if (!bOpen)
        {
            SetWindowOpen(false);
            ImGui::End();
            return;
        }
#else
        const bool bWindowVisible = ImGui::Begin("Engine Statistics");
#endif
        if (m_pRenderingCoordinator == nullptr)
        {
            if (bWindowVisible)
            {
#if NORVES_ENABLE_STATS
                ImGui::TextUnformatted("描画の統計をまだ取得できません");
#else
                ImGui::TextUnformatted("Rendering coordinator unavailable.");
#endif
            }
            ImGui::End();
            return;
        }

        if (!m_bFirstOnImGuiLogged)
        {
            LOG_INFO("EngineStats ImGui first OnImGui coordinator_available=1");
            m_bFirstOnImGuiLogged = true;
        }

        const NorvesLib::Core::Rendering::RenderingCoordinatorStatsSnapshot statsSnapshot =
            m_pRenderingCoordinator->GetStatsSnapshot();
        const NorvesLib::Debug::RenderingStats& stats = statsSnapshot.Stats;
        if (!m_bFirstStatsSnapshotLogged && statsSnapshot.PublicationSequence > 0)
        {
            LOG_INFO("EngineStats first stats snapshot sequence=%llu frame=%llu generated_draws=%u draw_calls=%u completed=%d",
                     static_cast<unsigned long long>(statsSnapshot.PublicationSequence),
                     static_cast<unsigned long long>(stats.FrameNumber),
                     statsSnapshot.GeneratedDrawCommandCount,
                     stats.DrawCalls,
                     statsSnapshot.bRenderFrameCompleted ? 1 : 0);
            m_bFirstStatsSnapshotLogged = true;
        }

        NorvesLib::Core::Rendering::RenderGraphDebugDumpSnapshot candidateDump;
        if (m_pRenderingCoordinator->TryGetRenderGraphDebugDumpSnapshot(
                m_KnownDumpPublicationSequence,
                candidateDump))
        {
            m_RenderGraphDump = candidateDump;
            m_KnownDumpPublicationSequence = candidateDump.PublicationSequence;
            m_bDumpRequestPending = false;
            if (!m_bFirstDumpSnapshotLogged)
            {
                LOG_INFO("EngineStats first dump snapshot sequence=%llu available=%d truncated=%d",
                         static_cast<unsigned long long>(candidateDump.PublicationSequence),
                         candidateDump.bAvailable ? 1 : 0,
                         candidateDump.bTruncated ? 1 : 0);
                m_bFirstDumpSnapshotLogged = true;
            }
        }

        const double now = ImGui::GetTime();
        if (!m_bInitialDumpRequested)
        {
            RequestRenderGraphDump(now);
            m_bInitialDumpRequested = true;
        }

        if (!bWindowVisible)
        {
#if NORVES_ENABLE_STATS
            // 窓が見えない間は名前の一覧を集めない
            m_pRenderingCoordinator->SetDebugOverlayTextureNamesRequested(false);
#endif
            ImGui::End();
            return;
        }

        if (statsSnapshot.PublicationSequence == 0)
        {
            ImGui::TextUnformatted("Render snapshot: waiting.");
        }
        else if (statsSnapshot.bRenderFrameCompleted)
        {
            ImGui::TextUnformatted("Render snapshot: completed.");
        }
        else
        {
            ImGui::TextUnformatted("Render snapshot: incomplete.");
        }

        ImGui::Text("FPS: %.1f", stats.FPS);
        ImGui::Text("Delta time: %.3f ms", stats.DeltaTime * 1000.0f);
        ImGui::Text("Draw commands: GT generated %u / RT authoritative %u",
                    statsSnapshot.GeneratedDrawCommandCount,
                    stats.DrawCalls);
        ImGui::Text("Triangles: %u", stats.TrianglesRendered);
        ImGui::Text("Visible objects: %u", stats.VisibleObjects);
        ImGui::Text("Batches: %u", stats.BatchCount);
        ImGui::Text("Instanced draw calls: %u", stats.InstancedDrawCalls);
        ImGui::Text("Saved draw calls: %u", stats.SavedDrawCalls);
        ImGui::Text("RenderGraph barriers: %u", stats.RenderGraphBarrierCount);
        ImGui::Text("RenderGraph transient acquires: %u", stats.RenderGraphTransientAcquireCount);

        ImGui::Separator();
        if (statsSnapshot.bGameThreadTimingsAvailable)
        {
            ImGui::Text("Collection: %.3f ms", stats.CollectionTimeMs);
            ImGui::Text("Culling: %.3f ms", stats.CullingTimeMs);
            ImGui::Text("Batching: %.3f ms", stats.BatchingTimeMs);
            ImGui::Text("Command generation: %.3f ms", stats.CommandGenerationTimeMs);
        }
        else
        {
            ImGui::TextUnformatted("Collection: unavailable.");
            ImGui::TextUnformatted("Culling: unavailable.");
            ImGui::TextUnformatted("Batching: unavailable.");
            ImGui::TextUnformatted("Command generation: unavailable.");
        }
        if (statsSnapshot.bRenderFrameTimingAvailable)
        {
            ImGui::Text("Render frame: %.3f ms", stats.RenderFrameTimeMs);
        }
        else
        {
            ImGui::TextUnformatted("Render frame: unavailable.");
        }
        if (statsSnapshot.bGPUTimeAvailable)
        {
            ImGui::Text("Latest completed GPU: %.3f ms", stats.GPUTimeMs);
        }
        else
        {
            ImGui::TextUnformatted("Latest completed GPU: unavailable.");
        }
        if (statsSnapshot.bTotalFrameTimeAvailable)
        {
            ImGui::Text("Total frame: %.3f ms", stats.TotalFrameTimeMs);
        }
        else
        {
            ImGui::TextUnformatted("Total frame: unavailable.");
        }

#if NORVES_ENABLE_STATS
        DrawFrameStats(now);
#endif

        const bool bRenderGraphOpen = ImGui::CollapsingHeader("RenderGraph");
        if (bRenderGraphOpen)
        {
            if (ImGui::Button("Refresh"))
            {
                RequestRenderGraphDump(now);
            }
            else if (!m_bDumpRequestPending && now >= m_NextAutomaticDumpRequestTime)
            {
                RequestRenderGraphDump(now);
            }

            if (m_bDumpRequestPending)
            {
                ImGui::TextUnformatted("RenderGraph capture pending.");
            }

            if (m_KnownDumpPublicationSequence == 0)
            {
                ImGui::TextUnformatted("No RenderGraph capture has been published.");
            }
            else if (!m_RenderGraphDump.bAvailable)
            {
                ImGui::TextUnformatted("RenderGraph capture unavailable:");
                ImGui::TextUnformatted(m_RenderGraphDump.UnavailableReason.c_str());
            }
            else
            {
                ImGui::Text("Captured frame: %llu, sequence: %llu",
                            static_cast<unsigned long long>(m_RenderGraphDump.FrameNumber),
                            static_cast<unsigned long long>(m_RenderGraphDump.PublicationSequence));
                if (m_RenderGraphDump.bTruncated)
                {
                    ImGui::TextUnformatted("Warning: RenderGraph dump was truncated.");
                }
                if (m_RenderGraphDump.Text.empty())
                {
                    ImGui::TextUnformatted("RenderGraph dump is empty.");
                }
                else
                {
                    ImGui::BeginChild("RenderGraphDump", ImVec2(0.0f, 240.0f), true,
                                      ImGuiWindowFlags_HorizontalScrollbar);
                    ImGui::TextUnformatted(m_RenderGraphDump.Text.c_str());
                    ImGui::EndChild();
                }
            }
        }

#if NORVES_BUILD_DEVELOPMENT
        DrawShaderReloadSection();
#endif
#if NORVES_ENABLE_STATS
        DrawTimelineSection();
        DrawDebugOverlaySection();
#endif

        ImGui::End();
    }

#if NORVES_BUILD_DEVELOPMENT
    void EngineStatsImGuiView::DrawShaderReloadSection()
    {
        if (!ImGui::CollapsingHeader("シェーダー"))
        {
            return;
        }

        NorvesLib::Core::Rendering::ShaderReloadReport report;
        const bool bHasReport = m_pRenderingCoordinator->GetLastShaderReloadReport(report);
        if (ImGui::Button("シェーダーを再読み込み (F11)"))
        {
            // この要求の番号を覚え、結果の番号がそれ以上になったときだけ待ち表示を消す。
            m_RequestedShaderReloadSerial = m_pRenderingCoordinator->RequestShaderReload();
            m_bShaderReloadPending = true;
        }
        else if (m_bShaderReloadPending && bHasReport && report.Serial >= m_RequestedShaderReloadSerial)
        {
            m_bShaderReloadPending = false;
        }

        if (m_bShaderReloadPending)
        {
            ImGui::TextUnformatted("再読み込みを待っています");
        }
        else if (!bHasReport)
        {
            ImGui::TextUnformatted("まだ再読み込みしていません");
        }

        if (!bHasReport)
        {
            return;
        }

        ImGui::Text("世代 %llu  変更 %u 件  差し替え %u 件  失敗 %u 件",
                    static_cast<unsigned long long>(report.Generation),
                    report.ChangedCount, report.RebuiltCount, report.FailedCount);

        ImGui::PushTextWrapPos(0.0f);
        for (const auto& failure : report.Failures)
        {
            ImGui::TextUnformatted(failure.Filename.c_str());
            ImGui::TextUnformatted(failure.ErrorMessage.c_str());
        }
        if (!report.RestartRequiredPasses.empty())
        {
            ImGui::TextUnformatted("次のパスは再起動するまで前のシェーダーで描きます");
            for (const auto& passName : report.RestartRequiredPasses)
            {
                ImGui::TextUnformatted(passName.c_str());
            }
        }
        ImGui::PopTextWrapPos();
    }
#endif

#if NORVES_ENABLE_STATS
    namespace
    {
        using NorvesLib::Debug::PerfBudgetChecker;
        using NorvesLib::Debug::PerfBudgetItem;

        const ImVec4 ViolationColor(1.0f, 0.35f, 0.35f, 1.0f);

        bool BeginTimingTable(const char* id, const char* nameColumn, bool bScroll)
        {
            ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Resizable;
            if (bScroll)
            {
                flags |= ImGuiTableFlags_ScrollY;
            }
            const float height = bScroll ? ImGui::GetTextLineHeightWithSpacing() * 10.0f : 0.0f;
            if (!ImGui::BeginTable(id, 6, flags, ImVec2(0.0f, height)))
            {
                return false;
            }
            ImGui::TableSetupColumn(nameColumn, ImGuiTableColumnFlags_WidthStretch);
            const float width = ImGui::GetFontSize() * 4.5f;
            ImGui::TableSetupColumn("p50 (ms)", ImGuiTableColumnFlags_WidthFixed, width);
            ImGui::TableSetupColumn("p95 (ms)", ImGuiTableColumnFlags_WidthFixed, width);
            ImGui::TableSetupColumn("p99 (ms)", ImGuiTableColumnFlags_WidthFixed, width);
            ImGui::TableSetupColumn("標本数", ImGuiTableColumnFlags_WidthFixed, width);
            ImGui::TableSetupColumn("予算 (ms)", ImGuiTableColumnFlags_WidthFixed, width);
            if (bScroll)
            {
                ImGui::TableSetupScrollFreeze(0, 1);
            }
            ImGui::TableHeadersRow();
            return true;
        }

        void DrawTimingRow(const char* name, const NorvesLib::Debug::FrameStatsPercentiles& timing,
                           float budgetMs, bool bViolating)
        {
            if (bViolating)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ViolationColor);
            }
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::Text("%s%s", bViolating ? "超過 " : "", name);
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("%s", name);
            }

            ImGui::TableSetColumnIndex(1);
            if (timing.SampleCount == 0)
            {
                ImGui::TextUnformatted("未計測");
            }
            else
            {
                ImGui::Text("%.3f", timing.P50);
                ImGui::TableSetColumnIndex(2);
                ImGui::Text("%.3f", timing.P95);
                ImGui::TableSetColumnIndex(3);
                ImGui::Text("%.3f", timing.P99);
                ImGui::TableSetColumnIndex(4);
                ImGui::Text("%u", timing.SampleCount);
            }
            ImGui::TableSetColumnIndex(5);
            if (budgetMs > 0.0f)
            {
                ImGui::Text("%.3f", budgetMs);
            }
            else
            {
                ImGui::TextUnformatted("なし");
            }
            if (bViolating)
            {
                ImGui::PopStyleColor();
            }
        }

        void DrawMemoryAmount(const char* label, uint64_t bytes, bool bValid)
        {
            if (bValid)
            {
                ImGui::Text("%s  %.2f MB", label, static_cast<double>(bytes) / (1024.0 * 1024.0));
            }
            else
            {
                ImGui::Text("%s  未計測", label);
            }
        }

        void DrawVideoMemory(const NorvesLib::Core::Rendering::RenderWorld& world)
        {
            const auto& memory = world.GetVideoMemoryBreakdown();
            const auto& checker = world.GetPerfBudgetChecker();
            ImGui::SeparatorText("ビデオメモリ");
            if (checker.IsVideoMemoryNearLimit())
            {
                ImGui::TextColored(ViolationColor, "予算の 90%% を超えました（85%% を下回るまで表示）");
            }
            const float budgetMB = checker.GetSettings().VideoMemoryMB;
            if (budgetMB > 0.0f)
            {
                const bool bViolating = checker.IsViolating(PerfBudgetItem::VideoMemory);
                ImGui::TextColored(bViolating ? ViolationColor : ImGui::GetStyleColorVec4(ImGuiCol_Text),
                                   "設定した予算  %.2f MB%s", budgetMB, bViolating ? "  超過" : "");
            }

            DrawMemoryAmount("ヒープの使用量", memory.HeapUsageBytes, memory.bHeapValid);
            const bool bHasBudget = memory.bHeapValid && memory.HeapBudgetBytes > 0u;
            DrawMemoryAmount("ヒープの予算", memory.HeapBudgetBytes, bHasBudget);
            ImGui::SameLine();
            if (bHasBudget)
            {
                ImGui::Text("（使用率 %.1f%%）", 100.0 * memory.HeapUsageBytes / memory.HeapBudgetBytes);
            }
            else
            {
                ImGui::TextUnformatted("（使用率 未計測）");
            }
            DrawMemoryAmount("仮想テクスチャの目標", memory.VirtualTextureTargetBytes, memory.bLimited);
            DrawMemoryAmount("ジオメトリの目標", memory.GeometryTargetBytes, memory.bLimited);
            DrawMemoryAmount("影の目標", memory.ShadowMapTargetBytes, memory.bLimited);
            DrawMemoryAmount("固定プールの確保量", memory.FixedPoolBytes, world.HasVideoMemoryPoolStats());
            DrawMemoryAmount(memory.bNonPoolEstimated ? "プール以外の使用量（見込み）" : "プール以外の使用量",
                             memory.NonPoolBytes, world.HasVideoMemoryPoolStats() && (memory.bHeapValid || memory.bNonPoolEstimated));
            DrawMemoryAmount("一時テクスチャとバッファのプールの使用量", memory.TransientPoolBytes, memory.bTransientPoolValid);
            DrawMemoryAmount("数えていない分（概算）", memory.UnaccountedBytes, memory.bUnaccountedValid);
        }
    }

    void EngineStatsImGuiView::DrawFrameStats(double now)
    {
        ImGui::SeparatorText("直近のフレームの時間");
        auto* engine = NorvesLib::Core::Engine::GEngine;
        if (!engine || !engine->GetRenderWorld().IsInitialized())
        {
            ImGui::TextUnformatted("描画の初期化が終わると統計を表示します");
            return;
        }

        const auto& world = engine->GetRenderWorld();
        const auto& checker = world.GetPerfBudgetChecker();
        const auto& budget = checker.GetSettings();
        const bool bFrameOver = checker.IsViolating(PerfBudgetItem::Frame);
        const bool bGameThreadOver = checker.IsViolating(PerfBudgetItem::GameThread);
        const bool bRenderThreadOver = checker.IsViolating(PerfBudgetItem::RenderThread);
        const bool bGPUOver = checker.IsViolating(PerfBudgetItem::GPU);
        const bool bViolating = bFrameOver || bGameThreadOver || bRenderThreadOver || bGPUOver ||
                                checker.IsViolating(PerfBudgetItem::Pass) || checker.IsViolating(PerfBudgetItem::VideoMemory);
        ImGui::TextColored(bViolating ? ViolationColor : ImGui::GetStyleColorVec4(ImGuiCol_Text),
                           "ヒッチ %llu 件  予算違反の累計 %llu 件%s",
                           static_cast<unsigned long long>(world.GetHitchCount()),
                           static_cast<unsigned long long>(checker.GetTotalViolationCount()), bViolating ? "  超過中" : "");

        // 直近 300 フレームのコピーと並べ替えを両方の表で共有する。
        if (now >= m_NextFrameStatsUpdateTime)
        {
            m_FrameStats = world.GetFrameStatsSnapshot();
            m_NextFrameStatsUpdateTime = now + 0.25;
        }

        if (BeginTimingTable("FrameTimings", "項目", false))
        {
            DrawTimingRow("フレーム間隔", m_FrameStats.FrameMs, budget.FrameMs, bFrameOver);
            DrawTimingRow("GameThread", m_FrameStats.GameThreadMs, budget.GameThreadMs, bGameThreadOver);
            DrawTimingRow("RenderThread", m_FrameStats.RenderThreadMs, budget.RenderThreadMs, bRenderThreadOver);
            DrawTimingRow("GPU", m_FrameStats.GPUMs, budget.GPUMs, bGPUOver);
            ImGui::EndTable();
        }

        DrawPassTimings(checker);
        DrawVideoMemory(world);
    }

    void EngineStatsImGuiView::DrawPassTimings(const PerfBudgetChecker& checker)
    {
        ImGui::SeparatorText("パスごとの GPU 時間");
        ImGui::Checkbox("全件を表示", &m_bShowAllPasses);
        ImGui::SameLine();
        constexpr size_t passLimit = 8;
        const size_t total = m_FrameStats.Passes.size();
        const size_t shown = m_bShowAllPasses || total <= passLimit ? total : passLimit;
        ImGui::Text("%zu / %zu 件", shown, total);
        if (total == 0)
        {
            ImGui::TextUnformatted("未計測");
            return;
        }

        if (shown < total && checker.IsViolating(PerfBudgetItem::Pass))
        {
            size_t hiddenViolations = 0;
            for (size_t i = shown; i < total; ++i)
            {
                if (checker.IsPassViolating(m_FrameStats.Passes[i].Name))
                {
                    ++hiddenViolations;
                }
            }
            if (hiddenViolations > 0)
            {
                ImGui::TextColored(ViolationColor, "表示していないパスのうち %zu 件が予算超過中です", hiddenViolations);
            }
        }

        // 写しの先頭から p95 が大きい順に表示する。
        if (BeginTimingTable("PassTimings", "パス名", m_bShowAllPasses))
        {
            for (size_t i = 0; i < shown; ++i)
            {
                const auto& pass = m_FrameStats.Passes[i];
                float budgetMs = 0.0f;
                for (const auto& budget : checker.GetSettings().Passes)
                {
                    if (budget.Name == pass.Name)
                    {
                        budgetMs = budget.Ms;
                        break;
                    }
                }
                DrawTimingRow(pass.Name.c_str(), pass.GPUMs, budgetMs, checker.IsPassViolating(pass.Name));
            }
            ImGui::EndTable();
        }
    }

    void EngineStatsImGuiView::DrawTimelineSection()
    {
        if (!ImGui::CollapsingHeader("タイムライン"))
        {
            return;
        }

        const NorvesLib::Debug::FrameTimeline& timeline = NorvesLib::Debug::StatsManager::Get().GetFrameTimeline();
        const bool bTimelineEnabled = timeline.IsEnabled();
        if (!bTimelineEnabled)
        {
            ImGui::TextUnformatted("タイムラインは無効です（--perf-timeline=off）");
        }

        char buttonLabel[96] = {};
        std::snprintf(buttonLabel, sizeof(buttonLabel), "直近 %u フレームを Chrome trace に書き出す",
                      static_cast<unsigned>(NorvesLib::Debug::FrameTimelineDefaultFrameWindow));
        ImGui::BeginDisabled(!bTimelineEnabled);
        if (ImGui::Button(buttonLabel))
        {
            ExportRecentTimeline();
        }
        ImGui::EndDisabled();

        if (!m_LastPerfTraceMessage.empty())
        {
            ImGui::TextUnformatted(m_LastPerfTraceMessage.c_str());
        }
        ImGui::Text("捨てた区間の総数: %llu", static_cast<unsigned long long>(timeline.GetTotalDroppedCount()));
    }

    void EngineStatsImGuiView::ExportRecentTimeline()
    {
        // PerfTrace にローカル時刻を使った名前で書き出す。同名のファイルがあれば -2 から -1000 まで順に試す。
        // 空いている名前がない場合や、ファイルの有無を確認できない場合は書き出さない。
        const std::time_t nowTime = std::time(nullptr);
        std::tm localTime = {};
        localtime_s(&localTime, &nowTime);
        char stamp[32] = {};
        std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &localTime);
        char pathBuffer[128] = {};
        char message[512] = {};
        std::error_code errorCode;
        bool bFound = false;
        for (unsigned suffix = 1; suffix <= 1000; ++suffix)
        {
            if (suffix == 1)
            {
                std::snprintf(pathBuffer, sizeof(pathBuffer), "PerfTrace/NorvesLib-%s.perf.json", stamp);
            }
            else
            {
                std::snprintf(pathBuffer, sizeof(pathBuffer), "PerfTrace/NorvesLib-%s-%u.perf.json", stamp, suffix);
            }

            const bool bExists = std::filesystem::exists(std::filesystem::path(pathBuffer), errorCode);
            if (errorCode)
            {
                break;
            }
            if (!bExists)
            {
                bFound = true;
                break;
            }
        }
        if (!bFound)
        {
            if (errorCode)
            {
                std::snprintf(message, sizeof(message), "書き出せませんでした: ファイルの有無を確認できませんでした: %s",
                              errorCode.message().c_str());
            }
            else
            {
                std::snprintf(message, sizeof(message), "書き出せませんでした: 空いているファイル名がありません");
            }
            m_LastPerfTraceMessage = NorvesLib::Core::Container::String(message);
            NORVES_LOG_WARNING("Trace", "%s", message);
            return;
        }
        const NorvesLib::Core::Container::String path(pathBuffer);

        const NorvesLib::Debug::FrameTimeline& timeline = NorvesLib::Debug::StatsManager::Get().GetFrameTimeline();
        NorvesLib::Core::Container::String error;
        uint64_t eventCount = 0;
        if (NorvesLib::Debug::ChromeTraceWriter::ExportRecent(
                timeline, NorvesLib::Debug::FrameTimelineRange::LastFrames(NorvesLib::Debug::FrameTimelineDefaultFrameWindow), path,
                &error, &eventCount))
        {
            std::snprintf(message, sizeof(message), "書き出しました: %s（区間 %llu 件）", path.c_str(),
                          static_cast<unsigned long long>(eventCount));
            NORVES_LOG_INFO("Trace", "Chrome trace を書き出しました: %s(区間 %llu 件)", path.c_str(),
                            static_cast<unsigned long long>(eventCount));
        }
        else
        {
            std::snprintf(message, sizeof(message), "書き出せませんでした: %s", error.c_str());
            NORVES_LOG_WARNING("Trace", "Chrome trace を書き出せませんでした: %s", error.c_str());
        }
        m_LastPerfTraceMessage = NorvesLib::Core::Container::String(message);
    }

    void EngineStatsImGuiView::DrawDebugOverlaySection()
    {
        using NorvesLib::Core::Rendering::DebugOverlayMode;
        using NorvesLib::Core::Rendering::DebugOverlaySelection;

        const bool bOpen = ImGui::CollapsingHeader("デバッグ表示");
        // 名前の一覧は、この欄を開いている間だけ RenderThread に集めさせる
        m_pRenderingCoordinator->SetDebugOverlayTextureNamesRequested(bOpen);
        if (!bOpen)
        {
            return;
        }

        NorvesLib::Core::Container::VariableArray<NorvesLib::Core::Container::String> latestNames;
        const uint64_t namesFrame = m_pRenderingCoordinator->CopyDebugOverlayTextureNames(latestNames);
        if (namesFrame != m_DebugOverlayTextureNamesFrame)
        {
            std::sort(latestNames.begin(), latestNames.end(),
                      [](const NorvesLib::Core::Container::String& lhs, const NorvesLib::Core::Container::String& rhs) {
                          return std::strcmp(lhs.c_str(), rhs.c_str()) < 0;
                      });
            m_DebugOverlayTextureNames = std::move(latestNames);
            m_DebugOverlayTextureNamesFrame = namesFrame;
        }

        DebugOverlaySelection selection = m_pRenderingCoordinator->GetDebugOverlaySelection();
        bool bChanged = false;

        const char* const noneLabel = "（なし）";
        if (ImGui::BeginCombo("テクスチャ", selection.IsActive() ? selection.Name.c_str() : noneLabel))
        {
            if (ImGui::Selectable(noneLabel, !selection.IsActive()))
            {
                selection.Name.clear();
                bChanged = true;
            }
            for (const NorvesLib::Core::Container::String& name : m_DebugOverlayTextureNames)
            {
                const bool bSelected = selection.Name == name;
                if (ImGui::Selectable(name.c_str(), bSelected))
                {
                    selection.Name = name;
                    bChanged = true;
                }
                if (bSelected)
                {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }

        // 表示名の順序は DebugOverlayMode の値と起動引数の rgb、heat、vector に対応する。
        const char* const modeLabels[] = {"色", "ヒートマップ", "ベクトルの色相"};
        int mode = static_cast<int>(selection.Mode);
        if (ImGui::Combo("形", &mode, modeLabels, 3))
        {
            selection.Mode = static_cast<DebugOverlayMode>(mode);
            bChanged = true;
        }

        float range[2] = {selection.RangeMin, selection.RangeMax};
        if (ImGui::InputFloat2("範囲（最小・最大）", range, "%.4g"))
        {
            // 最小 < 最大の有限の値だけを採る（入力の途中の不正な値は採らない）
            if (std::isfinite(range[0]) && std::isfinite(range[1]) && range[0] < range[1])
            {
                selection.RangeMin = range[0];
                selection.RangeMax = range[1];
                bChanged = true;
            }
        }

        if (bChanged)
        {
            m_pRenderingCoordinator->SetDebugOverlaySelection(selection);
        }

        if (namesFrame == 0)
        {
            ImGui::TextUnformatted("名前の一覧を待っている（描画のグラフが次のフレームに集める）");
        }
        else
        {
            ImGui::Text("フレーム %llu の名前つきテクスチャ: %u 個",
                        static_cast<unsigned long long>(namesFrame),
                        static_cast<unsigned int>(m_DebugOverlayTextureNames.size()));
        }
        ImGui::TextUnformatted("デバッグ表示より前に宣言されたパス（遅延描画では Upscale まで、パストレースでは ToneMapping まで）が公開したテクスチャを、最後の出力の前に全画面で描く");
    }
#endif

    void EngineStatsImGuiView::ResetCachedState()
    {
        m_RenderGraphDump = {};
        m_KnownDumpPublicationSequence = 0;
        m_NextAutomaticDumpRequestTime = 0.0;
        m_bDumpRequestPending = false;
        m_bInitialDumpRequested = false;
        m_bFirstOnImGuiLogged = false;
        m_bFirstStatsSnapshotLogged = false;
        m_bFirstDumpSnapshotLogged = false;
#if NORVES_BUILD_DEVELOPMENT
        m_RequestedShaderReloadSerial = 0;
        m_bShaderReloadPending = false;
#endif
#if NORVES_ENABLE_STATS
        m_FrameStats = {};
        m_NextFrameStatsUpdateTime = 0.0;
        m_bShowAllPasses = false;
        m_DebugOverlayTextureNames.clear();
        m_DebugOverlayTextureNamesFrame = 0;
#endif
    }

    void EngineStatsImGuiView::RequestRenderGraphDump(double now)
    {
        m_pRenderingCoordinator->RequestRenderGraphDebugDump();
        m_bDumpRequestPending = true;
        m_NextAutomaticDumpRequestTime = now + 1.0;
    }

} // namespace Game::Debug

#endif // NORVES_ENABLE_IMGUI
