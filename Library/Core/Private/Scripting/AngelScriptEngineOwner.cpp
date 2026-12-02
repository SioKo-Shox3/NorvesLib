#include "Scripting/AngelScriptEngineOwner.h"

#include "EngineGlobals/MemoryOverrides.h"
#include "Logging/LogMacros.h"

#include <cstdlib>

namespace NorvesLib::Core::Scripting
{
    namespace
    {
        struct AngelScriptAllocatorState
        {
            uint64_t AllocationCount = 0;
            uint64_t FreeCount = 0;
            asIScriptEngine* Engine = nullptr;
            bool bActive = false;
        };

        AngelScriptAllocatorState GAngelScriptAllocatorState;

        void* AngelScriptAllocate(size_t size)
        {
            void* memory = Memory::Malloc(size);
            if (memory != nullptr)
            {
                ++GAngelScriptAllocatorState.AllocationCount;
            }

            return memory;
        }

        void AngelScriptFree(void* memory)
        {
            if (memory != nullptr)
            {
                ++GAngelScriptAllocatorState.FreeCount;
            }

            Memory::Free(memory);
        }

        void UpdateAllocationDiagnostics(ScriptRuntimeDiagnostics& diagnostics)
        {
            diagnostics.AllocationCount = GAngelScriptAllocatorState.AllocationCount;
            diagnostics.FreeCount = GAngelScriptAllocatorState.FreeCount;
            diagnostics.LiveAllocationCount = diagnostics.AllocationCount >= diagnostics.FreeCount
                ? diagnostics.AllocationCount - diagnostics.FreeCount
                : 0;
        }
    }

    asIScriptEngine* CreateDefaultScriptEngine()
    {
        return asCreateScriptEngine();
    }

    asIScriptEngine* GetActiveAngelScriptEngine()
    {
        return GAngelScriptAllocatorState.Engine;
    }

    AngelScriptEngineOwner::AngelScriptEngineOwner() = default;

    AngelScriptEngineOwner::~AngelScriptEngineOwner()
    {
        if (m_bOwnsAllocator && !Shutdown())
        {
            std::abort();
        }
    }

    bool AngelScriptEngineOwner::Initialize(ScriptEngineFactory factory, ScriptEngineValidator validator)
    {
        if (m_Engine != nullptr || GAngelScriptAllocatorState.bActive || factory == nullptr)
        {
            return false;
        }

        GAngelScriptAllocatorState = {};
        GAngelScriptAllocatorState.bActive = true;
        m_Diagnostics = {};
        m_ScriptDiagnostics.Reset();

        if (asSetGlobalMemoryFunctions(&AngelScriptAllocate, &AngelScriptFree) < 0)
        {
            GAngelScriptAllocatorState.bActive = false;
            asResetGlobalMemoryFunctions();
            return false;
        }
        m_bOwnsAllocator = true;

        try
        {
            m_Engine = factory();
            if (m_Engine == nullptr)
            {
                Shutdown();
                return false;
            }

            // コンパイル・登録の診断（行・列・本文）を輪とログへ残すため、コールバックの登録を必須とする
            const int messageCallbackResult =
                m_Engine->SetMessageCallback(asFUNCTION(AngelScriptEngineOwner::OnEngineMessage), this, asCALL_CDECL);
            if (messageCallbackResult < 0)
            {
                NORVES_LOG_ERROR("Scripting", "AngelScript のメッセージのコールバックを登録できません: code=%d",
                                 messageCallbackResult);
                if (Shutdown())
                {
                    m_Diagnostics.LastResult = EScriptRuntimeResult::LoadFailed;
                }
                return false;
            }

            GAngelScriptAllocatorState.Engine = m_Engine;
            if (validator != nullptr && !validator(m_Engine))
            {
                const int remainingReferences = m_Engine->ShutDownAndRelease();
                if (remainingReferences != 0)
                {
                    m_Engine->AddRef();
                    m_bShutdownPending = true;
                    UpdateAllocationDiagnostics(m_Diagnostics);
                    m_Diagnostics.LastResult = EScriptRuntimeResult::ExecutionFailed;
                    return false;
                }

                m_Engine = nullptr;
                GAngelScriptAllocatorState.Engine = nullptr;
                asResetGlobalMemoryFunctions();
                UpdateAllocationDiagnostics(m_Diagnostics);
                m_Diagnostics.LastResult = EScriptRuntimeResult::LoadFailed;
                GAngelScriptAllocatorState.bActive = false;
                m_bOwnsAllocator = false;
                return false;
            }
        }
        catch (...)
        {
            Shutdown();
            m_Diagnostics.LastResult = EScriptRuntimeResult::ExecutionFailed;
            return false;
        }

        m_Diagnostics.LastResult = EScriptRuntimeResult::Success;
        return true;
    }

