/// ファストトラベルの状態機械が GameThread からワールドを操作するためのインターフェース。
/// ゲーム側のホストが実装し、描画・ストリーミング・物理・保存への要求を引き受ける。
#pragma once

#include "Core/Public/Container/String.h"
#include "Engine/SimulationPauseState.h"
#include "Math/Vector3.h"
#include <cstdint>

namespace Game::FastTravel
{
    namespace Container = NorvesLib::Core::Container;

    /// スナップロードが取り消された場合も Failed として扱う。
    enum class EFastTravelSnapStatus : uint8_t { Pending, Ready, Failed };

    class IFastTravelHost
    {
    public:
        /// ホストを破棄する。
        virtual ~IFastTravelHost() = default;

        /// 暗転の不透明度（0 で透明、1 で真っ黒）をそのまま次の描画に使う。
        virtual void SetFadeAlpha(float alpha) = 0;

        /// 指定した理由の一時停止要求を 1 件積む。同じ理由の要求も個別に数える。
        virtual void PushPause(NorvesLib::Core::Engine::EPauseReason reason) = 0;
        /// 指定した理由の一時停止要求を 1 件外す。積んだ回数だけ呼ぶ。
        virtual void PopPause(NorvesLib::Core::Engine::EPauseReason reason) = 0;

        /// 目的地周辺を読み込む。半径はホストがストリーミングの常駐範囲に合わせて決める。
        /// 受理できなければ false を返す。全域が常駐するワールドでは受理して即座に Ready としてよい。
        virtual bool RequestSnapLoad(const NorvesLib::Math::Vector3& position) = 0;
        /// 最後に受理したスナップロードの状態を返す。要求がなければ Pending を返す。
        virtual EFastTravelSnapStatus GetSnapLoadStatus() const = 0;
        /// タイムアウトや中断時に未完了の要求を取り消す。要求がなければ何もしない。
        virtual void CancelSnapLoad() = 0;

        /// プレイヤーを指定位置と向き（度）へ移すよう要求する。次の物理ステップで適用してよい。
        /// 要求を受理できなければ false を返す。
        virtual bool RequestTeleport(const NorvesLib::Math::Vector3& position, float yawDegrees) = 0;
        /// 最後に受理したテレポートで位置と向きが反映され、補間の履歴が切れたら true を返す。
        /// 対象を追うカメラがあれば、その姿勢が決まるまで待つ。
        virtual bool IsTeleportApplied() const = 0;
        /// 最後に受理したテレポートの結果を確定する。適用済みなら true を返す。
        /// 未適用なら保留中の要求を取り消し、以後の物理ステップで適用されないようにしてから false を返す。
        /// false でも位置だけは移っていることがある。要求を受理していなければ false を返す。
        virtual bool ResolveTeleport() = 0;

        /// 描画側が描き終えたフレームの累計を返す。この値は単調に増える。
        virtual uint64_t GetRenderedFrameCount() const = 0;
        /// 非同期で読み込み中の資産が残っていれば true を返す。
        virtual bool HasPendingAsyncAssets() const = 0;

        /// 暗転中にだけ呼び、ゲーム内の時刻と天候を minutes 分進める。
        virtual void AdvanceTime(double minutes) = 0;
        /// オートセーブを要求する。reason には記録用の英語キー（例 "fast_travel"）を渡す。
        virtual void RequestAutosave(const Container::String& reason) = 0;
    };
} // namespace Game::FastTravel
