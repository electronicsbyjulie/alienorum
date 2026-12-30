#include "shore.h"
#include "planetinference.h"
#include "formation.h"
#include "stellarevolution.h"
#include "habitablezone.h"
#include "numeric.h"
#include "chemistry.h"
#include "thermalclimate.h"
#include "watervapour.h"
#include <algorithm>
#include <array>
#include <cmath>

using namespace alienorum;

namespace
{
    constexpr double reference_age = 4.5; // Gyr
    constexpr double cold_budget_temperature_k = 150;
    constexpr double cold_reference_ice_fraction = .51;
    constexpr double cold_reference_nitrogen_fraction = 8.35e-5;
    constexpr char cold_budget_model[] = "cold_volatile_budget_v1";

    struct BasinPoint
    {
        double elevation_m, covered_fraction, water_depth_m;
    };

    // Equal-area samples from the bundled NOAA ETOPO 2022 and NASA MOLA grids.
    // Water depth is the volume below each contour divided by the entire surface area.
    constexpr BasinPoint earth_basins[] =
    {
        {-10417, 0, 0}, {-8000, .00029, .184}, {-7000, .00093, .736},
        {-6000, .00664, 2.796}, {-5500, .04986, 14.679}, {-5000, .14986, 63.005},
        {-4500, .26134, 165.564}, {-4000, .37681, 325.863}, {-3500, .47141, 538.855},
        {-3000, .53573, 792.091}, {-2000, .59599, 1362.635}, {-1000, .62715, 1975.241},
        {-500, .64158, 2292.065}, {-200, .65868, 2486.907}, {-50, .68663, 2587.205},
        {0, .70863, 2622.106}, {50, .73149, 2658.143}, {200, .79090, 2772.543},
        {500, .87172, 3022.943}, {1000, .92502, 3474.248}, {2000, .96878, 4426.424},
        {4000, .99486, 6395.138}, {6508, 1, 8899.493}
    };

    constexpr BasinPoint mars_basins[] =
    {
        {-8200, 0, 0}, {-7500, .00010, .014}, {-6500, .00613, 1.884},
        {-5500, .01310, 12.381}, {-5000, .02277, 20.122}, {-4500, .07029, 42.648},
        {-4000, .14091, 94.689}, {-3750, .19178, 136.585}, {-3500, .22553, 189.096},
        {-3250, .24903, 248.513}, {-3000, .27137, 313.513}, {-2750, .29332, 384.138},
        {-2500, .31611, 460.535}, {-2000, .35610, 628.177}, {-1500, .39821, 817.290},
        {-1000, .43512, 1025.871}, {0, .51257, 1499.362}, {3000, .92801, 3688.705},
        {6000, .98479, 6580.298}, {10000, .99785, 10558.509},
        {15000, .99930, 15552.192}, {21500, 1, 22050.665}
    };

    constexpr double earth_mean_elevation_m = -2391.493;
    constexpr double earth_rms_relief_m = 2507.326;

    template <size_t N>
    BasinPoint fill_basins(const BasinPoint (&profile)[N], double depth)
    {
        const auto upper = std::lower_bound(profile, profile + N, depth,
            [](const BasinPoint& point, double volume) { return point.water_depth_m < volume; });
        if (upper == profile) return profile[0];
        if (upper == profile + N) return {profile[N - 1].elevation_m + depth - profile[N - 1].water_depth_m, 1, depth};
        const auto& lower = upper[-1];
        const double fraction = (depth - lower.water_depth_m) / (upper->water_depth_m - lower.water_depth_m);
        return {lower.elevation_m + fraction * (upper->elevation_m - lower.elevation_m),
            lower.covered_fraction + fraction * (upper->covered_fraction - lower.covered_fraction), depth};
    }

    double stellar_flux(Star& s, Planet& p)
    {
        if (p.get_light_center() != &s) return NAN;
        CelestialObject* orbiter = &p;
        while (orbiter->orbit && orbiter->orbit->center != &s) orbiter = orbiter->orbit->center;
        if (!orbiter->orbit || !std::isfinite(orbiter->orbit->semimajor_axis)
            || orbiter->orbit->semimajor_axis <= 0 || !std::isfinite(orbiter->orbit->eccentricity)
            || orbiter->orbit->eccentricity < 0 || orbiter->orbit->eccentricity >= 1) return NAN;
        return p.est_bolometric_flux() / std::sqrt(1 - std::pow(orbiter->orbit->eccentricity, 2));
    }

    double transition(double value)
    {
        return 0.5 + 0.5 * std::tanh(value * 0.5);
    }

    // Integral of a saturated XUV phase followed by a t^-1.2 decline, in Gyr.
    double activity_integral(double age, double saturation_time)
    {
        if (age <= saturation_time) return age;
        return saturation_time * (1 + (1 - std::pow(age / saturation_time, -0.2)) / 0.2);
    }

    // Exponential mantle release into a reservoir with a constant effective loss rate.
    // This closed form conserves the initial inventory between mantle, retained material,
    // and escape. It approximates a history, rather than solving a coupled climate model.
    double released_and_retained(double age, double release_time, double loss_rate)
    {
        const double a = age / release_time;
        const double b = age * loss_rate;
        const double delta = std::abs(a - b);
        const double ratio = delta > 1e-8 ? -std::expm1(-delta) / delta : 1 - delta * 0.5;
        return std::clamp(a * std::exp(-std::min(a, b)) * ratio, 0.0, 1.0);
    }

    // Analytic scenarios anchored to current photometry at fixed orbital distance.
    // The grid supplies a lifetime, not a time series of individual stellar tracks.
    struct Irradiation
    {
        struct Interval { double duration, steam_energy; };
        std::array<Interval, 128> intervals{};
        int count = 0;
        double xuv = 0, hot = 0, temperate = 0, cold = 0, steam_xuv = 0;
        double early_flux = 0, sequence_flux = 0, contraction = 0, turnoff = 0;
        double saturation = 0, sensitivity = 0, temperature = 0;
        bool metal = false, evolved = false, remnant = false;
    };

    Irradiation irradiation(Star& s, double flux, double mass, double age)
    {
        Irradiation h;
        h.temperature = s.estimate_temperature();
        if (!(h.temperature > 0) || !std::isfinite(h.temperature)) h.temperature = 5780;
        h.metal = std::isfinite(s.metallicity)
            && s.has_hydrogen_scale();
        const double z = h.metal ? s.metallicity : 0;
        double m = s.mass > 0 && std::isfinite(s.mass) ? s.mass / solar_mass : 1;
        h.remnant = s.is_white_dwarf();
        if (!s.is_main_sequence() || s.is_evolved())
        {
            const auto fit = s.evolution_diagnostics();
            h.evolved = s.is_evolved() || (fit.is_object() && fit.value("phase", 0) > 0);
            if (h.evolved && fit.is_object()) m = fit.value("initial_mass_solar", m);
        }
        m = std::clamp(m, .08, 100.0);
        // See et al. (2025), arXiv:2509.21276 motivates the sign for solar analogs.
        // Taper the assumed sensitivity outside that range as an explicit extrapolation.
        h.sensitivity = .3 * std::min({1., m / .7, 1.3 / m});
        h.saturation = std::clamp(.1 * std::pow(m, -2.5)
            * std::pow(10., std::clamp(h.sensitivity * z, -6., 6.)), .01, 5.);
        double life = StellarEvolutionGrid::instance().main_sequence_lifetime_gyr(m, z);
        if (!(life > 0) || !std::isfinite(life) || m < .8) life = 10 * std::pow(m, -2.5);
        // Compressed grid ages can straddle the turnoff. Respect the fitted phase.
        h.turnoff = h.evolved ? std::min(life, age * .95) : std::max(age, life);
        h.contraction = std::min(.3 * h.turnoff, .04 * std::pow(m, -1.8));
        const double present = s.bolometric_luminosity(h.temperature);
        const double terminal = h.evolved && present > 0 && std::isfinite(present)
            ? 2 * std::pow(m, 3.5) / present : 1;
        const double giant_end = h.remnant ? std::min(age * .99, 1.1 * h.turnoff) : age;
        const auto light = [&](double t)
        {
            // Gough-like brightening (about 70% at solar birth), preceded by
            // contraction with a finite 1 Myr luminosity plateau.
            if (t <= h.turnoff)
            {
                const double fraction = std::max(0., t - h.contraction) / std::max(1e-12, h.turnoff - h.contraction);
                const double excess = std::max(1., (h.contraction + .001) / (t + .001));
                return terminal * std::pow(excess, .67) / (2.4 - 1.4 * fraction);
            }
            // Log-linear giant branch and, for white dwarfs, a cooling segment.
            const double peak = h.remnant ? 500 * terminal : 1;
            if (t > giant_end) return std::pow(peak, (age - t) / (age - giant_end));
            return terminal * std::pow(peak / terminal, (t - h.turnoff) / (giant_end - h.turnoff));
        };
        const double scale = flux / light(age);
        h.early_flux = scale * light(0);
        h.sequence_flux = scale * light(std::min(age, h.contraction));
        const auto zone = conservative_hz(h.temperature, mass);
        double start = 0;
        // Resolve short early and late phases separately. Integrate activity
        // exactly on each interval and sample luminosity at its midpoint.
        for (double end : {std::min(age, h.contraction), std::min(age, h.turnoff), giant_end, age})
        {
            if (end <= start) continue;
            const double base = start;
            for (int i = 1; i <= 32; ++i)
            {
                const double t = i == 32 ? end : base + (end - base) * i * i / 1024.;
                const double f = scale * light(.5 * (start + t));
                const double energy = f * (activity_integral(t, h.saturation) - activity_integral(start, h.saturation));
                h.xuv += energy;
                const double steam = energy * transition((f - zone.inner_flux) / .025);
                h.intervals[h.count++] = {t - start, steam};
                h.steam_xuv += steam;
                if (f > zone.inner_flux) h.hot += t - start;
                else if (f < zone.outer_flux) h.cold += t - start;
                else h.temperate += t - start;
                start = t;
            }
        }
        return h;
    }

