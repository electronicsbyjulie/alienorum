#ifndef ALIENORUM_TONIGHT_H
#define ALIENORUM_TONIGHT_H

#include <cmath>

namespace alienorum
{
    struct SolarSample
    {
        double altitude_degrees;
        double hours;
    };

    template<class Sample>
    double tonight_jd(double start, Sample sample)
    {
        const SolarSample initial = sample(start);
        if (!std::isfinite(initial.altitude_degrees) || !std::isfinite(initial.hours)
            || initial.altitude_degrees <= -6 || (initial.hours < 12 && initial.altitude_degrees < 0))
        {
            return start;
        }

        const auto first_below = [&](double left, double right, auto below)
        {
            for (int i = 0; i < 22; ++i)
            {
                const double middle = (left + right) * 0.5;
                if (below(sample(middle))) right = middle;
                else left = middle;
            }
            return right;
        };

        constexpr double step = 1.0 / 288;
        double astronomical_start = start;
        SolarSample previous = initial;
        for (int i = 1; i <= 300; ++i)
        {
            const double left = start + (i - 1) * step;
            double right = start + i * step;
            SolarSample current = sample(right);
            const bool midnight = previous.hours > 18 && current.hours < 6;
            if (midnight)
            {
                right = first_below(left, right, [](SolarSample value) { return value.hours < 6; });
                current = sample(right);
            }
            if (current.altitude_degrees <= -18)
            {
                return first_below(left, right, [](SolarSample value) { return value.altitude_degrees <= -18; });
            }
            if (astronomical_start == start && current.altitude_degrees <= -12)
            {
                astronomical_start = first_below(left, right,
                    [](SolarSample value) { return value.altitude_degrees <= -12; });
            }
            if (midnight) return astronomical_start > start ? astronomical_start : right;
            previous = current;
        }
        return start;
    }
}

#endif
