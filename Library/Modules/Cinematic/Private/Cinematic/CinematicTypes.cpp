#include "Cinematic/CinematicTypes.h"

namespace NorvesLib::Modules::Cinematic
{
    float EvaluateBlendCurve(BlendCurve curve, float t)
    {
        if (!(t > 0.0f))
        {
            return 0.0f;
        }
        if (t >= 1.0f)
        {
            return 1.0f;
        }

        const double x = t;
        switch (curve)
        {
        case BlendCurve::EaseIn:
            return t * t;
        case BlendCurve::EaseOut:
            return static_cast<float>(x * (2.0 - x));
        case BlendCurve::EaseInOut:
            return static_cast<float>(x * x * (3.0 - 2.0 * x));
        case BlendCurve::Linear:
        default:
            return t;
        }
    }
}
