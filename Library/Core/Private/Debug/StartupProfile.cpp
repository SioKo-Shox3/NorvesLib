#include "Debug/StartupProfile.h"

#if NORVES_ENABLE_STARTUP_PROFILE

#include "Diagnostics/BuildInfo.h"
#include "Engine/Engine.h"
#include "Logging/LogMacros.h"
#include "Platform/PlatformFile.h"
#include "Text/JsonWriter.h"

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#include <Windows.h>
#else
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#endif

namespace NorvesLib::Debug
{
    using Core::Container::String;

    namespace
    {
        thread_local ScopedStartupStage* s_CurrentStage = nullptr;

        uint32_t CurrentThreadId()
        {
#ifdef _WIN32
            return static_cast<uint32_t>(::GetCurrentThreadId());
#else
            return static_cast<uint32_t>(syscall(SYS_gettid));
#endif
        }

        void LogStage(const char* name, double ms, bool bSuccess, const char* cacheResult = "")
        {
            NORVES_LOG_INFO("AssetLoadProfile", "stage=%s role=startup ms=%.3f success=%d%s",
                            name, ms, bSuccess ? 1 : 0, cacheResult);
        }
    }

    int64_t StartupProfile::NowTicks()
    {
#ifdef _WIN32
        LARGE_INTEGER counter;
        ::QueryPerformanceCounter(&counter);
        return counter.QuadPart;
#else
        timespec now{};
        clock_gettime(CLOCK_MONOTONIC, &now);
        return now.tv_sec * 1000000000LL + now.tv_nsec;
#endif
    }

