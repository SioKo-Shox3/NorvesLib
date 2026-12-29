// タイムライン編集時の文書の差し替え、履歴、フレームへのスナップとキー選択を実装する。
#include "Cinematic/TimelineEditModel.h"
#include "Cinematic/TimelineEditModelInternal.h"

#include <algorithm>
#include <utility>

namespace NorvesLib::Modules::Cinematic
{
    TimelineKeyValueType GetTimelineChannelValueType(TimelineChannelId channel)
    {
        switch (channel)
        {
        case TimelineChannelId::CameraPosition:
        case TimelineChannelId::TransformPosition:
            return TimelineKeyValueType::Vector3;
        case TimelineChannelId::CameraRotation:
        case TimelineChannelId::TransformRotation:
            return TimelineKeyValueType::Quaternion;
        case TimelineChannelId::VisibilityKeys:
            return TimelineKeyValueType::Bool;
        case TimelineChannelId::CameraFocalLengthMm:
        case TimelineChannelId::CameraAperture:
        case TimelineChannelId::CameraExposureEV100:
        case TimelineChannelId::CameraFocusDistance:
        case TimelineChannelId::CameraLetterbox:
        case TimelineChannelId::CameraFade:
        case TimelineChannelId::EnvSunAltitudeDegrees:
        case TimelineChannelId::EnvSunAzimuthDegrees:
        case TimelineChannelId::EnvFog:
        case TimelineChannelId::EnvTimeOfDayHours:
        case TimelineChannelId::EnvRainIntensity:
        case TimelineChannelId::EnvCloudCover:
        case TimelineChannelId::PostExposureCompensation:
            break;
        }
        return TimelineKeyValueType::Float;
    }

    TimelineTrackKind GetTimelineChannelTrackKind(TimelineChannelId channel)
    {
        switch (channel)
        {
        case TimelineChannelId::CameraPosition:
        case TimelineChannelId::CameraRotation:
        case TimelineChannelId::CameraFocalLengthMm:
        case TimelineChannelId::CameraAperture:
        case TimelineChannelId::CameraExposureEV100:
        case TimelineChannelId::CameraFocusDistance:
        case TimelineChannelId::CameraLetterbox:
        case TimelineChannelId::CameraFade:
            return TimelineTrackKind::Camera;
        case TimelineChannelId::TransformPosition:
        case TimelineChannelId::TransformRotation:
            return TimelineTrackKind::Transform;
        case TimelineChannelId::VisibilityKeys:
            return TimelineTrackKind::Visibility;
        case TimelineChannelId::EnvSunAltitudeDegrees:
        case TimelineChannelId::EnvSunAzimuthDegrees:
        case TimelineChannelId::EnvFog:
        case TimelineChannelId::EnvTimeOfDayHours:
        case TimelineChannelId::EnvRainIntensity:
        case TimelineChannelId::EnvCloudCover:
            return TimelineTrackKind::Env;
        case TimelineChannelId::PostExposureCompensation:
            return TimelineTrackKind::Post;
        }
        // 動画トラックには編集可能なキーチャンネルがない。
        return TimelineTrackKind::VideoClip;
    }

    bool operator==(const TimelineChannelRef& a, const TimelineChannelRef& b)
    {
        return a.TrackIndex == b.TrackIndex && a.Channel == b.Channel &&
               (GetTimelineChannelTrackKind(a.Channel) != TimelineTrackKind::Camera || a.ShotIndex == b.ShotIndex);
    }

    bool operator==(const TimelineKeyRef& a, const TimelineKeyRef& b)
    {
        return a.Channel == b.Channel && a.Tick == b.Tick;
    }

    TimelineKeyValue TimelineKeyValue::FromFloat(float value)
    {
        TimelineKeyValue result;
        result.Type = TimelineKeyValueType::Float;
        result.Float = value;
        return result;
    }

    TimelineKeyValue TimelineKeyValue::FromVector3(const Math::Vector3& value)
    {
        TimelineKeyValue result;
        result.Type = TimelineKeyValueType::Vector3;
        result.Vector = value;
        return result;
    }

    TimelineKeyValue TimelineKeyValue::FromQuaternion(const Math::Quaternion& value)
    {
        TimelineKeyValue result;
        result.Type = TimelineKeyValueType::Quaternion;
        result.Rotation = value;
        return result;
    }

    TimelineKeyValue TimelineKeyValue::FromBool(bool value)
    {
        TimelineKeyValue result;
        result.Type = TimelineKeyValueType::Bool;
        result.bBool = value;
        return result;
    }

    TimelineEditModel::TimelineEditModel(TimelineEditModelSettings settings)
        : m_Settings(settings)
    {
    }

    const Timeline& TimelineEditModel::GetTimeline() const
    {
        return m_Timeline;
    }

