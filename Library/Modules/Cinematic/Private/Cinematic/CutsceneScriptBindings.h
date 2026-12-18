// カットシーンのスクリプト登録と、モジュールが所有する呼び出し先を定義する。
#pragma once

#include "Cinematic/CutscenePlaybackRegistry.h"
#include "Container/VariableArray.h"
#include "GameMode/GameModeId.h"

namespace NorvesLib::Core
{
    class IScriptBindingRegistry;
} // namespace NorvesLib::Core

namespace NorvesLib::Core::Engine
{
    class Engine;
} // namespace NorvesLib::Core::Engine

namespace NorvesLib::Core::GameMode
{
    class GameModeRegistry;
} // namespace NorvesLib::Core::GameMode

namespace NorvesLib::Modules::Cinematic
{
    struct CutsceneScriptBindingState
    {
        struct PushModeRegistration
        {
            Core::GameMode::GameModeRegistry* Registry = nullptr;
            Core::GameMode::GameModeId ModeId;
            Core::GameMode::GameModeId PushModeId;
            uint64_t Token = 0;
        };

        struct PendingScriptPush
        {
            CutscenePlaybackHandle Handle;
            uint64_t Token = 0;
        };

        CutscenePlaybackRegistry* Registry = nullptr;
        Core::Engine::Engine* Engine = nullptr;
        Core::Container::VariableArray<PushModeRegistration> PushModeRegistrations;
        uint64_t NextPushToken = 1;
        // 同じ枠を再利用したら、新しい世代の要求で記録を置き換える。
        Core::Container::VariableArray<PendingScriptPush> PendingPushes;
    };

    /// 転送用の登録が上書きされたか消えた場合は、該当する開始待ちの要求を閉じて登録し直す。
    void RefreshScriptPushModes(CutsceneScriptBindingState& state, Core::GameMode::GameModeRegistry& registry);

    /// AngelScript に CutsceneHandle と PlayCutscene を登録する。
    /// 再生要求はモードの Enter で再生中になる。
    /// プレイヤーが再生を終えた時点で、モードの Pop を待たずに終了と答える。
    /// Enter に失敗したときや、モードの Leave 時と破棄時にも終了を記録する。
    /// 登録簿と元のモード ID の組ごとに、転送用のモード ID と登録番号を記録する。
    /// 転送用の ID は元の ID に .ScriptCutscenePush を付け、使用中なら .1、.2 の順に空き名を探す。
    /// Push の前と Tick で生成関数の型、持ち主、登録番号、登録簿、元の ID を照合する。
    /// 転送用の生成関数を複製すると登録番号が無効になるため、複製を登録し直した場合も上書きとして扱う。
    /// 上書きを見つけたら、その ID に積んだ開始待ちの要求を Aborted で閉じる。
    /// 上書きした側の登録は残し、別の空いている名前に転送用の生成関数を登録し直す。
    /// 転送用の生成関数は、終了済みか世代が変わった要求にはモードを作らない。
    /// 元のモード ID の生成関数が nullptr を返したら、その要求だけを Aborted で閉じる。
    /// Push が捨てられた場合は、Tick で遷移の待ち行列が空なら開始待ちの要求を Aborted で終える。
    /// 状態機械が GameModeStateMachine でない場合は、元のモード ID で Push する。
    void RegisterCutsceneScriptBindings(Core::IScriptBindingRegistry& registry, CutsceneScriptBindingState& state);
} // namespace NorvesLib::Modules::Cinematic
