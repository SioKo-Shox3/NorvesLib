// CPU の Random/RandomHash.h と同じ式。式を変えるときは CPU と GLSL の両方を同時に変える。
// uint の演算だけで、shaderInt64 の無い機でも CPU と同じ値になる。
// NvHashPosition はセルの境界の数 ULP 以内だけ、除算の丸めの差で CPU と別のセルになりうる。
#ifndef NORVES_COMMON_HASH_GLSL
#define NORVES_COMMON_HASH_GLSL

uint NvHash32(uint v)
{
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

uint NvHashCombine(uint seed, uint value)
{
    return NvHash32(seed ^ (value + 0x9E3779B9u + (seed << 6u) + (seed >> 2u)));
}

uint NvHashCell(ivec3 cell, uint seed)
{
    uint h = NvHashCombine(seed, uint(cell.x));
    h = NvHashCombine(h, uint(cell.y));
    h = NvHashCombine(h, uint(cell.z));
    return h;
}

// [0,1)。上位 24bit × 2^-24。
float NvHashToUnit(uint x)
{
    return float(x >> 8u) * (1.0 / 16777216.0);
}

// 位置をセルの大きさで割って floor した整数のセルのハッシュ。cellSize は正。
uint NvHashPosition(vec3 position, float cellSize, uint seed)
{
    return NvHashCell(ivec3(floor(position / cellSize)), seed);
}

#endif // NORVES_COMMON_HASH_GLSL
