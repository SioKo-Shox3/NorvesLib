#version 450
// GBuffer と同じ位置を計算し、撮影用 ID を引くインスタンスの添字を渡す。
#extension GL_GOOGLE_include_directive : require
#define OBJECT_ID_PASS
#include "Common/GBufferVertex.glsl"
