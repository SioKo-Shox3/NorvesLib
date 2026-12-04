#version 450
#extension GL_GOOGLE_include_directive : require

// GBuffer と同じ頂点位置で撮影用の物の ID を描き直す。
// 入力は location 0〜2 の位置・法線・UV。出力は location 0 のインスタンス表の行番号。
// set 0 の binding 0 は描画定数、8 はインスタンス表、9 は描画情報、22 はメッシュ表。
#define OBJECT_ID_PASS
#include "Common/MegaGeometryVertex.glsl"
