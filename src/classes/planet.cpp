#include "surfacerefraction.h"
#include "../catalog_lock_trace.h"
#include <iostream>
#include <cmath>
#include <cctype>
#include <iomanip>
#include <random>
#include <algorithm>
#include <set>
#include <array>
#include <cstdint>
#include <cstring>
#include <unordered_map>

#include "planet.h"
#include "cloudclimate.h"
#include "surfacenavigation.h"
#include "../visuals.h"
#include "texturegeneration.h"
#include "pressurehaze.h"
#include "denseatmosphere.h"
#include "numeric.h"
#include "surfacephase.h"
#include "thermalclimate.h"
#include "tidalheat.h"
#include "habitablezone.h"
#include "moon.h"
#include "chemistry.h"
#include "giantreflectance.h"
#include "star.h"
#include "point.h"
#include "patch.h"
#include "shore.h"
#include "planetinference.h"
#include "planetobservations.h"
#include "celestial.h"
#include "../globals.h"

using namespace alienorum;

static double atmospheric_portions(const AtmosphereComposition* mixture)
{
    return mixture->H2_portion + mixture->He_portion + mixture->N2_portion + mixture->O2_portion
        + mixture->O3_portion + mixture->CO2_portion + mixture->CH4_portion + mixture->SO2_portion
        + mixture->H2O_portion + mixture->H2S_portion + mixture->HCN_portion + mixture->NH3_portion
        + mixture->C2H6_portion + mixture->N2O_portion + mixture->CO_portion + mixture->Ar_portion;
}

static std::optional<DenseAtmosphereState> dense_surface_air(double pressure, double temperature, AtmosphereComposition* mixture)
{
    if (!mixture || !(pressure > dense_atmosphere_pressure_pa)) return std::nullopt;
    const double total = atmospheric_portions(mixture);
    if (!(total > 0)) return std::nullopt;
    return dense_atmosphere_state(pressure, temperature, mixture->CO2_portion / total, mixture->H2O_portion / total,
        mixture->mean_molar_mass());
}

namespace
{
    uint64_t life_hash(uint64_t value)
    {
        value += 0x9e3779b97f4a7c15ULL;
        value = (value ^ (value >> 30)) * 0xbf58476d1ce4e5b9ULL;
        value = (value ^ (value >> 27)) * 0x94d049bb133111ebULL;
        return value ^ (value >> 31);
    }

    double life_draw(uint64_t value)
    {
        return (life_hash(value) >> 11) * (1.0 / 9007199254740992.0);
    }

    double tidal_dissipation(const Planet& planet)
    {
        if (std::isfinite(planet.tidal_k2_over_q)) return planet.tidal_k2_over_q;
        return uses_gaseous_map(planet.type) ? 3e-6 : .003;
    }

    double spin_evolution_age_gyr(const CelestialObject* parent)
    {
        for (int depth = 0; parent && depth < 64; ++depth)
        {
            if (parent->typeclass() == class_star)
            {
                const double age = static_cast<const Star*>(parent)->estimate_age_gyr();
                if (std::isfinite(age) && age >= 0) return age;
                break;
            }
            parent = parent->orbit ? parent->orbit->center : nullptr;
        }
        return 4.5;
    }
}

double Planet::host_luminosity_class_duration_gyr() const
{
    const auto* host = const_cast<Planet*>(this)->get_light_center();
    if (!host || host->typeclass() != class_star) return NAN;
    // Preserve the observed Solar System; apply scenarios to generated worlds.
    if (cels && host == cels[0] && !user_added) return NAN;
    return static_cast<const Star*>(host)->luminosity_class_age_diagnostics().value("value_gyr", NAN);
}

double Planet::land_plant_threshold_gyr() const
{
    return 2.5 + 2.5 * life_draw(uint64_t(texture_seed()) ^ 0x706c616e7473ULL);
}

bool Planet::simulated_surface_life_allowed() const
{
    if (has_life) return *has_life;
    if (has_plants.value_or(false)) return true;
    const double duration = host_luminosity_class_duration_gyr();
    return (!std::isfinite(duration) || duration >= 1) && has_sim_life.value_or(true);
}

bool Planet::simulated_land_plants_allowed() const
{
    if (has_plants) return *has_plants;
    if (!simulated_surface_life_allowed()) return false;
    const double duration = host_luminosity_class_duration_gyr();
    return !std::isfinite(duration) || duration >= land_plant_threshold_gyr();
}

void Planet::ensure_vegetation_color()
{
    if (vegetation_r || vegetation_g || vegetation_b || !(has_water > 0)
        || !uses_rocky_map(type) || type == lavaworld) return;
    const double pressure = get_surface_pressure();
    if (!(pressure >= 611.657 && pressure < oneatm * 2000)
        || !simulated_land_plants_allowed()) return;

    // Check eligibility without committing a simulated life choice during import.
    const auto saved_life = has_sim_life;
    const bool life_allowed = resolve_sim_life();
    has_sim_life = saved_life;
    if (!life_allowed) return;

    // Filling in a missing palette leaves the terrain random sequence intact.
    std::mt19937 palette_rng(texture_seed());
    generate_vegetation_palette(palette_rng);
}

void Planet::generate_vegetation_palette(std::mt19937& palette_rng)
{
    const auto* host = static_cast<Star*>(get_light_center());
    RGB3 color;
    if (host)
    {
        const Star* primary = host->multisys ? host->multisys->get_member('A') : nullptr;
        if (!primary && host->cenobj && host->cenobj->typeclass() == class_star)
        {
            primary = static_cast<const Star*>(host->cenobj);
        }
        if (!primary) primary = host;
        const char* identity = primary->origname.empty() ? primary->name : primary->origname.c_str();
        uint32_t system_seed = 2166136261u;
        for (const char* c = identity; *c; ++c)
        {
            system_seed = (system_seed ^ static_cast<unsigned char>(*c)) * 16777619u;
        }
        color = generate_system_vegetation_color(&palette_rng, host->estimate_temperature(),
            system_seed, primary->estimate_temperature());
    }
    else
    {
        color = generate_vegetation_color(&palette_rng);
    }
    if (!color.r && !color.g && !color.b) color = {50, 110, 30};
    vegetation_r = color.r;
    vegetation_g = color.g;
    vegetation_b = color.b;
}

double Planet::surface_life_probability()
{
    if (!orbit || !orbit->center) return 1;
    CelestialObject* parent = orbit->center;
    if (parent->typeclass() != class_planet || !uses_gaseous_map(parent->type)) return 1;
    const double radius = parent->get_equatorial_radius();
    if (!(radius > 0) || !(orbit->semimajor_axis > radius)) return 0;
    const uint64_t seed = parent->texture_seed();
    // Procedural radiation scenarios, not measured biological probabilities.
    // Shared parent properties correlate siblings; the moon's draw stays independent.
    const double mass_factor = std::isfinite(parent->mass) && parent->mass > 0
        ? std::clamp(std::pow(parent->mass / jupiter_mass, 1.0 / 6), .6, 1.8) : 1;
    const double spin_factor = std::isfinite(parent->sidereal_rotational_period) && parent->sidereal_rotational_period != 0
        ? std::clamp(std::pow(10 * 3600 / std::abs(parent->sidereal_rotational_period), 1.0 / 6), .7, 1.4) : 1;
    const double transition = (8 + 12 * life_draw(seed ^ 0x62656c7473ULL)) * mass_factor * spin_factor;
    const double slope = 3 + 2 * life_draw(seed ^ 0x736c6f7065ULL);
    const double eccentricity = std::isfinite(orbit->eccentricity)
        && orbit->eccentricity >= 0 && orbit->eccentricity < 1 ? orbit->eccentricity : 0;
    double probability = 0;
    for (int sample = 0; sample < 32; ++sample)
    {
        const double radial = 1 - eccentricity * std::cos(2 * _pi * (sample + .5) / 32);
        const double distance = orbit->semimajor_axis * radial / radius;
        probability += radial * (.01 + .99 / (1 + std::pow(transition / distance, slope))) / 32;
    }
    // Atmospheric mass per unit area supplies a smooth shielding scenario.
    const double gravity = G * mass / std::pow(volumetric_mean_radius, 2);
    const double pressure = get_surface_pressure();
    const double column = std::isfinite(gravity) && gravity > 0 && std::isfinite(pressure)
        ? std::max(0.0, pressure) / gravity : 0;
    return std::clamp(1 - (1 - probability) * std::exp(-column / (oneatm / 9.80665)), 0.0, 1.0);
}

bool Planet::resolve_sim_life(bool randomize_choice)
{
    if (has_life) return *has_life;
    if (has_plants.value_or(false)) return true;
    const double duration = host_luminosity_class_duration_gyr();
    if (std::isfinite(duration) && duration < 1) return false;
    if (typeclass() != class_moon) return has_sim_life.value_or(true);
    const auto unsuitable = [&]()
    {
        has_sim_life.reset();
        return false;
    };
    if (!uses_rocky_map(type) || type == lavaworld || has_water == 0) return unsuitable();
    const double pressure = get_surface_pressure();
    if (!std::isfinite(pressure) || !std::isfinite(has_water)) return has_sim_life.value_or(false);
    if (pressure < 611.657 || pressure >= oneatm * 2000 || has_water < 0) return unsuitable();
    // Missing orbital links during loading must not erase a saved decision.
    if (!orbit || !orbit->center) return has_sim_life.value_or(false);
    const LocalClimate climate = local_climate();
    const double salinity = ocean_chemistry().at("salinity_g_kg").get<double>();
    const double freezing = std::max(double(ORGANIC_LIFE_MIN_TEMP_K), seawater_freezing_k(salinity, pressure));
    const double boiling = std::min(double(ORGANIC_LIFE_MAX_TEMP_K), surface_boiling_k(pressure));
    bool habitat = false;
    for (int row = 0; row <= 16 && !habitat; ++row)
    {
        const double z = -1 + row / 8.0, ring = std::sqrt(std::max(0.0, 1 - z * z));
        for (int column = 0; column < 8; ++column)
        {
            const double angle = 2 * _pi * column / 8;
            const double local = climate.temperature(-ring * std::cos(angle), -ring * std::sin(angle),
                z, climate.sea_level_m, true);
            if (local >= freezing && local < boiling) { habitat = true; break; }
        }
    }
    if (!habitat) return unsuitable();
    if (!has_sim_life || (randomize_choice && texture_randomization_enabled()))
    {
        if (texture_randomization_enabled())
        {
            if (!orbit || !orbit->center) return false;
            const uint64_t pair = (uint64_t(orbit->center->texture_seed()) << 32) | texture_seed();
            has_sim_life = life_draw(pair ^ 0x6c696665ULL) < surface_life_probability();
        }
        else has_sim_life = true;
    }
    return *has_sim_life;
}

std::vector<AstorbRow> astorb;

bool alienorum::render_saved_planet(CelestialObject* object,
    const std::function<void(CelestialObject*)>& render)
{
    if (!object || (object->typeclass() != class_planet && object->typeclass() != class_moon)) return false;
    Planet* source = static_cast<Planet*>(object);
    if (!source->preserve_loaded_parameters || source->rendering_saved_parameters) return false;
    std::lock_guard<std::mutex> lock(source->saved_render_mutex);
    source->ensure_vegetation_color();

    // Generate on an independent physical model; publish textures and rendering caches only.
    // Parsing the snapshot gives the copy its own orbit and atmosphere ownership.
    std::unique_ptr<Planet> copy;
    if (object->typeclass() == class_moon)
    {
        Moon* moon = new Moon;
        copy.reset(moon);
        moon->from_json(static_cast<Moon*>(source)->to_json());
        moon->orbit_type = static_cast<Moon*>(source)->orbit_type;
    }
    else
    {
        copy.reset(new Planet);
        copy->from_json(source->to_json());
    }
    copy->rendering_saved_parameters = true;
    copy->is_bv_observed = source->is_bv_observed;
    copy->cenobj = source->cenobj;
    if (copy->orbit && source->orbit) copy->orbit->center = source->orbit->center;
    copy->fictitious_map_height = source->fictitious_map_height;
    copy->rnd_seed = source->rnd_seed;
    copy->rng = source->rng;
    copy->m_bump_scale = source->m_bump_scale;
    copy->looked_for_maps = source->looked_for_maps;
    copy->ignore_map_files = source->ignore_map_files;
    copy->has_real_maps = source->has_real_maps;
    copy->surface_map_url = source->surface_map_url;
    copy->cloud_map_url = source->cloud_map_url;
    copy->static_clouds = source->static_clouds;
    copy->weather_revision = source->weather_revision;
    copy->cloud_epoch = source->cloud_epoch;
    if (object->typeclass() == class_moon) static_cast<Moon*>(copy.get())->update_location(simnow);
    else copy->update_location(simnow);
    copy->cloud_climate_snapshot = source->cloud_climate_snapshot;

    struct TextureTransfer
    {
        Planet* source;
        Planet* copy;
        void transfer(Planet* from, Planet* to)
        {
            Map* CelestialObject::*const maps[] =
            {
                &CelestialObject::surf_map, &CelestialObject::cloud_map,
                &CelestialObject::night_map, &CelestialObject::ring_map,
                &CelestialObject::ringx_map
            };
            for (auto member : maps)
            {
                to->*member = from->*member;
                from->*member = nullptr;
                if (to->*member) (to->*member)->set_owner(to);
            }
        }
        TextureTransfer(Planet* original, Planet* working) : source(original), copy(working)
        {
            transfer(source, copy);
        }
        ~TextureTransfer()
        {
            transfer(copy, source);
            source->m_bump_scale = copy->m_bump_scale;
            source->looked_for_maps = copy->looked_for_maps;
            source->ignore_map_files = copy->ignore_map_files;
            source->has_real_maps = copy->has_real_maps;
            source->has_sim_life = copy->has_sim_life;
            if (!source->is_bv_observed)
            {
                source->BV_color = copy->BV_color;
                source->VR_color = copy->VR_color;
                source->giant_color_model = copy->giant_color_model;
            }
            source->update_texture_color();
        }
    } textures(source, copy.get());
    render(copy.get());
    return true;
}

std::vector<std::unique_ptr<Moon>> Planet::generate_fictional_moons(std::mt19937_64& random)
{
    std::vector<std::unique_ptr<Moon>> moons;
    Planet* cel = this;
    if (!orbit || !orbit->center || !(mass > 0) || !(orbit->period > 0)) return moons;
    const auto draw = [&](double low, double high)
    {
        return low+(high-low)*double(random() >> 11)*0x1.0p-53;
    };
    double A = sqrt(cel->orbit->period / oneday) / 4;
    double B = sqrt(cel->mass / earth_mass);
    double C = sqrt(A*B);
    double Hill_over_Roche = cel->Hill_sphere_radius() / cel->Roche_limit();
    double D = C * Hill_over_Roche / 500;
    // Small planets on short orbits rarely retain satellite systems. Saturate
    // the adjustment so massive planets on wide orbits keep their distribution.
    const double satellite_retention = std::min(1.0,
        std::sqrt(cel->mass / (10 * earth_mass)) * cel->orbit->period / (365.25 * oneday));
    D *= satellite_retention;

    double P = 0;
    int j=1;
    for (int i=0; i<20; i++)
    {
        Moon *m = new Moon();
        m->rnd_seed = int(random() & 0x7fffffff) | 1;
        m->rng.seed(m->rnd_seed);
        std::string mname = std::string(cel->name) + std::string(" ") + Roman(j);
        snprintf(m->name, sizeof(m->name), "%s", mname.c_str());
        m->namelen = strlen(m->name);
        m->user_added = true;
        m->user_edited = true;
        m->fictional_world = true;
        m->mass = pow(draw(0, 1), 4) * cel->mass / 4000;
        m->volumetric_mean_radius = pow(m->mass / earth_mass, 1.0/3.0) * draw(0.9, 1.5) * earth_radius;
        m->albedo = draw(0.1, 0.6);
        if (!m->lock_bv_color) m->BV_color = draw(0.8, 1.8);
        m->cenobj = cel->cenobj;
        m->epoch = J2000;
        m->equinox = draw(0, _pi*2);
        m->major_moon = true;
        m->orbit = new Orbit();
        m->orbit->center = cel;
        m->orbit->arg_periapsis = draw(0, _pi*2);
        m->orbit->ascending_node = draw(0, _pi*2);
        m->orbit->eccentricity = pow(draw(0, 0.1), 10);
        m->orbit->epoch = J2000;
        m->orbit->mean_anomaly = draw(0, _pi*2);
        if (!P)
        {
            // First fictional moon of the planet. Base the SMA off the Roche limit and rings.
            double inner_bound = m->minimum_safe_pericenter();
            if (cel->ring_radius > inner_bound)
            {
                inner_bound = cel->ring_radius;
            }
            double A = inner_bound * (1.1 + pow(draw(0, 1), 4) * 20);
            m->orbit->semimajor_axis = A;
            m->orbit->compute_period(m->mass);

        }
        else
        {
            // Base the SMA off the previous moon.
            m->orbit->period = draw(1.8, 2.2) * P;
            m->orbit->compute_semimajor_axis(m->mass);

        }

        double Roche_dist = m->orbit->semimajor_axis / cel->Roche_limit(m);
        double tidal_modifier = fmin(1.0, fmax(0.0, (Roche_dist - 1.0) / 10.0));        // 0 at Roche limit for perfect tidal alignment.
        const double inclination_draw = draw(0, 1);
        const double sense_draw = draw(0, 1);
        m->orbit->inclination = sample_orbit_inclination(*m, inclination_draw, sense_draw);
        m->obliquity = pow(draw(0, 1), 10) * half_pi * tidal_modifier;

        if (draw(0,1) > D)
        {
            P = m->orbit->period;
            delete m->orbit;
            m->orbit = nullptr;
            delete m;
            continue;
        }

        if (m->orbit->semimajor_axis > (0.3*cel->Hill_sphere_radius()))
        {
            delete m->orbit;
            m->orbit = nullptr;
            delete m;
            break;
        }
        m->classify();
        m->enforce_orbit_clearance();
        if (m->orbit->semimajor_axis * (1 + m->orbit->eccentricity) > 0.3*cel->Hill_sphere_radius())
        {
            delete m;
            break;
        }
        double disc_area = pow(m->volumetric_mean_radius / earth_radius, 2);
        m->absolute_magnitude = earth_absmag - log(disc_area * m->albedo / earth_albedo) / log(magnbase);
        m->estimate_rotation();
        if (!m->sidereal_rotational_period) m->sidereal_rotational_period = oneday;
        const double initial_axis = m->orbit->semimajor_axis;
        m->apply_cosmic_shoreline();

        m->enforce_orbit_clearance();
        if (m->orbit->semimajor_axis * (1 + m->orbit->eccentricity) > 0.3*cel->Hill_sphere_radius())
        {
            delete m;
            break;
        }

        if (!moons.empty())
        {
            const Moon& previous = *moons.back();
            const double h = 5*std::cbrt((m->mass+previous.mass)/(3*cel->mass));
            const double ratio = (1+previous.orbit->eccentricity+h)/(1-m->orbit->eccentricity-h);
            m->orbit->semimajor_axis = std::max(m->orbit->semimajor_axis, previous.orbit->semimajor_axis*ratio*1.05);
            m->orbit->compute_period(m->mass);
            if (m->orbit->semimajor_axis*(1+m->orbit->eccentricity) > 0.3*cel->Hill_sphere_radius())
            {
                delete m;
                break;
            }
        }
        if (m->orbit->semimajor_axis != initial_axis)
        {
            m->estimate_rotation();
            m->apply_cosmic_shoreline();
        }
        m->distance_known = true;
        m->update_location(simnow);
        moons.emplace_back(m);
        P = m->orbit->period;
        j++;
    }
    return moons;
}

bool Planet::has_fictional_origin() const
{
    if (fictional_world) return true;
    if (typeclass() != class_moon || !user_added || rnd_seed <= 0 || !(rnd_seed & 1)
        || !orbit || !orbit->center || orbit->center->typeclass() != class_planet) return false;

    // Older System Explorer saves keep the generated seed but lack an origin field.
    // That generator drew one seed followed by 14 values per candidate, even for discarded moons.
    std::mt19937_64 random(orbit->center->texture_seed());
    for (int candidate = 0; candidate < 20; ++candidate)
    {
        if ((int(random() & 0x7fffffff) | 1) == rnd_seed) return true;
        random.discard(14);
    }
    return false;
}

void Planet::refresh_host_display_designation()
{
    if (!orbit || !orbit->center || orbit->center->typeclass() != class_star) return;
    const std::string source = display_designation.empty() ? catalog_designation : display_designation;
    if (source.size() < 3 || source.back() < 'b' || source.back() > 'z' ||
        std::islower(static_cast<unsigned char>(source[source.size() - 2]))) return;
    const bool use_designation = name == display_designation || name == catalog_designation;
    display_designation = std::string(orbit->center->name) + " " + source.back();
    if (use_designation)
    {
        snprintf(name, sizeof(name), "%s", display_designation.c_str());
        namelen = 0;
    }
}

static bool constrained_atmospheric_composition(const Planet& planet)
{
    return planet.atm && (planet.atm->pressure_supplied
        || (planet.atm->pressure_model.is_object()
            && (planet.atm->pressure_model.value("status", "") == "estimated"
                || planet.atm->pressure_model.value("inventory_source", "") == "joint_inference")));
}

static void record_climate_consistency(Planet& planet)
{
    if (!planet.atm || !planet.atm->pressure_model.is_object()
        || !planet.atm->pressure_model.contains("climate_proxy_k")) return;
    auto& model = planet.atm->pressure_model;
    const double proxy = model["climate_proxy_k"].get<double>();
    const double rendered = planet.estimate_surface_temperature();
    if (!std::isfinite(rendered)) return;
    model["climate_consistency"] =
    {
        {"reservoir_proxy_k", proxy}, {"rendered_mean_k", rendered}, {"difference_k", rendered - proxy},
        {"frozen_water_disagreement", (proxy < water_freezing) != (rendered < water_freezing)},
        {"interpretation", "Shared_radiation_and_partition;residual_and_constraints_in_climate_solution"}
    };
    if (planet.atm->comp)
    {
        const json composition = planet.atm->comp->to_json();
        model["rendered_composition"] = composition;
        model["rendered_composition_source"] = model.value("generated_composition", json(nullptr)) == composition
            ? "conserved_secondary_volatile_budget" : "separate_supplied_or_authored_composition_scenario";
    }
}

void Planet::ensure_environment()
{
    if (!environment_pending || planet_environments_deferred) return;
    // Finish on the display thread before publishing the planet to texture workers.
    if (fictional_world)
    {
        environment_pending = false;
        apply_cosmic_shoreline(true);
        if (get_surface_pressure() > 0) get_atmospheric_tau();
        return;
    }
    setup_atm_ring_props(true);
}

