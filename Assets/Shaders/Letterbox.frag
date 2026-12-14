#version 450

layout(location = 0) in vec2 fragUV;
layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0, std140) uniform LetterboxParams
{
    vec2 innerMin;
    vec2 innerMax;
    vec3 fadeColor;
    float fadeAmount;
} params;

void main()
{
    // 全画面三角形の UV を画素中心で評価し、整数画素に丸めた帯の境界と比較する。
    vec2 centerUV = fragUV + (vec2(0.5) - fract(gl_FragCoord.xy)) * fwidth(fragUV);
    bool inside = all(greaterThanEqual(centerUV, params.innerMin)) && all(lessThan(centerUV, params.innerMax));
    outColor = inside ? vec4(params.fadeColor, params.fadeAmount) : vec4(0.0, 0.0, 0.0, 1.0);
}
