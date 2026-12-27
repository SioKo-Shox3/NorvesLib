// 足の接地と地表を受け取る足音システムの公開インターフェースと、移動から接地を求める位相累積器を定義する。
#pragma once

#include "Audio/ISoundSystem.h"
#include "Container/Span.h"
#include "Container/String.h"
#include "Container/StringView.h"
#include "Container/VariableArray.h"
#include "Math/Vector3.h"
#include "Object/EntityHandle.h"

#include <cstdint>

namespace NorvesLib::Modules::Audio
{
    /// 足が地表に接したときの再生位置と移動状態。
    struct FootfallEvent
    {
        Core::EntityHandle Entity; ///< 接地したエンティティのハンドル。
        uint8_t FootIndex = 0;     ///< 接地した足の番号。
        Math::Vector3 Position;    ///< 足音を 3D 再生するワールド座標。
        float Speed = 0.0f;        ///< 移動速度（m/s）。現在は記録用。
        uint8_t GaitId = 0;        ///< locomotion.v1 の歩様番号。gait_names の範囲外なら default を使う。
        float Intensity = 1.0f;    ///< 接地の強さ。再生時に 0 から 1 の範囲に丸める。
    };

    /// 接地位置で足音の選択と混合に使う地表の状態。
    struct SurfaceQueryResult
    {
        Core::Container::String SurfaceName; ///< 地表の名前。空なら default を使う。
        float Wetness = 0.0f;                ///< 地表の濡れ具合（0 から 1）。
        float PuddleDepth = 0.0f;            ///< 水たまりの深さ（m）。
    };

    /// 接地位置に対応する地表の状態を供給する。
    class ISurfaceQuery
    {
    public:
        /// 地表の照会元を破棄する。
        virtual ~ISurfaceQuery() = default;
        /// 指定したワールド座標での地表の状態を返す。
        [[nodiscard]] virtual SurfaceQueryResult Query(const Math::Vector3& position) const = 0;
    };

    /// 地表の名前に足音の定義が無いときに、代わりに試す名前を供給する。
    class IFootstepSurfaceFallback
    {
    public:
        virtual ~IFootstepSurfaceFallback() = default;
        /// surface（小文字）の代わりに試す名前を、試す順に小文字で outNames の末尾へ足す。
        virtual void AppendFallbackNames(Core::Container::StringView surface,
                                         Core::Container::VariableArray<Core::Container::String>& outNames) const = 0;
    };

    /// 足音の定義を受理できなかった理由。
    enum class FootstepRejectReason : uint8_t
    {
        ParseError,        ///< JSON を解析できない。
        UnsupportedVersion, ///< 定義の版に対応していない。
        UnknownKey,        ///< 認識できないキーがある。
        MissingField,      ///< 必須項目が欠けている。
        InvalidValue,      ///< 値の型・範囲・組み合わせが不正。
        InvalidKey,        ///< 足音のキーの形式または歩様名が不正。
        DuplicateKey,      ///< 正規化したキーが重複している。
        MissingSound,      ///< 参照した音が定義されていない。
        SpatialStereoClip, ///< 3D 再生する音にステレオのクリップが含まれる。
        NonMonotonicCurve, ///< 曲線の入力値が狭義単調増加でない。
        NoSoundSystem,     ///< 音の参照を検査するサウンドシステムがない。
    };

    /// 定義の検査で見つかった個々の問題。
    struct FootstepDiagnostic
    {
        FootstepRejectReason Reason = FootstepRejectReason::ParseError; ///< 拒否の理由。
        Core::Container::String Path;   ///< JSON 内の該当箇所。定義全体に関わる場合は空。
        Core::Container::String Detail; ///< 問題の詳しい説明。
    };

    /// 足音の定義を再読込したときの検査結果。
    struct FootstepReloadReport
    {
        bool bAccepted = false; ///< 定義が検査を通り、適用待ちになったか。
        uint32_t EntryCount = 0; ///< 足音の定義に含まれる項目数。
        Core::Container::VariableArray<FootstepDiagnostic> Diagnostics; ///< 検査で見つかった問題の一覧。
    };

