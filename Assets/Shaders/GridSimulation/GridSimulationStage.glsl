#ifndef NORVES_GRID_SIMULATION_STAGE_GLSL
#define NORVES_GRID_SIMULATION_STAGE_GLSL

// 各段は set 0 を使う。binding 0 は共通定数、1 は利用者が定義する段の定数（最大 256 バイト）、2 は入力の配列。
// binding 3 から Reads の順に読む格子を並べ、続けて Writes の順に書く格子を並べる。
// 画像の x、y、z は世界の X、Z、Y（上向き）に対応する。2 次元の格子は X、Z だけを使う。
// 3 次元の格子に書く段では、GRID_SIMULATION_3D を定義してからこのファイルを取り込む。
// 2 次元の格子は sampler2D で読み、image2D に書く。3 次元の格子は sampler3D で読み、image3D に書く。
// Previous はその格子にひとつ前に書いた内容。窓が動いたフレームでも原点は Current と同じ。
// uGrid.Shift（X、Z）と uGrid.ShiftY（Y）はこのフレームの窓の移動量を書き先の格子の升目で示す。読む座標の補正は要らない。

#define GRID_SIMULATION_BINDING_HEADER 0
#define GRID_SIMULATION_BINDING_CONSTANTS 1
#define GRID_SIMULATION_BINDING_INPUTS 2
#define GRID_SIMULATION_BINDING_FIRST_GRID 3

#ifdef GRID_SIMULATION_3D
#define GRID_SIMULATION_GROUP_SIZE 4
layout(local_size_x = GRID_SIMULATION_GROUP_SIZE, local_size_y = GRID_SIMULATION_GROUP_SIZE, local_size_z = GRID_SIMULATION_GROUP_SIZE) in;
#else
#define GRID_SIMULATION_GROUP_SIZE 8
layout(local_size_x = GRID_SIMULATION_GROUP_SIZE, local_size_y = GRID_SIMULATION_GROUP_SIZE, local_size_z = 1) in;
#endif

// 書く格子を基準にした共通定数。Params の後に Y 方向の情報を置き、全体で 144 バイト。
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
    int ShiftY;
    uint ResolutionY;
    float OriginY;
    uint Padding1;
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

vec3 GridCellCenterWorld(ivec3 cell)
{
    vec2 worldXZ = GridCellCenterWorldXZ(cell.xy);
    float worldY = uGrid.OriginY + (float(cell.z) + 0.5) * uGrid.CellSizeMeters;
    return vec3(worldXZ.x, worldY, worldXZ.y);
}

vec3 GridWorldToUvw(vec3 world)
{
    float w = (world.y - uGrid.OriginY) / (float(uGrid.ResolutionY) * uGrid.CellSizeMeters);
    return vec3(GridWorldXZToUv(world.xz), w);
}

bool GridCellInBounds(ivec3 cell)
{
    return GridCellInBounds(cell.xy) && cell.z >= 0 && uint(cell.z) < uGrid.ResolutionY;
}

#endif
