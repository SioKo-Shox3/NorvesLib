#version 450

// デバッグの線の重ね描き。シーンの深度を読まず、いつも上に描く。
// パイプラインのレイアウトは line.frag と同じ記述子セット（CameraUBO と sceneDepthTexture）だが、このシェーダーは使わない。
layout(location = 0) in vec4 outColor;
layout(location = 0) out vec4 fragColor;

void main()
{
    fragColor = outColor;
}
