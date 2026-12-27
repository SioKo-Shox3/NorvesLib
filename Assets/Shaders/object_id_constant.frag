// set 0 の binding 14 から描画の ID を受け取り、location 0 の RGBA32F に ID と書き込み済みの印を出す。
#version 450

layout(std140, set = 0, binding = 14) uniform ObjectIdData
{
    uvec4 objectId;
};

layout(location = 0) out vec4 outObjectId;

void main()
{
    if (objectId.x == 0u)
    {
        discard;
    }
    outObjectId = vec4(float(objectId.x), 0.0, 0.0, 1.0);
}