void alienorum::Planet::setup_atm_ring_props(bool infer_rotation)
{
    if (planet_environments_deferred && typeclass() == class_planet)
    {
        environment_pending = true;
        return;
    }
    environment_pending = false;
    classify();
    if (infer_rotation) estimate_rotation();
    apply_cosmic_shoreline(infer_rotation);
    if (infer_rotation) oblateness = rotational_oblateness();
    const bool habitable = estimate_habitability();
    if (!constrained_atmospheric_composition(*this))
    {
        if (habitable && type != hycean) ensure_atmosphere()->ensure_composition()->generate_fictitious_habitable();
        else ensure_atmosphere()->ensure_composition()->generate_fictitious_for_planet(type);
    }

    if (!has_supplied_mean_temperature()) temperature = 0;
    estimate_surface_temperature();
    record_climate_consistency(*this);

    if (typeclass() == class_planet)
    {
        generate_ring_parameters();
    }
}

void alienorum::Planet::apply_cosmic_shoreline()
{
    apply_cosmic_shoreline(false);
}

static cel_obj_type gaseous_planet_type(bool giant, const Orbit* stellar_orbit, double equilibrium)
{
    if (!giant) return ice_giant;
    if (stellar_orbit && stellar_orbit->period > 0 && stellar_orbit->period < 10 * oneday) return hot_jupiter;
    if (equilibrium >= 350 && equilibrium < 800) return clearskies;
    return gas_giant;
}

void alienorum::Planet::apply_cosmic_shoreline(bool refresh_inferred_rotation)
{
    if (atm && (atm->pressure_supplied || has_seasonal_pressure() ||
        (atm->pressure_model.is_object() &&
            (atm->pressure_model.value("lock_pressure", json()) == true ||
             atm->pressure_model.value("basis", "") == "airless_surface_observation_scenario")))) return;
    CelestialObject *plc = get_light_center();
    if (plc
        && (user_added || plc->seqno)                                          // Real solar system objects are already known to have/not have an atmosphere.
        && plc->typeclass() == class_star
    )
    {
        // Dereferenced, so it has to be there and it has to be a star: a rogue planet's light
        // center is a null pointer, and a moon of one leads somewhere that is not a Star.
        Star& host = *static_cast<Star*>(plc);
        AtmosphericInventory inventory = CosmicShore::default_inventory(host, *this);
        bool custom_inventory = atm && atm->pressure_model.is_object()
            && atm->pressure_model.contains("inventory");
        if (custom_inventory)
        {
            AtmosphericInventory saved = inventory;
            if (!saved.from_json(atm->pressure_model["inventory"])) return;
            const json& model = atm->pressure_model;
            AtmosphericInventory previous_default = inventory;
            const bool unchanged_default = model.contains("default_inventory")
                && previous_default.from_json(model["default_inventory"])
                && saved.to_json() == previous_default.to_json();
            const bool legacy_default = model.value("model", "") == "volatile_budget_v1"
                && model.value("inventory_source", "") == "default_scenario"
                && saved.to_json() == CosmicShore::default_inventory(host).to_json();
            custom_inventory = !unchanged_default && !legacy_default;
            if (custom_inventory) inventory = saved;
        }
        // An authored budget fixes a single history. For inferred inventories,
        // compare the whole population before applying any one envelope fit.
        if (!custom_inventory && apply_joint_planet_inference(host, *this))
        {
            record_climate_consistency(*this);
            return;
        }
        if (classification_evidence.is_object()) classification_evidence.erase("joint_inference");
        const json& envelope = CosmicShore::envelope_scenario(host, *this, inventory);
        if (envelope.value("applicable", false) && envelope.value("selection_applied", false))
        {
            if (radius_estimate_supplied && std::isfinite(volumetric_mean_radius) && volumetric_mean_radius > 0
                && (!classification_evidence.is_object() || !classification_evidence.contains("catalog_radius")))
            {
                classification_evidence["catalog_radius"] = {{"value_m", volumetric_mean_radius},
                    {"evidence", "supplied_estimate"}, {"use", "provenance_only_when_a_composition_radius_is_available"}};
                if (std::isfinite(radius_error_upper)) classification_evidence["catalog_radius"]["error_upper_m"] = radius_error_upper;
                if (std::isfinite(radius_error_lower)) classification_evidence["catalog_radius"]["error_lower_m"] = radius_error_lower;
            }
            const bool gaseous = envelope.value("outcome", "") == "mini_neptune";
            const cel_obj_type old_type = type;
            const double old_radius = volumetric_mean_radius;
            const double modeled_radius = envelope.at(gaseous ? "envelope_radius_m" : "core_radius_m").get<double>();
            if (gaseous)
            {
                const bool giant = mass >= giant_mass_cutoff || modeled_radius >= 6 * earth_radius;
                type = gaseous_planet_type(giant, orbit && orbit->center == &host ? orbit : nullptr,
                    giant ? equilibrium_temperature() : NAN);
            }
            else if (uses_gaseous_map(type)) type = rocky;
            if (type != old_type)
            {
                estimate_radius();
                set_color_from_type(is_in_con_HZ());
            }
            if (radius_evidence != PlanetMeasurement::observed)
            {
                volumetric_mean_radius = modeled_radius;
                radius_evidence = PlanetMeasurement::estimated;
                radius_estimate_supplied = false;
                radius_error_upper = radius_error_lower = NAN;
            }
            if (!classification_evidence.contains("primordial_envelope") || classification_evidence["primordial_envelope"] != envelope)
                classification_evidence["primordial_envelope"] = envelope;
            classification_evidence["class_code"] = static_cast<int>(type);
            classification_evidence["density_g_cm3"] = mass / sphere_volume(volumetric_mean_radius) * 1e-6;
            if (old_type != type) classification_evidence["basis"] = "volatile_structure_scenarios";
            // The volatile budget below uses tidal heat from the final geometry and spin.
            if (refresh_inferred_rotation && (type != old_type || volumetric_mean_radius != old_radius))
                estimate_rotation();
        }
        else if (typeclass() == class_planet && !lock_type && uses_rocky_map(type) && std::isfinite(mass)
            && mass >= giant_mass_cutoff && radius_evidence != PlanetMeasurement::observed)
        {
            // The primordial-envelope fit excludes giant masses. Apply the same size-based
            // classification as catalog loading before estimating an atmosphere for this body.
            radius_evidence = PlanetMeasurement::estimated;
            classify(is_in_con_HZ(), false, false);
            if (refresh_inferred_rotation) estimate_rotation();
        }
        AtmosphericEstimate estimate = custom_inventory ? CosmicShore::estimate_atmosphere(host, *this, inventory)
            : CosmicShore::estimate_atmosphere(host, *this);
        // Incomplete geometry/illumination must not erase an existing estimate.
        if (!estimate.valid) return;
        Atmosphere* atmosphere = ensure_atmosphere();
        const bool model_composition = !atmosphere->comp || (atmosphere->pressure_model.is_object()
            && atmosphere->pressure_model.contains("generated_composition")
            && atmosphere->pressure_model["generated_composition"] == atmosphere->comp->to_json());
        atmosphere->surface_pressure = estimate.pressure;
        atmosphere->pressure_model = std::move(estimate.diagnostics);
        atmosphere->pressure_model["inventory_source"] = custom_inventory ? "saved_scenario" : "default_scenario";
        if (model_composition && !uses_gaseous_map(type))
        {
            const double total = estimate.co2_moles + estimate.nitrogen_moles + estimate.water_moles;
            if (total > 0 || atmosphere->comp)
            {
                AtmosphereComposition* composition = atmosphere->ensure_composition();
                *composition = AtmosphereComposition(this);
                if (total > 0)
                {
                    composition->CO2_portion = estimate.co2_moles / total;
                    composition->N2_portion = estimate.nitrogen_moles / total;
                    composition->H2O_portion = estimate.water_moles / total;
                }
                atmosphere->pressure_model["generated_composition"] = composition->to_json();
            }
        }
        if (!has_supplied_mean_temperature()) temperature = 0;
        estimate_surface_temperature();
        estimate_surface_water();
        record_climate_consistency(*this);
    }
}

bool Planet::estimate_surface_water(bool replace_supplied, const std::vector<double>& heights)
{
    if (!replace_supplied && (has_water_supplied || preserve_loaded_parameters || rendering_saved_parameters)) return false;
    if (!uses_rocky_map(type) || type == waterworld || type == hycean) return false;
    CelestialObject* light = get_light_center();
    if (!light || light->typeclass() != class_star || (!replace_supplied && !user_added && !light->seqno)) return false;
    Star& host = *static_cast<Star*>(light);
    AtmosphericInventory inventory = CosmicShore::default_inventory(host, *this);
    const json* scenario = nullptr;
    if (atm && atm->pressure_model.is_object() && atm->pressure_model.contains("inventory"))
        scenario = &atm->pressure_model["inventory"];
    else if (surface_water_model.is_object() && surface_water_model.contains("inventory"))
        scenario = &surface_water_model["inventory"];
    if (scenario && !inventory.from_json(*scenario)) return false;
    const json inputs = CosmicShore::input_state(host, *this, inventory);
    if (!replace_supplied && heights.empty() && surface_water_model.is_object()
        && surface_water_model.value("terrain", json()) != "gaussian_prior"
        && surface_water_model.value("input_state", json(nullptr)) == inputs
        && surface_water_model.contains("level") && surface_water_model["level"].is_number()
        && has_water == surface_water_model["level"].get<float>()) return true;
    AtmosphericEstimate fresh;
    const json* budget = nullptr;
    if (atm && atm->pressure_model.is_object() && atm->pressure_model.value("input_state", json(nullptr)) == inputs
        && atm->pressure_model.value("status", "") == "estimated") budget = &atm->pressure_model;
    else
    {
        fresh = CosmicShore::estimate_atmosphere(host, *this, inventory);
        if (!fresh.valid) return false;
        budget = &fresh.diagnostics;
    }
    auto estimate = CosmicShore::estimate_surface_water(*this, *budget, heights);
    if (!estimate.valid) return false;
    estimate.diagnostics["input_state"] = inputs;
    // Keep a calibrated terrain waterline while its physical budget is unchanged.
    if (!replace_supplied && heights.empty() && surface_water_model.is_object()
        && surface_water_model.value("terrain", json()) != "gaussian_prior"
        && surface_water_model.contains("basis") && surface_water_model["basis"] == estimate.diagnostics["basis"]
        && surface_water_model.contains("level") && surface_water_model["level"].is_number()
        && has_water == surface_water_model["level"].get<float>()) return true;
    has_water = estimate.level;
    has_water_supplied = false;
    surface_water_model = estimate.diagnostics;
    return true;
}

bool alienorum::Planet::estimate_habitability()
{
    if (preserve_loaded_parameters)
    {
        const double press = get_surface_pressure();
        const double surface = estimate_surface_temperature();
        return has_water >= 0.05 && is_in_con_HZ() && mass > 0.02 * earth_mass
            && press >= 600 && press < oneatm * 2000
            && surface > 0.9 * water_freezing && surface < 320;
    }
    const bool water_constrained = has_water_supplied || estimate_surface_water() || surface_water_model.is_object();
    if (!water_constrained && (type == waterworld || type == hycean))
    {
        has_water = 1;
    }
    else if (!water_constrained && texture_randomization_enabled())
    {
        has_water = 0;
    }

    double press = get_surface_pressure();
    if (press < 150) return false;

    if (!has_supplied_mean_temperature()) temperature = 0;            // force refresh
    double T_surf = estimate_surface_temperature();
    const double Tboil = water_freezing+100;                                     // at reference pressure

    // Constants for water b.p.
    const double R = 8.314;                                         // J/(mol*K)
    const double DELTA_H_VAP = 40660.0;                             // J/mol
    const double P1 = 1.0e+5;  

    // Clausius-Clapeyron calculation
    double inv_T1 = 1.0 / Tboil;
    double gas_constant_ratio = R / DELTA_H_VAP;
    double pressure_log = std::log(press / P1);

    double inv_T2 = inv_T1 - (gas_constant_ratio * pressure_log);
    double T_boil = 1.0 / inv_T2;
    // std::cout << "At " << (press / oneatm) << " atmospheres, water boils at " << T_boil << " K." << std::endl;

    bool life_possible = false;

    AtmosphereComposition *ac = atm ? atm->ensure_composition() : nullptr;
    life_possible = (is_in_con_HZ() && mass > 0.02 * earth_mass);       // Based on Titan's mass.
    if (texture_randomization_enabled() && ac && !constrained_atmospheric_composition(*this))
    {
        if (life_possible)
        {
            if (!texture_tau_calculator_active()) ac->generate_fictitious_habitable();
            press = get_surface_pressure();
            atm->calculate_tau(press);
            if (!has_supplied_mean_temperature()) temperature = 0;            // force refresh
            T_surf = estimate_surface_temperature();
        }
        else if (!texture_tau_calculator_active()) ac->generate_fictitious_for_planet(type);
        press = get_surface_pressure();
    }
    life_possible = (life_possible
        && press >= 600
        && T_surf > 0.9*water_freezing && T_surf < 320
        && press < oneatm*2000);

    if (atm) atm->calculate_tau(press);

    if (life_possible)
    {
        if (!has_supplied_mean_temperature()) temperature = 0;        // force refresh
        T_surf = estimate_surface_temperature();
        #ifdef DEBUG
            /*std::cout << "Surface pressure: " << (press / 101325) << " atm." << std::endl << std::flush;
            std::cout << "Surface temperature: " << T_surf << " K." << std::endl << std::flush;*/
        #endif

        if (!water_constrained && !has_water && texture_randomization_enabled())
        {
            if (type == waterworld || type == hycean) has_water = 1;
            else if (T_surf < 0.9 * water_freezing)
            {
                has_water = 1;
            }
            else if (T_surf < T_boil * 1.1)
            {
                double max_water = pow((T_boil*1.1 - T_surf) / (T_boil*1.1 - 0.9*water_freezing), 0.2);
                has_water = cel_frand(0, max_water);
            }
        }

        if (ac && !constrained_atmospheric_composition(*this)) ac->H2O_portion = 0.014 * has_water;
        if (!has_supplied_mean_temperature()) temperature = 0;        // force refresh
        if (atm) atm->calculate_tau(press);
        T_surf = estimate_surface_temperature();

        life_possible = (has_water >= 0.05
            && press >= 600
            && T_surf > 0.9*water_freezing && T_surf < 320
            && press < oneatm*2000);

        if (texture_randomization_enabled() && ac && !constrained_atmospheric_composition(*this))
        {
            if (life_possible)
            {
                if (!texture_tau_calculator_active()) ac->generate_fictitious_habitable();
                press = get_surface_pressure();
                atm->calculate_tau(press);
            }
        }
    }

    if (!has_supplied_mean_temperature()) temperature = 0;                    // force refresh
    press = get_surface_pressure();     // just in case
    if (atm) atm->calculate_tau(press);
    T_surf = estimate_surface_temperature();

    return life_possible;
}

namespace
{
    double stellar_element_offset(const Star& host, const std::string& element)
    {
        if (!host.stellar_abundances.is_object()) return NAN;
        for (const auto& bundle : host.stellar_abundances)
        {
            if (!bundle.is_object() || !bundle.contains("elements")) continue;
            const auto& elements = bundle["elements"];
            if (!elements.is_object() || !elements.contains(element) || !elements[element].is_object()) continue;
            const auto& measurement = elements[element];
            const double dex = ocean_numeric(measurement, "dex");
            const std::string ratio = measurement.value("ratio", "");
            if (ratio == "[" + element + "/H]" && std::isfinite(dex)) return dex;
            if (ratio == "[" + element + "/Fe]" && std::isfinite(dex))
            {
                if (elements.contains("Fe") && elements["Fe"].is_object()
                    && elements["Fe"].value("ratio", "") == "[Fe/H]")
                {
                    const double iron = ocean_numeric(elements["Fe"], "dex");
                    if (std::isfinite(iron)) return dex + iron;
                }
                if (std::isfinite(host.metallicity) && host.metallicity_ratio == MetallicityRatio::FeH) return dex + host.metallicity;
            }
        }
        return NAN;
    }
}

bool Planet::has_spectral_giant_color() const
{
    return (type == gas_giant || type == ice_giant) && !lock_bv_color && !is_bv_observed
        && valid_giant_reflectance(giant_color_model, BV_color);
}

double Planet::reflected_vr_color() const
{
    if (!has_spectral_giant_color()) return BV_color;
    const auto& color = giant_color_model.contains("texture") ? giant_color_model["texture"] : giant_color_model;
    return color["VR"].get<double>();
}

bool Planet::estimate_cool_giant_color()
{
    if (lock_bv_color || is_bv_observed || preserve_loaded_parameters || (type != gas_giant && type != ice_giant)) return false;
    GiantReflectanceInput input;
    input.seed = texture_seed();
    input.neptune = type == ice_giant;
    input.earth_masses = mass / earth_mass;
    input.gravity_m_s2 = volumetric_mean_radius > 0 ? G * mass / (volumetric_mean_radius * volumetric_mean_radius) : NAN;
    // Avoid a color -> Bond albedo -> temperature -> color feedback loop.
    // Use supplied temperatures, otherwise luminosity/orbit with a fixed Bond .3 proxy.
    auto* light = get_light_center();
    const Star* host = light && light->typeclass() == class_star ? static_cast<Star*>(light) : nullptr;
    double proxy = NAN;
    if (has_supplied_mean_temperature() && std::isfinite(temperature) && temperature > 0)
    {
        proxy = temperature;
        input.equivalent_axis_au = std::pow(255.0 / proxy, 2);
    }
    else if (host && orbit)
    {
        const CelestialObject* stellar_orbiter = this;
        for (int level = 0; level < 16 && stellar_orbiter->orbit
            && stellar_orbiter->orbit->center && stellar_orbiter->orbit->center != host; ++level)
            stellar_orbiter = stellar_orbiter->orbit->center;
        if (!stellar_orbiter->orbit || stellar_orbiter->orbit->center != host
            || !(stellar_orbiter->orbit->semimajor_axis > 0)) return false;
        const double stellar_temperature = host->temperature > 0 ? host->temperature
            : Star::interpolate_mseq_temp(Star::get_mseqidx_from_BV(host->BV_color));
        const double luminosity = host->bolometric_luminosity(stellar_temperature);
        const double axis = stellar_orbiter->orbit->semimajor_axis / AU;
        const double irradiation = luminosity / (axis * axis);
        if (std::isfinite(irradiation) && irradiation > 0)
        {
            proxy = 255 * std::pow(irradiation, .25);
            input.equivalent_axis_au = 1 / std::sqrt(irradiation);
        }
    }
    if (!std::isfinite(proxy) || proxy > 350) return false;
    if (host)
    {
        input.stellar_temperature_k = host->temperature > 0 ? host->temperature
            : Star::interpolate_mseq_temp(Star::get_mseqidx_from_BV(host->BV_color));
        if (host->has_hydrogen_scale())
            input.stellar_metallicity_dex = host->metallicity;
        const double carbon = stellar_element_offset(*host, "C");
        const double iron = stellar_element_offset(*host, "Fe");
        if (std::isfinite(carbon)) input.carbon_relative_to_iron_dex = carbon
            - (std::isfinite(iron) ? iron : std::isfinite(input.stellar_metallicity_dex) ? input.stellar_metallicity_dex : 0);
    }
    if (atm && atm->comp && atm->pressure_supplied)
    {
        input.methane_fraction = atm->comp->CH4_portion;
        input.haze = atm->particulates;
    }
    const json model = estimate_giant_reflectance(input);
    if (!model.is_object()) return false;
    giant_color_model = model;
    giant_color_model["temperature_proxy_k"] = proxy;
    giant_color_model["temperature_supplied"] = has_supplied_mean_temperature();
    if (!is_bv_observed) BV_color = model["BV"].get<double>();
    VR_color = model["VR"].get<double>();
    return true;
}

void Planet::set_color_from_type(bool HZ)
{
    if (lock_bv_color || is_bv_observed || preserve_loaded_parameters) return;
    if (estimate_cool_giant_color()) return;
    giant_color_model = nullptr;

    if (type == gas_giant)
    {
        BV_color = 0.98;         // average of Jupiter and Saturn.
        #if debug_planet_class_color
        std::cout << name << " B-V color defined as " << BV_color << " based on average of Jupiter and Saturn." << std::endl;
        #endif
    }
    else if (type == rocky)
    {
        if (HZ)
        {
            BV_color = 0.2;                     // estimate same as Earth.
            #if debug_planet_class_color
            std::cout << name << " B-V color defined as " << BV_color << " similar to Earth." << std::endl;
            #endif
        }
        else
        {
            BV_color = 1;
            #if debug_planet_class_color
            std::cout << name << " B-V color defined as " << BV_color << " for a lifeless rocky planet." << std::endl;
            #endif
        }
    }
    else if (type == clearskies)
    {
        BV_color = 0;                               // required for equilibrium_temperature.
        double T = equilibrium_temperature();
        
        // Clamp the temperature within the Class III bounds for the calculation
        double bounded_T = fmin(800.0, fmax(350.0, T));
        
        // Normalize the temperature to a 0.0 to 1.0 scale across the Class III window
        double t_ratio = (bounded_T - 350.0) / (800.0 - 350.0);
        
        // At 350 K (t_ratio = 0), B-V is 0.4 (Neptune-like).
        // At 800 K (t_ratio = 1), B-V drops to -0.15 (deep alkali azure).
        BV_color = 0.4 - (0.55 * t_ratio);
        #if debug_planet_class_color
        std::cout << name << " B-V color defined as " << BV_color << " based on eq temp " << T
            << "." << std::endl;
        #endif
    }
    else if (type == hot_jupiter)
    {
        // https://en.wikipedia.org/wiki/HD_189733_b#/media/File:HD_189733b_blue_planet.png with universal B-V correction added.
        double bluest = -0.1;
        BV_color = bluest;                          // required for equilibrium_temperature.

        // https://iopscience.iop.org/article/10.3847/1538-4357/aadd9e
        // https://experts.arizona.edu/en/publications/absorption-spectra-of-the-prototype-hot-jupiters-determination-of
        // https://www.cambridge.org/core/journals/proceedings-of-the-international-astronomical-union/article/absorption-spectra-of-the-prototype-hotjupiters-determination-of-atmospheric-constituents-and-structure/654C6A452CD94ABC335C2281F8108FD0
        // https://academic.oup.com/mnras/article/437/1/46/992656
        // https://arxiv.org/html/2603.02409
        // https://www.aanda.org/articles/aa/full_html/2019/07/aa35089-19/aa35089-19.html
        // https://academic.oup.com/mnras/article/426/3/2483/989230
        // https://repository.arizona.edu/handle/10150/628273
        double T = equilibrium_temperature();
        BV_color = 0.98 + (bluest-0.98) / (1.0 + 0.002 * fabs(T-1200));
        #if debug_planet_class_color
        std::cout << name << " B-V color defined as " << BV_color << " based on eq temp " << T
            << "." << std::endl;
        #endif
    }
    else if (type == ice_giant)
    {
        BV_color = 0.49;    // average of Uranus and Neptune.
        #if debug_planet_class_color
        std::cout << name << " B-V color defined as " << BV_color << " average of Uranus and Neptune." << std::endl;
        #endif
    }
    else if (type == icy)
    {
        BV_color = 0.6;
        #if debug_planet_class_color
        std::cout << name << " B-V color defined as " << BV_color << " for an icy world." << std::endl;
        #endif
    }
    else if (type == lavaworld)
    {
        BV_color = 1.3;
        #if debug_planet_class_color
        std::cout << name << " B-V color defined as " << BV_color << " for a lava world." << std::endl;
        #endif
    }
    else if (type == waterworld || type == hycean)
    {
        BV_color = -0.3;
        #if debug_planet_class_color
        std::cout << name << " B-V color defined as " << BV_color << " for an ocean world." << std::endl;
        #endif
    }
}