    double vapor_pressure(double temperature, double reference_k, double reference_pa,
        double latent_heat, double critical_k)
    {
        if (temperature >= critical_k) return INFINITY;
        const double exponent = latent_heat / 8.314462618 * (1 / reference_k - 1 / temperature);
        return reference_pa * std::exp(exponent);
    }

    double water_vapor_pressure(double temperature)
    {
        if (temperature >= water_critical_temperature_k) return INFINITY;
        const double approximate = vapor_pressure(temperature, 273.16, 611.657,
            temperature < 273.16 ? 51060 : 45050, water_critical_temperature_k);
        if (temperature <= 500) return approximate;
        const double blend = std::min(1.0, (temperature - 500) / 50);
        return approximate + (liquid_water_saturation_pa(temperature) - approximate) * blend;
    }

    bool cold_volatile_regime(double temperature)
    {
        return std::isfinite(temperature) && temperature >= 0 && temperature < cold_budget_temperature_k;
    }

    double cold_ice_fraction(const Planet& p)
    {
        const double density = p.mass * .001 / sphere_volume(p.volumetric_mean_radius);
        if (!std::isfinite(density) || density <= 0) return 0;
        // Effective specific volumes for a mixed rock and compressed water interior.
        // Dense bodies can have zero water ice, even in the cold climate regime.
        return std::clamp((1 / density - 1.0 / 3500) / (1.0 / 1300 - 1.0 / 3500), 0.0, .7);
    }

    struct FormationDelivery
    {
        double mass_factor = 1, water_factor = 1, heavy_factor = 1;
        double orbit_au = 1, snowline_au = 2.7, outer_fraction = 0, ice_fraction = 0;
        bool cold = false;
    };

    FormationDelivery formation_delivery(Star& s, Planet& p)
    {
        FormationDelivery result;
        const CelestialObject* body = &p;
        int depth = 0;
        while (body->orbit && body->orbit->center && body->orbit->center != &s && ++depth < 32) body = body->orbit->center;
        if (body->orbit && body->orbit->center == &s && body->orbit->semimajor_axis > 0)
            result.orbit_au = body->orbit->semimajor_axis / AU;
        const double stellar_mass = std::isfinite(s.mass) && s.mass > 0 ? s.mass / solar_mass : 1;
        // Young-disc luminosity ~Mstar^2 and a 2.7 AU Solar reference are weak formation priors.
        // Present orbit is not a measured birth location: migration alternatives remain open.
        // Water delivery review: https://arxiv.org/abs/1801.05456.
        result.snowline_au = 2.7 * std::clamp(stellar_mass, .08, 10.0);
        // A disk cools during assembly. Mix the local condensate with a broad
        // source distribution, keeping the Earth reference exactly normalized.
        const auto supply = [](double m, double r)
        {
            double average = 0;
            for (double epoch : {.75, 2., 4.5})
                average += formation::disk_cell(m, r, epoch, 1e3, 1.8e-4).H2O / 3;
            const double transport = 1 / (1 + std::pow(2.7 * m / r, 4));
            return .75 * transport + .25 * average;
        };
        result.outer_fraction = supply(stellar_mass, result.orbit_au);
        static const double reference_outer = supply(1, 1);
        result.water_factor = (.001 + .02 * result.outer_fraction) / (.001 + .02 * reference_outer);
        const double mass = std::isfinite(p.mass) && p.mass > 0 ? p.mass / earth_mass : 1;
        // A broad accretion/impact-retention proxy, normalized at Earth; not an occurrence fit.
        result.mass_factor = std::pow(std::clamp(mass, .0001, 100.0), .25);
        result.heavy_factor = result.mass_factor * (.5 + .5 * std::sqrt(result.water_factor));
        result.cold = std::isfinite(CosmicShore::calculate_escape_velocity(p))
            && cold_volatile_regime(p.equilibrium_temperature());
        if (result.cold) result.ice_fraction = cold_ice_fraction(p);
        return result;
    }

    double nitrogen_vapor_pressure(double temperature)
    {
        if (temperature >= 126.19) return INFINITY;
        // NIST liquid-nitrogen Antoine fit: bar converted to Pa.
        // https://webbook.nist.gov/cgi/cbook.cgi?ID=C7727379&Mask=4
        const auto liquid = [](double t) { return 1e5 * std::pow(10.0, 3.7362 - 264.651 / (t - 6.788)); };
        if (temperature >= 63.14) return liquid(temperature);
        // Fray & Schmitt (2009), reproduced in Marboeuf et al. (2014), Table 3.
        // https://arxiv.org/abs/1407.7271 . Join the measured solid-phase fits continuously.
        const auto beta = [](double t)
        {
            const double x = 1 / t;
            return 1e5 * std::exp(8.514 + x * (-458.4 + x * (-1.987e4 + x * (4.8e5 - x * 4.524e6))));
        };
        const auto alpha = [](double t)
        {
            const double x = 1 / t;
            return 1e5 * std::exp(12.4 + x * (-807.4 + x * (-3926 + x * (6.297e4 + x * (-4.633e5 + x * 1.325e6)))));
        };
        const double join = liquid(63.14) / beta(63.14);
        if (temperature >= 35.61) return join * beta(temperature);
        // Below the fit's 10 K limit, continue monotonically towards vacuum.
        if (temperature < 10) return join * beta(35.61) / alpha(35.61)
            * alpha(10) * std::exp(850 * (0.1 - 1 / temperature));
        return join * beta(35.61) / alpha(35.61) * alpha(temperature);
    }

    double nitrogen_frost_temperature(double flux, const AtmosphericInventory& inventory)
    {
        // Lewis et al. (2020), https://arxiv.org/abs/1912.02333 : bright nitrogen frost,
        // reduced IR emissivity, and an alpha/beta emissivity contrast around 35.61 K.
        const double beta = 255 * std::pow(flux * (1 - inventory.nitrogen_frost_albedo)
            / (0.7 * inventory.nitrogen_frost_emissivity), 0.25);
        const double alpha = beta * std::pow(3.0, 0.25);
        if (beta >= 35.61) return beta;
        if (alpha <= 35.61) return std::max(2.7, alpha);
        return 35.61; // Coexisting solid phases provide a thermal plateau.
    }

    // Columns are weights in Pa, while saturation constrains mole partial pressure.
    // q_i = min(available_i, saturation_i * molar_mass_i / mean_molar_mass).
    // Solve the mixture's mean mass simultaneously: sequential clipping can leave
    // a gas undersaturated after another constituent condenses out of the mixture.
    std::array<double, 3> equilibrium_gases(const std::array<double, 3>& available,
        const std::array<double, 3>& saturation)
    {
        constexpr std::array<double, 3> molar = {.044, .028, .018};
        bool all_gaseous = true;
        for (size_t i = 0; i < available.size(); ++i)
        {
            if (!(available[i] <= saturation[i] * molar[i] / .044)) all_gaseous = false;
        }
        if (all_gaseous) return available;
        std::array<double, 3> gas{};
        double low = .018, high = .044;
        for (int iteration = 0; iteration < 52; ++iteration)
        {
            const double mean = (low + high) * .5;
            double closure = 0;
            for (size_t i = 0; i < gas.size(); ++i)
            {
                gas[i] = std::min(available[i], saturation[i] * molar[i] / mean);
                closure += gas[i] * (1 - mean / molar[i]);
            }
            if (closure > 0) low = mean;
            else high = mean;
        }
        return gas;
    }
}

bool AtmosphericInventory::from_json(const json& value)
{
    if (!value.is_object()) return false;
    json normalized = value;
    normalize_uncertain_numbers(normalized);
    AtmosphericInventory parsed = *this;
    struct Field
    {
        const char* key;
        double AtmosphericInventory::*member;
        double maximum;
    };
    const Field fields[] =
    {
        {"age_gyr", &AtmosphericInventory::age_gyr, INFINITY},
        {"co2_mass_fraction", &AtmosphericInventory::co2_mass_fraction, 1},
        {"nitrogen_mass_fraction", &AtmosphericInventory::nitrogen_mass_fraction, 1},
        {"water_mass_fraction", &AtmosphericInventory::water_mass_fraction, 1},
        {"weathering_efficiency", &AtmosphericInventory::weathering_efficiency, 1},
        {"water_column_humidity", &AtmosphericInventory::water_column_humidity, 1},
        {"cloud_fraction", &AtmosphericInventory::cloud_fraction, 1},
        {"xuv_scale", &AtmosphericInventory::xuv_scale, INFINITY},
        {"surface_water_share", &AtmosphericInventory::surface_water_share, 1},
        {"basin_relief_m", &AtmosphericInventory::basin_relief_m, INFINITY},
        {"nitrogen_frost_albedo", &AtmosphericInventory::nitrogen_frost_albedo, 1},
        {"nitrogen_frost_emissivity", &AtmosphericInventory::nitrogen_frost_emissivity, 1},
        {"cold_temperature_k", &AtmosphericInventory::cold_temperature_k, INFINITY},
        {"impact_flux_scale", &AtmosphericInventory::impact_flux_scale, 1000},
        {"impactor_water_fraction", &AtmosphericInventory::impactor_water_fraction, 1},
        {"impactor_co2_fraction", &AtmosphericInventory::impactor_co2_fraction, 1},
        {"impactor_nitrogen_fraction", &AtmosphericInventory::impactor_nitrogen_fraction, 1}
    };
    for (const Field& field : fields)
    {
        if (!normalized.contains(field.key)) continue;
        if (!normalized[field.key].is_number()) return false;
        const double number = normalized[field.key].get<double>();
        if (!std::isfinite(number) || number < 0 || number > field.maximum) return false;
        parsed.*(field.member) = number;
    }
    if (parsed.co2_mass_fraction + parsed.nitrogen_mass_fraction + parsed.water_mass_fraction > 1) return false;
    if (parsed.impactor_water_fraction + parsed.impactor_co2_fraction + parsed.impactor_nitrogen_fraction > 1) return false;
    if (parsed.nitrogen_frost_emissivity <= 0) return false;
    *this = parsed;
    return true;
}

