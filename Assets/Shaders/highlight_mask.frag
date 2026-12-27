// 必要に応じてシーンの深度で遮蔽を判定し、対象のタグを R8 のマスクに書く。
#version 450
#extension GL_GOOGLE_include_directive : require

#include "Common/DepthConvention.glsl"

layout(std140, set = 0, binding = 0) uniform HighlightMaskData
{
    mat4 view;
    mat4 projection;
    vec4 vertexAnimInstanceParams;
    vec4 vertexAnimTime;
    vec4 vertexAnimMaterial0;
    vec4 vertexAnimMaterial1;
    vec4 windA;
    vec4 windB;
    float tagValue;
    float compareSceneDepth;
    vec2 jitterDirection;
} mask;

layout(set = 0, binding = 1) uniform sampler2D sceneDepth;
layout(location = 0) flat in float inTagValue;
layout(location = 0) out vec4 outMask;

void main()
{
    float z = gl_FragCoord.z;
    float slope = fwidth(z);
    if (mask.compareSceneDepth == 1.0)
    {
        // ジッタでシーンの深度は最大半画素ずれる。ずれを挟む画素の最も奥と比べると、
        // 斜面や同じ物の中の段差でも自分の面に隠れにくい。
        ivec2 pixel = ivec2(gl_FragCoord.xy);
        ivec2 lastPixel = textureSize(sceneDepth, 0) - 1;
        ivec2 neighbor = clamp(pixel + ivec2(mask.jitterDirection), ivec2(0), lastPixel);
        float farthest = FarthestDepth(texelFetch(sceneDepth, pixel, 0).r,
                                       texelFetch(sceneDepth, ivec2(neighbor.x, pixel.y), 0).r);
        farthest = FarthestDepth(farthest, texelFetch(sceneDepth, ivec2(pixel.x, neighbor.y), 0).r);
        farthest = FarthestDepth(farthest, texelFetch(sceneDepth, neighbor, 0).r);

        // 傾きだけでは壁の後ろにある幅 1 画素未満の急な側面が残るので、写っている深度の差を上限にする。
        float minDepth = 1.0;
        float maxDepth = 0.0;
        for (int y = -1; y <= 1; ++y)
        {
            for (int x = -1; x <= 1; ++x)
            {
                ivec2 samplePixel = clamp(pixel + ivec2(x, y), ivec2(0), lastPixel);
                float depth = texelFetch(sceneDepth, samplePixel, 0).r;
                minDepth = min(minDepth, depth);
                maxDepth = max(maxDepth, depth);
            }
        }
        float spread = maxDepth - minDepth;
        // 保存された深度の丸め誤差の分を足す。
        float nearDepth = DepthTowardNear(z, min(slope, spread) + z * 4.76837158e-7);
        if (IsCloserDepth(farthest, nearDepth))
        {
            discard;
        }
    }

    outMask = vec4(inTagValue, 0.0, 0.0, 0.0);
}
