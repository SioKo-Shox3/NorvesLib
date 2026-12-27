// スキンメッシュを GBuffer と同じ位置へ投影し、深度が一致する画素へ ID を書けるようにする。
// 入力 location 0/1/2 は位置・法線・UV。出力 gl_Position はクリップ座標。
// set 0 の binding 0 はカメラと頂点アニメ、8/9/10 は今のパレット・頂点・前のパレット、12 は風。
#version 450
#extension GL_GOOGLE_include_directive : require
#include "Common/SkinnedGBufferVertex.glsl"