json AtmosphericInventory::to_json() const
{
    json result = json::object();
    result["age_gyr"] = age_gyr;
    result["co2_mass_fraction"] = co2_mass_fraction;
    result["nitrogen_mass_fraction"] = nitrogen_mass_fraction;
    result["water_mass_fraction"] = water_mass_fraction;
    result["weathering_efficiency"] = weathering_efficiency;
    result["water_column_humidity"] = water_column_humidity;
    if (cloud_fraction != .5) result["cloud_fraction"] = cloud_fraction;
    result["xuv_scale"] = xuv_scale;
    result["surface_water_share"] = surface_water_share;
    result["basin_relief_m"] = basin_relief_m;
    result["nitrogen_frost_albedo"] = nitrogen_frost_albedo;
    result["nitrogen_frost_emissivity"] = nitrogen_frost_emissivity;
    result["cold_temperature_k"] = cold_temperature_k;
    result["impact_flux_scale"] = impact_flux_scale;
    result["impactor_water_fraction"] = impactor_water_fraction;
    result["impactor_co2_fraction"] = impactor_co2_fraction;
    result["impactor_nitrogen_fraction"] = impactor_nitrogen_fraction;
    return result;
}

double CosmicShore::debris_bombardment_factor(const Star& s)
{
    if (!s.has_disk || !std::isfinite(s.disk_inner_edge_sma) || s.disk_inner_edge_sma <= 0) return 1;
    return std::clamp(std::sqrt(30 * AU / s.disk_inner_edge_sma), 1.0, 4.0);
}

double CosmicShore::calculate_escape_velocity(const Planet& p)
{
    // G uses grams and meters here; the stored radius is already in meters.
    if (!std::isfinite(p.mass) || p.mass <= 0 || !std::isfinite(p.volumetric_mean_radius)
        || p.volumetric_mean_radius <= 0) return NAN;
    return std::sqrt(2 * G * p.mass / p.volumetric_mean_radius);
}

double CosmicShore::calculate_unified_metric(Star& s, Planet& p)
{
    const double velocity = calculate_escape_velocity(p);
    const double flux = stellar_flux(s, p);
    if (!std::isfinite(velocity) || velocity <= 0 || !std::isfinite(flux) || flux <= 0
        || !std::isfinite(s.m_bol) || s.m_bol <= 0) return NAN;
    // Zahnle & Catling (2017), https://arxiv.org/abs/1702.03386 : classical v^4
    // shoreline anchored near Mars (5 km/s, 0.43 Earth flux). Their XUV proxy is
    // L^0.4/a^2 = bolometric_flux * L^-0.6. Positive values favor retention.
    return 4 * std::log10(velocity / 5000) - std::log10(flux / 0.43) + 0.6 * std::log10(s.m_bol);
}

AtmosphericInventory CosmicShore::default_inventory(const Star& s)
{
    AtmosphericInventory inventory;
    inventory.age_gyr = s.estimate_age_gyr();
    return inventory;
}

AtmosphericEstimate CosmicShore::estimate_atmosphere(Star& s, Planet& p)
{
    const auto inventory = default_inventory(s, p);
    auto estimate = estimate_atmosphere(s, p, inventory);
    estimate.diagnostics["default_inventory"] = inventory.to_json();
    estimate.diagnostics["stellar_age"] = s.age_diagnostics();
    estimate.diagnostics["elemental_inventory_prior"] = planet_formation_chemistry(s);
    if (!uses_gaseous_map(p.type))
    {
        const auto delivery = formation_delivery(s, p);
        auto& diagnostic = estimate.diagnostics["formation_inventory"];
        diagnostic["model"] = "chemical_delivery_scenario_v2";
        diagnostic["disk_epochs_Myr"] = {.75, 2., 4.5};
        diagnostic["current_orbit_as_weak_birth_location_proxy"] = true;
        diagnostic["stellar_orbit_au"] = delivery.orbit_au;
        diagnostic["young_disc_snowline_proxy_au"] = delivery.snowline_au;
        diagnostic["outer_disc_prior_weight"] = delivery.outer_fraction;
        diagnostic["mass_delivery_factor"] = delivery.mass_factor;
        diagnostic["water_delivery_factor"] = delivery.water_factor;
        diagnostic["heavy_volatile_delivery_factor"] = delivery.heavy_factor;
        diagnostic["cold_body_ice_fraction_scenario"] = delivery.ice_fraction;
        diagnostic["nitrogen_source"] = delivery.cold ? "ice_ammonia_and_organics" : "reference_N_C_delivery_ratio";
        const auto& chemistry = estimate.diagnostics["elemental_inventory_prior"];
        if (!delivery.cold && chemistry.contains("nitrogen_prior"))
            diagnostic["nitrogen_source"] = chemistry["nitrogen_prior"].value("source", "reference_N_C_delivery_ratio");
        diagnostic["water_inventory_range"] = json::array({inventory.water_mass_fraction * .1,
            std::min(.7, inventory.water_mass_fraction * 10)});
        diagnostic["range_interpretation"] = "Volatile_poor_to_ice_delivery_alternatives;not_statistical_error_bars";
        diagnostic["surface_partition"] = "Interior_storage_scenario;all_surface_alternative_retained";
        diagnostic["all_surface_water_share_alternative"] = 1;
    }
    estimate.diagnostics["age_origin"] = s.fictional_origin.is_object()
        && s.fictional_origin.contains("age_gyr") && s.fictional_origin["age_gyr"].is_number()
        && s.fictional_origin["age_gyr"] == default_inventory(s).age_gyr
        ? "stellar_formation_scenario" : s.age_diagnostics().value("source", "stellar_age_estimate");
    return estimate;
}

AtmosphericInventory CosmicShore::default_inventory(Star& s, Planet& p)
{
    auto inventory = default_inventory(s);
    const json& chemistry = planet_formation_chemistry(s);
    const auto delivery = formation_delivery(s, p);
    if (chemistry.value("applicable", false))
    {
        inventory.water_mass_fraction = std::min(.5, inventory.water_mass_fraction * chemistry.value("water_inventory_scale", 1.0));
        inventory.co2_mass_fraction = std::min(.05, inventory.co2_mass_fraction * chemistry.value("carbon_inventory_scale", 1.0));
    }
    const double nitrogen_scale = chemistry.value("nitrogen_inventory_scale", chemistry.value("carbon_inventory_scale", 1.0));
    inventory.water_mass_fraction = std::min(.5, inventory.water_mass_fraction * delivery.mass_factor * delivery.water_factor);
    inventory.co2_mass_fraction = std::min(.05, inventory.co2_mass_fraction * delivery.heavy_factor);
    inventory.nitrogen_mass_fraction = std::min(.01, inventory.nitrogen_mass_fraction * delivery.heavy_factor * nitrogen_scale);
    if (delivery.cold)
    {
        // Calibrate accessible nitrogen to the Huygens pressure scale and use a
        // shared ice-related delivery prior. doi:10.1038/nature04314.
        const double ice_delivery = delivery.ice_fraction / cold_reference_ice_fraction;
        inventory.water_mass_fraction = delivery.ice_fraction;
        inventory.nitrogen_mass_fraction = std::min(.01, cold_reference_nitrogen_fraction * ice_delivery * nitrogen_scale);
        inventory.co2_mass_fraction *= ice_delivery;
    }
    // Pressure-dependent ocean/mantle exchange can store substantial water at depth.
    // This simple partition is a scenario, inspired by Cowan & Abbot (2014),
    // https://arxiv.org/abs/1401.0720, rather than a unique interior inference.
    const double mass = std::isfinite(p.mass) && p.mass > 0 ? p.mass / earth_mass : 1;
    inventory.surface_water_share = delivery.cold ? .01 : 1 / (1 + 2 * std::sqrt(mass));
    // Normalize bulk water at Earth while allowing mass-dependent interior storage
    // to change the surface share on other planets.
    if (!delivery.cold)
        inventory.water_mass_fraction = std::min(.5, inventory.water_mass_fraction * 3);
    if (debris_bombardment_factor(s) > 1)
        formation::impact_composition(inventory, chemistry, s.disk_inner_edge_sma / AU, s.mass > 0 ? s.mass / solar_mass : 1);
    return inventory;
}

json CosmicShore::input_state(Star& s, Planet& p, const AtmosphericInventory& inventory)
{
    const auto number = [](double value) { return std::isfinite(value) ? json(value) : json(nullptr); };
    const bool authored = p.atm && p.atm->comp && (!p.atm->pressure_model.is_object()
        || p.atm->pressure_model.value("generated_composition", json(nullptr)) != p.atm->comp->to_json());
    const double equilibrium = p.equilibrium_temperature();
    auto state = json::array({"volatile_budget_v5", number(p.mass), number(p.volumetric_mean_radius), static_cast<int>(p.type),
        number(stellar_flux(s, p)), number(s.mass), number(s.metallicity), s.metallicity_label(),
        s.is_main_sequence(), number(p.albedo), inventory.to_json(), s.has_disk, number(s.disk_inner_edge_sma),
        number(equilibrium), p.has_supplied_mean_temperature() ? number(p.temperature) : json(nullptr),
        authored ? p.atm->comp->to_json() : json(nullptr), number(p.tidal_heat_flux())});
    if (cold_volatile_regime(equilibrium)) state.push_back(cold_budget_model);
    state.push_back("pressure_from_full_column");
    state.push_back("irradiation_v1");
    state.push_back("accretion_v1");
    state.push_back(number(s.estimate_temperature()));
    state.push_back(number(s.bolometric_luminosity()));
    state.push_back(s.spectral_type);
    if (!s.is_main_sequence() || s.is_evolved())
    {
        const auto fit = s.evolution_diagnostics();
        if (fit.is_object())
        {
            state.push_back(fit.value("phase", 0));
            state.push_back(fit.value("initial_mass_solar", 0.));
        }
    }
    return state;
}

