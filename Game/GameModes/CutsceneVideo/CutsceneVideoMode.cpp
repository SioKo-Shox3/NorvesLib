// 動画の長さからタイムラインを作り、動画の再生位置に合わせて進める。
#include "GameModes/CutsceneVideo/CutsceneVideoMode.h"

#include "Cinematic/TimelineJson.h"
#include "Core/Public/Asset/AssetSystem.h"
#include "Core/Public/Engine/Engine.h"
#include "Core/Public/Logging/LogMacros.h"
#include "Video/IVideoModule.h"

#include <algorithm>
#include <utility>

namespace Game::GameModes
{
    using namespace NorvesLib::Core;
    using namespace NorvesLib::Modules::Cinematic;
    namespace Video = NorvesLib::Modules::Video;

    namespace
    {
        TimelineTick VideoDuration(const Asset::AssetVideoMetadata& metadata)
        {
            const uint64_t numerator = static_cast<uint64_t>(metadata.FrameCount) * metadata.FpsDenominator;
            const uint64_t denominator = metadata.FpsNumerator;
            if (numerator == 0 || denominator == 0)
                return 0;

            // 先に整数部を分け、積の桁あふれを避けて端数だけを切り上げる。
            const uint64_t seconds = numerator / denominator;
            if (seconds > TimelineMaxAbsTick / TimelineTicksPerSecond)
                return 0;
            const uint64_t fraction = (numerator % denominator) * TimelineTicksPerSecond;
            return static_cast<TimelineTick>(seconds * TimelineTicksPerSecond + (fraction + denominator - 1) / denominator);
        }

        bool LoadVideoTimeline(const Identity& id, Timeline& outTimeline)
        {
            const auto name = id.ToString();
            if (name.empty())
            {
                NORVES_LOG_ERROR("Cutscene", "CUTSCENE_VIDEO id=%s 動画の論理 ID が空です。", name.c_str());
                return false;
            }

            const auto assets = Engine::GEngine ? Engine::GEngine->GetTerrainSystem().GetAssetSystem() : nullptr;
            if (!assets)
            {
                NORVES_LOG_ERROR("Cutscene", "CUTSCENE_VIDEO id=%s 動画のマニフェストを参照できません。", name.c_str());
                return false;
            }
            const auto resolved = assets->FindCookedVariant(name, Asset::AssetKind::Video);
            if (!resolved.ShouldUseCooked())
            {
                NORVES_LOG_ERROR("Cutscene", "CUTSCENE_VIDEO id=%s クック済み動画が見つかりません。", name.c_str());
                return false;
            }

            Timeline timeline;
            timeline.Id = name;
            timeline.Duration = VideoDuration(resolved.Reference.VideoMetadata);
            if (!resolved.Reference.bHasVideoMetadata || timeline.Duration <= 0)
            {
                NORVES_LOG_ERROR("Cutscene", "CUTSCENE_VIDEO id=%s 動画の長さが無効です。", name.c_str());
                return false;
            }
            timeline.Requires.Videos.push_back(name);
            auto& track = timeline.Tracks.emplace_back();
            track.Kind = TimelineTrackKind::VideoClip;
            track.Name = "video";
            track.Video.Clips.push_back({.Start = 0, .End = timeline.Duration, .Video = name});

            TimelineDiagnostics diagnostics;
            if (!LintTimeline(timeline, diagnostics))
            {
                NORVES_LOG_ERROR("Cutscene", "CUTSCENE_VIDEO id=%s errors=%zu タイムラインが無効です。",
                                 name.c_str(), diagnostics.CountErrors());
                return false;
            }
            outTimeline = std::move(timeline);
            return true;
        }

        void DriveVideoPlayer(CutscenePlayer& player, float deltaTime)
        {
            if (player.GetState() == CutscenePlayerState::Preparing)
            {
                player.Tick(deltaTime);
                return;
            }

            auto* module = Video::FindVideoModule(Module::GetModuleRegistry());
            if (!module || (module->GetPhase() != Module::EModulePhase::Initialized &&
                            module->GetPhase() != Module::EModulePhase::Running))
            {
                player.Skip();
                return;
            }

            const auto status = module->GetPlayer().GetStatus();
            const auto duration = player.GetTimeline().Duration;
            using State = Video::VideoPlaybackState;
            if (status.State == State::Failed || status.State == State::Skipped || status.State == State::Idle)
            {
                player.Skip();
                return;
            }
            if (status.State == State::Finished)
            {
                // 終了を検知したフレームに一時停止の入力が重なっても、終端まで進める。
                if (player.GetState() == CutscenePlayerState::Paused)
                    player.Resume();
                player.AdvanceTo(duration);
                return;
            }

            // 音声の再生位置が先に終端へ届いても、映像が終わるまで最後のコマを保つ。
            constexpr int64_t nsPerSecond = 1'000'000'000;
            const TimelineTick tick = (status.PositionNs / nsPerSecond) * TimelineTicksPerSecond +
                                      (status.PositionNs % nsPerSecond) * TimelineTicksPerSecond / nsPerSecond;
            player.AdvanceTo(std::clamp(tick, player.GetTick(), duration - 1));
        }
    } // namespace

    GameMode::GameModeRegistry::Creator MakeCutsceneVideoModeCreator(CutsceneGameModeConfig config)
    {
        if (!config.CreateHost.IsBound())
        {
            NORVES_LOG_ERROR("Cutscene", "CUTSCENE_VIDEO stage=register_failed ホストの生成を設定してください。");
            return {};
        }
        config.LoadTimeline.Bind(&LoadVideoTimeline);
        config.DrivePlayer.Bind(&DriveVideoPlayer);
        // スクリプトからの再生先は通常のカットシーンに保つ。
        return [config = std::move(config)](const GameMode::GameModeParams& params)
        {
            return Container::MakeUnique<CutsceneGameMode>(config, params);
        };
    }
} // namespace Game::GameModes