double Planet::seasonal_surface_pressure(double julian_date) const
{
    if (!std::isfinite(julian_date))
        julian_date = std::isfinite(cloud_epoch) ? J2000 + (cloud_epoch - J2000_TIME_T) / oneday : JDnow;
    return atm->surface_pressure * atm->seasonal_pressure.fraction_at(julian_date);
}

bool Planet::set_surface_pressure_reference(double pressure_pa)
{
    if (!std::isfinite(pressure_pa) || pressure_pa < 0) return false;
    auto* atmosphere = ensure_atmosphere();
    atmosphere->surface_pressure = pressure_pa;
    atmosphere->pressure_supplied = true;
    return true;
}

double alienorum::Planet::get_atmospheric_tau()
{
    if (!atm) return 0;
    if (rendering_saved_parameters && !atm->comp) return atm->tau;

    // A real, explicitly-set composition can legitimately compute to zero tau -- Earth's N2/O2/Ar
    // air isn't in the tracked greenhouse-gas list at all -- so a zero result is not itself a sign
    // that composition data is missing. Only invent a fictitious composition when there is truly
    // none to work with; once one exists (real or invented), recompute tau from it every time
    // rather than trusting a stale cached value that a falsy tau can't be told apart from.
    if (!atm->comp)
    {
        double press = atm->surface_pressure;
        atm->ensure_composition()->generate_fictitious_for_planet(type);
        if (press) atm->surface_pressure = press;
    }
    atm->calculate_tau(get_surface_pressure());
    return atm->tau;
}

void Planet::classify()
{
    if (lock_type && (uses_rocky_map(type) || uses_gaseous_map(type))) return;
    classify(is_in_con_HZ(), false, preserve_loaded_parameters);
}

void Planet::classify(bool HZ, bool mnrk, bool ck)
{
    if (lock_type && (uses_rocky_map(type) || uses_gaseous_map(type)))
    {
        if (!classification_evidence.is_object()) classification_evidence = json::object();
        classification_evidence["basis"] = "explicit_type_lock";
        classification_evidence["class_code"] = static_cast<int>(type);
        if (classification_evidence.contains("primordial_envelope"))
            classification_evidence["primordial_envelope"]["selection_applied"] = false;
        return;
    }
    const cel_obj_type previous_type = type;
    json catalog_radius = classification_evidence.is_object()
        ? classification_evidence.value("catalog_radius", json(nullptr)) : json(nullptr);
    if (radius_estimate_supplied && !catalog_radius.is_object()
        && std::isfinite(volumetric_mean_radius) && volumetric_mean_radius > 0)
    {
        catalog_radius = {{"value_m", volumetric_mean_radius}, {"evidence", "supplied_estimate"},
            {"use", "provenance_only_when_a_composition_radius_is_available"}};
        if (std::isfinite(radius_error_upper)) catalog_radius["error_upper_m"] = radius_error_upper;
        if (std::isfinite(radius_error_lower)) catalog_radius["error_lower_m"] = radius_error_lower;
    }
    if (mnrk)
    {
        if (mass_evidence == PlanetMeasurement::unknown && std::isfinite(mass) && mass > 0)
            mass_evidence = msini > 0 && mass <= msini * 1.000001 ? PlanetMeasurement::minimum : PlanetMeasurement::observed;
        if (radius_evidence == PlanetMeasurement::unknown && std::isfinite(volumetric_mean_radius) && volumetric_mean_radius > 0)
            radius_evidence = PlanetMeasurement::observed;
    }
    const bool valid_mass = std::isfinite(mass) && mass > 0;
    const bool valid_radius = std::isfinite(volumetric_mean_radius) && volumetric_mean_radius > 0;
    const bool measured_radius = valid_radius && radius_evidence == PlanetMeasurement::observed;
    const bool measured_density = valid_mass && measured_radius && mass_evidence == PlanetMeasurement::observed;
    const bool lower_density_bound = valid_mass && measured_radius && mass_evidence == PlanetMeasurement::minimum;
    const double density = valid_mass && valid_radius ? mass / sphere_volume(volumetric_mean_radius) * 1e-6 : NAN;
    // Preserve the RV lower bound separately from the density of the adopted physical model.
    const double minimum_mass = lower_density_bound ? mass
        : measured_radius && valid_mass && !measured_density && std::isfinite(msini) && msini > 0 && msini <= mass
            ? msini : NAN;
    const double minimum_density = std::isfinite(minimum_mass)
        ? minimum_mass / sphere_volume(volumetric_mean_radius) * 1e-6 : NAN;
    const double density_constraint = measured_radius && valid_mass ? density : NAN;
    json published_evidence = json::object();
    for (const char* key : {"bulk_composition", "atmosphere_observations", "published_observations", "joint_inference"})
    {
        if (classification_evidence.contains(key))
            published_evidence[key] = std::move(classification_evidence[key]);
    }
    classification_evidence = std::move(published_evidence);
    classification_evidence["mass_evidence"] = static_cast<int>(mass_evidence);
    classification_evidence["radius_evidence"] = static_cast<int>(radius_evidence);
    classification_evidence["density_g_cm3"] = std::isfinite(density) ? json(density) : json(nullptr);
    classification_evidence["density_observed"] = measured_density;
    classification_evidence["density_is_lower_bound"] = lower_density_bound;
    classification_evidence["density_estimated"] = std::isfinite(density) && !measured_density && !lower_density_bound;
    classification_evidence["minimum_density_g_cm3"] = std::isfinite(minimum_density) ? json(minimum_density) : json(nullptr);
    classification_evidence["density_constraint_g_cm3"] = std::isfinite(density_constraint) ? json(density_constraint) : json(nullptr);
    classification_evidence["density_constraint_basis"] = !std::isfinite(density_constraint) ? "radius_unmeasured_or_mass_absent"
        : measured_density ? "observed_mass_and_radius"
        : lower_density_bound ? "minimum_mass_and_observed_radius" : "adopted_mass_and_observed_radius";
    classification_evidence["metallicity_applied"] = false;
    if (catalog_radius.is_object()) classification_evidence["catalog_radius"] = std::move(catalog_radius);

    Star* host = nullptr;
    Orbit* stellar_orbit = nullptr;
    std::set<const CelestialObject*> visited;
    CelestialObject* body = this;
    while (body && body->orbit && body->orbit->center && visited.insert(body).second)
    {
        CelestialObject* parent = body->orbit->center;
        if (parent->typeclass() == class_star)
        {
            host = static_cast<Star*>(parent);
            stellar_orbit = body->orbit;
            break;
        }
        body = parent;
    }
    double irradiation = NAN, equilibrium = NAN;
    if (host && stellar_orbit && std::isfinite(stellar_orbit->semimajor_axis) && stellar_orbit->semimajor_axis > 0)
    {
        const double teff = host->temperature > 0 ? host->temperature : host->estimate_temperature();
        const double luminosity = host->bolometric_luminosity(teff);
        irradiation = luminosity / pow(stellar_orbit->semimajor_axis / AU, 2);
        // A fixed neutral albedo for an unmeasured surface avoids a class/color feedback loop.
        const double bond = std::isfinite(bond_albedo) ? bond_albedo
            : std::isfinite(albedo) && albedo > 0 ? std::clamp(albedo, 0.0, 1.0) : 0.3;
        equilibrium = pow(irradiation * (1.0 - bond) / (4.0 * STEFAN_BOLTZMANN_NORM), 0.25);
        classification_evidence["host"] = host->name;
        classification_evidence["stellar_chemistry"] = host->chemistry_diagnostics();
        classification_evidence["formation_chemistry"] = planet_formation_chemistry(*host);
        classification_evidence["bond_albedo"] = bond;
    }
    const double surface_temperature = std::isfinite(temperature) && temperature > 0 ? temperature : equilibrium;
    classification_evidence["irradiation_earth"] = std::isfinite(irradiation) ? json(irradiation) : json(nullptr);
    classification_evidence["equilibrium_temperature_k"] = std::isfinite(equilibrium) ? json(equilibrium) : json(nullptr);
    classification_evidence["surface_temperature_k"] = std::isfinite(surface_temperature) ? json(surface_temperature) : json(nullptr);
    if (!valid_mass && !measured_radius)
    {
        if (!uses_rocky_map(type) && !uses_gaseous_map(type)) type = rocky;
        classification_evidence["basis"] = "insufficient_planetary_properties";
        classification_evidence["class_code"] = static_cast<int>(type);
        return;
    }

    const double radius_earth = volumetric_mean_radius / earth_radius;
    const bool dense_solid = std::isfinite(density_constraint) && density_constraint >= 3.2 && mass < jupiter_mass;
    bool solid = dense_solid || (valid_mass && mass < rocky_mass_cutoff && (!measured_radius || radius_earth <= 1.8)) ||
        (!valid_mass && measured_radius && radius_earth <= 1.8);
    bool compact_prior = false;
    classification_evidence["basis"] = measured_radius && valid_mass
        ? classification_evidence["density_constraint_basis"].get<std::string>()
        : measured_radius ? "observed_radius" : "mass_with_radius_unavailable_or_estimated";

    const bool inclination_mass = mass_evidence == PlanetMeasurement::estimated
        && std::isfinite(msini) && msini > 0 && msini <= mass;
    classification_evidence["mass_from_rv_inclination"] = inclination_mass;
    if (host && valid_mass && (mass_evidence == PlanetMeasurement::observed || inclination_mass
        || mass_evidence == PlanetMeasurement::minimum)
        && !measured_radius && typeclass() == class_planet)
    {
        const double error_mass = inclination_mass ? msini : mass;
        const double relative_error = std::isfinite(mass_error_upper) && std::isfinite(mass_error_lower)
            ? fmax(fabs(mass_error_upper), fabs(mass_error_lower)) / error_mass : NAN;
        const MetallicityPrior prior = planet_envelope_prior(*host, mass / earth_mass, irradiation, relative_error);
        classification_evidence["metallicity_model"] = prior.reason;
        if (prior.applicable)
        {
            classification_evidence[prior.formation_scenario ? "baseline_envelope_score"
                : prior.class_balanced ? "baseline_large_radius_score" : "baseline_large_radius_probability"] = prior.baseline;
            classification_evidence[prior.formation_scenario ? "envelope_score"
                : prior.class_balanced ? "large_radius_score" : "large_radius_probability"] = prior.probability;
            classification_evidence["metallicity_support"] = prior.formation_scenario ? "formation_scenario" : "empirical_radius_proxy";
            classification_evidence["metallicity_empirical_weight"] = prior.empirical_weight;
            // Scores select a scenario; measured radii and explicit type locks outrank it.
            if (prior.class_balanced || prior.formation_scenario ||
                (solid == (prior.baseline < 0.5) && (prior.baseline < 0.5) != (prior.probability < 0.5)))
            {
                solid = prior.probability < 0.5;
                compact_prior = solid;
                classification_evidence["metallicity_applied"] = true;
            }
        }
    }
    else classification_evidence["metallicity_model"] = "direct_observations_or_no_eligible_host";

    bool envelope_selection = false;
    double structure_radius = NAN;
    if (host && valid_mass)
    {
        const json& envelope = CosmicShore::envelope_scenario(*host, *this, CosmicShore::default_inventory(*host));
        classification_evidence["primordial_envelope"] = envelope;
        envelope_selection = envelope.value("applicable", false) && envelope.value("selection_applied", false);
        if (envelope_selection)
        {
            solid = envelope.value("outcome", "") != "mini_neptune";
            compact_prior = solid;
            structure_radius = envelope.at(solid ? "core_radius_m" : "envelope_radius_m").get<double>();
        }
    }
    if (solid)
    {
        if (std::isfinite(surface_temperature) && surface_temperature > lava_T_cutoff) type = lavaworld;
        else
        {
            // A compact-interior decision remains rocky when cold. Surface ice is handled
            // by climate and terrain, rather than undoing the composition decision.
            const bool cold = std::isfinite(equilibrium) ? equilibrium < 170.0
                : std::isfinite(surface_temperature) && surface_temperature < 170.0;
            type = cold && !dense_solid && !compact_prior ? icy : rocky;
        }
    }
    else
    {
        const bool giant = (valid_mass && mass >= giant_mass_cutoff) || (measured_radius && radius_earth >= 6.0)
            || (envelope_selection && structure_radius >= 6 * earth_radius);
        type = gaseous_planet_type(giant, stellar_orbit, equilibrium);
    }
    classification_evidence["class_code"] = static_cast<int>(type);
    const bool replace_catalog_radius = radius_estimate_supplied && valid_mass && mass < giant_mass_cutoff;
    if (valid_mass && (!valid_radius || replace_catalog_radius || (radius_evidence == PlanetMeasurement::estimated
        && !radius_estimate_supplied && previous_type != type)))
    {
        estimate_radius();
        classification_evidence["radius_evidence"] = static_cast<int>(radius_evidence);
        if (std::isfinite(volumetric_mean_radius) && volumetric_mean_radius > 0)
        {
            classification_evidence["density_g_cm3"] = mass / sphere_volume(volumetric_mean_radius) * 1e-6;
            classification_evidence["density_estimated"] = true;
        }
    }
    if (classification_evidence.contains("catalog_radius") && !radius_estimate_supplied
        && radius_evidence == PlanetMeasurement::estimated)
        classification_evidence["radius_model"] = uses_rocky_map(type)
            ? "composition_conditional_compact_mass_radius" : "composition_conditional_envelope_mass_radius";
    if (envelope_selection && !measured_radius)
    {
        volumetric_mean_radius = structure_radius;
        radius_evidence = PlanetMeasurement::estimated;
        radius_estimate_supplied = false;
        classification_evidence["radius_evidence"] = static_cast<int>(radius_evidence);
        classification_evidence["density_estimated"] = true;
        classification_evidence["density_g_cm3"] = mass / sphere_volume(volumetric_mean_radius) * 1e-6;
        classification_evidence["radius_model"] = solid ? "compact_core_mass_radius" : "Lopez_Fortney_2014_envelope_scenario";
    }
    if (!ck || (envelope_selection && previous_type != type)) set_color_from_type(HZ);
}

AirlessTemperatureCycle::AirlessTemperatureCycle(double sun_z, double solar_frequency, double absorbed, double basal)
{
    const double frequency = std::abs(solar_frequency);
    // A longer solar day warms a deeper layer by diffusion.
    const double ground_capacity = 300 / std::sqrt(frequency);
    const double step = 2 * _pi / (hours * frequency);
    const double emission = STEFAN_BOLTZMANN * step / ground_capacity;
    const double sun_horizontal = std::sqrt(std::max(0.0, 1 - sun_z * sun_z));
    std::array<double, hours> cosine{};
    for (int sample = 0; sample < hours; ++sample)
        cosine[sample] = std::cos(2 * _pi * (sample - .5) / hours);
    for (int row = 0; row < latitudes; ++row)
    {
        const double latitude = -half_pi + _pi * row / (latitudes - 1);
        const double offset = std::sin(latitude) * sun_z;
        const double amplitude = std::cos(latitude) * sun_horizontal;
        const double average = daily_stellar_heating(std::sin(latitude), sun_z);
        double temperature = std::pow((basal + absorbed * average) / STEFAN_BOLTZMANN, .25);
        for (int cycle = 0; cycle < 4; ++cycle)
        {
            for (int sample = 0; sample < hours; ++sample)
            {
                const double sunlight = absorbed * std::max(0.0, offset + amplitude * cosine[sample]);
                const double input = temperature + (basal + sunlight) * step / ground_capacity;
                // Backward Euler remains stable through long nights and intense daylight.
                double next = std::min(input, std::pow(input / emission, .25));
                for (int iteration = 0; iteration < 8; ++iteration)
                {
                    const double slope = emission * next * next * next;
                    const double correction = (next + slope * next - input) / (1 + 4 * slope);
                    next -= correction;
                    if (std::abs(correction) < .001) break;
                }
                temperature = next;
                const int column = solar_frequency > 0 ? sample : (hours - sample) % hours;
                temperature_k[row][column] = temperature;
            }
        }
    }
}

double AirlessTemperatureCycle::temperature(double latitude, double hour) const
{
    const double row = std::clamp((latitude + half_pi) / _pi * (latitudes - 1), 0.0, double(latitudes - 1));
    const double column = (hour / (2 * _pi) + 1) * hours;
    const int south = static_cast<int>(row), north = std::min(south + 1, latitudes - 1);
    const int west = static_cast<int>(column) % hours, east = (west + 1) % hours;
    const double fraction = column - std::floor(column);
    const double lower = temperature_k[south][west] + fraction * (temperature_k[south][east] - temperature_k[south][west]);
    const double upper = temperature_k[north][west] + fraction * (temperature_k[north][east] - temperature_k[north][west]);
    return lower + (row - south) * (upper - lower);
}

