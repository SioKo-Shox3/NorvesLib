#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Container/StringView.h"
#include "Core/Public/Container/VariableArray.h"
#include "Core/Public/Logging/LogTypes.h"
#include "Core/Public/Thread/Mutex.h"

#include <cstdint>

namespace Game::GameModes
{
    /// 静的モデルの最終処理に成功した行から要求 ID と所要時間を取り出す。
    bool ParseAssetPreviewFinalizeLog(NorvesLib::Core::Container::StringView message, uint32_t& outRequestId,
                                      double& outMilliseconds);

    /// ログの配送スレッドで記録し、ゲームスレッドから要求 ID で参照する。
    class AssetPreviewLoadProfileTap final : public NorvesLib::Core::Logging::ILogSink
    {
    public:
        AssetPreviewLoadProfileTap();
        void OnLog(const NorvesLib::Core::Logging::LogEntry& entry) override;

        /// キャッシュ命中などで記録がなければ出力を変えずに false を返す。
        bool TryGetFinalizeMilliseconds(uint32_t requestId, double& outMilliseconds) const;
        void Clear();

    private:
        struct Record
        {
            uint32_t RequestId;
            double Milliseconds;
        };

        mutable NorvesLib::Thread::Mutex m_Mutex;
        NorvesLib::Core::Container::VariableArray<Record> m_Records;
    };
} // namespace Game::GameModes

#endif
