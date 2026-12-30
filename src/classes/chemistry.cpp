#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <unordered_map>
#include "chemistry.h"
#include "formation.h"
#include "cat.h"
#include "star.h"
#include "numeric.h"

using namespace alienorum;

namespace
{
    double numeric(const json& object, const std::string& key)
    {
        auto it = object.find(key);
        if (it == object.end() || !it->is_number()) return NAN;
        const double value = it->get<double>();
        return std::isfinite(value) ? value : NAN;
    }

    std::string text_field(const json& object, const std::string& key)
    {
        auto it = object.find(key);
        return it != object.end() && it->is_string() ? it->get<std::string>() : std::string();
    }

    std::string normalized(const std::string& name)
    {
        std::string result;
        for (unsigned char c : name) if (c != ' ' && c != '-') result += std::tolower(c);
        return result;
    }

    double abundance_log(const json& elements, const json& solar, const std::string& element)
    {
        if (!elements.contains(element) || !elements[element].is_object()) return NAN;
        const json& measurement = elements[element];
        if (text_field(measurement, "quality") != "accepted") return NAN;
        const std::string ratio = text_field(measurement, "ratio");
        double value = numeric(measurement, "dex");
        if (ratio == "[" + element + "/Fe]" && element != "Fe")
        {
            if (!elements.contains("Fe") || text_field(elements["Fe"], "ratio") != "[Fe/H]" ||
                text_field(elements["Fe"], "quality") != "accepted") return NAN;
            value += numeric(elements["Fe"], "dex");
        }
        else if (ratio != "[" + element + "/H]") return NAN;
        return value + numeric(solar, element);
    }

    double iron_proxy(const json& elements, const json& solar)
    {
        const double fe_si = pow(10.0, abundance_log(elements, solar, "Fe") - abundance_log(elements, solar, "Si"));
        const double mg_si = pow(10.0, abundance_log(elements, solar, "Mg") - abundance_log(elements, solar, "Si"));
        if (!std::isfinite(fe_si) || !std::isfinite(mg_si) || fe_si <= 0 || mg_si <= 0 || mg_si > 2) return NAN;
        const double iron = 55.845 * fe_si;
        const double silicates = 24.305 * mg_si + 28.085 + 15.999 * (mg_si + 2);
        return iron / (iron + silicates);
    }

    const json& classification_model()
    {
        // A separate entry per working directory keeps fixture data isolated from the app.
        static std::mutex mutex;
        static std::map<std::string, json> models;
        const std::string path = std::filesystem::absolute("catalogs/NASA/classification_model.json").string();
        std::lock_guard<std::mutex> lock(mutex);
        auto found = models.find(path);
        if (found != models.end()) return found->second;
        std::ifstream input(path);
        json model = input ? json::parse(input, nullptr, false) : json(nullptr);
        if (!model.is_object()) model = json::object();
        return models.emplace(path, std::move(model)).first->second;
    }
}

bool Star::calibrated_iron_abundance(double& value, double& uncertainty) const
{
    if (metallicity_ratio != MetallicityRatio::FeH || !std::isfinite(metallicity)) return false;
    value = metallicity;
    if (fictional_origin.is_object())
    {
        // A generated abundance is an assigned physical value, without observational error bars.
        uncertainty = 0;
        return true;
    }
    if (!std::isfinite(metallicity_error_upper) || !std::isfinite(metallicity_error_lower) ||
        metallicity_source.empty() || metallicity_source.rfind("XHIP V/137D C", 0) == 0) return false;
    uncertainty = fmax(fabs(metallicity_error_upper), fabs(metallicity_error_lower));
    return true;
}

