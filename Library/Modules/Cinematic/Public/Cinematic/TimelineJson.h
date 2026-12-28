// カットシーンの JSON 形式、読み書きの契約と診断を定める。
#pragma once

/*
 * Assets/Cutscenes/<id>.cutscene.json（形式バージョン 1）
 *
 * UTF-8 でルートはオブジェクト。t・start・end・duration などの tick は整数の数値とし、
 * 数値はすべて有限とする。必須欄は常に書く。任意欄の省略は既定値を意味し、書き出し時は
 * 既定値と等しい任意欄を省く（float の比較は ==）。以下に示す順にオブジェクトの欄を書く。
 * 名前から値への写像（labels、event の args、branch の targets）は名前のバイト順に書き、
 * 配列は与えられた順を保つ。JsonWriter（bPretty=true）の出力の末尾に LF を一つ足す。
 * 数は WriteNumber で double の max_digits10 桁まで書き、float も正確に往復させる。
 * tick と整数には WriteInt64 を使う。読み込み時、未知の欄は SceneSerializer と同じく警告して捨てる。
 * 全ての tick 欄は絶対値 2^53 以下とする。ルートの duration、ラベル、チャンネルのキーの t、
 * start・end、ショットの blendIn の duration、clips の blendIn・blendOut・fadeIn・fadeOut、
 * cues・events・ops・keys の t、字幕の duration に適用する。
 * 範囲外の値は読み込みを拒否し、lint はエラー、WriteTimelineJson は false を返す。
 *
 * ルートの欄は次の順ですべて必須。
 *   1. formatVersion は整数 1。
 *   2. id は文字列。
 *   3. ticksPerSecond は整数 48000。
 *   4. frameRate は 48000 を割り切る正の整数。
 *   5. duration は tick。
 *   6. seed は 0〜4294967295 の整数。
 *   7. requires は models、clips、audio、videos の順に論理 ID の文字列配列を持つ。
 *      models、clips、audio は空でも必須。videos は任意で、省略時は空とし、空なら書き出さない。
 *   8. actors はオブジェクトの配列。各要素の欄は name（必須の文字列）、
 *      source（既定 "host"）、asset（既定 ""）、onEnd（既定 "restore"）。
 *   9. tracks は下記のトラックの配列。
 *  10. labels は { "<ラベル名>": tick }。
 *
 * 以下で「既定」と記す欄は任意。「チャンネル」はキーの配列で、欄自体が任意。空なら欄を省く。
 * キーの欄は t（必須の tick）、v（必須）、interp（既定 "linear"）、ease（既定 "easeInOutCubic"）、
 * tin（既定 [0.6666667, 0.6666667]）、tout（既定 [0.33333334, 0.33333334]）の順。
 * tin と tout は [x, y]。v は float なら数、Vector3 なら [x, y, z]、
 * 四元数なら [x, y, z, w]、bool なら真偽値。
 *
 * 各トラックは kind（必須）、name（必須）に続けて種別固有の欄を次の順に書く。
 * 列挙値の文字列は TimelineJsonNames.h の表に従う。
 *
 * camera の shots は必須の配列。各ショットの欄を以下の順で書く。
 *   start, end       必須の tick。
 *   blendIn          任意のオブジェクト。mode（既定 "cut"）、duration（既定 0）、curve（既定 "easeInOut"）。
 *                    三つとも既定なら blendIn ごと省く。
 *   position         Vector3 チャンネル。
 *   rotation         四元数チャンネル。
 *   lookAt           任意のオブジェクト。actor（必須）、offset（既定 [0,0,0]）。bEnabled が偽なら省く。
 *   focalLengthMm    float チャンネル。
 *   aperture         float チャンネル。
 *   exposureEV100    float チャンネル。
 *   focus            任意のオブジェクト。mode（必須）、actor（既定 ""）、offset（既定 [0,0,0]）、
 *                    point（既定 [0,0,0]）、distance（float チャンネル）。mode が "none" なら全体を省く。
 *   handheld         任意のオブジェクト。seed（既定 0）、pitchAmplitudeDegrees（既定 0）、
 *                    yawAmplitudeDegrees（既定 0）、rollAmplitudeDegrees（既定 0）、
 *                    positionAmplitudeMeters（既定 [0,0,0]）、frequencyHz（既定 0.5）、
 *                    octaves（既定 3）、lacunarity（既定 2）、gain（既定 0.5）。
 *                    bHasHandheld が偽なら省き、真なら全欄が既定でも {} を書く。
 *   letterbox        float チャンネル。
 *   letterboxAspect  既定 2.39。
 *   fade             float チャンネル。
 *   fadeColor        既定 [0,0,0]。
 *
 * transform は actor（必須）、space（既定 "world"）、position と rotation（チャンネル）。
 * visibility は actor（必須）、keys（bool チャンネル）。
 * animation は actor（必須）、clips（必須の配列）。各要素は start（必須）、end（任意）、clip（必須）の順。
 *   end を省くと DeriveTimelineAnimationClipEnd で導く。書き出しでは常に end を書く。
 *   続いて clipStart（既定 0）、clipEnd（既定 0）、rate（既定 1）、blendIn（既定 0）、
 *   blendOut（既定 0）、loop（既定 false）。clipStart と clipEnd の単位は秒。
 * env は sunAltitude、sunAzimuth、fog の各チャンネル。
 * post は exposureCompensation チャンネル、profile（既定 ""）。
 * audio の cues は必須の配列。各要素は t（必須）、clip（必須）、volume（既定 1）、onSkip（既定 "drop"）。
 * subtitle の cues は必須の配列。各要素は t、duration、textId がすべて必須。
 * event の events は必須の配列。各要素は t（必須）、name（必須）、args（既定 {}）、onSkip（必須）。
 *   args は名前から文字列・数・真偽値のいずれかへの写像。
 * control は labels（既定 {}）、ops（必須の配列）の順。labels は { "<ラベル名>": tick } で、
 *   名前のバイト順に書き、空なら省く。名前はルートと全 control トラックの labels を合わせて一意。
 *   branch と jump はどちらに置いたラベルにも飛べる。ops の各要素は t（必須）、op（必須）、key（既定 ""）、targets（既定 {}）、
 *   default（既定 ""）、target（既定 ""）。targets は { "<値>": "<ラベル>" }。
 *   branch は key、targets、default を使い、jump は target を使う。
 * lifecycle の keys は必須の配列。各要素は t、action、actor がすべて必須。
 * videoClip の clips は必須の配列。各要素は start、end、video（すべて必須）、volume（既定 1）、
 *   fadeIn、fadeOut（ともに既定 0）の順。video は動画の論理 ID。音量とフェード時間は 0 以上。
 *   フェードは不透明度に適用し、重なる区間では小さい方の不透明度を使う。
 *   トラックは 1 本までとし、各区間 [start, end) は長さが正で、時刻順に重ならないように置く。
 * 未知の kind は警告し、そのトラックを捨てる。
 *
 * 読み込みを拒否するエラー
 *   formatVersion の欠落・1 以外、ticksPerSecond が 48000 以外、型の違い、非有限の数
 *   （NaN は JSON の文法違反でもある）、非整数の tick、必須欄の欠落（event の onSkip を含む）、
 *   列挙値の綴り違い（未対応の kind は下記の警告）、チャンネルのキー時刻の逆順・重複、負の時刻、
 *   未定義のアクター・ラベルの参照、Bezier の取っ手の x が [0,1] の外、アセットにパスの直書き、
 *   空でない post.profile へのパスの直書き、ラベル名の重複（ルートと control の間を含む）、
 *   tick の範囲外、空の textId。
 * 読み込みを続ける警告
 *   未知の欄（捨てる）、未対応のトラック種別（トラックを無視する）、duration を超える時刻、
 *   長さが 1 から 1e-3 より大きく外れた四元数のキー（値はそのまま保ち、標本を求めるときに正規化して使う）。
 *   ラベルへの到達性は tick 0 からたどる。全 control の op を tick、トラックの並び、op の並びの順で
 *   実行し、duration を超える op は実行しない。飛び先ではラベルの tick 以上の最初の op から再開する。
 *   jump は飛び先だけへ進む。branch は targets の各ラベルと空でない default へ飛びうる。
 *   default が空なら次の op へも進みうる。開始時、飛び先への着地時、空の default で次へ進むときは、
 *   その tick から次に実行する op の tick まで（次の op がなければ duration まで）の両端を含めて再生する。
 *   参照の有無を問わず、こうした区間のどれにも含まれないラベルだけに到達性の警告を出す。
 *
 * 読み込みの診断は入力の行（Line）と、入力での添字を使った JSON パス（Path）を持つ。
 * lint のパスを入力の行に引き当てるとき、名前に '.' か '[' を含む未知の欄は候補から外す。
 * パスの指す欄が欠けていれば、たどれた最も近い祖先の行を使う。
 */

