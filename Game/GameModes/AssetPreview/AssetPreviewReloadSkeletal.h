// 確認ビューアで焼き直した骨格つき資産を試行ごとのマニフェストから読み込む。
#pragma once

#include "Core/Public/Debug/DebugConfig.h"

#if NORVES_BUILD_DEVELOPMENT

#include "Core/Public/Container/PointerTypes.h"
#include "GameModes/AssetPreview/AssetPreviewSkeletal.h"

#include <cstdint>

namespace Game::GameModes
{
    enum class AssetPreviewReloadSkeletalPoll : uint8_t
    {
        Idle,
        Pending,
        Succeeded,
        Failed
    };

    /// GameThread 専用。ビューア専用のランタイムで同時に 1 本だけ読み込む。
    /// ゲームで共有する骨格のセッションとそのスナップショットには触れない。
    class AssetPreviewReloadSkeletal final
    {
    public:
        AssetPreviewReloadSkeletal();
        ~AssetPreviewReloadSkeletal();
        AssetPreviewReloadSkeletal(const AssetPreviewReloadSkeletal&) = delete;
        AssetPreviewReloadSkeletal& operator=(const AssetPreviewReloadSkeletal&) = delete;

        /// 直前の要求が残っている間は開始せず、outReason に reload_busy を返す。
        bool Begin(const NorvesLib::Core::Container::String& attemptDirectory,
                   const NorvesLib::Core::Container::String& manifestPath,
                   const NorvesLib::Core::Container::String& logicalPath,
                   NorvesLib::Core::Container::String& outReason);

        /// 毎フレーム呼び、成功時だけ outResult を更新する。完了を返した次の呼び出しでは Idle に戻る。
        AssetPreviewReloadSkeletalPoll Poll(AssetPreviewSkeletalResult& outResult,
                                           NorvesLib::Core::Container::String& outReason);

        void Cancel();

        /// エンジンの ResourceRegistry と JobSystem が終了する前に呼ぶ。複数回呼んでもよい。
        void Shutdown();

    private:
        NorvesLib::Core::Container::TUniquePtr<NorvesLib::Core::SkeletalAssetRuntime> m_Runtime;
        AssetPreviewSkeletalLoads m_Loads;
    };
} // namespace Game::GameModes

#endif // NORVES_BUILD_DEVELOPMENT
