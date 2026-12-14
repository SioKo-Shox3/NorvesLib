// .nvinput の行と入力データを相互に変換し、記録用ファイルへの追記を扱う。
#include "Input/InputReplayFile.h"
#include "Engine/DeterministicCapture.h"
#include "Input/InputBindingNames.h"
#include "Text/Utf8.h"
#include <charconv>
#include <cstdio>
#include <utility>

namespace NorvesLib::Core::Input
{
    namespace
    {
        using Container::String;
        using Container::StringView;

        template<typename T>
        struct Choice
        {
            const char* Name;
            T Value;
        };

        constexpr Choice<InputAction> Actions[] = {
            {"pressed", InputAction::Pressed},
            {"released", InputAction::Released},
            {"repeat", InputAction::Repeat}
        };
        constexpr Choice<EGamepadSampleMode> Modes[] = {
            {"live", EGamepadSampleMode::Live},
            {"baseline", EGamepadSampleMode::Baseline},
            {"background", EGamepadSampleMode::Background}
        };

        template<typename T, size_t N>
        const char* ChoiceName(T value, const Choice<T> (&choices)[N])
        {
            for (const auto& choice : choices)
            {
                if (value == choice.Value)
                {
                    return choice.Name;
                }
            }
            return "invalid";
        }

        template<typename T, size_t N>
        bool ParseChoice(StringView word, T& value, const Choice<T> (&choices)[N])
        {
            for (const auto& choice : choices)
            {
                if (word.compare(choice.Name) == 0)
                {
                    value = choice.Value;
                    return true;
                }
            }
            return false;
        }

        template<typename T>
        void AppendInteger(String& out, T value)
        {
            char buffer[32];
            const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
            out.append(buffer, result.ptr - buffer);
        }

        void AppendFloat(String& out, float value)
        {
            // %.9g と同じ精度で、ロケールにかかわらず小数点をピリオドにする。
            char buffer[32];
            const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::general, 9);
            out += ' ';
            out.append(buffer, result.ptr - buffer);
        }

