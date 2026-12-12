#pragma once

#include "Scripting/ScriptRuntime.h"

#include <angelscript.h>

namespace NorvesLib::Core::Scripting
{
    using ScriptEngineFactory = asIScriptEngine* (*)();
    using ScriptEngineValidator = bool (*)(asIScriptEngine*);

    asIScriptEngine* CreateDefaultScriptEngine();
    asIScriptEngine* GetActiveAngelScriptEngine();

    /// コンパイル・登録の診断を新しい順に残す輪。満杯になると古いものから上書きする。GameThread 専用
    class ScriptDiagnostics final
    {
    public:
        static constexpr uint32_t Capacity = 64;

        /// 中身と通し番号を空に戻す
        void Reset();
        /// 診断を 1 件積み、通し番号（1 から）を振る。満杯なら最も古いものを上書きする
        void Push(const char* section, int32_t row, int32_t column, EScriptDiagnosticType type, const char* text);
        /// 輪に残っている件数（最大 Capacity）
        uint32_t GetCount() const;
        /// 最後に積んだ診断の通し番号（0 は未記録）
        uint64_t GetLatestSerial() const;
        /// 新しい順に取り出す。0 が最新。範囲外は false
        bool GetFromNewest(uint32_t indexFromNewest, ScriptDiagnostic& outDiagnostic) const;

    private:
        ScriptDiagnostic m_Entries[Capacity];
        uint32_t m_NextIndex = 0;
        uint32_t m_Count = 0;
        uint64_t m_LatestSerial = 0;
    };

    class AngelScriptEngineOwner final
    {
    public:
        AngelScriptEngineOwner();
        ~AngelScriptEngineOwner();
        AngelScriptEngineOwner(const AngelScriptEngineOwner&) = delete;
        AngelScriptEngineOwner& operator=(const AngelScriptEngineOwner&) = delete;

        bool Initialize(
            ScriptEngineFactory factory = &CreateDefaultScriptEngine,
            ScriptEngineValidator validator = nullptr);
        bool Shutdown();
        bool IsInitialized() const;
        bool OwnsGlobalAllocator() const;
        asIScriptEngine* GetEngine() const;
        const ScriptRuntimeDiagnostics& GetDiagnostics() const;
        /// エンジンのメッセージのコールバックが積んだコンパイル・登録の診断
        const ScriptDiagnostics& GetScriptDiagnostics() const;
        void SetLastResult(EScriptRuntimeResult result);
        void SetActiveBindingCount(uint32_t count);
        void SetReloadGeneration(uint64_t generation);
        void IncrementGcStepCount();

    private:
        static void OnEngineMessage(const asSMessageInfo* message, void* param);

        asIScriptEngine* m_Engine = nullptr;
        ScriptRuntimeDiagnostics m_Diagnostics;
        ScriptDiagnostics m_ScriptDiagnostics;
        bool m_bOwnsAllocator = false;
        bool m_bShutdownPending = false;
    };
} // namespace NorvesLib::Core::Scripting
