#pragma once

#include "AI/Scent/ScentTrail.h"

namespace NorvesLib::Modules::AI
{
    /// XZ 平面で見つけた最寄り点と、その点に対応する経路上の情報。
    struct ScentQueryResult
    {
        bool bValid = false;
        float S = 0.0f;
        Math::Vector3 NearestPoint;
        Math::Vector3 Tangent;
        float LateralDistance = 0.0f;
        float RemainingLength = 0.0f;
        float Strength = 0.0f;
        ScentTrailId TrailId = kInvalidScentTrailId;
    };

    /// 表示する前後の弧長と、表示用折れ線に許すずれと線分数。
    struct ScentWindowSettings
    {
        float Behind = 5.0f;
        float Ahead = 40.0f;
        float MaxChordError = 0.1f;
        uint32_t MaxSegments = 64;
    };

    /// ヒントの前後を探索する弧長の上限（メートル）。
    inline constexpr float kScentQueryMaxJump = 5.0f;

    /// 匂いの痕跡の登録と照会を行う。GameThread 専用で、スレッド安全ではない。
    class ScentTrailService
    {
    public:
        /// 完成した点列を登録し、新しい ID を返す。登録できなければ無効な ID を返す。
        ScentTrailId AddTrail(ScentTrail&& trail);
        /// 指定した痕跡を削除できたら true を返す。
        bool RemoveTrail(ScentTrailId trailId);
        /// 登録をすべて解除する。払い出した ID は再利用しない。
        void Clear();
        /// 指定した痕跡を返す。登録や削除でポインタは無効になることがある。
        const ScentTrail* FindTrail(ScentTrailId trailId) const;
        /// 指定した作成元の最初の痕跡を返す。作成元がない場合は無効な ID を返す。
        ScentTrailId FindTrailBySource(uint64_t sourceObjectId) const;
        /// 指定した痕跡を照会の対象にするかを切り替える。
        bool SetTrailActive(ScentTrailId trailId, bool active);
        /// 非アクティブな痕跡も含めた登録数を返す。
        uint32_t GetTrailCount() const;
        /// 登録順の痕跡を返す。範囲外なら nullptr を返す。
        const ScentTrail* GetTrailAt(uint32_t index) const;

        /// XZ 平面で最寄り点を探す。有限のヒントは探索をその弧長の前後に制限する。
        ScentQueryResult Query(ScentTrailId trailId, const Math::Vector3& position, float hintS, float maxLateral) const;
        /// アクティブな痕跡から XZ 距離が最小のものを返す。
        ScentQueryResult QueryNearestAny(const Math::Vector3& position, float maxLateral) const;
        /// 指定弧長の前後を切り出し、両端を保って線分数の上限まで間引く。
        /// outArcLengths を指定すると、outPoints の各点に対応する、痕跡の始点からの元の弧長を同じ順序と個数で格納する。
        bool ExtractDisplayWindow(ScentTrailId trailId, float s, const ScentWindowSettings& settings,
                                  Core::Container::VariableArray<Math::Vector3>& outPoints,
                                  Core::Container::VariableArray<float>* outArcLengths = nullptr) const;
        /// 地形の読み込み通知で呼ぶ。未吸着の痕跡のうち、今回全点が吸着した本数を返す。
        uint32_t ResnapUnsnapped(const INavTerrainSource& terrain);
        /// 吸着が完了していない痕跡があれば true を返す。
        bool HasUnsnappedTrails() const;

    private:
        uint32_t FindTrailIndex(ScentTrailId trailId) const;
        Core::Container::VariableArray<ScentTrail> m_Trails;
        ScentTrailId m_NextId = 1;
    };
}