    StartupProfile::StartupProfile()
        : m_MainThreadId(CurrentThreadId()), m_OriginTicks(NowTicks())
    {
#ifdef _WIN32
        LARGE_INTEGER frequency;
        ::QueryPerformanceFrequency(&frequency);
        m_TicksPerSecond = frequency.QuadPart;

        FILETIME created, exited, kernel, user;
        if (::GetProcessTimes(::GetCurrentProcess(), &created, &exited, &kernel, &user))
        {
            FILETIME now;
            ::GetSystemTimePreciseAsFileTime(&now);
            const int64_t ticks = NowTicks();
            const auto fileTime = [](FILETIME time)
            {
                return (static_cast<int64_t>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
            };
            const int64_t elapsed = fileTime(now) - fileTime(created);
            if (elapsed >= 0)
            {
                // FILETIME は 100 ns 単位。ここだけ壁時計を使い、以後の差は QPC で取る。
                m_OriginTicks = ticks - static_cast<int64_t>(elapsed * (m_TicksPerSecond / 10000000.0));
                m_bProcessStart = true;
            }
        }
#else
        m_TicksPerSecond = 1000000000;
#endif
    }

    double StartupProfile::Milliseconds(int64_t ticks) const
    {
        return ticks * 1000.0 / m_TicksPerSecond;
    }

    void StartupProfile::SetOutputPath(const String& path)
    {
        m_OutputPath = path;
    }

    void StartupProfile::SetPipelineCacheEnabled(bool bEnabled)
    {
        m_bPipelineCacheEnabled = bEnabled;
    }

    int32_t StartupProfile::BeginStage(const char* name, int32_t parentIndex)
    {
        auto state = m_State.Load();
        while (!state.bPresented)
        {
            // 初回提出の枠は通常の段の上限に含めない。満杯なら番号を進めない。
            if (state.Count >= StageCapacity + (state.bSubmitted ? 1u : 0u))
            {
                ++m_Dropped;
                break;
            }
            auto next = state;
            ++next.Count;
            const int64_t start = NowTicks();
            if (m_State.CompareExchangeWeak(state, next))
            {
                auto& stage = m_Stages[state.Count];
                stage.Name = name;
                stage.ThreadId = CurrentThreadId();
                stage.StartTicks = start;
                stage.ParentIndex = parentIndex;
                return state.Count;
            }
        }
        return -1;
    }

    ScopedStartupStage::ScopedStartupStage(const char* name)
    {
        if (!Core::Engine::GEngine || !name)
        {
            return;
        }
        m_Profile = &Core::Engine::GEngine->GetStartupProfile();
        m_Previous = s_CurrentStage;
        const int32_t parent = m_Previous && m_Previous->m_Profile == m_Profile ? m_Previous->m_Index : -1;
        m_Index = m_Profile->BeginStage(name, parent);
        if (m_Index >= 0)
        {
            s_CurrentStage = this;
        }
    }

    void ScopedStartupStage::SetSuccess(bool bSuccess)
    {
        if (m_Index < 0)
        {
            return;
        }
        auto& stage = m_Profile->m_Stages[m_Index];
        stage.DurationTicks = StartupProfile::NowTicks() - stage.StartTicks;
        stage.bSuccess = bSuccess;
        stage.bFinished = true;
    }

    void ScopedStartupStage::SetCacheHit(bool bHit)
    {
        if (m_Index >= 0)
        {
            auto& stage = m_Profile->m_Stages[m_Index];
            stage.bHasCacheResult = true;
            stage.bCacheHit = bHit;
        }
    }

    ScopedStartupStage::~ScopedStartupStage()
    {
        if (m_Index < 0)
        {
            return;
        }
        s_CurrentStage = m_Previous;
        const auto& stage = m_Profile->m_Stages[m_Index];
        if (!stage.bFinished)
        {
            SetSuccess(false);
        }
        const char* cacheResult = stage.bHasCacheResult ? (stage.bCacheHit ? " cache_hit=1" : " cache_hit=0") : "";
        LogStage(stage.Name, m_Profile->Milliseconds(stage.DurationTicks), stage.bSuccess, cacheResult);
    }

    void StartupProfile::RecordFrameStage(uint32_t index, const char* name, int64_t endTicks)
    {
        auto& stage = m_Stages[index];
        stage.Name = name;
        stage.ThreadId = CurrentThreadId();
        stage.StartTicks = m_OriginTicks;
        stage.DurationTicks = endTicks - m_OriginTicks;
        stage.bSuccess = true;
        stage.bFinished = true;
        LogStage(name, Milliseconds(stage.DurationTicks), true);
    }

    void StartupProfile::NoteFrameSubmitted()
    {
        if (!Core::Engine::GEngine)
        {
            return;
        }
        auto& profile = Core::Engine::GEngine->GetStartupProfile();
        auto state = profile.m_State.Load();
        if (state.bSubmitted)
        {
            return;
        }

        const int64_t endTicks = NowTicks();
        do
        {
            auto next = state;
            next.bSubmitted = true;
            ++next.Count;
            if (profile.m_State.CompareExchangeWeak(state, next))
            {
                profile.RecordFrameStage(state.Count, StartupStageNames::FirstFrameSubmitted, endTicks);
                return;
            }
        } while (!state.bSubmitted);
    }

    void StartupProfile::NoteFramePresented()
    {
        if (!Core::Engine::GEngine)
        {
            return;
        }
        auto& profile = Core::Engine::GEngine->GetStartupProfile();
        auto state = profile.m_State.Load();
        if (state.bPresented)
        {
            return;
        }

        const int64_t endTicks = NowTicks();
        {
            // コンパイルとキャッシュ命中の受付も、表示の枠を予約した時点で締め切る。
            Thread::ScopedLock lock(profile.m_ShaderMutex);
            for (;;)
            {
                auto next = state;
                next.bPresented = true;
                ++next.Count;
                if (profile.m_State.CompareExchangeWeak(state, next))
                {
                    break;
                }
                if (state.bPresented)
                {
                    return;
                }
            }
        }
        profile.RecordFrameStage(state.Count, StartupStageNames::FirstFramePresented, endTicks);
        profile.LogShaderCompilesOnce();
    }

    void StartupProfile::NoteShaderCacheHit(bool bBundle)
    {
        if (m_State.Load().bPresented)
        {
            return;
        }
        Thread::ScopedLock lock(m_ShaderMutex);
        if (m_State.Load().bPresented)
        {
            return;
        }
        if (bBundle)
        {
            ++m_BundleHits;
        }
        else
        {
            ++m_DiskHits;
        }
    }

    ScopedStartupShaderCompile::ScopedStartupShaderCompile(const String& file)
    {
        if (!Core::Engine::GEngine)
        {
            return;
        }
        auto& profile = Core::Engine::GEngine->GetStartupProfile();
        if (profile.m_State.Load().bPresented)
        {
            return;
        }
        {
            Thread::ScopedLock lock(profile.m_ShaderMutex);
            if (profile.m_State.Load().bPresented)
            {
                return;
            }
            ++profile.m_ActiveCompiles;
            m_Profile = &profile;
            m_StartTicks = StartupProfile::NowTicks();
        }

        // 表示名が同じ長いパスも区別できるよう、切り詰める前の全体をハッシュに含める。
        m_File.NameHash = 14695981039346656037ull;
        for (const unsigned char byte : file)
        {
            m_File.NameHash = (m_File.NameHash ^ byte) * 1099511628211ull;
        }
        size_t length = file.size();
        if (length >= sizeof(m_File.Name))
        {
            length = sizeof(m_File.Name) - 1;
            while (length > 0 && (file[length] & 0xc0) == 0x80)
            {
                --length;
            }
        }
        std::memcpy(m_File.Name, file.c_str(), length);
        m_File.Name[length] = '\0';
    }

    ScopedStartupShaderCompile::~ScopedStartupShaderCompile()
    {
        if (m_Profile)
        {
            const int64_t duration = StartupProfile::NowTicks() - m_StartTicks;
            m_Profile->AddShaderCompile(m_File, m_StartTicks, duration, m_bSuccess);
        }
    }

    void StartupProfile::AddShaderCompile(const ShaderFile& file, int64_t startTicks, int64_t durationTicks, bool bSuccess)
    {
        {
            Thread::ScopedLock lock(m_ShaderMutex);
            if (m_CompileCount == 0 || startTicks < m_FirstCompileTicks)
            {
                m_FirstCompileTicks = startTicks;
            }
            m_CompileTicks += durationTicks;
            ++m_CompileCount;
            if (!bSuccess)
            {
                ++m_FailedCount;
            }

            uint32_t index = 0;
            while (index < m_FileCount)
            {
                const auto& entry = m_Files[index];
                if (entry.NameHash == file.NameHash && std::strcmp(entry.Name, file.Name) == 0)
                {
                    break;
                }
                ++index;
            }
            if (index == ShaderFileCapacity)
            {
                ++m_Dropped;
            }
            else
            {
                if (index == m_FileCount)
                {
                    m_Files[m_FileCount++] = file;
                }
                m_Files[index].DurationTicks += durationTicks;
                ++m_Files[index].Count;
            }

            // 表示をまたいだコンパイルがあれば、最後の一件が確定した合計を出す。
            --m_ActiveCompiles;
            if (m_ActiveCompiles != 0 || !m_State.Load().bPresented)
            {
                return;
            }
        }
        LogShaderCompilesOnce();
    }

    void StartupProfile::LogShaderCompilesOnce()
    {
        {
            Thread::ScopedLock lock(m_ShaderMutex);
            if (m_bShaderCompilesLogged || m_ActiveCompiles != 0)
            {
                return;
            }
            m_bShaderCompilesLogged = true;
        }
        LogStage(StartupStageNames::ShaderCompile, Milliseconds(m_CompileTicks), m_FailedCount == 0);
    }

    bool StartupProfile::WriteReport()
    {
        LogShaderCompilesOnce();
        if (m_OutputPath.empty())
        {
            return false;
        }

        const auto& build = Core::Diagnostics::GetBuildInfo();
        Core::JsonWriter writer(true);
        writer.BeginObject();
        writer.WriteUInt64("version", 1);
        writer.WriteString("configuration", build.Config);
        writer.WriteString("commit", build.GitHash);
        writer.WriteBool("commit_dirty", build.bDirty);
        writer.WriteString("time_origin", m_bProcessStart ? "process_start" : "engine_create");
        writer.WriteUInt64("main_thread_id", m_MainThreadId);
        writer.BeginObject("cache");
        writer.WriteBool("pipeline_cache", m_bPipelineCacheEnabled);
        writer.WriteUInt64("shader_bundle_hits", m_BundleHits);
        writer.WriteUInt64("shader_disk_hits", m_DiskHits);
        writer.EndObject();
        writer.WriteUInt64("dropped_count", m_Dropped.Load());
        writer.BeginArray("stages");

        // 予約した枠は未完の段も含めてすべて順に出すため、親の添字はそのまま使える。
        const uint32_t count = m_State.Load().Count;
        for (uint32_t i = 0; i < count; ++i)
        {
            const auto& stage = m_Stages[i];
            writer.BeginObject();
            writer.WriteString("name", stage.Name);
            writer.WriteUInt64("thread_id", stage.ThreadId);
            writer.WriteNumber("start_ms", Milliseconds(stage.StartTicks - m_OriginTicks));
            if (stage.bFinished)
            {
                writer.WriteNumber("duration_ms", Milliseconds(stage.DurationTicks));
            }
            else
            {
                writer.WriteNull("duration_ms");
            }
            writer.WriteBool("success", stage.bFinished && stage.bSuccess);
            if (stage.bHasCacheResult)
            {
                writer.WriteBool("cache_hit", stage.bCacheHit);
            }
            if (stage.ParentIndex >= 0)
            {
                writer.WriteInt64("parent_index", stage.ParentIndex);
            }
            else
            {
                writer.WriteNull("parent_index");
            }
            writer.EndObject();
        }

        writer.BeginObject();
        writer.WriteString("name", StartupStageNames::ShaderCompile);
        writer.WriteNull("thread_id");
        if (m_CompileCount != 0)
        {
            writer.WriteNumber("start_ms", Milliseconds(m_FirstCompileTicks - m_OriginTicks));
        }
        else
        {
            writer.WriteNull("start_ms");
        }
        writer.WriteNumber("duration_ms", Milliseconds(m_CompileTicks));
        writer.WriteBool("success", m_FailedCount == 0);
        writer.WriteNull("parent_index");
        writer.WriteUInt64("count", m_CompileCount);
        writer.WriteUInt64("failed_count", m_FailedCount);
        writer.BeginArray("top_files");
        const uint32_t top = m_FileCount < TopFileCount ? m_FileCount : TopFileCount;
        std::partial_sort(m_Files.begin(), m_Files.begin() + top, m_Files.begin() + m_FileCount,
                          [](const ShaderFile& a, const ShaderFile& b)
                          {
                              return a.DurationTicks > b.DurationTicks;
                          });
        for (uint32_t i = 0; i < top; ++i)
        {
            const auto& file = m_Files[i];
            writer.BeginObject();
            writer.WriteString("file", file.Name);
            writer.WriteUInt64("count", file.Count);
            writer.WriteNumber("ms", Milliseconds(file.DurationTicks));
            writer.EndObject();
        }
        writer.EndArray();
        writer.EndObject();
        writer.EndArray();
        writer.EndObject();

        if (!writer.IsComplete())
        {
            NORVES_LOG_WARNING("StartupProfile", "起動記録を %s に保存できません。JSON の作成に失敗しました。", m_OutputPath.c_str());
            return false;
        }
        const String parent = Core::Platform::GetParentPath(m_OutputPath);
        if (!parent.empty())
        {
            const auto result = Core::Platform::CreateDirectories(parent);
            if (!result.bSuccess)
            {
                NORVES_LOG_WARNING("StartupProfile", "起動記録の保存先 %s の親フォルダを作成できません。%s（エラー %u）",
                                   m_OutputPath.c_str(), result.Message.c_str(), result.NativeError);
                return false;
            }
        }

        const String text = writer.ToString();
        const Core::Container::Span<const uint8_t> bytes{reinterpret_cast<const uint8_t*>(text.data()), text.size()};
        const auto result = Core::Platform::WriteFileAtomic(m_OutputPath, bytes, false);
        if (!result.bSuccess)
        {
            NORVES_LOG_WARNING("StartupProfile", "起動記録を %s に保存できません。%s（エラー %u）",
                               m_OutputPath.c_str(), result.Message.c_str(), result.NativeError);
            return false;
        }
        return true;
    }
} // namespace NorvesLib::Debug

#endif
