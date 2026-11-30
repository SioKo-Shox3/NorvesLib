// CPU の Random/RandomHash.h と同じ式。式を変えるときは CPU と GLSL の両方を同時に変える。
// uint の演算だけで、shaderInt64 の無い機でも CPU と同じ値になる。
// NvHashPosition は CPU と同じ手順の整数演算で、入力のビット列が同じなら同じセルを求める。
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

// 座標とセルの大きさのビット列から正確な商を切り下げ、int32 の範囲に収める。
int NvFloorToCell(float coordinate, float cellSize)
{
    uint pb = floatBitsToUint(coordinate);
    uint cb = floatBitsToUint(cellSize);
    uint ce = (cb >> 23u) & 0xFFu;
    if ((cb >> 31u) != 0u || ce == 0u || ce == 0xFFu)
    {
        return 0;
    }

    uint pe = (pb >> 23u) & 0xFFu;
    bool negative = (pb >> 31u) != 0u;
    if (pe == 0u)
    {
        return 0;
    }
    if (pe == 0xFFu)
    {
        if ((pb & 0x7FFFFFu) != 0u)
        {
            return 0;
        }
        return negative ? int(0x80000000u) : 0x7FFFFFFF;
    }

    uint pm = (pb & 0x7FFFFFu) | 0x800000u;
    uint cm = (cb & 0x7FFFFFu) | 0x800000u;
    uint q = 0u;
    bool inexact = true;
    bool saturated = false;
    if (pe >= ce)
    {
        uint d = pe - ce;
        if (d >= 32u)
        {
            saturated = true;
        }
        else
        {
            // 仮数同士の商に、指数差の分だけ二進の桁を足す。
            q = pm / cm;
            uint r = pm - q * cm;
            for (uint i = 0u; i < d; ++i)
            {
                r <<= 1u;
                q <<= 1u;
                if (r >= cm)
                {
                    r -= cm;
                    q |= 1u;
                }
            }
            inexact = (r != 0u);
        }
    }

    if (!negative)
    {
        return saturated || q > 0x7FFFFFFFu ? 0x7FFFFFFF : int(q);
    }
    if (saturated || q >= 0x80000000u)
    {
        return int(0x80000000u);
    }

    uint mag = q + (inexact ? 1u : 0u);
    return int(0u - mag);
}

// 各成分を NvFloorToCell で整数セルへ変換してハッシュする。
uint NvHashPosition(vec3 position, float cellSize, uint seed)
{
    return NvHashCell(ivec3(
        NvFloorToCell(position.x, cellSize),
        NvFloorToCell(position.y, cellSize),
        NvFloorToCell(position.z, cellSize)), seed);
}

#endif // NORVES_COMMON_HASH_GLSL
