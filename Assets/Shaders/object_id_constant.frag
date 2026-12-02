// set 0 の binding 14 から描画の ID を受け取り、location 0 の R32F に書く。ID 0 は書かない。
#version 450

layout(std140, set = 0, binding = 14) uniform ObjectIdData
{
    uvec4 objectId;
};

layout(location = 0) out float outObjectId;

void main()
{
    if (objectId.x == 0u)
    {
        discard;
    }
    outObjectId = float(objectId.x);
}
