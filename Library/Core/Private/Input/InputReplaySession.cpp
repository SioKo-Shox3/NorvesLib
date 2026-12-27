// 起動引数に従って入力の記録・再生と状態の記録を開始し、フレーム番号と入力時刻をそろえる。
#include "Input/InputReplaySession.h"
#include "Engine/ApplicationProcessor.h"
#include "Engine/DeterministicCapture.h"
#include "Logging/LogMacros.h"
#include "Platform/PlatformFile.h"
#include "Platform/PlatformProcess.h"
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <system_error>
#include <Windows.h>

namespace NorvesLib::Core::Input
{
    namespace
    {
        // リンクや短い名前でも同じファイルを見分けるため、パスが異なるときは実体の識別子を比べる。
        // ファイルを開けない場合や識別子を取得できない場合は、パスの比較だけで判断する。
        bool IsSameFilePath(const Container::String& a, const Container::String& b)
        {
            Container::WideString nativeA;
            Container::WideString nativeB;
            if (Platform::ToNativePath(a, nativeA) != 0 || Platform::ToNativePath(b, nativeB) != 0)
            {
                return a == b;
            }
            if (CompareStringOrdinal(nativeA.c_str(), -1, nativeB.c_str(), -1, TRUE) == CSTR_EQUAL)
            {
                return true;
            }

            struct FileHandle
            {
                HANDLE Value;

                explicit FileHandle(const Container::WideString& path)
                    : Value(CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr))
                {
                }

                FileHandle(const FileHandle&) = delete;
                FileHandle& operator=(const FileHandle&) = delete;

                ~FileHandle()
                {
                    if (Value != INVALID_HANDLE_VALUE)
                    {
                        CloseHandle(Value);
                    }
                }
            };

            const FileHandle fileA(nativeA);
            const FileHandle fileB(nativeB);
            if (fileA.Value == INVALID_HANDLE_VALUE || fileB.Value == INVALID_HANDLE_VALUE)
            {
                return false;
            }

            FILE_ID_INFO idA{};
            FILE_ID_INFO idB{};
            if (GetFileInformationByHandleEx(fileA.Value, FileIdInfo, &idA, sizeof(idA)) &&
                GetFileInformationByHandleEx(fileB.Value, FileIdInfo, &idB, sizeof(idB)))
            {
                return idA.VolumeSerialNumber == idB.VolumeSerialNumber &&
                       std::memcmp(&idA.FileId, &idB.FileId, sizeof(idA.FileId)) == 0;
            }

            BY_HANDLE_FILE_INFORMATION infoA{};
            BY_HANDLE_FILE_INFORMATION infoB{};
            return GetFileInformationByHandle(fileA.Value, &infoA) &&
                   GetFileInformationByHandle(fileB.Value, &infoB) &&
                   infoA.dwVolumeSerialNumber == infoB.dwVolumeSerialNumber &&
                   infoA.nFileIndexHigh == infoB.nFileIndexHigh &&
                   infoA.nFileIndexLow == infoB.nFileIndexLow;
        }

        // 実行ファイルの大きさと更新時刻が両方取れたときだけ、ビルドの識別に使う。
        bool ReadBuildId(uint64_t& fileSize, uint64_t& writeTime)
        {
            const auto executable = Platform::GetExecutablePath();
            Container::WideString nativePath;
            if (executable.empty() || Platform::ToNativePath(executable, nativePath) != 0)
            {
                return false;
            }

            const std::filesystem::path path(nativePath.c_str());
            std::error_code error;
            const auto size = std::filesystem::file_size(path, error);
            if (error)
            {
                return false;
            }
            const auto modified = std::filesystem::last_write_time(path, error);
            if (error)
            {
                return false;
            }

            fileSize = size;
            // MS STL の file_clock は FILETIME と同じく 1601 年起点の 100 ナノ秒単位。
            writeTime = static_cast<uint64_t>(modified.time_since_epoch().count());
            return true;
        }

