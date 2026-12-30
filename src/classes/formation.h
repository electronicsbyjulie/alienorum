#ifndef ALIENORUM_FORMATION_H
#define ALIENORUM_FORMATION_H

#include "shore.h"
#include <array>

namespace alienorum::formation
{
    // Numbers of atoms per Si, with a solar fallback (Asplund 2009).
    struct Elements
    {
        double Fe = .977, Mg = 1.23, O = 15.14, C = 8.32, N = 2.09, S = .407;
        double Al = .087, Ca = .0676, Ti = .00275, Na = .0537, K = .00331;
    };

    enum class Chemistry { reference, oxidized, reduced, organic, CO_rich, CO2_rich };

    struct Solids
    {
        // Molecules per Si. Organics are counted in C and N atoms, respectively.
        double Fe, FeS, FeO, Fe2O3, Fe3O4, silica_O, minor_O;
        double H2O, CO, CO2, CH4, organic_C, H2S, N2, NH3, organic_N, NH4SH;
        double rock_mass, core_share;
    };

    Elements elements(const json& chemistry);
    Solids condense(const Elements& input, Chemistry partition);
    double ice_survival(double gas_K, double dust_K, double density_cm3, double H2O_per_H,
        double grains_per_H, double FUV_G0);

    struct DiskCell
    {
        double temperature, H2O, CO2, CO, CH4, N2, NH3, H2S, NH4SH;
    };
    DiskCell disk_cell(double stellar_mass_solar, double radius_AU, double time_Myr, double FUV_G0,
        double H2O_per_H);

    struct Architecture
    {
        double filtering = 0, stirring = 0;
    };
    Architecture architecture(const Star& host, const Planet& planet);
    struct History
    {
        const char* name;
        double weight, birth_AU, FUV_G0, core, NH3_share, heating, impact_loss, steam_loss;
        double final_AU, disk_lifetime_Myr, formation_Myr, migration_Myr, pebble_share, embryo_share;
        double dissolved, trapped, initial_water, H2S_share;
        AtmosphericInventory inventory;
        json describe() const;
    };
    using Histories = std::array<History, 6>;
    Histories histories(const Star& host, const Planet& planet, const AtmosphericInventory& baseline,
        const json& chemistry, Architecture system);
    struct Impactor
    {
        const char* name;
        double birth_snowlines, weight, speed;
    };
    inline constexpr Impactor impactors[] =
    {
        {"rocky", .3, .22, .3}, {"hydrated", .9, .23, .45}, {"carbonaceous", 1.3, .22, .6},
        {"icy", 3, .15, .8}, {"comet", 12, .08, 1.4}, {"embryo", 1.6, .10, .55}
    };
    void impact_composition(AtmosphericInventory& inventory, const json& chemistry, double belt_AU, double stellar_mass_solar);
    double bombardment(double age_Gyr, double instability);
}
#endif
