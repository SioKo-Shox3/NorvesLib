// 同じ論理パスと内容のスクリプトのモジュールを束縛の間で共有する
#pragma once

#include "Scripting/ScriptSourceTracker.h"

class asIScriptEngine;
class asIScriptModule;

namespace NorvesLib::Core::Scripting
{
    /// モジュールへの参照 1 つ分。コピーでは参照数が増えないため、別の束縛には AddRef で渡す。
    struct ScriptModuleLease
    {
        static constexpr uint32_t InvalidEntryIndex = ~uint32_t{0};
        uint32_t EntryIndex = InvalidEntryIndex;
        uint32_t Generation = 0;

        bool IsValid() const { return EntryIndex != InvalidEntryIndex && Generation != 0; }
        void Reset() { *this = {}; }
    };

    /// GameThread 専用。エンジンごとに 1 つ置き、取得先の outLease には空の参照を渡す。
    /// 同じモジュールを使う束縛の間では、スクリプトの大域変数も共有される。
    class ScriptModuleCache final
    {
    public:
        ScriptModuleCache() = default;
        ScriptModuleCache(const ScriptModuleCache&) = delete;
        ScriptModuleCache& operator=(const ScriptModuleCache&) = delete;

        void Initialize(asIScriptEngine& engine);
        /// 借りたエンジンを解放する前に呼ぶ。残っている参照を無効にし、全モジュールを破棄する。
        bool Shutdown();

        /// 公開済みのモジュールのうち、論理パスと内容のハッシュがともに一致するものを取得する。
        bool TryAcquire(Container::StringView logicalPath, ScriptContentHash contentHash, ScriptModuleLease& outLease);
        /// 未公開のモジュールを作る。呼び手がビルドし、失敗時も Release で参照を返す。
        asIScriptModule* Create(Container::StringView logicalPath, ScriptContentHash contentHash, ScriptModuleLease& outLease);
        /// ビルド済みのモジュールを公開する。ビルド中に入れ子の束縛が同じ鍵を先に公開していたら、
        /// 公開済みのモジュールの参照を取得し、元の参照を返して lease を差し替える。
        /// 参照が無効か取得に失敗した場合は false を返し、呼び手が巻き戻しで返せるよう lease を変更しない。
        bool Publish(ScriptModuleLease& lease);
        bool AddRef(const ScriptModuleLease& lease, ScriptModuleLease& outLease);
        /// 参照を無効にし、最後の参照なら公開前でもモジュールを破棄する。
        bool Release(ScriptModuleLease& lease);
        asIScriptModule* GetModule(const ScriptModuleLease& lease) const;

        uint32_t GetModuleCount() const { return m_ModuleCount; }
        uint64_t GetBuildCount() const { return m_BuildCount; }
        uint64_t GetShareHitCount() const { return m_ShareHitCount; }

    private:
        struct Entry
        {
            Container::String LogicalPath;
            ScriptContentHash ContentHash = 0;
            Container::AnsiString ModuleName;
            asIScriptModule* Module = nullptr;
            uint32_t RefCount = 0;
            bool bPublished = false;
            uint32_t Generation = 1;
        };

        ScriptModuleLease FindPublished(Container::StringView logicalPath, ScriptContentHash contentHash) const;
        bool Discard(Entry& entry) noexcept;

        asIScriptEngine* m_Engine = nullptr;
        Container::VariableArray<Entry> m_Entries;
        uint32_t m_ModuleCount = 0;
        uint64_t m_BuildCount = 0;
        uint64_t m_ShareHitCount = 0;
        bool m_bShuttingDown = false;
    };
} // 名前空間 NorvesLib::Core::Scripting
