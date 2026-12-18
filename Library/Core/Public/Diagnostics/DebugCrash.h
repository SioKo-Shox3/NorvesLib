// 開発ビルドでクラッシュ報告を確認するための起動引数と発火のタイミングを扱う。
#pragma once

#if NORVES_BUILD_DEVELOPMENT

#include "Container/String.h"
#include "Container/VariableArray.h"

#include <cstdint>

namespace NorvesLib::Core::Rendering
{
    class IViewPass;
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
        StartupFail
    };

    /** @brief 種別に対応する起動引数の名前を返す。None の場合は none を返す。 */
    const char* ToString(DebugCrashKind kind) noexcept;

    /**
     * @brief 起動時に --debug-crash=<kind>[@frame=N] を読み、前の設定を置き換える。N の既定値は 1。
     * 有効な指定は DEBUG_CRASH_ARMED として記録する。種別が不明な場合や N が正の整数でない場合は
     * DEBUG_CRASH_INVALID の警告を出し、発火を無効にする。
     */
    void ConfigureDebugCrash(const Container::VariableArray<Container::String>& arguments);

    /** @brief 設定した種別を返す。未設定なら None を返す。 */
    DebugCrashKind GetDebugCrashKind() noexcept;

    /** @brief startup-fail を指定した場合は DEBUG_CRASH_FIRE を記録し、呼び出し側が起動失敗として扱えるよう true を返す。 */
    bool ShouldFailStartupForDebugCrash() noexcept;

    /**
     * @brief ゲームスレッドで毎フレーム呼ぶ。完了したフレーム数が N 以上になった最初の呼び出しで一度だけ処理する。
     * av-game、abort、stack-overflow はその場で発火する。av-worker と throw-worker はタスクを投入して待たずに戻る。
     * av-render と fatal-render は描画パスでの発火を許可する。
     */
    void TickDebugCrash(uint64_t frameCount);

    /**
     * @brief 描画側での発火を許可してから実際に発火するまで、毎フレームのオーバーレイ一覧に加えるパスを返す。
     * パスは本モジュールが所有する。それ以外の期間と描画側以外の種別では nullptr を返す。
     */
    Rendering::IViewPass* GetDebugCrashOverlayPass() noexcept;
} // namespace NorvesLib::Core::Diagnostics

#endif