const json& CosmicShore::envelope_scenario(Star& s, Planet& p, const AtmosphericInventory& inventory)
{
    static const json unavailable = {{"applicable", false}};
    const double mass = p.mass / earth_mass;
    const double flux = stellar_flux(s, p);
    if (p.typeclass() != class_planet || !std::isfinite(mass) || mass < .1 || mass >= giant_mass_cutoff / earth_mass
        || !std::isfinite(flux) || flux <= 0 || !std::isfinite(inventory.age_gyr) || inventory.age_gyr < 0
        || !std::isfinite(inventory.xuv_scale) || inventory.xuv_scale < 0) return unavailable;
    const double core_radius = 1.02 * earth_radius * std::pow(mass, .27);
    // Initial fractions describe competing formation scenarios, not measured abundances.
    const double initial = std::clamp(.015 * std::pow(mass / 5, 1.5), 1e-5, .2);
    const auto envelope_radius = [&](double fraction, double age)
    {
        // Lopez & Fortney (2014), Eq. 4, https://arxiv.org/abs/1311.0329.
        return 2.06 * earth_radius * std::pow(mass, -.21) * std::pow(fraction / .05, .59)
            * std::pow(flux, .044) * std::pow(std::max(.1, age) / 5, -.18);
    };
    const double xuv_radius = std::max(2 * core_radius, core_radius + envelope_radius(initial, .1));
    const double stellar_mass = std::isfinite(s.mass) && s.mass > 0 ? s.mass / solar_mass : 1;
    const auto history = irradiation(s, flux, mass, inventory.age_gyr);
    // Energy-limited escape: eta*pi*R_XUV^3*integral(F_XUV dt)/(G*M^2).
    // Saturated L_XUV/L_bol=1e-3 and heating efficiency=0.1 are scenario choices.
    // A fixed expanded early radius is a conservative loss proxy, not a cooling integration.
    const double xuv_energy = 1361 * 1e-3 * history.xuv
        * 1e9 * oneyear * inventory.xuv_scale;
    const double mass_kg = p.mass * .001;
    const double energy_loss = .1 * _pi * std::pow(xuv_radius, 3) * xuv_energy / (G * 1000 * mass_kg * mass_kg);
    const double equilibrium = 255 * std::pow(flux, .25);
    const double binding = G * p.mass * .0023 / (8.314462618 * std::max(2.7, equilibrium) * xuv_radius);
    // Smooth compactness gate motivated by post-disc boil-off (Owen & Wu 2016).
    // https://arxiv.org/abs/1506.02049; the transition is an explicit approximation.
    const double bound = initial * transition((binding - 20) / 3);
    const double retained = std::max(0.0, bound - energy_loss);
    const double relative_error = std::isfinite(p.mass_error_upper) && std::isfinite(p.mass_error_lower)
        ? std::max(fabs(p.mass_error_upper), fabs(p.mass_error_lower)) / p.mass : NAN;
    const auto prior = planet_envelope_prior(s, mass, flux, relative_error);
    const double initial_score = prior.applicable ? prior.probability
        : transition(2 * std::log(mass / 4.37) - .5 * std::log1p(std::max(0.0, flux - 1) / 100));
    const double score = initial_score * retained / (retained + .001);
    const bool measured = p.radius_evidence == PlanetMeasurement::observed;
    const double present_radius = core_radius + envelope_radius(retained, inventory.age_gyr);
    const double relative_thickness = (present_radius - core_radius) / core_radius;
    const bool selected = score >= .5 && relative_thickness >= .10;
    const double base_pressure = G * p.mass * (p.mass * .001) * retained / (4 * _pi * std::pow(core_radius, 4));
    const bool apply = !p.lock_type && !measured && p.mass_evidence != PlanetMeasurement::unknown;
    const std::array<double, 9> inputs = {mass, flux, inventory.age_gyr, inventory.xuv_scale, stellar_mass,
        history.xuv, initial_score, measured ? 1.0 : 0.0, apply ? 1.0 : 0.0};
    static thread_local std::array<double, 9> previous{};
    static thread_local json cached;
    if (!cached.is_null() && previous == inputs) return cached;
    previous = inputs;
    cached = {{"applicable", true}, {"model", "primordial_envelope_v1"},
        {"initial_mass_fraction", initial}, {"retained_mass_fraction", retained}, {"escaped_mass_fraction", initial - retained},
        {"energy_limited_loss_fraction", energy_loss}, {"xuv_radius_assumed_m", xuv_radius},
        {"hydrogen_binding_parameter", binding}, {"initial_envelope_score", initial_score}, {"retained_envelope_score", score},
        {"core_radius_m", core_radius}, {"envelope_radius_m", present_radius}, {"base_pressure_pa", base_pressure},
        {"envelope_thickness_core_fraction", relative_thickness},
        {"outcome", selected ? "mini_neptune" : "secondary_atmosphere"},
        {"selection_applied", apply},
        {"observed_radius_overrides_scenario", measured},
        {"alternatives", json::array({"compact_rock_and_secondary_volatiles", "rock_with_primordial_H_He"})},
        {"interpretation", "Relative_scenario_score_not_a_calibrated_probability"},
        {"limitations", "Unknown_disc_lifetime_and_initial_entropy;fixed_early_XUV_radius;no_core_powered_loss_or_tidal_escape_correction;radius_fit_extrapolated_outside_1_to_20_Earth_masses"}};
    return cached;
}

namespace
{
    // Only the gas mixture, pressure and cloud response vary during a climate solve.
    struct OrbitalHeating
    {
        double stellar_equilibrium, tidal_flux, effective, albedo, flux;
        bool stellar;

        explicit OrbitalHeating(Planet& p)
            : stellar_equilibrium(p.equilibrium_temperature()), tidal_flux(p.tidal_heat_flux()),
              effective(std::pow(std::pow(stellar_equilibrium, 4) + tidal_flux / STEFAN_BOLTZMANN, .25)),
              albedo(p.estimate_bond_albedo()), flux(p.est_bolometric_flux()),
              stellar(p.get_light_center() && p.get_light_center()->typeclass() == class_star) {}
    };

    double nitrogen_optical_depth(const Planet& planet, double nitrogen_pa)
    {
        // No nitrogen column means no collision-induced absorption, even
        // when the catalog supplies only a radius and gravity is unknown.
        if (!(nitrogen_pa > 0 && planet.volumetric_mean_radius > 0)) return 0;
        const double gravity = G * planet_environment_mass(planet) / std::pow(planet.volumetric_mean_radius, 2);
        if (!(gravity > 0 && std::isfinite(gravity))) return 0;
        const double raw = std::pow(nitrogen_pa / 1.5e5, 2) * 1.35 / gravity;
        return raw > 0 ? 10 / (1 + 10 / raw) : 0;
    }

    double surface_temperature(const OrbitalHeating& heating, Planet& p, double pressure_pa,
        const AtmosphereComposition* composition, bool nitrogen_frost, const AtmosphericInventory* inventory)
    {
        double stellar_equilibrium = heating.stellar_equilibrium;
        // Sensitivity around the adopted albedo. Use the same pressure dependence
        // as Planet::cloud_deck_fraction, evaluated at the candidate pressure.
        // A 0.3 cloud/ground contrast is an assumption. Preserve explicit Bond albedos.
        if (inventory && inventory->cloud_fraction != .5 && !std::isfinite(p.bond_albedo) && pressure_pa > 100)
        {
            const double deck = std::min(1., (std::log10(pressure_pa) - 2) / 3);
            const double reflected = heating.albedo + .3 * deck * (inventory->cloud_fraction - .5);
            const double absorbed = heating.flux * (1 - std::clamp(reflected, 0., 1.)) / 4;
            stellar_equilibrium = std::pow(absorbed / STEFAN_BOLTZMANN_NORM, .25);
        }
        const double tidal_flux = heating.tidal_flux;
        double equilibrium = stellar_equilibrium == heating.stellar_equilibrium ? heating.effective
            : std::pow(std::pow(stellar_equilibrium, 4) + tidal_flux / STEFAN_BOLTZMANN, .25);
        double tau = composition ? atmospheric_tau(pressure_pa * 0.000009869,
            composition->CO2_portion, composition->CH4_portion, composition->H2O_portion, composition->N2O_portion,
            composition->O3_portion, composition->SO2_portion, composition->H2S_portion, composition->CO_portion,
            composition->HCN_portion, composition->H2_portion, composition->NH3_portion, composition->C2H6_portion) : 0;
        if (inventory && cold_volatile_regime(stellar_equilibrium) && heating.stellar)
        {
            if (inventory->cold_temperature_k > 0) return inventory->cold_temperature_k;
            // Temperature is referenced to the stellar semimajor axis; seasonal
            // forcing applies the eccentric distance variation afterwards.
            if (nitrogen_frost)
            {
                const double stellar = nitrogen_frost_temperature(heating.flux, *inventory);
                equilibrium = std::pow(std::pow(stellar, 4) + tidal_flux / STEFAN_BOLTZMANN, .25);
            }
            if (composition)
            {
                // Preserve the cold-body nitrogen CIA scenario in both radiation paths.
                AtmosphereComposition mixture = *composition;
                const double nitrogen_share = composition->N2_portion * .028014 / mixture.mean_molar_mass();
                const double nitrogen = std::max(0.0, pressure_pa * nitrogen_share);
                tau += nitrogen_optical_depth(p, nitrogen) / 2.4;
            }
        }
        const double surface = equilibrium * std::pow(1 + 1.8 * tau, .25);
        const double warming = surface - equilibrium;
        // Empirical high-pressure extrapolation guard, shared with rendering.
        // This is not a runaway-greenhouse criterion.
        return warming <= 500 ? surface : equilibrium + 500 + 100 * std::tanh((warming - 500) / 100);
    }
}

double CosmicShore::radiative_temperature(Planet& p, double pressure_pa,
    const AtmosphereComposition* composition, bool nitrogen_frost, const AtmosphericInventory* inventory)
{
    return surface_temperature(OrbitalHeating(p), p, pressure_pa, composition, nitrogen_frost, inventory);
}