        void AppendCode(String& out, EInputBindingSource source, uint16_t code)
        {
            if (const char* name = GetInputCodeName(source, code))
            {
                out += name;
            }
            else
            {
                out += '#';
                AppendInteger(out, code);
            }
        }
    } // namespace

    void AppendInputReplayHeader(Container::String& out, const InputReplayHeader& header)
    {
        out += "NVINPUT ";
        AppendInteger(out, header.Version);
        out += "\nfixed_dt ";
        if (header.bFixedStep)
        {
            AppendInteger(out, header.FixedStepNumeratorNanoseconds);
            out += ' ';
            AppendInteger(out, header.FixedStepDenominator);
        }
        else
        {
            out += "none";
        }
        out += "\nseed ";
        AppendInteger(out, header.MasterSeed);
        out += '\n';
        if (header.bHasBuildId)
        {
            out += "build ";
            AppendInteger(out, header.BuildFileSize);
            out += ' ';
            AppendInteger(out, header.BuildWriteTime);
            out += '\n';
        }
        for (const auto& argument : header.Arguments)
        {
            out += "arg ";
            out += argument;
            out += '\n';
        }
    }

    void AppendInputReplayEvent(Container::String& out, const InputReplayEvent& event)
    {
        AppendInteger(out, event.Frame);
        switch (event.Kind)
        {
        case EInputReplayEventKind::Key:
            out += " key ";
            AppendCode(out, EInputBindingSource::Key, static_cast<uint16_t>(event.Key));
            out += ' ';
            out += ChoiceName(event.Action, Actions);
            break;
        case EInputReplayEventKind::MouseButton:
            out += " mouse_button ";
            AppendCode(out, EInputBindingSource::MouseButton, static_cast<uint16_t>(event.Button));
            out += ' ';
            out += ChoiceName(event.Action, Actions);
            AppendFloat(out, event.X);
            AppendFloat(out, event.Y);
            break;
        case EInputReplayEventKind::MouseMove:
            out += " mouse_move";
            AppendFloat(out, event.X);
            AppendFloat(out, event.Y);
            out += event.bAccumulateDelta ? " 1" : " 0";
            break;
        case EInputReplayEventKind::MouseScroll:
        case EInputReplayEventKind::RawMouseDelta:
            out += event.Kind == EInputReplayEventKind::MouseScroll ? " scroll" : " raw_mouse";
            AppendFloat(out, event.X);
            AppendFloat(out, event.Y);
            break;
        case EInputReplayEventKind::Gamepad:
        {
            const auto& state = event.Gamepad;
            out += " gamepad ";
            AppendInteger(out, event.Slot);
            out += ' ';
            out += ChoiceName(event.GamepadMode, Modes);
            out += state.Connected ? " 1 " : " 0 ";
            char buttons[7];
            std::snprintf(buttons, sizeof(buttons), "0x%04X", static_cast<unsigned>(state.Buttons));
            out += buttons;
            for (float axis : state.Axes)
            {
                AppendFloat(out, axis);
            }
            for (float trigger : state.Triggers)
            {
                AppendFloat(out, trigger);
            }
            out += ' ';
            AppendInteger(out, state.PacketNumber);
            break;
        }
        case EInputReplayEventKind::Char:
            out += " char ";
            AppendInteger(out, event.Codepoint);
            break;
        case EInputReplayEventKind::ReleaseAll:
            out += " release_all";
            break;
        case EInputReplayEventKind::MouseReset:
            out += " mouse_reset";
            break;
        }
        out += '\n';
    }

    void AppendInputReplayFrameDelta(Container::String& out, uint32_t frame, int64_t deltaNanoseconds)
    {
        AppendInteger(out, frame);
        out += " dt ";
        AppendInteger(out, deltaNanoseconds);
        out += '\n';
    }

    void AppendInputReplayEnd(Container::String& out, uint32_t frameCount)
    {
        out += "end ";
        AppendInteger(out, frameCount);
        out += '\n';
    }

    namespace
    {
        StringView TakeWord(StringView& line)
        {
            while (!line.empty() && (line.front() == ' ' || line.front() == '\t'))
            {
                line.remove_prefix(1);
            }
            size_t length = 0;
            while (length < line.size() && line[length] != ' ' && line[length] != '\t')
            {
                ++length;
            }
            const auto word = line.substr(0, length);
            line.remove_prefix(length);
            return word;
        }

        template<typename T>
        bool ParseNumber(StringView word, T& value)
        {
            if (word.empty())
            {
                return false;
            }
            const auto result = std::from_chars(word.begin(), word.end(), value);
            return result.ec == std::errc{} && result.ptr == word.end();
        }

        bool ParseButtons(StringView word, uint16_t& buttons)
        {
            if (word.size() < 3 || word.size() > 6 || word[0] != '0' || word[1] != 'x')
            {
                return false;
            }
            const auto result = std::from_chars(word.begin() + 2, word.end(), buttons, 16);
            return result.ec == std::errc{} && result.ptr == word.end();
        }

        bool ParseFlag(StringView word, bool& bValue)
        {
            if (word.size() != 1 || (word[0] != '0' && word[0] != '1'))
            {
                return false;
            }
            bValue = word[0] == '1';
            return true;
        }

        bool ParseKey(StringView word, KeyCode& key)
        {
            uint16_t code = 0;
            if (!word.empty() && word.front() == '#')
            {
                if (!ParseNumber(word.substr(1), code))
                {
                    return false;
                }
            }
            else if (!TryParseInputCodeName(EInputBindingSource::Key, word.data(), word.size(), code))
            {
                return false;
            }
            key = static_cast<KeyCode>(code);
            return true;
        }

        const char* ParseGamepad(StringView& line, InputReplayEvent& event)
        {
            auto& state = event.Gamepad;
            if (!ParseNumber(TakeWord(line), event.Slot) || event.Slot >= GamepadSlotCount)
            {
                return "gamepad の slot は 0〜3 で指定してください";
            }
            if (!ParseChoice(TakeWord(line), event.GamepadMode, Modes))
            {
                return "gamepad のモードが不正です";
            }
            if (!ParseFlag(TakeWord(line), state.Connected))
            {
                return "gamepad の接続状態は 0 か 1 で指定してください";
            }
            if (!ParseButtons(TakeWord(line), state.Buttons))
            {
                return "gamepad の buttons は 0x に続けて 16 進数で 1〜4 桁指定してください";
            }
            for (float& axis : state.Axes)
            {
                if (!ParseNumber(TakeWord(line), axis))
                {
                    return "gamepad の軸の値が不正です";
                }
            }
            for (float& trigger : state.Triggers)
            {
                if (!ParseNumber(TakeWord(line), trigger))
                {
                    return "gamepad のトリガーの値が不正です";
                }
            }
            if (!ParseNumber(TakeWord(line), state.PacketNumber))
            {
                return "gamepad の packet が不正です";
            }
            return nullptr;
        }

        const char* ParseEvent(StringView kind, StringView& line, InputReplayEvent& event)
        {
            if (kind.compare("key") == 0)
            {
                event.Kind = EInputReplayEventKind::Key;
                if (!ParseKey(TakeWord(line), event.Key) || !ParseChoice(TakeWord(line), event.Action, Actions))
                {
                    return "key のキー名または操作が不正です";
                }
            }
            else if (kind.compare("mouse_button") == 0)
            {
                event.Kind = EInputReplayEventKind::MouseButton;
                const auto name = TakeWord(line);
                uint16_t button = 0;
                if (!TryParseInputCodeName(EInputBindingSource::MouseButton, name.data(), name.size(), button))
                {
                    return "mouse_button のボタン名が不正です";
                }
                event.Button = static_cast<MouseButton>(button);
                if (!ParseChoice(TakeWord(line), event.Action, Actions) || event.Action == InputAction::Repeat)
                {
                    return "mouse_button の操作は pressed か released で指定してください";
                }
                if (!ParseNumber(TakeWord(line), event.X) || !ParseNumber(TakeWord(line), event.Y))
                {
                    return "mouse_button の座標が不正です";
                }
            }
            else if (kind.compare("mouse_move") == 0)
            {
                event.Kind = EInputReplayEventKind::MouseMove;
                if (!ParseNumber(TakeWord(line), event.X) || !ParseNumber(TakeWord(line), event.Y) ||
                    !ParseFlag(TakeWord(line), event.bAccumulateDelta))
                {
                    return "mouse_move の座標または移動量の加算指定が不正です";
                }
            }
            else if (kind.compare("scroll") == 0 || kind.compare("raw_mouse") == 0)
            {
                event.Kind = kind.compare("scroll") == 0 ? EInputReplayEventKind::MouseScroll : EInputReplayEventKind::RawMouseDelta;
                if (!ParseNumber(TakeWord(line), event.X) || !ParseNumber(TakeWord(line), event.Y))
                {
                    return "スクロール量またはマウスの移動量が不正です";
                }
            }
            else if (kind.compare("gamepad") == 0)
            {
                event.Kind = EInputReplayEventKind::Gamepad;
                return ParseGamepad(line, event);
            }
            else if (kind.compare("char") == 0)
            {
                event.Kind = EInputReplayEventKind::Char;
                if (!ParseNumber(TakeWord(line), event.Codepoint) || event.Codepoint > 0x10FFFF)
                {
                    return "char のコードポイントが不正です";
                }
            }
            else if (kind.compare("release_all") == 0)
            {
                event.Kind = EInputReplayEventKind::ReleaseAll;
            }
            else if (kind.compare("mouse_reset") == 0)
            {
                event.Kind = EInputReplayEventKind::MouseReset;
            }
            else
            {
                return "入力の種類が不明です";
            }
            return nullptr;
        }

        struct ReplayParser
        {
            InputReplayData Data;
            bool bHasVersion = false;
            bool bHasFixedDtHeader = false;
            bool bHasSeed = false;
            bool bHasBody = false;
            bool bHasEnd = false;
            uint32_t LastFrame = 0;

            const char* ReadLine(StringView line)
            {
                if (!IsValidUtf8(line.as_span()))
                {
                    return "UTF-8 として読めない文字があります";
                }
                const auto first = TakeWord(line);
                if (first.empty() || first.front() == '#')
                {
                    return nullptr;
                }
                if (bHasEnd)
                {
                    return "end の後に記録があります";
                }
                if (const char* error = ReadFields(first, line))
                {
                    return error;
                }
                return TakeWord(line).empty() ? nullptr : "引数が多すぎます";
            }

            const char* ReadFields(StringView first, StringView& line)
            {
                auto& header = Data.Header;
                if (!bHasVersion)
                {
                    if (first.compare("NVINPUT") != 0)
                    {
                        return "先頭に NVINPUT がありません";
                    }
                    if (!ParseNumber(TakeWord(line), header.Version) || header.Version != kInputReplayFormatVersion)
                    {
                        return "対応していない版です";
                    }
                    bHasVersion = true;
                    return nullptr;
                }
                if (first.compare("NVINPUT") == 0)
                {
                    return "NVINPUT が重複しています";
                }
                if (first.compare("fixed_dt") == 0 || first.compare("seed") == 0 ||
                    first.compare("build") == 0 || first.compare("arg") == 0)
                {
                    if (bHasBody)
                    {
                        return "本体の後にヘッダがあります";
                    }
                    return ReadHeader(first, line);
                }
                if (!bHasFixedDtHeader || !bHasSeed)
                {
                    return !bHasFixedDtHeader ? "fixed_dt がありません" : "seed がありません";
                }
                if (first.compare("end") == 0)
                {
                    if (!ParseNumber(TakeWord(line), Data.FrameCount) || Data.FrameCount > 0x7FFFFFFF)
                    {
                        return "end のフレーム数は 0〜2147483647 で指定してください";
                    }
                    if (bHasBody && LastFrame >= Data.FrameCount)
                    {
                        return "フレーム番号が end のフレーム数以上です";
                    }
                    if (!header.bFixedStep && Data.FrameDeltaNanoseconds.size() != Data.FrameCount)
                    {
                        return "dt がないフレームがあります";
                    }
                    bHasEnd = true;
                    return nullptr;
                }
                return ReadBody(first, line);
            }

            const char* ReadHeader(StringView first, StringView& line)
            {
                auto& header = Data.Header;
                if (first.compare("fixed_dt") == 0)
                {
                    if (bHasFixedDtHeader)
                    {
                        return "fixed_dt が重複しています";
                    }
                    bHasFixedDtHeader = true;
                    const auto numerator = TakeWord(line);
                    header.bFixedStep = numerator.compare("none") != 0;
                    if (!header.bFixedStep)
                    {
                        return nullptr;
                    }
                    if (!ParseNumber(numerator, header.FixedStepNumeratorNanoseconds) ||
                        !ParseNumber(TakeWord(line), header.FixedStepDenominator) ||
                        header.FixedStepNumeratorNanoseconds <= 0 || header.FixedStepDenominator <= 0)
                    {
                        return "fixed_dt の分子と分母は正の整数で指定してください";
                    }
                    Engine::FixedFrameClock probe;
                    if (!probe.SetStep(header.FixedStepNumeratorNanoseconds, header.FixedStepDenominator))
                    {
                        return "fixed_dt の刻みは 1 秒以下、分母は 1000000000 以下にしてください";
                    }
                }
                else if (first.compare("seed") == 0)
                {
                    if (bHasSeed)
                    {
                        return "seed が重複しています";
                    }
                    bHasSeed = true;
                    if (!ParseNumber(TakeWord(line), header.MasterSeed))
                    {
                        return "seed の値が不正です";
                    }
                }
                else if (first.compare("arg") == 0)
                {
                    // 区切り 1 文字以外は前後の空白も含めて引数に残す。
                    if (line.empty() || line.find('\0') != StringView::npos || line.find('\r') != StringView::npos)
                    {
                        return "arg の区切りまたは引数が不正です";
                    }
                    header.Arguments.emplace_back(line.substr(1));
                    line.remove_prefix(line.size());
                }
                else
                {
                    if (header.bHasBuildId)
                    {
                        return "build が重複しています";
                    }
                    header.bHasBuildId = true;
                    if (!ParseNumber(TakeWord(line), header.BuildFileSize) ||
                        !ParseNumber(TakeWord(line), header.BuildWriteTime))
                    {
                        return "build のファイルサイズまたは更新時刻が不正です";
                    }
                }
                return nullptr;
            }

            const char* ReadBody(StringView first, StringView& line)
            {
                InputReplayEvent event;
                if (!ParseNumber(first, event.Frame))
                {
                    return "フレーム番号が不正です";
                }
                if (bHasBody && event.Frame < LastFrame)
                {
                    return "フレーム番号が前の行より小さくなっています";
                }
                LastFrame = event.Frame;
                bHasBody = true;
                const auto kind = TakeWord(line);
                if (kind.compare("dt") == 0)
                {
                    if (Data.Header.bFixedStep)
                    {
                        return "固定の刻みに dt は指定できません";
                    }
                    // フレーム順なので、次の dt の番号は既に読んだ dt の件数に等しい。
                    auto& deltas = Data.FrameDeltaNanoseconds;
                    if (event.Frame != deltas.size())
                    {
                        return event.Frame < deltas.size()
                            ? "同じフレームの dt が重複しています"
                            : "dt がないフレームがあります";
                    }
                    int64_t delta = 0;
                    if (!ParseNumber(TakeWord(line), delta) || delta < 0)
                    {
                        return "dt は 0 以上の整数で指定してください";
                    }
                    deltas.push_back(delta);
                    return nullptr;
                }
                if (const char* error = ParseEvent(kind, line, event))
                {
                    return error;
                }
                Data.Events.push_back(event);
                return nullptr;
            }
        };

        bool LineError(String& outError, size_t lineNumber, const char* reason)
        {
            outError.clear();
            AppendInteger(outError, lineNumber);
            outError += " 行目: ";
            outError += reason;
            return false;
        }
    } // namespace

    bool ParseInputReplay(Container::StringView text, InputReplayData& outData, Container::String& outError)
    {
        if (text.size() >= 3 && text.substr(0, 3).compare("\xEF\xBB\xBF") == 0)
        {
            text.remove_prefix(3);
        }

        ReplayParser parser;
        size_t lineNumber = 1;
        while (!text.empty())
        {
            const size_t newline = text.find('\n');
            auto line = text.substr(0, newline);
            if (newline != StringView::npos && !line.empty() && line.back() == '\r')
            {
                line.remove_suffix(1);
            }
            if (const char* error = parser.ReadLine(line))
            {
                return LineError(outError, lineNumber, error);
            }
            if (newline == StringView::npos)
            {
                break;
            }
            text.remove_prefix(newline + 1);
            ++lineNumber;
        }
        if (!parser.bHasEnd)
        {
            return LineError(outError, lineNumber, "end がありません。ファイルが途中で切れています");
        }
        outData = std::move(parser.Data);
        outError.clear();
        return true;
    }

    bool LoadInputReplayFile(const Container::String& path, InputReplayData& outData, Container::String& outError)
    {
        Container::VariableArray<uint8_t> bytes;
        const auto result = Platform::ReadFileBytes(path, bytes);
        if (!result.bSuccess)
        {
            outError = result.Message;
            return false;
        }
        return ParseInputReplay({reinterpret_cast<const char*>(bytes.data()), bytes.size()}, outData, outError);
    }

    TextFileWriter::~TextFileWriter()
    {
        Close();
    }

    bool TextFileWriter::Create(const Container::String& path, Container::String& outError)
    {
        Close();
        Container::WideString native;
        if (Platform::ToNativePath(path, native) != 0)
        {
            outError = "書き込み先のパスが無効です";
            return false;
        }
        const auto parent = Platform::GetParentPath(path);
        if (!parent.empty())
        {
            const auto result = Platform::CreateDirectories(parent);
            if (!result.bSuccess)
            {
                outError = result.Message;
                return false;
            }
        }

        auto& ops = Platform::GetDefaultFileOperations();
        const uint32_t error = ops.Delete(native);
        if (error != 0 && error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND)
        {
            outError = "既存のファイルを削除できません。エラー番号 ";
            AppendInteger(outError, error);
            return false;
        }
        Platform::IFileOperations::Handle handle = nullptr;
        const uint32_t createError = ops.CreateNew(native, handle);
        if (createError != 0)
        {
            outError = "ファイルを作成できません。エラー番号 ";
            AppendInteger(outError, createError);
            return false;
        }
        m_Handle = handle;
        outError.clear();
        return true;
    }

    bool TextFileWriter::IsOpen() const
    {
        return m_Handle != nullptr;
    }

    bool TextFileWriter::Write(Container::StringView text)
    {
        return IsOpen() && Platform::GetDefaultFileOperations().Write(m_Handle,
            {reinterpret_cast<const uint8_t*>(text.data()), text.size()}) == 0;
    }

    void TextFileWriter::Close()
    {
        if (IsOpen())
        {
            auto& ops = Platform::GetDefaultFileOperations();
            ops.Flush(m_Handle);
            ops.Close(m_Handle);
            m_Handle = nullptr;
        }
    }
} // namespace NorvesLib::Core::Input
