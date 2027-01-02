#ifndef NORVES_GAS_COMMON_GLSL
#define NORVES_GAS_COMMON_GLSL

#include "GridSimulation/GridSimulationStage.glsl"

const float GasFluid = 0.0;
const float GasSolid = 1.0;
const float GasOpen = 2.0;
const ivec2 GasX = ivec2(1, 0);
const ivec2 GasY = ivec2(0, 1);

// 指数部がすべて 1 なら無限大または NaN。公開前の判定まで異常値を残す。
bool GasFinite(float value)
{
    return (floatBitsToUint(value) & 0x7f800000u) != 0x7f800000u;
}

bool GasFinite(vec2 value)
{
    return GasFinite(value.x) && GasFinite(value.y);
}

float GasClamp(float value, float low, float high)
{
    return GasFinite(value) ? clamp(value, low, high) : value;
}

ivec2 GasCell(ivec2 cell)
{
    return clamp(cell, ivec2(0), ivec2(uGrid.Resolution) - ivec2(1));
}

float GasKind(sampler2D solid, ivec2 cell)
{
    return texelFetch(solid, GasCell(cell), 0).z;
}

// 左面と下面のそれぞれについて、遮る物が両側にあればその速度を平均する。
vec2 GasFixFaces(sampler2D solid, ivec2 cell, vec2 velocity)
{
    vec4 here = texelFetch(solid, cell, 0);
    for (int axis = 0; axis < 2; ++axis)
    {
        ivec2 other = GasCell(cell - (axis == 0 ? GasX : GasY));
        vec4 neighbor = texelFetch(solid, other, 0);
        if (!GasFinite(velocity[axis]))
        {
            continue;
        }
        if (here.z == GasSolid)
        {
            velocity[axis] = neighbor.z == GasSolid ? 0.5 * (here[axis] + neighbor[axis]) : here[axis];
        }
        else if (neighbor.z == GasSolid)
        {
            velocity[axis] = neighbor[axis];
        }
    }
    return velocity;
}

// 補間する成分の位置を升目の中心に合わせてから正規化する。
float GasFaceSample(sampler2D velocity, vec2 p, int axis)
{
    if (!GasFinite(p))
    {
        return !GasFinite(p.x) ? p.x : p.y;
    }
    vec2 offset = axis == 0 ? vec2(0.5, 0.0) : vec2(0.0, 0.5);
    return texture(velocity, (p + offset) / vec2(uGrid.Resolution))[axis];
}

vec2 GasVelocityAt(sampler2D velocity, vec2 p)
{
    return vec2(GasFaceSample(velocity, p, 0), GasFaceSample(velocity, p, 1));
}

// 移動量は升目単位。格子番号に足す前に補間の重みを求められるようにする。
vec2 GasDisplacement(sampler2D velocity, vec2 p, float direction)
{
    float stepCells = direction * uGrid.StepSeconds / uGrid.CellSizeMeters;
    vec2 mid = p + 0.5 * stepCells * GasVelocityAt(velocity, p);
    return stepCells * GasVelocityAt(velocity, mid);
}

// xy に密度と温度の寄与、z に重みを入れる。
vec3 GasScalarContribution(sampler2D scalarField, sampler2D solid, ivec2 cell, float weight)
{
    cell = GasCell(cell);
    if (texelFetch(solid, cell, 0).z == GasSolid)
    {
        return vec3(0.0);
    }
    return vec3(weight * texelFetch(scalarField, cell, 0).xy, weight);
}

vec2 GasScalarSample(sampler2D scalarField, sampler2D solid, ivec2 cell, vec2 displacement, vec2 fallback)
{
    if (!GasFinite(displacement))
    {
        return displacement;
    }

    // 移動方向に隣り合う 2 点を各軸で選ぶ。整数部を取り出す前に格子の幅と高さで制限する。
    vec2 size = vec2(uGrid.Resolution);
    vec2 delta = clamp(displacement, -size, size);
    ivec2 base = cell + ivec2(delta);
    ivec2 dx = delta.x < 0.0 ? -GasX : GasX;
    ivec2 dy = delta.y < 0.0 ? -GasY : GasY;
    vec2 f = fract(abs(delta));
    vec2 g = vec2(1.0) - f;

    // 対角の組で先に足し、軸を入れ替えても加算順をそろえる。
    vec3 diagonal = GasScalarContribution(scalarField, solid, base, g.x * g.y)
                  + GasScalarContribution(scalarField, solid, base + dx + dy, f.x * f.y);
    vec3 opposite = GasScalarContribution(scalarField, solid, base + dx, f.x * g.y)
                  + GasScalarContribution(scalarField, solid, base + dy, g.x * f.y);
    vec3 sum = diagonal + opposite;
    return sum.z > 0.0 ? sum.xy / sum.z : fallback;
}

#endif