    uint64_t TimelineEditModel::GetRevision() const
    {
        return m_Revision;
    }

    void TimelineEditModel::ResetDocument(Timeline timeline)
    {
        m_Timeline = std::move(timeline);
        m_UndoHistory.clear();
        m_RedoHistory.clear();
        ClearSelection();
        m_Revision = m_NextRevision++;
        MarkSaved();
    }

    bool TimelineEditModel::LoadFromText(const Container::String& text, TimelineDiagnostics& outDiagnostics)
    {
        Timeline loaded;
        if (!ReadTimelineJson(text, loaded, outDiagnostics))
        {
            return false;
        }
        ResetDocument(std::move(loaded));
        return true;
    }

    TimelineReloadResult TimelineEditModel::ReloadFrom(const Container::String& text, TimelineDiagnostics& outDiagnostics)
    {
        outDiagnostics.Clear();
        if (IsDirty())
        {
            return TimelineReloadResult::KeptUnsavedEdits;
        }

        Timeline loaded;
        if (!ReadTimelineJson(text, loaded, outDiagnostics))
        {
            return TimelineReloadResult::Rejected;
        }

        Container::String loadedText;
        Container::String currentText;
        if (WriteTimelineJson(loaded, loadedText) && BuildSaveText(currentText) && loadedText == currentText)
        {
            return TimelineReloadResult::Unchanged;
        }

        ResetDocument(std::move(loaded));
        return TimelineReloadResult::Reloaded;
    }

    bool TimelineEditModel::BuildSaveText(Container::String& outText) const
    {
        return WriteTimelineJson(m_Timeline, outText);
    }

    void TimelineEditModel::MarkSaved()
    {
        m_SavedRevision = m_Revision;
    }

    bool TimelineEditModel::IsDirty() const
    {
        return m_Revision != m_SavedRevision;
    }

    bool TimelineEditModel::Lint(TimelineDiagnostics& outDiagnostics) const
    {
        outDiagnostics.Clear();
        return LintTimeline(m_Timeline, outDiagnostics);
    }

    const TimelineEditModelSettings& TimelineEditModel::GetSettings() const
    {
        return m_Settings;
    }

    void TimelineEditModel::SetSnapToFrame(bool bEnabled)
    {
        m_Settings.bSnapToFrame = bEnabled;
    }

    TimelineTick TimelineEditModel::GetTicksPerFrame() const
    {
        const auto frameRate = m_Timeline.FrameRate;
        if (frameRate == 0 || TimelineTicksPerSecond % frameRate != 0)
        {
            return 1;
        }
        return TimelineTicksPerSecond / frameRate;
    }

    TimelineTick TimelineEditModel::SnapTick(TimelineTick tick) const
    {
        if (!IsTimelineTickInRange(tick))
        {
            return tick;
        }

        const TimelineTick step = GetTicksPerFrame();
        if (!m_Settings.bSnapToFrame || step == 1)
        {
            return tick;
        }

        // 負の剰余を正に直し、直前のフレーム境界からの距離を求める。
        TimelineTick distance = tick % step;
        if (distance < 0)
        {
            distance += step;
        }
        const TimelineTick lower = tick - distance;
        if (distance * 2 > step || (distance * 2 == step && tick > 0))
        {
            return lower + step;
        }
        return lower;
    }

    bool TimelineEditModel::CanUndo() const
    {
        return !m_UndoHistory.empty();
    }

    bool TimelineEditModel::CanRedo() const
    {
        return !m_RedoHistory.empty();
    }

    size_t TimelineEditModel::GetUndoCount() const
    {
        return m_UndoHistory.size();
    }

    size_t TimelineEditModel::GetRedoCount() const
    {
        return m_RedoHistory.size();
    }

    bool TimelineEditModel::CommitEdit(Timeline edited)
    {
        TimelineDiagnostics diagnostics;
        (void)LintTimeline(edited, diagnostics);
        if (diagnostics.HasErrors() && Lint(diagnostics))
        {
            return false;
        }

        if (m_Settings.MaxUndoGenerations > 0)
        {
            m_UndoHistory.push_back({std::move(m_Timeline), m_Revision});
            if (m_UndoHistory.size() > m_Settings.MaxUndoGenerations)
            {
                m_UndoHistory.pop_front();
            }
        }
        m_RedoHistory.clear();
        m_Timeline = std::move(edited);
        m_Revision = m_NextRevision++;
        PruneSelection();
        return true;
    }

    bool TimelineEditModel::Undo()
    {
        if (!CanUndo())
        {
            return false;
        }

        m_RedoHistory.push_back({std::move(m_Timeline), m_Revision});
        auto& previous = m_UndoHistory.back();
        m_Timeline = std::move(previous.Snapshot);
        m_Revision = previous.Revision;
        m_UndoHistory.pop_back();
        ClearSelection();
        return true;
    }

