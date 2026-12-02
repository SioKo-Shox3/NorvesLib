#version 450
// location 12 のインスタンス添字から撮影用 ID を引き、location 0 の R32F へ書く。
// set 0 の binding 13 は全画面の解決と共有する連番表。
layout(location = 12) flat in uint fragObjectInstanceIndex;
layout(std430, set = 0, binding = 13) readonly buffer ObjectIdLookup
{
    uint lookup[];
};

layout(location = 0) out float outObjectId;

void main()
{
    const uint wordCount = uint(lookup.length());
    if (wordCount < 4u)
    {
        discard;
    }

    const uint base = lookup[2];
    const uint count = lookup[3];
    const uint index = fragObjectInstanceIndex;
    if (index >= count || base >= wordCount || index >= wordCount - base)
    {
        discard;
    }

    const uint id = lookup[base + index];
    if (id == 0u)
    {
        discard;
    }
    outObjectId = float(id);
}