json Star::chemistry_diagnostics() const
{
    json result = json::array();
    if (!stellar_abundances.is_object()) return result;
    for (const auto& item : stellar_abundances.items())
    {
        const json& bundle = item.value();
        if (!bundle.is_object() || !bundle.contains("elements") || !bundle["elements"].is_object() ||
            !bundle.contains("solar") || !bundle["solar"].is_object()) continue;
        const json& elements = bundle["elements"];
        const json& solar = bundle["solar"];
        json diagnostic =
        {
            {"source", item.key()}, {"solar_scale", text_field(bundle, "solar_scale")},
            {"uncertainty_interpretation", "approximate_input_scales_without_inter_measurement_covariance"}
        };
        const auto ratio = [&](const std::string& label, const std::string& first, const std::string& second)
        {
            const double logarithm = abundance_log(elements, solar, first) - abundance_log(elements, solar, second);
            if (!std::isfinite(logarithm) || fabs(logarithm) > 8) return;
            const double value = pow(10.0, logarithm);
            std::map<std::string, double> weights;
            weights[first] += 1;
            weights[second] -= 1;
            if (text_field(elements[first], "ratio") == "[" + first + "/Fe]" && first != "Fe") weights["Fe"] += 1;
            if (text_field(elements[second], "ratio") == "[" + second + "/Fe]" && second != "Fe") weights["Fe"] -= 1;
            double variance = 0;
            bool error_available = true;
            for (const auto& weight : weights)
            {
                if (fabs(weight.second) < 1e-12) continue;
                const double error = numeric(elements[weight.first], "error");
                if (!std::isfinite(error) || error < 0) error_available = false;
                else variance += pow(weight.second * error, 2);
            }
            diagnostic[label] =
            {
                {"value", value},
                {"error", error_available ? json(log(10.0) * value * sqrt(variance)) : json(nullptr)},
                {"error_method", "first_order_independent_measurements"}
            };
        };
        ratio("Fe_Mg", "Fe", "Mg");
        ratio("Mg_Si", "Mg", "Si");
        ratio("C_O", "C", "O");
        const double proxy = iron_proxy(elements, solar);
        if (std::isfinite(proxy))
        {
            double variance = 0;
            bool error_available = true;
            for (const char* element : {"Fe", "Mg", "Si"})
            {
                const double error = numeric(elements[element], "error");
                if (!std::isfinite(error) || error < 0) { error_available = false; break; }
                json perturbed = elements;
                perturbed[element]["dex"] = numeric(elements[element], "dex") + 1e-5;
                const double derivative = (iron_proxy(perturbed, solar) - proxy) / 1e-5;
                if (!std::isfinite(derivative)) { error_available = false; break; }
                variance += pow(derivative * error, 2);
            }
            diagnostic["primordial_iron_to_silicate_proxy"] =
            {
                {"value", proxy}, {"error", error_available ? json(sqrt(variance)) : json(nullptr)},
                {"assumptions", "metallic_Fe_and_Mg_Si_silicates_with_sufficient_oxygen"},
                {"error_method", "first_order_independent_measurements"}, {"planetary_core_fraction", nullptr}
            };
        }
        if (diagnostic.size() > 3) result.push_back(std::move(diagnostic));
    }
    return result;
}

