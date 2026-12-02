// レイトレーシングシーンのinstance mask。FramePacket.hのRayTracingInstanceMask*と一致させる。
#ifndef RAY_TRACING_INSTANCE_MASK_GLSL
#define RAY_TRACING_INSTANCE_MASK_GLSL

// 影を落とす不透明物体。RTGI・DDGI・RTの影・パストレーサーの全光線が調べる。
const uint RayTracingInstanceMaskShadowCaster = 0x01u;
// 影を落とさない不透明物体。パストレーサーの全光線と、
// SetRTGINonShadowCasterOcclusion が有効なときの RTGI の拡散光線だけが調べる。
const uint RayTracingInstanceMaskNonShadowCaster = 0x02u;
// 空の遮蔽マップが受け持つ不透明な樹冠。RTの影とパストレーサーの全光線だけが調べる。
// 0x02 を立てないのは、SetRTGINonShadowCasterOcclusion が有効なときの RTGI の拡散光線（0x03）にも当てないため。
const uint RayTracingInstanceMaskSkyMapProxy = 0x04u;

// 影を落とす切り抜き物体。対応する不透明ビット（0x01）と同じ光線が調べる。
const uint RayTracingInstanceMaskMaskedShadowCaster = 0x08u;
// 影を落とさない切り抜き物体。対応する不透明ビット（0x02）と同じ光線が調べる。
const uint RayTracingInstanceMaskMaskedNonShadowCaster = 0x10u;
// 空の遮蔽マップが受け持つ切り抜きの樹冠。対応する不透明ビット（0x04）と同じ光線が調べる。
const uint RayTracingInstanceMaskMaskedSkyMapProxy = 0x20u;
// 切り抜きの全ビット。パストレーサーは常に 0xff を使い、場面に切り抜きがある場合だけ
// gl_RayFlagsOpaqueEXT を外す。ほかの光線は場面に切り抜きがある場合だけ対応するビットを足し、
// そのマスクに切り抜きビットが入る場合だけ同フラグを外す。交差のアルファは rayQuery の
// 候補ループか any-hit で判定する。
const uint RayTracingInstanceMaskMaskedAll = 0x38u;

uint RayTracingCullMaskWithMasked(uint opaqueCullMask, bool bSceneHasMasked)
{
    return bSceneHasMasked ? opaqueCullMask | ((opaqueCullMask & 0x07u) << 3u) : opaqueCullMask;
}

bool RayTracingCullMaskHasMasked(uint cullMask)
{
    return (cullMask & RayTracingInstanceMaskMaskedAll) != 0u;
}

#endif
