// 編集画面の依頼に応じて文書を読み書きし、再生ヘッドの位置を世界に反映する。
#include "Cutscene/CutsceneEditorConfig.h"
#if NORVES_CUTSCENE_EDITOR

#include "Cutscene/CutsceneEditorSubRoutine.h"

#include "Core/Public/Asset/AssetFileReader.h"
#include "Core/Public/GameMode/IGameModeController.h"
#include "Core/Public/Platform/PlatformFile.h"
#include "Cutscene/GameCutsceneHost.h"
#include "ImGuiModule/IImGuiView.h"
#include "Logging/LogMacros.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace Game::Cutscene
{
    namespace Asset = NorvesLib::Core::Asset;
    namespace Cinematic = NorvesLib::Modules::Cinematic;
    namespace Gui = NorvesLib::Modules::Gui;
    using NorvesLib::Core::Container::String;
    using NorvesLib::Core::Container::VariableArray;
    using NorvesLib::Core::GameMode::GameModeContext;
    using Cinematic::TimelineTick;

    namespace
    {
        String DiskBytes(const Asset::AssetBlob& blob)
        {
            String bytes(blob.GetSize(), '\0');
            if (!blob.IsEmpty())
                std::memcpy(&bytes[0], blob.GetData(), blob.GetSize());
            return bytes;
        }

        bool MatchesDiskBytes(const Asset::AssetBlob& blob, const String& bytes)
        {
            return blob.GetSize() == bytes.size() &&
                   (blob.IsEmpty() || std::memcmp(blob.GetData(), bytes.data(), bytes.size()) == 0);
        }

        String DocumentText(const Asset::AssetBlob& blob)
        {
            auto bytes = blob.GetSpan();
            // 通常の再生で使う ReadTimelineJsonUtf8 と同様に BOM を読み飛ばす。
            if (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF)
                bytes = bytes.subspan(3);
            String text;
            text.append(reinterpret_cast<const char*>(bytes.data()), bytes.size());
            return text;
        }

        struct SavedTrackFlags
        {
            Cinematic::TimelineTrackKind Kind;
            String Name;
            CutsceneEditorTrackFlags Flags;
            bool bUsed = false;
        };

        VariableArray<SavedTrackFlags> CaptureTrackFlags(const CutsceneEditorState& state)
        {
            const auto& tracks = state.Model.GetTimeline().Tracks;
            VariableArray<SavedTrackFlags> saved;
            saved.reserve(tracks.size());
            for (size_t i = 0; i < tracks.size(); ++i)
            {
                const auto flags = i < state.TrackFlags.size() ? state.TrackFlags[i] : CutsceneEditorTrackFlags{};
                saved.push_back({tracks[i].Kind, tracks[i].Name, flags});
            }
            return saved;
        }

        void RestoreTrackFlagsAndSelection(CutsceneEditorState& state, VariableArray<SavedTrackFlags>& saved)
        {
            const auto& tracks = state.Model.GetTimeline().Tracks;
            VariableArray<CutsceneEditorTrackFlags> flags(tracks.size());
            int32_t selectedTrack = -1;
            for (size_t i = 0; i < tracks.size(); ++i)
            {
                // 種別と名前が同じトラックには、文書に出てくる順に設定と選択を引き継ぐ。
                for (size_t j = 0; j < saved.size(); ++j)
                {
                    auto& entry = saved[j];
                    if (!entry.bUsed && entry.Kind == tracks[i].Kind && entry.Name == tracks[i].Name)
                    {
                        flags[i] = entry.Flags;
                        if (state.SelectedTrack >= 0 && j == static_cast<size_t>(state.SelectedTrack))
                            selectedTrack = static_cast<int32_t>(i);
                        entry.bUsed = true;
                        break;
                    }
                }
            }
            state.TrackFlags = std::move(flags);
            state.SelectedTrack = selectedTrack;
            ++state.TrackFlagsSerial;
        }

        const char* ReadError(Asset::AssetReadStatus status)
        {
            switch (status)
            {
            case Asset::AssetReadStatus::InvalidRequest:
            case Asset::AssetReadStatus::InvalidPath: return "ファイルのパスが無効です";
            case Asset::AssetReadStatus::InvalidAssetRoot: return "アセットの読み込み元が無効です";
            case Asset::AssetReadStatus::FileNotFound: return "ファイルが見つかりません";
            case Asset::AssetReadStatus::OpenFailed: return "ファイルを開けませんでした";
            case Asset::AssetReadStatus::SizeQueryFailed: return "ファイルのサイズを取得できませんでした";
            case Asset::AssetReadStatus::SizeTooLarge: return "ファイルが読み込みサイズの上限を超えています";
            default: return "ファイルの内容を読み込めませんでした";
            }
        }
    }

    CutsceneEditorSubRoutine::CutsceneEditorSubRoutine(GameCutsceneBridge& bridge, String filePath)
        : m_Bridge(bridge), m_View(m_State, m_Viewport)
    {
        m_State.FilePath = std::move(filePath);
    }

    CutsceneEditorSubRoutine::~CutsceneEditorSubRoutine() = default;

    CutsceneEditorSubRoutine::ViewRegistration::~ViewRegistration()
    {
        Reset();
    }

    void CutsceneEditorSubRoutine::ViewRegistration::Reset()
    {
        if (View)
        {
            Gui::UnregisterImGuiView(View);
            View = nullptr;
        }
    }

    void CutsceneEditorSubRoutine::Enter(GameModeContext& ctx)
    {
        if (m_bClosed || m_Registration.View)
            return;

        m_Host = NorvesLib::Core::Container::MakeUnique<GameCutsceneHost>(m_Bridge, ctx);
        m_Viewport.Enter(ctx, m_Bridge);
        LoadDocument();
        Gui::RegisterImGuiView(&m_View);
        m_Registration.View = &m_View;
        NORVES_LOG_INFO_F("Cutscene", "CUTSCENE_EDITOR opened path=%s result=%s",
                          m_State.FilePath.c_str(), m_State.bDocumentLoaded ? "ok" : "failed");
    }

    void CutsceneEditorSubRoutine::LoadDocument()
    {
        m_State.LoadDiagnostics.Clear();
        m_State.LintDiagnostics.Clear();
        m_State.StatusMessage.clear();
        const auto file = Asset::AssetFileReader().Read(m_State.FilePath);
        if (!file.Succeeded())
            m_State.LoadDiagnostics.AddError({}, ReadError(file.Status));

        auto savedFlags = CaptureTrackFlags(m_State);
        if (!file.Succeeded() || !m_State.Model.LoadFromText(DocumentText(file.Blob), m_State.LoadDiagnostics))
        {
            if (m_Player.IsActive())
                m_Player.Abort();
            m_State.bDocumentLoaded = false;
            m_State.PlayerStatus = CutsceneEditorPlayerStatus::NotLoaded;
            return;
        }

        RestoreTrackFlagsAndSelection(m_State, savedFlags);
        m_DiskBytes = DiskBytes(file.Blob);
        m_LargeFileElapsed = 0.0;
        m_State.ResolvedPath = file.Path.GetResolvedPath();
        m_State.bDocumentLoaded = true;
        m_State.LoadDiagnostics.Clear();
        m_State.bExternalChangePending = false;
        m_State.LoopStart = 0;
        m_State.LoopEnd = m_State.Model.GetTimeline().Duration;
        m_State.Playhead = std::clamp<TimelineTick>(m_State.Playhead, 0, m_State.LoopEnd);
        m_TickRemainder = 0.0;

        // 監視には相対パスが必要なので、絶対パスなら親ディレクトリを基点にする。
        if (file.Path.IsAbsolute())
        {
            const size_t name = m_State.ResolvedPath.FindLast('/') + 1;
            m_ReloadTracker = Asset::TextAssetReloadTracker(m_State.ResolvedPath.substr(0, name));
            m_ReloadTracker.SetPath(m_State.ResolvedPath.substr(name));
        }
        else
        {
            m_ReloadTracker.SetPath(m_State.FilePath);
        }
        RestartPlayer();
    }

    void CutsceneEditorSubRoutine::PollDocument(float deltaTime)
    {
        if (m_ReloadTracker.GetLastReadStatus() == Asset::AssetReadStatus::SizeTooLarge)
        {
            constexpr double interval = 0.25;
            if (std::isfinite(deltaTime) && deltaTime > 0.0f)
                m_LargeFileElapsed += deltaTime;
            if (m_LargeFileElapsed < interval)
                return;
            m_LargeFileElapsed = std::fmod(m_LargeFileElapsed, interval);
            // 上限を超える前と同じ内容に戻った場合も、次の読み込みで照合する。
            m_ReloadTracker.Reset();
        }

        Asset::AssetBlob blob;
        const auto result = m_ReloadTracker.Poll(deltaTime, blob);
        if (result == Asset::TextAssetPollResult::ReadFailed &&
            m_ReloadTracker.GetLastReadStatus() == Asset::AssetReadStatus::SizeTooLarge)
        {
            const auto file = Asset::AssetFileReader().Read(m_State.FilePath);
            if (file.Succeeded())
                ReconcileDocument(file.Blob);
            else
                m_State.StatusMessage = ReadError(file.Status);
            return;
        }

        m_LargeFileElapsed = 0.0;
        if (result == Asset::TextAssetPollResult::Changed)
            ReconcileDocument(blob);
        else if (result == Asset::TextAssetPollResult::ReadFailed)
            m_State.StatusMessage = ReadError(m_ReloadTracker.GetLastReadStatus());
    }

    void CutsceneEditorSubRoutine::ReconcileDocument(const Asset::AssetBlob& blob)
    {
        if (MatchesDiskBytes(blob, m_DiskBytes))
        {
            m_State.bExternalChangePending = false;
            return;
        }

        Cinematic::TimelineDiagnostics diagnostics;
        auto savedFlags = CaptureTrackFlags(m_State);
        switch (m_State.Model.ReloadFrom(DocumentText(blob), diagnostics))
        {
        case Cinematic::TimelineReloadResult::Reloaded:
            RestoreTrackFlagsAndSelection(m_State, savedFlags);
            m_State.StatusMessage = "外部の変更を読み込みました";
            [[fallthrough]];
        case Cinematic::TimelineReloadResult::Unchanged:
            m_DiskBytes = DiskBytes(blob);
            m_State.LoadDiagnostics.Clear();
            m_State.bExternalChangePending = false;
            break;
        case Cinematic::TimelineReloadResult::KeptUnsavedEdits:
            m_State.bExternalChangePending = true;
            break;
        case Cinematic::TimelineReloadResult::Rejected:
            m_State.LoadDiagnostics = std::move(diagnostics);
            m_State.StatusMessage = "外部の変更を読み込めませんでした(文書は保ちました)";
            break;
        }
    }

    bool CutsceneEditorSubRoutine::Save(bool bOverwriteConfirmed)
    {
        if (!m_State.bDocumentLoaded)
            return false;

        String text;
        if (!m_State.Model.BuildSaveText(text))
        {
            m_State.StatusMessage = "保存できませんでした: 文書を JSON に変換できませんでした";
            return false;
        }

        if (!bOverwriteConfirmed)
        {
            const auto file = Asset::AssetFileReader().Read(m_State.FilePath);
            if (!file.Succeeded() || !MatchesDiskBytes(file.Blob, m_DiskBytes))
            {
                m_State.bExternalChangePending = true;
                // 次の監視までに元の内容に戻っても、保留を解除できるようにする。
                if (m_ReloadTracker.GetLastReadStatus() != Asset::AssetReadStatus::SizeTooLarge)
                    m_ReloadTracker.Reset();
                if (!file.Succeeded())
                {
                    m_State.StatusMessage = "ファイルを確認できなかったため保存を止めました。";
                    m_State.StatusMessage += ReadError(file.Status);
                }
                else
                {
                    m_State.StatusMessage = "外部でファイルが変わったため保存を止めました。もう一度保存すると上書きの確認が出ます";
                }
                return false;
            }
        }

        const NorvesLib::Core::Container::Span<const uint8_t> bytes(
            reinterpret_cast<const uint8_t*>(text.data()), text.size());
        const auto result = NorvesLib::Core::Platform::WriteFileAtomic(m_State.ResolvedPath, bytes, true);
        if (!result.bSuccess)
        {
            m_State.StatusMessage = "保存できませんでした: ";
            m_State.StatusMessage += result.Message;
            return false;
        }

        m_State.Model.MarkSaved();
        m_DiskBytes = std::move(text);
        m_LargeFileElapsed = 0.0;
        m_ReloadTracker.Reset();
        Asset::AssetBlob synced;
        (void)m_ReloadTracker.Poll(0.0, synced);
        m_State.bExternalChangePending = false;
        m_State.StatusMessage = "保存しました";
        NORVES_LOG_INFO_F("Cutscene", "CUTSCENE_EDITOR saved path=%s", m_State.ResolvedPath.c_str());
        return true;
    }

    Cinematic::Timeline CutsceneEditorSubRoutine::BuildPreview()
    {
        auto preview = m_State.Model.GetTimeline();
        auto& flags = m_State.TrackFlags;
        flags.resize(preview.Tracks.size());
        for (size_t i = flags.size(); i > 0; --i)
        {
            if (!IsCutsceneEditorTrackPreviewed(m_State, i - 1))
                preview.Tracks.erase(preview.Tracks.begin() + (i - 1));
        }
        return preview;
    }

    void CutsceneEditorSubRoutine::RestartPlayer()
    {
        if (m_Player.IsActive())
            m_Player.Abort();
        m_State.PlayerStatus = m_Player.Play(BuildPreview(), *m_Host)
                                   ? CutsceneEditorPlayerStatus::Preparing
                                   : CutsceneEditorPlayerStatus::Failed;
    }

    void CutsceneEditorSubRoutine::AdvancePlayhead(float deltaTime)
    {
        const TimelineTick duration = m_State.Model.GetTimeline().Duration;
        m_State.LoopEnd = std::clamp<TimelineTick>(m_State.LoopEnd, 0, duration);
        auto& head = m_State.Playhead;
        head = std::clamp<TimelineTick>(head, 0, duration);
        if (head != m_AppliedPlayhead)
            m_TickRemainder = 0.0;
        if (!m_State.bPlaying)
            return;

        const double seconds = std::isfinite(deltaTime) && deltaTime > 0.0f ? deltaTime : 0.0;
        double ticks = 0.0;
        m_TickRemainder = std::modf(seconds * Cinematic::TimelineTicksPerSecond + m_TickRemainder, &ticks);
        const bool bLoop = m_State.bLoop && m_State.LoopStart >= 0 && m_State.LoopStart < m_State.LoopEnd;
        const TimelineTick end = bLoop ? m_State.LoopEnd : duration;
        const double remaining = static_cast<double>(end - head);
        if (ticks < remaining)
        {
            head += static_cast<TimelineTick>(ticks);
        }
        else if (bLoop)
        {
            // 何周分進んでも、終了位置を越えた分だけ次の周に持ち越す。
            const double length = static_cast<double>(end - m_State.LoopStart);
            head = m_State.LoopStart + static_cast<TimelineTick>(std::fmod(ticks - remaining, length));
        }
        else
        {
            head = duration;
            m_State.bPlaying = false;
            m_TickRemainder = 0.0;
        }
    }

    void CutsceneEditorSubRoutine::PreparePlayer()
    {
        // 資産の準備だけ進める。以後は Seek で動かし、イベントや音を出さない。
        m_Player.Tick(0.0f);
        if (m_Player.GetState() == Cinematic::CutscenePlayerState::Playing)
        {
            m_Player.Pause();
            m_State.PlayerStatus = CutsceneEditorPlayerStatus::Ready;
            m_AppliedPlayhead = -1;
        }
        else if (m_Player.IsEnded())
        {
            m_State.PlayerStatus = CutsceneEditorPlayerStatus::Failed;
        }
    }

    bool CutsceneEditorSubRoutine::ApplyPreview(bool& bSeeked)
    {
        const auto revision = m_State.Model.GetRevision();
        const bool bReplace = m_AppliedPlayhead < 0 || revision != m_AppliedRevision ||
                              m_State.TrackFlagsSerial != m_AppliedTrackFlagsSerial;
        if (bReplace)
        {
            if (!m_Player.ReplaceTimeline(BuildPreview()))
            {
                // アクターや必要な資産が変わった場合だけ借り直す。
                RestartPlayer();
                return false;
            }
            m_State.LintDiagnostics.Clear();
            (void)m_State.Model.Lint(m_State.LintDiagnostics);
            m_AppliedRevision = revision;
            m_AppliedTrackFlagsSerial = m_State.TrackFlagsSerial;
        }

        if (bReplace || m_State.Playhead != m_AppliedPlayhead)
        {
            if (!m_Player.Seek(m_State.Playhead))
            {
                m_State.PlayerStatus = CutsceneEditorPlayerStatus::Failed;
                return false;
            }
            bSeeked = true;
            m_AppliedPlayhead = m_State.Playhead;
        }
        return true;
    }

    void CutsceneEditorSubRoutine::Tick(GameModeContext& ctx, float deltaTime)
    {
        if (m_bClosed)
            return;

        const bool bWasPending = m_State.bExternalChangePending;
        if (m_State.bDocumentLoaded && !m_State.bEditInProgress)
        {
            // 編集を終えた直後は監視の間隔を待たずにファイルを照合する。
            if (m_bEditHeld)
                m_ReloadTracker.Reset();
            PollDocument(deltaTime);
        }
        m_bEditHeld = m_State.bEditInProgress;

        bool bSaveFailed = false;
        if (m_State.bRequestSave)
        {
            m_State.bRequestSave = false;
            // 保存の依頼時に外部の変更が保留中なら、画面で上書きを確認済み。
            bSaveFailed = (!bWasPending && m_State.bExternalChangePending) || !Save(bWasPending);
        }
        if (m_State.bRequestReloadDiscard)
        {
            m_State.bRequestReloadDiscard = false;
            LoadDocument();
        }
        if (m_State.bRequestClose)
        {
            m_State.bRequestClose = false;
            if (!bSaveFailed)
            {
                Close(ctx);
                return;
            }
        }

        if (m_State.PlayerStatus == CutsceneEditorPlayerStatus::Preparing)
            PreparePlayer();

        bool bSeeked = false;
        if (m_State.PlayerStatus == CutsceneEditorPlayerStatus::Ready)
        {
            AdvancePlayhead(deltaTime);
            if (!ApplyPreview(bSeeked))
                return;
        }
        m_Viewport.Tick(ctx, m_State, bSeeked, deltaTime);
    }

    void CutsceneEditorSubRoutine::Close(GameModeContext& ctx)
    {
        Leave(ctx);
        ctx.ControllerRef.RequestPopSubRoutine();
        NORVES_LOG_INFO("Cutscene", "CUTSCENE_EDITOR closed");
    }

    void CutsceneEditorSubRoutine::Leave(GameModeContext& ctx)
    {
        if (m_bClosed)
            return;

        if (m_Player.IsActive())
            m_Player.Abort();
        m_Viewport.Leave(ctx);
        m_Registration.Reset();
        m_bClosed = true;
    }

    bool CutsceneEditorSubRoutine::IsClosed() const
    {
        return m_bClosed;
    }
} // namespace Game::Cutscene

#endif
