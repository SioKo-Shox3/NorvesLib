// 足の接地設定と姿勢後処理の公開インターフェースを定義する。
#pragma once

#include "Animation/BodyBalance.h"
#include "Animation/FootPlantState.h"
#include "Animation/GroundQuery.h"
#include "Animation/PoseModifier.h"
#include "Animation/Procedural/AngleDistribution.h"

namespace NorvesLib::Core
{
    class JsonValue;
}

namespace NorvesLib::Core::Animation
{
    namespace Procedural
    {
        struct PoseModifierConfigReport;
        struct PoseModifierCreateArgs;
    }

    struct FootIKLegSettings
    {
        Identity Name;
        Identity DownEvent;
        Identity UpEvent;
        int32_t Joints[4] = {-1, -1, -1, -1}; // 根、中間、足首、省略可能な足先
        uint32_t JointCount = 0;
        bool bAutoPole = true;
        Math::Vector3 Pole;         // 明示されたモデル空間の単位方向
        Math::Vector3 PoleInParent; // 休止姿勢の根の親の回転に対する単位方向
        float Sole = 0.02f;
        float MaxStretch = 1.02f;
        bool bFront = false;
    };

    struct FootIKBodySettings
    {
        bool bEnabled = false;
        int32_t Pelvis = -1;
        int32_t Chest = -1;
        BodyBalanceSettings Balance;
    };

    struct FootIKGroundSettings
    {
        float RayUp = 0.5f;
        float RayDown = 1.0f;
        float MaxSlopeDeg = 50.0f;
        Scene::PhysicsCollisionMask LayerMask = Scene::AllPhysicsLayers;
    };

    struct FootIKSettings
    {
        Container::VariableArray<FootIKLegSettings> Legs;
        FootIKBodySettings Body;
        FootIKGroundSettings Ground;
        bool bPlantEnabled = false;
        FootPlantSettings Plant;
        FootLandSettings Land;
        // 真なら、設定の読み込みが後段の modifier の後で脚の IK を解き直す段を作る。
        bool bReapply = false;
    };

    /**
     * @brief 地面の一括問い合わせ、体の高さとピッチ、二関節 IK、足首の法線合わせを順に行う。
     *
     * 問い合わせに失敗した脚は最後の当たりを使い、SmoothTime を半減期として重みを 0 へ下げる。
     * 未接地または非一様スケールの脚には IK を掛けず、不正な補正値を姿勢へ書き込まない。
     * 非有限・負の時間や重み、FK の失敗では false を返す。姿勢に NaN・Inf を出さない。
     */
    class FootIKModifier final : public IPoseModifier
    {
    public:
        explicit FootIKModifier(FootIKSettings settings);
        int32_t Order() const override;
        bool Apply(LocalPose& pose, PoseModifierContext& context) override;
        /**
         * @brief このフレームの Apply が解いた脚だけを、Apply が二関節 IK に渡した足首の目標と
         * 解いた足首のグローバル回転に向けて解き直す。
         *
         * 後段の modifier による足首のずれは脚の重みの割合だけ戻す。重みが 1 なら目標そのものを狙う。
         * ポールは Apply と同じく今の姿勢から求める。
         * 地面の問い合わせや接地の固定・着地の状態の更新は行わない。
         * 記録を消費するため、Apply を挟まずに再度呼んだ場合は何もしない。
         */
        bool Reapply(LocalPose& pose, PoseModifierContext& context);
        /** @brief 解き直しの記録を捨てる。このフレームに Apply を呼ばない場合も前のフレームの解を使わないようにする。 */
        void ClearSolvedLegs();
        FootIKModifier* AsFootIKModifier() override;
        // 借用する問い合わせを差し替える。所有権は移らない。
        void SetGroundQuery(const IGroundQuery* query);
        const IGroundQuery* GetGroundQuery() const;
        const FootIKSettings& GetSettings() const;
        /** @brief 脚の平滑化済み重みを返す。範囲外なら 0 を返す。 */
        float GetLegWeight(size_t leg) const;
        /** @brief 足の固定が無効または範囲外なら Swing を返す。 */
        EFootPlantPhase GetLegPlantPhase(size_t leg) const;
        /** @brief 脚の着地の重みを返す。範囲外なら 0 を返す。 */
        float GetLegLandWeight(size_t leg) const;
        /** @brief 足先のワールド目標を返す。範囲外ならゼロベクトルを返す。 */
        Math::Vector3 GetLegToeTargetWorld(size_t leg) const;
        /** @brief 次の Apply で脚の固定と着地の履歴を初期化する。 */
        void NotifyTeleport();
        /** @brief 法線と点の検証後の問い合わせ状態を返す。範囲外なら Unavailable を返す。 */
        EGroundQueryStatus GetLegStatus(size_t leg) const;
        /** @brief 重みを掛ける前の体の補正出力を返す。 */
        const BodyBalanceOutput& GetBodyOutput() const;
        /** @brief 接地履歴・重みと速度・ポール・警告済み印・体の補正を初期化する。 */
        void Reset();

