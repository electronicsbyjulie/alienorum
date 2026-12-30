#include "formation.h"
#include <algorithm>
#include <cmath>

namespace alienorum::formation
{
    Elements elements(const json& chemistry)
    {
        Elements e;
        const auto prior = chemistry.find("nitrogen_prior");
        if (prior != chemistry.end()) e.N = prior->value("N_per_Si", e.N);
        const auto it = chemistry.find("atoms_per_Si");
        if (it == chemistry.end()) return e;
        const auto& a = *it;
        e.Fe = a.value("Fe", e.Fe);
        e.Mg = a.value("Mg", e.Mg);
        e.O = a.value("O", e.O);
        e.C = a.value("C", e.C);
        if (prior == chemistry.end() || !prior->contains("N_per_Si")) e.N = a.value("N", e.N);
        e.S = a.value("S", e.S);
        e.Al = a.value("Al", e.Al);
        e.Ca = a.value("Ca", e.Ca);
        e.Ti = a.value("Ti", e.Ti);
        e.Na = a.value("Na", e.Na);
        e.K = a.value("K", e.K);
        return e;
    }

    // Stoichiometric alternatives, not equilibrium fits. Cabral et al. 2023
    // (2301.05034) motivates competing iron sulfide and oxide sinks.
    Solids condense(const Elements& e, Chemistry partition)
    {
        Solids s{};
        double O = e.O;
        const auto take = [&](double demand)
        {
            const double used = std::min(O, demand);
            O -= used;
            return used;
        };
        s.silica_O = take(e.Mg + 2);
        s.minor_O = take(1.5 * e.Al + e.Ca + 2 * e.Ti + .5 * (e.Na + e.K));
        s.FeS = std::min(e.Fe, .5 * e.S);
        const double remaining = e.Fe - s.FeS;
        const double oxidation = partition == Chemistry::oxidized ? .8 : partition == Chemistry::reduced ? .02 : .25;
        // Split the oxidized Fe atoms equally among three phases.
        const double oxide_Fe = take(remaining * oxidation * 23 / 18) * 18 / 23;
        s.FeO = oxide_Fe / 3;
        s.Fe2O3 = oxide_Fe / 6;
        s.Fe3O4 = oxide_Fe / 9;
        s.Fe = std::max(0., remaining - oxide_Fe);
        s.organic_C = e.C * (partition == Chemistry::organic ? .55 : .1);
        const double available = e.C - s.organic_C;
        const double CO = partition == Chemistry::CO_rich ? .85 : partition == Chemistry::reduced ? .1 : .45;
        const double CO2 = partition == Chemistry::CO2_rich ? .45 : .10;
        const double demand = available * (CO + 2 * CO2);
        const double scale = demand > 0 ? take(demand) / demand : 0;
        s.CO = available * CO * scale;
        s.CO2 = available * CO2 * scale;
        s.CH4 = available - s.CO - s.CO2;
        s.H2O = O;
        // NH4SH consumes one sulfur and one nitrogen per formula unit.
        s.NH4SH = std::min(e.S - s.FeS, .1 * e.N);
        s.H2S = e.S - s.FeS - s.NH4SH;
        s.organic_N = std::min(s.organic_C * .2, .15 * e.N);
        s.NH3 = e.N * (partition == Chemistry::reduced ? .55 : partition == Chemistry::oxidized ? .05 : .2);
        s.N2 = (e.N - s.organic_N - s.NH3 - s.NH4SH) * .5;
        s.rock_mass = 55.845 * e.Fe + 24.305 * e.Mg + 28.085 + 32.06 * s.FeS
            + 26.982 * e.Al + 40.078 * e.Ca + 47.867 * e.Ti + 22.99 * e.Na + 39.098 * e.K
            + 15.999 * (s.silica_O + s.minor_O + s.FeO + 3 * s.Fe2O3 + 4 * s.Fe3O4);
        s.core_share = (55.845 * s.Fe + 87.905 * s.FeS) / s.rock_mass;
        return s;
    }
}