        // 途中で例外が出ても後続の処理を済ませてから呼び出し元に伝える。
        void RunCleanupSteps(auto step, auto... remaining)
        {
            if constexpr (sizeof...(remaining) == 0)
            {
                step();
            }
            else
            {
                try
                {
                    step();
                }
                catch (...)
                {
                    RunCleanupSteps(remaining...);
                    throw;
                }
                RunCleanupSteps(remaining...);
            }
        }

        void BeginReplayTiming(const InputReplayData& data, Engine::ApplicationProcessor& processor)
        {
            if (data.FrameCount == 0)
            {
                return;
            }

            Container::VariableArray<int64_t> fixedDeltas;
            if (data.Header.bFixedStep)
            {
                // 撮影が固定時計を 1/60 秒に設定しても、記録の刻みで固定ステップを進める。
                Engine::FixedFrameClock clock;
                if (!clock.SetStep(data.Header.FixedStepNumeratorNanoseconds, data.Header.FixedStepDenominator))
                {
                    LOG_WARNING("記録の固定刻みが不正なため、経過時間を再生できません");
                    return;
                }

                fixedDeltas.reserve(data.FrameCount);
                for (uint32_t frame = 0; frame < data.FrameCount; ++frame)
                {
                    fixedDeltas.push_back(clock.NextDeltaNanoseconds());
                }
            }

            const auto& deltas = data.Header.bFixedStep ? fixedDeltas : data.FrameDeltaNanoseconds;
            if (!processor.BeginFrameDeltaReplay(deltas))
            {
                LOG_WARNING("記録したフレームの経過時間が空か不正なため、経過時間を再生できません");
            }
        }
    } // namespace

    bool InputReplayLaunchOptions::HasAny() const
    {
        return !RecordPath.empty() || !ReplayPath.empty() || !StateTracePath.empty() || !StateTraceEntities.empty();
    }

    bool TryParseInputReplayLaunchOption(const Container::String& argument, InputReplayLaunchOptions& options)
    {
        const auto parse = [&](Container::StringView prefix, Container::String& value)
        {
            if (Container::StringView(argument).compare(0, prefix.size(), prefix) != 0)
            {
                return false;
            }
            if (argument.size() == prefix.size())
            {
                LOG_WARNING("起動引数 %s の値が空なので無視します", argument.c_str());
            }
            else
            {
                value = argument.substr(prefix.size());
            }
            return true;
        };
        return parse("--input-record=", options.RecordPath) ||
               parse("--input-replay=", options.ReplayPath) ||
               parse("--state-trace=", options.StateTracePath) ||
               parse("--state-trace-entities=", options.StateTraceEntities);
    }

    InputReplaySession::InputReplaySession() = default;
    InputReplaySession::~InputReplaySession() = default;

    bool InputReplaySession::LoadReplay(const Container::String& path, Container::String& outError)
    {
        return m_Player.Load(path, outError);
    }

    const InputReplayHeader* InputReplaySession::GetReplayHeader() const
    {
        return m_Player.IsLoaded() ? &m_Player.GetData().Header : nullptr;
    }

    void InputReplaySession::Configure(const InputReplayLaunchOptions& options,
                                       const Container::VariableArray<Container::String>& arguments,
                                       uint64_t masterSeed, bool bFixedStep, int64_t fixedStepNumeratorNanoseconds,
                                       int64_t fixedStepDenominator)
    {
        m_bFixedStep = bFixedStep;
        Container::String error;
        // 再生を指定したら、読み込みに失敗しても記録を始めない。ビルドが異なっても再生は続ける。
        if (const auto* replay = GetReplayHeader())
        {
            if (!options.RecordPath.empty())
            {
                LOG_WARNING("入力の再生を優先し、--input-record の指定を無視します");
            }
            uint64_t size = 0;
            uint64_t writeTime = 0;
            if (replay->bHasBuildId && ReadBuildId(size, writeTime) &&
                (size != replay->BuildFileSize || writeTime != replay->BuildWriteTime))
            {
                LOG_WARNING("INPUT_REPLAY_BUILD_MISMATCH 記録時と実行ファイルのサイズまたは更新時刻が異なります");
            }
        }
        else if (!options.ReplayPath.empty())
        {
            if (!options.RecordPath.empty())
            {
                LOG_WARNING("入力の再生を指定したため、読み込みに失敗しても --input-record での記録は開始しません");
            }
        }
        else if (!options.RecordPath.empty())
        {
            InputReplayHeader header;
            header.Version = kInputReplayFormatVersion;
            header.bFixedStep = bFixedStep;
            header.FixedStepNumeratorNanoseconds = fixedStepNumeratorNanoseconds;
            header.FixedStepDenominator = fixedStepDenominator;
            header.MasterSeed = masterSeed;
            header.Arguments = arguments;
            header.bHasBuildId = ReadBuildId(header.BuildFileSize, header.BuildWriteTime);
            if (!m_Recorder.Begin(options.RecordPath, header, error))
            {
                LOG_ERROR("入力の記録を開始できません。%s", error.c_str());
            }
        }

        if (options.StateTracePath.empty())
        {
            return;
        }

        // CSV を開くと既存のファイルが消えるため、実際に再生や記録を始めたかにかかわらず両方の指定を確認する。
        if (!options.ReplayPath.empty() && IsSameFilePath(options.StateTracePath, options.ReplayPath))
        {
            LOG_WARNING("--state-trace と --input-replay が同じファイルを指すため、状態の CSV は書きません");
        }
        else if (!options.RecordPath.empty() && IsSameFilePath(options.StateTracePath, options.RecordPath))
        {
            LOG_WARNING("--state-trace と --input-record が同じファイルを指すため、状態の CSV は書きません");
        }
        else if (!m_Trace.Open(options.StateTracePath, SplitStateTraceSelectors(options.StateTraceEntities), error))
        {
            LOG_WARNING("状態の記録を開始できません。%s", error.c_str());
        }
    }

    void InputReplaySession::OnInputFrameBegun(InputSystem& input, Engine::ApplicationProcessor& processor, bool bStartReady)
    {
        if (m_Phase == EPhase::Finished)
        {
            return;
        }
        if (m_Phase == EPhase::Waiting)
        {
            if (!bStartReady)
            {
                return;
            }
            m_Phase = EPhase::Running;
            m_bFrameSimulated = false;
            input.ResetAbsoluteMouseTracking();
            // 読み込み待ちの間は、撮影の 1/60 秒、記録の刻み、壁時計で進む時間が異なる。
            // その差で残った固定ステップの余りと固定時計の端数を入力の記録・再生の 0 番に持ち越さない。
            if (m_Player.IsLoaded())
            {
                // 0 番の押下を受け取れるように、再生を始める前に入力のフォーカスを有効にする。
                m_bReplayTimingActive = true;
                processor.SetInputReplayFocusOverride(true);
                // このフレームの先頭で返した入力時刻から、固定・可変のどちらでも経過時間を加算する。
                m_Player.Start(input);
                BeginReplayTiming(m_Player.GetData(), processor);
                processor.ResetFixedStepRemainder();
            }
            else if (m_Recorder.IsRecording())
            {
                processor.ResetFixedStepRemainder();
                // 入力を中立に戻す操作も 0 番の先頭に記録する。
                input.SetInjectionObserver(&m_Recorder);
                m_Recorder.BeginFrame(0);
                input.ReleaseAll();
            }
            LOG_INFO("INPUT_SESSION_START replay=%d record=%d trace=%d",
                     m_Player.IsActive(), m_Recorder.IsRecording(), m_Trace.IsOpen());
        }
        else
        {
            // 次のフレームに入った時点で、前の Tick の経過時間と入力が確定する。
            if (m_Recorder.IsRecording() && !m_bFixedStep)
            {
                m_Recorder.RecordFrameDelta(m_Frame, processor.GetLastRawFrameDeltaNanoseconds());
            }
            ++m_Frame;
            m_bFrameSimulated = false;
            if (m_Recorder.IsRecording())
            {
                m_Recorder.BeginFrame(m_Frame);
            }
        }

        // 0 フレームの記録も、末尾や Esc による停止と同じ手順で再生を終える。
        if (m_Player.IsActive() && !m_Player.InjectFrame(input, m_Frame))
        {
            EndReplayTiming(processor);
        }
    }

    void InputReplaySession::EndReplayTiming(Engine::ApplicationProcessor& processor)
    {
        if (!m_bReplayTimingActive)
        {
            return;
        }
        m_bReplayTimingActive = false;
        m_bAdjustLiveTime = true;
        // 時計の復元とフォーカスの変更通知は、一方が失敗しても両方を試みる。
        RunCleanupSteps(
            [&]
            {
                if (processor.IsFrameDeltaReplayActive())
                {
                    processor.EndFrameDeltaReplay();
                }
            },
            [&] { processor.SetInputReplayFocusOverride(false); });
    }

    void InputReplaySession::OnSimulationAdvanced(World& world)
    {
        if (m_Phase != EPhase::Running)
        {
            return;
        }
        m_bFrameSimulated = true;
        if (m_Trace.IsOpen())
        {
            m_Trace.WriteFrame(world, m_Frame);
        }
    }

    void InputReplaySession::Finish(InputSystem& input, Engine::ApplicationProcessor& processor)
    {
        if (m_Phase == EPhase::Finished)
        {
            return;
        }
        m_Phase = EPhase::Finished;
        // 書き込みに失敗して記録が停止した場合も、登録した観測者を外す。
        if (input.GetInjectionObserver() == &m_Recorder)
        {
            input.SetInjectionObserver(nullptr);
        }
        // 最後の Tick が完了していればそのフレームも数え、途中で終了した場合は End で捨てる。
        const uint32_t frameCount = m_Frame + (m_bFrameSimulated ? 1u : 0u);
        RunCleanupSteps(
            [&] { m_Player.Stop(input, "shutdown"); },
            [&] { EndReplayTiming(processor); },
            [&]
            {
                if (m_Recorder.IsRecording() && m_bFrameSimulated && !m_bFixedStep)
                {
                    m_Recorder.RecordFrameDelta(m_Frame, processor.GetLastRawFrameDeltaNanoseconds());
                }
            },
            [&] { m_Recorder.End(frameCount); },
            [&] { m_Trace.Close(); });
        LOG_INFO("INPUT_SESSION_END frames=%u", frameCount);
    }

    int64_t InputReplaySession::MapInputTimeNanoseconds(int64_t steadyNanoseconds, int64_t pendingFrameDeltaNanoseconds)
    {
        // 再生終了後の最初の実測値で差を決め、以後は同じ差を保つ。
        if (m_bAdjustLiveTime)
        {
            m_LiveOffsetNanoseconds = steadyNanoseconds < m_LastInputNanoseconds - INT64_MAX
                ? INT64_MAX
                : std::max<int64_t>(0, m_LastInputNanoseconds - steadyNanoseconds);
            m_bAdjustLiveTime = false;
        }

        // 再生中は入力評価時だけ進める。大きな経過時間でも加算で時刻が逆転しないようにする。
        const bool bReplay = m_Player.IsActive();
        const int64_t base = bReplay ? m_LastInputNanoseconds : steadyNanoseconds;
        const int64_t delta = bReplay ? std::max<int64_t>(0, pendingFrameDeltaNanoseconds) : m_LiveOffsetNanoseconds;
        const int64_t time = base > INT64_MAX - delta ? INT64_MAX : base + delta;
        m_LastInputNanoseconds = std::max(time, m_LastInputNanoseconds);
        return m_LastInputNanoseconds;
    }

    bool InputReplaySession::IsReplayActive() const
    {
        return m_Player.IsActive();
    }
} // namespace NorvesLib::Core::Input
