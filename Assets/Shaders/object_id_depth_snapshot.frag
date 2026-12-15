// 撮影用 ID の深度照合に使う、可視バッファ解決直後の GBuffer 深度を保存する。
// 入力は set 0 の binding 0 の GBuffer.Depth、出力は location 0 の R32F の Capture.ObjectIdVisDepth。
#version 450

layout(set = 0, binding = 0) uniform sampler2D gbufferDepth;
layout(location = 0) out float outVisDepth;

void main()
{
    outVisDepth = texelFetch(gbufferDepth, ivec2(gl_FragCoord.xy), 0).r;
}
