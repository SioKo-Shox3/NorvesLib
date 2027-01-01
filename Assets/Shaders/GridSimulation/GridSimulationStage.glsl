#ifndef NORVES_GRID_SIMULATION_STAGE_GLSL
#define NORVES_GRID_SIMULATION_STAGE_GLSL

// 各段は set 0 を使う。binding 0 は共通定数、1 は利用者が定義する段の定数（最大 256 バイト）、2 は入力の配列。
// binding 3 から Reads の順に読む格子（sampler2D）を並べ、続けて Writes の順に書く格子（storage image）を並べる。
// Previous はその格子にひとつ前に書いた内容。窓が動いたフレームでは、原点が古いままのことがある。
// その場合、今の格子と同じ世界座標を読むには、今の升目の座標に uGrid.Shift を足して Previous を読む。

#define GRID_SIMULATION_GROUP_SIZE 8
#define GRID_SIMULATION_BINDING_HEADER 0
#define GRID_SIMULATION_BINDING_CONSTANTS 1
#define GRID_SIMULATION_BINDING_INPUTS 2
#define GRID_SIMULATION_BINDING_FIRST_GRID 3

layout(local_size_x = GRID_SIMULATION_GROUP_SIZE, local_size_y = GRID_SIMULATION_GROUP_SIZE, local_size_z = 1) in;

// 書く格子を基準にした共通定数。先頭 64 バイトに続く Params は vec4 が 4 個で、全体は 128 バイト。
layout(std140, set = 0, binding = GRID_SIMULATION_BINDING_HEADER) uniform GridSimulationStageHeader
{
    ivec2 Shift;
    uvec2 Resolution;
    vec2 OriginXZ;
    float CellSizeMeters;
    float StepSeconds;
    uint StepIndex;
    uint IterationIndex;
    uint InputCount;
    uint bReset;
    float TimeSeconds;
    float Alpha;
    uint StepCount;
    uint Padding;
    vec4 Params[4];
} uGrid;

struct GridSimulationInputGpu
{
    vec4 Data[4];
};

layout(std430, set = 0, binding = GRID_SIMULATION_BINDING_INPUTS) readonly buffer GridSimulationInputBuffer
{
    GridSimulationInputGpu GridInputs[];
};

vec2 GridCellCenterWorldXZ(ivec2 cell)
{
    return uGrid.OriginXZ + (vec2(cell) + vec2(0.5)) * uGrid.CellSizeMeters;
}

vec2 GridWorldXZToUv(vec2 worldXZ)
{
    return (worldXZ - uGrid.OriginXZ) / (vec2(uGrid.Resolution) * uGrid.CellSizeMeters);
}

// 端のグループには格子の外の升目も含まれるので、書き込む前に判定する。
bool GridCellInBounds(ivec2 cell)
{
    return all(greaterThanEqual(cell, ivec2(0))) && all(lessThan(uvec2(cell), uGrid.Resolution));
}

#endif
