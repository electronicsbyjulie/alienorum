#include "formation.h"
#include <algorithm>
#include <cmath>

namespace alienorum::formation
{
    Architecture architecture(const Star& host, const Planet& planet)
    {
        Architecture result;
        if (!planet.orbit || !(planet.orbit->semimajor_axis > 0)) return result;
        const double a = planet.orbit->semimajor_axis;
        // Statistical alternatives for ejection versus inward scattering. Use orbital
        // data and supplied strengths only, avoiding feedback from inferred radii.
        double scattering = host.multisys || host.is_orbit_multiple ? .15 : 0;
        if (host.has_disk && host.disk_inner_edge_sma > 0) scattering += .25 * std::min(1., a / host.disk_inner_edge_sma);
        double barrier = 0;
        for (int index : host.pl_indices)
        {
            if (!cels || index < 0 || index >= ncelobjs || !cels[index] || cels[index] == &planet
                || cels[index]->deleted || cels[index]->typeclass() != class_planet) continue;
            const auto& other = *static_cast<const Planet*>(cels[index]);
            if (!other.orbit || other.orbit->center != &host || !(other.orbit->semimajor_axis > 0)) continue;
            const double ratio = other.orbit->semimajor_axis / a;
            const double spacing = std::max(ratio, 1 / ratio);
            const double period = std::pow(spacing, 1.5);
            const double resonance = std::min(std::abs(period - 2), std::abs(period - 1.5));
            const double strength = other.mass_evidence == PlanetMeasurement::estimated ? other.msini : other.mass;
            const double giant = std::clamp(std::max(0., strength) / giant_mass_cutoff, 0., 1.);
            if (ratio > 1) barrier += giant / std::sqrt(ratio);
            scattering += (.08 + giant * (.3 + std::max(0., other.orbit->eccentricity))
                + .15 * std::exp(-resonance / .04)) / spacing;
        }
        result.filtering = -std::expm1(-barrier);
        result.stirring = -std::expm1(-scattering);
        return result;
    }

    namespace
    {
        struct Path
        {
            const char* name;
            Chemistry chemistry;
            double prior, birth_snowlines, time_Myr, migration_Myr, FUV, pebbles, embryos;
            double Al26, size_km, conductivity, collision, lifetime_Myr;
        };

        // Sparse sensitivity grid. Times, material shares and efficiencies are
        // assumed, not measured population frequencies. Remaining mass is planetesimals.
        constexpr Path paths[] =
        {
            {"Local assembly", Chemistry::CO_rich, .13, 0, 1, 1, 1e4, .1, .1, 1, 60, 2, .3, 3},
            {"Hydrated rock", Chemistry::reference, .55, 0, 2, 2, 1e3, .2, .2, 1, 25, 2, .1, 5},
            {"Drifting pebbles", Chemistry::organic, .10, .65, 2, 2, 1e3, .8, .05, .5, 20, 2, .15, 5},
            {"Inward migration", Chemistry::reduced, .10, 5, 3, 4, 10, .3, .5, .1, 40, 3, .05, 7},
            {"Early radioactive heating", Chemistry::oxidized, .06, 1.4, .45, 2, 1e4, .05, .2, 2, 100, 1, .3, 3},
            {"Giant impacts", Chemistry::CO2_rich, .06, 1, 2, 3, 1e3, .1, .7, 1, 50, 2, 4, 6}
        };

        struct Load
        {
            double H2O = 0, carbon = 0, nitrogen = 0, ammonia_N = 0, H2S = 0, carrier_mass = 0;
        };

        Load material(const Solids& s, const DiskCell& cell)
        {
            // Carbon and nitrogen are elemental masses, including NH3 and salts.
            const double organic = 1 / (1 + std::pow(cell.temperature / 450, 8));
            const double ammonia = s.NH3 * cell.NH3;
            return {18.015 * s.H2O * cell.H2O,
                12.011 * (s.CO * cell.CO + s.CO2 * cell.CO2 + s.CH4 * cell.CH4 + organic * s.organic_C),
                14.007 * (2 * s.N2 * cell.N2 + ammonia + s.NH4SH * cell.NH4SH + organic * s.organic_N),
                14.007 * ammonia, 34.08 * s.H2S * cell.H2S,
                // Include the other atoms bound to the C and N above in total solid mass.
                15.999 * (s.CO * cell.CO + 2 * s.CO2 * cell.CO2)
                    + 1.008 * (4 * s.CH4 * cell.CH4 + 3 * ammonia) + 37.10 * s.NH4SH * cell.NH4SH};
        }
    }

