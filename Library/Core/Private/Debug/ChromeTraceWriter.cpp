#include "Debug/ChromeTraceWriter.h"

#if NORVES_ENABLE_STATS

#include "Text/JsonWriter.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <system_error>

#ifdef _WIN32
#include <Windows.h>
#endif

namespace NorvesLib::Debug
{
    using Core::Container::String;
    using Core::Container::VariableArray;

    namespace
    {
        constexpr int64_t CPUProcessId = 1;
        constexpr int64_t GPUProcessId = 2;
        constexpr int64_t GPUFrameTrackId = 1;
        constexpr int64_t GPUPassTrackId = 2;
        constexpr const char* SubmitScopeName = "RT.Submit";
        constexpr const char* FrameGPUScopeName = "FrameGPU";
        constexpr const char* GPUTimingNote =
            "長さは正確、位置は再構成（GPU のタイムスタンプの長さを、同じ描画パケットのフレーム番号の送信"
            "（送信の印の後に終わった RT.Submit の終わり。無ければ送信の印の時刻）と前の GPU フレームの終わりの"
            "遅い方から、記録の順に並べた）";

        // スレッドの登録 1 回分のトラック
        struct TraceThread
        {
            const FrameTimelineThreadSnapshot* Source = nullptr;
            uint32_t TraceTid = 0;
            String Name;
            VariableArray<FrameTimelineEvent> Events;
        };

        // 位置を再構成した GPU の区間
        struct PlacedGPUEvent
        {
            const char* Name = nullptr;
            uint64_t GPUFrameNumber = 0;
            double StartTicks = 0.0;
            double DurationTicks = 0.0;
        };

        // GPU のフレーム 1 つ分の標本(記録の順)
        struct GPUFrameGroup
        {
            uint64_t GPUFrameNumber = 0;
            VariableArray<size_t> SampleIndices;
        };

        // スレッドの番号と時刻の組(RT.Submit の終わりをスレッドごとに引く)
        struct ThreadTicks
        {
            uint32_t OsThreadId = 0;
            int64_t Ticks = 0;
        };

        bool IsThreadTicksLess(const ThreadTicks& left, const ThreadTicks& right)
        {
            if (left.OsThreadId != right.OsThreadId)
            {
                return left.OsThreadId < right.OsThreadId;
            }
            return left.Ticks < right.Ticks;
        }

        String MakeDecimalString(uint64_t value)
        {
            char buffer[32] = {};
            std::snprintf(buffer, sizeof(buffer), "%llu", static_cast<unsigned long long>(value));
            return String(buffer);
        }

        void SetError(String* outError, const String& message)
        {
            if (outError != nullptr)
            {
                *outError = message;
            }
        }

        // thread_name に出す名前: 切り出しの名前(OS のスレッドの名前か SetCurrentThreadName の名前)、無ければ番号
        String ResolveThreadName(const FrameTimelineThreadSnapshot& thread, uint32_t traceTid)
        {
            String name = thread.Name;
            if (name.empty())
            {
                name = String("スレッド ") + MakeDecimalString(thread.OsThreadId);
            }
            if (traceTid != thread.OsThreadId)
            {
                name += thread.bRetired ? " (終了、OS のスレッド " : " (OS のスレッド ";
                name += MakeDecimalString(thread.OsThreadId);
                name += ")";
            }
            else if (thread.bRetired)
            {
                name += " (終了)";
            }
            return name;
        }

        void SortEvents(VariableArray<FrameTimelineEvent>& events)
        {
            std::sort(events.begin(), events.end(), [](const FrameTimelineEvent& left, const FrameTimelineEvent& right) {
                if (left.StartTicks != right.StartTicks)
                {
                    return left.StartTicks < right.StartTicks;
                }
                return left.EndTicks > right.EndTicks;
            });
        }

