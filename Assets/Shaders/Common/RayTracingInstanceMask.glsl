// レイトレーシングシーンの instance mask と、切り抜きビットを計算する式を FramePacket.h と一致させる。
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
// 切り抜きの全ビット。光線の cull mask には常に対応する切り抜きビットを足す。
// 不透明の flag は、切り抜きの構成で光線の mask が場面の切り抜きビットに掛かるときだけ外す。
// パストレーサーの cull mask は常に 0xff。
const uint RayTracingInstanceMaskMaskedAll = 0x38u;

// gl_RayFlagsOpaqueEXT と同じ値。この include は光線の拡張が無いシェーダーからも読める。
const uint RayTracingRayFlagOpaque = 1u;

uint RayTracingMaskedEquivalentBits(uint opaqueCullMask)
{
    return (opaqueCullMask & 0x07u) << 3u;
}

uint RayTracingCullMaskWithMaskedEquivalents(uint opaqueCullMask)
{
    return opaqueCullMask | RayTracingMaskedEquivalentBits(opaqueCullMask);
}

// 光線の mask が、切り抜きの構成で撃つ場面の切り抜きビット（activeMaskedBits）に掛かるときだけ不透明の flag を外す。
// 従来構成で撃つフレームは activeMaskedBits = 0 を渡すので、flag は変わらない。
uint RayTracingRayFlagsForMasked(uint rayFlags, uint cullMask, uint activeMaskedBits)
{
    return (cullMask & activeMaskedBits & RayTracingInstanceMaskMaskedAll) != 0u
        ? (rayFlags & ~RayTracingRayFlagOpaque) : rayFlags;
}

// 新しいコードは RayTracingCullMaskWithMaskedEquivalents と RayTracingRayFlagsForMasked を使う。
uint RayTracingCullMaskWithMasked(uint opaqueCullMask, bool bSceneHasMasked)
{
    return bSceneHasMasked ? opaqueCullMask | ((opaqueCullMask & 0x07u) << 3u) : opaqueCullMask;
}

// 新しいコードは RayTracingCullMaskWithMaskedEquivalents と RayTracingRayFlagsForMasked を使う。
bool RayTracingCullMaskHasMasked(uint cullMask)
{
    return (cullMask & RayTracingInstanceMaskMaskedAll) != 0u;
}

#endif
