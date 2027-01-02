#include "AI/Navigation/NavTraversal.h"

#include "AI/Navigation/NavGrid.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

namespace NorvesLib::Modules::AI
{
    namespace
    {
        // セルの高さを float に丸めた誤差を見込み、水平 1 m あたり 1 mm まで許す。
        constexpr double kGradeTolerance = 0.001;

        double GradeLimit(float degrees)
        {
            return degrees >= 0.0f && degrees < 90.0f
                ? std::tan(degrees * (std::numbers::pi / 180.0))
                : std::numeric_limits<double>::infinity();
        }
    } // namespace

    NavTraversal::NavTraversal(const NavAgentProfile& profile, float cellSize)
        : ThresholdQ(NavClearanceThresholdQ(profile.Radius, cellSize)),
          bFiniteRadius(std::isfinite(profile.Radius)),
          MaxClimbGrade(GradeLimit(profile.MaxClimbDegrees)),
          MaxDescentGrade(GradeLimit(profile.MaxDescentDegrees)),
          ClimbExtraPer128(profile.ClimbExtraPer128),
          DescentExtraPer128(profile.DescentExtraPer128)
    {
        bDirectionalSlope = std::isfinite(MaxClimbGrade) || std::isfinite(MaxDescentGrade);
        bNeedsHeight = bDirectionalSlope || ClimbExtraPer128 != 0 || DescentExtraPer128 != 0;
        SwitchbackExtraPer128 = bDirectionalSlope ? profile.SwitchbackExtraPer128 : 0;
    }

    bool NavTraversal::IsCellPassable(NavCellRef ref) const
    {
        if (!ref || IsNavCellBlocked(ref.Tile->Flags[ref.Index], bDirectionalSlope))
        {
            return false;
        }
        const auto& clearance = bDirectionalSlope && !ref.Tile->DirectionalClearanceQ.empty()
            ? ref.Tile->DirectionalClearanceQ : ref.Tile->ClearanceQ;
        return clearance[ref.Index] >= ThresholdQ;
    }

    NavStepResult EvaluateNavStep(const NavTraversal& traversal, float fromHeight, float toHeight,
                                  double horizontalDistance, uint32_t baseCost, uint64_t extraPer128)
    {
        uint32_t extra = static_cast<uint32_t>((std::min)(extraPer128, uint64_t{UINT32_MAX}));
        if (traversal.bNeedsHeight)
        {
            if (!std::isfinite(fromHeight) || !std::isfinite(toHeight) ||
                !std::isfinite(horizontalDistance) || horizontalDistance <= 0.0)
            {
                return {};
            }
            const double rise = static_cast<double>(toHeight) - fromHeight;
            const double grade = std::abs(rise) / horizontalDistance;
            const double limit = rise > 0.0 ? traversal.MaxClimbGrade : traversal.MaxDescentGrade;
            if (grade > limit + kGradeTolerance)
            {
                return {};
            }
            const uint16_t rate = rise > 0.0 ? traversal.ClimbExtraPer128 : traversal.DescentExtraPer128;
            // 草と同じく基本コスト 128 あたりの追加量を切り捨てる。整数に変換する前に上限を設ける。
            if (rate != 0)
            {
                extra += static_cast<uint32_t>((std::min)(grade * rate, static_cast<double>(UINT32_MAX - extra)));
            }
        }
        return {true, NavStepCostFromBase(baseCost, extra)};
    }
} // namespace NorvesLib::Modules::AI
