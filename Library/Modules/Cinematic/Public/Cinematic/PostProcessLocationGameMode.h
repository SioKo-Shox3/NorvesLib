// ゲームモードと場所のプロファイルの対応を定義し、入退場に合わせて基盤レイヤーを切り替える。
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
    /// 場所の表を一度読み込み、失敗時は空の表にする。
    bool LoadPostProcessLocationTable(const Core::Container::AnsiString& assetRoot, PostProcessLocationTable& outTable);

    class PostProcessLocationGameMode final : public Core::GameMode::IGameMode
    {
    public:
        PostProcessLocationGameMode(Core::Container::TUniquePtr<Core::GameMode::IGameMode> mode,
            const PostProcessLocationEntry& location);

        Core::GameMode::GameModeEnterResult Enter(Core::GameMode::GameModeContext& ctx) override;
        void Tick(Core::GameMode::GameModeContext& ctx, float deltaTime) override;
        void Leave(Core::GameMode::GameModeContext& ctx, Core::GameMode::GameModeExitReason reason) override;
        void Suspend(Core::GameMode::GameModeContext& ctx) override;
        void Resume(Core::GameMode::GameModeContext& ctx) override;
        const char* GetDebugName() const override;

    private:
        void ApplyBaseProfile();

        Core::Container::TUniquePtr<Core::GameMode::IGameMode> m_Mode;
        PostProcessLocationEntry m_Location;
        bool m_bApplied = false;
    };

    [[nodiscard]] Core::GameMode::GameModeRegistry::Creator WrapGameModeCreatorWithPostProcessLocation(
        Core::GameMode::GameModeId id, Core::GameMode::GameModeRegistry::Creator creator, const PostProcessLocationTable& table);
}