        // OS の番号は生きている登録が持つ。無ければ切り出しの並びで最後の登録が持つ。
        void AssignTraceThreads(const FrameTimelineSnapshot& snapshot, VariableArray<TraceThread>& outThreads)
        {
            outThreads.reserve(snapshot.Threads.size());
            uint32_t nextTraceTid = 0x40000000u;
            const auto begin = snapshot.Threads.begin();
            const auto end = snapshot.Threads.end();
            for (auto current = begin; current != end; ++current)
            {
                const FrameTimelineThreadSnapshot& thread = *current;
                const auto hasSameOsThreadId = [&thread](const FrameTimelineThreadSnapshot& candidate) {
                    return candidate.OsThreadId == thread.OsThreadId;
                };
                const auto live = std::find_if(begin, end, [&hasSameOsThreadId](const FrameTimelineThreadSnapshot& candidate) {
                    return !candidate.bRetired && hasSameOsThreadId(candidate);
                });
                const bool bKeepOsThreadId = live != end ? live == current : std::none_of(current + 1, end, hasSameOsThreadId);

                TraceThread track;
                track.Source = &thread;
                track.TraceTid = thread.OsThreadId;
                if (!bKeepOsThreadId)
                {
                    // 後で出力する登録の OS の番号も避ける。
                    while (std::any_of(begin, end, [nextTraceTid](const FrameTimelineThreadSnapshot& candidate) {
                               return candidate.OsThreadId == nextTraceTid;
                           }) ||
                           std::any_of(outThreads.begin(), outThreads.end(), [nextTraceTid](const TraceThread& assigned) {
                               return assigned.TraceTid == nextTraceTid;
                           }))
                    {
                        ++nextTraceTid;
                    }
                    track.TraceTid = nextTraceTid++;
                }

                track.Name = ResolveThreadName(thread, track.TraceTid);
                track.Events = thread.Events;
                SortEvents(track.Events);
                outThreads.push_back(std::move(track));
            }
        }

        // 送信の印を残したスレッドで、印の後・同じスレッドの次の印の前に終わった最初の RT.Submit の終わりを返す。
        // 見つからなければ印の時刻(送信の直前)を返す
        double ResolveSubmitTicks(const FrameTimelineSnapshot& snapshot, const FrameTimelineGPUSubmit& submit,
                                  const VariableArray<ThreadTicks>& submitScopeEnds)
        {
            bool bHasNext = false;
            int64_t nextTicks = 0;
            for (const FrameTimelineGPUSubmit& other : snapshot.GPUSubmits)
            {
                if (other.OsThreadId == submit.OsThreadId && other.Ticks > submit.Ticks && (!bHasNext || other.Ticks < nextTicks))
                {
                    nextTicks = other.Ticks;
                    bHasNext = true;
                }
            }

            const ThreadTicks key{submit.OsThreadId, submit.Ticks};
            const auto found = std::lower_bound(submitScopeEnds.begin(), submitScopeEnds.end(), key, IsThreadTicksLess);
            if (found != submitScopeEnds.end() && found->OsThreadId == submit.OsThreadId && (!bHasNext || found->Ticks < nextTicks))
            {
                return static_cast<double>(found->Ticks);
            }
            return static_cast<double>(submit.Ticks);
        }

        // 描画パケットのフレーム番号が同じ送信の印のうち、最も遅いものを返す(無ければ null)
        const FrameTimelineGPUSubmit* FindLatestSubmit(const FrameTimelineSnapshot& snapshot, uint64_t gpuFrameNumber)
        {
            const FrameTimelineGPUSubmit* latest = nullptr;
            for (const FrameTimelineGPUSubmit& submit : snapshot.GPUSubmits)
            {
                if (submit.GPUFrameNumber == gpuFrameNumber && (latest == nullptr || submit.Ticks > latest->Ticks))
                {
                    latest = &submit;
                }
            }
            return latest;
        }