void CatalogReader::apply_stellar_abundances(Star* host)
{
    if (!host) return;
    // Ages cover the entire stellar catalog, independently of abundance availability.
    struct AgeTable
    {
        json catalog;
        std::unordered_map<std::string, const json*> rows;
        std::unordered_map<std::string, const json*> observations;
        std::set<std::string> published_sources;
    };
    static std::map<std::string, AgeTable> age_tables;
    static std::mutex age_mutex;
    {
        std::lock_guard<std::mutex> guard(age_mutex);
        const std::string path = std::filesystem::absolute("catalogs/stellar_ages.json").string();
        auto table = age_tables.find(path);
        if (table == age_tables.end())
        {
            std::ifstream input(path);
            table = age_tables.try_emplace(path).first;
            AgeTable& index = table->second;
            index.catalog = input ? json::parse(input, nullptr, false) : json();
            const json& catalog = index.catalog;
            if (catalog.is_object() && catalog.contains("evolution_observations"))
                for (const auto& row : catalog.at("evolution_observations"))
                    for (const char* id : {"hip", "hd", "gaia"})
                        if (row.contains(id)) index.observations[std::string(id) + ":" + row.at(id).dump()] = &row;
            if (catalog.is_object() && catalog.contains("rows") && catalog["rows"].is_array())
                for (const auto& row : catalog["rows"])
                {
                    if (row.contains("source")) index.published_sources.insert(row["source"].get<std::string>());
                    for (const auto& alternative : row.value("alternatives", json::array()))
                        if (alternative.contains("source"))
                            index.published_sources.insert(alternative["source"].get<std::string>());
                    for (const char* id : {"hip", "hd", "gaia", "name"})
                        if (row.contains(id))
                        {
                            const std::string key = std::string(id) + ":" + (std::string(id) == "name"
                                ? normalized(row[id].get<std::string>()) : row[id].dump());
                            auto entry = index.rows.emplace(key, &row);
                            if (!entry.second && entry.first->second && *entry.first->second != row)
                            {
                                entry.first->second = nullptr;
                            }
                        }
                }
        }
        normalize_uncertain_numbers(host->stellar_age);
        if (!host->user_edited && !host->user_added
            && !(host->stellar_parameters.is_object() && host->stellar_parameters.contains("evolution")))
            for (const auto& key : {"hip:" + std::to_string(host->HIP), "hd:" + std::to_string(host->HD),
                "gaia:" + std::to_string(host->gaia_source_id)})
            {
                const auto observation = table->second.observations.find(key);
                if (observation == table->second.observations.end()) continue;
                const json& candidate = *observation->second;
                if ((host->HIP && candidate.contains("hip") && candidate.at("hip") != host->HIP)
                    || (host->HD && candidate.contains("hd") && candidate.at("hd") != host->HD)
                    || (host->gaia_source_id && candidate.contains("gaia") && candidate.at("gaia") != host->gaia_source_id)) continue;
                if (!host->stellar_parameters.is_object()) host->stellar_parameters = json::object();
                host->stellar_parameters["evolution"] = candidate.at("observations");
                break;
            }
        const bool valid_age = std::isfinite(numeric(host->stellar_age, "value_gyr"))
            && numeric(host->stellar_age, "value_gyr") >= 0;
        const bool published = host->stellar_age.is_object() && !host->user_edited && !host->user_added
            && table->second.published_sources.count(host->stellar_age.value("source", ""));
        if (!valid_age || published)
        {
            for (const auto& key : {"hip:" + std::to_string(host->HIP), "hd:" + std::to_string(host->HD),
                "gaia:" + std::to_string(host->gaia_source_id), "name:" + normalized(host->name)})
            {
                const auto entry = table->second.rows.find(key);
                if (entry != table->second.rows.end() && entry->second && entry->second->is_object())
                {
                    const json& candidate = *entry->second;
                    if ((host->HIP && candidate.contains("hip") && candidate["hip"] != host->HIP)
                        || (host->HD && candidate.contains("hd") && candidate["hd"] != host->HD)
                        || (host->gaia_source_id && candidate.contains("gaia") && candidate["gaia"] != host->gaia_source_id)) continue;
                    const json previous = host->stellar_age;
                    host->stellar_age = candidate;
                    if (previous.is_object())
                    {
                        auto append = [&](json value)
                        {
                            if (!value.is_object()) return;
                            for (const char* field : {"alternatives", "name", "hip", "hd", "gaia"}) value.erase(field);
                            auto& alternatives = host->stellar_age["alternatives"];
                            if (!alternatives.is_array()) alternatives = json::array();
                            if (std::find(alternatives.begin(), alternatives.end(), value) == alternatives.end())
                                alternatives.push_back(std::move(value));
                        };
                        for (const auto& value : previous.value("alternatives", json::array())) append(value);
                        if (valid_age) append(previous);
                    }
                    break;
                }
            }
        }
    }
    const auto keys = [](const json& row)
    {
        std::vector<std::string> result;
        for (const char* field : {"hip", "hd", "gaia"})
        {
            if (row.contains(field) && row[field].is_number_integer() && numeric(row, field) > 0)
                result.push_back(std::string(field) + ":" + std::to_string(row[field].get<uint64_t>()));
        }
        if (row.contains("name") && row["name"].is_string()) result.push_back("name:" + normalized(row["name"].get<std::string>()));
        return result;
    };
    if (!abundance_catalogs_loaded)
    {
        abundance_catalogs_loaded = true;
        std::set<uint64_t> hips, hds, gaia;
        for (int i = 0; cels && i < ncelobjs; ++i)
        {
            if (!cels[i] || cels[i]->typeclass() != class_star) continue;
            const Star* object = static_cast<Star*>(cels[i]);
            if (object->HIP && !hips.insert(object->HIP).second) duplicate_abundance_hips.insert(object->HIP);
            if (object->HD && !hds.insert(object->HD).second) duplicate_abundance_hds.insert(object->HD);
            if (object->gaia_source_id && !gaia.insert(object->gaia_source_id).second) duplicate_abundance_gaia.insert(object->gaia_source_id);
        }
        for (const char* path : {"catalogs/Hypatia/stellar_abundances.json", "catalogs/GALAH/stellar_abundances.json"})
        {
            std::ifstream source(path);
            if (!source) continue;
            json table = json::parse(source, nullptr, false);
            if (!table.is_object() || table.value("schema", 0) != 1 || !table.contains("rows") ||
                !table["rows"].is_array() || !table.contains("source") || !table["source"].is_string()) continue;
            const size_t catalog = abundance_catalogs.size();
            abundance_catalogs.push_back(std::move(table));
            const json& rows = abundance_catalogs.back()["rows"];
            for (size_t row = 0; row < rows.size(); ++row)
                for (const auto& key : keys(rows[row])) abundance_lookup[key].push_back({catalog, row});
        }
    }
    std::vector<std::string> identifiers;
    if (host->HIP && host->HIP <= MAX_HIP && !duplicate_abundance_hips.count(host->HIP))
        identifiers.push_back("hip:" + std::to_string(host->HIP));
    if (host->HD && host->HD <= MAX_HD && !duplicate_abundance_hds.count(host->HD))
        identifiers.push_back("hd:" + std::to_string(host->HD));
    if (host->gaia_source_id && !duplicate_abundance_gaia.count(host->gaia_source_id))
        identifiers.push_back("gaia:" + std::to_string(host->gaia_source_id));
    identifiers.push_back("name:" + normalized(host->name));
    for (const auto& alias : host->catalog_aliases) identifiers.push_back("name:" + normalized(alias));
    std::map<size_t, std::set<size_t>> matches;
    for (const auto& key : identifiers)
    {
        auto it = abundance_lookup.find(key);
        if (it == abundance_lookup.end()) continue;
        for (const auto& match : it->second) matches[match.first].insert(match.second);
    }
    for (const auto& match : matches)
    {
        if (match.second.size() != 1) continue;
        const json& table = abundance_catalogs[match.first];
        const json& row = table["rows"][*match.second.begin()];
        if (!row.contains("elements") || !row["elements"].is_object()) continue;
        const bool unique_identity =
            (host->HIP && !duplicate_abundance_hips.count(host->HIP) && numeric(row, "hip") == host->HIP) ||
            (host->HD && !duplicate_abundance_hds.count(host->HD) && numeric(row, "hd") == host->HD) ||
            (host->gaia_source_id && !duplicate_abundance_gaia.count(host->gaia_source_id) &&
                row.contains("gaia") && row["gaia"].is_number_integer() && row["gaia"].get<uint64_t>() == host->gaia_source_id);
        const bool ambiguous_identity = duplicate_abundance_hips.count(host->HIP) || duplicate_abundance_hds.count(host->HD) ||
            duplicate_abundance_gaia.count(host->gaia_source_id);
        if (ambiguous_identity && !unique_identity) continue;
        bool conflict = false;
        for (const auto& field : {std::make_pair("hip", host->HIP), std::make_pair("hd", host->HD)})
        {
            const double id = numeric(row, field.first);
            if (field.second && std::isfinite(id) && id > 0 && id != field.second) conflict = true;
        }
        if (conflict) continue;
        if (!host->stellar_abundances.is_object()) host->stellar_abundances = json::object();
        host->stellar_abundances[text_field(table, "source")] =
        {
            {"solar_scale", text_field(table, "solar_scale")}, {"solar", table.value("solar", json::object())},
            {"elements", row["elements"]}, {"reference", text_field(table, "reference")}
        };
        if (!std::isfinite(host->metallicity) && row["elements"].contains("Fe"))
        {
            const json& iron = row["elements"]["Fe"];
            const double value = numeric(iron, "dex");
            if (std::isfinite(value) && text_field(iron, "ratio") == "[Fe/H]")
            {
                host->metallicity = value;
                host->metallicity_ratio = MetallicityRatio::FeH;
                host->metallicity_source = text_field(table, "source");
                const double error = numeric(iron, "error");
                if (std::isfinite(error) && error >= 0)
                {
                    host->metallicity_error_upper = error;
                    host->metallicity_error_lower = -error;
                }
            }
        }
    }
}

