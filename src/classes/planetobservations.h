#ifndef ALIENORUM_PLANETOBSERVATIONS_H
#define ALIENORUM_PLANETOBSERVATIONS_H

#include "nlohmann/json.hpp"
#include <string>
#include <cmath>

namespace alienorum
{
    class Planet;
    namespace observations
    {
        using nlohmann::json;
        void attach(Planet& planet, const std::string& name, double period_days, double ra = NAN, double dec = NAN);
        const json& data(const Planet& planet);
        json envelope_gases(const json& record);
        double redistribution(const Planet& planet, double internal);
        double peer_mass(const Planet& planet);
        void photometry(Planet& planet);
        double log_weight(const json& record, bool primary, double pressure_Pa, const json& gases);
        std::string description(const Planet& planet);
    }
}
#endif
