// GPU の粒と画面・世界の板が共有する連番画像の再生と色付け。
#ifndef NORVES_PARTICLE_FLIPBOOK_GLSL
#define NORVES_PARTICLE_FLIPBOOK_GLSL

// ParticleFlipbook.h の GpuParticleFlipbookParams と同じ std140 の並び。
struct ParticleFlipbookParams
{
    uvec4 grid;
    uvec4 mode;
    vec4 playback;
    vec4 motionScale;
    vec4 scatterColorLight;
    vec4 sunDirection;
    vec4 sunIlluminance;
    vec4 ambientRadianceIbl;
    vec4 colorKeys[8];
};

const uint kParticleFlipbookColorOpacity = 0u;
const uint kParticleFlipbookHold = 0u;
const uint kParticleFlipbookMotion = 2u;

bool ParticleFlipbookEnabled(ParticleFlipbookParams params)
{
    return params.grid.z != 0u;
}

struct ParticleFlipbookFrames
{
    uint current;
    uint next;
    float blend;
};

ParticleFlipbookFrames ParticleFlipbookResolveFrames(ParticleFlipbookParams params, float age, float lifetime)
{
    uint count = params.grid.z;
    if (count == 0u || age < 0.0 || isnan(age) || isinf(age))
    {
        return ParticleFlipbookFrames(0u, 0u, 0.0);
    }

    float fps = params.playback.x;
    bool loop = params.mode.z != 0u;
    float progress = fps > 0.0 ? age * fps : (lifetime > 0.0 ? age / lifetime * float(count) : 0.0);
    if (isnan(progress) || isinf(progress))
    {
        uint end = loop ? 0u : count - 1u;
        return ParticleFlipbookFrames(end, end, 0.0);
    }

    // CPU と同様、進みの整数部に開始コマを足す。浮動小数点の剰余では長時間の再生で誤差が出る。
    uint start = params.grid.w;
    uint current;
    if (loop)
    {
        float steps = floor(progress);
        uint scale = 1u;
        // 32 ビットを超える単精度の整数は下位 8 ビットが 0 なので、256 で割っても端数が出ない。
        // コマ数は最大 4096 なので、剰余を取った後の積は 32 ビットに収まる。
        while (steps >= 4294967296.0)
        {
            steps /= 256.0;
            scale = (scale * 256u) % count;
        }
        current = (start + (uint(steps) % count) * scale) % count;
    }
    else
    {
        current = min(start + uint(min(progress, float(count - 1u))), count - 1u);
    }
    uint next = loop ? (current + 1u) % count : min(current + 1u, count - 1u);
    // 寿命で 1 周する場合は、消える直前に最初のコマを混ぜない。
    if (fps == 0.0 && progress >= float(count - 1u))
    {
        next = current;
    }
    float blend = params.mode.y == kParticleFlipbookHold || current == next ? 0.0 : fract(progress);
    return ParticleFlipbookFrames(current, next, blend);
}

// 呼び手が分岐や破棄の前に求めたコマ内の微分から、画像ごとにミップ段と内側の余白を決める。
struct ParticleFlipbookFilter
{
    float lod;
    vec2 inset;
};

ParticleFlipbookFilter ParticleFlipbookMakeFilter(sampler2D atlas, uvec2 grid, vec2 cellDx, vec2 cellDy)
{
    vec2 cellSize = vec2(textureSize(atlas, 0)) / vec2(grid);
    float footprint = max(length(cellDx * cellSize), length(cellDy * cellSize));
    float maxLod = floor(log2(max(1.0, min(cellSize.x, cellSize.y))));
    float lod = min(log2(max(1.0, footprint)), min(maxLod, float(textureQueryLevels(atlas) - 1)));
    // 三線形補間で使う粗い段の半画素を、コマ内の座標に換算する。
    vec2 coarseSize = vec2(textureSize(atlas, int(ceil(lod))));
    return ParticleFlipbookFilter(lod, min(0.5 * vec2(grid) / coarseSize, vec2(0.5)));
}

vec4 ParticleFlipbookSampleCell(sampler2D atlas, uvec2 grid, uint index, vec2 cellUV,
                                ParticleFlipbookFilter sampling)
{
    // 左上を原点とし、右へ進んでから次の行へ移る。動きの補正後も隣のコマを読まない。
    uvec2 cell = uvec2(index % grid.x, index / grid.x);
    vec2 uv = clamp(cellUV, sampling.inset, 1.0 - sampling.inset);
    return textureLod(atlas, (vec2(cell) + uv) / vec2(grid), sampling.lod);
}

