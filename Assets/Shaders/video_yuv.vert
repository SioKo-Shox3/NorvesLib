#version 450

layout(location = 0) out vec4 black;

void main()
{
    // 頂点バッファを使わず全画面を覆う。
    vec2 positions[3] = vec2[](
        vec2(-1.0, -1.0),
        vec2( 3.0, -1.0),
        vec2(-1.0,  3.0)
    );
    gl_Position = vec4(positions[gl_VertexIndex], 0.0, 1.0);

    // 黒だけを重ねるときは、開始インスタンス番号から不透明度を取り出す。
    black = vec4(0.0, 0.0, 0.0, intBitsToFloat(gl_InstanceIndex));
}