        // GPU の標本の位置を再構成する(長さは標本のまま)
        void PlaceGPUSamples(const FrameTimelineSnapshot& snapshot, VariableArray<PlacedGPUEvent>& outFrameEvents,
                             VariableArray<PlacedGPUEvent>& outPassEvents)
        {
            const double ticksPerMs = static_cast<double>(snapshot.TicksPerSecond) / 1000.0;

            // 1. 長さの正しい標本を GPU のフレームごとにまとめる(フレームの中は記録の順を保つ)
            VariableArray<size_t> order;
            order.reserve(snapshot.GPUSamples.size());
            for (size_t index = 0; index < snapshot.GPUSamples.size(); ++index)
            {
                const float durationMs = snapshot.GPUSamples[index].DurationMs;
                if (std::isfinite(durationMs) && durationMs > 0.0f)
                {
                    order.push_back(index);
                }
            }
            std::stable_sort(order.begin(), order.end(), [&snapshot](size_t left, size_t right) {
                return snapshot.GPUSamples[left].GPUFrameNumber < snapshot.GPUSamples[right].GPUFrameNumber;
            });

            VariableArray<GPUFrameGroup> groups;
            for (const size_t sampleIndex : order)
            {
                const FrameTimelineGPUSample& sample = snapshot.GPUSamples[sampleIndex];
                if (groups.empty() || groups.back().GPUFrameNumber != sample.GPUFrameNumber)
                {
                    GPUFrameGroup group;
                    group.GPUFrameNumber = sample.GPUFrameNumber;
                    groups.push_back(std::move(group));
                }
                groups.back().SampleIndices.push_back(sampleIndex);
            }
            if (groups.empty())
            {
                return;
            }

            // 2. RT.Submit の区間の終わりを、スレッドごとに時刻の順に集める
            VariableArray<ThreadTicks> submitScopeEnds;
            for (const FrameTimelineThreadSnapshot& thread : snapshot.Threads)
            {
                for (const FrameTimelineEvent& event : thread.Events)
                {
                    if (std::strcmp(event.Name, SubmitScopeName) == 0)
                    {
                        submitScopeEnds.push_back(ThreadTicks{thread.OsThreadId, event.EndTicks});
                    }
                }
            }
            std::sort(submitScopeEnds.begin(), submitScopeEnds.end(), IsThreadTicksLess);

            // 3. 古いフレームから順に置く。開始は「同じフレーム番号の送信の時刻」と「前のフレームの GPU の終わり」の遅い方。
            //    送信の印の無いフレームは位置が決まらないので出さない(切り出しは送信の印のあるフレームの標本だけを持つ)
            bool bHasPreviousEnd = false;
            double previousEnd = 0.0;
            for (const GPUFrameGroup& group : groups)
            {
                const FrameTimelineGPUSubmit* submit = FindLatestSubmit(snapshot, group.GPUFrameNumber);
                if (submit == nullptr)
                {
                    continue;
                }

                double start = ResolveSubmitTicks(snapshot, *submit, submitScopeEnds);
                if (bHasPreviousEnd)
                {
                    start = std::max(start, previousEnd);
                }

                double frameEnd = start;
                double passCursor = start;
                for (const size_t sampleIndex : group.SampleIndices)
                {
                    const FrameTimelineGPUSample& sample = snapshot.GPUSamples[sampleIndex];
                    PlacedGPUEvent placed;
                    placed.Name = sample.Name;
                    placed.GPUFrameNumber = sample.GPUFrameNumber;
                    placed.DurationTicks = static_cast<double>(sample.DurationMs) * ticksPerMs;
                    if (std::strcmp(sample.Name, FrameGPUScopeName) == 0)
                    {
                        placed.StartTicks = start;
                        frameEnd = std::max(frameEnd, start + placed.DurationTicks);
                        outFrameEvents.push_back(placed);
                    }
                    else
                    {
                        placed.StartTicks = passCursor;
                        passCursor += placed.DurationTicks;
                        outPassEvents.push_back(placed);
                    }
                }

                previousEnd = std::max(frameEnd, passCursor);
                bHasPreviousEnd = true;
            }
        }