    private:
        friend bool CreateFootIKModifier(const Procedural::PoseModifierCreateArgs&,
                                         Container::TSharedPtr<IPoseModifier>&,
                                         Procedural::PoseModifierConfigReport&);
        FootIKSettings m_Settings;
        const IGroundQuery* m_GroundQuery = nullptr;
        // 骨盤を含まず、胸を含む順に保持する。
        Container::VariableArray<int32_t> m_PitchJoints;
        struct LegState
        {
            float Weight = 0.0f;
            float Velocity = 0.0f;
            float LandWeight = 1.0f;
            FootPlantState Plant;
            FootPlantInput PlantInput;
            GroundHit LastHit;
            EGroundQueryStatus Status = EGroundQueryStatus::NotReady;
            Math::Vector3 PoleUsed;
            Math::Vector3 FootWorld;
            Math::Vector3 ToeTargetWorld;
            // Apply が二関節 IK に渡した足首の目標。重みを掛けた後で、届く範囲へ縮める前のモデル空間位置。
            Math::Vector3 AimedAnkle;
            Math::Vector3 SolvedAnkle;
            Math::Quaternion SolvedAnkleRotation = Math::Quaternion::Identity;
            float SolvedWeight = 0.0f;
            float SolvedStretch = 1.0f;
            bool bHasSolved = false;
            bool bHasHit = false;
            bool bHasPole = false;
            bool bUsable = false;
            bool bWarnedScale = false;
        };
        Container::VariableArray<LegState> m_LegStates;
        Container::VariableArray<GroundProbe> m_Probes;
        Container::VariableArray<BodyBalanceLegSample> m_BodySamples;
        Container::VariableArray<Procedural::JointRotationShare> m_PitchShares;
        BodyBalance m_BodyBalance;
        Math::Vector3 m_PreviousOwnerPosition;
        bool m_bHasOwnerPosition = false;
        bool m_bTeleportRequested = false;
    };

    /** @brief 設定を検証し、全項目が正しいときだけ出力を更新する。 */
    [[nodiscard]] bool TryParseFootIKSettings(JsonValue settings, const SkeletonResource& skeleton,
                                              FootIKSettings& out, Procedural::PoseModifierConfigReport& report);
    /** @brief 設定から足の接地補正を作る。 */
    [[nodiscard]] bool CreateFootIKModifier(const Procedural::PoseModifierCreateArgs& args,
                                             Container::TSharedPtr<IPoseModifier>& out,
                                             Procedural::PoseModifierConfigReport& report);
    /** @brief 設定による包みの中も含めて足の接地補正を探す。 */
    [[nodiscard]] FootIKModifier* FindFootIKModifier(IPoseModifier* modifier);
    /**
     * @brief footIK（設定による包みも可）を強参照し、order が PoseModifierDefaultOrder::FootIKReapply で
     * Apply が FootIKModifier::Reapply を呼ぶ段を返す。
     *
     * FindFootIKModifier で対象が見つからなければ空を返す。
     * 解き直しの段の AsFootIKModifier は、地面の問い合わせを二重に配らないよう既定の nullptr を返す。
     */
    [[nodiscard]] Container::TSharedPtr<IPoseModifier> MakeFootIKReapplyModifier(
        const Container::TSharedPtr<IPoseModifier>& footIK);
    /** @brief 接地設定から物理問い合わせに共通する設定を作る。 */
    [[nodiscard]] PhysicsGroundQuerySettings MakePhysicsGroundQuerySettings(const FootIKGroundSettings& ground);
} // namespace NorvesLib::Core::Animation
