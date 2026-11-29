// タイムライン上の指定時刻でチャンネルの値を求める補間規則を定める。
#pragma once

#include "Cinematic/Timeline.h"

namespace NorvesLib::Modules::Cinematic
{
    /// このヘッダーの関数はすべて純関数で、評価状態や大域変数を持たない。
    /// u は [0,1] に収め、NaN は 0 とする。両端では厳密に 0、1 を返す。
    /// Linear: u
    /// InQuad: u²、OutQuad: 1-(1-u)²、InOutQuad: u<0.5 ? 2u² : 1-(-2u+2)²/2
    /// InCubic: u³、OutCubic: 1-(1-u)³、InOutCubic: u<0.5 ? 4u³ : 1-(-2u+2)³/2
    /// InSine: 1-cos(uπ/2)、OutSine: sin(uπ/2)、InOutSine: -(cos(πu)-1)/2
    /// SmoothStep: u²(3-2u)
    [[nodiscard]] double EvaluateTimelineEase(TimelineEase ease, double u);

    /// x(s) = 3(1-s)²s·x1 + 3(1-s)s²·x2 + s³ が x に等しくなる s∈[0,1] を求める。
    /// x は [0,1] に収め、NaN は 0 とする。s=x から始め、解を挟む区間を保ちながら double で Newton 法を最大 8 回行う。
    /// 傾きがほぼ 0 のときや次の候補が区間外に出るときは、区間の中点を使う。
    /// x1, x2 ∈ [0,1] では x(s) は単調に増加する。候補 s の前後 1e-7（両端は [0,1] に収める）での曲線値が x を挟めば、
    /// 真の解は s の ±1e-7 以内にあるので s を返す。それ以外は保持した区間を幅 1e-9 以下まで二分し（最大 60 回）、中点を返す。
    /// 返す曲線パラメータの絶対誤差は 1e-6 以下で、同じ入力では同じ結果を返す。
    [[nodiscard]] double SolveTimelineBezierParameter(double x1, double x2, double x);

    /// P1=tangentOut、P2=tangentIn の曲線の x(s)=u を解き、y(s(u)) を返す。
    /// u=0 では 0、u=1 では 1 を返す。
    [[nodiscard]] double EvaluateTimelineBezierProgress(const TimelineBezierHandle& tangentOut,
                                                        const TimelineBezierHandle& tangentIn, double u);

    /// 内積が負なら b を反転し、最短経路を double で球面線形補間して正規化する。
    /// w=0 では a、w=1 では b の回転を返す（反転時の -b は b と同じ回転）。
    [[nodiscard]] Math::Quaternion SlerpTimelineShortest(const Math::Quaternion& a, const Math::Quaternion& b, double w);

    /// 全チャンネル共通で、空なら fallback、tick ≤ 先頭の時刻なら先頭の値、tick ≥ 末尾の時刻なら末尾の値。
    /// 前回位置のキャッシュは持たず、Keys[i].Tick ≤ tick < Keys[i+1].Tick を満たす区間を二分探索する。
    /// キー時刻と一致すればそのキーの値を返す。四元数はキー時刻・区間外・Step でキーを正規化して返す。
    /// Slerp も両端のキーを正規化してから補間する。いずれも長さの二乗が非正または非有限のキーには Math::Quaternion::Identity を使う。
    /// 区間内の割合 u = (tick - t_i)/(t_{i+1} - t_i) は double。
    /// Keys[i].Interp に応じて次の値を返す。
    ///   Step は v_i、Linear は mix(v_i, v_{i+1}, u)。
    ///   Ease は EvaluateTimelineEase(Keys[i].Ease, u) を mix の重みに使う。
    ///   Bezier は EvaluateTimelineBezierProgress(Keys[i].TangentOut, Keys[i+1].TangentIn, u) を重みに使う。
    ///   CatmullRom は float と Vector3 で Math::EvaluateCentripetalCatmullRom（Math/Curves.h）を使う。
    ///   端で不足する隣接点は p0 = 2·p1 - p2、p3 = 2·p2 - p1 で補う。区間の t に時間に比例する u を使い、
    ///   非等間隔のキーでも指定時刻にキーの値を通る。四元数の CatmullRom は Linear と同じ Slerp。
    /// mix は float と Vector3 で成分ごとに double で (1-w)·a + w·b、四元数で SlerpTimelineShortest。
    /// bool は Interp にかかわらず常に Step。
    [[nodiscard]] float SampleTimelineChannel(const TimelineFloatChannel& channel, TimelineTick tick, float fallback);
    [[nodiscard]] Math::Vector3 SampleTimelineChannel(const TimelineVector3Channel& channel, TimelineTick tick,
                                                      const Math::Vector3& fallback);
    [[nodiscard]] Math::Quaternion SampleTimelineChannel(const TimelineQuaternionChannel& channel, TimelineTick tick,
                                                         const Math::Quaternion& fallback);
    [[nodiscard]] bool SampleTimelineChannel(const TimelineBoolChannel& channel, TimelineTick tick, bool fallback);
}
