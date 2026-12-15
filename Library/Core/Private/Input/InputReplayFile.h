// 入力の記録と再生で共有する .nvinput の行を読み書きする。
// 入力や状態の記録を少しずつファイルに書くための TextFileWriter も定義する。
#pragma once

#include "Container/String.h"
#include "Container/VariableArray.h"
#include "Input/GamepadTypes.h"
#include "Input/InputTypes.h"
#include "Platform/PlatformFile.h"

namespace NorvesLib::Core::Input
{
    // .nvinput 版 1 は UTF-8 で 1 行 1 件。LF で書き、読み込み時は CRLF と先頭の BOM も許す。
    // 空行と # で始まる行は無視する。語は空白かタブで区切る。数値は buttons 以外は 10 進。
    //
    // NVINPUT 1                                       最初の有効行
    // fixed_dt <分子ナノ秒> <分母> または fixed_dt none   必須。固定のときはどちらも正の整数
    // seed <uint64>                                   必須
    // build <実行ファイルのバイト数> <更新時刻 FILETIME>  任意
    // arg <起動引数>                                   任意。区切り 1 文字の後から行末までを保存
    //
    // ヘッダで繰り返せるのは arg のみ。本体はフレーム番号の小さい順で、同じ番号の行は記録順に扱う。
    // <frame> key <キー名または #番号> <pressed|released|repeat>
    // <frame> mouse_button <left|right|middle|x1|x2> <pressed|released> <x> <y>
    // <frame> mouse_move <x> <y> <移動量を加算するなら 1、それ以外は 0>
    // <frame> scroll <縦> <横>
    // <frame> raw_mouse <x> <y>
    // <frame> gamepad <slot> <live|baseline|background> <接続 0|1> <buttons> <left_x> <left_y> <right_x> <right_y> <left_trigger> <right_trigger> <packet>
    // <frame> char <コードポイント>
    // <frame> release_all
    // <frame> mouse_reset
    // <frame> dt <ナノ秒>                              fixed_dt none のときだけ各フレームに 1 行
    // end <フレーム数>                                 最後の有効行。フレーム番号は 0 からフレーム数未満
    //
    // slot は 0〜3、buttons は 0x に続く 16 進 4 桁（読み込みは 1〜4 桁）、packet は uint32。
    // 浮動小数は有効数字 9 桁で書く。入力の検証前の値を残すため nan、inf、-inf も扱う。
    inline constexpr uint32_t kInputReplayFormatVersion = 1;

    enum class EInputReplayEventKind : uint8_t
    {
        Key, MouseButton, MouseMove, MouseScroll, RawMouseDelta, Gamepad, Char, ReleaseAll, MouseReset
    };

    struct InputReplayEvent
    {
        uint32_t Frame = 0;
        EInputReplayEventKind Kind = EInputReplayEventKind::Key;
        KeyCode Key = KeyCode::None;
        MouseButton Button = MouseButton::Left;
        InputAction Action = InputAction::Pressed;
        float X = 0.0f; // マウスの x、スクロールの縦成分
        float Y = 0.0f; // マウスの y、スクロールの横成分
        bool bAccumulateDelta = true;
        uint8_t Slot = 0;
        EGamepadSampleMode GamepadMode = EGamepadSampleMode::Live;
        GamepadState Gamepad{};
        uint32_t Codepoint = 0;
    };

    struct InputReplayHeader
    {
        uint32_t Version = kInputReplayFormatVersion;
        bool bFixedStep = false;
        int64_t FixedStepNumeratorNanoseconds = 0;
        int64_t FixedStepDenominator = 1;
        uint64_t MasterSeed = 0;
        bool bHasBuildId = false;
        uint64_t BuildFileSize = 0;
        uint64_t BuildWriteTime = 0;
        Container::VariableArray<Container::String> Arguments; // 改行を含まない起動引数
    };

    struct InputReplayData
    {
        InputReplayHeader Header;
        uint32_t FrameCount = 0;
        Container::VariableArray<InputReplayEvent> Events;       // ファイルの順
        Container::VariableArray<int64_t> FrameDeltaNanoseconds; // 可変のときだけフレーム順に FrameCount 個
    };

    void AppendInputReplayHeader(Container::String& out, const InputReplayHeader& header);
    void AppendInputReplayEvent(Container::String& out, const InputReplayEvent& event);
    void AppendInputReplayFrameDelta(Container::String& out, uint32_t frame, int64_t deltaNanoseconds);
    void AppendInputReplayEnd(Container::String& out, uint32_t frameCount);

    // 読み込みに失敗したら outData は変更せず、outError に理由を返す。
    bool ParseInputReplay(Container::StringView text, InputReplayData& outData, Container::String& outError);
    bool LoadInputReplayFile(const Container::String& path, InputReplayData& outData, Container::String& outError);

    // GameThread 専用。Create でファイルを作り直し、Write のたびに末尾へ追記する。
    class TextFileWriter
    {
    public:
        TextFileWriter() = default;
        ~TextFileWriter();
        TextFileWriter(const TextFileWriter&) = delete;
        TextFileWriter& operator=(const TextFileWriter&) = delete;

        bool Create(const Container::String& path, Container::String& outError);
        bool IsOpen() const;
        bool Write(Container::StringView text);
        void Close();

    private:
        Platform::IFileOperations::Handle m_Handle = nullptr;
    };
} // namespace NorvesLib::Core::Input