    Histories histories(const Star& host, const Planet& planet, const AtmosphericInventory& baseline,
        const json& chemistry, Architecture system)
    {
        Histories result{};
        const double m = std::clamp(host.mass > 0 ? host.mass / solar_mass : 1., .08, 10.);
        const double mass = planet.mass > 0 ? planet.mass / earth_mass : 1.;
        const double orbit = planet.orbit && planet.orbit->semimajor_axis > 0 ? planet.orbit->semimajor_axis / AU : 1.;
        const double hill = std::min(.45, 5 * std::cbrt(mass * earth_mass / (3 * m * solar_mass)));
        const auto atoms = elements(chemistry);
        const double snow = 2.7 * m;
        double total = 0;
        for (size_t i = 0; i < result.size(); ++i)
        {
            const auto& path = paths[i];
            const auto s = condense(atoms, path.chemistry);
            auto& h = result[i];
            h.name = path.name;
            h.weight = path.prior;
            h.FUV_G0 = path.FUV;
            h.birth_AU = std::max(orbit, path.birth_snowlines * snow);
            h.core = s.core_share;
            h.inventory = baseline;
            h.final_AU = orbit;
            h.formation_Myr = path.time_Myr;
            h.disk_lifetime_Myr = path.lifetime_Myr;
            h.migration_Myr = std::min(path.migration_Myr, path.lifetime_Myr - path.time_Myr);
            h.pebble_share = path.pebbles;
            h.embryo_share = path.embryos;
            const double planetesimals = 1 - path.pebbles - path.embryos;
            const double passage = 1 - system.filtering;
            const double scattered = system.stirring * (i == 5 ? .05 : .35);
            if (i == 2) h.weight *= .1 + .9 * passage;
            if (i == 3) h.weight *= 1 + scattered;
            if (i == 5) h.weight *= 1 + system.stirring;
            total += h.weight;
            // 26Al decay (mean life 1.03 Myr) versus conductive cooling.
            // Diffusivity = conductivity / volumetric heat capacity. See 1902.04026.
            const double diffusion_Myr = path.size_km * path.size_km * 1e6 * 2e6
                / (path.conductivity * 3.15576e13);
            h.heating = path.Al26 * std::exp(-path.time_Myr / 1.03) * diffusion_Myr / (diffusion_Myr + 1.03);
            const double hydrated = std::exp(-4 * h.heating);
            Load load;
            double normalization = 0;
            // Equal growth epochs over the gas disk lifetime. Sample feeding zones
            // with Sigma proportional to r^-1.5 and the annular area element.
            for (double epoch : {.125, .375, .625, .875})
            {
                const double t = path.time_Myr + epoch * (path.lifetime_Myr - path.time_Myr);
                const double progress = std::min(1., (t - path.time_Myr) / h.migration_Myr);
                const double center = h.birth_AU * std::pow(orbit / h.birth_AU, progress);
                const auto sample = [&](double radius, double weight, double survival)
                {
                    const auto cell = disk_cell(m, radius, t, path.FUV, 1.8e-4 * s.H2O / 7.);
                    const auto supply = material(s, cell);
                    normalization += weight;
                    load.H2O += weight * survival * supply.H2O;
                    load.carbon += weight * survival * supply.carbon;
                    load.nitrogen += weight * survival * supply.nitrogen;
                    load.carrier_mass += weight * survival * supply.carrier_mass;
                    load.H2S += weight * survival * supply.H2S;
                    load.ammonia_N += weight * survival * supply.ammonia_N;
                };
                for (int j = -2; j <= 2; ++j)
                {
                    const double r = center * (1 + .5 * j * hill);
                    const double weight = 1 / std::sqrt(r / center);
                    sample(r, planetesimals * weight, hydrated);
                    sample(r, path.embryos * weight * (1 - scattered), std::sqrt(hydrated));
                    sample(std::max(r, 2 * snow), path.embryos * weight * scattered, std::sqrt(hydrated));
                    // Drifting pebbles lose ice across each front. A portion of the
                    // vapor returns to the cold side (1702.02151). Count each atom once.
                    const double source = std::max(2 * r, 2 * snow);
                    const auto local = disk_cell(m, r, t, path.FUV, 1.8e-4 * s.H2O / 7.);
                    const auto outer = disk_cell(m, source, t, path.FUV, 1.8e-4 * s.H2O / 7.);
                    const auto transport = [&](double inner, double original)
                    {
                        const double lost = std::max(0., original - inner);
                        return std::min(inner, original) + lost * (.005 + .35 * inner);
                    };
                    const DiskCell drift{local.temperature, transport(local.H2O, outer.H2O),
                        transport(local.CO2, outer.CO2), transport(local.CO, outer.CO), transport(local.CH4, outer.CH4),
                        transport(local.N2, outer.N2), transport(local.NH3, outer.NH3), transport(local.H2S, outer.H2S),
                        transport(local.NH4SH, outer.NH4SH)};
                    const auto pebbles = material(s, drift);
                    const double amount = path.pebbles * weight * passage;
                    normalization += amount;
                    load.H2O += amount * pebbles.H2O;
                    load.carbon += amount * pebbles.carbon;
                    load.nitrogen += amount * pebbles.nitrogen;
                    load.carrier_mass += amount * pebbles.carrier_mass;
                    load.H2S += amount * pebbles.H2S;
                    load.ammonia_N += amount * pebbles.ammonia_N;
                }
            }
            h.NH3_share = load.nitrogen > 0 ? load.ammonia_N / load.nitrogen : 0;
            const double dry = normalization * s.rock_mass + load.carrier_mass + load.H2S + load.carbon + load.nitrogen;
            h.H2S_share = load.H2S / (dry + load.H2O);
            // The central scenario uses the calibrated reference delivery and storage.
            if (i == 1)
            {
                h.initial_water = baseline.water_mass_fraction;
                h.trapped = h.dissolved = 1 - baseline.surface_water_share;
                continue;
            }
            const double binding = std::pow(mass, .73);
            h.impact_loss = -std::expm1(-path.collision / (.3 + binding));
            h.initial_water = load.H2O / (dry + load.H2O);
            const double retained = 1 - h.impact_loss;
            const double water = load.H2O * retained;
            // Magma ocean: dissolved water partitions into crystallizing minerals
            // and outgassed steam. Early steam escape precedes later mantle release.
            h.dissolved = binding / (binding + .5);
            h.trapped = h.dissolved * (.5 + .45 * path.embryos);
            const double steam = 1 - h.trapped;
            h.steam_loss = steam * -std::expm1(-.08 * m * m / (orbit * orbit * binding));
            h.inventory.water_mass_fraction = std::min(.7, water * (1 - h.steam_loss) / (dry + water * (1 - h.steam_loss)));
            h.inventory.surface_water_share = (steam - h.steam_loss) / (1 - h.steam_loss);
            // Only an accessible fraction of C and N reaches secondary reservoirs.
            const double accessible = retained / (dry + water * (1 - h.steam_loss));
            h.inventory.co2_mass_fraction = std::min(.05, load.carbon * accessible * .01 * 44 / 12);
            h.inventory.nitrogen_mass_fraction = std::min(.01, load.nitrogen * accessible * .001);
        }
        for (auto& h : result) h.weight /= total;
        return result;
    }

