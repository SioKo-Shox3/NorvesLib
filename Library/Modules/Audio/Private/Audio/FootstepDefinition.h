// 足音の定義と、再読込時に音の参照を検査するための型を定める。
#pragma once

#include "Audio/FootstepSystem.h"
#include "Container/UnorderedMap.h"

namespace NorvesLib::Modules::Audio::Private
{
    /// 足音が参照する音の登録状態とクリップの形式。
    struct FootstepSoundInfo
    {
        bool bExists = false;        ///< 音が定義されている。
        bool bHasStereoClip = false; ///< 音にステレオのクリップが含まれる。
    };

    /// 足音の定義が参照する SoundId の有無とステレオのクリップの有無を引く口。
    class IFootstepSoundLookup
    {
    public:
        /// 音の照会元を破棄する。
        virtual ~IFootstepSoundLookup() = default;
        /// 指定した音の登録状態と形式を返す。
        [[nodiscard]] virtual FootstepSoundInfo FindSound(SoundId id) const = 0;
    };

    /// 接地の強さに対応する曲線上の一点。
    struct FootstepCurvePoint
    {
        float X = 0.0f; ///< 接地の強さ。
        float Y = 0.0f; ///< 音量またはピッチ。
    };

    /// X が狭義単調増加する区分線形の曲線。
    struct FootstepCurve
    {
        Core::Container::VariableArray<FootstepCurvePoint> Points; ///< X の昇順に並ぶ制御点。
        /// 点の間は線形補間し、範囲外は近い端の値を返す。
        [[nodiscard]] float Evaluate(float x) const;
    };

    /// 歩様と地表の組に対応する足音の項目。
    struct FootstepEntry
    {
        Core::Container::String Key;                 ///< ASCII 小文字にそろえた項目のキー。
        bool bSilent = false;                        ///< 接地を明示的に無音とする。
        Core::Container::VariableArray<SoundId> Dry; ///< 乾いた層の候補。
        Core::Container::VariableArray<SoundId> Wet; ///< 濡れた層の候補。
    };

    /// 再読込の検査に通った後は読み取り専用で使う足音の定義。
    struct FootstepDefinition
    {
        Core::Container::VariableArray<Core::Container::String> GaitNames; ///< 歩様番号順の小文字の名前。
        bool bNoRepeat = true;        ///< 層ごとに候補を一巡させる。
        float WetBegin = 0.0f;        ///< 濡れた層を混ぜ始める濡れ具合。
        float WetEnd = 1.0f;          ///< 濡れた層だけになる濡れ具合。
        bool bHasPuddle = false;      ///< 水しぶきの層が定義されている。
        float PuddleBeginDepth = 0.0f; ///< 水しぶきを混ぜ始める水深。
        float PuddleFullDepth = 0.0f;  ///< 水しぶきの利得が最大になる水深。
        Core::Container::VariableArray<SoundId> Splash; ///< 水しぶきの候補。
        FootstepCurve IntensityVolume{{{0.0f, 1.0f}, {1.0f, 1.0f}}}; ///< 強さに対する音量。
        FootstepCurve IntensityPitch{{{0.0f, 0.0f}, {1.0f, 0.0f}}};  ///< 強さに対するピッチ（半音）。
        Core::Container::VariableArray<FootstepEntry> Entries; ///< 歩様と地表ごとの項目。
        Core::Container::UnorderedMap<uint64_t, uint32_t> EntryIndexByHash; ///< 小文字のキーの IdentityHash から項目の添字を引く表。
    };

    /// 小文字の footstep.<gait>.<surface> をスタックの 64 バイトに組み、IdentityPool に登録せずハッシュを返す。収まらなければ false。
    [[nodiscard]] bool ComputeFootstepKeyHash(Core::Container::StringView gait, Core::Container::StringView surface, uint64_t& outHash);

    /// 検査に通れば定義を置き換える。誤りはすべて報告に集め、以前の定義を保って false を返す。
    [[nodiscard]] bool ParseFootstepDefinition(Core::Container::Span<const uint8_t> jsonBytes,
                                               const IFootstepSoundLookup& lookup, FootstepDefinition& outDefinition,
                                               FootstepReloadReport& outReport);
} // namespace NorvesLib::Modules::Audio::Private
