#pragma once

#include <cmath>

namespace alienorum
{
    inline constexpr double water_critical_temperature_k = 647.096;
    inline constexpr double water_critical_pressure_pa = 22.064e6;

    // IAPWS SR1-86(1992), along the pure water liquid-vapor boundary.
    inline double liquid_water_saturation_pa(double temperature)
    {
        const double q = 1 - temperature / water_critical_temperature_k;
        const double root = std::sqrt(q);
        const double q3 = q * q * q;
        const double log_ratio = q * (-7.85951783 + 1.84408259 * root)
            + q3 * (-11.7866497 + 22.6807411 * root - 15.9618719 * q
                + 1.80122502 * q3 * q * root);
        return water_critical_pressure_pa * std::exp(log_ratio * water_critical_temperature_k / temperature);
    }
}
