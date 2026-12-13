#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include "dense_fluid_data.h"

namespace alienorum
{
    inline constexpr double dense_atmosphere_pressure_pa = 1e7;

    struct DenseAtmosphereState
    {
        double density, heat_capacity, adiabatic_gradient, molecular_density_ratio, weight;
    };

    template<std::size_t N, std::size_t P>
    dense_fluid_data::State dense_fluid_at(double pressure_mpa, double temperature,
        const double (&temperatures)[N], const dense_fluid_data::State (&states)[N][P])
    {
        const auto& pressures = dense_fluid_data::pressure_mpa;
        static_assert(P == sizeof(pressures) / sizeof(pressures[0]));
        const std::size_t t = std::min(N - 1, static_cast<std::size_t>(
            std::upper_bound(temperatures, temperatures + N, temperature) - temperatures));
        const std::size_t p = std::min(P - 1, static_cast<std::size_t>(
            std::upper_bound(pressures, pressures + P, pressure_mpa) - pressures));
        const double pt = std::log(pressure_mpa / pressures[p - 1]) / std::log(pressures[p] / pressures[p - 1]);
        const double tt = (temperature - temperatures[t - 1]) / (temperatures[t] - temperatures[t - 1]);
        const auto interpolate = [&](double dense_fluid_data::State::*field)
        {
            const double lower = states[t - 1][p - 1].*field * (1 - pt) + states[t - 1][p].*field * pt;
            const double upper = states[t][p - 1].*field * (1 - pt) + states[t][p].*field * pt;
            return lower * (1 - tt) + upper * tt;
        };
        return {interpolate(&dense_fluid_data::State::density), interpolate(&dense_fluid_data::State::heat_capacity),
            interpolate(&dense_fluid_data::State::adiabatic_gradient)};
    }

    // Approximate a CO2- or steam-dominated mixture from a single-phase reference fluid.
    // The full pressure is retained. Outside the tabulation, the caller uses its ordinary model.
    inline std::optional<DenseAtmosphereState> dense_atmosphere_state(double pressure, double temperature,
        double carbon_dioxide, double water, double molar_mass)
    {
        using namespace dense_fluid_data;
        const bool steam = water > carbon_dioxide;
        const double fraction = steam ? water : carbon_dioxide;
        if (!(pressure > dense_atmosphere_pressure_pa && pressure <= 600e6 && molar_mass > 0 && fraction > .85)
            || !(steam ? temperature >= 700 && temperature <= 1250 : temperature >= 350 && temperature <= 1100))
            return std::nullopt;
        const auto reference = steam ? dense_fluid_at(pressure * 1e-6, temperature, water_steam_temperature_k, water_steam_states)
            : dense_fluid_at(pressure * 1e-6, temperature, carbon_dioxide_temperature_k, carbon_dioxide_states);
        constexpr double gas_constant = 8.314462618;
        const double reference_mass = steam ? .018015268 : .0440098;
        const double ideal_density = (pressure / (gas_constant * temperature)) * molar_mass;
        const double real_density = reference.density * molar_mass / reference_mass;
        const auto smooth = [](double x)
        {
            x = std::clamp(x, 0.0, 1.0);
            return x * x * (3 - 2 * x);
        };
        const double weight = smooth((pressure - dense_atmosphere_pressure_pa) / dense_atmosphere_pressure_pa)
            * smooth((fraction - .85) / .1);
        const double density = ideal_density + (real_density - ideal_density) * weight;
        return DenseAtmosphereState{density, reference.heat_capacity, reference.adiabatic_gradient,
            density / ideal_density, weight};
    }

    inline double refractive_index_from_density(double density, double molar_mass, double standard_refractivity)
    {
        const double standard_n = 1 + standard_refractivity;
        const double standard_lorentz = (standard_n * standard_n - 1) / (standard_n * standard_n + 2);
        const double molar_density_ratio = (density / molar_mass) * (8.314462618 * 273.15 / 101325);
        const double lorentz = standard_lorentz * molar_density_ratio;
        return std::sqrt((1 + 2 * lorentz) / (1 - lorentz));
    }
}
