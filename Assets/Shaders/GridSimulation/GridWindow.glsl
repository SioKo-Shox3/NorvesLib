#ifndef NORVES_GRID_WINDOW_GLSL
#define NORVES_GRID_WINDOW_GLSL

// 窓を移し、前の窓に含まれない升目を境界値で埋める。取り込む側で画像の形式 GRID_WINDOW_FORMAT を指定する。
#ifdef GRID_WINDOW_3D
layout(local_size_x = 4, local_size_y = 4, local_size_z = 4) in;
#define GRID_WINDOW_IMAGE image3D
#define GRID_WINDOW_COORD ivec3
#define GRID_WINDOW_RESOLUTION uvec3(uWindow.Resolution, uWindow.ResolutionY)
#define GRID_WINDOW_SHIFT ivec3(uWindow.Shift, uWindow.ShiftY)
#else
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;
#define GRID_WINDOW_IMAGE image2D
#define GRID_WINDOW_COORD ivec2
#define GRID_WINDOW_RESOLUTION uWindow.Resolution
#define GRID_WINDOW_SHIFT uWindow.Shift
#endif

layout(set = 0, binding = 0, GRID_WINDOW_FORMAT) uniform readonly GRID_WINDOW_IMAGE uPreviousGrid;
layout(set = 0, binding = 1, GRID_WINDOW_FORMAT) uniform writeonly GRID_WINDOW_IMAGE uCurrentGrid;

// binding 2 の定数は合計 64 バイト。Shift はこの格子の升目で数えた新しい原点と古い原点の差。
layout(std140, set = 0, binding = 2) uniform GridSimulationWindowConstants
{
    ivec2 Shift;
    uvec2 Resolution;
    vec4 InitialValue;
    vec4 BoundaryValue;
    uint bReset;
    int ShiftY;
    uint ResolutionY;
    uint Padding;
} uWindow;

void main()
{
#ifdef GRID_WINDOW_3D
    uvec3 cell = gl_GlobalInvocationID;
#else
    uvec2 cell = gl_GlobalInvocationID.xy;
#endif
    if (any(greaterThanEqual(cell, GRID_WINDOW_RESOLUTION)))
    {
        return;
    }

    GRID_WINDOW_COORD p = GRID_WINDOW_COORD(cell);
    if (uWindow.bReset != 0u)
    {
        imageStore(uCurrentGrid, p, uWindow.InitialValue);
        return;
    }

    // 0 <= p + Shift < Resolution を加算前に判定する。Shift が最小の整数でも符号を反転せずに済む。
    vec4 value = uWindow.BoundaryValue;
    if (all(greaterThanEqual(GRID_WINDOW_SHIFT, -p)) &&
        all(lessThan(GRID_WINDOW_SHIFT, GRID_WINDOW_COORD(GRID_WINDOW_RESOLUTION) - p)))
    {
        GRID_WINDOW_COORD q = p + GRID_WINDOW_SHIFT;
        value = imageLoad(uPreviousGrid, q);
    }
    imageStore(uCurrentGrid, p, value);
}

#endif
