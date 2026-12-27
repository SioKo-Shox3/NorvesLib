// 音の出来事と、読み手ごとのカーソルで参照する固定長の列を定義する。
#pragma once

#include "Container/Span.h"
#include "Math/Vector3.h"
#include "Object/EntityHandle.h"
#include "Scene/AcousticTransmission.h"

#include <cstdint>

namespace NorvesLib::Modules::Audio
{
    /// AI などへ渡す 1 回の音の出来事。
    struct AudioNoiseEvent
    {
        Math::Vector3 Position; ///< 鳴ったワールド座標。2D 再生では再生時のリスナー位置。
        float RadiusMeters = 0.0f; ///< 定義の noise_radius（m）。
        float Loudness = 0.0f; ///< volume_db を線形振幅に換算し、再生音量を掛けた値。ミキサーとユーザーの音量は含まない。
        Core::Scene::ESoundClass Category = Core::Scene::ESoundClass::Ambient; ///< 定義の sound_class。
        uint64_t SourceObjectId = 0; ///< 再生の持ち主のキー（SoundPlayParams::OwnerKey）。0 は持ち主なし。
        uint64_t Frame = 0; ///< 出来事を積んだときの列のフレーム番号。
        /// 発生元の Entity。無効なら発生元なし。AI に音の出来事を渡すときに、発生元のコライダーを引くために使う。
        Core::EntityHandle SourceEntity;
    };

    /// 各読み手が保持する、次の読み位置。
    struct AudioNoiseCursor
    {
        uint64_t NextSequence = 0; ///< 次に読む出来事の通し番号。
    };

    /// 音の出来事を固定長のリングに保持する。GameThread 専用。
    class AudioNoiseQueue
    {
    public:
        static constexpr uint32_t kCapacity = 256;
        static constexpr double kTimeToLiveSeconds = 1.0;

        /// 現在のフレーム番号を付けて積む。位置・半径・振幅が非有限、半径が 0 以下、振幅が負なら false を返す。
        /// 未失効の出来事を上書きしたときだけ破棄数を増やす。
        bool Push(const AudioNoiseEvent& event);
        /// 時刻を進め、フレーム番号を 1 増やす。非有限・負の経過秒数は 0 として扱う。
        void Advance(float deltaSeconds);
        /// これから積まれる出来事を読むカーソルを返す。
        [[nodiscard]] AudioNoiseCursor CreateCursor() const;
        /// 未失効の出来事を古い順に書き、件数を返す。出力に収まらなかった出来事は次回に持ち越す。
        uint32_t Read(AudioNoiseCursor& cursor, Core::Container::Span<AudioNoiseEvent> outEvents) const;
        [[nodiscard]] uint64_t GetDroppedNoiseEventCount() const; ///< 未失効のまま上書きした数を返す。
        [[nodiscard]] uint64_t GetPushedNoiseEventCount() const; ///< 積んだ数の累計を返す。
        [[nodiscard]] uint64_t GetFrame() const; ///< 現在のフレーム番号を返す。
        /// 全出来事を捨てる。通し番号・時刻・フレーム番号・累積件数は保つ。
        void Clear();

    private:
        struct Slot
        {
            AudioNoiseEvent Event;
            double TimeSeconds = 0.0;
            uint64_t Sequence = UINT64_MAX; ///< 空きスロットでは UINT64_MAX。
        };

        Slot m_Slots[kCapacity];
        uint64_t m_NextSequence = 0;
        double m_TimeSeconds = 0.0;
        uint64_t m_Frame = 0;
        uint64_t m_DroppedCount = 0;
    };
} // namespace NorvesLib::Modules::Audio
