#version 450

// 半解像度の8×8画素のタイルごとに、近景と遠景それぞれの最大CoC半径を求める。
// 後続のGatherWideはこの半径からぼけを集める範囲を決める。

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec2 outTileMax;

layout(set = 0, binding = 0) uniform sampler2D halfCoc;

layout(std140, set = 0, binding = 2) uniform DepthOfFieldParams
{
    mat4 inverseViewProjection;
    vec4 cameraPositionAndFocusDistance;
    vec4 cameraForwardAndCocScale;
    vec4 imageSizeAndLimits;
    vec4 bokehParams;
    vec4 halfSizeAndTiles;
} params;

const int TileSize = 8;

void main()
{
    ivec2 size = ivec2(params.halfSizeAndTiles.xy);
    ivec2 origin = ivec2(gl_FragCoord.xy) * TileSize;
    float nearRadius = 0.0;
    float farRadius = 0.0;
    for (int y = 0; y < TileSize; ++y)
    {
        for (int x = 0; x < TileSize; ++x)
        {
            ivec2 texel = origin + ivec2(x, y);
            if (texel.x >= size.x || texel.y >= size.y)
            {
                continue;
            }
            float coc = texelFetch(halfCoc, texel, 0).r;
            nearRadius = max(nearRadius, -coc);
            farRadius = max(farRadius, coc);
        }
    }
    outTileMax = vec2(nearRadius, farRadius);
}
