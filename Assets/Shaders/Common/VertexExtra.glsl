// 第 2 頂点ストリームの属性と、頂点シェーダーから断片シェーダーへ渡す値を定義する。
#ifndef NORVES_VERTEX_EXTRA_GLSL
#define NORVES_VERTEX_EXTRA_GLSL

#ifdef NORVES_VERTEX_EXTRA_FRAGMENT
#define NORVES_EXTRA_VARYING in
#else
// MeshVertexExtra（binding 1、16 バイト）。色はリニアのまま受け取る。
layout(location = 3) in vec4 inTangent;  // half4、オフセット 0
layout(location = 4) in vec4 inColor0;   // RGBA8 UNORM、オフセット 8
layout(location = 5) in vec2 inTexCoord1; // half2、オフセット 12
#define NORVES_EXTRA_VARYING out
#endif

layout(location = 13) NORVES_EXTRA_VARYING vec4 fragWorldTangent;
layout(location = 14) NORVES_EXTRA_VARYING vec4 fragColor0;
layout(location = 15) NORVES_EXTRA_VARYING vec2 fragTexCoord1;
#undef NORVES_EXTRA_VARYING

// w が 0 の頂点や、変形・補間で方向が失われた断片には接線がない。
bool HasVertexTangent(vec4 tangent)
{
    return abs(tangent.w) > 0.5 && dot(tangent.xyz, tangent.xyz) > 1e-8;
}

#ifndef NORVES_VERTEX_EXTRA_FRAGMENT
void WriteVertexExtra(mat3 world, vec3 localTangent)
{
    fragWorldTangent = HasVertexTangent(inTangent) ? vec4(world * localTangent, inTangent.w) : vec4(0.0);
    fragColor0 = inColor0;
    fragTexCoord1 = inTexCoord1;
}
#endif

#endif
