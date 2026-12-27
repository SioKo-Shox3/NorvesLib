// スクリプトのイベントの購読と遅延の配送を、Core とモジュールの束縛でつなぐ口を定義する。
#pragma once

#include "Math/Vector3.h"
#include "Text/IdentityPool.h"

#include <cstdint>

class asIScriptFunction;

namespace NorvesLib::Core
{
    class Entity;

    /// スクリプトへ届けるイベントの種類（スクリプトの enum EventKind と同じ値）。
    enum class EScriptEventKind : uint8_t
    {
        AnimationEvent,
        SocketAttached,
        SocketDetached,
        Hit,
        OverlapBegin,
        OverlapEnd
    };

    /// 積むときに渡すイベントの中身。Self・Other は積んだ時点で EntityRef の値に写し、Name は文字列に写して持つ。
    struct ScriptEventPayload
    {
        EScriptEventKind Kind = EScriptEventKind::AnimationEvent;
        Entity* Self = nullptr;
        Entity* Other = nullptr;
        Math::Vector3 Point = Math::Vector3::Zero;
        Math::Vector3 Normal = Math::Vector3::Zero;
        float Value = 0.0f;
        int32_t IntValue = 0;
        Identity Name;
    };

    /// 購読の源。購読が外れると GameThread で OnScriptSubscriptionReleased が 1 回だけ呼ばれる。
    class IScriptEventSource
    {
    public:
        virtual ~IScriptEventSource() = default;
        /// ネイティブの通知口から外して源の資源を離す。この呼び出しの後、sink へ積まない（自分を delete してよい）。
        virtual void OnScriptSubscriptionReleased(uint64_t subscriptionId) = 0;
        /// 配送の前に GameThread で呼ばれる。状態を見比べて積む源（ソケット）が使う。既定は何もしない。
        virtual void PollScriptEvents(uint64_t /*subscriptionId*/) {}
    };

    /// ScriptRuntime が持つ購読の表と遅延のキュー。GameThread 専用。
    class IScriptEventSink
    {
    public:
        /// 実行中のスクリプトの受け口を返す。スクリプトの呼び出しの外・Runtime の後始末の間は nullptr。
        static IScriptEventSink* FromActiveScript();
        /// 実行中の束縛に購読を足し、0 でない ID を返す。callback の参照は成功時に sink が 1 つ AddRef して持つ（呼び手が受けた参照は呼び手が離す）。
        /// source は借用で、OnScriptSubscriptionReleased まで呼び手が生存させる。実行中の束縛が無い・終了中・引数が null なら 0。
        virtual uint64_t AddSubscription(asIScriptFunction* callback, IScriptEventSource* source) = 0;
        /// 購読を外して源の OnScriptSubscriptionReleased を呼ぶ。未知・外れた ID は false。
        virtual bool RemoveSubscription(uint64_t subscriptionId) = 0;
        /// 購読へイベントを積む。その場ではスクリプトを呼ばない。外れた購読・キューの満杯は false。
        virtual bool EnqueueEvent(uint64_t subscriptionId, const ScriptEventPayload& payload) = 0;
        /// スクリプトの EntityRef の値（束縛の関数が受けた引数のアドレス）から Entity を解決する。無効なら nullptr。
        virtual Entity* ResolveEntityRef(const void* scriptEntityRef) const = 0;

    protected:
        ~IScriptEventSink() = default;
    };
} // namespace NorvesLib::Core
