// 場所の表の形式を定義し、ゲームモードの入退場と再開をポストプロセスのレイヤーに伝える。
#pragma once

#include "Container/Span.h"
#include "Container/String.h"
#include "Container/VariableArray.h"
#include "GameMode/GameModeRegistry.h"
#include <cstdint>

namespace NorvesLib::Modules::Cinematic
{
    struct PostProcessLocationEntry
    {
        Core::Container::AnsiString Mode;
        Core::Container::AnsiString Profile;
        float BlendSeconds = 2.0f;
    };

    struct PostProcessLocationTable
    {
        Core::Container::VariableArray<PostProcessLocationEntry> Entries;
    };

    /// 成功時だけ表を更新し、失敗時は誤りの箇所と理由を返す。
    bool ParsePostProcessLocationTableJson(Core::Container::Span<const uint8_t> bytes,
        PostProcessLocationTable& outTable, Core::Container::String& outError);
    [[nodiscard]] const PostProcessLocationEntry* FindPostProcessLocation(const PostProcessLocationTable& table,
        Core::GameMode::GameModeId id);

    /// モードの ID で入退場と再開を通知する。表の行の検索と変更時の再読み込みは PostProcessLayers が受け持つ。
    class PostProcessLocationGameMode final : public Core::GameMode::IGameMode
    {
    public:
        PostProcessLocationGameMode(Core::Container::TUniquePtr<Core::GameMode::IGameMode> mode,
            Core::GameMode::GameModeId id);

        Core::GameMode::GameModeEnterResult Enter(Core::GameMode::GameModeContext& ctx) override;
        void Tick(Core::GameMode::GameModeContext& ctx, float deltaTime) override;
        void Leave(Core::GameMode::GameModeContext& ctx, Core::GameMode::GameModeExitReason reason) override;
        void Suspend(Core::GameMode::GameModeContext& ctx) override;
        void Resume(Core::GameMode::GameModeContext& ctx) override;
        const char* GetDebugName() const override;

    private:
        Core::Container::TUniquePtr<Core::GameMode::IGameMode> m_Mode;
        Core::GameMode::GameModeId m_Id;
        bool m_bEnteredLocation = false;
    };

    /// 表に行がないモードも入場後に行が追加されることがあるため、すべてのモードを包む。
    [[nodiscard]] Core::GameMode::GameModeRegistry::Creator WrapGameModeCreatorWithPostProcessLocation(
        Core::GameMode::GameModeId id, Core::GameMode::GameModeRegistry::Creator creator);
}
