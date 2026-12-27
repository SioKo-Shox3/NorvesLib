#pragma once

#include "CoreTypes.h"
#include "Container/String.h"

#include <cstdint>

namespace NorvesLib::Random
{
    class RandomStreamRegistry;
}

namespace NorvesLib::Core
{
    class World;

    namespace Environment
    {
        class EnvironmentSystem;
    }

    namespace Component
    {
        class ScriptComponent;
    }

    namespace Input
    {
        class InputSystem;
        class InputMapper;
    }

    namespace Scene
    {
        class SceneQuery;
    }

    namespace Engine
    {
        class TimeSystem;
    }

    namespace Module
    {
        class IModule;
    }

    /// 束縛が GameThread で使う借用先。所有権は持たず、nullptr は利用できないことを示す。
    struct ScriptRuntimeServices
    {
        Environment::EnvironmentSystem* Environment = nullptr;
        NorvesLib::Random::RandomStreamRegistry* RandomStreams = nullptr;
        Input::InputSystem* InputSystem = nullptr;
        Input::InputMapper* InputMapper = nullptr;
        Scene::SceneQuery* SceneQuery = nullptr;
        Engine::TimeSystem* TimeSystem = nullptr;
    };

    enum class EScriptRuntimeResult : uint8_t
    {
        Success,
        AlreadyInitialized,
        NotInitialized,
        WrongThread,
        InvalidArgument,
        InvalidHandle,
        LoadFailed,
        CompileFailed,
        BindFailed,
        ExecutionFailed
    };

    struct ScriptBindingHandle
    {
        static constexpr uint32_t InvalidSlotIndex = ~uint32_t{0};
        uint32_t SlotIndex = InvalidSlotIndex;
        uint32_t Generation = 0;

        bool IsValid() const;
        void Reset();
    };

    struct ScriptRuntimeDiagnostics
    {
        uint64_t AllocationCount = 0;
        uint64_t FreeCount = 0;
        uint64_t LiveAllocationCount = 0;
        uint64_t GcStepCount = 0;
        uint64_t ReloadGeneration = 0;
        uint32_t ActiveBindingCount = 0;
        EScriptRuntimeResult LastResult = EScriptRuntimeResult::NotInitialized;
    };

    /// コンパイル・登録の診断の種類（AngelScript の asEMsgType を写したもの）
    enum class EScriptDiagnosticType : uint8_t
    {
        Error,
        Warning,
        Information
    };

    /// AngelScript がコンパイル・登録で出した診断 1 件
    struct ScriptDiagnostic
    {
        /// AddScriptSection に渡した名前（スクリプトの論理パス）。エンジンへの登録の診断では空
        Container::String Section;
        /// 行（1 から。位置の無い診断は 0）
        int32_t Row = 0;
        /// 列（1 から。位置の無い診断は 0）
        int32_t Column = 0;
        EScriptDiagnosticType Type = EScriptDiagnosticType::Error;
        /// 診断の本文
        Container::String Text;
        /// 記録の通し番号（1 から。Initialize で数え直す）
        uint64_t Serial = 0;
    };

    /// スクリプトの 1 回の呼び出しに付ける上限
    struct ScriptExecutionLimits
    {
        /// 1 回の呼び出し（BeginPlay・Tick・FixedTick・EndPlay）の時間の上限（ミリ秒）。0 で無制限。既定の 2 ms は仮の値
        float TimeBudgetMilliseconds = 2.0f;
        /// スクリプトのスタックの上限（バイト。asEP_MAX_STACK_SIZE）。0 は無制限。1〜3 は拒む
        uint32_t MaxStackBytes = 1024u * 1024u;
        /// 呼び出しの段数の上限（asEP_MAX_CALL_STACK_SIZE）。0 は無制限になるため拒む
        uint32_t MaxCallStackDepth = 1024;
    };

    class ScriptRuntime final
    {
    public:
        ScriptRuntime();
        ~ScriptRuntime();
        ScriptRuntime(const ScriptRuntime&) = delete;
        ScriptRuntime& operator=(const ScriptRuntime&) = delete;
        ScriptRuntime(ScriptRuntime&&) = delete;
        ScriptRuntime& operator=(ScriptRuntime&&) = delete;

