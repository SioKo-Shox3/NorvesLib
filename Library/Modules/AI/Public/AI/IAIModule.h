#pragma once

#include "AI/Navigation/INavigationService.h"
#include "AI/Navigation/NavObstacleSettings.h"
#include "AI/Perception/IPerceptionService.h"
#include "AI/Ports/INavTerrainSource.h"
#include "AI/Scent/ScentTrailService.h"
#include "Module/IModule.h"
#include "Module/ModuleRegistry.h"

namespace NorvesLib::Modules::AI
{
    /// ナビゲーション・操舵・知覚の処理の寿命を管理する AI モジュール。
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
