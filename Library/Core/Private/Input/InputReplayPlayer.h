// .nvinput を読み込み、記録したフレームに合わせて InputSystem に入力を注入する。
#pragma once

#include "Input/InputReplayFile.h"

namespace NorvesLib::Core::Input
{
    class InputSystem;

    // GameThread 専用。再生中は同じ InputSystem を使い、破棄前に再生を止める。
    class InputReplayPlayer
    {
    public:
        // 停止中に記録を読み込む。失敗時は outError に理由を返す。
        bool Load(const Container::String& path, Container::String& outError);
        // 読み込み済みの記録は停止後も再生できる。
        bool IsLoaded() const { return m_bLoaded; }
        // 再生の開始条件やフレームの経過時間を呼び出し側で参照する。
        const InputReplayData& GetData() const { return m_Data; }
        // ライブ入力を遮断して再生している間だけ true を返す。
        bool IsActive() const { return m_bActive; }
        // 先頭から再生済みのフレーム数を返す。停止後も次の読み込みか再生開始まで保持する。
        uint32_t GetPlayedFrames() const { return m_PlayedFrames; }

        // ライブ入力を遮断して先頭から再生する。先頭が 0 release_all の場合だけ、
        // 入力状態のリセットはフレーム 0 の注入時に行う。
        void Start(InputSystem& input);
        // 入力の配送中には呼ばない。frame までの未注入の行を順に処理する。
        // ライブの Esc 押下か記録の末尾で再生を止め、停止中は false を返す。
        bool InjectFrame(InputSystem& input, uint32_t frame);
        // 入力状態をリセットし、ライブ入力を戻す。停止中は何もしない。
        void Stop(InputSystem& input, const char* reason);

    private:
        InputReplayData m_Data;
        size_t m_NextEvent = 0;
        uint32_t m_PlayedFrames = 0;
        bool m_bLoaded = false;
        bool m_bActive = false;
    };
} // namespace NorvesLib::Core::Input
