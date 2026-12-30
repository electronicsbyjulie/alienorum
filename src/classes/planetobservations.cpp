#include "planetobservations.h"
#include "planet.h"
#include "exoplanetstatus.h"
#include "cons.h"
#include <cmath>
#include <fstream>
#include <sstream>
#include <filesystem>
#include <atomic>
#include <map>

namespace alienorum::observations
{
    namespace
    {
        const json& field(const json& parent, const char* name)
        {
            static const json empty;
            const auto it = parent.find(name);
            return it == parent.end() ? empty : *it;
        }

        double number(const json& parent, const char* name, double fallback = NAN)
        {
            const auto& value = field(parent, name);
            return value.is_number() ? value.get<double>() : fallback;
        }

        const json& catalog()
        {
            // Temporary catalog roots may not carry this optional data.
            static const json absent = json::object();
            static std::atomic<bool> loaded{false};
            std::error_code error;
            if (!loaded && !std::filesystem::exists("catalogs/planet_observations.json", error)) return absent;
            static const json records = []()
            {
                std::ifstream input("catalogs/planet_observations.json");
                if (!input) return json::object();
                auto source = json::parse(input, nullptr, false);
                if (number(source, "schema") != 1 || !field(source, "records").is_object()) return json::object();
                return std::move(source["records"]);
            }();
            loaded = true;
            return records;
        }

        double measured(const json& value)
        {
            return number(value, "limit", 0) == 0 ? number(value, "value") : NAN;
        }
    }

    const json& data(const Planet& planet)
    {
        return field(planet.classification_evidence, "published_observations");
    }

    void attach(Planet& p, const std::string& name, double period_days, double ra, double dec)
    {
        const auto& records = catalog();
        if (records.empty()) return;
        auto it = records.find(exoplanet_status_key(name));
        const double period = it != records.end() ? number(*it, "period_days") : NAN;
        const bool alias = it == records.end()
            || (period > 0 && period_days > 0 && std::abs(period_days / period - 1) > .02);
        if (alias)
        {
            // Some merged catalogs change the planet letter or adopt a different
            // host designation. Require both sky position and a unique period.
            if (!(period_days > 0 && std::isfinite(ra) && std::abs(dec) <= 90)) return;
            // Binary components such as Ba and Bb share a sky position and
            // period. Only a designation match can identify the member.
            const auto component = [](const std::string& label)
            {
                const size_t n = label.size();
                return n >= 3 && label[n - 3] == ' ' && label[n - 2] != 'A'
                    && std::isupper(static_cast<unsigned char>(label[n - 2]))
                    && std::islower(static_cast<unsigned char>(label[n - 1]));
            };
            if (component(name)) return;
            static const auto index = [&records]()
            {
                std::multimap<double, json::const_iterator> by_period;
                for (auto candidate = records.begin(); candidate != records.end(); ++candidate)
                {
                    const auto days = number(*candidate, "period_days");
                    if (days > 0) by_period.emplace(days, candidate);
                }
                return by_period;
            }();
            it = records.end();
            const double rad = std::acos(-1.) / 180;
            for (auto pos = index.lower_bound(period_days * .998); pos != index.end()
                && pos->first <= period_days * 1.002; ++pos)
            {
                const auto& label = field(*pos->second, "name");
                if (!label.is_string() || component(label.get_ref<const std::string&>())) continue;
                const auto& sky = field(*pos->second, "position_deg");
                if (!sky.is_array() || sky.size() != 2 || !sky[0].is_number() || !sky[1].is_number()) continue;
                const double latitude = sky[1].get<double>();
                const double longitude = std::remainder(sky[0].get<double>() - ra, 360.);
                const double haversine = std::pow(std::sin((latitude - dec) * rad / 2), 2)
                    + std::cos(latitude * rad) * std::cos(dec * rad) * std::pow(std::sin(longitude * rad / 2), 2);
                if (haversine > std::pow(std::sin(20 * rad / 7200), 2)) continue;
                if (it != records.end()) return;
                it = pos->second;
            }
        }
        if (it == records.end() || !it->is_object()) return;
        auto& source = p.classification_evidence["published_observations"] = *it;
        if (alias) source["match"] = "unique_period_and_position";
        for (const auto& study : field(source, "studies"))
        {
            const auto& bond = field(study, "Bond");
            if (!std::isfinite(p.bond_albedo) && bond.is_array() && !bond.empty()
                && bond[0].is_number() && bond[0] >= 0 && bond[0] <= 1) p.bond_albedo = bond[0];
        }

        // Use one transit constraint only. A published radius normally comes
        // from these same observations. Depth alone assumes a uniform star.
        if (p.radius_evidence == PlanetMeasurement::observed) return;
        const auto& nasa = field(source, "NASA");
        const auto& star = field(nasa, "star_radius_solar");
        const auto& ratio = field(nasa, "radius_ratio");
        const auto& depth = field(nasa, "transit_percent");
        const double R = measured(star) * solar_radius;
        const bool direct = measured(ratio) > 0 || (!(measured(depth) > 0) && number(ratio, "value") > 0);
        const double limit = number(direct ? ratio : depth, "limit", 0);
        const double k = direct ? number(ratio, "value") : std::sqrt(number(depth, "value") / 100);
        if (!(R > 0 && k > 0 && k < 1 && std::isfinite(R))) return;
        const auto uncertainty = [&](const char* side)
        {
            const double stellar = number(star, side, 0) * solar_radius;
            const double transit = direct ? number(ratio, side, 0) : number(depth, side, 0) / (200 * k);
            // First-order independent errors. Depth-only radii also carry a
            // geometry allowance for limb darkening, dilution and impact parameter.
            const double sigma = std::hypot(k * stellar, R * transit);
            return std::hypot(sigma, R * k * (direct && sigma > 0 ? 0 : .1));
        };
        if (limit != 0)
        {
            // NASA uses +1 for an upper limit and -1 for a lower limit.
            source["radius_limit"] = {{"direction", limit}, {"radius_m", R * k},
                {"sigma_m", uncertainty(limit > 0 ? "upper" : "lower")}};
            return;
        }
        if (p.volumetric_mean_radius > 0)
        {
            source["superseded_radius_m"] = p.volumetric_mean_radius;
            if (std::isfinite(p.radius_error_upper)) source["superseded_upper_m"] = p.radius_error_upper;
            if (std::isfinite(p.radius_error_lower)) source["superseded_lower_m"] = p.radius_error_lower;
        }
        source["radius_basis"] = direct ? "transit_radius_ratio" : "uniform_disk_depth";
        p.volumetric_mean_radius = R * k;
        p.radius_error_upper = uncertainty("upper");
        p.radius_error_lower = -uncertainty("lower");
        p.radius_evidence = PlanetMeasurement::observed;
        p.radius_estimate_supplied = false;
        p.transiting = true;
    }

