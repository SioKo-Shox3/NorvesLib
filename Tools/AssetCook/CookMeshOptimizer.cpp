#include "CookMeshOptimizer.h"

#include <meshoptimizer.h>

#include <algorithm>

namespace NorvesLib::Tools::AssetCook
{
    namespace
    {
        bool ValidateMesh(const float* positions,
                          size_t vertexCount,
                          size_t positionStrideBytes,
                          const uint32_t* indices,
                          size_t indexCount,
                          Core::Container::AnsiString& error)
        {
            if (positions == nullptr || indices == nullptr)
            {
                error = "CookMeshOptimizer: 頂点位置か索引が null です";
                return false;
            }
            if (vertexCount == 0 || indexCount == 0 || indexCount % 3 != 0)
            {
                error = "CookMeshOptimizer: 頂点数が 0 か、索引数が 3 の倍数ではありません";
                return false;
            }
            if (positionStrideBytes < sizeof(float) * 3 || positionStrideBytes % sizeof(float) != 0)
            {
                error = "CookMeshOptimizer: 頂点位置の stride が 12 バイト未満か 4 の倍数ではありません";
                return false;
            }
            for (size_t i = 0; i < indexCount; ++i)
            {
                if (indices[i] >= vertexCount)
                {
                    error = "CookMeshOptimizer: 索引が頂点数の範囲外です";
                    return false;
                }
            }
            return true;
        }
    }

    bool SimplifyMeshTriangles(const float* positions,
                               size_t vertexCount,
                               size_t positionStrideBytes,
                               const uint32_t* indices,
                               size_t indexCount,
                               const CookSimplifyParams& params,
                               CookSimplifyResult& outResult,
                               Core::Container::AnsiString& error)
    {
        outResult = CookSimplifyResult{};
        if (!ValidateMesh(positions, vertexCount, positionStrideBytes, indices, indexCount, error))
        {
            return false;
        }
        if (params.TargetIndexCount % 3 != 0 || params.TargetIndexCount > indexCount)
        {
            error = "CookMeshOptimizer: 目標の索引数が 3 の倍数ではないか、元の索引数を超えています";
            return false;
        }
        if (!params.VertexLock.empty() && params.VertexLock.size() != vertexCount)
        {
            error = "CookMeshOptimizer: 固定フラグの大きさが頂点数と合いません";
            return false;
        }
        if (!params.VertexProtect.empty() && params.VertexProtect.size() != vertexCount)
        {
            error = "CookMeshOptimizer: 継ぎ目の保護フラグの大きさが頂点数と合いません";
            return false;
        }
        if (params.AttributeCount > 32 || params.Attributes.size() != vertexCount * params.AttributeCount ||
            params.AttributeWeights.size() != params.AttributeCount)
        {
            error = "CookMeshOptimizer: 属性の数が 32 を超えるか、属性・重みの大きさが頂点数と合いません";
            return false;
        }

        outResult.Indices.assign(indexCount, 0u);
        // 固定と継ぎ目の保護は、どちらも 0 以外の値を対応するビットに変換して渡す。
        Core::Container::VariableArray<unsigned char> lockFlags;
        const unsigned char* lock = nullptr;
        if (!params.VertexLock.empty() || !params.VertexProtect.empty())
        {
            lockFlags.resize(vertexCount);
            for (size_t v = 0; v < vertexCount; ++v)
            {
                if (!params.VertexLock.empty() && params.VertexLock[v] != 0)
                {
                    lockFlags[v] |= meshopt_SimplifyVertex_Lock;
                }
                if (!params.VertexProtect.empty() && params.VertexProtect[v] != 0)
                {
                    lockFlags[v] |= meshopt_SimplifyVertex_Protect;
                }
            }
            lock = lockFlags.data();
        }
        const bool bHasAttributes = params.AttributeCount != 0;
        unsigned int options = 0;
        options |= params.bErrorAbsolute ? meshopt_SimplifyErrorAbsolute : 0u;
        options |= params.bPermissive ? meshopt_SimplifyPermissive : 0u;
        options |= params.bClampAttributeError ? meshopt_SimplifyErrorClamped : 0u;
        options |= params.bPrune ? meshopt_SimplifyPrune : 0u;
        float resultError = 0.0f;
        const size_t resultCount =
            meshopt_simplifyWithAttributes(outResult.Indices.data(),
                                           indices,
                                           indexCount,
                                           positions,
                                           vertexCount,
                                           positionStrideBytes,
                                           bHasAttributes ? params.Attributes.data() : nullptr,
                                           bHasAttributes ? params.AttributeCount * sizeof(float) : 0,
                                           bHasAttributes ? params.AttributeWeights.data() : nullptr,
                                           params.AttributeCount,
                                           lock,
                                           params.TargetIndexCount,
                                           params.TargetErrorRelative,
                                           options,
                                           &resultError);
        outResult.Indices.resize(resultCount);
        const float scale = meshopt_simplifyScale(positions, vertexCount, positionStrideBytes);
        if (params.bErrorAbsolute)
        {
            outResult.ErrorAbsolute = resultError;
            outResult.ErrorRelative = scale > 0.0f ? resultError / scale : 0.0f;
        }
        else
        {
            outResult.ErrorRelative = resultError;
            outResult.ErrorAbsolute = resultError * scale;
        }
        return true;
    }

