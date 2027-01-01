#ifndef NORVES_GRID_WINDOW_GLSL
#define NORVES_GRID_WINDOW_GLSL

// 窓を移し、前の窓に含まれない升目を境界値で埋める。取り込む側で画像の形式 GRID_WINDOW_FORMAT を指定する。
layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(set = 0, binding = 0, GRID_WINDOW_FORMAT) uniform readonly image2D uPreviousGrid;
layout(set = 0, binding = 1, GRID_WINDOW_FORMAT) uniform writeonly image2D uCurrentGrid;

// binding 2 の定数は合計 64 バイト。Shift はこの格子の升目で数えた新しい原点と古い原点の差。
layout(std140, set = 0, binding = 2) uniform GridSimulationWindowConstants
{
    ivec2 Shift;
    uvec2 Resolution;
    vec4 InitialValue;
    vec4 BoundaryValue;
    uint bReset;
    // std140 の配列は要素ごとに 16 バイトを使うため、末尾の 12 バイトは個別に宣言する。
    uint Padding0;
    uint Padding1;
    uint Padding2;
} uWindow;

void main()
{
    uvec2 cell = gl_GlobalInvocationID.xy;
    if (any(greaterThanEqual(cell, uWindow.Resolution)))
    {
        return;
    }

    ivec2 p = ivec2(cell);
    if (uWindow.bReset != 0u)
    {
        imageStore(uCurrentGrid, p, uWindow.InitialValue);
        return;
    }

    // 0 <= p + Shift < Resolution を加算前に判定する。Shift が最小の整数でも符号を反転せずに済む。
    vec4 value = uWindow.BoundaryValue;
    if (all(greaterThanEqual(uWindow.Shift, -p)) &&
        all(lessThan(uWindow.Shift, ivec2(uWindow.Resolution) - p)))
    {
        ivec2 q = p + uWindow.Shift;
        value = imageLoad(uPreviousGrid, q);
    }
    imageStore(uCurrentGrid, p, value);
}

#endif