    json History::describe() const
    {
        return {{"path", name}, {"prior", weight}, {"birth_AU", birth_AU}, {"FUV_G0", FUV_G0},
            {"core_share", core}, {"NH3_share_of_delivered_N", NH3_share}, {"Al26_heating_index", heating},
            {"impact_loss_share", impact_loss}, {"early_steam_loss_share", steam_loss},
            {"disk_lifetime_Myr", disk_lifetime_Myr}, {"final_AU", final_AU}, {"formation_Myr", formation_Myr}, {"migration_Myr", migration_Myr},
            {"pebble_share", pebble_share}, {"embryo_share", embryo_share}, {"H2S_in_solids", H2S_share},
            {"preimpact_H2O", initial_water}, {"dissolved_share", dissolved}, {"trapped_share", trapped},
            {"steam_retained_share", 1 - trapped - steam_loss},
            {"H2O", inventory.water_mass_fraction}, {"CO2_equivalent", inventory.co2_mass_fraction},
            {"N2_equivalent", inventory.nitrogen_mass_fraction}};
    }

    void impact_composition(AtmosphericInventory& inventory, const json& chemistry, double belt_AU, double m)
    {
        const auto solids = condense(elements(chemistry), Chemistry::reference);
        // Rocky, hydrated, carbonaceous, icy, cometary and embryo sources.
        double H2O = 0, CO2 = 0, N = 0;
        for (const auto& body : impactors)
        {
            const auto cell = disk_cell(m, std::min(belt_AU, body.birth_snowlines * 2.7 * m), 3, 1e3, 1.8e-4);
            const auto source = material(solids, cell);
            const double factor = body.weight / (solids.rock_mass + source.carrier_mass + source.H2O + source.carbon + source.nitrogen + source.H2S);
            H2O += factor * source.H2O;
            CO2 += factor * source.carbon * .25;
            N += factor * source.nitrogen * .1;
        }
        inventory.impactor_water_fraction = H2O;
        inventory.impactor_co2_fraction = CO2;
        inventory.impactor_nitrogen_fraction = N;
    }

    double bombardment(double age_Gyr, double instability)
    {
        // Integral of declining flux with a possible early instability pulse.
        const auto integrated = [&](double t)
        {
            return .15 * t - .85 * std::expm1(-t / .35)
                + instability * (std::erf((t - .65) / .12) + std::erf(.65 / .12));
        };
        return integrated(age_Gyr) / integrated(4.5);
    }
}
