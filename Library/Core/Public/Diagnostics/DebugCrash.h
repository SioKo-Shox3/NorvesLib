// 開発ビルドでクラッシュ報告を確認するための起動引数と発火のタイミングを扱う。
#pragma once

#if NORVES_BUILD_DEVELOPMENT

#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Diagnostics/CrashBreadcrumbs.h"

#include <cstdint>

namespace NorvesLib::RHI
{
    class ICommandList;
}

namespace NorvesLib::Core::Rendering
{
    class IViewPass;
    struct ViewRenderContext;
}

namespace NorvesLib::Core::Diagnostics
{
    /** @brief 起動時に指定できる異常終了の種別。None は未設定を表す。 */
    enum class DebugCrashKind : uint8_t
    {
        None,
        AvGame,
        AvRender,
        AvWorker,
        ThrowWorker,
        Abort,
        StackOverflow,
        FatalRender,
        StartupFail,
        GpuFault
    };

    /** @brief フレームごとに描画側へ渡す GPU 故障の指示。パス名が空なら故障を起こさない。 */
    struct DebugGpuFaultRequest
    {
        uint64_t Frame = 0;
        char PassName[CrashPassNameBytes]{};
    };

    /** @brief 種別に対応する起動引数の名前を返す。None の場合は none を返す。 */
    const char* ToString(DebugCrashKind kind) noexcept;

    /**
     * @brief 起動時に --debug-crash=<kind>[@frame=N] を読み、前の設定を置き換える。N の既定値は 1。
     * gpu-fault のときだけ @pass=<パス名> が必須で、@frame の前後どちらにも書ける。
     * 有効な指定は DEBUG_CRASH_ARMED として記録し、不正な指定は DEBUG_CRASH_INVALID で警告して無効にする。
     */
    void ConfigureDebugCrash(const Container::VariableArray<Container::String>& arguments);

    /** @brief 設定した種別を返す。未設定なら None を返す。 */
    DebugCrashKind GetDebugCrashKind() noexcept;

    /** @brief startup-fail を指定した場合は DEBUG_CRASH_FIRE を記録し、呼び出し側が起動失敗として扱えるよう true を返す。 */
    bool ShouldFailStartupForDebugCrash() noexcept;

    /**
     * @brief ゲームスレッドで毎フレーム呼ぶ。完了したフレーム数が N 以上になった最初の呼び出しで一度だけ処理する。
     * av-game、abort、stack-overflow はその場で発火する。av-worker と throw-worker はタスクを投入して待たずに戻る。
     * av-render と fatal-render はオーバーレイパスでの発火を許可する。
     * gpu-fault はこの呼び出し以降に作る描画パケットに故障の指示を載せる。
     */
    void TickDebugCrash(uint64_t frameCount);

    /**
     * @brief 描画側での発火を許可してから実際に発火するまで、毎フレームのオーバーレイ一覧に加えるパスを返す。
     * パスは本モジュールが所有する。対象は av-render と fatal-render だけで、それ以外は nullptr を返す。
     */
    Rendering::IViewPass* GetDebugCrashOverlayPass() noexcept;

    /** @brief ゲームスレッドで毎フレーム呼ぶ。gpu-fault の許可後は毎回同じ指示を返し、それ以外は空の指示を返す。 */
    DebugGpuFaultRequest GetDebugGpuFaultRequest() noexcept;

    /**
     * @brief 描画パケットで指定した名前と最初に一致したパスの直後に、GPU の故障を起こす計算を記録する。
     * 準備に失敗しても、後続のパスやフレームでは再試行しない。
     */
    void RecordDebugGpuFault(Rendering::ViewRenderContext& context, RHI::ICommandList& commandList,
                             const char* passName, uint32_t graphOrdinal, uint32_t executionOrder) noexcept;
} // namespace NorvesLib::Core::Diagnostics

#endif