#include "Cinematic/Timeline.h"
#include <cstdio>
#include <utility>

namespace NorvesLib::Modules::Cinematic
{
    enum class TimelineDiagnosticSeverity : uint8_t { Warning, Error };

    struct TimelineDiagnostic
    {
        TimelineDiagnosticSeverity Severity = TimelineDiagnosticSeverity::Error;
        /// JSON パスの添字は入力での位置とし、読み込みで捨てたトラックも数える。
        /// 例は tracks[2].shots[0].position[3].t。ルートでは空文字とする。
        Container::String Path;
        Container::String Message;
        /// 入力の行は 1 から数え、LF・CRLF・単独の CR はどれも改行 1 つと数える。
        /// 必須欄の欠落は親オブジェクトの行、JSON 構文エラーはパーサーが止まった位置の行を指す。
        /// lint の行を引くとき、labels・args・targets の写像ではパスの残り全体を一つの名前として照合する。
        /// ほかのオブジェクトでは最初の '.' か '[' までを欄名として照合する。
        /// メモリ上のタイムラインの lint や、構文エラーの位置が分からない場合は 0。
        uint32_t Line = 0;
    };

    struct TimelineDiagnostics
    {
        Container::VariableArray<TimelineDiagnostic> Entries;

        void Clear() { Entries.clear(); }