const json& alienorum::planet_formation_chemistry(const Star& host)
{
    // Classification, pressure and water reuse the same host chemistry during loading.
    // Compare the source bundle so edits and recycled object addresses cannot leave stale results.
    static thread_local json last_input, cached;
    static thread_local double previous_metallicity = NAN;
    static thread_local MetallicityRatio previous_ratio = MetallicityRatio::unknown;
    if (!cached.is_null() && last_input == host.stellar_abundances && previous_ratio == host.metallicity_ratio
        && (previous_metallicity == host.metallicity || (std::isnan(previous_metallicity) && std::isnan(host.metallicity)))) return cached;
    previous_metallicity = host.metallicity;
    previous_ratio = host.metallicity_ratio;
    last_input = host.stellar_abundances;
    json alternatives = json::array(), selected = nullptr, nitrogen = nullptr;
    int best_count = 0, nitrogen_count = -1;
    if (host.stellar_abundances.is_object())
    {
        for (const auto& item : host.stellar_abundances.items())
        {
            const json& bundle = item.value();
            if (!bundle.is_object() || !bundle.contains("elements") || !bundle.contains("solar")) continue;
            const json& elements = bundle["elements"], solar = bundle["solar"];
            if (!elements.is_object() || !solar.is_object()) continue;
            double iron = abundance_log(elements, solar, "Fe") - numeric(solar, "Fe");
            const bool iron_measured = std::isfinite(iron);
            if (!iron_measured)
            {
                iron = std::isfinite(host.metallicity) && host.has_hydrogen_scale()
                    ? host.metallicity : 0;
            }
            double nitrogen_log = abundance_log(elements, solar, "N");
            if (!std::isfinite(nitrogen_log) && elements.contains("N") && elements["N"].is_object()
                && text_field(elements["N"], "quality") == "accepted" && text_field(elements["N"], "ratio") == "[N/Fe]")
                nitrogen_log = numeric(elements["N"], "dex") + iron + numeric(solar, "N");
            std::map<std::string, double> actual, reference;
            json inferred = json::array();
            int measured = 0;
            bool valid = true;
            for (const char* element : {"Fe", "Mg", "Si", "O", "C"})
            {
                reference[element] = numeric(solar, element);
                double value = abundance_log(elements, solar, element);
                if (!std::isfinite(reference[element])) { valid = false; break; }
                if (std::isfinite(value)) ++measured;
                else
                {
                    value = reference[element] + iron;
                    inferred.push_back(element);
                }
                actual[element] = value;
            }
            if (!valid) continue;
            // Minor rock formers use a common solar scale if a catalog omits them.
            json minor_assumptions = json::array();
            for (const auto& [name, fallback] : std::map<std::string, double>
            {
                {"Al", 6.45}, {"Ca", 6.34}, {"Ti", 4.95}, {"Na", 6.24}, {"K", 5.03}, {"S", 7.12}, {"N", 7.83}
            })
            {
                const double base = numeric(solar, name);
                reference[name] = std::isfinite(base) ? base : fallback;
                double observed = name == "N" ? nitrogen_log : abundance_log(elements, solar, name);
                if (!std::isfinite(observed) && elements.contains(name) && elements[name].is_object()
                    && text_field(elements[name], "quality") == "accepted")
                {
                    const auto ratio = text_field(elements[name], "ratio");
                    if (ratio == "[" + name + "/H]" || ratio == "[" + name + "/Fe]")
                        observed = reference[name] + numeric(elements[name], "dex") + (ratio == "[" + name + "/Fe]" ? iron : 0);
                }
                if (!std::isfinite(observed)) minor_assumptions.push_back(name);
                if (name == "N") nitrogen_log = observed;
                else if (std::isfinite(observed)) ++measured;
                actual[name] = std::isfinite(observed) ? observed : reference[name] + iron;
            }
            const auto solids = [](const std::map<std::string, double>& logs)
            {
                const double silicon = logs.at("Si");
                const auto atoms = [&](const char* element) { return std::pow(10.0, logs.at(element) - silicon); };
                const double mg = atoms("Mg"), fe = atoms("Fe"), carbon = atoms("C"), oxygen = atoms("O");
                json ratios = json::object();
                for (const auto& item : logs) ratios[item.first] = atoms(item.first.c_str());
                const auto solid = formation::condense(formation::elements({{"atoms_per_Si", ratios}}),
                    formation::Chemistry::reference);
                const double rock = solid.rock_mass;
                const double water = 18.01528 * solid.H2O;
                const double oxide_O = solid.FeO + 3 * solid.Fe2O3 + 4 * solid.Fe3O4;
                return json
                {
                    {"Mg_Si", mg}, {"C_O", carbon / oxygen}, {"Fe_Mg", fe / mg}, {"atoms_per_Si", ratios},
                    {"rock_mass_per_Si", rock}, {"water_to_rock", water / rock}, {"core_share", solid.core_share},
                    {"carbon_to_rock", 12.011 * carbon / rock}, {"iron_to_rock", 55.845 * fe / rock},
                    {"condensable_water_fraction", water / (water + rock)},
                    {"oxygen_per_Si", {{"total", oxygen}, {"silicates", solid.silica_O + solid.minor_O + oxide_O},
                        {"Mg_Si_oxides", solid.silica_O}, {"minor_oxides", solid.minor_O}, {"iron_oxides", oxide_O},
                        {"carbon_molecules", solid.CO + 2 * solid.CO2}, {"water", solid.H2O}}},
                    {"oxygen_limited_silicates", oxygen < mg + 2}
                };
            };
            json composition = solids(actual);
            const json solar_composition = solids(reference);
            const double water_scale = composition["water_to_rock"].get<double>() / solar_composition["water_to_rock"].get<double>();
            const double carbon_scale = composition["carbon_to_rock"].get<double>() / solar_composition["carbon_to_rock"].get<double>();
            const double refractory = std::log10(composition["rock_mass_per_Si"].get<double>()
                / solar_composition["rock_mass_per_Si"].get<double>()) + actual["Si"] - reference["Si"];
            if (!std::isfinite(water_scale) || !std::isfinite(carbon_scale) || !std::isfinite(refractory)) continue;
            if (std::isfinite(nitrogen_log) && measured > nitrogen_count)
            {
                nitrogen_count = measured;
                nitrogen = {{"source", item.key()}, {"measurement", elements["N"]},
                    {"nitrogen_inventory_scale", std::pow(10.0, nitrogen_log - reference["N"] - refractory)},
                    {"N_per_Si", std::pow(10., nitrogen_log - actual["Si"])},
                    {"iron_normalization_assumed", !iron_measured},
                    {"refractory_abundance_dex", refractory}, {"scaled_solar_assumptions", inferred},
                    {"interpretation", "Measured_stellar_N_per_refractory_mass;planetary_delivery_and_depletion_remain_scenarios"}};
            }
            composition.update({{"source", item.key()}, {"solar_scale", text_field(bundle, "solar_scale")},
                {"measured_elements", measured}, {"scaled_solar_assumptions", std::move(inferred)},
                {"element_measurements", elements}, {"solar_log_epsilon", solar},
                {"water_inventory_scale", water_scale}, {"carbon_inventory_scale", carbon_scale},
                {"refractory_abundance_dex", refractory}, {"iron_abundance_dex", iron},
                {"refractory_minus_iron_dex", refractory - iron},
                {"minor_scaled_solar", minor_assumptions},
                {"assumptions", "Reference_FeS_and_iron_oxides;minor_oxides;organic_C;CO_CO2_CH4;NH3_N2_NH4SH"}});
            alternatives.push_back(composition);
            if (measured > best_count)
            {
                best_count = measured;
                selected = std::move(composition);
            }
        }
    }
    if (!selected.is_object())
    {
        cached = {{"applicable", false}, {"water_inventory_scale", 1}, {"carbon_inventory_scale", 1},
            {"interpretation", "No_resolved_rock_forming_ratios;reference_ratios_retained"}};
        if (nitrogen.is_object())
        {
            cached["nitrogen_prior"] = nitrogen;
            cached["nitrogen_inventory_scale"] = nitrogen["nitrogen_inventory_scale"];
        }
        return cached;
    }
    selected["applicable"] = best_count > 1;
    selected["alternatives"] = std::move(alternatives);
    selected["selection_policy"] = "Most_measured_elements;stable_catalog_order_for_ties;source_scales_are_not_averaged";
    selected["nitrogen_inventory_scale"] = nitrogen.is_object() ? nitrogen["nitrogen_inventory_scale"]
        : selected["carbon_inventory_scale"];
    selected["nitrogen_prior"] = nitrogen.is_object() ? nitrogen
        : json{{"source", "carbon_delivery_analogue"}, {"interpretation", "No_N_measurement;reference_N_C_delivery_ratio_assumed"}};
    selected["interpretation"] = "Condensation_scenario;delivery_and_escape_are_separate;unknown_ratios_are_labeled_assumptions";
    cached = std::move(selected);
    return cached;
}

