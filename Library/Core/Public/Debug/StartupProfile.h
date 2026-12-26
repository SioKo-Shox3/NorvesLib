#pragma once

#include "Debug/DebugConfig.h"
#include "Container/String.h"
#include <cstdint>

#ifndef NORVES_ENABLE_STARTUP_PROFILE
#define NORVES_ENABLE_STARTUP_PROFILE NORVES_BUILD_DEVELOPMENT
#endif

#if NORVES_ENABLE_STARTUP_PROFILE
#include "Container/FixedArray.h"
#include "Thread/Atomic.h"
#include "Thread/Mutex.h"
#endif

namespace NorvesLib::Debug
{
    namespace StartupStageNames
    {
        inline constexpr const char* WindowCreated = "window_created";
        inline constexpr const char* RhiDeviceCreate = "rhi_device_create";
        inline constexpr const char* SwapchainCreate = "swapchain_create";
        inline constexpr const char* ShaderCompile = "shader_compile";
        inline constexpr const char* DfgLut = "dfg_lut";
        inline constexpr const char* IblSourceDecode = "ibl_source_decode";
        inline constexpr const char* IblDerive = "ibl_derive";
        inline constexpr const char* IblUpload = "ibl_upload";
        inline constexpr const char* SkyLut = "sky_lut";
        inline constexpr const char* AssetFlush = "asset_flush";
        inline constexpr const char* FirstFrameSubmitted = "first_frame_submitted";
        inline constexpr const char* FirstFramePresented = "first_frame_presented";
    } // namespace StartupStageNames

    /** @brief 起動から最初の表示までに始まった処理を記録する。 */
    class StartupProfile
    {
    public:
        StartupProfile(const StartupProfile&) = delete;
        StartupProfile& operator=(const StartupProfile&) = delete;
        StartupProfile(StartupProfile&&) = delete;
        StartupProfile& operator=(StartupProfile&&) = delete;

#if NORVES_ENABLE_STARTUP_PROFILE
        StartupProfile();
        void SetOutputPath(const Core::Container::String& path);
        void SetPipelineCacheEnabled(bool bEnabled);
        static void NoteFrameSubmitted();
        static void NoteFramePresented();
        void NoteShaderCacheHit(bool bBundle);

        /**
         * @brief 記録する全スレッドの停止後に GameThread から一度だけ呼ぶ。
         * 未出力のシェーダー集計をログに出し、保存先が指定されていれば JSON を書く。
         */
        bool WriteReport();

    private:
        friend class ScopedStartupStage;
        friend class ScopedStartupShaderCompile;

        static constexpr uint32_t StageCapacity = 256;
        static constexpr uint32_t FrameStageCount = 2;
        static constexpr uint32_t ShaderFileCapacity = 512;
        static constexpr uint32_t FileNameBytes = 128;
        static constexpr uint32_t TopFileCount = 8;

        struct Stage
        {
            const char* Name = nullptr;
            uint32_t ThreadId = 0;
            int64_t StartTicks = 0;
            int64_t DurationTicks = 0;
            int32_t ParentIndex = -1;
            bool bSuccess = false;
            bool bFinished = false;
            bool bHasCacheResult = false;
            bool bCacheHit = false;
        };

        // 枠の予約と初回表示による締め切りを一度の比較交換で行う。
        struct StageState
        {
            uint16_t Count = 0;
            bool bSubmitted = false;
            bool bPresented = false;
        };

        struct ShaderFile
        {
            char Name[FileNameBytes]{};
            uint64_t NameHash = 0;
            int64_t DurationTicks = 0;
            uint64_t Count = 0;
        };

        static int64_t NowTicks();
        void RecordFrameStage(uint32_t index, const char* name, int64_t endTicks);
        void LogShaderCompilesOnce();
        int32_t BeginStage(const char* name, int32_t parentIndex);
        void AddShaderCompile(const ShaderFile& file, int64_t startTicks, int64_t durationTicks, bool bSuccess);
        double Milliseconds(int64_t ticks) const;