vec4 ParticleFlipbookSample(sampler2D image, sampler2D motion, ParticleFlipbookParams params,
                            vec2 cellUV, vec2 cellDx, vec2 cellDy, float age, float lifetime)
{
    if (!ParticleFlipbookEnabled(params))
    {
        return vec4(0.0);
    }
    ParticleFlipbookFrames frames = ParticleFlipbookResolveFrames(params, age, lifetime);
    uvec2 grid = params.grid.xy;
    ParticleFlipbookFilter sampling = ParticleFlipbookMakeFilter(image, grid, cellDx, cellDy);
    if (frames.blend == 0.0)
    {
        return ParticleFlipbookSampleCell(image, grid, frames.current, cellUV, sampling);
    }

    vec2 movement = vec2(0.0);
    if (params.mode.y == kParticleFlipbookMotion)
    {
        // 今のコマから次のコマへの移動。右と下が正で、各成分の 128 が静止を表す。
        ParticleFlipbookFilter motionFilter = ParticleFlipbookMakeFilter(motion, grid, cellDx, cellDy);
        vec2 rg = ParticleFlipbookSampleCell(motion, grid, frames.current, cellUV, motionFilter).rg;
        movement = clamp((rg * 255.0 - 128.0) / 127.0, -1.0, 1.0) * params.motionScale.xy;
    }
    vec4 a = ParticleFlipbookSampleCell(image, grid, frames.current, cellUV - movement * frames.blend, sampling);
    vec4 b = ParticleFlipbookSampleCell(image, grid, frames.next, cellUV + movement * (1.0 - frames.blend), sampling);
    if (params.mode.x == kParticleFlipbookColorOpacity)
    {
        // 透明な部分の色が混ざらないよう、補間の間だけアルファを掛けておく。
        a.rgb *= a.a;
        b.rgb *= b.a;
        vec4 result = mix(a, b, frames.blend);
        result.rgb = result.a > 0.0 ? result.rgb / result.a : vec3(0.0);
        return result;
    }
    return mix(a, b, frames.blend);
}

vec3 ParticleFlipbookTemperatureColor(ParticleFlipbookParams params, float temperature)
{
    uint count = min(params.mode.w, 8u);
    if (count == 0u)
    {
        return vec3(0.0);
    }
    vec4 left = params.colorKeys[0];
    if (temperature <= left.w)
    {
        return left.rgb;
    }
    for (uint i = 1u; i < count; ++i)
    {
        vec4 right = params.colorKeys[i];
        if (temperature <= right.w)
        {
            return mix(left.rgb, right.rgb, (temperature - left.w) / (right.w - left.w));
        }
        left = right;
    }
    return left.rgb;
}

// VolumetricsCommon.glsl と同じ位相関数。光の進行方向と粒からカメラへの方向の余弦を使う。
float ParticleFlipbookHenyeyGreensteinPhase(float cosine, float anisotropy)
{
    float denominator = max(1.0 + anisotropy * anisotropy - 2.0 * anisotropy * cosine, 1.0e-4);
    return (1.0 - anisotropy * anisotropy) / (12.5663706 * pow(denominator, 1.5));
}

// toCamera は粒からカメラへの単位方向。戻り値は被覆率を掛ける前の色と被覆率。
vec4 ParticleFlipbookShade(ParticleFlipbookParams params, vec4 sampled, vec3 toCamera, vec3 ambientRadiance)
{
    if (params.mode.x == kParticleFlipbookColorOpacity)
    {
        return sampled;
    }
    // 一様な煙の単散乱では、光路に沿った積分は源の明るさと被覆率の積になる。
    // 散乱と発光を足した後、呼び手が被覆率を一度だけ掛ける。
    float coverage = 1.0 - exp(-sampled.r * params.playback.y);
    float cosine = clamp(dot(params.sunDirection.xyz, toCamera), -1.0, 1.0);
    float phase = ParticleFlipbookHenyeyGreensteinPhase(cosine, params.playback.w);
    vec3 scatter = params.scatterColorLight.rgb * params.scatterColorLight.w *
                   (params.sunIlluminance.rgb * phase + ambientRadiance);
    vec3 emission = ParticleFlipbookTemperatureColor(params, sampled.g) * params.playback.z;
    return vec4(scatter + emission, coverage);
}

vec2 ParticleFlipbookEquirectangularUV(vec3 direction)
{
    vec2 uv = vec2(atan(direction.z, direction.x), asin(clamp(-direction.y, -1.0, 1.0)));
    uv *= vec2(0.15915494, 0.31830989);
    return uv + 0.5;
}

vec3 ParticleFlipbookAmbientRadiance(ParticleFlipbookParams params, sampler2D irradianceTexture, vec3 direction)
{
    if (params.ambientRadianceIbl.w > 0.0)
    {
        vec2 uv = ParticleFlipbookEquirectangularUV(direction);
        return textureLod(irradianceTexture, uv, 0.0).rgb / 3.14159265 * params.ambientRadianceIbl.w;
    }
    return params.ambientRadianceIbl.rgb;
}

#endif
