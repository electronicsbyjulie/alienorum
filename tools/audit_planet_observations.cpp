// Audit observation matching against the local merged catalog, including aliases.
#include "planet.h"
#include "planetobservations.h"
#include <fstream>
#include <iostream>
#include <map>
#include <set>

using namespace alienorum;

int main()
{
    std::ifstream catalog("catalogs/exoplanets.json");
    std::ifstream measurements("catalogs/planet_observations.json");
    if (!catalog || !measurements) return 1;
    const auto planets = json::parse(catalog);
    const auto sources = json::parse(measurements);
    std::map<std::string, std::set<std::string>> associations;
    std::map<std::string, int> counts;
    std::set<std::string> reviewed;
    for (const auto& source : sources.at("records"))
        if (source.contains("studies")) reviewed.insert(source.at("name").get<std::string>());
    for (const auto& row : planets.at("records"))
    {
        const auto value = [&](const char* field)
        {
            const auto it = row.find(field);
            return it != row.end() && it->is_number() ? it->get<double>() : NAN;
        };
        const auto name = row.at("pl_name").get<std::string>();
        Planet planet;
        if ((value("pl_rade") > 0 || value("pl_radj") > 0) && value("tran_flag") == 1
            && !(std::abs(value("pl_radelim")) > 0)) planet.radius_evidence = PlanetMeasurement::observed;
        observations::attach(planet, name, value("pl_orbper"), value("ra"), value("dec"));
        const auto& record = observations::data(planet);
        if (record.is_null()) continue;
        const auto source = record.at("name").get<std::string>();
        associations[source].insert(name);
        reviewed.erase(source);
        ++counts["matched"];
        for (const char* field : {"match", "NASA", "EU", "spectra", "studies", "radius_basis", "analogs"})
            if (record.contains(field)) ++counts[field];
    }
    for (const auto& association : associations)
    {
        if (association.second.size() < 2) continue;
        std::cerr << "Multiple matches for " << association.first;
        for (const auto& name : association.second) std::cerr << " | " << name;
        std::cerr << '\n';
        ++counts["multiple"];
    }
    for (const auto& name : reviewed) std::cerr << "No match for reviewed world " << name << '\n';
    std::cout << json(counts).dump(2) << '\n';
    return reviewed.empty() && !counts["multiple"] ? 0 : 1;
}
