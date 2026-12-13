// 第 2 頂点ストリームの属性と、頂点シェーダーから断片シェーダーへ渡す値を定義する。
#ifndef NORVES_VERTEX_EXTRA_GLSL
#define NORVES_VERTEX_EXTRA_GLSL

#ifndef NORVES_VERTEX_EXTRA_FRAGMENT
// MeshVertexExtra（binding 1、16 バイト）。色はリニアのまま受け取る。
layout(location = 3) in vec4 inTangent;  // half4、オフセット 0
layout(location = 4) in vec4 inColor0;   // RGBA8 UNORM、オフセット 8
layout(location = 5) in vec2 inTexCoord1; // half2、オフセット 12
#endif

#ifdef NORVES_VERTEX_EXTRA_INPUT_ONLY
struct VertexExtra
{
    vec4 tangent;
    vec4 color0;
    vec2 texCoord1;
};

VertexExtra ReadVertexExtra()
{
    return VertexExtra(inTangent, inColor0, inTexCoord1);
}
#else
#ifdef NORVES_VERTEX_EXTRA_FRAGMENT
#define NORVES_EXTRA_VARYING in
#else
#define NORVES_EXTRA_VARYING out
#endif

layout(location = 13) NORVES_EXTRA_VARYING vec4 fragWorldTangent;
layout(location = 14) NORVES_EXTRA_VARYING vec4 fragColor0;
layout(location = 15) NORVES_EXTRA_VARYING vec2 fragTexCoord1;
#undef NORVES_EXTRA_VARYING
#endif

// w が 0 の頂点や、変形・補間で方向が失われた断片には接線がない。
bool HasVertexTangent(vec4 tangent)
{
    return abs(tangent.w) > 0.5 && dot(tangent.xyz, tangent.xyz) > 1e-8;
}

#ifdef NORVES_VERTEX_EXTRA_FRAGMENT
mat3 BuildVertexTangentFrame(vec3 frontNormal, vec4 worldTangent, bool bFrontFacing)
{
    vec3 Nf = normalize(frontNormal);
    vec3 Tv = normalize(worldTangent.xyz);
    // 保存時の cross(N, T) * w は v が減る向き。エンジンの B は +∂P/∂v なので符号を反転する。
    vec3 Bv = -cross(Nf, Tv) * (worldTangent.w < 0.0 ? -1.0 : 1.0);
    // 裏面では余接フレームと同じく N だけを反転する。
    return mat3(Tv, Bv, bFrontFacing ? Nf : -Nf);
}
#else
vec4 TransformVertexTangent(mat3 world, vec3 localTangent, vec4 inputTangent)
{
    if (!HasVertexTangent(inputTangent))
    {
        return vec4(0.0);
    }

    // 小さな縮尺でも接線を保つため、変換後は正規化できる長さかどうかだけを判定する。
    vec3 worldTangent = world * localTangent;
    float lengthSquared = dot(worldTangent, worldTangent);
    if (!(lengthSquared > 1e-30) || isinf(lengthSquared))
    {
        return vec4(0.0);
    }
    return vec4(normalize(worldTangent), inputTangent.w);
}

#ifndef NORVES_VERTEX_EXTRA_INPUT_ONLY
void WriteVertexExtra(mat3 world, vec3 localTangent)
{
    fragWorldTangent = TransformVertexTangent(world, localTangent, inTangent);
    fragColor0 = inColor0;
    fragTexCoord1 = inTexCoord1;
}
#endif
#endif

#endif