    double redistribution(const Planet& p, double internal)
    {
        if (!uses_gaseous_map(p.type) || !(internal >= 0 && internal < 1)) return NAN;
        for (const auto& study : field(data(p), "studies"))
        {
            const auto& day = field(study, "day_K");
            const auto& night = field(study, "night_K");
            if (!day.is_array() || !night.is_array() || day.empty() || night.empty()
                || !day[0].is_number() || !night[0].is_number()) continue;
            const double Td = day[0], Tn = night[0];
            if (!(Td > 0 && Tn >= 0 && Tn <= Td)) continue;
            // Gray approximation for the measured day/night contrast. Projected
            // disk integration of LocalClimate's illumination gives <mu> = 2/3
            // on the dayside. The nightside receives internal and transported flux.
            const double q = std::pow(Tn / Td, 4);
            const double uniform = 8 * q / (3 + 5 * q);
            return std::clamp((uniform - internal) / (1 - internal), 0., 1.);
        }
        return NAN;
    }

    double peer_mass(const Planet& p)
    {
        const auto& peers = field(data(p), "analogs");
        const double reference = number(peers, "radius_earth");
        const double mass = number(peers, "median_earth");
        if (!(reference > 0 && mass > 0 && std::isfinite(mass))) return NAN;
        if (std::abs(p.volumetric_mean_radius / (reference * earth_radius) - 1) > .05) return NAN;
        const double period = number(data(p), "period_days");
        if (p.orbit && period > 0 && p.orbit->period > 0 && std::abs(p.orbit->period / (period * oneday) - 1) > .02)
            return NAN;
        return mass * earth_mass;
    }

    json envelope_gases(const json& record)
    {
        // Apply reviewed retrieval medians to the observable envelope. Leave
        // the elemental inventory and any supplied composition untouched.
        double CH4 = .005, CO2 = 0;
        for (const auto& study : field(record, "studies"))
        {
            const auto fraction = [&](const char* gas, double fallback)
            {
                const auto& measurement = field(field(study, "log10_mixing"), gas);
                if (!measurement.is_array() || measurement.empty() || !measurement[0].is_number()) return fallback;
                const double value = measurement[0];
                return value <= 0 && std::isfinite(value) ? std::pow(10., value) : fallback;
            };
            CH4 = fraction("CH4", CH4);
            CO2 = fraction("CO2", CO2);
        }
        if (CH4 + CO2 >= 1 || (CH4 == .005 && CO2 == 0)) return {{"H2", .85}, {"He", .145}, {"CH4", .005}};
        const double remainder = (1 - CH4 - CO2) / .995;
        return {{"H2", .85 * remainder}, {"He", .145 * remainder}, {"CH4", CH4}, {"CO2", CO2}};
    }

    void photometry(Planet& p)
    {
        const double geometric = number(field(data(p), "EU"), "geometric_albedo");
        if (geometric >= 0 && std::isfinite(geometric))
        {
            if (geometric > 0) p.set_geometric_albedo(geometric);
            else
            {
                p.albedo = 0;
                p.absolute_magnitude = 99;
            }
        }
    }