AtmosphericEstimate CosmicShore::estimate_atmosphere(Star& s, Planet& p,
    const AtmosphericInventory& inventory, Diagnostics detail)
{
    AtmosphericEstimate result;
    result.diagnostics =
    {
        {"model", "volatile_budget_v5"}, {"inventory", inventory.to_json()},
        {"status", "invalid_input"},
        {"interpretation", "approximate_scenario_not_a_measured_pressure_or_calibrated_confidence_interval"}
    };
    AtmosphericInventory checked;
    if (!checked.from_json(result.diagnostics["inventory"])) return result;
    const bool full = detail == Diagnostics::full;
    if (full)
    {
        result.diagnostics["input_state"] = input_state(s, p, inventory);
        result.diagnostics["primordial_envelope"] = envelope_scenario(s, p, inventory);
    }
    if (uses_gaseous_map(p.type))
    {
        result.valid = true;
        result.pressure = 1e5;
        result.diagnostics["model"] = "cloud_reference_v1";
        result.diagnostics["status"] = "conventional_1_bar_level";
        result.diagnostics["pressure_pa"] = result.pressure;
        return result;
    }
    const double velocity = calculate_escape_velocity(p);
    if (!std::isfinite(velocity) || velocity <= 0) return result;
    const double flux = stellar_flux(s, p);
    if (!std::isfinite(flux) || flux <= 0) return result;
    const OrbitalHeating heating(p);
    const double equilibrium = heating.stellar_equilibrium;
    const bool cold = cold_volatile_regime(equilibrium);
    const double planet_mass = p.mass / earth_mass;
    const double radius = p.volumetric_mean_radius / earth_radius;
    if (!std::isfinite(planet_mass) || !std::isfinite(radius) || planet_mass <= 0 || radius <= 0) return result;

    const bool stellar_mass_known = std::isfinite(s.mass) && s.mass > 0;
    const double stellar_mass = stellar_mass_known ? s.mass / solar_mass : 1;
    const auto history = irradiation(s, flux, planet_mass, inventory.age_gyr);
    // The empirical escape calibration is relative to a solar history at 1 AU.
    // Integrated solar luminosity weighted by activity is about 85% of the
    // constant-present-luminosity approximation over 4.5 Gyr.
    const double dose = history.xuv / flux / (.85 * activity_integral(reference_age, 0.1)) * inventory.xuv_scale;
    const double mean_activity = inventory.age_gyr > 0 ? dose * reference_age / inventory.age_gyr : 0;

    // Effective heavy-gas escape and early degassing, calibrated only to the approximate
    // Venus/Earth/Mars pressure scales. These are not energy-limited hydrogen loss rates.
    // Interior/outgassing motivation: Hill et al., https://arxiv.org/abs/2605.00170 .
    const double exposed_rate = std::min(1e12, 0.035 * flux * mean_activity * std::pow(11200 / velocity, 6));
    double loss_rate = exposed_rate;
    double escape_temperature = 0, binding_parameter = 0;
    if (cold)
    {
        // Jeans-shaped molecular binding factor, with an effective historical heating proxy.
        // 10000 K and 1000/Gyr are scenario calibration constants, not present exobase measurements.
        // Titan's escape/outgassing history: https://arxiv.org/abs/2010.12342 .
        escape_temperature = std::max(2.7, 1e4 * std::sqrt(flux * mean_activity));
        binding_parameter = 0.028 * velocity * velocity / (2 * 8.314462618 * escape_temperature);
        loss_rate = mean_activity > 0 && std::isfinite(binding_parameter)
            ? std::exp(std::min(std::log(1e12), std::log(1000 * mean_activity)
                + 0.5 * std::log(escape_temperature / 1000) + std::log1p(binding_parameter) - binding_parameter)) : 0;
    }
    const double release_time = cold ? 0.1 : std::clamp(0.15 * std::sqrt(planet_mass), 0.01, 2.0);
    const double heavy_retention = released_and_retained(inventory.age_gyr, release_time, loss_rate);
    const double steam = transition((flux - 1.15) / 0.025);
    const double steam_share = history.xuv > 0 ? history.steam_xuv / history.xuv : 0;
    // Apply the steam enhancement only to water already released. The
    // calibrated heavy-gas background remains a lifetime effective rate.
    const double background = cold ? 0 : loss_rate;
    // Even a currently frozen body can have passed through a steam phase.
    const double steam_factor = history.xuv > 0 ? 500 * inventory.age_gyr * exposed_rate / history.xuv : 0;
    double water_retention = 0, mantle = 1;
    for (int i = 0; i < history.count; ++i)
    {
        const auto& step = history.intervals[i];
        const double rate = background + steam_factor * step.steam_energy / step.duration;
        water_retention = water_retention * std::exp(-rate * step.duration)
            + mantle * released_and_retained(step.duration, release_time, rate);
        mantle *= std::exp(-step.duration / release_time);
    }
    const double original_water = inventory.water_mass_fraction * water_retention;
    const double deep_water = original_water * (1 - inventory.surface_water_share);
    std::array<double, 3> pools = {inventory.co2_mass_fraction * heavy_retention,
        inventory.nitrogen_mass_fraction * heavy_retention, original_water * inventory.surface_water_share};
    const double earth_column = G * earth_mass * (earth_mass * 0.001)
        / (4 * _pi * std::pow(earth_radius, 4));
    const double column = earth_column * std::pow(planet_mass, 2) / std::pow(radius, 4);
    if (!std::isfinite(column) || column <= 0 || !std::isfinite(loss_rate)) return result;
    struct Phase
    {
        std::array<double, 3> gas{}, available{};
        double climate = 0, carbon_air = 1, nitrogen_saturation = 0;
        bool nitrogen_frost = false;
        double residual = INFINITY;
        double radiative_residual = INFINITY;
        bool converged = false;
        json equilibria;
    };
    const bool authored_composition = p.atm && p.atm->comp && (!p.atm->pressure_model.is_object()
        || p.atm->pressure_model.value("generated_composition", json(nullptr)) != p.atm->comp->to_json());
    const bool supplied_temperature = p.has_supplied_mean_temperature();
    const auto partition = [&](const std::array<double, 3>& retained)
    {
        const double temperate = transition((flux - 0.65) / 0.035) * (1 - steam);
        const auto at_temperature = [&](double temperature)
        {
            Phase phase;
            phase.climate = temperature;
            // Wet weathering follows the candidate climate, including warm outer
            // orbits. The transition widths remain explicit scenario assumptions.
            const double liquid = transition((temperature - 273.15) / 5)
                * (1 - transition((temperature - 360) / 10));
            const double wet = liquid * retained[2] / (retained[2] + 1e-6);
            const double carbon_air = std::exp(-3 * inventory.age_gyr * wet
                * inventory.weathering_efficiency * std::min(1.0, std::sqrt(planet_mass)));
            phase.carbon_air = carbon_air;
            double co2 = column * retained[0] * carbon_air;
            double nitrogen = column * retained[1];
            double water = column * retained[2];
            phase.available = {co2, nitrogen, water};
            // A gray, well-mixed column cannot use surface humidity directly.
            // The .15 reference corresponds to Earth's roughly .0025 vapor mole
            // fraction versus .017 surface saturation at 288 K and one bar.
            const double humidity = inventory.water_column_humidity;
            const double water_saturation = humidity > 0 ? humidity * water_vapor_pressure(temperature) : 0;
            const double co2_saturation = vapor_pressure(temperature, 216.59, 518500,
                temperature < 216.59 ? 25000 : 16000, 304.13);
            phase.nitrogen_saturation = nitrogen_vapor_pressure(temperature);
            phase.gas = equilibrium_gases(phase.available, {co2_saturation, phase.nitrogen_saturation, water_saturation});
            co2 = phase.gas[0]; nitrogen = phase.gas[1]; water = phase.gas[2];
            phase.nitrogen_frost = cold && phase.available[1] - nitrogen > 1e-10 * std::max(1.0, phase.available[1]);
            phase.gas = {co2, nitrogen, water};
            AtmosphereComposition mixture(&p);
            const double total = co2 / .044 + nitrogen / .028 + water / .018;
            if (total > 0)
            {
                mixture.CO2_portion = co2 / .044 / total;
                mixture.N2_portion = nitrogen / .028 / total;
                mixture.H2O_portion = water / .018 / total;
            }
            const double radiative = surface_temperature(heating, p, co2 + nitrogen + water,
                authored_composition ? p.atm->comp : &mixture, phase.nitrogen_frost, &inventory);
            const double target = supplied_temperature ? p.temperature : radiative;
            phase.radiative_residual = temperature - radiative;
            phase.residual = temperature - target;
            phase.converged = std::abs(phase.residual) < 1e-6;
            return phase;
        };
        if (supplied_temperature || (cold && inventory.cold_temperature_k > 0))
            return at_temperature(supplied_temperature ? p.temperature : inventory.cold_temperature_k);

        // Bracket all sign changes instead of accepting an oscillating fixed-point
        // iteration. Reset gas from the conserved pools at every temperature, so
        // warming can re-evaporate condensates as well as cooling can freeze them.
        double seed = std::max(2.7, 255 * std::pow(flux, .25) + 33 * temperate + 450 * steam);
        if (cold)
        {
            const double nitrogen = column * retained[1];
            seed *= std::pow(1 + .75 * nitrogen_optical_depth(p, nitrogen), .25);
            if (nitrogen > nitrogen_vapor_pressure(seed)) seed = nitrogen_frost_temperature(flux, inventory);
        }
        const double ceiling = std::max(heating.effective, seed) + 650;
        Phase best = at_temperature(2.7);
        Phase previous = best;
        std::vector<Phase> roots;
        json alternatives = json::array();
        constexpr int samples = 128;
        for (int sample = 1; sample <= samples; ++sample)
        {
            Phase next = at_temperature(2.7 + (ceiling - 2.7) * sample / samples);
            if (std::abs(next.residual) < std::abs(best.residual)) best = next;
            if ((previous.residual <= 0 && next.residual >= 0) || (previous.residual >= 0 && next.residual <= 0))
            {
                const bool stable = previous.residual <= next.residual;
                Phase low = previous, high = next, root = previous;
                for (int iteration = 0; iteration < 64; ++iteration)
                {
                    root = at_temperature((low.climate + high.climate) * .5);
                    if (std::abs(root.residual) < 1e-8 || high.climate - low.climate < 1e-9) break;
                    if ((low.residual <= 0) == (root.residual <= 0)) low = root;
                    else high = root;
                }
                alternatives.push_back({{"temperature_k", root.climate}, {"residual_k", root.residual},
                    {"stable_crossing", stable}, {"converged", root.converged}});
                if (stable && root.converged) roots.push_back(root);
                if (std::abs(root.residual) < std::abs(best.residual)) best = root;
            }
            previous = next;
        }
        if (!roots.empty())
            best = *std::min_element(roots.begin(), roots.end(), [seed](const Phase& a, const Phase& b)
            {
                return std::abs(a.climate - seed) < std::abs(b.climate - seed);
            });
        best.equilibria = std::move(alternatives);
        return best;
    };
    const double belt = debris_bombardment_factor(s);
    const double instability = .2 * (belt - 1);
    const double cumulative = formation::bombardment(inventory.age_gyr, instability);
    const double incoming = std::min(.01, 1e-5 * (belt - 1) * inventory.impact_flux_scale * cumulative);
    std::array<double, 3> arrived{}, impact_lost{}, delivery_lost{}, delivery_retained{};
    auto& impacts = result.diagnostics["impacts"];
    if (full) impacts = {{"model", "excess_late_bombardment_v2"}, {"instability_scale", instability}, {"belt_factor", belt},
        {"excess_factor", belt - 1}, {"active", incoming > 0},
        {"impactor_mass_fraction", incoming}, {"reference_mass_fraction_per_4_5_gyr", 1e-5},
        {"mass_fraction_capped", incoming == .01},
        {"interpretation", "Excess_above_Solar_calibration;belt_proximity_is_not_a_measured_impact_flux"},
        {"assumptions", "Declining_excess_flux;early_instability_scenario;fixed_planet_mass;mid_history_phase_exposure"},
        {"source", "https://arxiv.org/abs/1910.10731"},
        {"calibration", "Heuristic_coefficients_not_the_published_impact_shoreline_fit"}};
    if (incoming > 0)
    {
        const auto formation = formation_delivery(s, p);
        // A comet-like encounter speed. q is approach speed / escape speed,
        // distinct from the gravitationally accelerated surface impact speed.
        const double q2 = std::min(1e6, G * stellar_mass * solar_mass
            / (formation.orbit_au * AU * velocity * velocity));
        double capture = 0, erosion_efficiency = 0;
        for (const auto& body : formation::impactors)
        {
            const double ratio = q2 * body.speed * body.speed;
            capture += body.weight / (1 + ratio);
            erosion_efficiency += body.weight * std::min(1., .03 * ratio);
            if (full) impacts["sources"][body.name] = {{"weight", body.weight}, {"speed_over_escape", std::sqrt(1 + ratio)}};
        }
        const double capacity = incoming * erosion_efficiency;
        const std::array<double, 3> composition = {inventory.impactor_co2_fraction,
            inventory.impactor_nitrogen_fraction, inventory.impactor_water_fraction};
        auto middle = pools;
        for (int i = 0; i < 3; ++i)
        {
            arrived[i] = incoming * composition[i];
            middle[i] += .5 * arrived[i] * capture;
        }
        const Phase reference = partition(middle);
        std::array<double, 3> gas_mass{}, mobile_mass{};
        double gas_total = 0, mobile_total = 0;
        for (int i = 0; i < 3; ++i)
        {
            gas_mass[i] = reference.gas[i] / column;
            mobile_mass[i] = std::max(0.0, reference.available[i] / column - gas_mass[i]);
            gas_total += gas_mass[i];
            mobile_total += mobile_mass[i];
        }
        // Allocate a finite erosion mass capacity: 90% gas, 10% mobile condensate.
        // Carbonates and deep water are outside these exposed pools. No pressure
        // suppression from crater rendering enters the physical impact exposure.
        const double gas_dose = .9 * capacity / std::max(1e-30, gas_total);
        const double surface_dose = .1 * capacity / std::max(1e-30, mobile_total);
        const auto survival = [](double dose)
        {
            return dose > 1e-8 ? -std::expm1(-dose) / dose : 1 - .5 * dose;
        };
        const char* species[] = {"CO2", "N2", "H2O"};
        for (int i = 0; i < 3; ++i)
        {
            const double gas_share = middle[i] > 0 ? std::clamp(gas_mass[i] / middle[i], 0.0, 1.0) : 0;
            const double surface_share = middle[i] > 0
                ? std::clamp(mobile_mass[i] / middle[i], 0.0, 1 - gas_share) : 0;
            const double protected_share = std::max(0.0, 1 - gas_share - surface_share);
            impact_lost[i] = pools[i] * (gas_share * -std::expm1(-gas_dose)
                + surface_share * -std::expm1(-surface_dose));
            // Integrate arrivals over each interval. Only subsequent steam episodes
            // can remove an impactor's water.
            const auto delivered = [&](double impact_dose, bool gas)
            {
                double retained = 0, time = 0, previous = 0;
                for (int j = 0; j < history.count; ++j)
                {
                    const auto& step = history.intervals[j];
                    time += step.duration;
                    const double fraction = j + 1 == history.count ? 1 : formation::bombardment(time, instability) / cumulative;
                    const double share = fraction - previous;
                    previous = fraction;
                    const double exposure = impact_dose * share + (i == 2
                        ? background * step.duration + steam_factor * step.steam_energy
                        : gas ? loss_rate * step.duration : 0);
                    retained = retained * std::exp(-exposure) + share * survival(exposure);
                }
                return retained;
            };
            delivery_retained[i] = arrived[i] * capture * (protected_share
                + gas_share * delivered(gas_dose, true) + surface_share * delivered(surface_dose, false));
            delivery_lost[i] = arrived[i] - delivery_retained[i];
            pools[i] = std::max(0.0, pools[i] - impact_lost[i]) + delivery_retained[i];
            impacts["species"][species[i]] = {{"arrived_mass_fraction", arrived[i]},
                {"prompt_escape_mass_fraction", arrived[i] * (1 - capture)},
                {"later_escape_mass_fraction", std::max(0.0, delivery_lost[i] - arrived[i] * (1 - capture))},
                {"retained_delivery_mass_fraction", delivery_retained[i]},
                {"original_impact_escape_mass_fraction", impact_lost[i]},
                {"gas_exposure_share", gas_share}, {"mobile_condensate_share", surface_share},
                {"protected_share", protected_share}};
        }
        impacts["approach_over_escape_speed"] = std::sqrt(q2);
        impacts["impact_over_escape_speed"] = std::sqrt(1 + q2);
        impacts["impactor_capture_fraction"] = capture;
        impacts["erosion_mass_per_impactor_mass"] = erosion_efficiency;
        impacts["erosion_capacity_mass_fraction"] = capacity;
        impacts["atmospheric_turnover_dose"] = gas_dose;
        impacts["condensate_turnover_dose"] = surface_dose;
    }
    const Phase phase = partition(pools);
    const double co2 = phase.gas[0], nitrogen = phase.gas[1], water = phase.gas[2];
    const double carbon_air = phase.carbon_air, climate_k = phase.climate;
    const double nitrogen_saturation = phase.nitrogen_saturation;
    const bool nitrogen_frost = phase.nitrogen_frost;
    const auto& available_columns = phase.available;
    const double accessible_water = pools[2];
    const double pressure = co2 + nitrogen + water;
    if (!std::isfinite(pressure)) return result;
    result.valid = true;
    result.pressure = pressure;
    result.co2_moles = co2 / 0.044;
    result.nitrogen_moles = nitrogen / 0.028;
    result.water_moles = water / 0.018;
    auto& diagnostic = result.diagnostics;
    // Conservation diagnostics keep the non-atmospheric reservoirs visible.
    const double mantle_share = std::exp(-inventory.age_gyr / release_time);
    result.diagnostics["reservoir_mass_fractions"] = json::object();
    const auto ledger = [&](int index, const char* species, double initial, double retained, double air_weight)
    {
        const double atmospheric = air_weight / column;
        result.diagnostics["reservoir_mass_fractions"][species] =
        {
            {"initial", initial}, {"delivered", arrived[index]},
            {"mantle", initial * mantle_share}, {"atmosphere", atmospheric},
            {"surface_storage", std::max(0.0, pools[index] + (index == 2 ? deep_water : 0) - atmospheric)},
            {"escaped", std::max(0.0, initial * (1 - mantle_share - retained))
                + impact_lost[index] + delivery_lost[index]}
        };
    };
    ledger(2, "H2O", inventory.water_mass_fraction, water_retention, water);
    diagnostic["status"] = "estimated";
    diagnostic["pressure_pa"] = result.pressure;
    diagnostic["climate_proxy_k"] = climate_k;
    const double condensed_water = std::max(0.0, accessible_water - water / column);
    // Ranking only consumes climate and the water budget. Keep the same physical
    // calculation for every candidate and build the complete report on selection.
    if (!full)
    {
        diagnostic["water_partition"]["surface_condensed_mass_fraction"] = condensed_water;
        return result;
    }
    diagnostic["uncapped_pressure_pa"] = pressure;
    diagnostic["pressure_basis"] = "retained_column";
    diagnostic["flux_earth"] = flux;
    diagnostic["water_column_humidity"] = inventory.water_column_humidity;
    diagnostic["phase_available_column_pa"] = available_columns;
    diagnostic["climate_model"] = "coupled_gray_radiation_and_volatile_partition_v1";
    diagnostic["climate_solution"] =
    {
        {"temperature_k", climate_k}, {"residual_k", phase.residual}, {"converged", phase.converged},
        {"radiative_residual_k", phase.radiative_residual},
        {"composition_source", authored_composition ? "supplied_mixture_with_equivalent_volatile_budget" : "conserved_volatile_budget"},
        {"temperature_reference", "stellar_semimajor_axis"},
        {"constraint", supplied_temperature ? "supplied_mean_temperature"
            : cold && inventory.cold_temperature_k > 0 ? "supplied_cold_temperature" : "radiative_equilibrium"},
        {"equilibria", phase.equilibria.is_null() ? json::array() : phase.equilibria},
        {"selection", "Stable_sign_crossing_nearest_legacy_initial_state;minimum_residual_if_no_stable_root"},
        {"limitations", "Empirical_gray_opacity;prescribed_weathering_law_and_column_humidity;no_runaway_or_ice_albedo_feedback"}
    };
    diagnostic["age_origin"] = "scenario_inventory";
    diagnostic["stellar_mass_assumed"] = !stellar_mass_known;
    diagnostic["metallicity_used"] = history.metal;
    diagnostic["metallicity_activity_sensitivity_assumed"] = history.sensitivity;
    diagnostic["irradiation_history"] =
    {
        {"model", "fixed_orbit_and_spectrum_phase_proxy_v1"}, {"evolved", history.evolved},
        {"white_dwarf", history.remnant}, {"contraction_gyr", history.contraction},
        {"turnoff_gyr", history.turnoff}, {"initial_flux_earth", history.early_flux},
        {"sequence_flux_earth", history.sequence_flux}, {"saturation_gyr", history.saturation},
        {"hot_gyr", history.hot}, {"hz_gyr", history.temperate}, {"cold_gyr", history.cold},
        {"steam_xuv_share", steam_share}, {"metallicity_extrapolated", history.metal && history.sensitivity < .3}
    };
    diagnostic["xuv_dose_solar"] = dose;
    diagnostic["heavy_release_and_retention"] = heavy_retention;
    diagnostic["water_release_and_retention"] = water_retention;
    diagnostic["release_and_retention_stage"] = "Before_excess_late_bombardment";
    diagnostic["carbon_atmospheric_share"] = carbon_air;
    diagnostic["regime"] = cold ? "cold_volatiles" : "terrestrial";
    diagnostic["budget_selection"] = {{"equilibrium_temperature_k", equilibrium},
        {"cold_below_k", cold_budget_temperature_k}};
    diagnostic["column_weight_pa"]["CO2"] = co2;
    diagnostic["column_weight_pa"]["N2"] = nitrogen;
    diagnostic["column_weight_pa"]["H2O"] = water;
    diagnostic["shoreline_metric"] = calculate_unified_metric(s, p);
    diagnostic["limitations"] = "Solar_System_scale_calibration;unknown_formation_and_rotation_history;secondary_inventory_and_primordial_H_He_are_alternative_scenarios;empirical_gray_climate";
    if (cold)
    {
        result.diagnostics["cold_volatiles"] =
        {
            {"model", cold_budget_model},
            {"escape_temperature_proxy_k", escape_temperature}, {"nitrogen_binding_parameter", binding_parameter},
            {"effective_loss_rate_gyr", loss_rate}, {"release_time_gyr", release_time},
            {"nitrogen_frost", nitrogen_frost},
            {"nitrogen_saturation_pa", std::isfinite(nitrogen_saturation) ? json(nitrogen_saturation) : json(nullptr)},
            {"temperature_source", inventory.cold_temperature_k > 0 ? "scenario" : "coupled_radiation_and_partition"},
            {"assumptions", "Titan_scale_nitrogen_inventory_and_effective_escape;N2_frost_energy_balance;no_explicit_methane_cycle_or_magnetospheric_sputtering"}
        };
    }
    ledger(0, "CO2", inventory.co2_mass_fraction, heavy_retention, co2);
    ledger(1, "N2", inventory.nitrogen_mass_fraction, heavy_retention, nitrogen);
    diagnostic["water_partition"] =
    {
        {"interior_recycled_mass_fraction", deep_water},
        {"surface_condensed_mass_fraction", condensed_water},
        {"all_surface_condensed_upper_bound", diagnostic["reservoir_mass_fractions"]["H2O"]["surface_storage"]},
        {"all_surface_alternative", "Set_surface_water_share_to_1_and_recalculate_including_vapor_partition"},
        {"interpretation", "Subdivisions_of_retained_non_atmospheric_H2O;not_extra_reservoirs"}
    };
    diagnostic["structure_scenarios"] = json::array(
    {
        {{"scenario", "volatile_poor_rock"}, {"pressure_pa", 0}, {"condition", "Inefficient_delivery_or_late_removal"}},
        {{"scenario", "rock_with_secondary_atmosphere"}, {"pressure_pa", result.pressure},
            {"condition", "Adopted_inventory_escape_and_weathering"}},
        {{"scenario", "water_rich_interior_and_surface"},
            {"water_mass_fraction_range", json::array({inventory.water_mass_fraction,
                std::max(inventory.water_mass_fraction, .5)})},
            {"condition", "Ice_delivery_or_migration;interior_and_surface_partition_degenerate"}},
        {{"scenario", "primordial_H_He_envelope"}, {"condition", "Envelope_evolution_alternative"},
            {"diagnostic", "primordial_envelope"}}
    });
    diagnostic["structure_interpretation"] = "Conditional_alternatives;no_calibrated_composition_probabilities";
    if (history.metal) result.diagnostics["metallicity_dex"] = s.metallicity;
    return result;
}