        EScriptRuntimeResult Initialize(World& world);
        /// スクリプトの天気の関数が操作する気象の正本を渡す。nullptr なら天気の Set は false、Get は 0 を返す。
        /// 気象は GameThread 専用で、Runtime と同じスレッドで使う。
        EScriptRuntimeResult Initialize(World& world, Environment::EnvironmentSystem* environment);
        /// GameThread で初期化し、終了まで束縛が使うサービスを借りる。
        EScriptRuntimeResult Initialize(World& world, const ScriptRuntimeServices& services);
        /// 初期化後に GameThread で呼び、モジュールの宣言を登録する。宣言の登録に失敗したら BindFailed を返す。
        EScriptRuntimeResult RegisterModuleBindings(Module::IModule& module);
        EScriptRuntimeResult Shutdown();
        EScriptRuntimeResult BeginFrameMaintenance(float deltaSeconds);
        EScriptRuntimeResult EndFrameMaintenance();
        /// GameThread 専用。物理のイベントはそのフレームの固定ステップのループを終えた後、World の段 LateTick の先頭で 1 回まとめて配送する。
        /// アニメのイベントとソケットの通知は遅くとも同じフレームの EndFrameMaintenance で配送する。
        /// 配送のコールバックが積んだ項目は次の配送に回す。未初期化なら NotInitialized。
        EScriptRuntimeResult DeliverPendingEvents();
        EScriptRuntimeResult BindComponent(Component::ScriptComponent& component, ScriptBindingHandle& outHandle);
        EScriptRuntimeResult UnbindComponent(ScriptBindingHandle& handle);
        /// Tick の成功後に同じ束縛のコルーチンを再開し、Tick の結果を返す。
        EScriptRuntimeResult TickComponent(const ScriptBindingHandle& handle, float deltaSeconds);
        /// FixedTick があれば呼び、成功後に固定ステップ待ちのコルーチンを再開する。無効または fault の束縛は InvalidHandle。
        /// FixedTick がない有効な束縛でも固定ステップ待ちを進め、Success を返す。
        EScriptRuntimeResult FixedTickComponent(const ScriptBindingHandle& handle, float fixedDeltaSeconds);
        /// World の系 Script.FixedTick から呼ばれ、対象の束縛を slot の番号順に FixedTickComponent で呼ぶ
        /// 1 つの束縛の失敗でほかを止めない。どれかが失敗したら ExecutionFailed、呼び出しがなければ最後の結果を変えずに Success
        EScriptRuntimeResult DispatchFixedTick(World& world, float fixedDeltaSeconds);
        /// 実行の上限を変える。初期化の前にも呼べて値を覚える。時間が負・NaN・無限なら InvalidArgument
        EScriptRuntimeResult SetExecutionLimits(const ScriptExecutionLimits& limits);
        const ScriptExecutionLimits& GetExecutionLimits() const;
        /// 待機中を含むコルーチンの数を返す。未初期化なら 0。
        uint32_t GetActiveCoroutineCount() const;
        /// コルーチンの総数の上限を設定する。既定値は 256（仮）。初期化の前に設定した値も保持する。
        /// 0 は InvalidArgument、GameThread 以外からの呼び出しは WrongThread を返す。
        EScriptRuntimeResult SetMaxCoroutines(uint32_t count);
        bool IsInitialized() const;
        const ScriptRuntimeDiagnostics& GetDiagnostics() const;
        /// 共有キャッシュが保持するモジュール数を返す。未初期化なら 0。
        uint32_t GetSharedModuleCount() const;
        /// 初期化以降にモジュールの作成を試みた回数を返す。ビルド失敗も含む。未初期化なら 0。
        uint64_t GetModuleBuildCount() const;
        /// 初期化以降に公開済みのモジュールを取得できた回数を返す。未初期化なら 0。
        uint64_t GetModuleShareHitCount() const;
        /// 最後に記録したコンパイル・登録の診断の通し番号（0 は未記録）。増えたかで新しい診断を知る
        uint64_t GetLatestDiagnosticSerial() const;
        /// 輪に残っている診断の件数（最大 64）
        uint32_t GetRecentDiagnosticCount() const;
        /// 新しい順に診断を取り出す。0 が最新。範囲外は false
        bool GetRecentDiagnostic(uint32_t indexFromNewest, ScriptDiagnostic& outDiagnostic) const;

    private:
        class Impl;
        TUniquePtr<Impl> m_Impl;
    };
} // namespace NorvesLib::Core
