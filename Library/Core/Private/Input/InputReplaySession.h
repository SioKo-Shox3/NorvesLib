// 入力の記録・再生と状態の CSV 出力を同じフレーム番号で管理する。
#pragma once

#include "Input/InputRecorder.h"
#include "Input/InputReplayPlayer.h"
#include "Input/StateTraceWriter.h"

namespace NorvesLib::Core::Engine
{
    class ApplicationProcessor;
}

namespace NorvesLib::Core::Input
{
    // 起動引数の値を保持する。記録する対象の名前は CSV を開くときに分割する。
    struct InputReplayLaunchOptions
    {
        Container::String RecordPath;         // --input-record=<file>
        Container::String ReplayPath;         // --input-replay=<file>
        Container::String StateTracePath;     // --state-trace=<csv>
        Container::String StateTraceEntities; // --state-trace-entities=<名前,...>

        // いずれかの値が指定されていれば true を返す。
        bool HasAny() const;
    };

    // 対応する引数なら true を返す。空の値は警告し、既に読み取った値を残す。
    bool TryParseInputReplayLaunchOption(const Container::String& argument, InputReplayLaunchOptions& options);

    // GameThread 専用。Run ごとに作り、InputSystem を破棄する前に Finish を呼ぶ。
    class InputReplaySession
    {
    public:
        // 開始の合図を待つ状態で作る。
        InputReplaySession();
        // 各記録先のデストラクタでファイルを閉じる。InputSystem には触れない。
        ~InputReplaySession();

        // 乱数と固定刻みを決める前に読み込む。失敗時は outError に理由を返す。
        bool LoadReplay(const Container::String& path, Container::String& outError);
        // 読み込んだ記録のヘッダを返す。読み込めていなければ nullptr を返す。
        const InputReplayHeader* GetReplayHeader() const;

        // 実際に使うシードと刻みが決まった後に、入力と状態の記録先を用意する。
        void Configure(const InputReplayLaunchOptions& options, const Container::VariableArray<Container::String>& arguments,
                       uint64_t masterSeed, bool bFixedStep, int64_t fixedStepNumeratorNanoseconds, int64_t fixedStepDenominator);

        // BeginInputFrame の直後、メッセージ処理の前に呼ぶ。最初に準備が整ったフレームを 0 番とする。
        void OnInputFrameBegun(InputSystem& input, Engine::ApplicationProcessor& processor, bool bStartReady);
        // Tick の固定ステップ処理後に、現在のフレームの状態を記録する。
        void OnSimulationAdvanced(World& world);
        // Run のループを抜けたら観測と再生を解除し、記録を閉じる。再度呼んでも何もしない。
        void Finish(InputSystem& input, Engine::ApplicationProcessor& processor);

        // 入力に使う単調な時刻を返す。経過時間はフレームの先頭では 0、Tick の入力評価時だけ実際の値を渡す。
        int64_t MapInputTimeNanoseconds(int64_t steadyNanoseconds, int64_t pendingFrameDeltaNanoseconds);
        // ライブ入力を遮断して再生している間だけ true を返す。
        bool IsReplayActive() const;

    private:
        enum class EPhase
        {
            Waiting,
            Running,
            Finished
        };

        // 入力のフォーカスをウィンドウに合わせ、経過時間の再生を終えて入力時刻を実測に戻す。
        void EndReplayTiming(Engine::ApplicationProcessor& processor);

        InputReplayPlayer m_Player;
        InputRecorder m_Recorder;
        StateTraceWriter m_Trace;
        EPhase m_Phase = EPhase::Waiting;
        uint32_t m_Frame = 0;
        bool m_bFrameSimulated = false;
        bool m_bFixedStep = false;
        // 再生の開始や停止の通知で例外が出ると、プレイヤーが停止中でも復元が必要になる。
        bool m_bReplayTimingActive = false;
        bool m_bAdjustLiveTime = false;
        int64_t m_LastInputNanoseconds = 0;
        int64_t m_LiveOffsetNanoseconds = 0;
    };
} // namespace NorvesLib::Core::Input
