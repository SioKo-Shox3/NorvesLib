// 名前付きの音イベントを再生するための公開インターフェースと診断の型を定める。
#pragma once

#include "Audio/ISoundSystem.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Math/Vector3.h"
#include "Text/IdentityPool.h"

#include <cstdint>

namespace NorvesLib::Modules::Audio
{
    /// 音イベントの定義を受理できなかった理由。
    enum class AudioEventRejectReason : uint8_t
    {
        ParseError,         ///< JSON を解析できないか、最上位がオブジェクトでない。
        UnsupportedVersion, ///< 定義の版に対応していない。
        UnknownKey,         ///< 認識できないキーがある。
        MissingField,       ///< 必須項目が欠けている。
        InvalidValue,       ///< 値の型または範囲が不正。
        InvalidName,        ///< イベント名の形式が不正。
        DuplicateName,      ///< 同じイベント名が複数ある。
        MissingSound,       ///< 参照した音が定義されていない。
        SpatialStereoClip,  ///< 3D 再生する音にステレオのクリップが含まれる。
        NoSoundSystem,      ///< 音の参照を検査するサウンドシステムがない。
    };

    /// 定義の検査で見つかった問題と、その位置。
    struct AudioEventDiagnostic
    {
        AudioEventRejectReason Reason = AudioEventRejectReason::ParseError;
        Core::Container::String Path;   ///< JSON 内の該当箇所。定義全体の場合は空。
        Core::Container::String Detail; ///< 問題の説明。
    };

    /// 音イベントの定義を再読込した結果。
    struct AudioEventReloadReport
    {
        bool bAccepted = false;  ///< 定義が検査を通ったか。
        uint32_t EventCount = 0; ///< 受理した定義に含まれるイベント数。
        Core::Container::VariableArray<AudioEventDiagnostic> Diagnostics;
    };

    /// イベントの再生と定義の再読込に関する累積診断値。
    struct AudioEventRuntimeDiagnostics
    {
        uint64_t PostedCount = 0;              ///< Post を受けた数。
        uint64_t PlayedCount = 0;              ///< 再生が Success を返した数。
        uint64_t UnknownEventCount = 0;        ///< 未登録の名前で無音にした数。
        uint64_t PlayFailedCount = 0;          ///< 登録済みで再生が Success 以外を返した数。
        uint64_t DroppedNoDefinitionCount = 0; ///< 有効な定義がなく破棄した数。
        uint32_t AppliedReloadCount = 0;       ///< 再読込した定義を適用した回数。
        uint32_t RejectedReloadCount = 0;      ///< 定義の再読込を拒否した回数。
        Core::Container::String LastUnknownEvent; ///< 最後に無音にした未登録のイベント名。
    };

    /// イベント名から音と再生設定を引く。すべての操作は GameThread 専用。
    class IAudioEventBinding
    {
    public:
        virtual ~IAudioEventBinding() = default;

        /// 検査を通った定義は次の Update で適用し、Success を返す。
        /// 不正なら有効な定義と保留中の定義を保ち、outReport に診断を記録して Rejected を返す。
        virtual AudioResult Reload(Core::Container::Span<const uint8_t> jsonBytes, AudioEventReloadReport& outReport) = 0;

        /// 有効な定義がなければ無音とし、DroppedNoDefinitionCount を増やして InvalidState を返す。
        /// 未登録の名前は無音とし、UnknownEventCount を増やして Rejected を返す。警告は名前ごとに初回だけ出し、定義を適用し直しても同じ名前で再び警告しない。
        /// 登録済みなら 3d 指定時は position で 3D 再生し、それ以外は 2D 再生する。再生は一回で、その結果を返す。
        /// duck_tag があれば、そのタグでダッキングを掛ける。ownerKey は再生の持ち主を示し、音の出来事の SourceObjectId にも使う。
        virtual AudioResult Post(Core::Identity eventName, const Math::Vector3& position, uint64_t ownerKey) = 0;

        /// 再生に使える有効な定義があるかを返す。
        [[nodiscard]] virtual bool HasActiveDefinition() const = 0;
        /// 現在の累積診断値を返す。
        [[nodiscard]] virtual AudioEventRuntimeDiagnostics GetDiagnostics() const = 0;
    };
} // namespace NorvesLib::Modules::Audio