    /// 接地の解決・再生と定義の再読込に関する累積診断値。
    struct FootstepRuntimeDiagnostics
    {
        uint64_t SubmittedCount = 0;           ///< 受け取った接地の数。
        uint64_t PlayedCount = 0;              ///< 一つ以上の層を再生できた接地の数。
        uint64_t SilencedCount = 0;            ///< 明示的な無音の項目に一致した接地の数。
        uint64_t UnresolvedCount = 0;          ///< 代替キーをすべて調べても解決できなかった接地の数。
        uint64_t PlayFailedCount = 0;          ///< PlayAtClip が Success 以外を返した層と、鳴らせる候補がなかった層の数。聞こえる距離の外で休眠から始まるために断られた層も含む。
        uint64_t DroppedNoDefinitionCount = 0; ///< 有効な定義がなく破棄した接地の数。
        uint32_t AppliedReloadCount = 0;       ///< 再読込した定義を適用した回数。
        uint32_t RejectedReloadCount = 0;      ///< 定義の再読込を拒否した回数。
        Core::Container::String LastUnresolvedKey; ///< 最後に解決できなかった接地で最初に調べたキー。
        /// 最後の接地で最初に調べたキー（footstep.<歩様>.<地表>）。検索しなかった場合と Release では空。
        Core::Container::String LastRequestedKey;
        /// 最後の接地で選んだ項目のキー。無音の項目も含む。解決できなかった場合と Release では空。
        Core::Container::String LastResolvedKey;
    };

    /// 接地から足音を解決して再生する。すべての操作は GameThread 専用。
    class IFootstepSystem
    {
    public:
        /// 足音システムを破棄する。
        virtual ~IFootstepSystem() = default;
        /// 検査を通った定義は次の Update で適用し、Success を返す。
        /// 不正なら有効な定義と保留中の定義を保ち、outReport に診断を記録して Rejected を返す。
        virtual AudioResult Reload(Core::Container::Span<const uint8_t> jsonBytes, FootstepReloadReport& outReport) = 0;
        /// 地表の照会元を借用する。nullptr の場合は地表を default、濡れと水深を 0 とする。
        virtual void SetSurfaceQuery(ISurfaceQuery* query) = 0;
        /// 地表の代わりの名前を供給するオブジェクトを借用する。nullptr で外す。
        virtual void SetSurfaceFallback(IFootstepSurfaceFallback* fallback) = 0;
        /// 接地を有効な定義でその場で解決して再生する。定義がなければ InvalidState を返す。
        virtual AudioResult SubmitFootfall(const FootfallEvent& event) = 0;
        /// 接地に使える有効な定義があるかを返す。
        [[nodiscard]] virtual bool HasActiveDefinition() const = 0;
        /// 現在の累積診断値を返す。
        [[nodiscard]] virtual FootstepRuntimeDiagnostics GetDiagnostics() const = 0;
    };

    /// 移動距離から接地を求めるための設定。
    struct FootfallPhaseSettings
    {
        float StrideLength = 0.7f; ///< 連続する二つの接地の間の距離（m）。
        float MinSpeed = 0.2f;     ///< 位相を進める最低速度（m/s）。
        uint8_t FootCount = 2;     ///< 順に接地する足の数。0 は 1 として扱う。
    };

    /// 接地の印がない動きに対し、速度と歩幅から位相を進めて接地を生成する。
    class FootfallPhaseAccumulator
    {
    public:
        /// 指定した設定で位相と次の足の番号を 0 に初期化する。
        explicit FootfallPhaseAccumulator(const FootfallPhaseSettings& settings = {});
        /// 接地した足の番号を順に書き、書いた数を返す。出力に収まらない接地も位相と足順に反映する。
        /// 前の接地から進んだ距離を double で持ち越し、累計が歩幅以上になった時点で接地する。
        uint32_t Advance(const Math::Vector3& velocity, float deltaSeconds, Core::Container::Span<uint8_t> outFootIndices);
        /// 位相と次の足の番号を 0 に戻す。
        void Reset();
        /// 次の接地までに進んだ歩幅の割合を 0 以上 1 未満で返す。
        [[nodiscard]] float GetPhase() const;
        /// 次に接地する足の番号を返す。
        [[nodiscard]] uint8_t GetNextFoot() const;
        /// 位相の計算に使う設定を返す。
        [[nodiscard]] const FootfallPhaseSettings& GetSettings() const;

    private:
        FootfallPhaseSettings m_Settings; ///< 足の数を 1 以上に丸めた設定。
        double m_Distance = 0.0;          ///< 前の接地から進んだ距離（m）。0 以上で歩幅未満。
        uint8_t m_NextFoot = 0;           ///< 次の接地で出力する足の番号。
    };
} // namespace NorvesLib::Modules::Audio
