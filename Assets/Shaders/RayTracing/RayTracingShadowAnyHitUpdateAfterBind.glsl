// RT 影の切り抜きに部分束縛できる 16384 枠のテクスチャ表を使う入口。
#version 460
#define NORVES_RAY_ALPHA_TEXTURE_UPDATE_AFTER_BIND 1
#include "RayTracing/RayTracingShadowAnyHitMain.glsl"