    double log_weight(const json& record, bool primary, double pressure_Pa, const json& gases)
    {
        // A sensitivity assumption, not a conversion of published significance
        // to odds. Apply at most one penalty across overlapping reanalyses.
        constexpr double conflict = -2.302585092994046;
        for (const auto& study : field(record, "studies"))
        {
            const auto& H2 = field(study, "H2_rich");
            const bool rich = number(gases, "H2", primary ? .85 : 0) >= number(study, "H2_min", .5);
            if ((H2 == "disfavored" && rich) || (H2 == "favored" && !rich)) return conflict;
            // A cloud reference level is not a surface pressure.
            if (primary) continue;
            if (pressure_Pa > number(study, "pressure_above_Pa")) return conflict;
            for (const auto& exclusion : field(study, "disfavored"))
            {
                if (pressure_Pa < number(exclusion, "min_Pa", 0)
                    || pressure_Pa > number(exclusion, "max_Pa", INFINITY)) continue;
                for (const char* gas : {"CO2", "H2O"})
                    if (number(gases, gas, 0) >= number(exclusion, gas)) return conflict;
            }
        }
        return 0;
    }

    std::string description(const Planet& p)
    {
        const auto& record = data(p);
        if (!record.is_object()) return {};
        std::ostringstream out;
        const auto& nasa = field(record, "NASA");
        const auto& screen = field(field(p.classification_evidence, "joint_inference"), "observation_screen");
        if (number(screen, "selected_factor") < 1)
            out << "\nThis scenario conflicts with a published atmospheric constraint.";
        const auto& peers = field(record, "analogs");
        if (field(field(p.classification_evidence, "joint_inference"), "peer_mass_used") == true)
            out << "\nFormation reference from " << number(peers, "count") << " similar planets (median "
                << number(peers, "median_earth") << " Earth masses).";
        if (record.contains("radius_basis")) out << "\nRadius inferred from NASA transit photometry.";
        const auto show = [&](const char* key, const char* label, const char* unit)
        {
            const auto& measure = field(nasa, key);
            const double value = number(measure, "value"), limit = number(measure, "limit", 0);
            if (!std::isfinite(value)) return;
            out << "\n" << label << (limit > 0 ? " < " : limit < 0 ? " > " : " ") << value << unit;
        };
        show("radius_ratio", "NASA planet/star radius ratio", "");
        show("transit_percent", "NASA transit depth", "%");
        show("eclipse_percent", "NASA eclipse depth", "%");
        show("projected_obliquity_deg", "Projected spin-orbit angle", " degrees");
        const auto& spectra = field(record, "spectra");
        for (auto it = spectra.begin(); it != spectra.end(); ++it)
            out << "\nNASA " << it.key() << " spectra " << number(*it, "count");
        const auto& temperatures = field(field(record, "espbritemp"), "samples");
        if (temperatures.is_array() && !temperatures.empty())
        {
            out << "\nNASA eclipse brightness temperatures " << number(temperatures.front(), "value");
            if (temperatures.size() > 1) out << " to " << number(temperatures.back(), "value");
            out << " K across reported bands";
        }
        const auto& eu = field(record, "EU");
        const double temperature = number(eu, "temp_measured");
        if (temperature > 0) out << "\nExoplanet.eu reported temperature " << temperature << " K (measurement context varies)";
        const double geometric = number(eu, "geometric_albedo");
        if (geometric >= 0) out << "\nExoplanet.eu geometric albedo " << geometric;
        const auto& listed = field(eu, "species_listed");
        if (listed.is_array() && !listed.empty())
        {
            out << "\nExoplanet.eu entries (may include disputed species)";
            for (const auto& species : listed)
                if (species.is_string()) out << " " << species.get<std::string>();
        }
        for (const auto& study : field(record, "studies"))
        {
            if (field(study, "arxiv").is_string()) out << "\narXiv " << study["arxiv"].get<std::string>();
            if (field(study, "H2_rich") == "disfavored") out << " disfavors a hydrogen-rich atmosphere.";
            if (field(study, "H2_rich") == "favored") out << " favors a hydrogen-rich atmosphere.";
            for (const char* label : {"reported", "disputed"})
            {
                const auto& species = field(study, label);
                if (!species.is_array()) continue;
                out << " " << label;
                for (const auto& gas : species)
                    if (gas.is_string()) out << " " << gas.get<std::string>();
            }
            if (study.contains("disfavored")) out << " constrains CO2 and H2O at specific pressures.";
            if (study.contains("pressure_above_Pa")) out << " disfavors pressures above " << number(study, "pressure_above_Pa") / 1e5 << " bar.";
            for (const char* side : {"day_K", "night_K"})
            {
                const auto& T = field(study, side);
                if (T.is_array() && T.size() >= 2 && T[0].is_number() && T[1].is_number())
                    out << (side[0] == 'd' ? "\nDayside" : "\nNightside") << " brightness temperature "
                        << T[0].get<double>() << " +/- " << T[1].get<double>() << " K";
            }
            if (study.contains("night_upper_K")) out << "\nNightside brightness below " << number(study, "night_upper_K") << " K (1 sigma)";
            const auto& bond = field(study, "Bond");
            if (bond.is_array() && !bond.empty() && bond[0].is_number()) out << "\nPhase curve Bond albedo " << bond[0].get<double>();
        }
        return out.str();
    }
}