        void WriteThreadNameMetadata(Core::JsonWriter& writer, int64_t pid, int64_t tid, const char* metadataName, const char* value)
        {
            writer.BeginObject();
            writer.WriteString("name", metadataName);
            writer.WriteString("ph", "M");
            writer.WriteInt64("pid", pid);
            writer.WriteInt64("tid", tid);
            writer.BeginObject("args");
            writer.WriteString("name", value);
            writer.EndObject();
            writer.EndObject();
        }

        // 切り出しを JSON にする。書いた ph:"X" の数を outEventCount に入れる
        bool BuildChromeTrace(const FrameTimelineSnapshot& snapshot, String& outJson, uint64_t& outEventCount)
        {
            outEventCount = 0;
            const double ticksPerSecond = snapshot.TicksPerSecond > 0 ? static_cast<double>(snapshot.TicksPerSecond) : 1.0;

            VariableArray<TraceThread> threads;
            AssignTraceThreads(snapshot, threads);

            VariableArray<PlacedGPUEvent> gpuFrameEvents;
            VariableArray<PlacedGPUEvent> gpuPassEvents;
            PlaceGPUSamples(snapshot, gpuFrameEvents, gpuPassEvents);

            // ts の基準: 切り出しの全事象・境目の最小の時刻
            bool bHasBase = false;
            double baseTicks = 0.0;
            const auto includeBase = [&bHasBase, &baseTicks](double ticks) {
                if (!bHasBase || ticks < baseTicks)
                {
                    baseTicks = ticks;
                    bHasBase = true;
                }
            };
            for (const TraceThread& thread : threads)
            {
                if (!thread.Events.empty())
                {
                    includeBase(static_cast<double>(thread.Events.front().StartTicks));
                }
            }
            for (const FrameTimelineFrameMarker& marker : snapshot.Frames)
            {
                includeBase(static_cast<double>(marker.BeginTicks));
            }
            for (const PlacedGPUEvent& placed : gpuFrameEvents)
            {
                includeBase(placed.StartTicks);
            }
            for (const PlacedGPUEvent& placed : gpuPassEvents)
            {
                includeBase(placed.StartTicks);
            }
            const int64_t qpcBase = bHasBase ? static_cast<int64_t>(std::floor(baseTicks)) : snapshot.RangeBeginTicks;
            const auto toMicroseconds = [qpcBase, ticksPerSecond](double ticks) {
                return (ticks - static_cast<double>(qpcBase)) * 1000000.0 / ticksPerSecond;
            };
            const auto durationToMicroseconds = [ticksPerSecond](double ticks) {
                return ticks > 0.0 ? ticks * 1000000.0 / ticksPerSecond : 0.0;
            };

            Core::JsonWriter writer(false);
            writer.BeginObject();
            writer.BeginArray("traceEvents");

            // CPU: スレッドごとに名前と区間
            WriteThreadNameMetadata(writer, CPUProcessId, 0, "process_name", "NorvesLib の CPU");
            const TraceThread* gameThread = nullptr;
            for (const TraceThread& thread : threads)
            {
                if (thread.Events.empty())
                {
                    continue;
                }

                const int64_t tid = static_cast<int64_t>(thread.TraceTid);
                if (thread.Source->Name == "GameThread" &&
                    (gameThread == nullptr || (gameThread->Source->bRetired && !thread.Source->bRetired)))
                {
                    gameThread = &thread;
                }
                WriteThreadNameMetadata(writer, CPUProcessId, tid, "thread_name", thread.Name.c_str());

                for (const FrameTimelineEvent& event : thread.Events)
                {
                    writer.BeginObject();
                    writer.WriteString("name", event.Name);
                    writer.WriteString("cat", event.Category);
                    writer.WriteString("ph", "X");
                    writer.WriteNumber("ts", toMicroseconds(static_cast<double>(event.StartTicks)));
                    writer.WriteNumber("dur", durationToMicroseconds(static_cast<double>(event.EndTicks - event.StartTicks)));
                    writer.WriteInt64("pid", CPUProcessId);
                    writer.WriteInt64("tid", tid);
                    writer.BeginObject("args");
                    writer.WriteUInt64("frame", event.FrameNumber);
                    writer.EndObject();
                    writer.EndObject();
                    ++outEventCount;
                }
            }

            // フレームの境目(プロセス全体の印)
            const int64_t gameThreadTid = gameThread != nullptr ? static_cast<int64_t>(gameThread->TraceTid) : 0;
            for (const FrameTimelineFrameMarker& marker : snapshot.Frames)
            {
                const String name = String("フレーム ") + MakeDecimalString(marker.FrameNumber);
                writer.BeginObject();
                writer.WriteString("name", name);
                writer.WriteString("ph", "i");
                writer.WriteString("s", "p");
                writer.WriteNumber("ts", toMicroseconds(static_cast<double>(marker.BeginTicks)));
                writer.WriteInt64("pid", CPUProcessId);
                writer.WriteInt64("tid", gameThreadTid);
                writer.BeginObject("args");
                writer.WriteUInt64("frame", marker.FrameNumber);
                writer.EndObject();
                writer.EndObject();
            }

            // GPU: 長さは正確、位置は再構成
            if (!gpuFrameEvents.empty() || !gpuPassEvents.empty())
            {
                WriteThreadNameMetadata(writer, GPUProcessId, 0, "process_name", "GPU (位置は再構成)");
                WriteThreadNameMetadata(writer, GPUProcessId, GPUFrameTrackId, "thread_name", "GPU のフレーム");
                WriteThreadNameMetadata(writer, GPUProcessId, GPUPassTrackId, "thread_name", "GPU のパス");

                const auto writeGPUEvents = [&](const VariableArray<PlacedGPUEvent>& events, int64_t tid) {
                    for (const PlacedGPUEvent& placed : events)
                    {
                        writer.BeginObject();
                        writer.WriteString("name", placed.Name);
                        writer.WriteString("cat", "GPU");
                        writer.WriteString("ph", "X");
                        writer.WriteNumber("ts", toMicroseconds(placed.StartTicks));
                        writer.WriteNumber("dur", durationToMicroseconds(placed.DurationTicks));
                        writer.WriteInt64("pid", GPUProcessId);
                        writer.WriteInt64("tid", tid);
                        writer.BeginObject("args");
                        writer.WriteUInt64("gpu_frame", placed.GPUFrameNumber);
                        writer.EndObject();
                        writer.EndObject();
                        ++outEventCount;
                    }
                };
                writeGPUEvents(gpuFrameEvents, GPUFrameTrackId);
                writeGPUEvents(gpuPassEvents, GPUPassTrackId);
            }

            writer.EndArray();
            writer.WriteString("displayTimeUnit", "ms");

            writer.BeginObject("metadata");
            writer.WriteString("source", "NorvesLib FrameTimeline");
            writer.WriteInt64("qpc_frequency", snapshot.TicksPerSecond);
            writer.WriteInt64("qpc_base", qpcBase);
            writer.WriteUInt64("first_frame", snapshot.FirstFrame);
            writer.WriteUInt64("last_frame", snapshot.LastFrame);
            uint64_t totalDroppedEvents = snapshot.ReleasedDroppedCount;
            writer.BeginObject("dropped_events");
            for (const TraceThread& thread : threads)
            {
                const uint64_t droppedCount = thread.Source->DroppedCount;
                totalDroppedEvents += droppedCount;
                if (thread.Events.empty() && droppedCount == 0u)
                {
                    continue;
                }
                // 同じ名前のスレッドがありうるので、鍵には tid を添える
                const String key = thread.Name + " (tid " + MakeDecimalString(thread.TraceTid) + ")";
                writer.WriteUInt64(key.c_str(), droppedCount);
            }
            writer.EndObject();
            // 解放した(終わったスレッドの)リングが捨てた区間の数と、切り出しの全スレッドとの合計
            writer.WriteUInt64("dropped_events_released_threads", snapshot.ReleasedDroppedCount);
            writer.WriteUInt64("dropped_events_total", totalDroppedEvents);
            writer.WriteUInt64("gpu_dropped_samples", snapshot.GPUDroppedCount);
            writer.WriteString("gpu_timing", GPUTimingNote);
            writer.EndObject();

            writer.EndObject();

            if (!writer.IsComplete())
            {
                return false;
            }
            outJson = writer.ToString();
            return true;
        }