        Core::Container::String m_OutputPath;
        bool m_bPipelineCacheEnabled = true;
        bool m_bProcessStart = false;
        uint32_t m_MainThreadId = 0;
        int64_t m_OriginTicks = 0;
        int64_t m_TicksPerSecond = 0;
        Thread::Atomic<StageState> m_State{};
        Thread::Atomic<uint64_t> m_Dropped{0};
        Core::Container::FixedArray<Stage, StageCapacity + FrameStageCount> m_Stages;

        Thread::Mutex m_ShaderMutex;
        bool m_bShaderCompilesLogged = false;
        uint64_t m_BundleHits = 0;
        uint64_t m_DiskHits = 0;
        uint32_t m_ActiveCompiles = 0;
        int64_t m_FirstCompileTicks = 0;
        int64_t m_CompileTicks = 0;
        uint64_t m_CompileCount = 0;
        uint64_t m_FailedCount = 0;
        uint32_t m_FileCount = 0;
        Core::Container::FixedArray<ShaderFile, ShaderFileCapacity> m_Files;
#else
        StartupProfile() = default;
        void SetOutputPath(const Core::Container::String&)
        {
        }
        void SetPipelineCacheEnabled(bool)
        {
        }
        static void NoteFrameSubmitted()
        {
        }
        static void NoteFramePresented()
        {
        }
        void NoteShaderCacheHit(bool)
        {
        }
        bool WriteReport()
        {
            return false;
        }
#endif
    };

    /** @brief 名前には静的な寿命を持つ文字列を渡す。SetSuccess で計測を終え、省略時はスコープの終わりに失敗を記録する。 */
    class ScopedStartupStage
    {
    public:
        ScopedStartupStage(const ScopedStartupStage&) = delete;
        ScopedStartupStage& operator=(const ScopedStartupStage&) = delete;
        ScopedStartupStage(ScopedStartupStage&&) = delete;
        ScopedStartupStage& operator=(ScopedStartupStage&&) = delete;

#if NORVES_ENABLE_STARTUP_PROFILE
        explicit ScopedStartupStage(const char* name);
        ~ScopedStartupStage();
        void SetSuccess(bool bSuccess = true);
        /// 計測の終了時刻を変えずに、キャッシュがヒットしたかを記録する。SetSuccess の前後どちらでも呼べる。
        void SetCacheHit(bool bHit);

    private:
        StartupProfile* m_Profile = nullptr;
        ScopedStartupStage* m_Previous = nullptr;
        int32_t m_Index = -1;
#else
        explicit ScopedStartupStage(const char*)
        {
        }
        void SetSuccess(bool = true)
        {
        }
        void SetCacheHit(bool)
        {
        }
#endif
    };

    /** @brief コンパイルの所要時間をファイル別に加算する。 */
    class ScopedStartupShaderCompile
    {
    public:
        ScopedStartupShaderCompile(const ScopedStartupShaderCompile&) = delete;
        ScopedStartupShaderCompile& operator=(const ScopedStartupShaderCompile&) = delete;
        ScopedStartupShaderCompile(ScopedStartupShaderCompile&&) = delete;
        ScopedStartupShaderCompile& operator=(ScopedStartupShaderCompile&&) = delete;

#if NORVES_ENABLE_STARTUP_PROFILE
        explicit ScopedStartupShaderCompile(const Core::Container::String& file);
        ~ScopedStartupShaderCompile();
        void SetSuccess(bool bSuccess = true)
        {
            m_bSuccess = bSuccess;
        }

    private:
        StartupProfile* m_Profile = nullptr;
        StartupProfile::ShaderFile m_File;
        int64_t m_StartTicks = 0;
        bool m_bSuccess = false;
#else
        explicit ScopedStartupShaderCompile(const Core::Container::String&)
        {
        }
        void SetSuccess(bool = true)
        {
        }
#endif
    };
} // namespace NorvesLib::Debug