double LocalClimate::regional_temperature(double x, double y, double z) const
{
    if (regional_k == 0 || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return 0;
    // Sample three scales on the sphere so the variation crosses the longitude seam smoothly.
    const double noise = fBm(3.2 * x + regional_origin[0], 3.2 * y + regional_origin[1],
        3.2 * z + regional_origin[2], 3, 2.07, .44);
    const double polar_taper = std::max(0.0, 1 - z * z * z * z);
    return regional_k * polar_taper * std::clamp(1.35 * (2 * noise - 1), -1.0, 1.0);
}

LocalClimate Planet::local_climate(double julian_date)
{
    LocalClimate climate;
    climate.vegetation_min_k = veg_min_temp;
    climate.vegetation_max_k = veg_max_temp;
    climate.mean_k = estimate_surface_temperature();
    if (!std::isfinite(climate.mean_k) || climate.mean_k < 2.7) climate.mean_k = 2.7;
    const double tidal = tidal_heat_flux();
    const double absorbed = STEFAN_BOLTZMANN * std::pow(equilibrium_temperature(), 4);
    climate.internal_flux_fraction = tidal > 0 ? tidal / (std::max(0.0, absorbed) + tidal) : 0;
    const double pressure = std::max(0.0, get_surface_pressure(julian_date)) / oneatm;
    climate.contrast_k = climate.mean_k * (0.04 + 0.25 / (1.0 + pressure));
    climate.redistribution = pressure / (pressure + 0.1);
    const double gravity = estimate_surface_gravity();
    climate.lapse_k_m = std::isfinite(gravity)
        ? 0.0065 * std::clamp(gravity, 0.0, 3.0) * pressure / (pressure + 0.01) : 0;
    if (gravity > 0)
    {
        if (const auto dense = dense_surface_air(pressure * oneatm, climate.mean_k, atm ? atm->comp : nullptr))
            climate.lapse_k_m += (dense->adiabatic_gradient * gravity * 9.81 - climate.lapse_k_m) * dense->weight;
    }
    const bool measured_bathymetry = bump_has_bathymetry && surf_map && surf_map->has_calibrated_bump();
    climate.sea_level_m = m_bump_scale > 0 && !measured_bathymetry ? m_bump_scale * (has_water - 0.5) : 0;
    climate.dry_belt_k = climate.mean_k * 0.04 * pressure / (pressure + 0.01);
    climate.regional_k = climate.mean_k * 0.012 / (1.0 + pressure / 10.0);
    const uint64_t regional_seed = uint64_t(texture_seed()) << 32;
    climate.regional_origin = {256 * life_draw(regional_seed + 1),
        256 * life_draw(regional_seed + 2), 256 * life_draw(regional_seed + 3)};
    climate.contrast_k *= 1 - climate.internal_flux_fraction;
    climate.dry_belt_k *= 1 - climate.internal_flux_fraction;
    climate.regional_k *= 1 - climate.internal_flux_fraction;
    climate.stellar_locked = orbit && orbit->center && orbit->center->typeclass() == class_star
        && is_tidal_locked();
    if (climate.stellar_locked)
    {
        const double transport = observations::redistribution(*this, climate.internal_flux_fraction);
        if (std::isfinite(transport)) climate.redistribution = transport;
        CelestialObject* source = get_light_center();
        const double angle = local_solar_time(0);
        if (source && angle >= 0)
        {
            const double longitude = _pi - angle;
            const double latitude = source->Decl_as_radians(location);
            climate.sun_x = -cos(latitude) * cos(longitude);
            climate.sun_y = -cos(latitude) * sin(longitude);
            climate.sun_z = sin(latitude);
        }
    }
    return climate;
}

double alienorum::Planet::est_local_temp(double lat, double lon)
{
    const LocalClimate climate = local_climate();
    if (!std::isfinite(lat) || !std::isfinite(lon)) return climate.mean_k;
    lat = std::clamp(lat, -half_pi, half_pi);
    const double cos_lat = cos(lat);
    const double elevation = surf_map ? surf_map->elevation_at_bilinear(lat, lon) : climate.sea_level_m;
    return climate.temperature(-cos_lat * cos(lon), -cos_lat * sin(lon), sin(lat), elevation);
}

bool Planet::has_supplied_mean_temperature() const
{
    return temperature_supplied || (temperature > 0 && (!std::isfinite(inferred_mean_temperature)
        || temperature != inferred_mean_temperature));
}

void Planet::prepare_surface_ice(LocalClimate& climate, const ThermalOrbit& orbit, double reference, double air_capacity)
{
    if (!(has_water > 0) || get_surface_pressure() < 611.657 || !uses_rocky_map(type) || type == lavaworld) return;
    const double absorbed = est_bolometric_flux() * 1361 * (1 - std::clamp(estimate_bond_albedo(), 0.0, .99)) / 4;
    if (!(absorbed > 0) || !std::isfinite(absorbed)) return;
    climate.ice_pending = true;
    IceColumn column;
    column.salinity = ocean_chemistry().at("salinity_g_kg").get<double>();
    column.pressure = get_surface_pressure();
    if (!has_water_supplied && surface_water_model.is_object())
    {
        const double depth = ocean_numeric(surface_water_model, "equivalent_depth_m");
        const double coverage = ocean_numeric(surface_water_model, "coverage_fraction");
        if (std::isfinite(depth) && depth > 0 && std::isfinite(coverage) && coverage > 0) column.depth = depth / coverage;
    }
    column.atmospheric_capacity = air_capacity;
    column.basal_flux = tidal_heat_flux();
    // A circulation scenario, not a measured current: allocate a small share of
    // existing redistributed heat to the ocean, scaled by available ocean area.
    // Ocean and atmospheric heat act at different ice boundaries (Aylmer et al.
    // 2020, https://doi.org/10.1175/JCLI-D-19-0761.1).
    column.ocean_heat_share = .15 * std::clamp(climate.water_fraction, 0.0, 1.0);
    const double feedback = 4 * (absorbed + column.basal_flux) / climate.mean_k;
    const std::vector<double> key =
    {
        column.depth, column.salinity, column.pressure, column.atmospheric_capacity,
        climate.mean_k, climate.contrast_k, climate.redistribution, climate.regional_k, absorbed, feedback,
        orbit.eccentricity, orbit.period, orbit.pole_u, orbit.pole_v, reference, double(climate.stellar_locked),
        column.ocean_heat_share, column.basal_flux, climate.internal_flux_fraction
    };
    if (ice_season_pending.valid() && ice_season_pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
    {
        ice_season_cache = ice_season_pending.get();
        ice_season_inputs = ice_pending_inputs;
        ice_season_pending = {};
    }
    const auto same_inputs = [&]()
    {
        if (ice_season_inputs.size() != key.size()) return false;
        for (size_t index = 0; index < key.size(); ++index)
        {
            // Interpolated orbital elements and precession vary each frame. Small
            // geometric changes can reuse a history while the current phase stays
            // exact; otherwise background preparation chases a moving key forever.
            double tolerance = 0;
            if (index == 10 || index == 14) tolerance = .000001;
            if (index == 11) tolerance = .00001 * std::abs(key[index]);
            if (index == 12 || index == 13) tolerance = .0001;
            // Orbital drift also propagates through tidal heat and its climate response.
            if (index == 4 || index == 5 || index == 7 || index == 9 || index == 17 || index == 18)
                tolerance = 1e-6 * std::max(1.0, std::abs(key[index]));
            if (std::abs(ice_season_inputs[index] - key[index]) > tolerance) return false;
        }
        return true;
    };
    if (ice_season_cache && same_inputs())
    {
        climate.ice_season = ice_season_cache;
        climate.ice_pending = false;
        climate.ice_mean_anomaly = orbit.mean_anomaly;
        if (atm && atm->pressure_model.is_null()) atm->pressure_model = json::object();
        if (atm && atm->pressure_model.is_object())
        {
            atm->pressure_model["surface_ice_climate"] =
            {
                {"model", "conductive_enthalpy_and_ice_albedo_v4"}, {"converged", ice_season_cache->converged},
                {"periodic_closure_relative", ice_season_cache->closure_relative},
                {"annual_open_water_fraction", ice_season_cache->annual_liquid_fraction},
                {"maximum_ice_thickness_m", ice_season_cache->maximum_thickness},
                {"representative_water_depth_m", column.depth}, {"mixed_layer_m", std::min(column.depth, column.mixed_layer)},
                {"ice_albedo", column.ice_albedo}, {"water_albedo", column.water_albedo},
                {"ice_albedo_transition_m", column.albedo_thickness}, {"temperature_sampling_tolerance_k", .1},
                {"transported_heat", "separate_nonreflective_flux"},
                {"ocean_heat_transport_share", column.ocean_heat_share},
                {"ocean_heat_transport_basis", "Scenario:0.15_times_ocean_area_fraction;reallocated_from_existing_transport;not_a_circulation_solution"},
                {"regional_temperature_amplitude_k", climate.regional_k},
                {"albedo_visibility", column.albedo_visibility}, {"basal_heat_flux_w_m2", column.basal_flux},
                {"limitations", "Representative_columns;prescribed_atmosphere;no_ice_transport_snow_or_melt_pond_drainage;albedo_and_cloud_mask_are_scenarios"}
            };
        }
    }
    else if (!ice_season_pending.valid())
    {
        ice_pending_inputs = key;
        const double mean = climate.mean_k, contrast = climate.contrast_k, transport = climate.redistribution;
        const double regional = climate.regional_k;
        const double internal = climate.internal_flux_fraction;
        const bool locked = climate.stellar_locked;
        ice_season_pending = IceSeasonQueue::instance().submit([column, orbit, mean, contrast, absorbed, feedback, transport, reference, locked, regional, internal]()
            -> std::shared_ptr<const IceSeason>
        {
            return std::make_shared<IceSeason>(column, orbit, mean, contrast, absorbed, feedback, transport, reference, true, locked, regional, internal);
        });
    }
}

LocalClimate Planet::current_local_climate(bool include_supplied, double sample_epoch)
{
    const bool sampling = std::isfinite(sample_epoch);
    if (!sampling && include_supplied && cloud_climate_snapshot) return *cloud_climate_snapshot;
    // Cloud workers and UI readouts can prepare the same body's cached climate.
    static std::mutex preparation_mutex;
    std::lock_guard<std::mutex> guard(preparation_mutex);
    const bool supplied = has_supplied_mean_temperature();
    const double now = sampling ? sample_epoch : std::isfinite(cloud_epoch) ? cloud_epoch : simnow;
    const double jd = J2000 + (now - J2000_TIME_T) / oneday;
    LocalClimate climate = local_climate(sampling ? jd : NAN);
    if (supplied && !include_supplied) return climate;
    CelestialObject* source = get_light_center();
    if (!source || source->typeclass() != class_star) return climate;
    CelestialObject* annual = this;
    for (int depth = 0; annual && annual->orbit && annual->orbit->center != source && depth < 64; ++depth)
    {
        annual = annual->orbit->center;
    }
    if (!annual || !annual->orbit || annual->orbit->center != source) return climate;
    double node, inclination, argument, axis, eccentricity, anomaly, period, node_rate, peri_rate, epoch;
    annual->orbit->interpolate_osculating_e(jd, node, inclination, argument, axis, eccentricity,
        anomaly, period, node_rate, peri_rate, epoch);
    if (!(axis > 0) || !std::isfinite(axis) || !std::isfinite(eccentricity)
        || eccentricity < 0 || eccentricity >= 1) return climate;
    if (!(period > 0)) period = 2 * _pi * std::sqrt(std::pow(axis, 3) / (G * (source->mass + annual->mass)));
    if (!std::isfinite(period) || period <= 0) return climate;
    const double elapsed = (jd - epoch) * oneday;
    node -= elapsed * node_rate;
    argument += elapsed * peri_rate;
    ThermalOrbit forcing;
    forcing.eccentricity = eccentricity;
    forcing.period = period;
    forcing.mean_anomaly = anomaly + elapsed * (2 * _pi / period + node_rate - peri_rate);
    const double sn = std::sin(node), cn = std::cos(node), sw = std::sin(argument), cw = std::cos(argument);
    const double si = std::sin(inclination), ci = std::cos(inclination);
    Point u(sn * cw + cn * sw * ci, -sw * si, -cn * cw + sn * sw * ci);
    Point v(-sn * sw + cn * cw * ci, -cw * si, cn * sw + sn * cw * ci);
    const auto equatorial = [&](Point vector)
    {
        vector = rotate3D(vector, center, annual->location.local_system_plane.v, -annual->location.local_system_plane.a);
        return rotate3D(vector, center, location.equatorial_plane.v, location.equatorial_plane.a);
    };
    u = equatorial(u);
    v = equatorial(v);
    forcing.pole_u = u.y;
    forcing.pole_v = v.y;
    const double current_e = forcing.eccentric_anomaly(forcing.mean_anomaly);
    Point sunlight = u * (std::cos(current_e) - eccentricity)
        + v * (std::sqrt(1 - eccentricity * eccentricity) * std::sin(current_e));
    sunlight.scale(1);
    const double declination = std::asin(std::clamp(sunlight.y, -1.0, 1.0));
    const double spin = sampling && sidereal_rotational_period
        ? 2 * _pi * (now - simnow) / sidereal_rotational_period : 0;
    const Point body_sun = rotate3D(sunlight, center, yaxis, timeofday() + spin);
    double longitude = find_angle(body_sun.z, -body_sun.x);
    double latitude = declination;
    const double actual_distance = location.distance_to(source->location);
    if (!sampling && !std::isfinite(cloud_epoch))
    {
        const double solar_time = local_solar_time(0);
        if (solar_time >= 0)
        {
            longitude = _pi - solar_time;
            latitude = source->Decl_as_radians(location);
        }
    }
    climate.sun_x = -std::cos(latitude) * std::cos(longitude);
    climate.sun_y = -std::cos(latitude) * std::sin(longitude);
    climate.sun_z = std::sin(latitude);

    double ocean = 0;
    if (has_water_supplied && has_water <= 0) ocean = 0;
    else if (surface_water_model.is_object() && surface_water_model.contains("coverage_fraction")
        && surface_water_model["coverage_fraction"].is_number()) ocean = surface_water_model["coverage_fraction"];
    else if (type == waterworld || type == hycean) ocean = 1;
    else if (has_water > 0 && surf_map && surf_map->has_bump_data() && m_bump_scale > 0)
    {
        for (int row = 0; row < 12; ++row)
        {
            const double latitude = std::asin(-1 + 2.0 * (row + 0.5) / 12);
            for (int col = 0; col < 24; ++col)
            {
                const double lon = -_pi + 2 * _pi * (col + 0.5) / 24;
                if (surf_map->elevation_at(latitude, lon) < climate.sea_level_m) ocean += 1.0 / 288;
            }
        }
    }
    else if (has_water > 0) ocean = std::clamp(double(has_water), 0.0, 1.0);
    ocean = std::clamp(ocean, 0.0, 1.0);
    const double gravity = G * mass / std::pow(volumetric_mean_radius, 2);
    if (!std::isfinite(gravity) || gravity <= 0) return climate;
    double cp_molar = 0, mixture_mass = 0;
    const auto gas = [&](double fraction, double molar_mass, double cp)
    {
        if (!std::isfinite(fraction) || fraction <= 0) return;
        cp_molar += fraction * cp;
        mixture_mass += fraction * molar_mass;
    };
    if (atm && atm->comp)
    {
        const auto& c = *atm->comp;
        gas(c.N2_portion, .028014, 29.1); gas(c.O2_portion, .031999, 29.4);
        gas(c.CO2_portion, .04401, 37.1); gas(c.H2O_portion, .018015, 33.6);
        gas(c.H2_portion, .002016, 28.8); gas(c.He_portion, .004003, 20.8);
        gas(c.CH4_portion, .016043, 35.7); gas(c.Ar_portion, .039948, 20.8);
        gas(c.NH3_portion, .017031, 35.1); gas(c.SO2_portion, .064066, 39.9);
    }
    const double pressure = std::max(0.0, get_surface_pressure(sampling ? jd : NAN));
    double cp = mixture_mass > 0 ? cp_molar / mixture_mass : 1005;
    if (const auto dense = dense_surface_air(pressure, climate.mean_k, atm ? atm->comp : nullptr))
        cp += (dense->heat_capacity - cp) * dense->weight;
    const double atmosphere_column = pressure / gravity;
    const double atmosphere_capacity = atmosphere_column * cp;
    // Sensible heat only: the separate enthalpy columns carry freezing/melting
    // energy explicitly. Do not add the former artificial latent-heat buffer here.
    const double liquid = std::clamp((climate.mean_k - 263.15) / 20, 0.0, 1.0);
    const double water_capacity = 2.09e8;
    const double absorbed = est_bolometric_flux() * 1361 * (1 - std::clamp(estimate_bond_albedo(), 0.0, 0.99));
    const double tidal = tidal_heat_flux();
    const double feedback = std::max(0.01, (absorbed + 4 * tidal) / climate.mean_k);
    const bool rocky_surface = uses_rocky_map(type);
    climate.airless_surface = rocky_surface && pressure <= 1 && std::isfinite(absorbed) && absorbed >= 0;
    if (climate.stellar_locked && atmosphere_capacity > 0
        && !std::isfinite(observations::redistribution(*this, climate.internal_flux_fraction)))
    {
        const double gas_constant = mixture_mass > 0 ? 8.31446 / mixture_mass : 287;
        const double wave_speed = std::sqrt(gas_constant * climate.mean_k);
        const double crossing_time = volumetric_mean_radius / wave_speed;
        // Estimate the column that can radiate from an infrared optical depth of order one.
        const double radiative_time = atmosphere_capacity / (feedback * std::max(1.0, get_atmospheric_tau()));
        climate.redistribution *= radiative_time / (radiative_time + crossing_time);
    }
    double spin_period = sidereal_rotational_period;
    if (spin_period == 0 && orbit && is_tidal_locked()) spin_period = orbit->period;
    const std::vector<double> cache_key =
    {
        now, climate.mean_k, climate.contrast_k, climate.redistribution, climate.lapse_k_m,
        climate.sea_level_m, climate.dry_belt_k, climate.regional_k, double(climate.stellar_locked),
        forcing.eccentricity, forcing.mean_anomaly, forcing.period, forcing.pole_u, forcing.pole_v,
        climate.sun_x, climate.sun_y, climate.sun_z, actual_distance, axis, atmosphere_capacity,
        water_capacity, ocean, feedback, spin_period, double(supplied), climate.internal_flux_fraction,
        double(climate.airless_surface), double(rocky_surface), atmosphere_column,
        climate.regional_origin[0], climate.regional_origin[1], climate.regional_origin[2]
    };
    const bool phase_pending = atm && atm->pressure_model.is_object()
        && atm->pressure_model.contains("phase_available_column_pa")
        && !atm->pressure_model.contains("seasonal_conditions");
    const double reference = supplied ? std::sqrt(1 - eccentricity * eccentricity) : 1;
    climate.water_fraction = ocean;
    if (!sampling) prepare_surface_ice(climate, forcing, reference, atmosphere_capacity);
    if (!sampling && conditions_cache && conditions_cache_key == cache_key && !phase_pending
        && conditions_cache->ice_season == climate.ice_season) return *conditions_cache;
    const double land_capacity = 2e6 + atmosphere_capacity + ocean * climate.redistribution * water_capacity * 0.3;
    const double ocean_capacity = atmosphere_capacity + water_capacity;
    const ThermalHistory land_history(forcing, land_capacity / feedback);
    const ThermalHistory ocean_history(forcing, ocean_capacity / feedback);
    const ThermalHistory global_history(forcing, ((1 - ocean) * land_capacity + ocean * ocean_capacity) / feedback);
    const auto total_flux = [&](double stellar)
    {
        return climate.internal_flux_fraction + (1 - climate.internal_flux_fraction) * stellar;
    };
    climate.current_mean_k = climate.mean_k * std::pow(total_flux(global_history.global_flux * reference), 0.25);
    climate.instantaneous_flux = reference / std::pow(1 - eccentricity * std::cos(current_e), 2);
    if (!sampling && std::isfinite(actual_distance) && actual_distance > 0)
    {
        climate.instantaneous_flux = reference * std::pow(axis / actual_distance, 2);
    }
    for (size_t row = 0; row < climate.land_seasonal_flux.size(); ++row)
    {
        const double latitude = -1 + 2.0 * row / (climate.land_seasonal_flux.size() - 1);
        double annual_heating = 0;
        for (int sample = 0; sample < 64; ++sample)
        {
            const double phase = 2 * _pi * (sample + 0.5) / 64;
            const double sin_declination = forcing.pole_u * std::cos(phase) + forcing.pole_v * std::sin(phase);
            annual_heating += daily_stellar_heating(latitude, std::clamp(sin_declination, -1.0, 1.0)) / 64;
        }
        const double share = 1 - 0.8 * climate.redistribution;
        climate.land_seasonal_flux[row] = land_history.local_flux(latitude, annual_heating, share) * reference;
        climate.water_seasonal_flux[row] = ocean_history.local_flux(latitude, annual_heating, share) * reference;
    }
    climate.solar_frequency = spin_period ? 2 * _pi * (1 / spin_period - 1 / period) : -2 * _pi / period;
    if (climate.airless_surface)
    {
        const double current_absorbed = absorbed * climate.instantaneous_flux / reference;
        const double basal = tidal + STEFAN_BOLTZMANN * std::pow(2.7, 4);
        climate.airless_stellar_flux = current_absorbed / STEFAN_BOLTZMANN;
        climate.airless_basal_flux = basal / STEFAN_BOLTZMANN;
        if (!climate.stellar_locked && std::abs(climate.solar_frequency) > 1e-12)
        {
            climate.airless_cycle = std::make_shared<AirlessTemperatureCycle>(climate.sun_z, climate.solar_frequency,
                current_absorbed, basal);
        }
    }
    // The diurnal surface exchanges heat with a shallow atmospheric boundary layer and 1 m of water.
    climate.land_diurnal_seconds = (2e5 + 0.05 * atmosphere_capacity) / feedback;
    climate.water_diurnal_seconds = (4.18e6 * liquid + 1.93e6 * (1 - liquid) + 0.05 * atmosphere_capacity) / feedback;
    if (rocky_surface && !climate.stellar_locked && !climate.airless_surface)
    {
        // The surface responds to local sunlight and loses heat to the air above it.
        // The atmospheric column sets transmission and a bounded turbulent exchange coefficient.
        const double column = atmosphere_column / (oneatm / 9.80665);
        const double transmission = 1 / (1 + .6 * column);
        const double surface_feedback = feedback + 16 * column / (column + .1);
        const double boundary_capacity = .002 * atmosphere_capacity;
        climate.diurnal_stellar_gain = transmission * feedback / surface_feedback;
        climate.land_diurnal_seconds = (8e4 + boundary_capacity) / surface_feedback;
        climate.water_diurnal_seconds = (4.18e6 * liquid + 1.93e6 * (1 - liquid) + boundary_capacity) / surface_feedback;
    }
    climate.current_conditions = true;
    if (climate.ice_season)
    {
        double water_mean = 0;
        for (size_t row = 0; row < IceSeason::rows; ++row)
        {
            const double z = -1 + 2.0 * row / (IceSeason::rows - 1);
            const double weight = row == 0 || row + 1 == IceSeason::rows ? .5 : 1;
            for (size_t lon = 0; lon < climate.ice_season->columns; ++lon)
            {
                const double longitude = 2 * IceSeason::pi * lon / climate.ice_season->columns;
                water_mean += weight * climate.ice_season->column.state(
                    climate.ice_season->energy_at(z, longitude, forcing.mean_anomaly),
                    climate.ice_season->forcing_at(z, longitude, forcing.mean_anomaly)).temperature
                    / ((IceSeason::rows - 1) * climate.ice_season->columns);
            }
        }
        const double land_mean = climate.mean_k * std::pow(total_flux(land_history.global_flux * reference), .25);
        climate.current_mean_k = (1 - ocean) * land_mean + ocean * water_mean;
    }
    if (!sampling && atm && atm->pressure_model.is_object() && atm->pressure_model.value("status", "") == "estimated")
    {
        atm->pressure_model["seasonal_conditions"] = CosmicShore::seasonal_volatiles(atm->pressure_model,
            forcing, climate.mean_k, ((1 - ocean) * land_capacity + ocean * ocean_capacity) / feedback,
            reference, climate.internal_flux_fraction);
    }
    if (!sampling)
    {
        conditions_cache = std::make_shared<LocalClimate>(climate);
        conditions_cache_key = cache_key;
    }
    return climate;
}

std::vector<LocalClimate> Planet::vegetation_seasons()
{
    CelestialObject* annual = this;
    CelestialObject* light = get_light_center();
    for (int depth = 0; annual && annual->orbit && annual->orbit->center != light && depth < 64; ++depth)
        annual = annual->orbit->center;
    if (!annual || !annual->orbit || !(annual->orbit->period > 0)) return {local_climate()};
    std::vector<LocalClimate> result;
    for (int month = 0; month < 12; ++month)
        result.push_back(current_local_climate(true, J2000_TIME_T + annual->orbit->period * (month + .5) / 12));
    return result;
}

json Planet::ocean_chemistry()
{
    const CelestialObject* light = get_light_center();
    const Star* host = light && light->typeclass() == class_star ? static_cast<const Star*>(light) : nullptr;
    double water_scale = 1;
    double condensed = ocean_numeric(surface_water_model, "surface_mass_fraction");
    if (!std::isfinite(condensed) && atm && atm->pressure_model.is_object() && atm->pressure_model.contains("water_partition"))
        condensed = ocean_numeric(atm->pressure_model["water_partition"], "surface_condensed_mass_fraction");
    if (std::isfinite(condensed) && condensed >= 0) water_scale = condensed / 2.3e-4;
    json result = estimate_ocean_chemistry(host ? host->stellar_abundances : json(), host ? host->metallicity : NAN,
        ocean_salinity_g_kg, water_scale);
    result["freezing_k"] = seawater_freezing_k(result.at("salinity_g_kg").get<double>(), get_surface_pressure());
    result["brine_model"] = "seawater_fit_to_120_g_kg_then_NaCl_eutectic_scenario";
    return result;
}

namespace
{
    struct ActiveSurfaceWorld
    {
        Planet* world;
        unsigned int index;
        double latitude, longitude;
    };
    std::vector<ActiveSurfaceWorld> active_surface_worlds;
}

void Planet::update_surface_phases()
{
    if (!dynamic_surface_ice) return;
    active_surface_worlds.erase(std::remove_if(active_surface_worlds.begin(), active_surface_worlds.end(), [](const auto& entry)
    {
        return !cels || entry.index >= static_cast<unsigned int>(ncelobjs) || cels[entry.index] != entry.world;
    }), active_surface_worlds.end());
    static size_t cursor = 0;
    const auto started = std::chrono::steady_clock::now();
    const size_t count = active_surface_worlds.size();
    for (size_t visit = 0; visit < count; ++visit)
    {
        const auto entry = active_surface_worlds[cursor++ % count];
        entry.world->update_surface_phase(entry.latitude, entry.longitude);
        if (std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(6)) break;
    }
}

void Planet::update_surface_phase(double latitude, double longitude)
{
    if (!dynamic_surface_ice || !surf_map || !surf_map->is_complete() || !uses_rocky_map(type) || type == lavaworld
        || !(has_water > 0) || get_surface_pressure() < 611.657 || generating_fic_texture
        || texture_loads_pending.load() != 0) return;
    const auto registered = std::find_if(active_surface_worlds.begin(), active_surface_worlds.end(), [&](const auto& entry)
    {
        return entry.world == this;
    });
    if (registered == active_surface_worlds.end()) active_surface_worlds.push_back({this, static_cast<unsigned int>(seqno), latitude, longitude});
    else { registered->latitude = latitude; registered->longitude = longitude; }
    auto phase = surf_map->phase_state();
    const auto now = std::chrono::steady_clock::now();
    const bool cached = phase && phase->generation == surf_map->gen && std::isfinite(phase->climate_epoch)
        && phase->clock_revision == surface_phase_clock.load()
        && simnow >= phase->climate_epoch && simnow - phase->climate_epoch < 1800
        && now - phase->prepared < std::chrono::milliseconds(250);
    const LocalClimate climate = cached ? phase->climate : current_local_climate(true);
    if (climate.ice_pending) return;
    const double salinity = cached ? phase->salinity : ocean_chemistry().at("salinity_g_kg").get<double>();
    const double bump = m_bump_scale > 0 ? m_bump_scale : estimate_bump_scale();
    surf_map->update_water_phase(climate, simnow, latitude, longitude, salinity, get_surface_pressure(),
        has_water, bump, type == waterworld || type == hycean);
    if (night_map) night_map->update_night_phase(surf_map);
    phase = surf_map->phase_state();
    // Playback keeps queued geographic work alive. Explicit date controls still
    // increment the clock revision and cancel incompatible snapshots.
    if (phase) phase->continuous_clock = true;
    if (phase && !cached)
    {
        phase->climate = climate; phase->climate_epoch = simnow; phase->prepared = now;
        phase->salinity = salinity; phase->pressure = get_surface_pressure();
    }
}

namespace
{
    struct SurfaceTemperatureSampler
    {
        LocalClimate climate;
        Map* map;
        double salinity = 0, pressure = 0;
        bool live_surface;

        SurfaceTemperatureSampler(Planet& planet, bool live)
            : climate(planet.current_local_climate(live)), map(planet.surf_map), live_surface(live)
        {
            if (map && map->is_complete())
            {
                salinity = planet.ocean_chemistry().at("salinity_g_kg").get<double>();
                pressure = planet.get_surface_pressure();
            }
            else map = nullptr;
        }

        double temperature(double latitude, double longitude) const
        {
            if (!std::isfinite(latitude) || !std::isfinite(longitude)) return climate.mean_k;
            latitude = std::clamp(latitude, -half_pi, half_pi);
            if (map) return map->surface_state_at(latitude, longitude, climate, salinity, pressure, live_surface).temperature;
            const double ring = std::cos(latitude);
            return climate.temperature(-ring * std::cos(longitude), -ring * std::sin(longitude),
                std::sin(latitude), climate.sea_level_m);
        }
    };
}

double Planet::surface_temperature_at(double latitude, double longitude)
{
    return SurfaceTemperatureSampler(*this, true).temperature(latitude, longitude);
}

double Planet::est_current_local_temp(double lat, double lon, bool live_surface)
{
    if (live_surface) return surface_temperature_at(lat, lon);
    return SurfaceTemperatureSampler(*this, false).temperature(lat, lon);
}

void Planet::sample_current_local_temperatures(float* samples, int width, int height)
{
    const SurfaceTemperatureSampler surface(*this, true);
    for (int row = 0; row < height; ++row)
    {
        const double lat = half_pi - (row + .5) * _pi / height;
        for (int column = 0; column < width; ++column)
        {
            const double lon = -_pi + (column + .5) * 2 * _pi / width;
            samples[row * width + column] = surface.temperature(lat, lon);
        }
    }
}

void Planet::set_explicit_mass(double value)
{
    mass = value;
    mass_evidence = std::isfinite(value) && value > 0 ? PlanetMeasurement::observed : PlanetMeasurement::unknown;
    msini = 0;
    mass_error_upper = mass_error_lower = NAN;
    sync_host_statistics();
}

void Planet::set_explicit_radius(double value)
{
    const double old_radius = volumetric_mean_radius;
    const double old_scale = m_bump_scale;
    const double old_offset = bump_offset;
    volumetric_mean_radius = value;
    radius_estimate_supplied = false;
    radius_evidence = std::isfinite(value) && value > 0 ? PlanetMeasurement::observed : PlanetMeasurement::unknown;
    radius_error_upper = radius_error_lower = NAN;
    if (old_radius > 0 && std::isfinite(old_radius) && value > 0 && std::isfinite(value) && old_radius != value)
    {
        const double ratio = value / old_radius;
        if (std::isfinite(bump_height)) bump_height *= ratio;
        bump_offset *= ratio;
        m_bump_scale = estimate_bump_scale();
        if (surf_map) surf_map->rescale_bump(old_scale, old_offset, m_bump_scale, bump_offset);
    }
}

void Planet::set_bump_height(double value)
{
    if (!std::isfinite(value) || value < 0) return;
    const double old_scale = m_bump_scale;
    bump_height = m_bump_scale = value;
    if (surf_map) surf_map->rescale_bump(old_scale, bump_offset, value, bump_offset);
}

void Planet::estimate_radius()
{
    radius_estimate_supplied = false;
    radius_evidence = PlanetMeasurement::estimated;
    radius_error_upper = radius_error_lower = NAN;
    // https://doi.org/10.1051/0004-6361/202348690
    if ((mass < rocky_mass_cutoff && !uses_gaseous_map(type))
        || uses_rocky_map(type))
        volumetric_mean_radius = 1.02 * earth_radius * pow(mass/earth_mass, 0.27);
    else if (mass < giant_mass_cutoff) volumetric_mean_radius = fmax(2.0, 0.56 * pow(mass/earth_mass, 0.67)) * earth_radius;
    else if (type == hot_jupiter)
    {
        double volume = mass / hot_jupiter_density;
        volumetric_mean_radius = pow(volume*3 / (_pi*4), 1.0/3);
    }
    else volumetric_mean_radius = 18.6 * earth_radius;
    // An infinite or NaN radius comes from an infinite or NaN mass, which is catalog data rather
    // than a mistake here -- so it has to be handled in release builds too, where the assert this
    // replaces did not exist. Anything downstream that divides by the radius (density, surface
    // gravity, the impostor's bounding box) would spread the poison rather than stop on it.
    if (!std::isfinite(volumetric_mean_radius))
    {
        std::cerr << "Warning: could not estimate a radius for " << name << " (mass "
            << mass << "); leaving it at Earth's." << std::endl;
        volumetric_mean_radius = earth_radius;
    }
}

double Planet::rotational_oblateness() const
{
    const double radius = volumetric_mean_radius;
    const double period = std::abs(sidereal_rotational_period);
    if (!(radius > 0) || !(mass > 0) || !(period > 0)
        || !std::isfinite(radius) || !std::isfinite(mass) || !std::isfinite(period)) return 0;
    const double spin = 2 * _pi / period;
    const double rotational_parameter = spin * spin * radius * radius * radius / (G * mass);
    if (!std::isfinite(rotational_parameter)) return 0;
    // The rocky reference is Earth's secular fluid response, about 0.94.
    // The giant value is a representative approximation for giant interiors.
    const double love_number = uses_gaseous_map(type) ? .5 : .94;
    const double quadrupole = J2 > 0 && std::isfinite(J2) ? J2 : love_number * rotational_parameter / 3;
    return std::clamp(.5 * rotational_parameter + 1.5 * quadrupole, 0.0, .3);
}

void Planet::estimate_rotation()
{
    const bool gaseous = uses_gaseous_map(type);
    const bool has_mass = std::isfinite(mass) && mass > 1;
    const double radius = volumetric_mean_radius;
    const bool has_radius = std::isfinite(radius) && radius > 0;
    double spin_mass = mass;
    if (!has_mass)
    {
        if ((mass != 0 && !std::isnan(mass)) || !has_radius || typeclass() != class_planet) return;
        // Use a representative bulk density for the spin calculation only.
        spin_mass = gaseous ? jupiter_mass * std::pow(radius / jupiter_radius, 3)
            : earth_mass * std::pow(radius / earth_radius, 3);
        if (!(spin_mass > 1) || !std::isfinite(spin_mass)) return;
    }
    const double coefficient = type == ice_giant ? 1.74e6 : gaseous ? 1.11e6
        : (type == waterworld || type == hycean) ? 2.06e6 : 2.38e6;
    double initial_period = coefficient / std::log10(spin_mass);
    assert(initial_period > 0);
    if (has_mass) sidereal_rotational_period = estimated_rotation_period = initial_period;

    if (!has_radius) return;
    const double breakup_spin = std::sqrt(G * spin_mass / radius / radius / radius);
    if (!(breakup_spin > 0) || !std::isfinite(breakup_spin)) return;
    const double full_turn = 2 * _pi;
    initial_period = std::max(initial_period, full_turn / breakup_spin);
    if (has_mass) sidereal_rotational_period = estimated_rotation_period = initial_period;

    if (!orbit || !orbit->center || orbit->center == this) return;
    const CelestialObject* parent = orbit->center;
    const double eccentricity = orbit->eccentricity;
    const double dissipation = tidal_dissipation(*this);
    if (!std::isfinite(parent->mass) || parent->mass <= 0 || !(dissipation > 0)
        || !std::isfinite(eccentricity) || eccentricity < 0 || eccentricity >= 1) return;

    const double total_gm = G * (parent->mass + (has_mass ? mass : 0));
    const bool has_period = std::isfinite(orbit->period) && orbit->period > 0;
    double axis = orbit->semimajor_axis;
    if (!(axis > 0) && has_period)
        axis = std::cbrt(total_gm * std::pow(orbit->period / full_turn, 2));
    if (!std::isfinite(axis) || axis * (1 - eccentricity) <= radius) return;
    const double motion = has_period ? full_turn / orbit->period : std::sqrt(total_gm / axis / axis / axis);
    if (!(motion > 0) || !std::isfinite(motion)) return;

    // Normalize the quadrupole torque by I = C M R^2. Masses and G both use grams.
    // Barnes (2017), circular constant-phase-lag magnitude at zero obliquity.
    const double parent_mass_per_axis_cubed = parent->mass / axis / axis / axis;
    const double size_moment_per_mass = radius * radius * radius / spin_mass;
    const double inertia_coefficient = gaseous ? .25 : .33;
    const double spin_acceleration = 1.5 * dissipation * G * parent_mass_per_axis_cubed * parent_mass_per_axis_cubed
        * size_moment_per_mass / inertia_coefficient;
    if (!(spin_acceleration > 0) || !std::isfinite(spin_acceleration)) return;

    const double age = spin_evolution_age_gyr(parent) * 1e9 * 365.25 * oneday;
    if (age == 0) return;
    const double initial = full_turn / initial_period;
    double spin;
    if (gaseous)
    {
        // Leconte et al. (2010), constant time lag, normalized at the orbital frequency.
        const auto tide = equilibrium_tide_spin(eccentricity);
        const double equilibrium = motion * tide.equilibrium_ratio;
        const double remaining = std::exp(-2 * (age * spin_acceleration / motion) * tide.damping_factor);
        if (has_mass) spin = std::fma(initial - equilibrium, remaining, equilibrium);
        else
        {
            // Use the equilibrium once the remaining offset is within 1% of its rate.
            if (!(std::abs(initial - equilibrium) * remaining <= .01 * equilibrium)) return;
            spin = equilibrium;
        }
    }
    else
    {
        // Mercury-like capture scenario. Solid-body resonances depend on the interior and spin history
        // (Noyelles et al. 2014), so this eccentricity criterion is an application assumption.
        const double resonance = eccentricity >= .2 && initial >= 1.5 * motion ? 1.5 : 1;
        const double target = resonance * motion;
        const double change = target - initial;
        const double correction = age * spin_acceleration;
        if (!has_mass && correction < std::abs(change)) return;
        spin = correction >= std::abs(change) ? target : initial + std::copysign(correction, change);
    }
    if (!(spin > 0) || !std::isfinite(spin) || (!has_mass && spin > breakup_spin)) return;
    sidereal_rotational_period = estimated_rotation_period = full_turn / std::min(spin, breakup_spin);
    assert(sidereal_rotational_period > 0);
}

// The IAU slope parameter G, which sets how steeply a body with a solid surface fades as it
// leaves opposition. Bright surfaces scatter light around inside the regolith and partly fill
// their own shadows back in, so they fade slowly (large G); dark ones hide their shadows
// completely and fall off fast (small G). Anchored on the Moon, whose albedo works out around
// 0.09 here and which has to lose 2.7 magnitudes between full and quarter -- the eleven-to-one
// ratio that is the whole point of this exercise.
double Planet::phase_slope_parameter()
{
    if (albedo <= 0 && volumetric_mean_radius > 0 && absolute_magnitude)
    {
        const auto& data = observations::data(*this);
        if (!(data.contains("EU") && data["EU"].contains("geometric_albedo") && data["EU"]["geometric_albedo"] == 0))
            estimate_albedo();
    }
    double a = (albedo > 0) ? fmin(1.0, albedo) : 0.1;      // Middling and dark, for want of anything better.
    return fmin(0.65, fmax(0.15, 0.35 + 0.3 * a));
}

// How much of what we see off this world is cloud rather than ground, 0 to 1. Air thick enough to
// matter starts around a millibar and owns the view by the time it reaches Earth's pressure; a
// giant is all weather and nothing else. Mars lands near a quarter, which is about right for a
// world whose dust does soften its phase curve without hiding the ground.
double Planet::cloud_deck_fraction()
{
    if (uses_gaseous_map(type)) return 1;

    double p_pa = get_surface_pressure();
    if (p_pa <= 100) return 0;
    return fmin(1.0, (log10(p_pa) - 2) / 3);
}

// The phase function: what fraction of its opposition brightness the body still shows at phase
// angle alpha, the Sun-body-viewer angle. Returns 1 at opposition and 0 at conjunction, so an
// absolute magnitude quoted the usual way -- V(1,0), the body at 1 AU from both its star and its
// viewer, fully face-on -- stays exactly what it was.
//
// The old linear ramp made brightness proportional to elongation, which is far too generous away
// from full: it said a half Moon was half a full Moon, when it is nearer a tenth. Two laws replace
// it, blended by how much air the world has:
//
//   * Bare ground gets the IAU H-G function (Bowell et al. 1989, Asteroids II, 524-556), the
//     standard two-term fit used for every numbered minor planet. Its first term is the
//     opposition surge itself -- a cusp with infinite slope at zero phase, the signature of
//     shadow-hiding, where every pit in the regolith conceals its own shadow behind the grain
//     that cast it just as the light comes back over the viewer's shoulder. That cusp is worth
//     about 0.4 magnitudes in the last five degrees, which is why the full Moon so outruns any
//     smooth extrapolation from the phases either side of it.
//
//   * Cloud gets the Lambert sphere instead, [sin a + (pi-a) cos a] / pi. Multiple scattering in
//     a deck of cloud fills the shadows in as fast as they form, so Venus and the giants have
//     essentially no surge, only the geometry of a diffusing ball.
double Planet::phase_brightness(double alpha)
{
    double a = fabs(fmod(alpha, _pi*2));
    if (a > _pi) a = _pi*2 - a;                             // Waxing and waning at equal width are equally bright.

    double lambert = (sin(a) + (_pi - a) * cos(a)) / _pi;

    double t = tan(a * 0.5);
    double g = phase_slope_parameter();
    double hg = (1-g) * exp(-3.33 * pow(t, 0.63)) + g * exp(-1.87 * pow(t, 1.22));

    double w = cloud_deck_fraction();
    double phi = (1-w) * hg + w * lambert;

    // A world may be given a sharper surge than its surface type would imply. The extra dies off
    // over a couple of degrees, so it is a brightening at opposition rather than a dimming
    // everywhere else: the value at zero phase is left alone and the rest of the curve drops.
    if (opposition_surge > 0)
    {
        const double surge_width = 0.035;                   // radians, about two degrees.
        phi *= pow(magnbase, -opposition_surge * (1.0 - surge_width / (surge_width + a)));
    }

    return isnan(phi) ? 0 : fmax(0.0, phi);
}

double Planet::viewer_reflectance_magnitude(CelestialLocation seen_from, double phase, double sourcemagn, double sourcedist)
{
    CelestialObject *light_center = get_light_center();
    if (!light_center)
    {
        amt_lit = 0;
        return INFINITY;
    }

    double r = seen_from.distance_to(location) * invAU;
    double rcen = sourcedist ? sourcedist : (location.distance_to(light_center->location) * invAU);
    double rsq = r*r*rcen*rcen;

    if (phase<0) phase = find_3D_angle(seen_from.local_position, light_center->location.local_position, location.local_position);
    double phabs = fabs(phase);
    double alpha = fmin(phabs, _pi*2-phabs);                // Phase angle proper: 0 at full, pi at new.
    amt_lit = (1 + cos(alpha)) * 0.5;                       // Geometry only -- the lit part of the disc, not its brightness.

    double reflectivity = pow(magnbase, -absolute_magnitude);
    double apparent = reflectivity * phase_brightness(alpha) / rsq;

    /*std::cout << name << ": " << (phase*fiftyseven) << ", " << amt_lit << ", " << reflectivity << ", " << rsq 
        << " = " << (-log(apparent) * invlogmagnbase) << std::endl;*/

    if (sourcemagn < -1000) sourcemagn = light_center->absolute_magnitude;
    return -log(apparent) * invlogmagnbase + sourcemagn - cels[0]->absolute_magnitude;
}

double Planet::estimate_bump_scale()
{
    if (std::isfinite(bump_height) && bump_height >= 0) return bump_height;
    const double P_HALF = 100.0;   // Pa
    double p_pa = fmax(get_surface_pressure(), 0.0);
    double relief = 1.0 / (1.0 + log1p(p_pa / P_HALF));

    return 0.001 * volumetric_mean_radius * relief / log(20);
}

SurfaceRelief alienorum::surface_relief(Planet& world, double latitude, double longitude)
{
    auto* map = world.surf_map;
    if (uses_gaseous_map(world.type)) return {};
    const bool ocean = world.type == waterworld || world.type == hycean || world.has_water >= 1;
    const bool mapped = map && (map->has_bump_data() || map->has_calibrated_bump());
    const double ground = mapped ? map->elevation_at_bilinear(latitude, longitude) : 0;
    if (!std::isfinite(ground)) return {};
    if (!ocean && !(world.has_water > 0)) return {ground, 0, false, mapped};
    if (!map) return {0, 0, ocean, false};
    static thread_local SurfaceBiomes field;
    field.set_world(static_cast<uint32_t>(world.seqno));
    SurfaceSampler surface(&world, map, field, world.get_equatorial_radius(), shore_displacement);
    surface.use_measured_shore(latitude, longitude);
    const double level = surface.basin_elevation();
    const bool water = ocean || (mapped && ground <= level)
        || (map->is_complete() && surface.basin_at(latitude, longitude));
    if (water) return {0, std::max(0.0, level - ground), true, mapped && ground <= level};
    return {mapped ? ground - level : 0, 0, false, mapped};
}

double Planet::exposed_elevation(double latitude, double longitude)
{
    return surface_relief(*this, latitude, longitude).elevation;
}

AtmosphericSample Planet::atmosphere_at_height(double metres)
{
    if (!atm) return {0, temperature};
    const double base = temperature > 0 ? temperature : estimate_surface_temperature();
    const double pressure = get_surface_pressure();
    if (!(pressure > 0)) return {0, base};
    const double radius = volumetric_mean_radius;
    const double gravity = radius > 0 ? G * mass / (radius * radius) : 0;
    if (!(base > 0 && gravity > 0) || !std::isfinite(metres)
        || !std::isfinite(gravity) || !std::isfinite(base) || metres == 0 || metres <= -radius
        || uses_gaseous_map(type)) return {pressure, base};

    auto* gas = atm ? atm->comp : nullptr;
    const double molar = gas ? gas->mean_molar_mass() : .0289644;
    if (!(molar > 0) || !std::isfinite(molar)) return {pressure, base};
    constexpr double R = 8.314462618;
    const double scale = R * base / (gravity * molar);
    if (!(scale > 0) || !std::isfinite(scale)) return {pressure, base};
    // Geopotential height integrates inverse-square gravity exactly.
    const double height = metres / (1 + metres / radius);
    double lapse = .0065 * std::min(3.0, gravity / 9.80665) * pressure / (pressure + .01 * oneatm);
    // A light atmosphere cannot sustain a terrestrial lapse above its dry adiabat.
    lapse = std::min(lapse, gravity * molar / (3.5 * R));
    if (const auto dense = dense_surface_air(pressure, base, gas))
        lapse += (dense->adiabatic_gradient * gravity - lapse) * dense->weight;

    std::array<double, 4> vapor{};
    if (gas)
    {
        const double total = atmospheric_portions(gas);
        if (total > 0) vapor = {gas->H2O_portion / total, gas->CO2_portion / total,
            gas->CH4_portion / total, gas->NH3_portion / total};
    }
    // The measured surface gradient describes a shallow boundary layer, not the whole column.
    const double gradient = std::isfinite(surface_air_gradient_k_m) ? surface_air_gradient_k_m : lapse;
    auto key = std::make_tuple(this, pressure, base, gravity, molar, lapse, gradient, vapor);
    static thread_local decltype(key) previous;
    struct Layer
    {
        double log_ratio;
        std::array<double, 4> remaining;
    };
    static thread_local std::vector<Layer> above, below;
    if (previous != key)
    {
        previous = key;
        above = below = {{0, vapor}};
    }
    // Extend the sampled column only as far as the observer has travelled.
    // Above the convective layer use an isothermal skin, as in the cloud model.
    const double floor_k = std::min(base, std::max(2.7, .75 * base));
    const auto kelvin = [&](double z)
    {
        const double boundary = std::clamp(z, 0.0, std::min(10.0, scale / 100));
        return std::max(floor_k, base - lapse * (z - boundary) - gradient * boundary);
    };
    const double step = std::copysign(scale / 64, height);
    const double index = std::min(height / step, 64.0 * 40);
    auto& layers = height < 0 ? below : above;
    while (layers.size() <= index + 1)
    {
        Layer next = layers.back();
        const double T = kelvin((layers.size() - .5) * step);
        const double P = pressure * std::exp(next.log_ratio - .5 * step / scale * base / T);
        double mass_left = molar, moles = 1;
        if (gas && height > 0)
        {
            const auto saturation = CloudClimate::saturation_pressures(T);
            constexpr double masses[] = {.018015, .044009, .016043, .017031};
            for (size_t i = 0; i < vapor.size(); ++i)
            {
                next.remaining[i] = std::min(next.remaining[i], saturation[i] / P);
                const double lost = vapor[i] - next.remaining[i];
                mass_left -= lost * masses[i];
                moles -= lost;
            }
        }
        const double M = moles > 1e-8 && mass_left > 0 ? mass_left / moles : molar;
        const auto dense = dense_surface_air(P, T, gas);
        next.log_ratio -= step * gravity * M / (R * T) * (dense ? dense->molecular_density_ratio : 1);
        layers.push_back(next);
    }
    const size_t i = static_cast<size_t>(index);
    // Continue the last logarithmic slope above the table.
    const double log_ratio = layers[i].log_ratio + (height / step - i) * (layers[i + 1].log_ratio - layers[i].log_ratio);
    const double local = pressure * std::exp(log_ratio);
    return {std::isfinite(local) ? local : std::numeric_limits<double>::max(), kelvin(height)};
}

AtmosphericSample Planet::observer_atmosphere(double eye_height)
{
    if (!atm) return {0, temperature};
    // Refraction and extinction query the same air for every star in a frame.
    const int frame = ImGui::GetCurrentContext() ? ImGui::GetFrameCount() : -1;
    auto key = std::make_tuple(this, frame, viewer_lat, viewer_lon, eye_height, surf_map,
        surf_map ? surf_map->gen : 0, temperature, get_surface_pressure(), mass, volumetric_mean_radius,
        has_water, bump_has_bathymetry, m_bump_scale, type, atm->comp,
        std::isfinite(surface_air_gradient_k_m) ? surface_air_gradient_k_m : 0.0);
    static thread_local decltype(key) previous[2];
    static thread_local AtmosphericSample samples[2];
    const int slot = eye_height > 0;
    if (frame < 0 || previous[slot] != key)
    {
        samples[slot] = atmosphere_at_height(exposed_elevation(viewer_lat, viewer_lon) + std::max(0.0, eye_height));
        previous[slot] = key;
    }
    return samples[slot];
}

// Pressure scale height, meters -- the altitude over which the air thins by a factor of e,
// H = RT/(Mg) from the barometric formula. This is the natural thickness of the bright band of
// atmosphere seen on a planet's limb from space.
//
// Returns 0 for an airless body, which reads as "no glow at all" downstream.
double Planet::estimate_scale_height()
{
    bool at_cloud_deck = cloud_deck_fraction() >= 1.0;
    double p_ref = at_cloud_deck ? oneatm : get_surface_pressure();
    if (p_ref <= 0) return 0;

    double T = at_cloud_deck ? temperature_at_pressure(p_ref) : estimate_surface_temperature();
    double g = estimate_surface_gravity();     // Earth Gs (Earth = 1.0); H = RT/(Mg) requires m/s2.
    if (T <= 0 || g <= 0) return 0;
    g *= 9.80665;

    // Falls back to Earth air when the body has a pressure but no composition listed at all,
    // which is the common case for a world sketched in without that much detail.
    double M = (atm && atm->comp) ? atm->comp->mean_molar_mass() : 0.0289644;
    if (M <= 0) return 0;

    double H = 8.314462618 * T / (M * g);

    const double max_scale_height_fraction_of_radius = 0.05;
    if (volumetric_mean_radius > 0)
        H = std::min(H, volumetric_mean_radius * max_scale_height_fraction_of_radius);

    return H;
}

void alienorum::Planet::incline_exo_orbit(double sys_solincl, double sys_solnode)
{
    // Subtract the solar inclination of the local system plane from the planetary inclination.
    if (!orbit) return;
    orbit->inclination = orbit->inclination ? (orbit->inclination - sys_solincl) : 0;            // If unknown, assume system plane.

    // The planetary node will be 90 degrees west of the Sun.
    orbit->ascending_node = sys_solnode - half_pi;

    // If the resulting local inclination is negative, reverse its sign and move the node 180 degrees.
    if (orbit->inclination < 0)
    {
        orbit->inclination = -orbit->inclination;
        orbit->ascending_node += _pi;
    }
}

void Planet::set_geometric_albedo(double value)
{
    albedo = value;
    const double radius_earth = volumetric_mean_radius / earth_radius;
    const double magnitude = earth_absmag - log(radius_earth * radius_earth * albedo / earth_albedo) / log(magnbase);
    if (!std::isnan(magnitude)) absolute_magnitude = magnitude;
}

void Planet::estimate_albedo()
{
    double rearths = volumetric_mean_radius / earth_radius;
    double disc_area = rearths * rearths;
    double brightness = pow(magnbase, earth_absmag-absolute_magnitude);
    double a = fmin(1, brightness / disc_area * earth_albedo);
    if (!isnan(a)) albedo = a;
}

void Planet::estimate_albedo_and_absmagn()
{
    double p_rad_e = fmax(0.01, volumetric_mean_radius / earth_radius);
    double est_albedo = 0.3;
    if (type == gas_giant       ) est_albedo = jovian_geometric_albedo;
    else if (type == hot_jupiter) est_albedo = 0.01;
    else if (type == clearskies ) est_albedo = 0.1;
    else if (type == ice_giant  ) est_albedo = 0.3;
    else if (type == waterworld || type == hycean ) est_albedo = 0.4;
    else if (type == icy        ) est_albedo = 0.8;
    else if (type == rocky
        || type == lavaworld    ) est_albedo = (mass > 0.5 * earth_mass) ? 0.5 : 0.1;
    absolute_magnitude = fmax(-10, earth_absmag - log(p_rad_e*p_rad_e*est_albedo/earth_albedo) / log(magnbase));
    albedo = est_albedo;
}

void Planet::update_location(double tmnow)
{
    if (orbit) update_orbit_location(tmnow);
    refresh_host_statistics_if_changed();
}

namespace
{
    std::unordered_map<int, Planet*>& dirty_planet_statistics()
    {
        static std::unordered_map<int, Planet*> pending;
        return pending;
    }
    std::unordered_map<int, Star*>& dirty_host_statistics()
    {
        static std::unordered_map<int, Star*> pending;
        return pending;
    }
}

void Planet::mark_host_statistics_dirty(CelestialObject* object)
{
    if (!object || !cels || object->seqno < 0 || object->seqno >= ncelobjs
        || cels[object->seqno] != object) return;
    alienorum::CatalogLock lock(catalog_mutex);
    if (object->typeclass() == class_planet)
        dirty_planet_statistics()[object->seqno] = static_cast<Planet*>(object);
    CelestialObject* light = object->typeclass() == class_star ? object : object->get_light_center();
    if (!light || light->typeclass() != class_star) return;
    if (light->seqno >= 0 && light->seqno < ncelobjs && cels[light->seqno] == light)
        dirty_host_statistics()[light->seqno] = static_cast<Star*>(light);
}

void Planet::reconcile_host_statistics()
{
    alienorum::CatalogLock lock(catalog_mutex);
    auto hosts = std::move(dirty_host_statistics());
    dirty_host_statistics().clear();
    for (const auto& entry : hosts)
    {
        if (!cels || entry.first < 0 || entry.first >= ncelobjs || cels[entry.first] != entry.second
            || cels[entry.first]->typeclass() != class_star) continue;
        for (int index : entry.second->pl_indices)
        {
            if (index >= 0 && index < ncelobjs && cels[index] && cels[index]->typeclass() == class_planet)
                dirty_planet_statistics()[index] = static_cast<Planet*>(cels[index]);
        }
    }
    auto pending = std::move(dirty_planet_statistics());
    dirty_planet_statistics().clear();
    for (const auto& entry : pending)
    {
        if (cels && entry.first >= 0 && entry.first < ncelobjs && cels[entry.first] == entry.second
            && cels[entry.first]->typeclass() == class_planet)
            entry.second->sync_host_statistics();
    }
}

bool Planet::counts_for_host_statistics() const
{
    // An absent mass is not evidence that an identified planet falls below the cutoff.
    return typeclass() == class_planet && !asteroid_no
        && (!std::isfinite(mass) || mass <= 0 || mass >= planet_count_mass_cutoff);
}

void Planet::refresh_host_statistics_if_changed()
{
    if (typeclass() != class_planet || !cels || seqno < 0 || seqno >= ncelobjs || cels[seqno] != this) return;
    if (deleted || !counts_for_host_statistics())
    {
        if (statistics_host) sync_host_statistics();
        return;
    }
    if (statistics_host && statistics_host_index >= 0 && statistics_host_index < ncelobjs
        && cels[statistics_host_index] == statistics_host && !statistics_host->deleted
        && orbit && orbit->center == statistics_host
        && cached_hz_host == statistics_host && cached_in_cons_hz == orbit->semimajor_axis
        && cached_hz_stellar_sma == orbit->semimajor_axis && cached_hz_mass == mass
        && cached_hz_eccentricity == orbit->eccentricity
        && cached_hz_temperature == statistics_host->temperature
        && cached_hz_magnitude == statistics_host->absolute_magnitude
        && statistics_hz == cache_in_cons_hz && !statistics_host->pl_indices.empty()
        && statistics_host->has_planets == static_cast<int>(statistics_host->pl_indices.size())) return;
    sync_host_statistics();
}

void Planet::sync_host_statistics()
{
    if (typeclass() != class_planet || !cels || seqno < 0 || seqno >= ncelobjs || cels[seqno] != this) return;
    alienorum::CatalogLock lock(catalog_mutex);
    CelestialObject* light = !deleted && counts_for_host_statistics() ? get_light_center() : nullptr;
    Star* host = light && !light->deleted && light->typeclass() == class_star ? static_cast<Star*>(light) : nullptr;
    if (statistics_host != host) invalidate_frame_objects();
    if (statistics_host != host && statistics_host_index >= 0 && statistics_host_index < ncelobjs
        && cels[statistics_host_index] == statistics_host)
    {
        auto& indices = statistics_host->pl_indices;
        indices.erase(std::remove(indices.begin(), indices.end(), seqno), indices.end());
        statistics_host->refresh_planet_statistics();
    }
    const bool hz = host && is_in_con_HZ();
    const bool changed = statistics_host != host || statistics_hz != hz;
    statistics_host = host;
    statistics_host_index = host ? host->seqno : -1;
    statistics_hz = hz;
    if (!host) return;
    const bool missing = std::find(host->pl_indices.begin(), host->pl_indices.end(), seqno) == host->pl_indices.end();
    if (missing) host->pl_indices.push_back(seqno);
    if (missing || changed || host->has_planets != static_cast<int>(host->pl_indices.size())) host->refresh_planet_statistics();
}

void Planet::rebuild_host_statistics()
{
    alienorum::CatalogLock lock(catalog_mutex);
    dirty_planet_statistics().clear();
    invalidate_frame_objects();
    dirty_host_statistics().clear();
    if (!cels) return;
    int count = 0;
    while (count < MAX_CELOBJS && cels[count]) ++count;
    ncelobjs = count;
    for (int i = 0; i < ncelobjs; ++i)
    {
        if (!cels[i] || cels[i]->typeclass() != class_star) continue;
        Star* host = static_cast<Star*>(cels[i]);
        host->pl_indices.clear();
        host->has_planets = host->has_hz_planets = host->has_uncertain_planets = host->has_uncertain_hz_planets = 0;
    }
    for (int i = 0; i < ncelobjs; ++i)
    {
        if (cels[i] && cels[i]->typeclass() == class_planet) static_cast<Planet*>(cels[i])->sync_host_statistics();
    }
}

double Planet::est_bolometric_flux(double t_eff)
{
    // get_light_center() answers with whatever the orbital hierarchy leads to, which is not
    // always a star -- a moon of a rogue planet, an object whose center was never resolved. The
    // assert this replaces vanished under NDEBUG and left the Star members below being read off
    // an object of another class.
    CelestialObject *lc = get_light_center();
    if (!lc || lc->typeclass() != class_star) return 0;
    Star *s = (Star*)lc;
    if (!t_eff) t_eff = s->estimate_temperature();

    // Mira visual absorption redistributes radiation into the infrared; it does not
    // remove the same fraction of the energy heating an orbiting planet.
    s->m_bol = s->bolometric_luminosity(t_eff);

    // Compute planetary illumination
    CelestialObject *myplanet = this;
    while (myplanet->orbit && myplanet->orbit->center != s) myplanet = myplanet->orbit->center;
    double sma_au = myplanet->orbit->semimajor_axis / AU;
    return s->m_bol / (sma_au * sma_au);            // inverse square of distance
}

double Planet::estimate_bond_albedo()
{
    if (std::isfinite(bond_albedo)) return bond_albedo;
    #if 1
    struct Entry
    {
        uint64_t color = 0, geometric = 0, revision = 0;
        double result = 0;
    };
    struct Cache
    {
        std::vector<LocalPatchPoint> source;
        LocalPatchPredictor prototype;
        std::array<Entry, 256> entries{};
        uint64_t revision = 0;
        bool source_valid = false;
    };
    static thread_local Cache cache;
    bool source_matches = cache.source_valid && cache.source.size() == dataset_bond_albedines.size();
    for (size_t index = 0; source_matches && index < cache.source.size(); ++index)
    {
        const auto& a = cache.source[index];
        const auto& b = dataset_bond_albedines[index];
        source_matches = a.a == b.a && a.b == b.b && a.c == b.c;
    }
    if (!source_matches)
    {
        cache.source_valid = false;
        cache.source = dataset_bond_albedines;
        cache.prototype.load_data(dataset_bond_albedines);
        if (!++cache.revision)
        {
            for (auto& entry : cache.entries) entry.revision = 0;
            cache.revision = 1;
        }
        cache.source_valid = true;
    }
    Entry* entry = nullptr;
    uint64_t color = 0, geometric = 0;
    static_assert(sizeof(double) == sizeof(uint64_t), "Bond cache requires 64-bit doubles.");
    if (std::isfinite(BV_color) && std::isfinite(albedo))
    {
        std::memcpy(&color, &BV_color, sizeof(color));
        std::memcpy(&geometric, &albedo, sizeof(geometric));
        uint64_t hash = color ^ (geometric + 0x9e3779b97f4a7c15ULL + (color << 6) + (color >> 2));
        hash = (hash ^ (hash >> 30))*0xbf58476d1ce4e5b9ULL;
        hash = (hash ^ (hash >> 27))*0x94d049bb133111ebULL;
        hash ^= hash >> 31;
        entry = &cache.entries[hash%cache.entries.size()];
        if (entry->revision == cache.revision && entry->color == color && entry->geometric == geometric)
            return entry->result;
    }
    // Copy the unsorted prototype so every miss retains the original interpolation order.
    LocalPatchPredictor model = cache.prototype;
    const double result = fmax(0, fmin(1, model.predict(BV_color, albedo)));
    if (entry) *entry = {color, geometric, cache.revision, result};
    return result;
    #else
    if (albedo > 0.65) return 1.0 - (1.0 - albedo) * 0.77;              // Venus
    return albedo / 1.46;                                               // typical value
    #endif
}

double Planet::equilibrium_temperature()
{
    // DO NOT return temperature here, or the surface temp will go infinite in horizon view!
    double Bond = estimate_bond_albedo();
    double absorbed_flux = (est_bolometric_flux() * (1.0 - Bond)) / 4.0;
    double t_eq = std::pow(absorbed_flux / STEFAN_BOLTZMANN_NORM, 0.25);

    return t_eq;
}

double Planet::tidal_heat_flux() const
{
    if (!orbit || !orbit->center || orbit->center == this) return 0;
    const auto* parent = orbit->center;
    if (!(parent->mass > 0) || !std::isfinite(parent->mass)) return 0;
    double axis = orbit->semimajor_axis;
    const double total_mass = parent->mass + (std::isfinite(mass) && mass > 0 ? mass : 0);
    if (!(axis > 0) && std::isfinite(orbit->period) && orbit->period > 0)
        axis = std::cbrt(G * total_mass * std::pow(orbit->period / (2 * _pi), 2));
    if (!(axis > 0) || !std::isfinite(axis)) return 0;
    const double motion = std::isfinite(orbit->period) && orbit->period > 0
        ? 2 * _pi / orbit->period : std::sqrt(G * total_mass / axis / axis / axis);
    const double spin = std::isfinite(sidereal_rotational_period) && sidereal_rotational_period != 0
        ? 2 * _pi / sidereal_rotational_period : 0;
    // Interior scenarios, not measurements. An explicit zero disables heating.
    const double dissipation = tidal_dissipation(*this);
    return tidal_surface_heat_flux(parent->mass * .001, volumetric_mean_radius, axis,
        orbit->eccentricity, motion, spin, dissipation);
}

double Planet::effective_radiating_temperature()
{
    const double stellar = equilibrium_temperature();
    return std::pow(std::pow(stellar, 4) + tidal_heat_flux() / STEFAN_BOLTZMANN, .25);
}

double Planet::estimate_surface_temperature()
{
    if (rendering_saved_parameters)
        return temperature ? temperature : temperature_at_pressure(get_surface_pressure());
    const double tidal_flux = tidal_heat_flux();
    if (!has_supplied_mean_temperature() && tidal_flux != cached_tidal_flux) temperature = 0;
    cached_tidal_flux = tidal_flux;
    if (temperature)
    {
        temperature_supplied = has_supplied_mean_temperature();
        // Catalog and editor temperatures still constrain which gases can remain aloft.
        if (atm && atm->comp && !uses_gaseous_map(type))
            temperature = condense_atmosphere(NAN, temperature);
        if (!temperature_supplied) inferred_mean_temperature = temperature;
        return temperature;
    }
    if (uses_gaseous_map(type)) return inferred_mean_temperature = temperature = effective_radiating_temperature();
    const double surface_k = temperature_at_pressure(get_surface_pressure());
    return inferred_mean_temperature = temperature = condense_atmosphere(equilibrium_temperature(), surface_k);
}

double Planet::condense_atmosphere(double equilibrium_k, double surface_k)
{
    return surface_k;

    // Leave the rest of this. If we ever revisit this feature later, we're going to want the original code.
    #if 0
    if (!atm || !atm->comp || uses_gaseous_map(type) || !(atm->surface_pressure > 0)
        || !std::isfinite(atm->surface_pressure) || !std::isfinite(surface_k) || surface_k <= 0)
        return surface_k;

    // Clausius-Clapeyron screening with rounded phase constants in K and J/mol.
    // Below the triple point, include fusion in the sublimation enthalpy.
    // Phase data: https://webbook.nist.gov/chemistry/ (Phase change data).
    struct Phase
    {
        double AtmosphereComposition::*portion;
        double reference_k, reference_pa, triple_k, critical_k, vapor_j, fusion_j;
    };
    static const Phase phases[] =
    {
        {&AtmosphereComposition::H2_portion, 20.37, oneatm, 13.8, 33.15, 904, 117},
        {&AtmosphereComposition::He_portion, 4.22, oneatm, 0, 5.20, 83, 0},
        {&AtmosphereComposition::N2_portion, 77.36, oneatm, 63.15, 126.19, 5560, 720},
        {&AtmosphereComposition::O2_portion, 90.19, oneatm, 54.36, 154.58, 6820, 444},
        {&AtmosphereComposition::O3_portion, 161.3, oneatm, 80.7, 261, 15200, 2100},
        {&AtmosphereComposition::CO2_portion, 216.59, 518500, 216.59, 304.13, 16000, 9000},
        {&AtmosphereComposition::CH4_portion, 111.66, oneatm, 90.69, 190.56, 8200, 940},
        {&AtmosphereComposition::SO2_portion, 263.05, oneatm, 197.7, 430.64, 24900, 7400},
        {&AtmosphereComposition::H2O_portion, 273.16, 611.657, 273.16, 647.10, 45050, 6010},
        {&AtmosphereComposition::H2S_portion, 212.85, oneatm, 187.6, 373.1, 18700, 2400},
        {&AtmosphereComposition::HCN_portion, 298.85, oneatm, 259.9, 456.7, 25200, 8400},
        {&AtmosphereComposition::NH3_portion, 239.82, oneatm, 195.4, 405.4, 23350, 5650},
        {&AtmosphereComposition::C2H6_portion, 184.55, oneatm, 90.35, 305.32, 14700, 2720},
        {&AtmosphereComposition::N2O_portion, 184.67, oneatm, 182.3, 309.52, 16500, 6540},
        {&AtmosphereComposition::CO_portion, 81.64, oneatm, 68.15, 132.86, 6040, 840},
        {&AtmosphereComposition::Ar_portion, 87.30, oneatm, 83.81, 150.69, 6430, 1180}
    };
    AtmosphereComposition& composition = *atm->comp;
    composition.enforce_integrity();
    double partial[16], total_fraction = 0;
    for (int i = 0; i < 16; ++i)
    {
        const double fraction = composition.*(phases[i].portion);
        total_fraction += fraction;
        partial[i] = atm->surface_pressure * fraction;
    }
    if (!(total_fraction > 0))
    {
        atm->surface_pressure = atm->tau = 0;
        return std::isfinite(equilibrium_k) ? equilibrium_k : surface_k;
    }
    // Fractions describe relative abundances, as in mean_molar_mass(). Missing catalog
    // constituents must not become an anonymous gas that survives every cold limit.
    for (double& value : partial) value /= total_fraction;
    for (int iteration = 0; iteration < 256; ++iteration)
    {
        const double previous_pressure = atm->surface_pressure;
        double pressure = 0;
        bool changed = false;
        for (int i = 0; i < 16; ++i)
        {
            const Phase& phase = phases[i];
            if (surface_k < phase.critical_k && partial[i] > 0)
            {
                double exponent = phase.vapor_j / 8.314462618
                    * (1.0 / phase.reference_k - 1.0 / surface_k);
                if (surface_k < phase.triple_k)
                    exponent += phase.fusion_j / 8.314462618
                        * (1.0 / phase.triple_k - 1.0 / surface_k);
                const double saturation = phase.reference_pa * std::exp(std::min(700.0, exponent));
                const double previous = partial[i];
                partial[i] = std::min(partial[i], saturation);
                if (partial[i] < 1e-8) partial[i] = 0;
                changed = changed || partial[i] != previous;
            }
            pressure += partial[i];
        }
        if (!changed) return surface_k;
        if (!std::isfinite(equilibrium_k))
        {
            // Preserve a supplied surface temperature unless condensation changes its
            // greenhouse contribution; do not replace observed warm temperatures.
            atm->calculate_tau(previous_pressure);
            equilibrium_k = surface_k / std::pow(1.0 + 1.8 * atm->tau, 0.25);
        }
        if (pressure < 1e-6) pressure = 0;
        atm->surface_pressure = pressure;
        for (int i = 0; i < 16; ++i)
            composition.*(phases[i].portion) = pressure > 0 ? partial[i] / pressure : 0;
        atm->calculate_tau(pressure);
        const double next_k = equilibrium_k * std::pow(1.0 + 1.8 * atm->tau, 0.25);
        const bool converged = std::abs(previous_pressure - pressure) <= 1e-9 * std::max(1.0, previous_pressure)
            && std::abs(next_k - surface_k) < 1e-7;
        surface_k = next_k;
        if (converged || pressure == 0) break;
    }
    return surface_k;
    #endif
}

double Planet::temperature_at_pressure(double pressure_pa)
{
    get_atmospheric_tau();
    AtmosphericInventory inventory;
    const bool modeled = atm && atm->pressure_model.is_object()
        && atm->pressure_model.value("status", "") == "estimated";
    const bool frost = modeled && atm->pressure_model.contains("cold_volatiles")
        && atm->pressure_model["cold_volatiles"].value("nitrogen_frost", false);
    if (modeled && atm->pressure_model.contains("inventory")) inventory.from_json(atm->pressure_model["inventory"]);
    return CosmicShore::radiative_temperature(*this, pressure_pa, atm ? atm->comp : nullptr,
        frost, modeled ? &inventory : nullptr);
}

// Cache the altitude-independent terms for the current epoch, pressure, and temperature.
const alienorum::Planet::RefractionConstants& alienorum::Planet::refraction_constants()
{
    const bool local = view_mode == vm_horizon && whereami >= 0 && cels && cels[whereami] == this;
    const auto air = local ? observer_atmosphere(viewer_eye_height) : AtmosphericSample{get_surface_pressure(), temperature};
    const double pressure_now = air.pressure_pa;
    if (refr_cache.valid && refr_cache.key_jd == JDnow && refr_cache.key_pressure == pressure_now
        && refr_cache.temperature_k == air.temperature_k)
        return refr_cache;

    const double temperature_k = local ? air.temperature_k : estimate_surface_temperature();
    double P_hpa = pressure_now * 0.01;                 // Pascals to hPa (millibars)
    double T_c = temperature_k - 273.15;

    // 1. Calculate pressure modifier first
    double pressure_ratio = P_hpa / 1013.25;
    if (pressure_ratio > 5.0)
    {
        pressure_ratio = 5.0 + std::log10(pressure_ratio - 4.0);
    }

    double tempfactor = 283.0 / (273.0 + T_c);

    // 2. Smooth clamp near the horizon, widened for dense atmospheres.
    //
    // R_arcmin above is linear in pressure_ratio, so on a dense-atmosphere world the whole
    // refraction curve scales up -- and with a fixed-width smoothing curve, its slope scales up
    // by that same factor right where objects cross the horizon. Measured: at Earth pressure,
    // the worst-case d(apparent altitude)/d(true altitude) near the horizon is a reasonable
    // 0.88; at 50x Earth pressure with a fixed k it collapsed to 0.18 -- objects visually
    // "stuck" near the horizon over several degrees of true altitude change. An earlier attempt
    // at this fix (moving min_calc_alt instead, see git history) doesn't actually help: the
    // softplus curve's own peak slope at its center is a fixed 0.5 regardless of where
    // min_calc_alt sits, so shifting it leaves the real problem untouched.
    //
    // Widening k in proportion to pressure_ratio spreads that same total rise in refraction over
    // a proportionally wider altitude range instead, keeping the slope roughly pressure-
    // independent: verified numerically flat around 0.81-0.83 from 1x to 500x Earth pressure.
    // Exponent 1.3 was chosen empirically for that flatness -- lower exponents undercorrect at
    // extreme pressures, higher ones overcorrect at moderate ones.
    double min_calc_alt = -1.0;
    double k = 0.5 * std::pow(fmax(1.0, pressure_ratio), 1.3);

    // Ground refraction is a local effective-curvature model. Do not force
    // distant sky objects onto a pressure-derived artificial rim.
    const double extra_at_horizon_deg = 0, k_extra = 0, shape90 = 0;

    refr_cache.pressure_ratio = pressure_ratio;
    refr_cache.tempfactor = tempfactor;
    refr_cache.min_calc_alt = min_calc_alt;
    refr_cache.k = k;
    refr_cache.extra_at_horizon_deg = extra_at_horizon_deg;
    refr_cache.k_extra = k_extra;
    refr_cache.shape90 = shape90;
    refr_cache.ceiling_deg = 5.0;
    refr_cache.temperature_k = temperature_k;
    refr_cache.key_jd = JDnow;
    refr_cache.key_pressure = pressure_now;
    refr_cache.valid = true;
    return refr_cache;
}

// Convert true altitude to observed. Everything here bar the curve evaluation itself is the same
// for every object in the sky, and lives in refraction_constants() above.
double alienorum::Planet::atmospheric_refraction(double alt_rad)
{
    const RefractionConstants &c = refraction_constants();

    double h_true_deg = alt_rad * fiftyseven;

    // Saemundsson's formula, then steps 2 and 3 together: clamp the altitude, then run it. Same
    // curve refraction_constants() evaluated at the true horizon to size the bowl term below.
    double delta = h_true_deg - c.min_calc_alt;
    double calc_h_deg;
    if (delta > 40.0 * c.k) calc_h_deg = h_true_deg;
    else calc_h_deg = c.min_calc_alt + c.k * std::log1p(std::exp(delta / c.k));
    if (calc_h_deg < c.min_calc_alt) calc_h_deg = c.min_calc_alt;

    // Written exactly as the saemundsson_deg() lambda in refraction_constants() still writes it --
    // the reciprocal taken first and then multiplied, not folded into a single division. The two
    // round differently in the last bit, and the horizon term below is sized by that lambda's own
    // value at h=0, so the two halves have to agree to the bit or the curve steps at the horizon.
    double R_deg = 0.0;
    double arg_deg = calc_h_deg + 10.3 / (calc_h_deg + 5.11);
    if (arg_deg < 90.0)
    {
        double cot_val = 1.0 / std::tan(arg_deg * fiftyseventh);
        R_deg = fmax(0.0, 1.02 * cot_val * c.pressure_ratio * c.tempfactor / 60.0);
    }

    if (c.extra_at_horizon_deg > 0.0)
    {
        double shape_h = 2.0 / (1.0 + std::exp(fmax(0.0, h_true_deg) / c.k_extra));
        double decay = fmax(0.0, (shape_h - c.shape90) / (1.0 - c.shape90));
        R_deg += c.extra_at_horizon_deg * decay;
    }

    if (R_deg < 0.0) R_deg = 0.0;
    if (R_deg > c.ceiling_deg) R_deg = c.ceiling_deg;

    return R_deg * fiftyseventh;  // Return just the refractive shift in radians
}

// Shared effective-curvature approximation; no tracing of individual light paths.
double alienorum::Planet::atmospheric_horizon_lift()
{
    const bool local = view_mode == vm_horizon && whereami >= 0 && cels && cels[whereami] == this;
    const auto ground_air = local ? observer_atmosphere(0) : AtmosphericSample{get_surface_pressure(), temperature};
    const double pressure = ground_air.pressure_pa;
    if (!(pressure > 0)) return 0;
    const double temp = local ? ground_air.temperature_k : estimate_surface_temperature();
    double radius = get_equatorial_radius();
    if (!(radius > 0)) radius = volumetric_mean_radius;
    if (!(radius > 0)) return 0;
    double refractivity = .000293, molar_mass = .02897;
    if (atm && atm->comp)
    {
        const auto* gas = atm->comp;
        const std::pair<double, double> gases[] =
        {
            {gas->H2_portion, .000132}, {gas->He_portion, .000035}, {gas->N2_portion, .000298},
            {gas->O2_portion, .000271}, {gas->CO2_portion, .000450}, {gas->CH4_portion, .000444},
            {gas->H2O_portion, .000261}, {gas->Ar_portion, .000281}, {gas->CO_portion, .000338},
            {gas->SO2_portion, .000660}, {gas->H2S_portion, .000644}, {gas->NH3_portion, .000376}
        };
        double total = 0, weighted = 0;
        for (const auto& gas : gases)
        {
            if (gas.first > 0 && std::isfinite(gas.first))
            {
                total += gas.first;
                weighted += gas.first * gas.second;
            }
        }
        if (total > 0) refractivity = weighted / total;
        molar_mass = atm->comp->mean_molar_mass();
    }
    const double gravity = G * mass / (radius * radius);
    const double eye = std::max(.01, viewer_eye_height);
    const auto reference = SurfaceRefraction::prepare(radius, eye, pressure, temp, gravity,
        molar_mass, refractivity, surface_air_gradient_k_m);
    if (const auto ground = dense_surface_air(pressure, temp, atm ? atm->comp : nullptr))
    {
        const double gradient = std::isfinite(surface_air_gradient_k_m) ? surface_air_gradient_k_m
            : reference.gradient + (ground->adiabatic_gradient * gravity - reference.gradient) * ground->weight;
        // At eye height the hydrostatic pressure drop is small relative to the column pressure.
        const double eye_temperature = temp - gradient * eye;
        const double eye_pressure = pressure - ground->density * gravity * eye;
        const auto air = dense_surface_air(eye_pressure, eye_temperature, atm->comp);
        if (air)
        {
            const double n_ground = refractive_index_from_density(ground->density, molar_mass, refractivity);
            const double n_eye = refractive_index_from_density(air->density, molar_mass, refractivity);
            if (n_eye > 0 && n_ground > 0)
                return SurfaceRefraction::from_ray_curvature(radius, eye, std::log(n_ground / n_eye) / eye, gradient).lift;
        }
    }
    return reference.lift;
}

double alienorum::Planet::mean_instellation()
{
    CelestialObject* lumcen = get_light_center();
    if (!lumcen) return 0;
    CelestialObject* distancer = this;
    while (distancer->orbit && distancer->orbit->center != lumcen)
        distancer = distancer->orbit->center;
    if (!distancer->orbit || !distancer->orbit->center) return 0;
    double mean_dist;

    if (!distancer->orbit->semimajor_axis) distancer->orbit->compute_semimajor_axis(distancer->mass);
    if (!distancer->orbit->semimajor_axis) mean_dist = location.distance_to(distancer->orbit->center->location);
    else mean_dist = distancer->orbit->semimajor_axis;

    double luminosity = pow(magnbase, 4.85 - lumcen->absolute_magnitude);                   // scaled so sun=1
    double mean_dist_AU = mean_dist * invAU;

    return luminosity / (mean_dist_AU*mean_dist_AU);
}

bool Planet::set_habitable_orbit()
{
    if (!orbit || !orbit->center || orbit->center->typeclass() != class_star) return false;
    Star* host = static_cast<Star*>(orbit->center);
    const double temp = host->estimate_temperature();
    const double luminosity = host->bolometric_luminosity(temp);
    if (!std::isfinite(luminosity) || luminosity <= 0) return false;

    // Search in luminosity-scaled distance using the same zone model as the editor.
    const double scale = AU * std::sqrt(luminosity);
    const double original = orbit->semimajor_axis;
    double inner = 0, outer = 0;
    for (double radius = 0.2; radius <= 5.0; radius *= 1.01)
    {
        orbit->semimajor_axis = scale * radius;
        cached_in_cons_hz = -1;
        if (is_in_con_HZ())
        {
            if (!inner) inner = orbit->semimajor_axis;
            outer = orbit->semimajor_axis;
        }
    }
    orbit->semimajor_axis = inner ? std::sqrt(inner * outer) : original;
    cached_in_cons_hz = -1;
    if (!inner) return false;
    orbit->compute_period(mass);
    sync_host_statistics();
    return true;
}

bool Planet::is_in_con_HZ()
{
    if (!orbit || !orbit->center) return false;
    // See est_bolometric_flux(): the light center is not guaranteed to be a star, and nothing
    // without one has a habitable zone to be in.
    CelestialObject *lc = get_light_center();
    if (!lc || lc->typeclass() != class_star) return false;
    Star *s = (Star*)lc;
    const CelestialObject* outer = this;
    while (outer->orbit && outer->orbit->center && outer->orbit->center != s) outer = outer->orbit->center;
    if (!outer->orbit || outer->orbit->center != s) return false;
    const double stellar_sma = outer->orbit->semimajor_axis;
    const double eccentricity = outer->orbit->eccentricity;
    const double t_eff = s->estimate_temperature();
    const double luminosity = s->bolometric_luminosity(t_eff);
    if (!std::isfinite(stellar_sma) || stellar_sma <= 0 || !std::isfinite(t_eff) || t_eff <= 0
        || std::isinf(eccentricity)
        || (std::isfinite(eccentricity) && (eccentricity < 0 || eccentricity >= 1))) return false;
    if (cached_in_cons_hz == orbit->semimajor_axis && cached_hz_host == s && cached_hz_mass == mass
        && cached_hz_temperature == t_eff && cached_hz_magnitude == s->absolute_magnitude
        && cached_hz_stellar_sma == stellar_sma && cached_hz_eccentricity == eccentricity
        && cached_hz_luminosity == luminosity) return cache_in_cons_hz;

    const ConservativeHZ limits = conservative_hz(t_eff, mass / earth_mass);
    double planet_illumination = est_bolometric_flux(t_eff);
    // Time-average L/r^2 over the stellar orbit, as in Bohl et al. (2026),
    // https://arxiv.org/abs/2501.14054 . A moon uses its parent's stellar orbit.
    // Missing eccentricity retains the circular approximation; supplied values apply.
    if (std::isfinite(eccentricity)) planet_illumination /= std::sqrt(1 - eccentricity * eccentricity);

    // Check habitability bounds
    cache_in_cons_hz = (planet_illumination >= limits.outer_flux && planet_illumination <= limits.inner_flux);
    cached_in_cons_hz = orbit->semimajor_axis;
    cached_hz_host = s;
    cached_hz_mass = mass;
    cached_hz_temperature = t_eff;
    cached_hz_magnitude = s->absolute_magnitude;
    cached_hz_stellar_sma = stellar_sma;
    cached_hz_eccentricity = eccentricity;
    cached_hz_luminosity = luminosity;

    return cache_in_cons_hz;
}

bool Planet::has_approximate_HZ()
{
    CelestialObject* host = get_light_center();
    if (!host || host->typeclass() != class_star) return true;
    const Star* star = static_cast<Star*>(host);
    const double temperature = star->estimate_temperature();
    return star->is_evolved() || !std::isfinite(temperature) || temperature < 2600 || temperature > 7200;
}

Planet::Planet()
{
    _class = class_planet;
    type = rocky;
    BV_color = 1;
    UB_color = 0.5;
}

// Only the constituents actually present are written out, so an atmosphere whose composition is
// unknown or trivial does not carry a dozen zeros around with it.
json AtmosphereComposition::to_json()
{
    json towrite;
    if (H2_portion  ) towrite["H2"]   = H2_portion;
    if (He_portion  ) towrite["He"]   = He_portion;
    if (N2_portion  ) towrite["N2"]   = N2_portion;
    if (O2_portion  ) towrite["O2"]   = O2_portion;
    if (O3_portion  ) towrite["O3"]   = O3_portion;
    if (CO2_portion ) towrite["CO2"]  = CO2_portion;
    if (CH4_portion ) towrite["CH4"]  = CH4_portion;
    if (SO2_portion ) towrite["SO2"]  = SO2_portion;
    if (H2O_portion ) towrite["H2O"]  = H2O_portion;
    if (H2S_portion ) towrite["H2S"]  = H2S_portion;
    if (HCN_portion ) towrite["HCN"]  = HCN_portion;
    if (NH3_portion ) towrite["NH3"]  = NH3_portion;
    if (C2H6_portion) towrite["C2H6"] = C2H6_portion;
    if (N2O_portion ) towrite["N2O"]  = N2O_portion;
    if (CO_portion  ) towrite["CO"]   = CO_portion;
    if (Ar_portion  ) towrite["Ar"]   = Ar_portion;
    return towrite;
}

bool AtmosphereComposition::from_json(json j)
{
    try { j.at("H2"  ).get_to(H2_portion  ); } catch (...) { ; }
    try { j.at("He"  ).get_to(He_portion  ); } catch (...) { ; }
    try { j.at("N2"  ).get_to(N2_portion  ); } catch (...) { ; }
    try { j.at("O2"  ).get_to(O2_portion  ); } catch (...) { ; }
    try { j.at("O3"  ).get_to(O3_portion  ); } catch (...) { ; }
    try { j.at("CO2" ).get_to(CO2_portion ); } catch (...) { ; }
    try { j.at("CH4" ).get_to(CH4_portion ); } catch (...) { ; }
    try { j.at("SO2" ).get_to(SO2_portion ); } catch (...) { ; }
    try { j.at("H2O" ).get_to(H2O_portion ); } catch (...) { ; }
    try { j.at("H2S" ).get_to(H2S_portion ); } catch (...) { ; }
    try { j.at("HCN" ).get_to(HCN_portion ); } catch (...) { ; }
    try { j.at("NH3" ).get_to(NH3_portion ); } catch (...) { ; }
    try { j.at("C2H6").get_to(C2H6_portion); } catch (...) { ; }
    try { j.at("N2O" ).get_to(N2O_portion ); } catch (...) { ; }
    try { j.at("CO"  ).get_to(CO_portion  ); } catch (...) { ; }
    try { j.at("Ar"  ).get_to(Ar_portion  ); } catch (...) { ; }
    return true;
}

double Atmosphere::SeasonalPressure::fraction_at(double julian_date) const
{
    if (samples.empty() || !std::isfinite(julian_date)) return 1;
    const double first_date = samples.front().first;
    double elapsed = std::fmod(julian_date - first_date, period_days);
    if (!std::isfinite(elapsed)) return 1;
    if (elapsed < 0) elapsed += period_days;
    const double date = first_date + elapsed;
    const auto upper = std::upper_bound(samples.begin(), samples.end(), date,
        [](double value, const auto& sample) { return value < sample.first; });
    const auto [earlier, low] = *std::prev(upper);
    const auto [later, high] = upper == samples.end()
        ? std::make_pair(first_date + period_days, samples.front().second) : *upper;
    return low + (high - low) * ((date - earlier) / (later - earlier));
}

bool Atmosphere::SeasonalPressure::from_json(const json& record)
{
    if (!record.is_object() || !record.contains("period_days") || !record["period_days"].is_number()
        || !record.contains("samples") || !record["samples"].is_array() || record["samples"].size() < 2) return false;
    const double period = record["period_days"].get<double>();
    if (!std::isfinite(period) || period <= 0) return false;
    std::vector<std::pair<double, double>> curve;
    bool has_peak = false;
    for (const auto& row : record["samples"])
    {
        if (!row.is_array() || row.size() != 2 || !row[0].is_number() || !row[1].is_number()) return false;
        const double date = row[0].get<double>(), fraction = row[1].get<double>();
        if (!std::isfinite(date) || !std::isfinite(fraction) || fraction < 0 || fraction > 1
            || (!curve.empty() && date <= curve.back().first)) return false;
        curve.emplace_back(date, fraction);
        has_peak = has_peak || fraction == 1;
    }
    const double end = curve.front().first + period;
    if (!has_peak || !std::isfinite(end) || curve.back().first >= end) return false;
    period_days = period;
    samples = std::move(curve);
    return true;
}

json Atmosphere::to_json()
{
    json towrite;
    towrite["surface_pressure"] = surface_pressure;
    towrite["pressure_supplied"] = pressure_supplied;
    if (!seasonal_pressure.samples.empty())
        towrite["seasonal_pressure"] = {{"period_days", seasonal_pressure.period_days}, {"samples", seasonal_pressure.samples}};
    if (pressure_model.is_object()) towrite["pressure_model"] = pressure_model;
    if (tau) towrite["tau"] = tau;
    if (particulates) towrite["particulates"] = particulates;
    if (comp) towrite["composition"] = comp->to_json();
    return towrite;
}

// Accepts either spelling of every key, because the two files that carry atmospheres do not agree
// on a convention: universe files are snake_case throughout ("surface_pressure"), while
// catalogs/planets.json is PascalCase ("SurfacePressure"). One reader for both beats two readers
// that have to be kept in step.
bool Atmosphere::from_json(json j)
{
    seasonal_pressure = {};
    pressure_model = j.contains("pressure_model") && j["pressure_model"].is_object()
        ? j["pressure_model"] : json(nullptr);
    bool valid_reference = false;
    for (const char* key : {"surface_pressure", "SurfacePressure"})
    {
        if (j.contains(key) && j[key].is_number())
        {
            const double pressure = j[key].get<double>();
            if (std::isfinite(pressure) && pressure >= 0)
            {
                surface_pressure = pressure;
                pressure_supplied = j.value("pressure_supplied", true);
                valid_reference = true;
            }
        }
    }
    if (valid_reference)
    {
        for (const char* key : {"seasonal_pressure", "SeasonalPressure"})
            if (j.contains(key)) seasonal_pressure.from_json(j[key]);
        if (!pressure_supplied && surface_pressure == CosmicShore::pressure_ceiling && pressure_model.is_object()
            && pressure_model.value("pressure_capped", json()) == true)
        {
            const double stored_column = ocean_numeric(pressure_model, "uncapped_pressure_pa");
            if (std::isfinite(stored_column) && stored_column > surface_pressure)
            {
                surface_pressure = stored_column;
                pressure_model["pressure_pa"] = stored_column;
                pressure_model["pressure_basis"] = "retained_column";
                pressure_model.erase("pressure_capped");
            }
        }
    }
    try { j.at("tau").get_to(tau); } catch (...) { ; }
    try { j.at("AtmosphericTau").get_to(tau); } catch (...) { ; }
    try { j.at("particulates").get_to(particulates); } catch (...) { ; }
    try { j.at("Particulates").get_to(particulates); } catch (...) { ; }
    try { json jc = j.at("composition"); ensure_composition()->from_json(jc); } catch (...) { ; }
    try { json jc = j.at("Composition"); ensure_composition()->from_json(jc); } catch (...) { ; }
    return true;
}

PlantCrownTexture Planet::crown_texture_parameters() const
{
    PlantCrownTexture result = home_world ? PlantCrownTexture() : PlantCrownTexture::generated(texture_seed());
    result.apply(plant_crown_texture);
    return result;
}

json Planet::to_json()
{
    if (typeclass() == class_moon) resolve_sim_life();
    json towrite = CelestialObject::to_json();
    if (has_life) towrite["has_life"] = *has_life;
    if (has_plants) towrite["has_plants"] = *has_plants;
    towrite["lock_system_plane"] = lock_system_plane;
    towrite["mass_evidence"] = static_cast<int>(mass_evidence);
    towrite["radius_evidence"] = static_cast<int>(radius_evidence);
    if (radius_estimate_supplied) towrite["radius_estimate_supplied"] = true;
    if (std::isfinite(mass_error_upper)) towrite["mass_error_upper"] = mass_error_upper;
    if (std::isfinite(mass_error_lower)) towrite["mass_error_lower"] = mass_error_lower;
    if (std::isfinite(radius_error_upper)) towrite["radius_error_upper"] = radius_error_upper;
    if (std::isfinite(radius_error_lower)) towrite["radius_error_lower"] = radius_error_lower;
    if (environment_pending) towrite["environment_pending"] = true;
    if (classification_evidence.is_object()) towrite["classification_evidence"] = classification_evidence;
    if (has_spectral_giant_color()) towrite["giant_color_model"] = giant_color_model;

    if (albedo) towrite["albedo"] = albedo;
    if (std::isfinite(bond_albedo)) towrite["bond_albedo"] = bond_albedo;
    if (bump_has_bathymetry) towrite["bump_has_bathymetry"] = true;
    towrite["opposition_surge"] = opposition_surge;
    if (atm) towrite["atmosphere"] = atm->to_json();
    if (J2) towrite["J2"] = J2;
    towrite["overcast"] = overcast;
    towrite["has_water"] = has_water;
    towrite["has_water_supplied"] = has_water_supplied;
    if (surface_water_model.is_object()) towrite["surface_water_model"] = surface_water_model;
    if (surface_geology.is_object()) towrite["surface_geology"] = surface_geology;
    if (std::isfinite(ocean_salinity_g_kg)) towrite["ocean_salinity_g_kg"] = ocean_salinity_g_kg;
    if (typeclass() == class_moon && has_sim_life) towrite["has_sim_life"] = *has_sim_life;
    if (std::isfinite(tidal_k2_over_q)) towrite["tidal_k2_over_q"] = tidal_k2_over_q;
    towrite["ring_status_known"] = ring_status_known;
    towrite["cloud_map_url"] = cloud_map_url;
    towrite["static_clouds"] = static_clouds;

    // Both of these come from a catalog originally -- the astorb row number, and the flag that
    // says the catalog stated a type we are not to second-guess in classify(). They used not to
    // be written, which left a saved asteroid without its number after a reload, and so out of
    // the one place that number is read: the pass in visuals.cpp that keeps the asteroids out of
    // the ordinary planet drawing. Zero and false are the "no such thing" values, so as with the
    // fields above, they are written only when they say something.
    if (asteroid_no) towrite["asteroid_no"] = asteroid_no;
    if (lock_type) towrite["lock_type"] = lock_type;
    if (msini)
    {
        towrite["msini"] = msini;
    }
    towrite["transiting"] = transiting;
    if (!catalog_designation.empty()) towrite["catalog_designation"] = catalog_designation;
    if (catalog_candidate) towrite["catalog_candidate"] = true;
    if (!display_designation.empty()) towrite["display_designation"] = display_designation;
    if (std::isfinite(inclination_error_upper)) towrite["inclination_error_upper"] = inclination_error_upper * fiftyseven;
    if (std::isfinite(inclination_error_lower)) towrite["inclination_error_lower"] = inclination_error_lower * fiftyseven;

    // A ring system's geometry used not to be written at all, on the understanding that
    // generate_ring_parameters() would invent one again on the next load. That is fine for a body
    // whose rings we made up in the first place, and wrong for one whose rings are a stated fact:
    // a hand-edited radius, or the Inner/Outer a Celestia add-on gave -- both were silently
    // replaced by a fresh guess. Written in kilometres, as every other distance in these files is,
    // and only when there are rings to describe.
    if (ring_radius)
    {
        towrite["ring_radius"] = ring_radius * 1e-3;
        towrite["ring_inner_radius"] = ring_inner_radius * 1e-3;
        towrite["ring_mean_opacity"] = ring_mean_opacity;
    }
    if (std::isfinite(bump_height) && bump_height >= 0) towrite["bump_height"] = bump_height;
    if (std::isfinite(bump_offset) && bump_offset != 0) towrite["bump_offset"] = bump_offset;
    towrite["transparent_clouds"] = transparent_clouds;
    towrite["vegetation_r"] = vegetation_r;
    towrite["vegetation_g"] = vegetation_g;
    towrite["vegetation_b"] = vegetation_b;
    if (std::isfinite(surface_air_gradient_k_m)) towrite["surface_air_gradient_k_m"] = surface_air_gradient_k_m;
    towrite["veg_min_temp"] = veg_min_temp;
    towrite["veg_max_temp"] = veg_max_temp;
    towrite["temperature_supplied"] = has_supplied_mean_temperature();
    if (has_estimated_rotation()) towrite["rotation_estimated"] = true;
    if (has_fictional_origin()) towrite["fictional_world"] = true;
    towrite["plant_trunk_height"] = plant_trunk_height;
    towrite["plant_trunk_width"] = plant_trunk_width;
    towrite["plant_crown_size"] = plant_crown_size;
    towrite["plant_crown_oblateness"] = plant_crown_oblateness;
    if (plant_crown_texture.is_object()) towrite["plant_crown_texture"] = plant_crown_texture;

    return towrite;
}

bool Planet::from_json(const json& j)
{
    generated_texture_bv = NAN;
    temperature = 0;
    CelestialObject::from_json(j);
    plant_crown_texture = j.value("plant_crown_texture", json(nullptr));
    const double supplied_bv = ocean_numeric(j, "BV_color");
    if (std::isfinite(supplied_bv)) BV_color = supplied_bv;
    giant_color_model = j.value("giant_color_model", json(nullptr));
    lock_bv_color = std::isfinite(supplied_bv) && !valid_giant_reflectance(giant_color_model, BV_color);
    if (has_spectral_giant_color()) VR_color = reflected_vr_color();
    ocean_salinity_g_kg = ocean_numeric(j, "ocean_salinity_g_kg");
    has_sim_life.reset();
    const auto authored_flag = [&](const char* key) -> std::optional<bool>
    {
        if (!j.contains(key)) return std::nullopt;
        const auto& flag = j.at(key);
        if (flag.is_boolean()) return flag.get<bool>();
        if (flag.is_string())
        {
            const auto text = flag.get<std::string>();
            if (text == "true" || text == "true?") return true;
            if (text == "false" || text == "false?") return false;
            double value = NAN;
            if (parse_numeric_value(text, value) && (value == 0 || value == 1)) return value == 1;
        }
        if (flag.is_number() && (flag == 0 || flag == 1)) return flag == 1;
        return std::nullopt;
    };
    estimated_rotation_period = authored_flag("rotation_estimated").value_or(false) ? sidereal_rotational_period : 0;
    fictional_world = authored_flag("fictional_world").value_or(false);
    has_life = authored_flag("has_life");
    has_plants = authored_flag("has_plants");
    if (typeclass() == class_moon && j.contains("has_sim_life") && j["has_sim_life"].is_boolean())
        has_sim_life = j["has_sim_life"].get<bool>();
    else if (typeclass() == class_moon && j.contains("has_sim_life") && j["has_sim_life"].is_string())
    {
        const auto value = j["has_sim_life"].get<std::string>();
        if (value == "true" || value == "true?") has_sim_life = true;
        else if (value == "false" || value == "false?") has_sim_life = false;
        else
        {
            double numeric = NAN;
            if (parse_numeric_value(value, numeric) && (numeric == 0 || numeric == 1))
                has_sim_life = numeric == 1;
        }
    }
    tidal_k2_over_q = ocean_numeric(j, "tidal_k2_over_q");
    if (tidal_k2_over_q < 0) tidal_k2_over_q = NAN;
    cached_tidal_flux = NAN;
    // Thermal history is transient. Ignore legacy surface checkpoints on load.
    temperature_supplied = j.value("temperature_supplied", temperature > 0);
    inferred_mean_temperature = temperature > 0 && !temperature_supplied ? temperature : NAN;
    lock_system_plane = j.value("lock_system_plane", false);
    environment_pending = j.value("environment_pending", false);
    preserve_loaded_parameters = !environment_pending;
    // Optional zero-valued fields are omitted by older saves; a reload must clear stale values.
    albedo = msini = J2 = ring_radius = ring_inner_radius = ring_mean_opacity = 0;
    asteroid_no = 0;
    lock_type = false;
    inclination_error_upper = inclination_error_lower = NAN;
    ring_status_known = j.value("ring_status_known", false);
    cloud_map_url = j.value("cloud_map_url", std::string());
    static_clouds = j.value("static_clouds", true);
    catalog_designation.clear();
    catalog_candidate = false;
    display_designation.clear();
    delete atm;
    atm = nullptr;
    refr_cache.valid = false;
    // Older saves used these retired codes for solid surfaces. Translate before map dispatch.
    switch (static_cast<int>(type))
    {
        case 0x402: type = icy; break;
        case 0x403: type = rocky; break;
        case 0x404: type = lavaworld; break;
        default: break;
    }
    const auto evidence = [&](const char* key)
    {
        auto it = j.find(key);
        if (it == j.end() || !it->is_number_integer()) return PlanetMeasurement::unknown;
        const int value = it->get<int>();
        return value >= 0 && value <= static_cast<int>(PlanetMeasurement::estimated)
            ? static_cast<PlanetMeasurement>(value) : PlanetMeasurement::unknown;
    };
    mass_evidence = evidence("mass_evidence");
    radius_evidence = evidence("radius_evidence");
    radius_estimate_supplied = j.value("radius_estimate_supplied", false);
    const auto optional_number = [&](const char* key) -> double
    {
        auto it = j.find(key);
        return it != j.end() && it->is_number() && std::isfinite(it->get<double>()) ? it->get<double>() : NAN;
    };
    mass_error_upper = optional_number("mass_error_upper");
    mass_error_lower = optional_number("mass_error_lower");
    radius_error_upper = optional_number("radius_error_upper");
    radius_error_lower = optional_number("radius_error_lower");
    classification_evidence = j.contains("classification_evidence") && j["classification_evidence"].is_object()
        ? j["classification_evidence"] : json(nullptr);
    surface_geology = j.value("surface_geology", json(nullptr));
    try { j.at("albedo").get_to(albedo); } catch (...) { ; }
    bond_albedo = optional_number("bond_albedo");
    if (bond_albedo < 0 || bond_albedo > 1) bond_albedo = NAN;
    bump_has_bathymetry = j.value("bump_has_bathymetry", false);
    try
    {
        j.at("msini").get_to(msini);
    }
    catch (...)
    {
        ;
    }
    transiting = j.value("transiting", false);
    try { inclination_error_upper = j.at("inclination_error_upper").get<double>() * fiftyseventh; } catch (...) { ; }
    try { inclination_error_lower = j.at("inclination_error_lower").get<double>() * fiftyseventh; } catch (...) { ; }
    try { j.at("opposition_surge").get_to(opposition_surge); } catch (...) { ; }
    try { j.at("overcast").get_to(overcast); } catch (...) { ; }
    // Fetch the node into a local FIRST. Written as ensure_atmosphere()->from_json(j.at(...)),
    // C++17 sequences the postfix-expression before the argument, so ensure_atmosphere() runs and
    // builds an Atmosphere before j.at() ever gets the chance to throw -- which handed an airless
    // body a default one-atmosphere sky just for being loaded, and suppressed the legacy branch
    // below by leaving atm non-null.
    try
    {
        const json& ja = j.at("atmosphere");
        if (ja.is_object()) ensure_atmosphere()->from_json(ja);
    }
    catch (...) { ; }

    // Universe files written before the atmosphere became its own object carry these two at the
    // top level instead. Read them only when there was no "atmosphere" block, so a current file
    // is never second-guessed by a stale key that happens to sit alongside it.
    if (!atm)
    {
        double legacy_pressure = 0, legacy_tau = 0;
        try { j.at("surface_pressure").get_to(legacy_pressure); } catch (...) { ; }
        try { j.at("atmospheric_tau").get_to(legacy_tau); } catch (...) { ; }
        if (j.contains("surface_pressure") || legacy_tau > 0)
        {
            if (std::isfinite(legacy_pressure) && legacy_pressure >= 0)
            {
                ensure_atmosphere()->surface_pressure = legacy_pressure;
                atm->pressure_supplied = j.contains("surface_pressure");
            }
            if (!atm) ensure_atmosphere();
            atm->tau = legacy_tau;
        }
    }

    try { j.at("J2").get_to(J2); } catch (...) { ; }
    try { j.at("asteroid_no").get_to(asteroid_no); } catch (...) { ; }
    try { j.at("lock_type").get_to(lock_type); } catch (...) { ; }
    try { j.at("ring_radius").get_to(ring_radius); ring_radius *= 1e3; } catch (...) { ; }
    try { j.at("ring_inner_radius").get_to(ring_inner_radius); ring_inner_radius *= 1e3; } catch (...) { ; }
    try { j.at("ring_mean_opacity").get_to(ring_mean_opacity); } catch (...) { ; }
    try { j.at("transparent_clouds").get_to(transparent_clouds); } catch (...) { ; }
    if (j.contains("has_water"))
    {
        const json& value = j["has_water"];
        double level = NAN;
        if (value.is_number()) level = value.get<double>();
        else if (value.is_string()) parse_numeric_value(value.get<std::string>(), level);
        if (std::isfinite(level) && level >= 0 && level <= 1)
        {
            has_water = static_cast<float>(level);
            has_water_supplied = !j.contains("has_water_supplied") || !j["has_water_supplied"].is_boolean()
                || j["has_water_supplied"].get<bool>();
        }
    }
    surface_water_model = j.contains("surface_water_model") && j["surface_water_model"].is_object()
        ? j["surface_water_model"] : json(nullptr);
    try { j.at("catalog_designation").get_to(catalog_designation); } catch (...) { ; }
    catalog_candidate = j.value("catalog_candidate", false);
    try { j.at("display_designation").get_to(display_designation); } catch (...) { ; }
    vegetation_r = vegetation_g = vegetation_b = 0;
    try { j.at("vegetation_r").get_to(vegetation_r); } catch (...) { ; }
    try { j.at("vegetation_g").get_to(vegetation_g); } catch (...) { ; }
    try { j.at("vegetation_b").get_to(vegetation_b); } catch (...) { ; }
    bump_height = ocean_numeric(j, "bump_height");
    if (bump_height < 0) bump_height = NAN;
    bump_offset = ocean_numeric(j, "bump_offset");
    if (!std::isfinite(bump_offset)) bump_offset = 0;
    surface_air_gradient_k_m = ocean_numeric(j, "surface_air_gradient_k_m");
    veg_min_temp = 278;
    veg_max_temp = 310;
    try { j.at("veg_min_temp").get_to(veg_min_temp); } catch (...) { ; }
    try { j.at("veg_max_temp").get_to(veg_max_temp); } catch (...) { ; }
    if (!std::isfinite(veg_min_temp)) veg_min_temp = 278;
    if (!std::isfinite(veg_max_temp)) veg_max_temp = 310;
    veg_min_temp = std::clamp(veg_min_temp, ORGANIC_LIFE_MIN_TEMP_K, ORGANIC_LIFE_MAX_TEMP_K);
    veg_max_temp = std::clamp(veg_max_temp, veg_min_temp, ORGANIC_LIFE_MAX_TEMP_K);
    try { j.at("plant_trunk_height").get_to(plant_trunk_height); } catch (...) { ; }
    try { j.at("plant_trunk_width").get_to(plant_trunk_width); } catch (...) { ; }
    try { j.at("plant_crown_size").get_to(plant_crown_size); } catch (...) { ; }
    try { j.at("plant_crown_oblateness").get_to(plant_crown_oblateness); } catch (...) { ; }

    return true;
}

Point refract_true_point(Point pt)
{
    if (view_mode != vm_horizon) return pt;
    return refract_true_point(pt, half_pi - find_3D_angle(pt, yaxis, center));
}

Point refract_true_point(Point pt, double alt_rad)
{
    Point axis = compute_normal(pt, yaxis, center);

    // compute_normal() reduces to cross(pt, yaxis) here, which vanishes as pt lines up with the
    // zenith axis -- and rotate3D() rejects only an exactly-zero axis before normalizing, so a
    // cross product that has decayed into pure rounding noise still comes back out as a full unit
    // vector, just pointing in an arbitrary direction. The rotation then swings pt by the whole
    // refraction angle about that arbitrary direction rather than by the vanishing amount it
    // should.
    //
    // yaxis is (0,1e37,0), so the axis works out to 1e37*(-pt.z, 0, pt.x): with pt at nadir, pt.x
    // and pt.z are the last couple of bits of the magnitude and nothing else. Bug: the ring arch
    // seen from a ringed planet's own surface -- draw_ring_gpu() is the one caller that hands this
    // function a nadir vector, the planet's own centre straight down underfoot -- landing somewhere
    // different on screen every frame while the star field behind it sat perfectly still. Measured
    // on Perennia (14.72 bar, which clamps refraction to ~11.4 degrees at that altitude):
    // consecutive frames swung the "refracted" centre 4 to 19 degrees apart, at random.
    //
    // Returning pt unrotated is the physically right answer at both poles of this geometry in any
    // case: refraction is exactly zero at the zenith, and undefined straight down, there being no
    // direction to bend toward.
    double pm = pt.magnitude(), ym = yaxis.magnitude();
    if (pm <= 0 || ym <= 0 || axis.magnitude() < pm * ym * 1e-9) return pt;

    return rotate3D(pt, center, axis, ((Planet*)cels[whereami])->atmospheric_refraction(alt_rad));
}

// Evaluates the probability of a ring system existing based on mass and temperature.
bool Planet::guess_has_rings()
{
    if (ring_status_known) return ring_radius > 0;
    if (get_light_center() == cels[0])                  // No rings on solar system objects unless explicitly indicated.
    {
        ring_status_known = true;
        return ring_radius > 0;
    }

    double probability = 0.0;

    // Anything tidally locked or in a resonance probably wouldn't have a ring.
    if (orbit && orbit->period && sidereal_rotational_period > (orbit->period/4.4)) return false;

    // 1. Mass factor: Jovians have a much higher capture/retention rate
    if (mass > giant_mass_cutoff)
    {
        // Gas/Ice giant threshold (approx Neptune mass)
        probability += 0.65;
    }
    else if (mass > rocky_mass_cutoff)
    {
        // Super-Earth / Sub-Neptune
        probability += 0.15;
    }
    else
    {
        // Terrestrial
        probability += 0.02;
    }

    // 2. Temperature factor (The Frost Line proxy)
    // Most magnificent rings are ice. If it's a "Hot Jupiter", rings sublimate.
    double t_eq = equilibrium_temperature();
    if (t_eq < 170.0)
    {
        // Deep freeze (like Saturn/Uranus)
        probability += 0.25;
    }
    else if (t_eq > 600.0)
    {
        // Too hot, dust is dragged and ice is gone
        return false;
    }
    else if (t_eq > 300.0)
    {
        // Warm, mostly sparse rock/dust if any
        probability -= 0.60;
    }

    // Clamp the final probability between 1% and 95%
    probability = std::max(0.01, std::min(0.95, probability));

    std::uniform_real_distribution<double> dist(0.0, 1.0);
    return dist(rng) <= probability;
}

/*
 * Generates the physical parameters of the ring system bounded by the Roche limit.
 * Assumes access to class members: radius, rocheLimit
 */
void Planet::generate_ring_parameters(bool gr)
{
    if (rendering_saved_parameters) return;
    if (!gr && !guess_has_rings())
    {
        ring_radius = 0;
        return;
    }

    // Rings consist of small, non-cohesive aggregate particles whose tidal disruption
    // boundary is defined by the fluid Roche limit.
    CelestialObject ring_particle;
    ring_particle.type = waterworld;
    double t_eq = equilibrium_temperature();
    double particle_density = (t_eq < 200.0) ? 1.0 : 2.5;
    ring_particle.volumetric_mean_radius = 1.0;
    ring_particle.mass = particle_density * sphere_volume(1.0) * 1e6;
    double roche_limit_zero = this->Roche_limit(&ring_particle);

    // Safety constraint: If Roche limit is somehow smaller than the planet 
    // (e.g., highly dense planet, very low density moon proxy), rings cannot form.
    const double minInnerRadius = get_equatorial_radius() * 1.1;
    const double maxOuterRadius = roche_limit_zero * .98;
    if (!(maxOuterRadius > minInnerRadius * 1.15))
    {
        ring_radius = 0;
        return;
    }

    // Generate Inner Radius
    // Favor starting relatively close to the planet
    const double maxInnerRadius = std::max(minInnerRadius, roche_limit_zero * .6);
    std::uniform_real_distribution<double> innerDist(minInnerRadius, maxInnerRadius);
    ring_inner_radius = innerDist(rng);

    // Generate Outer Radius
    // Must be larger than inner, and capped tightly by the Roche limit
    std::uniform_real_distribution<double> outerDist(ring_inner_radius * 1.15, maxOuterRadius);
    ring_radius = outerDist(rng);

    // Generate Density/Opacity
    // Wider rings or rings around more massive planets tend to be more substantial.
    // Here we just generate a random float, slightly weighted by the size of the ring disk.
    double ringWidthRatio = (ring_radius - ring_inner_radius) / roche_limit_zero;
    
    // Base opacity between 0.1 (faint dust) and 0.8 (highly reflective ice)
    std::uniform_real_distribution<double> opacityDist(0.1, 0.8);
    ring_mean_opacity = opacityDist(rng) + (ringWidthRatio * 0.2); 
    
    // Clamp opacity to 1.0 max
    ring_mean_opacity = std::min(1.0, ring_mean_opacity);
}

PressureHaze Planet::pressure_scattering(bool enabled, double* column_height_m, const AtmosphericSample* local)
{
    if (!uses_rocky_map(type)) return {};
    const double pressure = local ? local->pressure_pa : get_surface_pressure();
    if (!(pressure > 2e5)) return {};
    const double temperature = local ? local->temperature_k : estimate_surface_temperature();
    double ratio = 1, molar_mass = .02897;
    if (atm && atm->comp)
    {
        auto* gas = atm->comp;
        // Approximate visible Rayleigh strengths relative to terrestrial air.
        const std::pair<double, double> mixture[] =
        {
            {gas->H2_portion, .23}, {gas->He_portion, .015}, {gas->N2_portion, 1.05},
            {gas->O2_portion, .85}, {gas->CO2_portion, 2.5}, {gas->CH4_portion, 2.2},
            {gas->H2O_portion, .85}, {gas->Ar_portion, .9}, {gas->CO_portion, 1.2},
            {gas->SO2_portion, 4}, {gas->H2S_portion, 3}, {gas->HCN_portion, 3},
            {gas->NH3_portion, 2}, {gas->C2H6_portion, 4}, {gas->N2O_portion, 3}, {gas->O3_portion, 2}
        };
        double total = 0, scattering = 0;
        for (const auto& component : mixture)
        {
            if (!std::isfinite(component.first) || component.first <= 0) continue;
            total += component.first;
            scattering += component.first * component.second;
        }
        if (total > 0) ratio = scattering / total;
        molar_mass = gas->mean_molar_mass();
    }
    const double gravity = G * mass / pow(volumetric_mean_radius, 2);
    const auto dense = dense_surface_air(pressure, temperature, atm ? atm->comp : nullptr);
    const double density_ratio = dense ? dense->molecular_density_ratio : 1;
    const double scale_height = gravity > 0 ? 8.314462618 * temperature / (molar_mass * gravity * density_ratio) : 8000;
    if (column_height_m) *column_height_m = scale_height;
    return PressureHaze::prepare(pressure, temperature, ratio,
        get_particulates(), scale_height, enabled, density_ratio);
}
