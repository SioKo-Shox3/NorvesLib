#version 450
#extension GL_GOOGLE_include_directive : require

// GBuffer の頂点を変換する。入力は location 0〜2、出力は location 0〜9。
// set 0 の binding 0、8、9、22 から描画定数とインスタンス・描画・メッシュの表を読む。
#include "Common/MegaGeometryVertex.glsl"
