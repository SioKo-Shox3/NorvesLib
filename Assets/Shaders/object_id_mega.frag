#version 450
// 撮影用の物の ID を、入力 location 0 の MegaGeometry インスタンス表の行番号から引く。
// set 1 の binding 0 は連番表。出力 location 0 の RGBA32F に ID と書き込み済みの印を出す。

layout(location = 0) flat in uint fragMegaSceneRow;
layout(std430, set = 1, binding = 0) readonly buffer ObjectIdLookup
{
    uint lookup[];
};

layout(location = 0) out vec4 outObjectId;

void main()
{
    const uint wordCount = uint(lookup.length());
    if (wordCount < 2u)
    {
        discard;
    }

    const uint base = lookup[0];
    const uint count = lookup[1];
    if (fragMegaSceneRow >= count || base >= wordCount || fragMegaSceneRow >= wordCount - base)
    {
        discard;
    }

    const uint id = lookup[base + fragMegaSceneRow];
    if (id == 0u)
    {
        discard;
    }
    outObjectId = vec4(float(id), 0.0, 0.0, 1.0);
}