json CosmicShore::seasonal_volatiles(const json& budget, const ThermalOrbit& orbit,
    double mean_k, double response_seconds, double flux_reference, double internal_fraction)
{
    if (!budget.is_object() || !budget.contains("phase_available_column_pa")
        || !budget["phase_available_column_pa"].is_array() || budget["phase_available_column_pa"].size() != 3
        || !std::isfinite(mean_k) || mean_k <= 0 || !std::isfinite(response_seconds)
        || response_seconds < 0 || !std::isfinite(orbit.eccentricity) || orbit.eccentricity < 0
        || orbit.eccentricity >= 1 || !std::isfinite(orbit.period) || orbit.period <= 0
        || !std::isfinite(orbit.mean_anomaly) || !std::isfinite(flux_reference) || flux_reference <= 0
        || !std::isfinite(internal_fraction) || internal_fraction < 0 || internal_fraction > 1) return nullptr;
    std::array<double, 3> available{};
    for (size_t i = 0; i < available.size(); ++i)
    {
        if (!budget["phase_available_column_pa"][i].is_number()) return nullptr;
        available[i] = budget["phase_available_column_pa"][i].get<double>();
        if (!std::isfinite(available[i]) || available[i] < 0) return nullptr;
    }
    // Cache the periodic trajectory, not a time-step state: jumping simulation time or
    // opening another view cannot erase thermal/condensation history. No catalog-load work.
    constexpr size_t count = 256;
    struct Phase { double temperature = 0; std::array<double, 3> gas{}; };
    static thread_local std::array<Phase, count> curve{};
    const double humidity = budget.value("water_column_humidity", 1.0);
    if (!std::isfinite(humidity) || humidity < 0 || humidity > 1) return nullptr;
    static thread_local std::array<double, 11> previous{};
    static thread_local bool cached = false;
    static thread_local json summary;
    const std::array<double, 11> key = {available[0], available[1], available[2], orbit.eccentricity,
        orbit.period, mean_k, response_seconds, flux_reference, humidity, 2, internal_fraction};
    if (!cached || previous != key)
    {
        const double step = orbit.period / count;
        const double tau = std::max(1e-6, response_seconds);
        const double gain = -std::expm1(-step / tau);
        std::array<double, count> heating{};
        double final_flux = 0;
        for (size_t i = 0; i < count; ++i)
        {
            const double eccentric = orbit.eccentric_anomaly(2 * _pi * (i + .5) / count);
            heating[i] = internal_fraction + (1 - internal_fraction)
                * flux_reference / std::pow(1 - orbit.eccentricity * std::cos(eccentric), 2);
            final_flux += gain * (heating[i] - final_flux);
        }
        double thermal_flux = final_flux / -std::expm1(-orbit.period / tau);
        std::array<std::array<double, 3>, count> equilibrium{};
        for (size_t i = 0; i < count; ++i)
        {
            const double middle_flux = thermal_flux + (heating[i] - thermal_flux) * -std::expm1(-.5 * step / tau);
            thermal_flux += gain * (heating[i] - thermal_flux);
            const double temperature = curve[i].temperature = std::max(2.7, mean_k * std::pow(std::max(0.0, middle_flux), .25));
            auto& q = equilibrium[i];
            q = available;
            const double water_saturation = humidity > 0 ? humidity * water_vapor_pressure(temperature) : 0;
            const double co2_saturation = vapor_pressure(temperature, 216.59, 518500,
                temperature < 216.59 ? 25000 : 16000, 304.13);
            const double nitrogen_saturation = nitrogen_vapor_pressure(temperature);
            q = equilibrium_gases(available, {co2_saturation, nitrogen_saturation, water_saturation});
        }
        // Finite exchange gives distinct warming/cooling states at the same temperature.
        // Three-day condensation and thirty-day evaporation are explicit mixing scenarios,
        // not measured timescales or a substitute for cloud microphysics/latent-heat feedback.
        const double condensation_gain = -std::expm1(-step / (3 * 86400));
        const double evaporation_gain = -std::expm1(-step / (30 * 86400));
        double closure = 0;
        for (size_t species = 0; species < 3; ++species)
        {
            // The cycle map is monotone and contractive. Bracketing its fixed point
            // also works for short orbits whose exchange time spans many years.
            // The periodic state lies within the extrema of its forcing. A
            // constant zero target therefore stays exactly zero, without vapor
            // introduced by the finite precision of a wider search interval.
            double low = INFINITY, high = 0;
            for (const auto& target : equilibrium)
            {
                low = std::min(low, target[species]);
                high = std::max(high, target[species]);
            }
            for (int iteration = 0; iteration < 48; ++iteration)
            {
                double gas = (low + high) * .5, change = 0;
                for (size_t i = 0; i < count; ++i)
                {
                    const double target = equilibrium[i][species];
                    const double fraction = target < gas ? condensation_gain : evaporation_gain;
                    const double delta = fraction * (target - gas);
                    gas += delta;
                    change += delta;
                }
                if (change > 0) low = (low + high) * .5;
                else high = (low + high) * .5;
            }
            double gas = (low + high) * .5;
            const double start = gas;
            for (size_t i = 0; i < count; ++i)
            {
                const double target = equilibrium[i][species];
                const double tau = target < gas ? 3 * 86400.0 : 30 * 86400.0;
                curve[i].gas[species] = gas + (target - gas) * -std::expm1(-.5 * step / tau);
                gas += (target - gas) * -std::expm1(-step / tau);
            }
            closure = std::max(closure, std::abs(gas - start) / std::max(1.0, available[species]));
        }
        double minimum = INFINITY, maximum = 0, frozen = 0, liquid = 0, steam = 0;
        for (const auto& phase : curve)
        {
            minimum = std::min(minimum, phase.temperature);
            maximum = std::max(maximum, phase.temperature);
            if (phase.temperature < 273.16) frozen += 1.0 / count;
            else if (phase.temperature < 647.10 && phase.gas[2] < available[2] * .999) liquid += 1.0 / count;
            if (available[2] > 0 && phase.gas[2] >= available[2] * .999) steam += 1.0 / count;
        }
        summary =
        {
            {"model", "periodic_thermal_and_condensation_scenario_v1"},
            {"minimum_temperature_k", minimum}, {"maximum_temperature_k", maximum},
            {"frozen_temperature_time_fraction", frozen}, {"condensed_liquid_time_fraction", liquid},
            {"all_accessible_water_vapor_time_fraction", steam}, {"periodic_closure_relative", closure},
            {"phase_samples", count}, {"condensation_seconds", 3 * 86400}, {"evaporation_seconds", 30 * 86400},
            {"interpretation", "Global_seasonal_scenario_not_local_weather_or_a_measured_liquid_ocean"},
            {"limitations", "Fixed_seasonal_feedback_and_heat_capacity;local_surface_ice_is_integrated_separately"}
        };
        previous = key;
        cached = true;
    }
    double phase = std::fmod(orbit.mean_anomaly / (2 * _pi), 1.0);
    if (phase < 0) phase += 1;
    const double index = phase * count - .5;
    const int low = static_cast<int>(std::floor(index));
    const double mix = index - low;
    const auto& a = curve[(low + static_cast<int>(count)) % count];
    const auto& b = curve[(low + 1 + static_cast<int>(count)) % count];
    json result = summary;
    result["current_temperature_k"] = a.temperature + mix * (b.temperature - a.temperature);
    double pressure = 0;
    const char* names[] = {"CO2", "N2", "H2O"};
    for (size_t species = 0; species < 3; ++species)
    {
        const double gas = a.gas[species] + mix * (b.gas[species] - a.gas[species]);
        result["gas_column_pa"][names[species]] = gas;
        result["condensed_column_pa"][names[species]] = std::max(0.0, available[species] - gas);
        pressure += gas;
    }
    result["uncapped_pressure_pa"] = pressure;
    result["pressure_pa"] = pressure;
    return result;
}