        void AddError(Container::String path, Container::String message)
        {
            Entries.push_back({TimelineDiagnosticSeverity::Error, std::move(path), std::move(message)});
        }

        void AddWarning(Container::String path, Container::String message)
        {
            Entries.push_back({TimelineDiagnosticSeverity::Warning, std::move(path), std::move(message)});
        }

        [[nodiscard]] bool HasErrors() const
        {
            for (const auto& entry : Entries)
            {
                if (entry.Severity == TimelineDiagnosticSeverity::Error)
                    return true;
            }
            return false;
        }

        [[nodiscard]] size_t CountErrors() const
        {
            size_t count = 0;
            for (const auto& entry : Entries)
            {
                if (entry.Severity == TimelineDiagnosticSeverity::Error)
                    ++count;
            }
            return count;
        }

        [[nodiscard]] size_t CountWarnings() const
        {
            size_t count = 0;
            for (const auto& entry : Entries)
            {
                if (entry.Severity == TimelineDiagnosticSeverity::Warning)
                    ++count;
            }
            return count;
        }

        /// 例は「エラー: 12 行目: tracks[1].actor: 説明」。行が 0 なら行の部分を、ルートならパスの部分を省く。
        [[nodiscard]] Container::String FormatLine(size_t index) const
        {
            const auto& entry = Entries.at(index);
            Container::String line = entry.Severity == TimelineDiagnosticSeverity::Error ? TEXT("エラー: ") : TEXT("警告: ");
            if (entry.Line != 0)
            {
                char number[11];
                std::snprintf(number, sizeof(number), "%u", static_cast<unsigned>(entry.Line));
                line += number;
                line += TEXT(" 行目: ");
            }
            if (!entry.Path.empty())
            {
                line += entry.Path;
                line += TEXT(": ");
            }
            line += entry.Message;
            return line;
        }
    };

    /// 両方の読み込み関数は outDiagnostics を空にしてから診断を積み、構造に誤りがなければ LintTimeline を呼ぶ。
    /// エラーが一件でもあれば outTimeline を Timeline{} に戻して false、警告だけなら true を返す。
    [[nodiscard]] bool ReadTimelineJson(const Container::String& text, Timeline& outTimeline,
                                        TimelineDiagnostics& outDiagnostics);
    /// 先頭の UTF-8 BOM を飛ばして読み込む。
    [[nodiscard]] bool ReadTimelineJsonUtf8(Container::Span<const uint8_t> bytes, Timeline& outTimeline,
                                            TimelineDiagnostics& outDiagnostics);
    /// 同じ内容から常に同じバイト列を生成する。非有限の数などで JsonWriter が失敗すれば false。
    /// tick の欄が一つでも IsTimelineTickInRange の範囲外なら false を返す。
    [[nodiscard]] bool WriteTimelineJson(const Timeline& timeline, Container::String& outText);
    /// 診断を追記し、この呼び出しでエラーを一件も追加しなければ true。
    [[nodiscard]] bool LintTimeline(const Timeline& timeline, TimelineDiagnostics& inOutDiagnostics);
}
