// レイトレーシングシーンの instance mask と、切り抜きビットを計算する式を FramePacket.h と一致させる。
#ifndef RAY_TRACING_INSTANCE_MASK_GLSL
#define RAY_TRACING_INSTANCE_MASK_GLSL

// 影を落とす不透明物体。RT の影・RTGI・DDGI・パストレーサーの各パスの全光線が調べる。
const uint RayTracingInstanceMaskShadowCaster = 0x01u;
// 影を落とさない不透明物体。パストレーサーの全光線と、
// SetRTGINonShadowCasterOcclusion が有効なときの RTGI の拡散光線だけが調べる。
const uint RayTracingInstanceMaskNonShadowCaster = 0x02u;
// 空の遮蔽マップが受け持つ不透明な樹冠。RT の影とパストレーサーの全光線だけが調べる。
// RTGI の拡散光線が影を落とさない物体も調べる設定でも、樹冠はその対象外。
const uint RayTracingInstanceMaskSkyMapProxy = 0x04u;

// 影を落とす切り抜き物体。対応する不透明ビット（0x01）と同じ光線が調べる。
const uint RayTracingInstanceMaskMaskedShadowCaster = 0x08u;
// 影を落とさない切り抜き物体。対応する不透明ビット（0x02）と同じ光線が調べる。
const uint RayTracingInstanceMaskMaskedNonShadowCaster = 0x10u;
// 空の遮蔽マップが受け持つ切り抜きの樹冠。対応する不透明ビット（0x04）と同じ光線が調べる。
const uint RayTracingInstanceMaskMaskedSkyMapProxy = 0x20u;
// 切り抜きの全ビット。
const uint RayTracingInstanceMaskMaskedAll = 0x38u;

// gl_RayFlagsOpaqueEXT と同じ値。この include は光線の拡張が無いシェーダーからも読める。
const uint RayTracingRayFlagOpaque = 1u;

// 光線の cull mask の不透明ビットに対応する切り抜きビット（0x01→0x08、0x02→0x10、0x04→0x20）を返す。
uint RayTracingMaskedEquivalentBits(uint opaqueCullMask)
{
    return (opaqueCullMask & 0x07u) << 3u;
}

// どちらの構成でも光線の cull mask に、同じ意味の切り抜きビットを足す。
// パストレーサーの cull mask は、すべてのビットを含む 0xff のまま。
uint RayTracingCullMaskWithMaskedEquivalents(uint opaqueCullMask)
{
    return opaqueCullMask | RayTracingMaskedEquivalentBits(opaqueCullMask);
}

// 切り抜き構成で撃つフレームに、光線の cull mask が場面の切り抜きビットに掛かるときだけ不透明フラグを外す。
// パスの全光線に重なりが無いフレームでは、RT の影・RTGI・DDGI は切り抜き用の配列と any-hit を持たない従来構成で撃つ。
// 従来構成では RT の影が activeMaskedBits に 0 を渡し、RTGI・DDGI はこの関数を呼ばずに不透明フラグを保つ。
uint RayTracingRayFlagsForMasked(uint rayFlags, uint cullMask, uint activeMaskedBits)
{
    return (cullMask & activeMaskedBits & RayTracingInstanceMaskMaskedAll) != 0u
        ? (rayFlags & ~RayTracingRayFlagOpaque) : rayFlags;
}

#endif
