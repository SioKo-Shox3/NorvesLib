// ゲームから AI モジュールの各サービスを利用するための公開機能を定義する。
#pragma once

#include "AI/Behavior/BehaviorFactoryRegistry.h"
#include "AI/Navigation/INavigationService.h"
#include "AI/Navigation/NavObstacleSettings.h"
#include "AI/Perception/IPerceptionService.h"
#include "AI/Ports/INavTerrainSource.h"
#include "AI/Scent/ScentDisplayRequest.h"
#include "AI/Scent/ScentTrailService.h"
#include "Debug/DebugConfig.h"
#include "Module/IModule.h"
#include "Module/ModuleRegistry.h"
#include "Rendering/ScentTrailRenderData.h"

namespace NorvesLib::Modules::AI
{
    /// 行動・ナビゲーション・操舵・知覚の処理の寿命を管理する AI モジュール。
    class IAIModule : public Core::Module::IModule
    {
    public:
        virtual ~IAIModule() = default;

        /// モジュールが所有するサービスを GameThread で借りる。
        virtual INavigationService& GetNavigation() = 0;
        virtual const INavigationService& GetNavigation() const = 0;

        /// モジュールが所有する知覚の処理を GameThread で借りる。
        virtual IPerceptionService& GetPerception() = 0;
        virtual const IPerceptionService& GetPerception() const = 0;

        /// GameThread 専用。ゲーム独自の行動はアーキタイプの読み込み前に名前で登録する。
        virtual BehaviorFactoryRegistry& GetBehaviorFactories() = 0;

        /// アーキタイプと行動の JSON をすべて読み直し、現在の状態名を引き継いで行動を作り直す。
        /// 失敗したファイル数を返す。未初期化または所有スレッド以外からの呼び出しでは何もせず 0 を返す。
        /// 行動の判断・再読込の最中に呼ぶと、判断の後に読み直すよう予約して 0 を返す。
        virtual uint32_t ReloadAnimalArchetypes() = 0;

        /// 描画されても衝突形状がなく視線を遮らない Entity をワールドから列挙し、ログに出して件数を返す。
        /// 草や岩など、Entity を持たないインスタンス描画は対象外。GameThread 専用で、Release では何もせず 0 を返す。
        virtual uint32_t LogVisibleWithoutCollision(float minBoundingRadiusMeters = 0.5f) = 0;

        /// GameThread で飛行用の地形を差し替える。呼び出し側は外すまで地形を保持し、nullptr でエンジンの地形へ戻す。
        virtual void SetFlightTerrainSource(const INavTerrainSource* source) = 0;
        /// GameThread で飛行用の地形を借りる。
        virtual const INavTerrainSource& GetFlightTerrainSource() const = 0;

        /// モジュールが所有する匂いの痕跡のサービスを GameThread で借りる。
        virtual ScentTrailService& GetScentTrails() = 0;
        virtual const ScentTrailService& GetScentTrails() const = 0;

        /// GameThread 専用。出し手の表示要求を置き換え、解除するまで保持する。
        virtual void SubmitScentDisplay(uint64_t requesterId, const ScentDisplayRequest& request) = 0;
        /// GameThread 専用。出し手の表示要求を取り消す。描画への反映は次の LateTick で行う。
        virtual void ClearScentDisplay(uint64_t requesterId) = 0;
        /// GameThread 専用。直近の LateTick で表示を有効にした帯を返す。無効なら false を返す。
        virtual bool GetActiveScentDisplay(Core::Rendering::ScentTrailRenderData& outData) const = 0;

#if NORVES_BUILD_DEVELOPMENT
        /// 開発構成だけで使う GameThread 専用の関数。匂いの帯のパスが全画面描画を積んだ通算回数を返す。
        /// 回数は単調に増え、描画拡張を登録できなかった場合は 0 になる。
        virtual uint64_t GetScentTrailRecordedDraws() const = 0;
#endif

        /// 動的障害物の押印条件を変更する。不正な設定、または所有スレッド以外からの変更は false を返す。
        virtual bool SetNavObstacleSettings(const NavObstacleSettings& settings) = 0;
        virtual NavObstacleSettings GetNavObstacleSettings() const = 0;

        /// 格子と経路の描画を切り替える。Release では常に無効。
        virtual void SetNavDebugDrawEnabled(bool bEnabled) = 0;
        virtual bool IsNavDebugDrawEnabled() const = 0;

        /// 操舵の速度・目標・経路の描画を切り替える。Release では常に無効。
        virtual void SetSteeringDebugDrawEnabled(bool bEnabled) = 0;
        /// 所有スレッドで操舵の描画が有効かを返す。Release では常に false。
        virtual bool IsSteeringDebugDrawEnabled() const = 0;

        /// 視線・可聴範囲・視野の端・風向の描画を切り替える。Release では常に無効。
        virtual void SetPerceptionDebugDrawEnabled(bool bEnabled) = 0;
        /// 所有スレッドで知覚の描画が有効かを返す。Release では常に false。
        virtual bool IsPerceptionDebugDrawEnabled() const = 0;
    };

    /// モジュールを登録して借用ポインタを返す。登録済みなら同じモジュールを返す。
    IAIModule* RegisterAIModule(Core::Module::ModuleRegistry& registry);

    /// 登録済みのモジュールを検索する。未登録なら nullptr を返す。
    IAIModule* FindAIModule(Core::Module::ModuleRegistry& registry);
} // namespace NorvesLib::Modules::AI
