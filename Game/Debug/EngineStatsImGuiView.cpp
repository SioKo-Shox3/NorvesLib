#if defined(NORVES_ENABLE_IMGUI)

#include "EngineStatsImGuiView.h"

#include "Core/Public/Logging/LogMacros.h"

#if NORVES_ENABLE_STATS
#include "Core/Public/Debug/ChromeTraceWriter.h"
#include "Core/Public/Debug/Stats.h"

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

    void EngineStatsImGuiView::SetRenderingCoordinator(
        NorvesLib::Core::Rendering::RenderingCoordinator* renderingCoordinator)
    {
        m_pRenderingCoordinator = renderingCoordinator;
        ResetCachedState();
    }

    void EngineStatsImGuiView::ClearRenderingCoordinator()
    {
        m_pRenderingCoordinator = nullptr;
        ResetCachedState();
    }

    void EngineStatsImGuiView::OnImGui()
    {
        const bool bWindowVisible = ImGui::Begin("Engine Statistics");
        if (m_pRenderingCoordinator == nullptr)
        {
            if (bWindowVisible)
            {
                ImGui::TextUnformatted("Rendering coordinator unavailable.");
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