    bool TimelineEditModel::Redo()
    {
        if (!CanRedo())
        {
            return false;
        }

        // Undo が空けた 1 世代分を戻すので、履歴の合計は設定上限に収まる。
        m_UndoHistory.push_back({std::move(m_Timeline), m_Revision});
        auto& next = m_RedoHistory.back();
        m_Timeline = std::move(next.Snapshot);
        m_Revision = next.Revision;
        m_RedoHistory.pop_back();
        ClearSelection();
        return true;
    }

    bool TimelineEditModel::HasChannel(const TimelineChannelRef& channel) const
    {
        return TimelineEditInternal::VisitChannel(m_Timeline, channel, [](const auto&) {});
    }

    bool TimelineEditModel::HasKey(const TimelineKeyRef& key) const
    {
        bool bFound = false;
        TimelineEditInternal::VisitChannel(m_Timeline, key.Channel, [&](const auto& channel)
        {
            bFound = TimelineEditInternal::FindKeyIndex(channel, key.Tick) >= 0;
        });
        return bFound;
    }

    bool TimelineEditModel::TryGetKeyValue(const TimelineKeyRef& key, TimelineKeyValue& outValue) const
    {
        bool bFound = false;
        TimelineEditInternal::VisitChannel(m_Timeline, key.Channel, [&](const auto& channel)
        {
            const auto index = TimelineEditInternal::FindKeyIndex(channel, key.Tick);
            if (index >= 0)
            {
                bFound = TimelineEditInternal::ToKeyValue(channel.Keys[index].Value, outValue);
            }
        });
        return bFound;
    }

    bool TimelineEditModel::TryGetKeyInfo(const TimelineKeyRef& key, TimelineKeyInfo& outInfo) const
    {
        bool bFound = false;
        TimelineEditInternal::VisitChannel(m_Timeline, key.Channel, [&](const auto& channel)
        {
            const auto index = TimelineEditInternal::FindKeyIndex(channel, key.Tick);
            if (index < 0)
            {
                return;
            }
            const auto& source = channel.Keys[index];
            bFound = TimelineEditInternal::ToKeyValue(source.Value, outInfo.Value);
            outInfo.Interp = source.Interp;
            outInfo.Ease = source.Ease;
            outInfo.TangentIn = source.TangentIn;
            outInfo.TangentOut = source.TangentOut;
        });
        return bFound;
    }

    void TimelineEditModel::CollectKeyTicks(const TimelineChannelRef& channel, Container::VariableArray<TimelineTick>& outTicks) const
    {
        outTicks.clear();
        TimelineEditInternal::VisitChannel(m_Timeline, channel, [&](const auto& source)
        {
            outTicks.reserve(source.Keys.size());
            for (const auto& key : source.Keys)
            {
                outTicks.push_back(key.Tick);
            }
        });
        // ResetDocument で未整列の文書を受け取った場合も、出力だけを昇順にする。
        if (!std::is_sorted(outTicks.begin(), outTicks.end()))
        {
            std::sort(outTicks.begin(), outTicks.end());
        }
    }

    void TimelineEditModel::SelectKey(const TimelineKeyRef& key, bool bAdditive)
    {
        if (!HasKey(key))
        {
            return;
        }
        if (!bAdditive)
        {
            // GetSelection() の要素を渡された場合も、選択を消す前に参照先を確保する。
            const TimelineKeyRef selected = key;
            m_Selection.clear();
            m_Selection.push_back(selected);
            return;
        }

        const auto it = std::find(m_Selection.begin(), m_Selection.end(), key);
        if (it == m_Selection.end())
        {
            m_Selection.push_back(key);
        }
        else
        {
            m_Selection.erase(it);
        }
    }

    void TimelineEditModel::DeselectKey(const TimelineKeyRef& key)
    {
        const auto it = std::find(m_Selection.begin(), m_Selection.end(), key);
        if (it != m_Selection.end())
        {
            m_Selection.erase(it);
        }
    }

    void TimelineEditModel::ClearSelection()
    {
        m_Selection.clear();
    }

    bool TimelineEditModel::IsKeySelected(const TimelineKeyRef& key) const
    {
        return std::find(m_Selection.begin(), m_Selection.end(), key) != m_Selection.end();
    }

    const Container::VariableArray<TimelineKeyRef>& TimelineEditModel::GetSelection() const
    {
        return m_Selection;
    }

    void TimelineEditModel::PruneSelection()
    {
        const auto firstMissing = std::remove_if(m_Selection.begin(), m_Selection.end(), [this](const auto& key)
        {
            return !HasKey(key);
        });
        m_Selection.erase(firstMissing, m_Selection.end());
    }
} // namespace NorvesLib::Modules::Cinematic