json CosmicShore::surface_water_reference(const Planet& p)
{
    if (!p.surface_geology.is_object()) return nullptr;
    const auto reference = p.surface_geology.value("water_coverage_reference", json());
    if (reference == "earth")
    {
        constexpr double ocean_depth_m = 2622.106;
        const auto ocean = fill_basins(earth_basins, ocean_depth_m);
        return {{"ocean_coverage", ocean.covered_fraction}, {"equivalent_depth_m", ocean_depth_m}};
    }
    if (reference == "mars")
    {
        // Carr and Head (2015), doi:10.1002/2014GL062464, place 22 m of the
        // 34 m surface and near-surface water layer in the polar layered deposits.
        // Mapped deposits span about 0.8 and 1.4 million square km in the north and south.
        constexpr double mars_radius_m = 3389500;
        constexpr double polar_deposit_area_m2 = 2.2e12;
        constexpr double polar_depth_m = 22;
        // A warm pooling scenario using present MOLA relief as a proxy for ancient terrain.
        // The range brackets shallow and large seas. The full ancient inventory also
        // includes water that could have been frozen or stored underground.
        constexpr double low_depth_m = 100, central_depth_m = 200, high_depth_m = 500;
        const auto basin = fill_basins(mars_basins, central_depth_m);
        return {
            {"modern", {{"liquid_coverage", 0.0}, {"polar_equivalent_depth_m", polar_depth_m},
                {"polar_deposit_footprint", polar_deposit_area_m2 / (4 * _pi * mars_radius_m * mars_radius_m)}}},
            {"ancient", {{"equivalent_depth_m", central_depth_m}, {"pooled_coverage", basin.covered_fraction},
                {"waterline_m", basin.elevation_m}, {"depth_range_m", {low_depth_m, high_depth_m}},
                {"coverage_range", {fill_basins(mars_basins, low_depth_m).covered_fraction,
                    fill_basins(mars_basins, high_depth_m).covered_fraction}}}}
        };
    }
    return nullptr;
}

