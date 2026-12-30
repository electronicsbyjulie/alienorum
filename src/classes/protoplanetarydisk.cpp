#include "formation.h"
#include <algorithm>
#include <cmath>
#include <map>
#include <tuple>

namespace alienorum::formation
{
    namespace
    {
        // Broad transitions represent unresolved variations of local partial pressure.
        double frozen(double K, double threshold)
        {
            return 1 / (1 + std::pow(K / threshold, 16));
        }
    }

    double ice_survival(double gas_K, double dust_K, double density_cm3, double H2O_per_H,
        double grains_per_H, double FUV_G0)
    {
        if (!(gas_K > 0 && dust_K > 0 && density_cm3 > 0 && H2O_per_H > 0 && grains_per_H > 0 && FUV_G0 >= 0)) return 0;
        // Ballering et al. 2025, eqs. 3-5. Constant 40 K yield, velocity in cm/s.
        // Thermal sublimation bounds the amount available for the UV balance.
        const double thermal = frozen(dust_K, 150);
        const double arrival = density_cm3 * H2O_per_H * 21600 * std::sqrt(gas_K / 40);
        const double removal = FUV_G0 * 1e8 * .0026;
        const double layers = H2O_per_H / (3e6 * grains_per_H);
        if (removal == 0 || thermal < 1e-12) return thermal;
        double low = 0, high = thermal;
        for (int i = 0; i < 36; ++i)
        {
            const double ice = (low + high) / 2;
            if (arrival * (thermal - ice) > removal * -std::expm1(-layers * ice)) low = ice;
            else high = ice;
        }
        return (low + high) / 2;
    }

    DiskCell disk_cell(double stellar_mass_solar, double radius_AU, double time_Myr, double FUV_G0,
        double H2O_per_H)
    {
        // Cache by physical inputs, never by mutable catalog addresses.
        using Key = std::tuple<double, double, double, double, double>;
        static thread_local std::map<Key, DiskCell> cache;
        const double m = std::clamp(stellar_mass_solar, .08, 10.);
        const double r = std::max(.01, radius_AU);
        const double t = std::max(.05, time_Myr);
        const Key key{m, r, t, FUV_G0, H2O_per_H};
        if (auto it = cache.find(key); it != cache.end()) return it->second;
        // Illustrative cooling track. Normalize irradiation at 2.7 AU, one solar mass.
        const double irradiation = 150 * std::sqrt(2.7 * m / r) * std::pow(1 + .6 / (m * t), .25);
        const double viscous = 175 * std::pow(m / r, .75) * std::pow(t, -.4);
        const double density = 1e12 * m * std::exp(-t / 3) * std::pow(r, -2.25);
        const double local = FUV_G0 * std::exp(-std::sqrt(density / 1e9));
        const double external = 15 * std::pow(1 + local, 1./6);
        const double K = std::pow(std::pow(irradiation, 4) + std::pow(viscous, 4) + std::pow(external, 4), .25);
        DiskCell cell{K, ice_survival(K, K, density, H2O_per_H, 6e-12, local), frozen(K, 75),
            frozen(K, 22), frozen(K, 32), frozen(K, 18), frozen(K, 90), frozen(K, 65), frozen(K, 160)};
        if (cache.size() >= 4096) cache.clear();
        cache.emplace(key, cell);
        return cell;
    }
}