        // UTF-8 のパスを std::filesystem::path にする(Windows では UTF-16 を経由して、ANSI のコードページに頼らない)
        std::filesystem::path MakeFilesystemPath(const String& utf8Path)
        {
#ifdef _WIN32
            const int required = ::MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(), -1, nullptr, 0);
            if (required > 1)
            {
                VariableArray<wchar_t> wide(static_cast<size_t>(required), L'\0');
                if (::MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(), -1, wide.data(), required) > 0)
                {
                    return std::filesystem::path(wide.data());
                }
            }
#endif
            return std::filesystem::path(utf8Path.c_str());
        }

        bool WriteTextFile(const String& path, const String& text, String* outError)
        {
            if (path.empty())
            {
                SetError(outError, String("書き出し先のパスが空です"));
                return false;
            }

            const std::filesystem::path filePath = MakeFilesystemPath(path);
            const std::filesystem::path parent = filePath.parent_path();
            if (!parent.empty())
            {
                std::error_code errorCode;
                std::filesystem::create_directories(parent, errorCode);
                if (errorCode)
                {
                    SetError(outError, String("書き出し先のフォルダを作れません: ") + path);
                    return false;
                }
            }

            std::ofstream stream(filePath, std::ios::binary | std::ios::trunc);
            if (!stream.is_open())
            {
                SetError(outError, String("ファイルを開けません: ") + path);
                return false;
            }

            stream.write(text.data(), static_cast<std::streamsize>(text.size()));
            stream.close();
            if (!stream)
            {
                SetError(outError, String("ファイルへ書けません: ") + path);
                return false;
            }
            return true;
        }
    } // namespace

    bool ChromeTraceWriter::WriteToString(const FrameTimelineSnapshot& snapshot, String& outJson)
    {
        uint64_t eventCount = 0;
        return BuildChromeTrace(snapshot, outJson, eventCount);
    }

    bool ChromeTraceWriter::WriteToFile(const FrameTimelineSnapshot& snapshot, const String& path, String* outError)
    {
        String json;
        uint64_t eventCount = 0;
        if (!BuildChromeTrace(snapshot, json, eventCount))
        {
            SetError(outError, String("Chrome trace の JSON を組み立てられません"));
            return false;
        }
        return WriteTextFile(path, json, outError);
    }

    bool ChromeTraceWriter::ExportRecent(const FrameTimeline& timeline, const FrameTimelineRange& range, const String& path,
                                         String* outError, uint64_t* outEventCount)
    {
        FrameTimelineSnapshot snapshot;
        timeline.Snapshot(range, snapshot);

        String json;
        uint64_t eventCount = 0;
        if (!BuildChromeTrace(snapshot, json, eventCount))
        {
            SetError(outError, String("Chrome trace の JSON を組み立てられません"));
            return false;
        }
        if (!WriteTextFile(path, json, outError))
        {
            return false;
        }
        if (outEventCount != nullptr)
        {
            *outEventCount = eventCount;
        }
        return true;
    }

} // namespace NorvesLib::Debug

#endif // NORVES_ENABLE_STATS