    bool OptimizeVertexCacheTriangles(Core::Container::VariableArray<uint32_t>& indices,
                                      size_t vertexCount,
                                      Core::Container::AnsiString& error)
    {
        if (vertexCount == 0 || indices.empty() || indices.size() % 3 != 0)
        {
            error = "skinned_lod_invalid_cache_mesh";
            return false;
        }
        for (uint32_t index : indices)
        {
            if (index >= vertexCount)
            {
                error = "skinned_lod_invalid_cache_mesh";
                return false;
            }
        }
        meshopt_optimizeVertexCache(indices.data(), indices.data(), indices.size(), vertexCount);
        error.clear();
        return true;
    }

    bool OptimizeVertexFetchRemap(Core::Container::VariableArray<uint32_t>& indices,
                                  size_t vertexCount,
                                  Core::Container::VariableArray<uint32_t>& vertexSources,
                                  Core::Container::AnsiString& error)
    {
        if (vertexCount > UINT32_MAX || &indices == &vertexSources)
        {
            error = "頂点数を 32 ビット以内に収め、索引と頂点番号の対応表には別の配列を指定してください。";
            return false;
        }
        for (uint32_t index : indices)
        {
            if (index >= vertexCount)
            {
                error = "読み出し順を最適化する索引が頂点数の範囲外です。";
                return false;
            }
        }

        vertexSources.clear();
        if (!indices.empty())
        {
            Core::Container::VariableArray<uint32_t> remap(vertexCount);
            const size_t used = meshopt_optimizeVertexFetchRemap(remap.data(), indices.data(), indices.size(), vertexCount);
            vertexSources.resize(used);
            for (auto& index : indices)
            {
                vertexSources[remap[index]] = index;
                index = remap[index];
            }
        }
        error.clear();
        return true;
    }

    Core::Container::VariableArray<uint8_t> FindBoundaryVertices(const float* positions,
                                                                 size_t vertexCount,
                                                                 size_t positionStrideBytes,
                                                                 const uint32_t* indices,
                                                                 size_t indexCount)
    {
        Core::Container::VariableArray<uint8_t> boundary(vertexCount, 0);
        Core::Container::AnsiString unused;
        if (!ValidateMesh(positions, vertexCount, positionStrideBytes, indices, indexCount, unused))
        {
            return boundary;
        }

        // 位置が同じ頂点(UV の継ぎ目などで複製されたもの)を同じ頂点として辺を数える。
        Core::Container::VariableArray<uint32_t> remap(vertexCount, 0u);
        meshopt_generatePositionRemap(remap.data(), positions, vertexCount, positionStrideBytes);

        Core::Container::VariableArray<uint64_t> edges;
        edges.reserve(indexCount);
        for (size_t i = 0; i < indexCount; i += 3)
        {
            for (size_t e = 0; e < 3; ++e)
            {
                const uint32_t a = remap[indices[i + e]];
                const uint32_t b = remap[indices[i + (e + 1) % 3]];
                const uint32_t lo = std::min(a, b);
                const uint32_t hi = std::max(a, b);
                edges.push_back((static_cast<uint64_t>(lo) << 32) | hi);
            }
        }
        std::sort(edges.begin(), edges.end());

        Core::Container::VariableArray<uint8_t> boundaryByRemapped(vertexCount, 0);
        for (size_t i = 0; i < edges.size();)
        {
            size_t j = i + 1;
            while (j < edges.size() && edges[j] == edges[i])
            {
                ++j;
            }
            if (j - i == 1)
            {
                boundaryByRemapped[static_cast<uint32_t>(edges[i] >> 32)] = 1;
                boundaryByRemapped[static_cast<uint32_t>(edges[i] & 0xFFFFFFFFu)] = 1;
            }
            i = j;
        }

        for (size_t v = 0; v < vertexCount; ++v)
        {
            boundary[v] = boundaryByRemapped[remap[v]];
        }
        return boundary;
    }
}
