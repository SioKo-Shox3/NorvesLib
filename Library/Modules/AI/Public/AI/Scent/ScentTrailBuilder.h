#pragma once

#include "AI/Scent/ScentTrail.h"
#include "Container/Span.h"

namespace NorvesLib::Modules::AI
{
    /// 匂いの痕跡を配置するマーカーの位置と強度。
    struct ScentControlPoint
    {
        /// XZ は曲線の制御座標、Y は地面に吸着できないときの仮の高さ。
        Math::Vector3 Position;
        /// この点での匂いの強度。区間内で補間した値の下限を 0 とする。
        float Intensity = 1.0f;
    };

    /// XZ 平面の求心 Catmull–Rom 曲線を折れ線にするときの許容値。
    struct ScentTrailBuildSettings
    {
        /// 隣り合うサンプルの最大水平距離（m）。正の有限値を指定する。
        float SampleSpacing = 0.5f;
        /// 曲線と弦の間に許容する最大水平誤差（m）。正の有限値を指定する。
        float MaxChordError = 0.05f;
    };

    /// 制御点の XZ を通る曲線を作り、Y と強度を区間ごとに線形補間する。
    /// 地形があれば利用可能な点を吸着する。全点が吸着できたときだけ bSnapped が true になる。
    /// 成功時は Path・Strengths・bSnapped を更新する。失敗時は outTrail を保持する。
    bool BuildScentTrailFromControlPoints(Core::Container::Span<const ScentControlPoint> points,
        const INavTerrainSource* terrain, const ScentTrailBuildSettings& settings, ScentTrail& outTrail);

    /// 嗅ぐ操作の開始時に一度だけ取得した経路から、一定の非負強度の痕跡を作る。
    /// 経路の XZ を平滑化し、地面に吸着できない点では区間内で補間した Y を使う。
    /// 成功時は Path・Strengths・bSnapped を更新する。失敗時は outTrail を保持する。
    bool BuildScentTrailFromNavPath(Core::Container::Span<const Math::Vector3> pathPoints, float intensity,
        const INavTerrainSource* terrain, const ScentTrailBuildSettings& settings, ScentTrail& outTrail);
}