    bool AngelScriptEngineOwner::Shutdown()
    {
        if (!m_bOwnsAllocator)
        {
            return false;
        }

        if (m_Engine != nullptr)
        {
            const int remainingReferences = m_bShutdownPending
                ? m_Engine->Release()
                : m_Engine->ShutDownAndRelease();
            if (remainingReferences != 0)
            {
                m_Engine->AddRef();
                m_bShutdownPending = true;
                UpdateAllocationDiagnostics(m_Diagnostics);
                m_Diagnostics.LastResult = EScriptRuntimeResult::ExecutionFailed;
                return false;
            }

            m_Engine = nullptr;
        }

        asResetGlobalMemoryFunctions();
        UpdateAllocationDiagnostics(m_Diagnostics);
        m_Diagnostics.ActiveBindingCount = 0;
        m_Diagnostics.LastResult = EScriptRuntimeResult::Success;
        GAngelScriptAllocatorState.Engine = nullptr;
        GAngelScriptAllocatorState.bActive = false;
        m_bOwnsAllocator = false;
        m_bShutdownPending = false;
        return true;
    }

    bool AngelScriptEngineOwner::IsInitialized() const
    {
        return m_Engine != nullptr;
    }

    bool AngelScriptEngineOwner::OwnsGlobalAllocator() const
    {
        return m_bOwnsAllocator && GAngelScriptAllocatorState.bActive;
    }

    asIScriptEngine* AngelScriptEngineOwner::GetEngine() const
    {
        return m_Engine;
    }

    const ScriptRuntimeDiagnostics& AngelScriptEngineOwner::GetDiagnostics() const
    {
        return m_Diagnostics;
    }

    const ScriptDiagnostics& AngelScriptEngineOwner::GetScriptDiagnostics() const
    {
        return m_ScriptDiagnostics;
    }

    void AngelScriptEngineOwner::OnEngineMessage(const asSMessageInfo* message, void* param)
    {
        // AngelScript の中から呼ばれるので、例外を外へ出さない
        try
        {
            if (message == nullptr || param == nullptr)
            {
                return;
            }

            const char* section = message->section != nullptr ? message->section : "";
            const char* text = message->message != nullptr ? message->message : "";
            EScriptDiagnosticType type = EScriptDiagnosticType::Error;
            const char* typeName = "error";
            if (message->type == asMSGTYPE_WARNING)
            {
                type = EScriptDiagnosticType::Warning;
                typeName = "warning";
            }
            else if (message->type == asMSGTYPE_INFORMATION)
            {
                type = EScriptDiagnosticType::Information;
                typeName = "info";
            }

            static_cast<AngelScriptEngineOwner*>(param)->m_ScriptDiagnostics.Push(
                section, static_cast<int32_t>(message->row), static_cast<int32_t>(message->col), type, text);
            if (type == EScriptDiagnosticType::Information)
            {
                NORVES_LOG_INFO("Scripting", "SCRIPT_DIAGNOSTIC section=%s row=%d col=%d type=%s text=%s",
                                section, message->row, message->col, typeName, text);
            }
            else
            {
                NORVES_LOG_WARNING("Scripting", "SCRIPT_DIAGNOSTIC section=%s row=%d col=%d type=%s text=%s",
                                   section, message->row, message->col, typeName, text);
            }
        }
        catch (...)
        {
        }
    }

    void ScriptDiagnostics::Reset()
    {
        for (ScriptDiagnostic& entry : m_Entries)
        {
            entry = ScriptDiagnostic{};
        }
        m_NextIndex = 0;
        m_Count = 0;
        m_LatestSerial = 0;
    }

    void ScriptDiagnostics::Push(
        const char* section, int32_t row, int32_t column, EScriptDiagnosticType type, const char* text)
    {
        ScriptDiagnostic& entry = m_Entries[m_NextIndex];
        entry.Section = section != nullptr ? section : "";
        entry.Row = row;
        entry.Column = column;
        entry.Type = type;
        entry.Text = text != nullptr ? text : "";
        entry.Serial = ++m_LatestSerial;
        m_NextIndex = (m_NextIndex + 1) % Capacity;
        if (m_Count < Capacity)
        {
            ++m_Count;
        }
    }

    uint32_t ScriptDiagnostics::GetCount() const
    {
        return m_Count;
    }

    uint64_t ScriptDiagnostics::GetLatestSerial() const
    {
        return m_LatestSerial;
    }

    bool ScriptDiagnostics::GetFromNewest(uint32_t indexFromNewest, ScriptDiagnostic& outDiagnostic) const
    {
        if (indexFromNewest >= m_Count)
        {
            return false;
        }

        // 最新は m_NextIndex の 1 つ前。そこから indexFromNewest だけ古い方へ戻る
        const uint32_t index = (m_NextIndex + Capacity - 1 - indexFromNewest) % Capacity;
        outDiagnostic = m_Entries[index];
        return true;
    }

    void AngelScriptEngineOwner::SetLastResult(EScriptRuntimeResult result)
    {
        m_Diagnostics.LastResult = result;
    }

    void AngelScriptEngineOwner::SetActiveBindingCount(uint32_t count)
    {
        m_Diagnostics.ActiveBindingCount = count;
    }

    void AngelScriptEngineOwner::SetReloadGeneration(uint64_t generation)
    {
        m_Diagnostics.ReloadGeneration = generation;
    }

    void AngelScriptEngineOwner::IncrementGcStepCount()
    {
        ++m_Diagnostics.GcStepCount;
    }

} // namespace NorvesLib::Core::Scripting
