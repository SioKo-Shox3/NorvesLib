// 洞窟全体の符号付き距離と勾配、範囲、入口の向きを取得するための型を宣言する。
#pragma once

#include "CaveShapes.h"
#include "CaveSpec.h"

namespace NorvesLib::Tools::AssetCook
{
    struct CaveBounds
    {
        CaveVector3 Min;
        CaveVector3 Max;
    };

    struct CaveMouthFrame
    {
        CaveVector3 Position, Outward, Right, Up;
        double RadiusHorizontal, RadiusVertical;
    };

    class CaveSdf
    {
    public:
        // 読み取り済みの記述から必要な値を取り込む。失敗時は直前の形を保つ。
        [[nodiscard]] bool Build(const CaveSpec& spec, Core::Container::AnsiString& outError);

        // 構築後は複数のスレッドから同時に読める。空洞の内側は負、岩は正。
        CaveFieldSample Sample(const CaveVector3& p) const;
        double Evaluate(const CaveVector3& p) const;
        const CaveBounds& GetBounds() const;
        double GetSlopeLimit() const;
        Core::Container::Span<const CaveMouthFrame> GetMouths() const;

    private:
        struct Octave
        {
            double Amplitude, Wavelength;
            uint32_t Seed;
        };

        struct Sweep
        {
            Core::Container::VariableArray<CaveSweepPoint> Points;
            double FloorFlatness;
        };

        struct Room
        {
            CaveRoomShape Shape;
            CaveVector3 Center, HalfExtents;
            double CornerRadius, FloorY;
            double SinYaw, CosYaw;

            CaveFieldSample Sample(const CaveVector3& p, const CaveFieldSample& wall, const CaveFieldSample& floor) const;
        };

        void PrepareOffsets(const CaveSpec& spec);
        CaveFieldSample WallOffset(const CaveVector3& p) const;
        CaveFieldSample SampleCavity(const CaveVector3& p, const CaveFieldSample& wall,
                                     bool bIncludeMouths, bool bShift) const;

        CaveBounds m_Bounds;
        double m_Blend = 0.0;
        double m_SlopeLimit = 1.0;
        // 値が同じ面から勾配を選ぶために、調べる点をずらす幅。
        double m_ShiftLength = 0.0;
        double m_FloorScale = 0.0;
        Core::Container::VariableArray<Octave> m_Octaves;
        CaveStrataSpec m_Strata;
        uint32_t m_StrataSeed = 0;
        Core::Container::VariableArray<Sweep> m_Tunnels;
        Core::Container::VariableArray<Room> m_Rooms;
        Core::Container::VariableArray<Sweep> m_MouthSweeps;
        Core::Container::VariableArray<CaveMouthFrame> m_Mouths;
        Core::Container::VariableArray<Sweep> m_Pillars;
    };
} // namespace NorvesLib::Tools::AssetCook
