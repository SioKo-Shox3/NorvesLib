#pragma once

#include "Vegetation/GrassField.h"
#include "Vegetation/VegetationState.h"
#include "Math/MatrixUtils.h"

namespace NorvesLib::Core::Vegetation
{
    struct GrassVegetationApplySettings
    {
        uint32_t MaxChunksPerFrame = 8; // 仮。0 は上限なし。
        bool bHiddenChunksFirst = true;
    };

    struct GrassVegetationView
    {
        Math::ClipSpaceFrustumPlanes Frustum; // 正規化済みで内側が正。
        Math::Vector3 CameraPosition;
        float MinY; // 草のある高さの範囲。
        float MaxY;
    };

    /** @brief GameThread 専用。場と植生の状態を借用し、焼いた画素に現在の草の割合を掛けて反映する。 */
    class GrassVegetationApplier
    {
    public:
        GrassVegetationApplier(GrassField& field, const VegetationState& state);
        GrassVegetationApplier(const GrassVegetationApplier&) = delete;
        GrassVegetationApplier& operator=(const GrassVegetationApplier&) = delete;
        GrassVegetationApplier(GrassVegetationApplier&&) = delete;
        GrassVegetationApplier& operator=(GrassVegetationApplier&&) = delete;

        /** @brief 焼いた画素を複製して直ちに反映する。重複は最後を採り、不正な指定があれば何も変えない。 */
        bool SetBakedChunks(Container::Span<const GrassChunkUpdate> updates);
        /** @brief 草の割合が変わった範囲を集め、反映待ちがあれば true を返す。 */
        bool CollectPending();
        /** @brief 今の組から上限まで処理し、場を変更したときだけ true を返す。 */
        bool ApplyPending(const GrassVegetationApplySettings& settings, const GrassVegetationView* pView);

    private:
        struct BakedChunk
        {
            GrassChunkCoord Coord;
            Container::VariableArray<uint8_t> LayerA;
            Container::VariableArray<uint8_t> LayerB;
            bool bModified = false; // 場の画素が控えと違う。密度が 0 になって消えた場合も含む。
        };

        void Queue(BakedChunk& chunk);
        void QueueOverlapping(VegetationChunkCoord coord);
        bool ApplyBatch(Container::Span<BakedChunk*> chunks, bool& bChanged);

        GrassField& m_Field;
        const VegetationState& m_State;
        VegetationChangeCursor m_Cursor;
        Container::UnorderedMap<uint64_t, BakedChunk> m_Baked;
        // 再ハッシュで要素の番地は変わらない。控えを消す前に両方の組から外す。
        Container::UnorderedSet<BakedChunk*> m_Current;
        Container::UnorderedSet<BakedChunk*> m_Next;
    };
} // namespace NorvesLib::Core::Vegetation