MetallicityPrior alienorum::planet_envelope_prior(const Star& host, double earth_masses, double irradiation, double mass_relative_error)
{
    MetallicityPrior result;
    const json& model = classification_model();
    const json scenario = model.value("formation_prior", json::object());
    double metal, error;
    const bool calibrated_abundance = host.calibrated_iron_abundance(metal, error);
    if (!calibrated_abundance)
    {
        if (scenario.empty() || host.metallicity_ratio != MetallicityRatio::FeH || !std::isfinite(host.metallicity))
        {
            result.reason = "unqualified_iron_abundance";
            return result;
        }
        metal = host.metallicity;
        error = NAN;
    }
    std::string compact_spectrum;
    for (unsigned char c : std::string(host.spectral_type))
        if (!std::isspace(c)) compact_spectrum += c;
    const char* spectrum = compact_spectrum.c_str();
    if (*spectrum == 'd') ++spectrum;
    if (!spectrum[0] || !spectrum[1] || !std::isdigit(static_cast<unsigned char>(spectrum[1])))
    {
        result.reason = "outside_stellar_domain";
        return result;
    }
    const double subtype = std::strtod(spectrum + (spectrum[0] ? 1 : 0), nullptr);
    if (!host.is_main_sequence() || !((spectrum[0] == 'F' && subtype >= 8) || spectrum[0] == 'G' ||
        (spectrum[0] == 'K' && subtype <= 2))) { result.reason = "outside_stellar_domain"; return result; }
    if (!model.contains("schema") || !model["schema"].is_number_integer() ||
        (model["schema"] != 1 && model["schema"] != 2) ||
        !model.contains("enabled") || !model["enabled"].is_boolean() || !model["enabled"].get<bool>())
    {
        result.reason = "metallicity_not_validated";
        return result;
    }
    result.class_balanced = model["schema"] == 2;
    if (result.class_balanced && (text_field(model, "training") != "class_balanced_logistic" ||
        numeric(model, "decision_threshold") != 0.5))
    {
        result.reason = "invalid_model";
        return result;
    }
    if (!result.class_balanced && (!model.contains("improvement_95_percent_host_bootstrap") ||
        !model["improvement_95_percent_host_bootstrap"].is_array() ||
        model["improvement_95_percent_host_bootstrap"].size() != 2 ||
        !model["improvement_95_percent_host_bootstrap"][0].is_number() ||
        !std::isfinite(model["improvement_95_percent_host_bootstrap"][0].get<double>()) ||
        !(model["improvement_95_percent_host_bootstrap"][0].get<double>() > 0)))
    {
        result.reason = "metallicity_not_validated";
        return result;
    }
    const auto within = [&](const char* key, double value)
    {
        if (!std::isfinite(value) || !model.contains("domain") || !model["domain"].contains(key)) return false;
        const json& bounds = model["domain"][key];
        return bounds.is_array() && bounds.size() == 2 && bounds[0].is_number() && bounds[1].is_number() &&
            value >= bounds[0].get<double>() && value <= bounds[1].get<double>();
    };
    MetallicityPrior formation;
    const double transition_mass = numeric(scenario, "solar_transition_mass_earth");
    const double mass_slope = numeric(scenario, "log_mass_coefficient");
    const double metal_slope = numeric(scenario, "metallicity_log_odds_coefficient");
    const double escape_scale = numeric(scenario, "irradiation_escape_scale_earth");
    const double escape_slope = numeric(scenario, "irradiation_escape_coefficient");
    const double cool_flux = numeric(scenario, "cool_flux_earth");
    if (std::isfinite(earth_masses) && earth_masses > 0 && std::isfinite(irradiation) && irradiation > 0
        && transition_mass > 0 && mass_slope > 0 && metal_slope > 0 && escape_scale > 0
        && escape_slope >= 0 && std::isfinite(cool_flux) && cool_flux > 0
        && earth_masses >= numeric(scenario, "minimum_mass_earth")
        && earth_masses <= numeric(scenario, "maximum_mass_earth"))
    {
        // Formation odds for unmeasured radii, including cool RV planets. These coefficients
        // describe an explicit scenario, not a fit extrapolated from the hot transit sample.
        // Otegi et al. (2020), https://arxiv.org/abs/1911.04745, finds overlapping solid
        // and volatile-rich masses; Buchhave et al. (2014), https://arxiv.org/abs/1405.7695,
        // motivates a metallicity preference rather than a deterministic composition rule.
        const double baseline = mass_slope * std::log(earth_masses / transition_mass)
            - escape_slope * std::log1p(std::max(0.0, irradiation - cool_flux) / escape_scale);
        const auto logistic = [](double value) { return 1.0 / (1.0 + std::exp(-std::clamp(value, -40.0, 40.0))); };
        formation.applicable = true;
        formation.formation_scenario = true;
        formation.empirical_weight = 0;
        formation.baseline = logistic(baseline);
        const json& chemistry = planet_formation_chemistry(host);
        // Alpha-enhanced refractories can counteract an iron-only deficit. Extra ice
        // supplies a competing water-rich solid scenario rather than proving an H/He envelope.
        // These log-odds shifts are formation assumptions, not fitted occurrence rates.
        const double chemical_shift = chemistry.value("applicable", false)
            ? std::clamp(metal_slope * (chemistry.value("refractory_abundance_dex", metal) - metal)
                - std::log(std::clamp(chemistry.value("water_inventory_scale", 1.0), .2, 5.0)), -1.5, 1.5) : 0;
        formation.probability = logistic(baseline + metal_slope * metal + chemical_shift);
        formation.reason = irradiation <= cool_flux ? "cool_formation_envelope_prior" : "formation_envelope_prior";
    }
    const double temperature = host.temperature > 0 ? host.temperature
        : Star::interpolate_mseq_temp(Star::get_mseqidx_from_BV(host.BV_color));
    // Evaluate only at the fitted flux boundary when joining to the cool scenario. No
    // linear continuation of the hot sample's irradiation coefficient to cool orbits.
    double fitted_flux = irradiation;
    const json flux_bounds = model.value("domain", json::object()).value("irradiation_earth", json::array());
    const double minimum_flux = flux_bounds.is_array() && flux_bounds.size() == 2 && flux_bounds[0].is_number()
        ? flux_bounds[0].get<double>() : NAN;
    if (formation.applicable && std::isfinite(minimum_flux)) fitted_flux = std::max(irradiation, minimum_flux);
    if (!(earth_masses > 0) || !(irradiation > 0) || !calibrated_abundance
        || !within("mass_earth", earth_masses) || !within("irradiation_earth", fitted_flux)
        || !within("metallicity_dex", metal) || !within("temperature_k", temperature) ||
        !std::isfinite(numeric(model, "maximum_metallicity_error")) || error > numeric(model, "maximum_metallicity_error") ||
        !std::isfinite(mass_relative_error) || mass_relative_error < 0 ||
        !std::isfinite(numeric(model, "maximum_mass_relative_error")) || mass_relative_error > numeric(model, "maximum_mass_relative_error"))
    {
        if (formation.applicable) return formation;
        result.reason = "outside_calibration_domain";
        return result;
    }
    const auto evaluate = [&](const char* key, bool metallicity) -> double
    {
        const size_t count = metallicity ? 4 : 3;
        if (!model.contains(key) || !model[key].is_array() || model[key].size() != count) return NAN;
        const double features[] = {1, log10(earth_masses), log10(fitted_flux), metal};
        double score = 0;
        for (size_t i = 0; i < count; ++i)
        {
            if (!model[key][i].is_number() || !std::isfinite(model[key][i].get<double>())) return NAN;
            score += model[key][i].get<double>() * features[i];
        }
        return 1.0 / (1.0 + exp(-std::clamp(score, -40.0, 40.0)));
    };
    result.baseline = evaluate("baseline_coefficients", false);
    result.probability = evaluate("metallicity_coefficients", true);
    result.applicable = std::isfinite(result.baseline) && std::isfinite(result.probability);
    result.reason = result.applicable
        ? result.class_balanced ? "balanced_large_radius_prior" : "validated_large_radius_prior"
        : "invalid_model";
    if (formation.applicable && result.applicable && irradiation < minimum_flux)
    {
        const double fraction = std::clamp(std::log(irradiation / cool_flux) / std::log(minimum_flux / cool_flux), 0.0, 1.0);
        const double weight = fraction * fraction * (3 - 2 * fraction);
        if (weight == 0) return formation;
        const auto blend = [&](double cool, double fitted)
        {
            cool = std::clamp(cool, 1e-12, 1 - 1e-12);
            fitted = std::clamp(fitted, 1e-12, 1 - 1e-12);
            const double odds = (1 - weight) * std::log(cool / (1 - cool)) + weight * std::log(fitted / (1 - fitted));
            return 1.0 / (1.0 + std::exp(-odds));
        };
        result.baseline = blend(formation.baseline, result.baseline);
        result.probability = blend(formation.probability, result.probability);
        result.empirical_weight = weight;
        result.formation_scenario = true;
        result.reason = "blended_formation_envelope_prior";
    }
    return result;
}