SurfaceWaterEstimate CosmicShore::estimate_surface_water(const Planet& p, const json& budget,
    const std::vector<double>& heights)
{
    SurfaceWaterEstimate result;
    if (!uses_rocky_map(p.type) || p.type == waterworld || p.type == hycean
        || !std::isfinite(calculate_escape_velocity(p)) || !budget.is_object()
        || !budget.contains("inventory") || !budget.contains("reservoir_mass_fractions")) return result;
    AtmosphericInventory inventory;
    if (!inventory.from_json(budget["inventory"])) return result;
    const auto& reservoirs = budget["reservoir_mass_fractions"];
    if (!reservoirs.is_object() || !reservoirs.contains("H2O") || !reservoirs["H2O"].is_object()
        || !reservoirs["H2O"].contains("surface_storage") || !reservoirs["H2O"]["surface_storage"].is_number()) return result;
    const double condensed = reservoirs["H2O"]["surface_storage"].get<double>();
    const double supplied_water = inventory.water_mass_fraction + reservoirs["H2O"].value("delivered", 0.0);
    if (!std::isfinite(supplied_water) || supplied_water < inventory.water_mass_fraction
        || !std::isfinite(condensed) || condensed < 0 || condensed > supplied_water) return result;
    double surface_fraction = condensed * inventory.surface_water_share;
    if (budget.contains("water_partition") && budget["water_partition"].is_object())
        surface_fraction = budget["water_partition"].value("surface_condensed_mass_fraction", surface_fraction);
    if (!std::isfinite(surface_fraction) || surface_fraction < 0 || surface_fraction > condensed) return result;
    const double depth = surface_fraction * (p.mass * 0.001)
        / (4 * _pi * p.volumetric_mean_radius * p.volumetric_mean_radius * 1000);
    const double gravity = G * p.mass / (p.volumetric_mean_radius * p.volumetric_mean_radius);
    // Yield-limited relief scales approximately as 1/g. Actual tectonics and interior
    // water cycling are unknown: https://arxiv.org/abs/1401.0720 and
    // https://doi.org/10.1007/s11214-025-01264-5 . Rendering relief is deliberately
    // separate from physical basin relief; otherwise its shallow bump maps flood too easily.
    const double relief = std::min(0.05 * p.volumetric_mean_radius, inventory.basin_relief_m * 9.80665 / gravity);
    if (!std::isfinite(depth) || depth < 0 || !std::isfinite(relief) || relief < 0) return result;
    double mean = 0, deviation = 0;
    for (double height : heights)
    {
        if (!std::isfinite(height) || height < 0 || height > 1) return result;
        mean += height / heights.size();
    }
    for (double height : heights) deviation += std::pow(height - mean, 2) / heights.size();
    deviation = std::sqrt(deviation);
    double coverage = 0, level = 0, represented_depth = 0;
    if (depth > 0)
    {
        if (relief == 0 || (!heights.empty() && deviation < 1e-12))
        {
            coverage = 1;
            level = 1;
            represented_depth = depth;
        }
        else if (!heights.empty())
        {
            const double target = depth * deviation / relief;
            const auto range = std::minmax_element(heights.begin(), heights.end());
            double low = *range.first, high = *range.second + target;
            for (int iteration = 0; iteration < 64; ++iteration)
            {
                const double middle = low + (high - low) * 0.5;
                double volume = 0;
                for (double height : heights) volume += std::max(0.0, middle - height) / heights.size();
                if (volume < target) low = middle;
                else high = middle;
            }
            const double raw_level = low + (high - low) * 0.5;
            level = std::clamp(raw_level, 0.0, 1.0);
            for (double height : heights)
            {
                coverage += raw_level > height ? 1.0 / heights.size() : 0;
                represented_depth += std::max(0.0, raw_level - height) * relief / deviation / heights.size();
            }
        }
        else
        {
            const auto basin = fill_basins(earth_basins, depth * earth_rms_relief_m / relief);
            const double z = (basin.elevation_m - earth_mean_elevation_m) / earth_rms_relief_m;
            coverage = basin.covered_fraction;
            // Initial procedural height scale only; sampled terrain replaces this waterline.
            level = coverage == 1 ? 1 : std::clamp(0.5 + 0.08 * z, 1e-6, 1.0);
            represented_depth = depth;
        }
    }
    if (!std::isfinite(level) || !std::isfinite(coverage) || !std::isfinite(represented_depth)) return result;
    result.valid = true;
    result.level = static_cast<float>(level);
    const json basis =
    {
        {"mass_g", p.mass}, {"radius_m", p.volumetric_mean_radius},
        {"condensed_mass_fraction", condensed}, {"surface_water_share", inventory.surface_water_share},
        {"basin_relief_m", inventory.basin_relief_m}
    };
    result.diagnostics =
    {
        {"model", "surface_water_v1"}, {"inventory", inventory.to_json()},
        {"condensed_mass_fraction", condensed}, {"surface_mass_fraction", surface_fraction},
        {"interior_storage_mass_fraction", condensed - surface_fraction},
        {"equivalent_depth_m", depth}, {"represented_depth_m", represented_depth},
        {"basin_relief_m", relief}, {"coverage_fraction", coverage}, {"level", result.level},
        {"terrain", heights.empty() ? "etopo_basin_prior" : "equal_area_samples"},
        {"terrain_samples", heights.size()}, {"coverage_includes_ice", true},
        {"water_density_kg_m3", 1000},
        {"basis", basis},
        {"interpretation", "scenario_estimate_with_assumed_basin_relief_and_surface_partition;not_a_liquid_ocean_detection"}
    };
    return result;
}
