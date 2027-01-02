#ifndef NORVES_GAS_COMMON_3D_GLSL
#define NORVES_GAS_COMMON_3D_GLSL

#define GRID_SIMULATION_3D
#include "GridSimulation/GridSimulationStage.glsl"

const float GasFluid = 0.0;
const float GasSolid = 1.0;
const float GasOpen = 2.0;
const ivec3 GasX = ivec3(1, 0, 0);
const ivec3 GasY = ivec3(0, 1, 0);
const ivec3 GasZ = ivec3(0, 0, 1);

ivec3 GasSize()
{
    return ivec3(uGrid.Resolution, uGrid.ResolutionY);
}

ivec3 GasAxis(int axis)
{
    return axis == 0 ? GasX : (axis == 1 ? GasY : GasZ);
}

// 指数部がすべて 1 なら無限大または NaN。公開前の判定まで異常値を残す。
bool GasFinite(float value)
{
    return (floatBitsToUint(value) & 0x7f800000u) != 0x7f800000u;
}

bool GasFinite(vec2 value)
{
    return GasFinite(value.x) && GasFinite(value.y);
}

bool GasFinite(vec3 value)
{
    return GasFinite(value.xy) && GasFinite(value.z);
}

float GasClamp(float value, float low, float high)
{
    return GasFinite(value) ? clamp(value, low, high) : value;
}

ivec3 GasCell(ivec3 cell)
{
    return clamp(cell, ivec3(0), GasSize() - ivec3(1));
}

float GasKind(sampler3D solid, ivec3 cell)
{
    return texelFetch(solid, GasCell(cell), 0).w;
}

// 各軸の最小側の面について、遮る物が両側にあればその速度を平均する。
vec3 GasFixFaces(sampler3D solid, ivec3 cell, vec3 velocity)
{
    vec4 here = texelFetch(solid, cell, 0);
    for (int axis = 0; axis < 3; ++axis)
    {
        ivec3 other = GasCell(cell - GasAxis(axis));
        vec4 neighbor = texelFetch(solid, other, 0);
        if (!GasFinite(velocity[axis]))
        {
            continue;
        }
        if (here.w == GasSolid)
        {
            velocity[axis] = neighbor.w == GasSolid ? 0.5 * (here[axis] + neighbor[axis]) : here[axis];
        }
        else if (neighbor.w == GasSolid)
        {
            velocity[axis] = neighbor[axis];
        }
    }
    return velocity;
}

// 補間する成分の位置を升目の中心に合わせてから正規化する。
float GasFaceSample(sampler3D velocity, vec3 p, int axis)
{
    if (!GasFinite(p))
    {
        return !GasFinite(p.x) ? p.x : (!GasFinite(p.y) ? p.y : p.z);
    }
    // 面の番号は両端の縁と内側の升目の間で 1 から格子数 − 1 まで。
    // 最大側には格子数と同じ番号の面がないので、最小側も外側の面を補間に使わない。
    p[axis] = clamp(p[axis], 1.0, float(GasSize()[axis] - 1));
    vec3 offset = 0.5 * vec3(GasAxis(axis));
    return texture(velocity, (p + offset) / vec3(GasSize()))[axis];
}

vec3 GasVelocityAt(sampler3D velocity, vec3 p)
{
    return vec3(GasFaceSample(velocity, p, 0), GasFaceSample(velocity, p, 1), GasFaceSample(velocity, p, 2));
}

// 移動量は升目単位。格子番号に足す前に補間の重みを求められるようにする。
vec3 GasDisplacement(sampler3D velocity, vec3 p, float direction)
{
    float stepCells = direction * uGrid.StepSeconds / uGrid.CellSizeMeters;
    vec3 mid = p + 0.5 * stepCells * GasVelocityAt(velocity, p);
    return stepCells * GasVelocityAt(velocity, mid);
}

// xy に密度と温度の寄与、z に重みを入れる。
vec3 GasScalarContribution(sampler3D scalarField, sampler3D solid, ivec3 cell, float weight)
{
    cell = GasCell(cell);
    if (texelFetch(solid, cell, 0).w == GasSolid)
    {
        return vec3(0.0);
    }
    return vec3(weight * texelFetch(scalarField, cell, 0).xy, weight);
}

vec2 GasScalarSample(sampler3D scalarField, sampler3D solid, ivec3 cell, vec3 displacement, vec2 fallback)
{
    if (!GasFinite(displacement))
    {
        return !GasFinite(displacement.xy) ? displacement.xy : vec2(displacement.z);
    }

    // 各軸で移動方向に隣り合う 2 点を選ぶ。整数に変換する前に格子の大きさで制限する。
    vec3 size = vec3(GasSize());
    vec3 delta = clamp(displacement, -size, size);
    ivec3 base = cell + ivec3(delta);
    ivec3 dx = delta.x < 0.0 ? -GasX : GasX;
    ivec3 dy = delta.y < 0.0 ? -GasY : GasY;
    ivec3 dz = delta.z < 0.0 ? -GasZ : GasZ;
    vec3 f = fract(abs(delta));
    vec3 g = vec3(1.0) - f;

    // 対角の組から足し、遮る物を除いた 8 点の重みの合計で割る。
    vec3 diagonal = GasScalarContribution(scalarField, solid, base, g.x * g.y * g.z)
                  + GasScalarContribution(scalarField, solid, base + dx + dy + dz, f.x * f.y * f.z);
    vec3 oppositeX = GasScalarContribution(scalarField, solid, base + dx, f.x * g.y * g.z)
                   + GasScalarContribution(scalarField, solid, base + dy + dz, g.x * f.y * f.z);
    vec3 oppositeY = GasScalarContribution(scalarField, solid, base + dy, g.x * f.y * g.z)
                   + GasScalarContribution(scalarField, solid, base + dx + dz, f.x * g.y * f.z);
    vec3 oppositeZ = GasScalarContribution(scalarField, solid, base + dz, g.x * g.y * f.z)
                   + GasScalarContribution(scalarField, solid, base + dx + dy, f.x * f.y * g.z);
    vec3 sum = (diagonal + oppositeX) + (oppositeY + oppositeZ);
    return sum.z > 0.0 ? sum.xy / sum.z : fallback;
}

#endif
