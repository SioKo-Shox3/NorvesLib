// 同じ論理パスと内容のスクリプトのモジュールを束縛の間で共有する
#include "Scripting/ScriptModuleCache.h"

#include "Logging/LogMacros.h"

#include <angelscript.h>

#include <cstdio>
#include <utility>

namespace NorvesLib::Core::Scripting
{
    void ScriptModuleCache::Initialize(asIScriptEngine& engine)
    {
        if (m_Engine != nullptr)
        {
            NORVES_LOG_ERROR("Scripting", "モジュールのキャッシュは既に初期化されています");
            return;
        }
        m_Engine = &engine;
        m_BuildCount = 0;
        m_ShareHitCount = 0;
    }

    bool ScriptModuleCache::Shutdown()
    {
        if (m_Engine == nullptr || m_bShuttingDown)
        {
            return true;
        }

        m_bShuttingDown = true;
        bool bSucceeded = true;
        if (m_ModuleCount != 0)
        {
            NORVES_LOG_WARNING("Scripting", "終了時に参照が残っているモジュールを %u 件破棄します", m_ModuleCount);
            for (Entry& entry : m_Entries)
            {
                if (entry.Module != nullptr && !Discard(entry))
                {
                    bSucceeded = false;
                }
            }
        }
        // 再初期化しても以前の参照が有効にならないよう、空き番号ごとの世代は残す。
        m_Engine = nullptr;
        m_bShuttingDown = false;
        return bSucceeded;
    }

    ScriptModuleLease ScriptModuleCache::FindPublished(
        Container::StringView logicalPath, ScriptContentHash contentHash) const
    {
        for (uint32_t index = 0; index < m_Entries.size(); ++index)
        {
            const Entry& entry = m_Entries[index];
            if (entry.bPublished && entry.ContentHash == contentHash &&
                Container::StringView(entry.LogicalPath) == logicalPath)
            {
                return {index, entry.Generation};
            }
        }
        return {};
    }

    bool ScriptModuleCache::TryAcquire(
        Container::StringView logicalPath, ScriptContentHash contentHash, ScriptModuleLease& outLease)
    {
        if (!AddRef(FindPublished(logicalPath, contentHash), outLease))
        {
            return false;
        }
        ++m_ShareHitCount;
        return true;
    }

    asIScriptModule* ScriptModuleCache::Create(
        Container::StringView logicalPath, ScriptContentHash contentHash, ScriptModuleLease& outLease)
    {
        if (m_Engine == nullptr || m_bShuttingDown || outLease.IsValid())
        {
            return nullptr;
        }

        uint32_t index = 0;
        while (index < m_Entries.size() && (m_Entries[index].Module != nullptr || m_Entries[index].Generation == 0))
        {
            ++index;
        }
        if (index == ScriptModuleLease::InvalidEntryIndex)
        {
            return nullptr;
        }
        if (index == m_Entries.size())
        {
            m_Entries.emplace_back();
        }

        // モジュールを作った後に文字列や配列の確保が失敗して参照を失わないよう、先に用意する。
        Entry entry;
        entry.Generation = m_Entries[index].Generation;
        char name[96]{};
        sprintf_s(name, "NorvesScriptShared_%u_%u", index, entry.Generation);
        entry.LogicalPath = Container::String(logicalPath);
        entry.ModuleName = name;
        ++m_BuildCount;
        entry.Module = m_Engine->GetModule(entry.ModuleName.c_str(), asGM_ALWAYS_CREATE);
        if (entry.Module == nullptr)
        {
            return nullptr;
        }

        entry.ContentHash = contentHash;
        entry.RefCount = 1;
        m_Entries[index] = std::move(entry);
        ++m_ModuleCount;
        outLease = {index, m_Entries[index].Generation};
        return m_Entries[index].Module;
    }

    bool ScriptModuleCache::Publish(ScriptModuleLease& lease)
    {
        if (GetModule(lease) == nullptr)
        {
            return false;
        }
        Entry& entry = m_Entries[lease.EntryIndex];
        const ScriptModuleLease published = FindPublished(entry.LogicalPath, entry.ContentHash);
        if (published.IsValid() && (published.EntryIndex != lease.EntryIndex || published.Generation != lease.Generation))
        {
            ScriptModuleLease adopted;
            if (!AddRef(published, adopted))
            {
                return false;
            }

            // 破棄に失敗しても元の参照は無効になる。エラーは Discard が記録する。
            Release(lease);
            lease = adopted;
            ++m_ShareHitCount;
            return true;
        }
        entry.bPublished = true;
        return true;
    }

    bool ScriptModuleCache::AddRef(const ScriptModuleLease& lease, ScriptModuleLease& outLease)
    {
        if (outLease.IsValid() || GetModule(lease) == nullptr)
        {
            return false;
        }
        Entry& entry = m_Entries[lease.EntryIndex];
        if (entry.RefCount == ~uint32_t{0})
        {
            return false;
        }
        ++entry.RefCount;
        outLease = lease;
        return true;
    }

    bool ScriptModuleCache::Release(ScriptModuleLease& lease)
    {
        const ScriptModuleLease released = lease;
        lease.Reset();
        if (GetModule(released) == nullptr)
        {
            return false;
        }
        Entry& entry = m_Entries[released.EntryIndex];
        return --entry.RefCount != 0 || Discard(entry);
    }

    asIScriptModule* ScriptModuleCache::GetModule(const ScriptModuleLease& lease) const
    {
        if (m_bShuttingDown || lease.EntryIndex >= m_Entries.size())
        {
            return nullptr;
        }
        const Entry& entry = m_Entries[lease.EntryIndex];
        return entry.Generation == lease.Generation ? entry.Module : nullptr;
    }

    bool ScriptModuleCache::Discard(Entry& entry) noexcept
    {
        // 破棄中に再び束縛されても、古い参照や名前が新しいモジュールを指さないよう先に切り離す。
        Container::AnsiString name = std::move(entry.ModuleName);
        const uint32_t nextGeneration = entry.Generation + 1;
        entry = {};
        entry.Generation = nextGeneration; // 0 に戻った番号は再利用しない。
        --m_ModuleCount;

        try
        {
            if (m_Engine->DiscardModule(name.c_str()) >= 0)
            {
                return true;
            }
        }
        catch (...)
        {
            NORVES_LOG_ERROR("Scripting", "モジュール「%s」の破棄中に例外が発生しました", name.c_str());
            return false;
        }
        NORVES_LOG_ERROR("Scripting", "モジュール「%s」を破棄できませんでした", name.c_str());
        return false;
    }
} // 名前空間 NorvesLib::Core::Scripting
