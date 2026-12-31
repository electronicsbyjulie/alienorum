#include <algorithm>
#include <cmath>
#include <limits>
#include <cstring>
#include <vector>
#include <filesystem>
#include <fstream>
#include <chrono>
#include <thread>
#include <tuple>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include "../classes/planet.h"
#include "../classes/planetinference.h"
#include "../classes/planetobservations.h"
#include "../classes/plantform.h"
#include "../classes/surfacerefraction.h"
#include "../classes/pressurehaze.h"
#include "../classes/moon.h"
#include "../classes/patch.h"
#include "../classes/orbit_spacing.h"
#include "../classes/cat.h"
#include "../classes/chemistry.h"
#include "../classes/shore.h"
#include "../classes/formation.h"
#include "../classes/displayunits.h"
#include "../classes/savemodels.h"
#include "../classes/thermalclimate.h"
#include "../classes/texturegeneration.h"
#include "../classes/tidalheat.h"
#include "../classes/volcanicterrain.h"
#include "../classes/habitablezone.h"
#include "../classes/watercoverage.h"
#include "../classes/surfacephase.h"
#include "surface_phase_fixture.h"
#include "../classes/surfacenavigation.h"
#include "../visuals.h"
#include "../loaders.h"
#include "universe_fixture.h"

using namespace alienorum;
using json = nlohmann::json;

TEST_F(UniverseFixture, StellarResidenceTimeControlsMicrobialLifeAndLandPlants)
{
    Star* host = make_star();
    Planet* body = make_planet(host);
    body->user_added = true;
    host->stellar_age = {{"value_gyr", 8}, {"luminosity_class_duration_gyr", .999}};
    EXPECT_FALSE(body->resolve_sim_life());
    EXPECT_FALSE(body->simulated_surface_life_allowed());
    EXPECT_FALSE(body->simulated_land_plants_allowed());
    host->stellar_age["luminosity_class_duration_gyr"] = 1;
    EXPECT_TRUE(body->resolve_sim_life());
    EXPECT_TRUE(body->simulated_surface_life_allowed());
    EXPECT_FALSE(body->simulated_land_plants_allowed());
    const auto original_rng = body->rng;
    const double threshold = body->land_plant_threshold_gyr();
    EXPECT_GE(threshold, 2.5);
    EXPECT_LT(threshold, 5);
    EXPECT_DOUBLE_EQ(threshold, body->land_plant_threshold_gyr());
    EXPECT_EQ(original_rng, body->rng);
    host->stellar_age["luminosity_class_duration_gyr"] = threshold - .000001;
    EXPECT_FALSE(body->simulated_land_plants_allowed());
    host->stellar_age["luminosity_class_duration_gyr"] = threshold;
    EXPECT_TRUE(body->simulated_land_plants_allowed());
    body->rnd_seed++;
    EXPECT_NE(threshold, body->land_plant_threshold_gyr());
    delete_the_universe();
}

TEST_F(UniverseFixture, AuthoredLifeFlagsOverrideYoungStarsAndSurviveCompactJson)
{
    Star* host = make_star();
    Planet* body = make_planet(host);
    body->user_added = true;
    host->stellar_age = {{"value_gyr", .01}};
    body->has_life = true;
    body->has_plants = true;
    const json saved = Serialization::output_record(body->to_json());
    EXPECT_EQ(saved.at("has_life"), true);
    EXPECT_EQ(saved.at("has_plants"), true);
    Planet restored;
    ASSERT_TRUE(restored.from_json(Serialization::expand_output_record(saved)));
    restored.orbit->center = host;
    EXPECT_TRUE(restored.resolve_sim_life());
    EXPECT_TRUE(restored.simulated_land_plants_allowed());
    restored.has_plants = false;
    EXPECT_TRUE(restored.simulated_surface_life_allowed());
    EXPECT_FALSE(restored.simulated_land_plants_allowed());
    restored.has_life = false;
    EXPECT_FALSE(restored.resolve_sim_life());
    EXPECT_FALSE(restored.simulated_surface_life_allowed());
    host->stellar_age["luminosity_class_duration_gyr"] = "0.25?";
    json star_record = host->to_json();
    SaveModels::compact(star_record);
    EXPECT_EQ(star_record["stellar_age"]["luminosity_class_duration_gyr"], "0.25?");
    EXPECT_DOUBLE_EQ(host->luminosity_class_age_diagnostics()["value_gyr"].get<double>(), .25);
    delete_the_universe();
}

TEST(StellarLifeScenarioTest, GiantResidenceTimeIsSeparateFromTotalAge)
{
    Star host;
    host.stellar_age = {{"value_gyr", 5}};
    strcpy(host.spectral_type, "G2V");
    EXPECT_DOUBLE_EQ(host.luminosity_class_age_diagnostics()["value_gyr"].get<double>(), 5);
    strcpy(host.spectral_type, "K0III");
    EXPECT_DOUBLE_EQ(host.luminosity_class_age_diagnostics()["value_gyr"].get<double>(), .1);
    strcpy(host.spectral_type, "M2Iab");
    EXPECT_DOUBLE_EQ(host.luminosity_class_age_diagnostics()["value_gyr"].get<double>(), .005);
    EXPECT_DOUBLE_EQ(host.age_diagnostics()["value_gyr"].get<double>(), 5);
    host.stellar_age["luminosity_class_duration_gyr"] = 0;
    EXPECT_DOUBLE_EQ(host.luminosity_class_age_diagnostics()["value_gyr"].get<double>(), 0);
}

TEST(PlantFormTest, PositiveFiniteAcrossPressureAndGravityExtremes)
{
    EXPECT_DOUBLE_EQ(plant_pressure_scale(1), 1);
    EXPECT_DOUBLE_EQ(plant_gravity_scale(1), 1);
    double previous = 0;
    for (double pressure : {0.0, .001, .1, std::exp(-1.0), 1.0, 100.0, 1000.0})
    {
        const double scale = plant_pressure_scale(pressure);
        EXPECT_GE(scale, .25);
        EXPECT_LE(scale, 4);
        EXPECT_GE(scale, previous);
        EXPECT_TRUE(std::isfinite(2.5 / scale));
        EXPECT_GT(.8 * scale, 0);
        previous = scale;
    }
    for (double gravity : {0.0, .001, 1.0, 100.0, double(INFINITY), double(NAN)})
    {
        const double scale = plant_gravity_scale(gravity);
        EXPECT_GE(scale, .1);
        EXPECT_LE(scale, 10);
        EXPECT_TRUE(std::isfinite(10 / scale));
    }
}

TEST(PlanetRotationTest, ThreeToTwoResonanceHasThreeSpinsPerTwoOrbits)
{
    Star host;
    host.mass = solar_mass;
    host.stellar_age = {{"value_gyr", 4.5}};
    Planet planet;
    planet.type = rocky;
    planet.mass = 3.301e26;
    planet.volumetric_mean_radius = 2439700;
    planet.orbit = new Orbit();
    planet.orbit->center = &host;
    planet.orbit->period = 88 * oneday;
    planet.orbit->eccentricity = .2056;
    planet.estimate_rotation();
    EXPECT_NEAR(planet.sidereal_rotational_period / oneday, 58.6666666667, 1e-8);

    host.stellar_age["value_gyr"] = .01;
    planet.estimate_rotation();
    EXPECT_NEAR(planet.sidereal_rotational_period / 3600, 25.4, .05);
    host.stellar_age["value_gyr"] = 4.5;
    planet.orbit->eccentricity = .01;
    planet.estimate_rotation();
    EXPECT_NEAR(planet.sidereal_rotational_period / oneday, 88, 1e-8);
}

TEST(PlanetRotationTest, FreeSpinFallsNearSolarSystemPeriods)
{
    Planet planet;
    planet.type = rocky;
    planet.mass = earth_mass;
    planet.estimate_rotation();
    EXPECT_NEAR(planet.sidereal_rotational_period / 3600, 23.80, .02);
    planet.type = gas_giant;
    planet.mass = jupiter_mass;
    planet.estimate_rotation();
    EXPECT_NEAR(planet.sidereal_rotational_period / 3600, 10.18, .02);
    planet.type = clearskies;
    planet.estimate_rotation();
    EXPECT_NEAR(planet.sidereal_rotational_period / 3600, 10.18, .02);
    planet.mass = 5.683e29;
    planet.estimate_rotation();
    EXPECT_NEAR(planet.sidereal_rotational_period / 3600, 10.36, .02);
    planet.type = ice_giant;
    planet.mass = 1.024e29;
    planet.estimate_rotation();
    EXPECT_NEAR(planet.sidereal_rotational_period / 3600, 16.66, .02);
}

TEST(PlanetRotationTest, FluidTidesRelaxTowardTheEccentricEquilibrium)
{
    Star host;
    host.mass = solar_mass;
    host.stellar_age = {{"value_gyr", 0}};
    Planet planet;
    planet.type = hot_jupiter;
    planet.mass = jupiter_mass;
    planet.volumetric_mean_radius = jupiter_radius;
    planet.orbit = new Orbit();
    planet.orbit->center = &host;
    planet.orbit->period = 3 * oneday;
    planet.orbit->eccentricity = .2;
    planet.estimate_rotation();
    EXPECT_NEAR(planet.sidereal_rotational_period / 3600, 10.18, .02);
    host.stellar_age["value_gyr"] = .00001;
    planet.estimate_rotation();
    EXPECT_NEAR(planet.sidereal_rotational_period / 3600, 16.05, .02);
    host.stellar_age["value_gyr"] = 5;
    planet.estimate_rotation();
    EXPECT_NEAR(planet.sidereal_rotational_period / oneday, 2.41564, .00002);
    planet.orbit->eccentricity = 0;
    planet.estimate_rotation();
    EXPECT_NEAR(planet.sidereal_rotational_period / oneday, 3, 1e-8);
    planet.tidal_k2_over_q = 0;
    planet.estimate_rotation();
    EXPECT_NEAR(planet.sidereal_rotational_period / 3600, 10.18, .02);
}

TEST(PlanetRotationTest, APlanetRaisesItsMoonsTideWhileTheStarSetsTheAge)
{
    Star host;
    host.mass = solar_mass;
    host.stellar_age = {{"value_gyr", 0}};
    Planet primary;
    primary.mass = 5.683e29;
    primary.orbit = new Orbit();
    primary.orbit->center = &host;
    Moon moon;
    moon.type = icy;
    moon.mass = 1.806e24;
    moon.volumetric_mean_radius = 735000;
    moon.orbit = new Orbit();
    moon.orbit->center = &primary;
    moon.orbit->semimajor_axis = 3560820000;
    moon.orbit->eccentricity = .0284;
    moon.estimate_rotation();
    EXPECT_NEAR(moon.sidereal_rotational_period / 3600, 27.25, .02);
    host.stellar_age["value_gyr"] = 4.5;
    moon.estimate_rotation();
    EXPECT_NEAR(moon.sidereal_rotational_period / oneday, 79.32, .10);
}

TEST(PlanetRotationTest, AFluidPlanetWithoutMassGetsOnlyATidallySettledSpin)
{
    Star host;
    host.mass = solar_mass;
    host.stellar_age = {{"value_gyr", .00001}};
    Planet planet;
    planet.type = gas_giant;
    planet.volumetric_mean_radius = jupiter_radius;
    planet.orbit = new Orbit();
    planet.orbit->center = &host;
    planet.orbit->period = 3 * oneday;
    planet.orbit->eccentricity = .2;
    planet.estimate_rotation();
    EXPECT_DOUBLE_EQ(planet.sidereal_rotational_period, 0);

    host.stellar_age["value_gyr"] = 5;
    planet.estimate_rotation();
    EXPECT_NEAR(planet.sidereal_rotational_period / oneday, 2.41564, .00002);
    EXPECT_DOUBLE_EQ(planet.mass, 0);

    planet.sidereal_rotational_period = 0;
    planet.orbit->period = 365 * oneday;
    planet.estimate_rotation();
    EXPECT_DOUBLE_EQ(planet.sidereal_rotational_period, 0);

    planet.orbit->period = 3 * oneday;
    planet.tidal_k2_over_q = 0;
    planet.estimate_rotation();
    EXPECT_DOUBLE_EQ(planet.sidereal_rotational_period, 0);
}

TEST(PlanetRotationTest, DiffuseGiantDoesNotSpinFasterThanBreakup)
{
    Planet planet;
    planet.type = gas_giant;
    planet.mass = jupiter_mass;
    planet.volumetric_mean_radius = 4 * jupiter_radius;
    planet.estimate_rotation();
    EXPECT_NEAR(planet.sidereal_rotational_period / 3600, 22.92, .05);
}

class MoonLifeScenarioTest : public UniverseFixture
{
protected:
    bool original_randomize = false;
    Planet* giant = nullptr;

    void SetUp() override
    {
        UniverseFixture::SetUp();
        original_randomize = randomize_txgen;
        randomize_txgen = true;
        giant = make_planet(make_star(), "Life scenario parent");
        giant->type = gas_giant;
        giant->mass = jupiter_mass;
        giant->volumetric_mean_radius = jupiter_radius;
        giant->sidereal_rotational_period = 10 * 3600;
        giant->rnd_seed = 1234;
        auto* host = static_cast<Star*>(giant->orbit->center);
        host->distance = 0;
        host->update_location(simnow);
        giant->update_location(simnow);
    }

    void TearDown() override
    {
        wait_for_texture_tasks();
        randomize_txgen = original_randomize;
        delete_the_universe();
        UniverseFixture::TearDown();
    }

    Moon* moon(unsigned int seed = 100)
    {
        auto* body = new Moon;
        strcpy(body->name, "Life scenario moon");
        body->rnd_seed = seed;
        body->type = rocky;
        body->mass = earth_mass;
        body->volumetric_mean_radius = earth_radius;
        body->temperature = 288;
        body->temperature_supplied = true;
        body->has_water = .42;
        body->has_water_supplied = true;
        body->albedo = .3;
        body->orbit = new Orbit;
        body->orbit->center = giant;
        body->orbit->center_name = giant->name;
        body->orbit->semimajor_axis = 10 * giant->volumetric_mean_radius;
        body->orbit->compute_period(body->mass);
        body->sidereal_rotational_period = body->orbit->period;
        body->ensure_atmosphere()->surface_pressure = .1 * oneatm;
        body->atm->pressure_supplied = true;
        body->atm->ensure_composition()->N2_portion = 1;
        body->cenobj = giant->orbit->center;
        append_cel(body);
        body->update_location(simnow);
        return body;
    }
};

TEST_F(MoonLifeScenarioTest, SharedSeedsAreStableAndLeaveTextureRandomStreamsUntouched)
{
    Moon* body = moon();
    giant->randomize();
    body->randomize();
    const auto parent_rng = giant->rng, moon_rng = body->rng;
    const double probability = body->surface_life_probability();
    const bool choice = body->resolve_sim_life();
    ASSERT_TRUE(body->has_sim_life.has_value());
    EXPECT_EQ(giant->rng, parent_rng);
    EXPECT_EQ(body->rng, moon_rng);
    for (int visit = 0; visit < 5; ++visit)
    {
        body->has_sim_life.reset();
        EXPECT_EQ(body->resolve_sim_life(), choice);
        EXPECT_DOUBLE_EQ(body->surface_life_probability(), probability);
    }
    body->rnd_seed = 999;
    EXPECT_DOUBLE_EQ(body->surface_life_probability(), probability);
    giant->rnd_seed = 4321;
    EXPECT_NE(body->surface_life_probability(), probability);
}

TEST_F(MoonLifeScenarioTest, GradientRisesWithDistanceAndShieldingWithIndependentMoonDraws)
{
    Moon* body = moon();
    body->orbit->semimajor_axis = 3 * giant->volumetric_mean_radius;
    const double inner = body->surface_life_probability();
    body->orbit->semimajor_axis = 100 * giant->volumetric_mean_radius;
    const double outer = body->surface_life_probability();
    EXPECT_GT(outer, inner + .5);
    body->orbit->semimajor_axis = 3 * giant->volumetric_mean_radius;
    body->atm->surface_pressure = oneatm;
    EXPECT_GT(body->surface_life_probability(), inner);
    body->atm->surface_pressure = .1 * oneatm;
    int inner_life = 0, outer_life = 0;
    for (unsigned int seed = 1; seed <= 100; ++seed)
    {
        body->rnd_seed = seed;
        body->orbit->semimajor_axis = 3 * giant->volumetric_mean_radius;
        body->has_sim_life.reset();
        inner_life += body->resolve_sim_life();
        body->orbit->semimajor_axis = 100 * giant->volumetric_mean_radius;
        body->has_sim_life.reset();
        outer_life += body->resolve_sim_life();
    }
    EXPECT_GT(inner_life, 0);
    EXPECT_LT(inner_life, 50);
    EXPECT_GT(outer_life, 95);
}

TEST_F(MoonLifeScenarioTest, JsonPreservesBothDecisionsAndOmitsUnsuitableMoons)
{
    Moon* body = moon();
    for (bool choice : {false, true})
    {
        body->has_sim_life = choice;
        const json saved = Serialization::output_record(body->to_json());
        ASSERT_TRUE(saved.contains("has_sim_life"));
        EXPECT_EQ(saved["has_sim_life"], choice);
        Moon restored;
        ASSERT_TRUE(restored.from_json(Serialization::expand_output_record(saved)));
        // Parent links are installed after parsing, so this must also survive without them.
        EXPECT_EQ(restored.to_json()["has_sim_life"], choice);
        json inferred = Serialization::expand_output_record(saved);
        inferred["temperature_supplied"] = false;
        Moon detached;
        ASSERT_TRUE(detached.from_json(inferred));
        EXPECT_EQ(detached.to_json()["has_sim_life"], choice);
        restored.orbit->center = giant;
        EXPECT_EQ(restored.resolve_sim_life(), choice);
    }
    for (double temperature : {100.0, 800.0})
    {
        body->temperature = temperature;
        body->has_sim_life = true;
        EXPECT_FALSE(body->to_json().contains("has_sim_life"));
        EXPECT_FALSE(body->has_sim_life.has_value());
    }
    body->temperature = 288;
    body->has_water = 0;
    EXPECT_FALSE(body->to_json().contains("has_sim_life"));
    body->has_water = .42;
    body->atm->surface_pressure = 0;
    EXPECT_FALSE(body->to_json().contains("has_sim_life"));
    EXPECT_FALSE(giant->to_json().contains("has_sim_life"));
}

TEST_F(MoonLifeScenarioTest, ManualChoicesSurviveSeedChangesWhenRandomizeIsOff)
{
    Moon* body = moon();
    randomize_txgen = false;
    EXPECT_TRUE(body->resolve_sim_life(true));
    body->has_sim_life = false;
    for (unsigned int seed = 1; seed <= 30; ++seed)
    {
        body->rnd_seed = seed;
        EXPECT_FALSE(body->resolve_sim_life(true));
        EXPECT_EQ(body->to_json()["has_sim_life"], false);
    }
    randomize_txgen = true;
    body->orbit->semimajor_axis = 100 * giant->volumetric_mean_radius;
    bool randomized = false;
    for (unsigned int seed = 1; seed <= 30 && !randomized; ++seed)
    {
        body->rnd_seed = seed;
        randomized = body->resolve_sim_life(true);
    }
    EXPECT_TRUE(randomized);
}

TEST_F(MoonLifeScenarioTest, UncertaintyAnnotationsRetainTheSuppliedDecision)
{
    Moon* body = moon();
    json saved = body->to_json();
    for (const auto& entry : {std::make_pair("false?", false), std::make_pair("true?", true),
        std::make_pair("0?", false), std::make_pair("1?", true)})
    {
        saved["has_sim_life"] = entry.first;
        Moon restored;
        ASSERT_TRUE(restored.from_json(saved));
        ASSERT_TRUE(restored.has_sim_life.has_value());
        EXPECT_EQ(*restored.has_sim_life, entry.second);
        EXPECT_EQ(restored.to_json()["has_sim_life"], entry.second);
    }
    saved["has_sim_life"] = "?";
    Moon restored;
    ASSERT_TRUE(restored.from_json(saved));
    EXPECT_FALSE(restored.has_sim_life.has_value());
}

TEST_F(MoonLifeScenarioTest, BarrenMoonsSuppressVegetationWithoutChangingTerrain)
{
    randomize_txgen = false;
    std::vector<float> elevations;
    int living_pixels = 0;
    for (bool choice : {true, false})
    {
        Moon* body = moon();
        body->has_sim_life = choice;
        body->preserve_loaded_parameters = true;
        body->fictitious_map_height = 32;
        body->vegetation_r = 50;
        body->vegetation_g = 180;
        body->vegetation_b = 30;
        body->veg_min_temp = 265;
        body->veg_max_temp = 330;
        body->surf_map = new Map(body);
        body->surf_map->generate_rocky_map(body);
        ASSERT_TRUE(body->surf_map->is_complete());
        EXPECT_EQ(body->has_sim_life, choice);
        int plants = 0;
        for (unsigned long row = 0; row < 32; ++row)
            for (unsigned long column = 0; column < 64; ++column)
                plants += body->surf_map->material_at(half_pi - (row + .5) * _pi / 32,
                    -_pi + (column + .5) * 2 * _pi / 64) == SurfaceMaterial::vegetation;
        std::vector<float> bump(32 * 64);
        body->surf_map->export_bump(bump.data());
        if (choice)
        {
            living_pixels = plants;
            elevations = bump;
        }
        else
        {
            EXPECT_EQ(plants, 0);
            EXPECT_EQ(bump, elevations);
        }
        EXPECT_EQ(body->to_json()["has_sim_life"], choice);
    }
    EXPECT_GT(living_pixels, 0);
}

TEST_F(MoonLifeScenarioTest, StellarAgeGatesTexturesAndTreesWhilePreservingTerrain)
{
    randomize_txgen = false;
    auto* host = static_cast<Star*>(giant->orbit->center);
    std::vector<float> elevations;
    std::vector<int> colored_pixels;
    for (double duration : {.5, 1.5, 6.0})
    {
        host->stellar_age = {{"value_gyr", 8}, {"luminosity_class_duration_gyr", duration}};
        Moon* body = moon();
        body->user_added = true;
        body->has_sim_life = true;
        body->preserve_loaded_parameters = true;
        body->fictitious_map_height = 32;
        body->vegetation_r = 50;
        body->vegetation_g = 180;
        body->vegetation_b = 30;
        body->veg_min_temp = 265;
        body->veg_max_temp = 330;
        body->surf_map = new Map(body);
        body->surf_map->generate_rocky_map(body);
        ASSERT_TRUE(body->surf_map->is_complete());
        SurfaceBiomes field(body->texture_seed());
        SurfaceSampler surface(body, body->surf_map, field, earth_radius, 0);
        int colored = 0, tree_sites = 0;
        for (int row = 0; row < 32; ++row)
        {
            for (int column = 0; column < 64; ++column)
            {
                const double latitude = half_pi - (row + .5) * _pi / 32;
                const double longitude = -_pi + (column + .5) * 2 * _pi / 64;
                colored += body->surf_map->material_at(latitude, longitude) == SurfaceMaterial::vegetation;
                tree_sites += surface.tree_site_at(latitude, longitude);
            }
        }
        colored_pixels.push_back(colored);
        if (duration < 2.5) EXPECT_EQ(tree_sites, 0);
        else EXPECT_GT(tree_sites, 0);
        std::vector<float> bump(32 * 64);
        body->surf_map->export_bump(bump.data());
        if (elevations.empty()) elevations = bump;
        else EXPECT_EQ(elevations, bump);
    }
    EXPECT_EQ(colored_pixels[0], 0);
    EXPECT_GT(colored_pixels[1], 0);
    EXPECT_GT(colored_pixels[2], colored_pixels[1]);
}

TEST(TidalHeatingModelTest, IoScaleMatchesTheSynchronousSmallEccentricityLimit)
{
    const double parent = 1.89813e27, radius = 1821600, axis = 421700000;
    const double motion = 2 * _pi / (1.769137786 * oneday), eccentricity = .0041;
    const double flux = tidal_surface_heat_flux(parent, radius, axis, eccentricity, motion, motion, .015);
    const double reference = 10.5 * .015 * (G * 1000) * parent * parent * std::pow(radius, 3)
        * motion * eccentricity * eccentricity / (4 * _pi * std::pow(axis, 6));
    EXPECT_NEAR(flux, reference, reference * .001);
    EXPECT_GT(flux, 2);
    EXPECT_LT(flux, 2.5);
    EXPECT_DOUBLE_EQ(tidal_surface_heat_flux(parent, radius, axis, 0, motion, motion, .015), 0);
    EXPECT_GT(tidal_surface_heat_flux(parent, radius, axis, 0, motion, motion * 2, .015), 0);
    EXPECT_DOUBLE_EQ(tidal_surface_heat_flux(parent, radius, axis, eccentricity, motion, motion, 0), 0);
    EXPECT_DOUBLE_EQ(tidal_surface_heat_flux(parent, radius, axis, 1, motion, motion, .015), 0);
    EXPECT_GT(tidal_surface_heat_flux(parent, radius, axis, .6, motion, motion, .015), flux * 10000);
    EXPECT_GT(tidal_surface_heat_flux(parent, radius, axis, eccentricity, motion, 0, .015), 0);
}

TEST(TidalHeatingModelTest, EjectaFootprintsCrossTheSeamAndCoverEachPolarTexelOnce)
{
    constexpr int w = 128, h = 64;
    for (Point center : {Point(1,0,0), Point(0,0,1)})
    {
        std::array<int, w*h> hits{};
        volcanism::visit_cap(center, .14, w, h, [&](size_t i, Point) { ++hits[i]; });
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
            {
                const double colatitude = _pi * y / h, longitude = 2 * _pi * x / w;
                const double cosine = center.x * std::sin(colatitude) * std::cos(longitude)
                    + center.z * std::cos(colatitude);
                EXPECT_EQ(hits[y*w+x], cosine >= std::cos(.14));
            }
    }
}

TEST(TidalHeatingModelTest, FloodBasaltPondsBelowARidgeAndCrossesTheMapSeam)
{
    using namespace volcanism;
    const Vent vent{Frame(Point(std::cos(.035), -std::sin(.035), 0)),
        .035, 4200, .65, .22, 4.8, 0, .6, .012, 0, false, true};
    constexpr int rows = 128, cols = 2 * rows;
    const auto units = flood_provinces({vent}, rows, earth_radius, 100,
        [](Point p) { return p.y > .045 ? 8000.0 : 0.; }, [](Point) { return .5; });
    size_t east = 0, west = 0;
    for (int y = 0; y < rows; ++y)
        for (int x = 0; x < cols; ++x)
        {
            if (units[y*cols+x].opacity == 0) continue;
            const double latitude = half_pi - (y+.5) * _pi / rows;
            const double longitude = (x+.5) * _pi / rows;
            EXPECT_LE(std::cos(latitude) * std::sin(longitude), .045);
            if (x < rows) ++east;
            else ++west;
        }
    EXPECT_GT(east, 0u);
    EXPECT_GT(west, 0u);
}

TEST(TidalHeatingModelTest, OldFlowFieldsHaveBroadMixedMarginsAroundDarkInteriors)
{
    using namespace volcanism;
    const Vent vent{Frame(Point(1,0,0)), .02, 3000, .6, .2, 5, .4, .7, 0, 0, false, true};
    const auto field = flood_provinces({vent}, 256, earth_radius, 100,
        [](Point) { return 0.; }, [](Point) { return .5; });
    int mixed = 0, interior = 0;
    for (const auto& cell : field)
    {
        if (cell.opacity > .06 && cell.opacity < .50) ++mixed;
        if (cell.opacity > .60) ++interior;
    }
    EXPECT_GT(interior, 10);
    EXPECT_GT(mixed, interior / 2);
}

TEST(TidalHeatingModelTest, OppositeTerrainSlopesReverseLavaRunout)
{
    using namespace volcanism;
    const Vent vent{Frame(Point(1,0,0)), .035, 4200, .65, .22, .8, 1.1, .6, .012, 0};
    for (double sign : {-1., 1.})
    {
        int segments = 0;
        const auto height = [sign](Point p) { return sign * p.y * 20000; };
        route_flows(vent, earth_radius, height, [&](Point a, Point b, double width, double, int)
        {
            EXPECT_LT(sign * b.y, sign * a.y);
            EXPECT_GT(width, 0);
            ++segments;
        });
        EXPECT_GT(segments, 10);
    }
    int flat_segments = 0;
    route_flows(vent, earth_radius, [](Point) { return 250.; },
        [&](Point, Point, double, double, int) { ++flat_segments; });
    EXPECT_EQ(flat_segments, 0);
}

TEST(TidalHeatingModelTest, SulfurDioxideFalloutTracksCondensationAndInventory)
{
    EXPECT_TRUE(volcanism::retains_so2_frost(108, .001));
    EXPECT_FALSE(volcanism::retains_so2_frost(145, .001));
    EXPECT_FALSE(volcanism::retains_so2_frost(108, 0));
    EXPECT_FALSE(volcanism::retains_so2_frost(490, .001));
}

TEST(TidalHeatingModelTest, GravityContractsBallisticDepositsOnTheSameVentPopulation)
{
    using namespace volcanism;
    const auto moon = make_vents(41, earth_radius, 2, .8, 0);
    const auto planet = make_vents(41, earth_radius, 10, .8, 0);
    const auto air = make_vents(41, earth_radius, 10, .8, oneatm);
    ASSERT_EQ(moon.size(), planet.size());
    ASSERT_EQ(air.size(), planet.size());
    int counted = 0;
    for (size_t i = 0; i < moon.size(); ++i)
    {
        EXPECT_DOUBLE_EQ(air[i].fallout, 0);
        EXPECT_NEAR(moon[i].fallout, 5 * planet[i].fallout, 1e-10);
        if (moon[i].fallout > 0) ++counted;
    }
    EXPECT_GT(counted, 10);
}

class TidalHeatingTest : public UniverseFixture {};

TEST_F(TidalHeatingTest, MoonUsesItsPlanetAndAddsFluxBeforeAtmosphericWarming)
{
    auto* sun = make_star();
    auto* parent = make_planet(sun, "Giant", 5.2 * AU);
    parent->mass = 1.89813e30;
    Moon moon;
    moon.type = rocky;
    moon.mass = 8.9319e25;
    moon.volumetric_mean_radius = 1821600;
    moon.albedo = .3;
    moon.orbit = new Orbit();
    moon.orbit->center = parent;
    moon.orbit->semimajor_axis = 421700000;
    moon.orbit->period = 1.769137786 * oneday;
    moon.orbit->eccentricity = .0041;
    moon.sidereal_rotational_period = moon.orbit->period;
    moon.tidal_k2_over_q = .015;
    moon.ensure_atmosphere()->surface_pressure = 0;
    moon.atm->pressure_supplied = true;
    const double stellar = moon.equilibrium_temperature();
    const double heat = moon.tidal_heat_flux();
    EXPECT_NEAR(heat, 2.2384, .003);
    const double warm = moon.estimate_surface_temperature();
    EXPECT_GT(warm, stellar);
    EXPECT_NEAR(std::pow(warm, 4) - std::pow(stellar, 4), heat / STEFAN_BOLTZMANN, .01);
    EXPECT_DOUBLE_EQ(moon.equilibrium_temperature(), stellar);
    moon.tidal_k2_over_q = 0;
    EXPECT_NEAR(moon.estimate_surface_temperature(), stellar, 1e-9);
    moon.tidal_k2_over_q = .015;
    EXPECT_NEAR(moon.estimate_surface_temperature(), warm, 1e-9);
    moon.temperature = 180;
    moon.temperature_supplied = true;
    EXPECT_DOUBLE_EQ(moon.estimate_surface_temperature(), 180);
}

TEST_F(TidalHeatingTest, GeneratedRockyWorldUsesHeatForTallShieldsAndWideLavaFlows)
{
    auto* host = make_star("Test primary", .2 * solar_mass);
    auto* world = make_planet(host, "Uncatalogued rocky world", .018 * AU);
    world->orbit->eccentricity = .015;
    world->sidereal_rotational_period = world->orbit->period;
    world->ensure_atmosphere()->surface_pressure = 0;
    world->atm->pressure_supplied = true;
    world->has_water = 0;
    world->has_water_supplied = true;
    world->BV_color = .9;
    world->rnd_seed = 42;
    world->fictitious_map_height = 192;
    world->preserve_loaded_parameters = true;
    ASSERT_TRUE(world->surface_geology.is_null());
    ASSERT_GT(world->tidal_heat_flux(), 10);

    const auto volcanic_coverage = [](const Map& map)
    {
        const auto width = map.get_width(), height = map.get_height();
        std::vector<unsigned char> rgba(4 * width * height);
        map.export_rgba(rgba.data());
        double area = 0, dark = 0, hot = 0;
        for (size_t row = 0; row < height; ++row)
        {
            const double weight = std::sin(_pi * (row + .5) / height);
            for (size_t col = 0; col < width; ++col)
            {
                const auto* pixel = &rgba[4 * (row * width + col)];
                area += weight;
                if (std::max({pixel[0], pixel[1], pixel[2]}) < 65) dark += weight;
                if (pixel[0] > 185 && pixel[1] > 65 && pixel[2] < 65) hot += weight;
            }
        }
        return std::pair(dark / area, hot / area);
    };

    load_textures(world);
    ASSERT_NE(world->surf_map, nullptr);
    ASSERT_TRUE(world->surf_map->is_complete());
    const auto [active_dark, active_hot] = volcanic_coverage(*world->surf_map);
    const double active_peak = world->surf_map->bump_elevation_range()[1];
    EXPECT_GT(active_hot, 0);
    EXPECT_LT(active_hot, .005);

    world->tidal_k2_over_q = 0;
    world->mark_all_maps_for_regen(true);
    load_textures(world);
    ASSERT_NE(world->surf_map, nullptr);
    ASSERT_TRUE(world->surf_map->is_complete());
    const auto [quiet_dark, quiet_hot] = volcanic_coverage(*world->surf_map);
    const double quiet_peak = world->surf_map->bump_elevation_range()[1];
    EXPECT_GT(active_peak - quiet_peak, 2500);
    EXPECT_GT(active_dark - quiet_dark, .01);
    EXPECT_EQ(quiet_hot, 0);
}

TEST_F(TidalHeatingTest, DissipationInputsRetainEstimatesAndExplicitZeroAcrossJson)
{
    auto* world = make_planet(make_star(), "Warm orbit", .02 * AU);
    world->orbit->eccentricity = .1;
    json record = world->to_json();
    record["tidal_k2_over_q"] = "0.015?";
    Planet restored;
    ASSERT_TRUE(restored.from_json(record));
    restored.orbit->center = world->orbit->center;
    EXPECT_DOUBLE_EQ(restored.tidal_k2_over_q, .015);
    EXPECT_GT(restored.tidal_heat_flux(), 0);
    EXPECT_DOUBLE_EQ(restored.to_json()["tidal_k2_over_q"], .015);
    record["tidal_k2_over_q"] = "0?";
    ASSERT_TRUE(restored.from_json(record));
    restored.orbit->center = world->orbit->center;
    EXPECT_DOUBLE_EQ(restored.tidal_heat_flux(), 0);
    EXPECT_DOUBLE_EQ(restored.to_json()["tidal_k2_over_q"], 0);
    record.erase("tidal_k2_over_q");
    ASSERT_TRUE(restored.from_json(record));
    restored.orbit->center = world->orbit->center;
    EXPECT_TRUE(std::isnan(restored.tidal_k2_over_q));
    EXPECT_GT(restored.tidal_heat_flux(), 0);
}

TEST(TidalHeatingModelTest, InternalHeatSurvivesDarknessAndSeasonalFluxChanges)
{
    LocalClimate climate;
    climate.mean_k = 100;
    climate.contrast_k = climate.regional_k = climate.dry_belt_k = climate.lapse_k_m = 0;
    climate.stellar_locked = true;
    climate.redistribution = 0;
    climate.internal_flux_fraction = .25;
    const double night = climate.temperature(1, 0, 0, 0, false);
    EXPECT_NEAR(night, 100 * std::pow(.25, .25), 1e-10);
    climate.current_conditions = true;
    climate.land_seasonal_flux.fill(.01);
    EXPECT_NEAR(climate.temperature(1, 0, 0, 0, false, false), night, 1e-10);
    climate.land_seasonal_flux.fill(100);
    EXPECT_NEAR(climate.temperature(1, 0, 0, 0, false, false), night, 1e-10);
}

TEST(TidalHeatingModelTest, IceEnergyBalanceCountsInternalHeatOnce)
{
    IceColumn column;
    column.basal_flux = 20;
    ThermalOrbit orbit;
    orbit.period = oneyear;
    IceSeason season(column, orbit, 290, 0, 200, 3, 1, 1, false, false, 0, 20.0 / 220);
    const auto forcing = season.forcing(8, 0, 0);
    const auto state = column.state(column.initial_energy(290), forcing);
    EXPECT_NEAR(state.net_flux, 0, 1e-10);
    EXPECT_DOUBLE_EQ(state.temperature, 290);
}

TEST_F(TidalHeatingTest, InternalHeatWarmsAStarlessMoonAndStellarTidesStaySmallAtEarth)
{
    auto* sun = make_star();
    auto* earth = make_planet(sun);
    earth->sidereal_rotational_period = oneday;
    EXPECT_GT(earth->tidal_heat_flux(), 0);
    EXPECT_LT(earth->tidal_heat_flux(), .001);
    Planet parent;
    parent.mass = 1.89813e30;
    Planet moon;
    moon.type = rocky;
    moon.mass = 8.9319e25;
    moon.volumetric_mean_radius = 1821600;
    moon.orbit = new Orbit();
    moon.orbit->center = &parent;
    moon.orbit->semimajor_axis = 421700000;
    moon.orbit->period = 1.769137786 * oneday;
    moon.orbit->eccentricity = .0041;
    moon.sidereal_rotational_period = moon.orbit->period;
    moon.tidal_k2_over_q = .015;
    moon.ensure_atmosphere()->surface_pressure = 0;
    moon.atm->pressure_supplied = true;
    EXPECT_DOUBLE_EQ(moon.equilibrium_temperature(), 0);
    const double temperature = moon.estimate_surface_temperature();
    EXPECT_GT(temperature, 70);
    EXPECT_LT(temperature, 90);
    const auto climate = moon.local_climate();
    EXPECT_DOUBLE_EQ(climate.internal_flux_fraction, 1);
    EXPECT_NEAR(climate.temperature(1, 0, 0, 0), temperature, 1e-10);
    EXPECT_NEAR(climate.temperature(0, 0, 1, 0), temperature, 1e-10);
}

TEST(OceanChemistryTest, SuppliedFreshWaterAndEarthFallbackRemainDistinct)
{
    const auto earth = estimate_ocean_chemistry(nullptr, NAN);
    EXPECT_DOUBLE_EQ(earth.at("salinity_g_kg"), 35);
    EXPECT_NEAR(seawater_freezing_k(35), 271.23, .1);
    EXPECT_DOUBLE_EQ(seawater_freezing_k(0), 273.15);
    EXPECT_LT(seawater_freezing_k(35, 2e6), seawater_freezing_k(35));
    const auto fresh = estimate_ocean_chemistry(nullptr, NAN, 0);
    EXPECT_DOUBLE_EQ(fresh.at("salinity_g_kg"), 0);
    EXPECT_FALSE(fresh.at("estimated"));
}

TEST(OceanChemistryTest, MeasuredElementsOutrankProxiesAndWaterDilutesRetainedSalt)
{
    json bundles = {{"Example", {{"elements", {
        {"Mg", {{"dex", .3}, {"ratio", "[Mg/H]"}}},
        {"S", {{"dex", .3}, {"ratio", "[S/H]"}}}}}}}};
    const auto estimated = estimate_ocean_chemistry(bundles, 0);
    EXPECT_EQ(estimated.at("Na_proxy"), "Mg");
    EXPECT_EQ(estimated.at("Cl_proxy"), "S");
    EXPECT_GT(estimated.at("salinity_g_kg").get<double>(), 35);
    EXPECT_LT(estimate_ocean_chemistry(bundles, 0, NAN, 2).at("salinity_g_kg").get<double>(), estimated.at("salinity_g_kg").get<double>());
    bundles["Example"]["elements"]["Na"] = {{"dex", "0?"}, {"ratio", "[Na/H]"}};
    bundles["Example"]["elements"]["Cl"] = {{"dex", 0}, {"ratio", "[Cl/H]"}};
    const auto measured = estimate_ocean_chemistry(bundles, 0);
    EXPECT_EQ(measured.at("Na_proxy"), "Na"); EXPECT_EQ(measured.at("Cl_proxy"), "Cl");
    EXPECT_NEAR(measured.at("salinity_g_kg").get<double>(), 35, 1e-10);
}

TEST(OceanChemistryTest, IceRespondsGraduallyAndBrinesRetainLiquidBelowBulkFreezing)
{
    EXPECT_NEAR(surface_ice_step(0, 290, 35, oneatm, -1, true), 0, 1e-4);
    EXPECT_NEAR(surface_ice_step(0, 250, 35, oneatm, -1, true), 1, 1e-4);
    const double brine_ice = surface_ice_step(0, 268, 35, oneatm, -1, true);
    EXPECT_GT(brine_ice, .1); EXPECT_LT(brine_ice, .99);
    const double growing = surface_ice_step(0, 260, 35, oneatm, 3600, true);
    EXPECT_GT(growing, 0); EXPECT_LT(growing, .1);
    const double melting = surface_ice_step(1, 290, 35, oneatm, 3600, true);
    EXPECT_GT(melting, .9); EXPECT_LT(melting, 1);
    EXPECT_NEAR(surface_ice_step(.8, 290, 35, oneatm, -3600, true), 0, 1e-4);
}

class OceanPersistenceTest : public UniverseFixture {};

TEST_F(OceanPersistenceTest, UniverseRecordsDiscardSurfaceThermalHistory)
{
    Planet* world = make_planet(make_star());
    auto* map = new WaterPhaseTestMap();
    world->surf_map = map;
    ASSERT_TRUE(publish_water_phase(*map, uniform_phase_climate(250), 100));
    json saved = world->to_json();
    EXPECT_FALSE(saved.contains("surface_phase_state"));
    saved["surface_phase_state"] = map->water_phase_to_json();
    Planet restored;
    ASSERT_TRUE(restored.from_json(saved));
    EXPECT_FALSE(restored.to_json().contains("surface_phase_state"));
    EXPECT_TRUE(!restored.surf_map || !restored.surf_map->phase_state());
}

TEST_F(OceanPersistenceTest, SuppliedZeroAndUncertainSalinitySurvivePlanetSerialization)
{
    Planet* world = make_planet(make_star());
    world->has_water = .5;
    world->ensure_atmosphere()->surface_pressure = oneatm;
    world->ocean_salinity_g_kg = 0;
    const json saved = world->to_json();
    ASSERT_TRUE(saved.contains("ocean_salinity_g_kg"));
    Planet restored;
    ASSERT_TRUE(restored.from_json(saved));
    EXPECT_DOUBLE_EQ(restored.ocean_salinity_g_kg, 0);
    EXPECT_DOUBLE_EQ(restored.ocean_chemistry().at("salinity_g_kg"), 0);
    json uncertain = saved;
    uncertain["ocean_salinity_g_kg"] = "35?";
    ASSERT_TRUE(restored.from_json(uncertain));
    EXPECT_DOUBLE_EQ(restored.ocean_salinity_g_kg, 35);
    EXPECT_NEAR(restored.ocean_chemistry().at("freezing_k").get<double>(), 271.23, .1);
}

TEST_F(OceanPersistenceTest, PlanetClimateDrivesFreezingAndRuntimeToggleStopsUpdates)
{
    struct Restore
    {
        bool enabled = dynamic_surface_ice;
        double epoch = simnow;
        ~Restore() { dynamic_surface_ice = enabled; simnow = epoch; }
    } restore;
    dynamic_surface_ice = true;
    Planet* world = make_planet(make_star());
    world->has_water = 1;
    world->temperature = 250;
    world->temperature_supplied = true;
    world->ensure_atmosphere()->surface_pressure = oneatm;
    world->surf_map = new WaterPhaseTestMap();
    for (int i = 0; i < 8000 && !world->surf_map->water_phase_revision(); ++i)
    {
        world->update_surface_phase(.3, .3);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_GT(world->surf_map->water_phase_revision(), 0u);
    ASSERT_TRUE(world->surf_map->phase_state());
    EXPECT_TRUE(world->surf_map->phase_state()->continuous_clock);
    const auto revision = world->surf_map->water_phase_revision();
    dynamic_surface_ice = false;
    simnow += 864000;
    world->temperature = 290;
    world->update_surface_phase(.3, .3);
    EXPECT_EQ(world->surf_map->water_phase_revision(), revision);
}

TEST_F(OceanPersistenceTest, RegisteredWorldContinuesUpdatingWithoutAnotherViewCall)
{
    const bool original = dynamic_surface_ice;
    dynamic_surface_ice = true;
    Planet* world = make_planet(make_star());
    world->has_water = 1; world->temperature = 250; world->temperature_supplied = true;
    world->ensure_atmosphere()->surface_pressure = oneatm;
    world->surf_map = new WaterPhaseTestMap(256, 128);
    world->update_surface_phase(.3, .3);
    for (int frame = 0; frame < 8000; ++frame)
    {
        Planet::update_surface_phases();
        if (world->surf_map->surface_pixel(0, 0).second == SurfaceMaterial::ice
            && world->surf_map->surface_pixel(255, 127).second == SurfaceMaterial::ice) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(world->surf_map->surface_pixel(0, 0).second, SurfaceMaterial::ice);
    EXPECT_EQ(world->surf_map->surface_pixel(255, 127).second, SurfaceMaterial::ice);
    dynamic_surface_ice = original;
}

TEST_F(OceanPersistenceTest, SmallExplicitSeeksRefreshClimateWhileContinuousTimeRetainsInertia)
{
    struct Restore
    {
        bool enabled = dynamic_surface_ice;
        double epoch = simnow;
        ~Restore() { dynamic_surface_ice = enabled; simnow = epoch; }
    } restore;
    dynamic_surface_ice = true;
    Planet* world = make_planet(make_star());
    world->has_water = 1; world->temperature = 250; world->temperature_supplied = true;
    world->ensure_atmosphere()->surface_pressure = oneatm;
    world->surf_map = new WaterPhaseTestMap();
    for (int frame = 0; frame < 2000; ++frame)
    {
        world->update_surface_phase(.3, .3);
        if (world->surf_map->phase_state() && world->surf_map->phase_state()->tiles.size() == 16
            && !world->surf_map->phase_state()->pending) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    auto phase = world->surf_map->phase_state();
    ASSERT_TRUE(phase);
    ASSERT_EQ(phase->tiles.size(), 16u);
    const uint64_t key = phase->tiles.begin()->first;
    const double initial_energy = phase->tiles.at(key).pixels.front().energy;
    ASSERT_TRUE(std::isfinite(initial_energy));
    world->temperature = 290;
    phase->prepared = {};
    simnow += 60;
    for (int frame = 0; frame < 2000; ++frame)
    {
        world->update_surface_phase(.3, .3);
        if (phase->tiles.at(key).epoch == simnow) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_GT(phase->tiles.at(key).pixels.front().ice, .9);
    EXPECT_GT(phase->tiles.at(key).pixels.front().energy, initial_energy);
    const uint64_t timeline = phase->timeline;
    surface_phase_clock.fetch_add(1);
    simnow += 60;
    for (int frame = 0; frame < 2000; ++frame)
    {
        world->update_surface_phase(.3, .3);
        if (!phase->pending && !phase->catching_up) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_GT(phase->timeline, timeline);
    const auto& updated = phase->tiles.at(key);
    EXPECT_EQ(world->surf_map->surface_pixel(updated.rect.x, updated.rect.y).second, SurfaceMaterial::water);
    EXPECT_NEAR(phase->tiles.at(key).pixels.front().ice, 0, 1e-5);
}

TEST(VegetationClimateTest, TemperatureAdaptationIsPartialRepeatableAndVaried)
{
    for (unsigned int seed = 0; seed < 100; ++seed)
    {
        LocalClimate climate;
        climate.contrast_k = climate.regional_k = climate.dry_belt_k = climate.lapse_k_m = 0;
        climate.mean_k = 250;
        std::mt19937 cold_random(seed), hot_random(seed), repeat_random(seed);
        const auto cold = vegetation_temperature_range(cold_random, climate, 0);
        EXPECT_EQ(cold, vegetation_temperature_range(repeat_random, climate, 0));
        climate.mean_k = 330;
        const auto hot = vegetation_temperature_range(hot_random, climate, 0);
        const double shift = (hot.first + hot.second - cold.first - cold.second) * .5;
        EXPECT_GT(shift, 40);
        EXPECT_LT(shift, 70);
        EXPECT_LT(cold.first, water_freezing);
        EXPECT_GT(hot.second, 310);
        EXPECT_GT(cold.second, cold.first);
    }
    LocalClimate climate;
    std::mt19937 first(1), second(2);
    EXPECT_NE(vegetation_temperature_range(first, climate, 4000),
        vegetation_temperature_range(second, climate, 4000));
}

TEST(VegetationClimateTest, RegionalRangeAndUplandsAffectAdaptationWithinOrganicBounds)
{
    LocalClimate uniform;
    uniform.contrast_k = uniform.regional_k = uniform.dry_belt_k = 0;
    LocalClimate varied = uniform;
    varied.contrast_k = 90;
    for (unsigned int seed = 0; seed < 100; ++seed)
    {
        std::mt19937 first(seed), second(seed), third(seed);
        const auto narrow = vegetation_temperature_range(first, uniform, 0);
        const auto wide = vegetation_temperature_range(second, varied, 0);
        const auto uplands = vegetation_temperature_range(third, uniform, 4000);
        EXPECT_GT(wide.second - wide.first, narrow.second - narrow.first);
        EXPECT_LT(uplands.first, narrow.first);
        for (double temperature : {2.7, 150.0, 250.0, 288.0, 420.0, 800.0})
        {
            varied.mean_k = temperature;
            const auto range = vegetation_temperature_range(first, varied, 4000);
            EXPECT_GE(range.first, ORGANIC_LIFE_MIN_TEMP_K);
            EXPECT_LE(range.second, ORGANIC_LIFE_MAX_TEMP_K);
            EXPECT_LE(range.first, range.second);
        }
        varied.mean_k = uniform.mean_k;
    }
    EXPECT_TRUE(vegetation_temperature_suitable(250, 240, 290));
    EXPECT_TRUE(vegetation_temperature_suitable(420, 400, 440));
    EXPECT_FALSE(vegetation_temperature_suitable(ORGANIC_LIFE_MIN_TEMP_K - 1, 0, 1000));
    EXPECT_FALSE(vegetation_temperature_suitable(ORGANIC_LIFE_MAX_TEMP_K + 1, 0, 1000));
    EXPECT_FALSE(vegetation_temperature_suitable(288, 310, 278));
    EXPECT_FALSE(vegetation_temperature_suitable(288, 288, 288));
}

TEST(VegetationClimateTest, PlanetTolerancesAreIndependentAndRestoreLegacyDefaults)
{
    Planet original, other, restored;
    original.veg_min_temp = 235;
    original.veg_max_temp = 430;
    ASSERT_TRUE(restored.from_json(original.to_json()));
    EXPECT_DOUBLE_EQ(restored.veg_min_temp, original.veg_min_temp);
    EXPECT_DOUBLE_EQ(restored.veg_max_temp, original.veg_max_temp);
    EXPECT_DOUBLE_EQ(other.veg_min_temp, 278);
    EXPECT_DOUBLE_EQ(other.veg_max_temp, 310);
    json legacy = original.to_json();
    legacy.erase("veg_min_temp");
    legacy.erase("veg_max_temp");
    ASSERT_TRUE(restored.from_json(legacy));
    EXPECT_DOUBLE_EQ(restored.veg_min_temp, 278);
    EXPECT_DOUBLE_EQ(restored.veg_max_temp, 310);
}

TEST(BondAlbedoCacheTest, InputsAndDatasetChangesRetainInterpolation)
{
    struct RestoreDataset
    {
        std::vector<LocalPatchPoint> source = dataset_bond_albedines;
        ~RestoreDataset() { dataset_bond_albedines = std::move(source); }
    } restore;
    dataset_bond_albedines =
    {
        {0.3, 0.2, 0.2, 0, 0, 0, 0},
        {0.4, 0.2, 0.3, 0, 0, 0, 0},
        {0.4, 0.3, 0.4, 0, 0, 0, 0}
    };
    Planet planet;
    planet.BV_color = 0.3;
    planet.albedo = 0.2;
    EXPECT_NEAR(planet.estimate_bond_albedo(), 0.2, 1e-14);
    planet.BV_color = 0.4;
    EXPECT_NEAR(planet.estimate_bond_albedo(), 0.3, 1e-14);
    planet.albedo = 0.3;
    EXPECT_NEAR(planet.estimate_bond_albedo(), 0.4, 1e-14);
    planet.BV_color = 0.3;
    planet.albedo = 0.2;
    dataset_bond_albedines[0].c = 0.6;
    EXPECT_NEAR(planet.estimate_bond_albedo(), 0.6, 1e-14);
    dataset_bond_albedines[0].c = 0.2;
    EXPECT_NEAR(planet.estimate_bond_albedo(), 0.2, 1e-14);
    dataset_bond_albedines.push_back({1.3, 0.7, 0.11, 0, 0, 0, 0});
    planet.BV_color = 1.3;
    planet.albedo = 0.7;
    EXPECT_NEAR(planet.estimate_bond_albedo(), 0.11, 1e-14);
    dataset_bond_albedines.pop_back();
    EXPECT_GT(planet.estimate_bond_albedo(), 0.4);
    dataset_bond_albedines = restore.source;
    planet.BV_color = restore.source.front().a;
    planet.albedo = restore.source.front().b;
    EXPECT_NEAR(planet.estimate_bond_albedo(), restore.source.front().c, 1e-14);
}

TEST(BondAlbedoCacheTest, RepeatedAndDistinctQueriesMatchFreshModelExactly)
{
    Planet planet;
    for (int pass = 0; pass < 2; ++pass)
    {
        for (int index = 0; index < 1024; ++index)
        {
            planet.BV_color = double(index%127)/127*2-0.3;
            planet.albedo = double((index*37)%113)/113;
            LocalPatchPredictor reference;
            reference.load_data(dataset_bond_albedines);
            const double expected = fmax(0, fmin(1, reference.predict(planet.BV_color, planet.albedo)));
            EXPECT_DOUBLE_EQ(planet.estimate_bond_albedo(), expected) << index;
            EXPECT_DOUBLE_EQ(planet.estimate_bond_albedo(), expected) << index;
        }
    }
    for (double value : {0.0, -0.0, std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::quiet_NaN()})
    {
        planet.BV_color = value;
        LocalPatchPredictor reference;
        reference.load_data(dataset_bond_albedines);
        EXPECT_DOUBLE_EQ(planet.estimate_bond_albedo(),
            fmax(0, fmin(1, reference.predict(planet.BV_color, planet.albedo))));
    }
}

TEST(CosmicShoreTest, EscapeVelocityUsesStoredGramsAndMeters)
{
    Planet planet;
    planet.mass = earth_mass;
    planet.volumetric_mean_radius = earth_radius;
    EXPECT_NEAR(CosmicShore::calculate_escape_velocity(planet), 11186, 5);
    planet.mass = 0;
    EXPECT_TRUE(std::isnan(CosmicShore::calculate_escape_velocity(planet)));
}

class PlanetClassificationEvidenceTest : public UniverseFixture
{
protected:
    void TearDown() override
    {
        delete_the_universe();
        UniverseFixture::TearDown();
    }
};

TEST_F(PlanetClassificationEvidenceTest, ElementRatiosAllocateOxygenAndChangeInventoriesWithoutAnIronShortcut)
{
    Star* host = make_star();
    host->metallicity = 0;
    host->metallicity_ratio = MetallicityRatio::FeH;
    json elements = json::object();
    for (const char* element : {"Fe", "Mg", "Si", "C", "O"})
        elements[element] = {{"dex", 0}, {"ratio", "[" + std::string(element) + "/H]"}, {"quality", "accepted"}};
    host->stellar_abundances = {{"Fixture", {{"solar_scale", "asplund09"}, {"elements", elements},
        {"solar", {{"Fe", 7.50}, {"Mg", 7.60}, {"Si", 7.51}, {"C", 8.43}, {"O", 8.69}}}}}};
    Planet* world = make_planet(host);
    const json solar = planet_formation_chemistry(*host);
    ASSERT_TRUE(solar["applicable"].get<bool>());
    EXPECT_DOUBLE_EQ(solar["water_inventory_scale"].get<double>(), 1);
    EXPECT_DOUBLE_EQ(solar["carbon_inventory_scale"].get<double>(), 1);
    const auto solar_prior = planet_envelope_prior(*host, 6, .3);
    host->metallicity = -.2;
    const auto same_bundle_prior = planet_envelope_prior(*host, 6, .3);
    EXPECT_NEAR(solar_prior.probability, same_bundle_prior.probability, 1e-12);
    host->metallicity = 0;
    const auto reference = CosmicShore::default_inventory(*host, *world);
    host->stellar_abundances["Fixture"]["elements"]["O"]["dex"] = .3;
    const json oxygen_rich = planet_formation_chemistry(*host);
    const auto wet = CosmicShore::default_inventory(*host, *world);
    EXPECT_GT(wet.water_mass_fraction, reference.water_mass_fraction);
    EXPECT_DOUBLE_EQ(wet.co2_mass_fraction, reference.co2_mass_fraction);
    const json oxygen = oxygen_rich["oxygen_per_Si"];
    EXPECT_NEAR(oxygen["total"].get<double>(), oxygen["silicates"].get<double>()
        + oxygen["carbon_molecules"].get<double>() + oxygen["water"].get<double>(), 1e-12);
    const auto wet_prior = planet_envelope_prior(*host, 6, .3);
    host->stellar_abundances["Fixture"]["elements"]["O"]["dex"] = 0;
    host->stellar_abundances["Fixture"]["elements"]["C"]["dex"] = .3;
    const auto carbon_rich = CosmicShore::default_inventory(*host, *world);
    EXPECT_LT(carbon_rich.water_mass_fraction, reference.water_mass_fraction);
    EXPECT_GT(carbon_rich.co2_mass_fraction, reference.co2_mass_fraction);
    const auto carbon_prior = planet_envelope_prior(*host, 6, .3);
    ASSERT_TRUE(wet_prior.applicable);
    ASSERT_TRUE(carbon_prior.applicable);
    EXPECT_LT(wet_prior.probability, carbon_prior.probability);
    host->stellar_abundances["Fixture"]["elements"]["Mg"]["dex"] = .4;
    EXPECT_GT(planet_formation_chemistry(*host)["Mg_Si"].get<double>(), 2);
    host->stellar_abundances["Fixture"]["elements"].erase("O");
    const json partial = planet_formation_chemistry(*host);
    EXPECT_EQ(partial["measured_elements"], 4);
    EXPECT_EQ(partial["scaled_solar_assumptions"], json::array({"O"}));
}

TEST_F(PlanetClassificationEvidenceTest, InitialInventoriesRespondToDeliveryMassAndPublishedNitrogen)
{
    Star* host = make_star();
    Planet* world = make_planet(host);
    const auto reference = CosmicShore::default_inventory(*host, *world);
    EXPECT_NEAR(reference.water_mass_fraction * reference.surface_water_share, 2.3e-4, 1e-18);
    EXPECT_NEAR(reference.surface_water_share, 1.0 / 3, 1e-15);
    EXPECT_DOUBLE_EQ(reference.co2_mass_fraction, 1.45e-4);
    EXPECT_DOUBLE_EQ(reference.nitrogen_mass_fraction, 1e-6);
    world->mass *= 4;
    world->volumetric_mean_radius *= 1.5;
    const auto massive = CosmicShore::default_inventory(*host, *world);
    EXPECT_GT(massive.water_mass_fraction, reference.water_mass_fraction);
    EXPECT_LT(massive.surface_water_share, reference.surface_water_share);
    EXPECT_GT(massive.nitrogen_mass_fraction, reference.nitrogen_mass_fraction);
    world->orbit->semimajor_axis *= 3;
    const auto outer = CosmicShore::default_inventory(*host, *world);
    EXPECT_GT(outer.water_mass_fraction, massive.water_mass_fraction);
    EXPECT_GT(outer.co2_mass_fraction, massive.co2_mass_fraction);
    host->stellar_abundances = {{"Fixture", {{"solar_scale", "asplund09"},
        {"solar", {{"Fe", 7.50}, {"Mg", 7.60}, {"Si", 7.51}, {"C", 8.43}, {"O", 8.69}, {"N", 7.83}}},
        {"elements", {{"N", {{"dex", .3}, {"quality", "accepted"}, {"ratio", "[N/H]"}}}}}}}};
    const auto nitrogen = CosmicShore::default_inventory(*host, *world);
    EXPECT_NEAR(nitrogen.nitrogen_mass_fraction / outer.nitrogen_mass_fraction, pow(10.0, .3), 1e-12);
    EXPECT_DOUBLE_EQ(nitrogen.water_mass_fraction, outer.water_mass_fraction);
    EXPECT_DOUBLE_EQ(nitrogen.co2_mass_fraction, outer.co2_mass_fraction);
    const json chemistry = planet_formation_chemistry(*host);
    EXPECT_EQ(chemistry["nitrogen_prior"]["source"], "Fixture");
    EXPECT_EQ(chemistry["nitrogen_prior"]["scaled_solar_assumptions"].size(), 5u);
    host->metallicity = -.4;
    host->metallicity_ratio = MetallicityRatio::FeH;
    host->stellar_abundances["Fixture"]["elements"]["N"]["ratio"] = "[N/Fe]";
    const auto relative_nitrogen = CosmicShore::default_inventory(*host, *world);
    EXPECT_NEAR(relative_nitrogen.nitrogen_mass_fraction / outer.nitrogen_mass_fraction, pow(10.0, .3), 1e-12);
    EXPECT_TRUE(planet_formation_chemistry(*host)["nitrogen_prior"]["iron_normalization_assumed"].get<bool>());
}

TEST_F(PlanetClassificationEvidenceTest, PrimordialEnvelopeLedgerTracksEscapeAgeAndIrradiation)
{
    Star* host = make_star();
    Planet* world = make_planet(host, "Envelope candidate", .5 * AU);
    world->mass = 8 * earth_mass;
    world->mass_evidence = PlanetMeasurement::observed;
    world->radius_evidence = PlanetMeasurement::estimated;
    AtmosphericInventory inventory;
    inventory.age_gyr = .1;
    const json young = CosmicShore::envelope_scenario(*host, *world, inventory);
    inventory.age_gyr = 10;
    const json old = CosmicShore::envelope_scenario(*host, *world, inventory);
    ASSERT_TRUE(old["applicable"].get<bool>());
    EXPECT_GT(old["retained_mass_fraction"].get<double>(), 0);
    EXPECT_GE(young["retained_mass_fraction"].get<double>(), old["retained_mass_fraction"].get<double>());
    EXPECT_NEAR(old["initial_mass_fraction"].get<double>(), old["retained_mass_fraction"].get<double>()
        + old["escaped_mass_fraction"].get<double>(), 1e-14);
    EXPECT_GT(old["envelope_radius_m"].get<double>(), old["core_radius_m"].get<double>());
    world->orbit->semimajor_axis = .01 * AU;
    const json hot = CosmicShore::envelope_scenario(*host, *world, inventory);
    EXPECT_DOUBLE_EQ(hot["retained_mass_fraction"].get<double>(), 0);
    EXPECT_EQ(hot["outcome"], "secondary_atmosphere");
    world->radius_evidence = PlanetMeasurement::observed;
    EXPECT_FALSE(CosmicShore::envelope_scenario(*host, *world, inventory)["selection_applied"].get<bool>());
}

TEST_F(PlanetClassificationEvidenceTest, EnvelopeOutcomeChangesClassRadiusAndOnlyUnlockedColors)
{
    Star* host = make_star();
    for (bool lock_color : {false, true})
    {
        Planet* world = make_planet(host, "Envelope candidate", .5 * AU);
        world->user_added = true;
        world->mass = 8 * earth_mass;
        world->mass_evidence = PlanetMeasurement::observed;
        world->radius_evidence = PlanetMeasurement::estimated;
        world->BV_color = 1.234;
        world->lock_bv_color = lock_color;
        world->classify(false, false, true);
        EXPECT_EQ(world->type, ice_giant);
        EXPECT_DOUBLE_EQ(world->BV_color, lock_color ? 1.234 : .49);
        world->apply_cosmic_shoreline();
        ASSERT_NE(world->atm, nullptr);
        EXPECT_EQ(world->atm->pressure_model["primordial_envelope"]["outcome"], "mini_neptune");
        EXPECT_EQ(world->atm->pressure_model["status"], "conventional_1_bar_level");
        const double enveloped_radius = world->volumetric_mean_radius;
        world->atm->pressure_model["inventory"]["xuv_scale"] = 1e7;
        world->apply_cosmic_shoreline();
        EXPECT_EQ(world->type, rocky);
        EXPECT_LT(world->volumetric_mean_radius, enveloped_radius);
        EXPECT_EQ(world->atm->pressure_model["primordial_envelope"]["outcome"], "secondary_atmosphere");
        if (lock_color) EXPECT_DOUBLE_EQ(world->BV_color, 1.234);
        else EXPECT_NE(world->BV_color, .49);
    }
}

TEST_F(PlanetClassificationEvidenceTest, DeepSecondaryAtmosphereRetainsTheFullColumn)
{
    Star* host = make_star();
    Planet* world = make_planet(host);
    world->user_added = true;
    world->radius_evidence = PlanetMeasurement::observed;
    world->temperature = 737;
    world->temperature_supplied = true;
    AtmosphericInventory inventory;
    inventory.age_gyr = 4.5;
    inventory.xuv_scale = 0;
    inventory.co2_mass_fraction = .01;
    inventory.nitrogen_mass_fraction = 0;
    inventory.water_mass_fraction = 0;
    inventory.weathering_efficiency = 0;
    inventory.impact_flux_scale = 0;
    world->ensure_atmosphere()->pressure_model = {{"inventory", inventory.to_json()}};
    world->apply_cosmic_shoreline();

    ASSERT_EQ(world->type, rocky);
    const double pressure = world->get_surface_pressure();
    const auto& model = world->atm->pressure_model;
    ASSERT_GT(pressure, 2e8);
    EXPECT_DOUBLE_EQ(model.at("pressure_pa").get<double>(), pressure);
    const double air_mass_g = model.at("reservoir_mass_fractions").at("CO2").at("atmosphere").get<double>() * earth_mass;
    const double gravity = G * earth_mass / (earth_radius * earth_radius);
    EXPECT_NEAR(pressure, .001 * air_mass_g * gravity / (4 * _pi * earth_radius * earth_radius), pressure * .003);

    ThermalOrbit orbit;
    orbit.period = oneyear;
    orbit.mean_anomaly = 0;
    const auto season = CosmicShore::seasonal_volatiles(model, orbit, 737, oneday);
    ASSERT_TRUE(season.is_object());
    EXPECT_NEAR(season.at("pressure_pa").get<double>(), pressure, pressure * 1e-6);
}

TEST_F(PlanetClassificationEvidenceTest, RetainedEnvelopesUseTheGiantSubtypeRules)
{
    Star* host = make_star();
    struct Scenario { double mass, orbit_au; cel_obj_type type; };
    const Scenario scenarios[] = {{8, .5, ice_giant}, {60, .5, clearskies}, {60, 1, gas_giant}, {100, .07, hot_jupiter}};
    for (const auto& scenario : scenarios)
    {
        Planet* world = make_planet(host, "Envelope scenario", scenario.orbit_au * AU);
        world->user_added = true;
        world->mass = scenario.mass * earth_mass;
        world->mass_evidence = PlanetMeasurement::observed;
        world->radius_evidence = PlanetMeasurement::estimated;
        world->orbit->compute_period(world->mass);
        AtmosphericInventory inventory;
        inventory.age_gyr = .1;
        inventory.xuv_scale = 0;
        world->ensure_atmosphere()->pressure_model = {{"inventory", inventory.to_json()}};
        world->apply_cosmic_shoreline();
        EXPECT_EQ(world->type, scenario.type) << world->classification_evidence.dump();
        EXPECT_GE(world->classification_evidence.at("primordial_envelope").at("envelope_thickness_core_fraction").get<double>(), .10);
        EXPECT_EQ(world->atm->pressure_model.at("status"), "conventional_1_bar_level");
    }

    Planet* above_fit = make_planet(host, "Giant above the envelope fit", .07 * AU);
    above_fit->user_added = true;
    above_fit->mass = 200 * earth_mass;
    above_fit->orbit->compute_period(above_fit->mass);
    above_fit->apply_cosmic_shoreline();
    EXPECT_EQ(above_fit->type, hot_jupiter);
    EXPECT_GT(above_fit->volumetric_mean_radius, 6 * earth_radius);
    EXPECT_EQ(above_fit->atm->pressure_model.at("status"), "conventional_1_bar_level");
}

TEST_F(PlanetClassificationEvidenceTest, VolatileBudgetReproducesTerrestrialPressureScalesWithoutNames)
{
    Star* host = make_star();
    struct Example
    {
        const char* label;
        double mass_ratio, radius_ratio, distance_au, low_pa, high_pa;
    };
    // Reference scales, not exact fits: Mercury exosphere, Venus 92 bar, Earth 1 bar,
    // Mars 610 Pa. No supplied pressures, compositions, temperatures, or planet names.
    const Example examples[] =
    {
        {"Mercury", 0.0553, 0.3829, 0.387, 0, 1e-3},
        {"Venus", 0.815, 0.9499, 0.723, 60e5, 130e5},
        {"Earth", 1, 1, 1, 0.7e5, 1.5e5},
        {"Mars", 0.1074, 0.532, 1.524, 200, 2000}
    };
    for (const Example& example : examples)
    {
        Planet* world = make_planet(host, "Anonymous", example.distance_au * AU);
        world->mass = example.mass_ratio * earth_mass;
        world->volumetric_mean_radius = example.radius_ratio * earth_radius;
        const AtmosphericEstimate estimate = CosmicShore::estimate_atmosphere(*host, *world);
        ASSERT_TRUE(estimate.valid);
        RecordProperty(std::string(example.label) + "_pressure_pa", std::to_string(estimate.pressure));
        EXPECT_GE(estimate.pressure, example.low_pa) << estimate.diagnostics.dump();
        EXPECT_LE(estimate.pressure, example.high_pa) << estimate.diagnostics.dump();
        EXPECT_EQ(world->atm, nullptr);
    }
}

TEST_F(PlanetClassificationEvidenceTest, ColdVolatilesRecoverMoonPressuresWithoutObjectNames)
{
    Star* host = make_star();
    struct Example
    {
        const char* label;
        double mass_kg, radius_m, distance_au, low_pa, high_pa;
        bool cold;
    };
    const Example examples[] =
    {
        {"Titan", 1.3455e23, 2.5747e6, 9.5826, 1.2e5, 1.8e5, true},
        {"Triton", 2.14e22, 1.3534e6, 30.07, 1.0, 2.0, true},
        {"Pluto", 1.303e22, 1.1883e6, 39.482, 0.2, 2.0, true},
        {"Ganymede", 1.4819e23, 2.6312e6, 5.204, 0, 1e-3, true},
        {"Callisto", 1.0759e23, 2.4103e6, 5.204, 0, 1e-3, true},
        {"Europa", 4.8e22, 1.5608e6, 5.204, 0, 1e-3, true},
        {"Enceladus", 1.08022e20, 252100, 9.5826, 0, 1e-3, true},
        {"Moon", 7.349e22, 1.73737e6, 1, 0, 1e-3, false}
    };
    for (const auto& example : examples)
    {
        SCOPED_TRACE(example.label);
        Planet* primary = make_planet(host, "Anonymous primary", example.distance_au * AU);
        Planet* world = make_planet(host, "Anonymous satellite");
        world->orbit->center = primary;
        world->orbit->semimajor_axis = 1e9;
        world->mass = example.mass_kg * 1000;
        world->volumetric_mean_radius = example.radius_m;
        world->type = rocky;
        const auto estimate = CosmicShore::estimate_atmosphere(*host, *world);
        ASSERT_TRUE(estimate.valid);
        RecordProperty(std::string(example.label) + "_pressure_pa", std::to_string(estimate.pressure));
        EXPECT_GE(estimate.pressure, example.low_pa) << estimate.diagnostics.dump();
        EXPECT_LE(estimate.pressure, example.high_pa) << estimate.diagnostics.dump();
        EXPECT_EQ(estimate.diagnostics["regime"], example.cold ? "cold_volatiles" : "terrestrial");
        world->temperature = 4000;
        world->inferred_mean_temperature = 4000;
        world->type = icy;
        EXPECT_DOUBLE_EQ(CosmicShore::estimate_atmosphere(*host, *world).pressure, estimate.pressure);
        EXPECT_EQ(world->atm, nullptr);
    }
}

TEST(DisplayUnitsTest, PressureUsesBarStartingAtOneKilopascal)
{
    EXPECT_STREQ(pressure_display_unit(0).symbol, "Pa");
    EXPECT_STREQ(pressure_display_unit(1.271).symbol, "Pa");
    EXPECT_STREQ(pressure_display_unit(999.99).symbol, "Pa");
    EXPECT_STREQ(pressure_display_unit(1000).symbol, "bar");
    EXPECT_DOUBLE_EQ(pressure_display_unit(1000).from_base(1000), .01);
    EXPECT_DOUBLE_EQ(pressure_display_unit(oneatm).from_base(oneatm), 1.01325);
    EXPECT_DOUBLE_EQ(pressure_display_unit(1000).to_base(.02), 2000);
}

TEST_F(PlanetClassificationEvidenceTest, CatalogPlutoSeasonalPressureScalesFromTheSavedPeak)
{
    auto* sun = make_star("Sun");
    auto* pluto = make_planet(sun, "Pluto");
    std::ifstream file("catalogs/asteroids.json");
    ASSERT_TRUE(file);
    const json asteroids = json::parse(file);
    ASSERT_TRUE(pluto->from_json(asteroids.at("Pluto")));
    pluto->orbit->center = sun;
    pluto->cenobj = sun;
    CatalogReader catalog;
    catalog.read_local_planets(cels, MAX_CELOBJS, nullptr, sun);
    ASSERT_TRUE(pluto->has_seasonal_pressure());
    ASSERT_NE(pluto->atm->comp, nullptr);
    EXPECT_GT(pluto->atm->comp->N2_portion, .99);

    const double peak_date = 2457202.5, early_date = 2447321.5, dip_date = 2520210.5;
    EXPECT_DOUBLE_EQ(pluto->get_surface_pressure(peak_date), 1.271);
    EXPECT_NEAR(pluto->get_surface_pressure(early_date), .428, 1e-7);
    EXPECT_NEAR(pluto->get_surface_pressure(2458731.5), 1.1478, 1e-7);
    EXPECT_NEAR(pluto->get_surface_pressure(2459006.5), 1.223, 1e-7);
    EXPECT_NEAR(pluto->get_surface_pressure(dip_date), .031, 1e-7);
    EXPECT_DOUBLE_EQ(pluto->get_surface_pressure(peak_date - 90560), pluto->get_surface_pressure(peak_date));
    EXPECT_NEAR(pluto->get_surface_pressure((early_date + 2452507.5) / 2), .618, 1e-7);
    EXPECT_GT(pluto->local_climate(peak_date).redistribution, pluto->local_climate(dip_date).redistribution);
    struct RestoreDate
    {
        double date = JDnow;
        ~RestoreDate() { JDnow = date; }
    } restore_date;
    JDnow = peak_date;
    EXPECT_DOUBLE_EQ(pluto->get_surface_pressure(), 1.271);
    JDnow = dip_date;
    EXPECT_NEAR(pluto->get_surface_pressure(), .031, 1e-7);

    ASSERT_TRUE(pluto->set_surface_pressure_reference(2.542));
    EXPECT_FALSE(pluto->set_surface_pressure_reference(-1));
    EXPECT_DOUBLE_EQ(pluto->get_surface_pressure(peak_date), 2.542);
    EXPECT_NEAR(pluto->get_surface_pressure(early_date), .856, 1e-7);
    CatalogReader::apply_local_catalog_metadata(cels);
    EXPECT_DOUBLE_EQ(pluto->get_surface_pressure(peak_date), 2.542);

    Serialization::SaveContext context;
    const auto record = Serialization::compact_record(pluto->to_json(), context);
    Planet restored;
    ASSERT_TRUE(restored.from_json(Serialization::expand_record(record, context.header)));
    ASSERT_TRUE(restored.has_seasonal_pressure());
    EXPECT_DOUBLE_EQ(restored.get_surface_pressure(peak_date), 2.542);
    EXPECT_NEAR(restored.get_surface_pressure(early_date), .856, 1e-7);
    ASSERT_TRUE(restored.set_surface_pressure_reference(0));
    EXPECT_DOUBLE_EQ(restored.get_surface_pressure(peak_date), 0);
    EXPECT_DOUBLE_EQ(restored.get_surface_pressure(early_date), 0);
}

TEST_F(PlanetClassificationEvidenceTest, ColdBudgetSeparatesWaterIceFromBulkAtmosphere)
{
    Star* host = make_star();
    Planet* primary = make_planet(host, "Anonymous primary", 5.204 * AU);
    struct Example { double mass_kg, radius_m, ice_low, ice_high; };
    // Bulk composition ranges, including Io without a water-ice inventory.
    const Example examples[] =
    {
        {8.932e22, 1.8216e6, 0, 0},
        {4.800e22, 1.5608e6, .04, .14},
        {1.482e23, 2.6312e6, .42, .58},
        {1.076e23, 2.4103e6, .44, .60}
    };
    for (const auto& example : examples)
    {
        Planet* world = make_planet(host, "Anonymous satellite");
        world->orbit->center = primary;
        world->orbit->semimajor_axis = 1e9;
        world->mass = example.mass_kg * 1000;
        world->volumetric_mean_radius = example.radius_m;
        world->type = rocky;
        world->bond_albedo = .3;
        auto estimate = CosmicShore::estimate_atmosphere(*host, *world);
        ASSERT_TRUE(estimate.valid);
        EXPECT_EQ(estimate.diagnostics["regime"], "cold_volatiles");
        const double ice = estimate.diagnostics["inventory"]["water_mass_fraction"].get<double>();
        EXPECT_GE(ice, example.ice_low);
        EXPECT_LE(ice, example.ice_high);
        EXPECT_GE(estimate.pressure, 0);
        EXPECT_LT(estimate.pressure, 1e-3);
    }
}

TEST_F(PlanetClassificationEvidenceTest, EquilibriumTemperatureSelectsTheVolatileBudget)
{
    Star* host = make_star();
    Planet* world = make_planet(host, "Anonymous world", 3 * AU);
    world->mass = 4.8e25;
    world->volumetric_mean_radius = 1.5608e6;
    world->type = rocky;
    world->bond_albedo = 0;
    auto warm = CosmicShore::estimate_atmosphere(*host, *world);
    ASSERT_TRUE(warm.valid);
    EXPECT_EQ(warm.diagnostics["regime"], "terrestrial");
    world->bond_albedo = .6;
    auto cold = CosmicShore::estimate_atmosphere(*host, *world);
    ASSERT_TRUE(cold.valid);
    EXPECT_EQ(cold.diagnostics["regime"], "cold_volatiles");
    EXPECT_EQ(cold.diagnostics["cold_volatiles"]["model"], "cold_volatile_budget_v1");
}

TEST_F(PlanetClassificationEvidenceTest, NitrogenFrostUsesMeasuredPhaseCurvesAndFiniteReservoirs)
{
    Star* host = make_star();
    Planet* world = make_planet(host, "Anonymous ice world", 30 * AU);
    world->mass = 2.14e25;
    world->volumetric_mean_radius = 1.3534e6;
    AtmosphericInventory inventory;
    inventory.co2_mass_fraction = inventory.water_mass_fraction = 0;
    inventory.nitrogen_mass_fraction = 1.4e-4;
    inventory.xuv_scale = 0;
    inventory.cold_temperature_k = 36.93;
    const auto frost = CosmicShore::estimate_atmosphere(*host, *world, inventory);
    EXPECT_NEAR(frost.pressure, 1.15, 0.15);
    EXPECT_TRUE(frost.diagnostics["cold_volatiles"]["nitrogen_frost"].get<bool>());
    inventory.nitrogen_mass_fraction *= 100;
    EXPECT_NEAR(CosmicShore::estimate_atmosphere(*host, *world, inventory).pressure, frost.pressure, 1e-8);
    inventory.nitrogen_mass_fraction = 1e-12;
    const auto depleted = CosmicShore::estimate_atmosphere(*host, *world, inventory);
    EXPECT_LT(depleted.pressure, frost.pressure / 100);
    EXPECT_FALSE(depleted.diagnostics["cold_volatiles"]["nitrogen_frost"].get<bool>());
    inventory.nitrogen_mass_fraction = 1.4e-4;
    double previous = 0;
    for (double temperature : {2.7, 9.999, 10.0, 20.0, 35.609, 35.61, 35.611, 36.93, 50.0, 63.139, 63.14, 63.141, 77.34})
    {
        inventory.cold_temperature_k = temperature;
        const double pressure = CosmicShore::estimate_atmosphere(*host, *world, inventory).pressure;
        EXPECT_TRUE(std::isfinite(pressure));
        EXPECT_GE(pressure, previous);
        previous = pressure;
    }
}

TEST_F(PlanetClassificationEvidenceTest, ColdInventoryScenariosPersistAndConserveMass)
{
    Star* host = make_star();
    Planet* world = make_planet(host, "Anonymous ice world", 30 * AU);
    world->mass = 2.14e25;
    world->volumetric_mean_radius = 1.3534e6;
    world->type = icy;
    world->user_added = true;
    world->apply_cosmic_shoreline();
    ASSERT_NE(world->atm, nullptr);
    EXPECT_EQ(world->atm->pressure_model["inventory_source"], "default_scenario");
    EXPECT_NEAR(world->atm->pressure_model["inventory"]["nitrogen_mass_fraction"].get<double>(), 6.7561e-5, 2e-6);
    const double pressure = world->get_surface_pressure();
    world->apply_cosmic_shoreline();
    EXPECT_DOUBLE_EQ(world->get_surface_pressure(), pressure);
    EXPECT_EQ(world->atm->pressure_model["inventory_source"], "default_scenario");
    for (double age : {0.0, 0.001, 0.1, 4.5, 13.8})
    {
        auto inventory = CosmicShore::default_inventory(*host, *world);
        inventory.age_gyr = age;
        const auto estimate = CosmicShore::estimate_atmosphere(*host, *world, inventory);
        for (const auto& ledger : estimate.diagnostics["reservoir_mass_fractions"])
        {
            double total = 0;
            for (const char* key : {"mantle", "atmosphere", "surface_storage", "escaped"})
            {
                const double fraction = ledger[key].get<double>();
                EXPECT_GE(fraction, 0);
                total += fraction;
            }
            EXPECT_NEAR(total, ledger["initial"].get<double>(), 1e-14);
        }
    }
    world->atm->pressure_model["inventory"]["cold_temperature_k"] = 36.93;
    world->apply_cosmic_shoreline();
    EXPECT_EQ(world->atm->pressure_model["inventory_source"], "saved_scenario");
    EXPECT_NEAR(world->get_surface_pressure(), 1.15, 0.15);
    Serialization::SaveContext context;
    const json compact = Serialization::compact_record(world->to_json(), context);
    Planet restored;
    ASSERT_TRUE(restored.from_json(Serialization::expand_record(compact, context.header)));
    ASSERT_NE(restored.atm, nullptr);
    restored.orbit->center = world->orbit->center;
    restored.cenobj = world->cenobj;
    SaveModels::restore(restored);
    EXPECT_EQ(restored.atm->pressure_model["inventory"], world->atm->pressure_model["inventory"]);
    EXPECT_EQ(restored.atm->pressure_model["reservoir_mass_fractions"],
        world->atm->pressure_model["reservoir_mass_fractions"]);
    EXPECT_DOUBLE_EQ(restored.atm->surface_pressure, world->atm->surface_pressure);
    world->atm->pressure_model["inventory"]["cold_temperature_k"] = 150;
    world->apply_cosmic_shoreline();
    EXPECT_TRUE(world->atm->pressure_model["cold_volatiles"]["nitrogen_saturation_pa"].is_null());
    EXPECT_EQ(json::parse(world->atm->pressure_model.dump()), world->atm->pressure_model);
    world->atm->pressure_model["inventory"]["nitrogen_mass_fraction"] = 0;
    world->atm->pressure_model["inventory"]["co2_mass_fraction"] = 0;
    world->atm->pressure_model["inventory"]["water_mass_fraction"] = 0;
    world->apply_cosmic_shoreline();
    EXPECT_DOUBLE_EQ(world->get_surface_pressure(), 0);
}

TEST_F(PlanetClassificationEvidenceTest, ShorelineSeparatesMercuryFromRetainedTerrestrialAtmospheres)
{
    Star* host = make_star();
    Planet* mercury = make_planet(host, "Inner", 0.387 * AU);
    mercury->mass = 0.0553 * earth_mass;
    mercury->volumetric_mean_radius = 0.3829 * earth_radius;
    EXPECT_LT(CosmicShore::calculate_unified_metric(*host, *mercury), 0);
    Planet* earth = make_planet(host);
    EXPECT_GT(CosmicShore::calculate_unified_metric(*host, *earth), 0);
    Planet* mars = make_planet(host, "Outer", 1.524 * AU);
    mars->mass = 0.1074 * earth_mass;
    mars->volumetric_mean_radius = 0.532 * earth_radius;
    EXPECT_NEAR(CosmicShore::calculate_unified_metric(*host, *mars), 0, 0.1);
}

TEST_F(PlanetClassificationEvidenceTest, WaterAndWeatheringAllowDifferentPressuresAtTheSameShoreline)
{
    Star* host = make_star();
    Planet* world = make_planet(host);
    const double wet = CosmicShore::estimate_atmosphere(*host, *world).pressure;
    AtmosphericInventory dry;
    dry.water_mass_fraction = 0;
    const double dry_pressure = CosmicShore::estimate_atmosphere(*host, *world, dry).pressure;
    // CO2 saturation can cap the dry scenario even after water weathering is removed.
    EXPECT_GT(dry_pressure, 30 * wet);
    AtmosphericInventory no_weathering;
    no_weathering.weathering_efficiency = 0;
    EXPECT_GT(CosmicShore::estimate_atmosphere(*host, *world, no_weathering).pressure, 30 * wet);
    AtmosphericInventory empty;
    empty.co2_mass_fraction = empty.nitrogen_mass_fraction = empty.water_mass_fraction = 0;
    const auto vacuum = CosmicShore::estimate_atmosphere(*host, *world, empty);
    ASSERT_TRUE(vacuum.valid);
    EXPECT_DOUBLE_EQ(vacuum.pressure, 0);
}

TEST_F(PlanetClassificationEvidenceTest, VolatileBudgetUsesInventoryAndHydrostaticColumnWeight)
{
    Star* host = make_star();
    Planet* world = make_planet(host);
    AtmosphericInventory scenario;
    scenario.xuv_scale = 0;
    scenario.weathering_efficiency = 0;
    scenario.co2_mass_fraction = scenario.water_mass_fraction = 0;
    scenario.nitrogen_mass_fraction = 1e-6;
    const auto first = CosmicShore::estimate_atmosphere(*host, *world, scenario);
    const double expected = G * world->mass * (world->mass * 0.001) * scenario.nitrogen_mass_fraction
        / (4 * _pi * std::pow(world->volumetric_mean_radius, 4));
    EXPECT_NEAR(first.pressure, expected, expected * 1e-10);
    scenario.nitrogen_mass_fraction *= 2;
    EXPECT_NEAR(CosmicShore::estimate_atmosphere(*host, *world, scenario).pressure, 2 * first.pressure, 1e-6);
    world->mass *= 2;
    EXPECT_NEAR(CosmicShore::estimate_atmosphere(*host, *world, scenario).pressure, 8 * first.pressure, 1e-2);
}

TEST_F(PlanetClassificationEvidenceTest, ActivityAndQualifiedMetallicityAffectEscapeRatherThanInventory)
{
    Star* host = make_star();
    Planet* world = make_planet(host);
    AtmosphericInventory scenario;
    scenario.weathering_efficiency = 0;
    const auto baseline = CosmicShore::estimate_atmosphere(*host, *world, scenario);
    host->metallicity_ratio = MetallicityRatio::FeH;
    host->metallicity = 0.5;
    const auto rich = CosmicShore::estimate_atmosphere(*host, *world, scenario);
    EXPECT_TRUE(rich.diagnostics["metallicity_used"].get<bool>());
    EXPECT_LT(rich.pressure, baseline.pressure);
    EXPECT_EQ(rich.diagnostics["inventory"], baseline.diagnostics["inventory"]);
    host->metallicity = -0.5;
    EXPECT_GT(CosmicShore::estimate_atmosphere(*host, *world, scenario).pressure, baseline.pressure);
    host->metallicity_ratio = MetallicityRatio::CFe;
    EXPECT_DOUBLE_EQ(CosmicShore::estimate_atmosphere(*host, *world, scenario).pressure, baseline.pressure);
    host->metallicity = NAN;
    scenario.xuv_scale = 10;
    EXPECT_LT(CosmicShore::estimate_atmosphere(*host, *world, scenario).pressure, baseline.pressure);
}

TEST_F(PlanetClassificationEvidenceTest, InferredPressureAndScenarioSurviveReloadAndRepeatedApplication)
{
    Planet* world = make_planet(make_star());
    world->user_added = true;
    world->ensure_atmosphere()->pressure_model = {{"inventory", {{"water_mass_fraction", 0}}}};
    world->apply_cosmic_shoreline();
    const double dry_pressure = world->get_surface_pressure();
    const json composition = world->atm->comp->to_json();
    world->apply_cosmic_shoreline();
    EXPECT_DOUBLE_EQ(world->get_surface_pressure(), dry_pressure);
    EXPECT_EQ(world->atm->comp->to_json(), composition);
    EXPECT_FALSE(world->atm->pressure_supplied);
    Planet restored;
    restored.from_json(world->to_json());
    ASSERT_NE(restored.atm, nullptr);
    EXPECT_EQ(restored.atm->pressure_model, world->atm->pressure_model);
    EXPECT_FALSE(restored.atm->pressure_supplied);
    EXPECT_DOUBLE_EQ(restored.get_surface_pressure(), dry_pressure);
    world->atm->pressure_model["inventory"]["water_mass_fraction"] = 2.3e-4;
    world->apply_cosmic_shoreline();
    EXPECT_LT(world->get_surface_pressure(), dry_pressure / 30);
    EXPECT_GT(world->atm->comp->N2_portion, 0.9);
}

TEST_F(PlanetClassificationEvidenceTest, SuppliedCompositionAndSolarSystemAbsenceRemainAuthoritative)
{
    Planet* world = make_planet(make_star());
    world->apply_cosmic_shoreline();
    EXPECT_EQ(world->atm, nullptr);
    world->user_added = true;
    auto* composition = world->ensure_atmosphere()->ensure_composition();
    composition->O2_portion = 0.21;
    composition->N2_portion = 0.79;
    const json supplied = composition->to_json();
    world->apply_cosmic_shoreline();
    EXPECT_EQ(composition->to_json(), supplied);
}

TEST_F(PlanetClassificationEvidenceTest, SetupPreservesConservedGasAndReportsClimateSolution)
{
    Star* host = make_star();
    Planet* world = make_planet(host);
    world->user_added = true;
    world->lock_type = true;
    world->apply_cosmic_shoreline();
    ASSERT_NE(world->atm, nullptr);
    ASSERT_NE(world->atm->comp, nullptr);
    const json gases = world->atm->comp->to_json();
    const bool old_randomize = randomize_txgen;
    randomize_txgen = true;
    for (int iteration = 0; iteration < 3; ++iteration)
    {
        world->setup_atm_ring_props();
        world->estimate_habitability();
        EXPECT_EQ(world->atm->comp->to_json(), gases);
        const auto& model = world->atm->pressure_model;
        EXPECT_EQ(model["rendered_composition_source"], "conserved_secondary_volatile_budget");
        EXPECT_EQ(model["rendered_composition"], gases);
        EXPECT_DOUBLE_EQ(model["climate_consistency"]["rendered_mean_k"].get<double>(), world->estimate_surface_temperature());
        EXPECT_TRUE(model["climate_solution"]["converged"].get<bool>());
        EXPECT_NEAR(model["climate_consistency"]["difference_k"].get<double>(), 0, 1e-6);
        EXPECT_EQ(model["structure_scenarios"].size(), 4u);
    }
    world->atm->comp->O2_portion = .2;
    const json authored = world->atm->comp->to_json();
    world->setup_atm_ring_props();
    EXPECT_EQ(world->atm->comp->to_json(), authored);
    EXPECT_EQ(world->atm->pressure_model["rendered_composition_source"], "separate_supplied_or_authored_composition_scenario");
    randomize_txgen = old_randomize;
}

TEST_F(PlanetClassificationEvidenceTest, CoupledClimateConservesReservoirsAcrossWetDryAndColdScenarios)
{
    Star* host = make_star();
    host->stellar_age = {{"value_gyr", 4.5}, {"source", "climate_fixture"}};
    for (double distance : {.72, 1.0, 1.334, 2.0, 30.0})
    {
        Planet* world = make_planet(host, "Climate scenario", distance * AU);
        if (distance == 30)
        {
            world->mass = 2.14e25;
            world->volumetric_mean_radius = 1.3534e6;
        }
        for (double water : {0.0, 2.3e-4, .001})
        {
            AtmosphericInventory inventory;
            inventory.water_mass_fraction = water;
            const auto estimate = CosmicShore::estimate_atmosphere(*host, *world, inventory);
            ASSERT_TRUE(estimate.valid);
            const auto& solution = estimate.diagnostics["climate_solution"];
            EXPECT_TRUE(solution["converged"].get<bool>()) << distance << " " << water << " " << solution;
            EXPECT_NEAR(solution["residual_k"].get<double>(), 0, 1e-6);
            for (const auto& item : estimate.diagnostics["reservoir_mass_fractions"].items())
            {
                const auto& pool = item.value();
                const double total = pool["mantle"].get<double>() + pool["atmosphere"].get<double>()
                    + pool["surface_storage"].get<double>() + pool["escaped"].get<double>();
                EXPECT_NEAR(total, pool["initial"].get<double>() + pool["delivered"].get<double>(), 1e-14);
            }
            EXPECT_EQ(world->atm, nullptr);
        }
    }
}

TEST_F(PlanetClassificationEvidenceTest, CoupledClimateHonorsAuthoredTemperatureCompositionAndSavedInputs)
{
    Planet* world = make_planet(make_star());
    world->user_added = true;
    world->lock_type = true;
    world->temperature = 280;
    world->temperature_supplied = true;
    world->ensure_atmosphere()->ensure_composition()->N2_portion = .79;
    world->atm->comp->O2_portion = .21;
    const json authored = world->atm->comp->to_json();
    world->apply_cosmic_shoreline();
    EXPECT_DOUBLE_EQ(world->estimate_surface_temperature(), 280);
    EXPECT_EQ(world->atm->comp->to_json(), authored);
    EXPECT_EQ(world->atm->pressure_model["climate_solution"]["constraint"], "supplied_mean_temperature");
    const double pressure = world->get_surface_pressure();
    world->apply_cosmic_shoreline();
    EXPECT_DOUBLE_EQ(world->get_surface_pressure(), pressure);
    Planet restored;
    ASSERT_TRUE(restored.from_json(world->to_json()));
    EXPECT_DOUBLE_EQ(restored.estimate_surface_temperature(), 280);
    EXPECT_EQ(restored.atm->comp->to_json(), authored);
    EXPECT_EQ(restored.atm->pressure_model, world->atm->pressure_model);
    world->temperature = 300;
    world->apply_cosmic_shoreline();
    EXPECT_DOUBLE_EQ(world->estimate_surface_temperature(), 300);
    EXPECT_GT(world->get_surface_pressure(), pressure);
}

TEST_F(PlanetClassificationEvidenceTest, ColumnHumidityControlsVaporAndSeasonalDiagnosticsWithoutLosingWater)
{
    Planet* world = make_planet(make_star());
    world->temperature = 280;
    world->temperature_supplied = true;
    AtmosphericInventory inventory;
    const auto moist = CosmicShore::estimate_atmosphere(*static_cast<Star*>(world->get_light_center()), *world, inventory);
    ASSERT_GT(moist.water_moles, 0);
    ASSERT_TRUE(inventory.from_json({{"water_column_humidity", "0?"}}));
    const auto dry = CosmicShore::estimate_atmosphere(*static_cast<Star*>(world->get_light_center()), *world, inventory);
    EXPECT_DOUBLE_EQ(dry.water_moles, 0);
    EXPECT_GT(dry.diagnostics["water_partition"]["surface_condensed_mass_fraction"].get<double>(),
        moist.diagnostics["water_partition"]["surface_condensed_mass_fraction"].get<double>());
    ThermalOrbit orbit;
    orbit.period = oneyear;
    const auto moist_season = CosmicShore::seasonal_volatiles(moist.diagnostics, orbit, 280, oneday);
    const auto dry_season = CosmicShore::seasonal_volatiles(dry.diagnostics, orbit, 280, oneday);
    ASSERT_TRUE(moist_season.is_object());
    ASSERT_TRUE(dry_season.is_object());
    EXPECT_GT(moist_season["gas_column_pa"]["H2O"].get<double>(), 0);
    EXPECT_DOUBLE_EQ(dry_season["gas_column_pa"]["H2O"].get<double>(), 0);
}

TEST_F(PlanetClassificationEvidenceTest, Co2CondensationAllowsWaterToReequilibrateAtItsPartialPressure)
{
    Planet* world = make_planet(make_star());
    world->temperature = 180;
    world->temperature_supplied = true;
    AtmosphericInventory inventory;
    const auto estimate = CosmicShore::estimate_atmosphere(*static_cast<Star*>(world->get_light_center()), *world, inventory);
    ASSERT_TRUE(estimate.valid);
    const double moles = estimate.co2_moles + estimate.nitrogen_moles + estimate.water_moles;
    ASSERT_GT(moles, 0);
    const double partial = estimate.pressure * estimate.water_moles / moles;
    const double saturation = inventory.water_column_humidity * 611.657
        * std::exp(51060 / 8.314462618 * (1 / 273.16 - 1 / 180.0));
    EXPECT_NEAR(partial, saturation, saturation * 1e-9);
    EXPECT_GT(estimate.diagnostics["reservoir_mass_fractions"]["CO2"]["surface_storage"].get<double>(), 0);
}

TEST_F(PlanetClassificationEvidenceTest, WaterPartitionSeparatesDeepStorageAndRetainsAllSurfaceAlternative)
{
    Star* host = make_star();
    host->stellar_age = {{"value_gyr", 4.5}, {"source", "Earth_calibration_fixture"}};
    Planet* world = make_planet(host);
    auto scenario = CosmicShore::default_inventory(*host, *world);
    const auto estimate = CosmicShore::estimate_atmosphere(*host, *world, scenario);
    ASSERT_TRUE(estimate.valid);
    const auto& partition = estimate.diagnostics["water_partition"];
    const double deep = partition["interior_recycled_mass_fraction"].get<double>();
    const double surface = partition["surface_condensed_mass_fraction"].get<double>();
    const double condensed = estimate.diagnostics["reservoir_mass_fractions"]["H2O"]["surface_storage"].get<double>();
    EXPECT_GT(deep, surface);
    EXPECT_NEAR(deep + surface, condensed, 1e-18);
    const auto water = CosmicShore::estimate_surface_water(*world, estimate.diagnostics);
    ASSERT_TRUE(water.valid);
    EXPECT_DOUBLE_EQ(water.diagnostics["surface_mass_fraction"].get<double>(), surface);
    EXPECT_NEAR(water.diagnostics["interior_storage_mass_fraction"].get<double>(), deep, 1e-18);
    scenario.surface_water_share = 1;
    const auto all = CosmicShore::estimate_atmosphere(*host, *world, scenario);
    EXPECT_DOUBLE_EQ(all.diagnostics["water_partition"]["interior_recycled_mass_fraction"].get<double>(), 0);
    EXPECT_GT(CosmicShore::estimate_surface_water(*world, all.diagnostics).diagnostics["surface_mass_fraction"].get<double>(), surface);
    // The Earth-scale accessible inventory and pressure calibration survive the split.
    AtmosphericInventory original;
    EXPECT_NEAR(estimate.pressure, CosmicShore::estimate_atmosphere(*host, *world, original).pressure, 1e-7);
}

TEST_F(PlanetClassificationEvidenceTest, CurrentClimatePublishesSeasonalPhaseDiagnosticsWithoutReplacingMeanBudget)
{
    Planet* world = make_planet(make_star());
    world->user_added = true;
    world->orbit->eccentricity = .3;
    world->apply_cosmic_shoreline();
    ASSERT_NE(world->atm, nullptr);
    const double pressure = world->get_surface_pressure();
    const json ledger = world->atm->pressure_model["reservoir_mass_fractions"];
    const auto current = world->current_local_climate();
    EXPECT_TRUE(current.current_conditions);
    const json seasonal = world->atm->pressure_model["seasonal_conditions"];
    ASSERT_TRUE(seasonal.is_object());
    EXPECT_TRUE(seasonal["current_temperature_k"].is_number());
    EXPECT_TRUE(seasonal["gas_column_pa"]["H2O"].is_number());
    EXPECT_DOUBLE_EQ(world->get_surface_pressure(), pressure);
    EXPECT_EQ(world->atm->pressure_model["reservoir_mass_fractions"], ledger);
    world->current_local_climate();
    EXPECT_EQ(world->atm->pressure_model["seasonal_conditions"], seasonal);
    world->apply_cosmic_shoreline();
    EXPECT_FALSE(world->atm->pressure_model.contains("seasonal_conditions"));
    world->current_local_climate();
    EXPECT_EQ(world->atm->pressure_model["seasonal_conditions"], seasonal);
}

TEST(SeasonalVolatilesTest, PeriodicHistoryConservesSpeciesAndBuffersEccentricSeasons)
{
    ThermalOrbit orbit;
    orbit.period = 365.25 * 86400;
    orbit.eccentricity = .6;
    const json budget = {{"phase_available_column_pa", json::array({1e5, 1e5, 1e7})}};
    const auto fast = CosmicShore::seasonal_volatiles(budget, orbit, 280, 86400);
    const auto buffered = CosmicShore::seasonal_volatiles(budget, orbit, 280, 10 * orbit.period);
    EXPECT_LT(buffered["maximum_temperature_k"].get<double>() - buffered["minimum_temperature_k"].get<double>(),
        (fast["maximum_temperature_k"].get<double>() - fast["minimum_temperature_k"].get<double>()) / 10);
    EXPECT_GT(fast["frozen_temperature_time_fraction"].get<double>(), 0);
    EXPECT_GT(fast["condensed_liquid_time_fraction"].get<double>(), 0);
    std::vector<json> trajectory;
    const char* species[] = {"CO2", "N2", "H2O"};
    for (int phase = 0; phase < 32; ++phase)
    {
        orbit.mean_anomaly = 2 * _pi * phase / 32;
        const auto state = CosmicShore::seasonal_volatiles(budget, orbit, 280, .05 * orbit.period);
        ASSERT_TRUE(state.is_object());
        EXPECT_LT(state["periodic_closure_relative"].get<double>(), 1e-10);
        for (int i = 0; i < 3; ++i)
        {
            const double gas = state["gas_column_pa"][species[i]].get<double>();
            const double condensed = state["condensed_column_pa"][species[i]].get<double>();
            EXPECT_GE(gas, 0);
            EXPECT_GE(condensed, 0);
            EXPECT_NEAR(gas + condensed, budget["phase_available_column_pa"][i].get<double>(), 1e-8);
        }
        trajectory.push_back(state);
    }
    // Reverse time jumps reproduce the same history instead of resetting a time-step state.
    for (int phase = 31; phase >= 0; --phase)
    {
        orbit.mean_anomaly = 2 * _pi * phase / 32;
        EXPECT_EQ(CosmicShore::seasonal_volatiles(budget, orbit, 280, .05 * orbit.period), trajectory[phase]);
    }
    // With negligible thermal lag, equal temperatures on the two orbital legs
    // still carry different vapor columns because exchange takes finite time.
    orbit.mean_anomaly = .5;
    const auto cooling = CosmicShore::seasonal_volatiles(budget, orbit, 280, 1);
    orbit.mean_anomaly = -.5;
    const auto warming = CosmicShore::seasonal_volatiles(budget, orbit, 280, 1);
    EXPECT_NEAR(cooling["current_temperature_k"].get<double>(), warming["current_temperature_k"].get<double>(), 1e-6);
    EXPECT_GT(cooling["gas_column_pa"]["H2O"].get<double>(), warming["gas_column_pa"]["H2O"].get<double>() * 1.1);
    orbit.eccentricity = 0;
    orbit.period = 3600;
    const auto short_orbit = CosmicShore::seasonal_volatiles(budget, orbit, 280, 1e12);
    EXPECT_NEAR(short_orbit["minimum_temperature_k"].get<double>(), 280, 1e-8);
    EXPECT_NEAR(short_orbit["maximum_temperature_k"].get<double>(), 280, 1e-8);
    EXPECT_LT(short_orbit["periodic_closure_relative"].get<double>(), 1e-10);
    orbit.eccentricity = 1;
    EXPECT_TRUE(CosmicShore::seasonal_volatiles(budget, orbit, 280, 1).is_null());
}

TEST_F(PlanetClassificationEvidenceTest, InvalidAtmosphereInputsPreservePriorPressure)
{
    Planet* world = make_planet(make_star());
    world->user_added = true;
    world->ensure_atmosphere()->surface_pressure = 12345;
    world->atm->pressure_model = {{"inventory", {{"water_mass_fraction", -1}}}};
    world->apply_cosmic_shoreline();
    EXPECT_DOUBLE_EQ(world->get_surface_pressure(), 12345);
    world->atm->pressure_model = nullptr;
    world->mass = NAN;
    world->apply_cosmic_shoreline();
    EXPECT_DOUBLE_EQ(world->get_surface_pressure(), 12345);
    AtmosphericInventory inventory;
    EXPECT_FALSE(inventory.from_json({{"age_gyr", -1}}));
    EXPECT_FALSE(inventory.from_json({{"co2_mass_fraction", 0.8}, {"water_mass_fraction", 0.8}}));
    EXPECT_FALSE(inventory.from_json({{"xuv_scale", "unknown"}}));
    EXPECT_DOUBLE_EQ(inventory.age_gyr, 4.5);
}

TEST_F(PlanetClassificationEvidenceTest, GiantPressureIsACloudReferenceRatherThanASolidSurfaceEstimate)
{
    Star* host = make_star();
    Planet* world = make_planet(host, "Giant", 0.02 * AU);
    world->user_added = true;
    world->mass = jupiter_mass;
    world->volumetric_mean_radius = jupiter_radius;
    world->type = hot_jupiter;
    world->apply_cosmic_shoreline();
    EXPECT_DOUBLE_EQ(world->get_surface_pressure(), 1e5);
    EXPECT_EQ(world->atm->pressure_model["model"], "cloud_reference_v1");
    world->mass = world->volumetric_mean_radius = 0;
    const auto reference = CosmicShore::estimate_atmosphere(*host, *world);
    EXPECT_TRUE(reference.valid);
    EXPECT_DOUBLE_EQ(reference.pressure, 1e5);
}

TEST_F(PlanetClassificationEvidenceTest, DebrisImpactsPreserveSolarReferenceAndValidateScenarioInputs)
{
    Star* host = make_star();
    Planet* world = make_planet(host);
    const auto baseline = CosmicShore::estimate_atmosphere(*host, *world);
    for (double edge : {0.0, -AU, 30 * AU, 100 * AU,
        std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()})
    {
        host->has_disk = true;
        host->disk_inner_edge_sma = edge;
        EXPECT_DOUBLE_EQ(CosmicShore::debris_bombardment_factor(*host), 1);
        const auto same = CosmicShore::estimate_atmosphere(*host, *world);
        EXPECT_DOUBLE_EQ(same.pressure, baseline.pressure);
        EXPECT_EQ(same.diagnostics["reservoir_mass_fractions"], baseline.diagnostics["reservoir_mass_fractions"]);
    }
    host->disk_inner_edge_sma = 30 * AU / 16;
    EXPECT_DOUBLE_EQ(CosmicShore::debris_bombardment_factor(*host), 4);
    host->has_disk = false;
    EXPECT_DOUBLE_EQ(CosmicShore::debris_bombardment_factor(*host), 1);
    AtmosphericInventory parsed;
    EXPECT_TRUE(parsed.from_json({{"impact_flux_scale", "0?"}, {"impactor_water_fraction", "0.2?"}}));
    EXPECT_DOUBLE_EQ(parsed.impact_flux_scale, 0);
    EXPECT_DOUBLE_EQ(parsed.impactor_water_fraction, .2);
    EXPECT_FALSE(parsed.from_json({{"impactor_water_fraction", .99}, {"impactor_co2_fraction", .5}}));
    EXPECT_FALSE(parsed.from_json({{"impact_flux_scale", -1}}));
    AtmosphericInventory restored;
    ASSERT_TRUE(restored.from_json(parsed.to_json()));
    EXPECT_EQ(restored.to_json(), parsed.to_json());
    host->has_disk = true;
    host->disk_inner_edge_sma = 1.5e12;
    const json saved_host = host->to_json();
    for (const json& record : {saved_host, Serialization::expand_output_record(Serialization::output_record(saved_host))})
    {
        Serialization::SaveContext context;
        Star restored_host;
        ASSERT_TRUE(restored_host.from_json(Serialization::expand_record(Serialization::compact_record(record, context), context.header)));
        EXPECT_TRUE(restored_host.has_disk);
        EXPECT_DOUBLE_EQ(restored_host.disk_inner_edge_sma, host->disk_inner_edge_sma);
    }
    Star approximate;
    ASSERT_TRUE(approximate.from_json({{"debris_belt", {{"present", true}, {"inner_edge_m", "1.5e12?"}}}}));
    EXPECT_DOUBLE_EQ(approximate.disk_inner_edge_sma, 1.5e12);
}

TEST_F(PlanetClassificationEvidenceTest, DryDebrisErodesAtmospheresButProtectsDeepWaterAndRespectsCapacity)
{
    Star* host = make_star();
    Planet* world = make_planet(host);
    host->has_disk = true;
    host->disk_inner_edge_sma = 30 * AU / 16;
    AtmosphericInventory scenario;
    scenario.xuv_scale = 0;
    scenario.co2_mass_fraction = 0;
    scenario.surface_water_share = .1;
    scenario.impactor_water_fraction = scenario.impactor_co2_fraction = scenario.impactor_nitrogen_fraction = 0;
    scenario.impact_flux_scale = 0;
    const auto baseline = CosmicShore::estimate_atmosphere(*host, *world, scenario);
    scenario.impact_flux_scale = 1;
    const auto impacted = CosmicShore::estimate_atmosphere(*host, *world, scenario);
    ASSERT_TRUE(impacted.valid);
    EXPECT_LT(impacted.nitrogen_moles, baseline.nitrogen_moles);
    EXPECT_EQ(impacted.diagnostics["water_partition"]["interior_recycled_mass_fraction"],
        baseline.diagnostics["water_partition"]["interior_recycled_mass_fraction"]);
    double lost = 0;
    for (const auto& species : impacted.diagnostics["impacts"]["species"])
        lost += species["original_impact_escape_mass_fraction"].get<double>();
    EXPECT_LE(lost, impacted.diagnostics["impacts"]["erosion_capacity_mass_fraction"].get<double>());
    scenario.impact_flux_scale = 2;
    EXPECT_LT(CosmicShore::estimate_atmosphere(*host, *world, scenario).nitrogen_moles, impacted.nitrogen_moles);
}

TEST_F(PlanetClassificationEvidenceTest, WetDebrisCanSupplyAnEmptyPlanetAndItsSurfaceWaterBudget)
{
    Star* host = make_star();
    Planet* world = make_planet(host, "Strong retention", 10 * AU);
    world->mass = 10 * earth_mass;
    world->volumetric_mean_radius = 2 * earth_radius;
    AtmosphericInventory scenario;
    scenario.co2_mass_fraction = scenario.nitrogen_mass_fraction = scenario.water_mass_fraction = 0;
    scenario.xuv_scale = 0;
    const auto empty = CosmicShore::estimate_atmosphere(*host, *world, scenario);
    EXPECT_DOUBLE_EQ(empty.pressure, 0);
    host->has_disk = true;
    host->disk_inner_edge_sma = 3 * AU;
    const auto delivered = CosmicShore::estimate_atmosphere(*host, *world, scenario);
    ASSERT_TRUE(delivered.valid);
    EXPECT_GT(delivered.pressure, 0);
    EXPECT_GT(delivered.diagnostics["reservoir_mass_fractions"]["H2O"]["surface_storage"].get<double>(), 0);
    const auto surface = CosmicShore::estimate_surface_water(*world, delivered.diagnostics);
    ASSERT_TRUE(surface.valid);
    EXPECT_GT(surface.diagnostics["equivalent_depth_m"].get<double>(), 0);
}

TEST_F(PlanetClassificationEvidenceTest, DebrisBudgetsConserveDeliveredAndOriginalSpeciesAcrossRegimes)
{
    Star* host = make_star();
    Planet* world = make_planet(host);
    host->has_disk = true;
    host->disk_inner_edge_sma = 1.5e12;
    for (double distance : {.1, 1.0, 10.0, 50.0})
    {
        world->orbit->semimajor_axis = distance * AU;
        for (double mass : {.1, 1.0, 8.0})
        {
            world->mass = mass * earth_mass;
            world->volumetric_mean_radius = std::pow(mass, .4) * earth_radius;
            for (double age : {0.0, .01, 4.5, 13.8})
            {
                AtmosphericInventory inventory;
                inventory.age_gyr = age;
                inventory.surface_water_share = .2;
                const auto estimate = CosmicShore::estimate_atmosphere(*host, *world, inventory);
                ASSERT_TRUE(estimate.valid) << estimate.diagnostics.dump();
                EXPECT_TRUE(std::isfinite(estimate.pressure));
                for (const auto& ledger : estimate.diagnostics["reservoir_mass_fractions"])
                {
                    double total = 0;
                    for (const char* key : {"mantle", "atmosphere", "surface_storage", "escaped"})
                    {
                        const double value = ledger[key].get<double>();
                        EXPECT_GE(value, 0);
                        total += value;
                    }
                    EXPECT_NEAR(total, ledger["initial"].get<double>() + ledger["delivered"].get<double>(), 1e-14);
                }
                EXPECT_EQ(json::parse(estimate.diagnostics.dump()), estimate.diagnostics);
            }
        }
    }
}

TEST_F(PlanetClassificationEvidenceTest, BeltEditsInvalidateWaterBudgetsAndPreserveAuthoredValues)
{
    Star* host = make_star();
    Planet* world = make_planet(host);
    world->user_added = true;
    world->apply_cosmic_shoreline();
    const json original_state = world->atm->pressure_model["input_state"];
    const double original_pressure = world->get_surface_pressure();
    host->has_disk = true;
    host->disk_inner_edge_sma = 1.5e12;
    ASSERT_TRUE(world->estimate_surface_water());
    EXPECT_NE(world->surface_water_model["input_state"], original_state);
    world->apply_cosmic_shoreline();
    EXPECT_NE(world->get_surface_pressure(), original_pressure);
    const double new_pressure = world->get_surface_pressure();
    world->apply_cosmic_shoreline();
    EXPECT_DOUBLE_EQ(world->get_surface_pressure(), new_pressure);
    Serialization::SaveContext context;
    Planet restored;
    ASSERT_TRUE(restored.from_json(Serialization::expand_record(
        Serialization::compact_record(world->to_json(), context), context.header)));
    restored.orbit->center = world->orbit->center;
    restored.cenobj = world->cenobj;
    SaveModels::restore(restored);
    EXPECT_EQ(restored.atm->pressure_model["inventory"], world->atm->pressure_model["inventory"]);
    EXPECT_EQ(restored.atm->pressure_model["reservoir_mass_fractions"],
        world->atm->pressure_model["reservoir_mass_fractions"]);
    EXPECT_DOUBLE_EQ(restored.atm->surface_pressure, world->atm->surface_pressure);
    world->atm->pressure_supplied = true;
    world->atm->surface_pressure = 12345;
    world->has_water_supplied = true;
    world->has_water = .42;
    host->disk_inner_edge_sma = AU;
    world->apply_cosmic_shoreline();
    EXPECT_FALSE(world->estimate_surface_water());
    EXPECT_DOUBLE_EQ(world->get_surface_pressure(), 12345);
    EXPECT_FLOAT_EQ(world->has_water, .42f);
}

TEST_F(PlanetClassificationEvidenceTest, TauCetiBeltChangesSecondaryReservoirsWithConservedWater)
{
    Star* host = make_star("Tau Ceti", .783 * solar_mass);
    strcpy(host->spectral_type, "G8.5 V");
    host->temperature = 5344;
    host->absolute_magnitude = 3.5 - 5 * std::log10(3.65) + 5;
    host->metallicity = -.52;
    host->metallicity_ratio = MetallicityRatio::FeH;
    host->stellar_age = {{"value_gyr", 7.63}, {"source", "Pagano_2015_Tau_Ceti"}, {"estimated", false}};
    host->has_disk = true;
    host->disk_inner_edge_sma = 1.5e12;
    Planet* world = make_planet(host, "Tau Ceti f scenario", 1.334 * AU);
    world->orbit->eccentricity = .16;
    world->mass = 6.870596 * earth_mass;
    world->volumetric_mean_radius = 1.7 * earth_radius;
    AtmosphericInventory inventory = CosmicShore::default_inventory(*host, *world);
    inventory.impact_flux_scale = 0;
    const auto baseline = CosmicShore::estimate_atmosphere(*host, *world, inventory);
    inventory.impact_flux_scale = 1;
    const auto impacted = CosmicShore::estimate_atmosphere(*host, *world, inventory);
    ASSERT_TRUE(impacted.valid);
    EXPECT_TRUE(impacted.diagnostics["impacts"]["active"].get<bool>());
    EXPECT_NE(impacted.nitrogen_moles, baseline.nitrogen_moles);
    EXPECT_EQ(impacted.diagnostics["water_partition"]["interior_recycled_mass_fraction"],
        baseline.diagnostics["water_partition"]["interior_recycled_mass_fraction"]);
    std::cout << "Tau Ceti f physical-input scenario: " << json({
        {"before_bar", baseline.pressure / 1e5}, {"after_bar", impacted.pressure / 1e5},
        {"before_water", baseline.diagnostics["water_partition"]},
        {"after_water", impacted.diagnostics["water_partition"]},
        {"impacts", impacted.diagnostics["impacts"]}}).dump() << '\n';
}

TEST_F(PlanetClassificationEvidenceTest, LegacyDefaultInventoriesStillFollowNewStellarInputs)
{
    Star* host = make_star();
    Planet* world = make_planet(host);
    world->user_added = true;
    world->apply_cosmic_shoreline();
    for (const char* field : {"impact_flux_scale", "impactor_water_fraction", "impactor_co2_fraction", "impactor_nitrogen_fraction"})
    {
        world->atm->pressure_model["inventory"].erase(field);
        world->atm->pressure_model["default_inventory"].erase(field);
    }
    host->stellar_age = {{"value_gyr", 10.0}, {"source", "test_age"}, {"estimated", false}};
    world->apply_cosmic_shoreline();
    EXPECT_DOUBLE_EQ(world->atm->pressure_model["inventory"]["age_gyr"].get<double>(), 10);
    EXPECT_EQ(world->atm->pressure_model["inventory_source"], "default_scenario");
}

TEST_F(PlanetClassificationEvidenceTest, ReservoirDiagnosticsConserveInventoriesAcrossAgeAndIrradiation)
{
    Star* host = make_star();
    Planet* world = make_planet(host);
    for (double distance : {0.1, 0.723, 1.0, 1.524, 10.0, 50.0})
    {
        world->orbit->semimajor_axis = distance * AU;
        for (double age : {0.0, 0.001, 0.15, 4.5, 13.8})
        {
            AtmosphericInventory inventory;
            inventory.age_gyr = age;
            const auto estimate = CosmicShore::estimate_atmosphere(*host, *world, inventory);
            ASSERT_TRUE(estimate.valid) << estimate.diagnostics.dump();
            EXPECT_TRUE(std::isfinite(estimate.pressure));
            EXPECT_GE(estimate.pressure, 0);
            EXPECT_LE(estimate.pressure, CosmicShore::pressure_ceiling);
            for (const auto& ledger : estimate.diagnostics["reservoir_mass_fractions"])
            {
                double total = 0;
                for (const char* key : {"mantle", "atmosphere", "surface_storage", "escaped"})
                {
                    const double fraction = ledger[key].get<double>();
                    EXPECT_GE(fraction, 0);
                    total += fraction;
                }
                EXPECT_NEAR(total, ledger["initial"].get<double>(), 1e-14);
            }
        }
    }
}

TEST_F(PlanetClassificationEvidenceTest, ScenarioAgeAndCompactSavesRetainModelInputs)
{
    Star* host = make_star();
    host->fictional_origin = {{"age_gyr", 1.25}};
    Planet* world = make_planet(host);
    world->user_added = true;
    world->apply_cosmic_shoreline();
    EXPECT_DOUBLE_EQ(world->atm->pressure_model["inventory"]["age_gyr"].get<double>(), 1.25);
    EXPECT_EQ(world->atm->pressure_model["age_origin"], "stellar_formation_scenario");
    world->atm->pressure_model["inventory"]["age_gyr"] = 0.5;
    world->apply_cosmic_shoreline();
    EXPECT_DOUBLE_EQ(world->atm->pressure_model["inventory"]["age_gyr"].get<double>(), 0.5);
    Serialization::SaveContext context;
    const json compact = Serialization::compact_record(world->to_json(), context);
    Planet restored;
    ASSERT_TRUE(restored.from_json(Serialization::expand_record(compact, context.header)));
    ASSERT_NE(restored.atm, nullptr);
    restored.orbit->center = world->orbit->center;
    restored.cenobj = world->cenobj;
    SaveModels::restore(restored);
    EXPECT_EQ(restored.atm->pressure_model["inventory"], world->atm->pressure_model["inventory"]);
    EXPECT_EQ(restored.atm->pressure_model["reservoir_mass_fractions"],
        world->atm->pressure_model["reservoir_mass_fractions"]);
    EXPECT_DOUBLE_EQ(restored.atm->surface_pressure, world->atm->surface_pressure);
    EXPECT_FALSE(restored.atm->pressure_supplied);
}

TEST_F(PlanetClassificationEvidenceTest, PublishedStellarAgesDriveEscapeAndPersistAcrossSaves)
{
    Star* host = make_star();
    Planet* world = make_planet(host);
    host->stellar_age = {{"value_gyr", 1.0}, {"source", "published_example"}, {"estimated", false}};
    const auto young = CosmicShore::estimate_atmosphere(*host, *world);
    host->stellar_age["value_gyr"] = 10.0;
    const auto old = CosmicShore::estimate_atmosphere(*host, *world);
    EXPECT_DOUBLE_EQ(old.diagnostics["inventory"]["age_gyr"].get<double>(), 10);
    EXPECT_EQ(old.diagnostics["age_origin"], "published_example");
    EXPECT_NE(young.pressure, old.pressure);
    Star restored;
    ASSERT_TRUE(restored.from_json(host->to_json()));
    EXPECT_EQ(restored.stellar_age, host->stellar_age);
    json uncertain = host->to_json();
    uncertain["stellar_age"]["value_gyr"] = "8.7?";
    ASSERT_TRUE(restored.from_json(uncertain));
    EXPECT_DOUBLE_EQ(restored.estimate_age_gyr(), 8.7);
    restored.stellar_age["value_gyr"] = 0;
    EXPECT_DOUBLE_EQ(restored.estimate_age_gyr(), 0);
    restored.stellar_age = nullptr;
    const auto prior = restored.age_diagnostics();
    EXPECT_TRUE(prior["estimated"].get<bool>());
    EXPECT_GT(restored.estimate_age_gyr(), 0);
}

TEST_F(PlanetClassificationEvidenceTest, InferenceUsesStellarOrbitForMoonsAndRejectsUnboundOrbits)
{
    Star* host = make_star();
    Planet* primary = make_planet(host);
    Planet* moon = make_planet(host);
    moon->orbit->center = primary;
    moon->orbit->semimajor_axis = 384400000;
    EXPECT_DOUBLE_EQ(CosmicShore::estimate_atmosphere(*host, *moon).pressure,
        CosmicShore::estimate_atmosphere(*host, *primary).pressure);
    primary->orbit->eccentricity = 0.6;
    const auto eccentric = CosmicShore::estimate_atmosphere(*host, *primary);
    EXPECT_NEAR(eccentric.diagnostics["flux_earth"].get<double>(), primary->est_bolometric_flux() / 0.8, 1e-12);
    primary->orbit->eccentricity = 1;
    EXPECT_FALSE(CosmicShore::estimate_atmosphere(*host, *primary).valid);
    primary->orbit->eccentricity = 0;
    primary->orbit->semimajor_axis = -AU;
    EXPECT_FALSE(CosmicShore::estimate_atmosphere(*host, *primary).valid);
}

TEST_F(PlanetClassificationEvidenceTest, SurfaceWaterTracksRetainedCondensateRatherThanRandomDraws)
{
    Star* host = make_star();
    Planet* world = make_planet(host);
    world->user_added = true;
    world->apply_cosmic_shoreline();
    ASSERT_TRUE(world->surface_water_model.is_object());
    const double depth = world->surface_water_model["equivalent_depth_m"].get<double>();
    const double coverage = world->surface_water_model["coverage_fraction"].get<double>();
    EXPECT_GT(depth, 1000);
    EXPECT_LT(depth, 3000);
    EXPECT_GT(coverage, 0.5);
    EXPECT_LT(coverage, 0.9);
    const float level = world->has_water;
    const bool saved_randomize = randomize_txgen;
    randomize_txgen = true;
    for (int i = 0; i < 3; ++i)
    {
        world->estimate_habitability();
        EXPECT_FLOAT_EQ(world->has_water, level);
    }
    randomize_txgen = saved_randomize;
    world->atm->pressure_model["inventory"]["water_mass_fraction"] = 0;
    world->apply_cosmic_shoreline();
    EXPECT_FLOAT_EQ(world->has_water, 0);
    EXPECT_DOUBLE_EQ(world->surface_water_model["equivalent_depth_m"].get<double>(), 0);
}

TEST_F(PlanetClassificationEvidenceTest, EarthOceanVolumeFallsNearObservedCoverage)
{
    Star* host = make_star();
    Planet* world = make_planet(host);
    const double ocean_volume_m3 = 1.335e18;
    const double water_fraction = ocean_volume_m3 * 1000 / (world->mass * .001);
    AtmosphericInventory inventory;
    const json budget = {{"inventory", inventory.to_json()},
        {"reservoir_mass_fractions", {{"H2O", {{"surface_storage", water_fraction}}}}}};
    const auto surface = CosmicShore::estimate_surface_water(*world, budget);
    ASSERT_TRUE(surface.valid);
    EXPECT_EQ(surface.diagnostics.at("terrain"), "etopo_basin_prior");
    EXPECT_NEAR(surface.diagnostics.at("coverage_fraction").get<double>(), .71, .01);
    EXPECT_NEAR(surface.diagnostics.at("equivalent_depth_m").get<double>(), 2617, 5);
}

TEST_F(PlanetClassificationEvidenceTest, SolarCatalogExposesDistinctWaterReferenceScenarios)
{
    Star* sun = make_star("Sun");
    CatalogReader reader;
    ASSERT_GT(reader.read_local_planets(cels, MAX_CELOBJS, sun), 0);
    Planet* earth = nullptr;
    Planet* mars = nullptr;
    for (int i = 1; i < ncelobjs; ++i)
    {
        if (cels[i]->typeclass() != class_planet) continue;
        if (!std::strcmp(cels[i]->name, "Earth")) earth = static_cast<Planet*>(cels[i]);
        if (!std::strcmp(cels[i]->name, "Mars")) mars = static_cast<Planet*>(cels[i]);
    }
    ASSERT_NE(earth, nullptr);
    ASSERT_NE(mars, nullptr);
    const auto earth_water = CosmicShore::surface_water_reference(*earth);
    ASSERT_TRUE(earth_water.is_object());
    EXPECT_NEAR(earth_water.at("ocean_coverage").get<double>(), .71, .005);
    const auto mars_water = CosmicShore::surface_water_reference(*mars);
    ASSERT_TRUE(mars_water.is_object());
    EXPECT_DOUBLE_EQ(mars_water.at("modern").at("liquid_coverage").get<double>(), 0);
    EXPECT_NEAR(mars_water.at("modern").at("polar_deposit_footprint").get<double>(), .015, .001);
    EXPECT_DOUBLE_EQ(mars_water.at("modern").at("polar_equivalent_depth_m").get<double>(), 22);
    const auto& ancient = mars_water.at("ancient");
    EXPECT_NEAR(ancient.at("pooled_coverage").get<double>(), .2304, .003);
    EXPECT_NEAR(ancient.at("waterline_m").get<double>(), -3452, 25);
    EXPECT_NEAR(ancient.at("coverage_range")[0].get<double>(), .148, .003);
    EXPECT_NEAR(ancient.at("coverage_range")[1].get<double>(), .325, .003);
    EXPECT_DOUBLE_EQ(earth->get_surface_pressure(), 101325);
    EXPECT_DOUBLE_EQ(mars->get_surface_pressure(), 636);

    Planet restored;
    ASSERT_TRUE(restored.from_json(mars->to_json()));
    EXPECT_EQ(CosmicShore::surface_water_reference(restored), mars_water);
    EXPECT_DOUBLE_EQ(restored.get_surface_pressure(), 636);
    EXPECT_TRUE(CosmicShore::surface_water_reference(*make_planet(sun, "Mars")).is_null());
}

TEST_F(PlanetClassificationEvidenceTest, BasinVolumeAndSurfacePartitionControlTheWaterline)
{
    Star* host = make_star();
    Planet* world = make_planet(host);
    AtmosphericInventory inventory;
    auto budget = CosmicShore::estimate_atmosphere(*host, *world, inventory);
    std::vector<double> heights;
    for (int i = 0; i < 1024; ++i) heights.push_back((i + 0.5) / 1024);
    const auto first = CosmicShore::estimate_surface_water(*world, budget.diagnostics, heights);
    ASSERT_TRUE(first.valid);
    EXPECT_NEAR(first.diagnostics["equivalent_depth_m"].get<double>(),
        first.diagnostics["represented_depth_m"].get<double>(), 1e-8);
    const double coverage = first.diagnostics["coverage_fraction"].get<double>();
    EXPECT_GT(coverage, 0);
    EXPECT_LT(coverage, 1);
    inventory.water_mass_fraction *= 2;
    budget = CosmicShore::estimate_atmosphere(*host, *world, inventory);
    const auto wetter = CosmicShore::estimate_surface_water(*world, budget.diagnostics, heights);
    EXPECT_GT(wetter.diagnostics["coverage_fraction"].get<double>(), coverage);
    inventory.surface_water_share = 0.1;
    budget = CosmicShore::estimate_atmosphere(*host, *world, inventory);
    EXPECT_LT(CosmicShore::estimate_surface_water(*world, budget.diagnostics, heights).level, first.level);
    inventory.surface_water_share = 0;
    budget = CosmicShore::estimate_atmosphere(*host, *world, inventory);
    const auto interior = CosmicShore::estimate_surface_water(*world, budget.diagnostics, heights);
    EXPECT_FLOAT_EQ(interior.level, 0);
    EXPECT_GT(interior.diagnostics["interior_storage_mass_fraction"].get<double>(), 0);
    EXPECT_FALSE(CosmicShore::estimate_surface_water(*world, budget.diagnostics, {NAN}).valid);
}

TEST_F(PlanetClassificationEvidenceTest, WaterEstimationPreservesSuppliedLevelsAndAtmosphericPressure)
{
    Planet* world = make_planet(make_star());
    world->user_added = true;
    world->ensure_atmosphere()->from_json({{"surface_pressure", 5e5}});
    for (float level : {0.0f, 0.42f, 1.0f})
    {
        world->has_water = level;
        world->has_water_supplied = true;
        EXPECT_FALSE(world->estimate_surface_water());
        world->estimate_habitability();
        EXPECT_FLOAT_EQ(world->has_water, level);
        EXPECT_DOUBLE_EQ(world->get_surface_pressure(), 5e5);
    }
    ASSERT_TRUE(world->estimate_surface_water(true));
    EXPECT_FALSE(world->has_water_supplied);
    EXPECT_DOUBLE_EQ(world->get_surface_pressure(), 5e5);
    EXPECT_TRUE(world->atm->pressure_supplied);
}

TEST_F(PlanetClassificationEvidenceTest, WaterBudgetReuseInvalidatesOnGeometryAndInventoryEdits)
{
    Star* host = make_star();
    Planet* world = make_planet(host);
    world->user_added = true;
    world->apply_cosmic_shoreline();
    ASSERT_EQ(world->surface_water_model["input_state"], world->atm->pressure_model["input_state"]);
    const json original = world->surface_water_model["input_state"];
    world->mass *= 1.4;
    ASSERT_TRUE(world->estimate_surface_water());
    EXPECT_NE(world->surface_water_model["input_state"], original);
    EXPECT_DOUBLE_EQ(world->surface_water_model["basis"]["mass_g"].get<double>(), world->mass);
    const double depth = world->surface_water_model["equivalent_depth_m"];
    world->atm->pressure_model["inventory"]["water_mass_fraction"] = .001;
    ASSERT_TRUE(world->estimate_surface_water());
    EXPECT_GT(world->surface_water_model["equivalent_depth_m"].get<double>(), depth);
    const json previous = world->surface_water_model["input_state"];
    world->orbit->semimajor_axis *= 4;
    ASSERT_TRUE(world->estimate_surface_water());
    EXPECT_NE(world->surface_water_model["input_state"], previous);
    AtmosphericInventory inventory;
    ASSERT_TRUE(inventory.from_json(world->atm->pressure_model["inventory"]));
    const auto fresh = CosmicShore::estimate_atmosphere(*host, *world, inventory);
    const auto water = CosmicShore::estimate_surface_water(*world, fresh.diagnostics);
    EXPECT_DOUBLE_EQ(water.diagnostics["equivalent_depth_m"].get<double>(),
        world->surface_water_model["equivalent_depth_m"].get<double>());
}

TEST_F(PlanetClassificationEvidenceTest, SurfaceWaterInputsAndCalibratedLevelsSurviveAllSaveForms)
{
    Planet* world = make_planet(make_star());
    world->user_added = true;
    world->apply_cosmic_shoreline();
    ASSERT_TRUE(world->estimate_surface_water(false, {0.1, 0.2, 0.5, 0.8, 0.9}));
    const float level = world->has_water;
    EXPECT_TRUE(world->estimate_surface_water());
    EXPECT_FLOAT_EQ(world->has_water, level);
    const json saved = world->to_json();
    for (const json& record : {saved, Serialization::expand_output_record(Serialization::output_record(saved))})
    {
        Serialization::SaveContext context;
        const auto packed = Serialization::compact_record(record, context);
        Planet restored;
        ASSERT_TRUE(restored.from_json(Serialization::expand_record(packed, context.header)));
        EXPECT_FALSE(restored.has_water_supplied);
        EXPECT_FLOAT_EQ(restored.has_water, level);
        restored.orbit->center = world->orbit->center;
        restored.cenobj = world->cenobj;
        SaveModels::restore(restored);
        EXPECT_EQ(restored.surface_water_model, world->surface_water_model);
    }
    Planet legacy;
    legacy.from_json({{"has_water", 0}});
    EXPECT_TRUE(legacy.has_water_supplied);
    EXPECT_FLOAT_EQ(legacy.has_water, 0);
    Planet approximate;
    approximate.from_json({{"has_water", "0.42?"}});
    EXPECT_TRUE(approximate.has_water_supplied);
    EXPECT_FLOAT_EQ(approximate.has_water, 0.42f);
    Planet missing;
    missing.from_json({{"has_water", "?"}});
    EXPECT_FALSE(missing.has_water_supplied);
}

TEST_F(PlanetClassificationEvidenceTest, SurfaceWaterNeverCreatesAnAtmosphereAndSupportsFrozenCoverage)
{
    Planet* world = make_planet(make_star(), "Cold", 2 * AU);
    world->user_added = true;
    ASSERT_EQ(world->atm, nullptr);
    ASSERT_TRUE(world->estimate_surface_water());
    EXPECT_EQ(world->atm, nullptr);
    EXPECT_GT(world->has_water, 0);
    EXPECT_TRUE(world->surface_water_model["coverage_includes_ice"].get<bool>());
    world->type = gas_giant;
    EXPECT_FALSE(world->estimate_surface_water(true));
}

TEST_F(PlanetClassificationEvidenceTest, GeneratedTerrainUsesTheBudgetWaterlineBeforeAssigningBiomes)
{
    Planet* world = make_planet(make_star());
    world->user_added = true;
    world->fictitious_map_height = 64;
    world->rnd_seed = 173;
    world->ring_status_known = true;
    world->apply_cosmic_shoreline();
    world->surf_map = new Map(world);
    world->surf_map->generate_rocky_map(world);
    wait_for_texture_tasks();
    ASSERT_TRUE(world->surf_map->is_complete());
    ASSERT_EQ(world->surface_water_model["terrain"], "equal_area_samples");
    EXPECT_NEAR(world->surface_water_model["represented_depth_m"].get<double>(),
        world->surface_water_model["equivalent_depth_m"].get<double>(), 1e-8);
    WaterCoverage measured;
    measured.refresh(world, 0);
    ASSERT_TRUE(measured.editable());
    EXPECT_NEAR(measured.percent(world->has_water) * 0.01,
        world->surface_water_model["coverage_fraction"].get<double>(), 0.05);
    // The measured texture color can change Bond albedo and the climate budget.
    // After that recalculation, repeating the calculation must be stable.
    world->estimate_habitability();
    const float level = world->has_water;
    world->estimate_habitability();
    EXPECT_FLOAT_EQ(world->has_water, level);
}

TEST_F(PlanetClassificationEvidenceTest, FictionalMoonsAreSparseForSmallInnerPlanets)
{
    Star* sun = make_star("Sun");
    Planet* inner = make_planet(sun, "Inner", 0.4 * AU);
    inner->mass = 0.1 * earth_mass;
    inner->volumetric_mean_radius = 0.5 * earth_radius;
    inner->orbit->compute_period(inner->mass);
    Planet* outer = make_planet(sun, "Outer", 5.2 * AU);
    outer->mass = 318 * earth_mass;
    outer->volumetric_mean_radius = 11.2 * earth_radius;
    outer->orbit->compute_period(outer->mass);

    size_t inner_total = 0, outer_total = 0, inner_with_moons = 0;
    for (unsigned int sample = 0; sample < 256; ++sample)
    {
        std::mt19937_64 inner_random(sample), outer_random(sample);
        auto inner_moons = inner->generate_fictional_moons(inner_random);
        auto outer_moons = outer->generate_fictional_moons(outer_random);
        inner_total += inner_moons.size();
        inner_with_moons += !inner_moons.empty();
        outer_total += outer_moons.size();
    }
    EXPECT_LT(inner_with_moons, 26u);
    EXPECT_LT(inner_total, 32u);
    EXPECT_GT(outer_total, 768u);
}

TEST_F(PlanetClassificationEvidenceTest, FictionalMoonsRepeatFromParentSeedAfterOtherGeneration)
{
    auto* sun = make_star("Sun");
    auto* planet = make_planet(sun, "Seeded giant", 5.2 * AU);
    planet->type = gas_giant;
    planet->mass = jupiter_mass;
    planet->volumetric_mean_radius = 11.2 * earth_radius;
    planet->sidereal_rotational_period = 10 * 3600;
    planet->rnd_seed = 91764;
    planet->orbit->compute_period(planet->mass);
    const auto generate = [&]()
    {
        std::mt19937_64 random(planet->texture_seed());
        auto moons = planet->generate_fictional_moons(random);
        nlohmann::json result = nlohmann::json::array();
        for (const auto& moon : moons) result.push_back(moon->to_json());
        return result;
    };
    const auto first = generate();
    ASSERT_FALSE(first.empty());
    auto* other = make_planet(sun, "Unrelated giant", 8 * AU);
    other->mass = jupiter_mass;
    other->volumetric_mean_radius = 11.2 * earth_radius;
    other->orbit->compute_period(other->mass);
    for (unsigned int seed = 0; seed < 8; ++seed)
    {
        std::mt19937_64 random(seed);
        auto moons = other->generate_fictional_moons(random);
        for (int draw = 0; draw < 100; ++draw) frand(0, 1);
    }
    planet->rng.discard(1000);
    EXPECT_EQ(generate(), first);
    EXPECT_EQ(planet->rnd_seed, 91764u);
    planet->rnd_seed = 91765;
    EXPECT_NE(generate(), first);
}

TEST_F(PlanetClassificationEvidenceTest, SolarMetadataPreservesStellarIdentifiersAndValidText)
{
    auto* sun = make_star("Sun");
    sun->catalog_number = "1";
    strcpy(sun->Gliese, "Sun");
    CatalogReader reader;
    EXPECT_EQ(reader.read_local_planets(cels, MAX_CELOBJS, nullptr, sun), 0);
    EXPECT_EQ(sun->catalog_number, "1");
    EXPECT_STREQ(sun->Gliese, "Sun");
    EXPECT_STREQ(sun->Bayer, "");
    EXPECT_STREQ(sun->Flamsteed, "");
    EXPECT_STREQ(sun->spectral_type, "G2V");
    EXPECT_NO_THROW(sun->to_json().dump());
    EXPECT_DOUBLE_EQ(sun->temperature, 5778);
    EXPECT_DOUBLE_EQ(sun->sidereal_rotational_period, 2164000);
    EXPECT_TRUE(sun->known_poles);
    EXPECT_TRUE(sun->lock_equatorial_plane);
    EXPECT_NE(std::find(sun->catalog_aliases.begin(), sun->catalog_aliases.end(), "Sol"), sun->catalog_aliases.end());
}

TEST_F(PlanetClassificationEvidenceTest, PlutoSizedAsteroidLeavesTheSunWithEightPlanets)
{
    Star* sun = make_star("Sun");
    CatalogReader reader;
    ASSERT_EQ(reader.read_local_planets(cels, MAX_CELOBJS, sun), 9);
    Planet* candidate = nullptr;
    for (int i = 1; i < ncelobjs; ++i)
    {
        if (!strcmp(cels[i]->name, "2026 ED138")) candidate = static_cast<Planet*>(cels[i]);
    }
    ASSERT_NE(candidate, nullptr);
    ASSERT_NE(candidate->orbit, nullptr);
    EXPECT_NEAR(candidate->orbit->epoch, 2461200.5, 1e-8);
    EXPECT_NEAR(candidate->volumetric_mean_radius, 564722.36, 1);
    EXPECT_LT(candidate->mass, planet_count_mass_cutoff);
    // JPL Horizons heliocentric J2000 ecliptic vectors at the epoch and one year later.
    const double dates[] = {2461200.5, 2461565.75};
    const Point expected[] = {Point(2.1978008871, -44.5282140674, -15.4689932748),
        Point(3.0367067334, -44.6388448558, -15.2764489483)};
    for (int sample = 0; sample < 2; ++sample)
    {
        candidate->update_location(J2000_TIME_T + (dates[sample] - J2000) * oneday);
        const Point position = candidate->location.local_position;
        EXPECT_NEAR(position.magnitude() / AU, expected[sample].magnitude(), .001);
        EXPECT_NEAR(position.x / AU, -expected[sample].y, .001);
        EXPECT_NEAR(position.y / AU, expected[sample].z, .001);
        EXPECT_NEAR(position.z / AU, expected[sample].x, .001);
    }
    EXPECT_EQ(sun->has_planets, 8);
    EXPECT_EQ(sun->pl_indices.size(), 8u);
    Planet* asteroid = new Planet();
    strcpy(asteroid->name, "Fictional Pluto-sized asteroid");
    asteroid->mass = .0022 * earth_mass;
    asteroid->volumetric_mean_radius = 1188300;
    asteroid->asteroid_no = 999999;
    asteroid->orbit = new Orbit();
    asteroid->orbit->center = sun;
    asteroid->orbit->semimajor_axis = 40 * AU;
    ASSERT_TRUE(append_cel(asteroid));
    asteroid->update_location(J2000_TIME_T);
    EXPECT_LT(asteroid->mass, planet_count_mass_cutoff);
    EXPECT_EQ(sun->has_planets, 8);
    EXPECT_EQ(sun->pl_indices.size(), 8u);
    // The mass cutoff also excludes a small unnamed body without an asteroid number.
    asteroid->asteroid_no = 0;
    asteroid->sync_host_statistics();
    EXPECT_EQ(sun->has_planets, 8);
    EXPECT_EQ(std::count(sun->pl_indices.begin(), sun->pl_indices.end(), asteroid->seqno), 0);
}

TEST_F(PlanetClassificationEvidenceTest, DelayedOrbitSetupRegistersOnePlanetAndTracksItsHost)
{
    Star* first = make_star("First host");
    Star* second = make_star("Second host");
    Planet* planet = new Planet();
    ASSERT_TRUE(append_cel(planet));
    EXPECT_EQ(first->has_planets, 0);
    planet->orbit = new Orbit();
    planet->orbit->center = first;
    planet->mass = earth_mass;
    ASSERT_TRUE(planet->set_habitable_orbit());
    EXPECT_EQ(first->has_planets, 1);
    EXPECT_EQ(first->has_hz_planets, 1);
    EXPECT_EQ(first->pl_indices, std::vector<int>{planet->seqno});
    planet->sync_host_statistics();
    planet->update_location(J2000_TIME_T);
    EXPECT_EQ(first->pl_indices.size(), 1u);
    planet->orbit->center = second;
    planet->update_location(J2000_TIME_T);
    EXPECT_EQ(first->has_planets, 0);
    EXPECT_EQ(first->has_hz_planets, 0);
    EXPECT_TRUE(first->pl_indices.empty());
    EXPECT_EQ(second->has_planets, 1);
    EXPECT_EQ(second->has_hz_planets, 1);
    planet->set_explicit_mass(planet_count_mass_cutoff * .5);
    EXPECT_EQ(second->has_planets, 0);
    planet->set_explicit_mass(planet_count_mass_cutoff);
    EXPECT_EQ(second->has_planets, 1);
    planet->deleted = true;
    planet->sync_host_statistics();
    EXPECT_EQ(second->has_planets, 0);
    EXPECT_EQ(second->has_hz_planets, 0);
}

TEST_F(PlanetClassificationEvidenceTest, OrbitEditsUpdateHzCountsWithoutFollowingOrbitalPhase)
{
    Star* host = make_star("Orbit-edit host");
    Planet* planet = make_planet(host, "Orbit-edit planet", AU);
    EXPECT_EQ(host->has_hz_planets, 1);
    planet->orbit->eccentricity = .7;
    planet->orbit->compute_period(planet->mass);
    for (double phase : {0.0, .25, .5, .75})
    {
        planet->update_location(J2000_TIME_T + phase * planet->orbit->period);
        // At one AU, e=0.7 raises mean irradiation beyond the inner boundary.
        EXPECT_EQ(host->has_hz_planets, 0);
    }
    planet->orbit->eccentricity = 0;
    planet->orbit->semimajor_axis = 4 * AU;
    planet->update_location(J2000_TIME_T);
    EXPECT_EQ(host->has_hz_planets, 0);
    planet->orbit->period = oneyear;
    planet->orbit->compute_semimajor_axis(planet->mass);
    planet->update_location(J2000_TIME_T);
    EXPECT_EQ(host->has_hz_planets, 1);
    planet->orbit->period *= 8; // A resonance selection also changes period before deriving SMA.
    planet->orbit->compute_semimajor_axis(planet->mass);
    planet->sync_host_statistics();
    EXPECT_EQ(host->has_hz_planets, 0);
    ASSERT_TRUE(planet->set_habitable_orbit());
    EXPECT_EQ(host->has_hz_planets, 1);
    host->absolute_magnitude = 0;
    planet->sync_host_statistics();
    EXPECT_EQ(host->has_hz_planets, 0);
    EXPECT_EQ(host->has_planets, 1);
}

TEST_F(PlanetClassificationEvidenceTest, InferredAtmosphereHonorsTheShorelineCeiling)
{
    Planet* world = make_planet(make_star(), "High retention", 0.2 * AU);
    world->user_added = true;
    world->mass = 200 * earth_mass;
    world->volumetric_mean_radius = 2 * earth_radius;
    ASSERT_GT(CosmicShore::calculate_unified_metric(*static_cast<Star*>(world->cenobj), *world), 0);
    world->apply_cosmic_shoreline();
    EXPECT_TRUE(std::isfinite(world->get_surface_pressure()));
    EXPECT_GT(world->get_surface_pressure(), 0);
    EXPECT_LE(world->get_surface_pressure(), 1e8);
}

TEST_F(PlanetClassificationEvidenceTest, ShorelinePreservesSuppliedPressureIncludingVacuumAcrossSaves)
{
    Planet* world = make_planet(make_star(), "Supplied atmosphere", 0.2 * AU);
    world->user_added = true;
    for (double pressure : {0.0, 1.0 * oneatm, 2e8})
    {
        world->ensure_atmosphere()->from_json({{"surface_pressure", pressure}});
        world->apply_cosmic_shoreline();
        EXPECT_DOUBLE_EQ(world->get_surface_pressure(), pressure);
        EXPECT_TRUE(world->atm->pressure_supplied);
        Planet restored;
        restored.from_json(world->to_json());
        ASSERT_NE(restored.atm, nullptr);
        EXPECT_TRUE(restored.atm->pressure_supplied);
        EXPECT_DOUBLE_EQ(restored.get_surface_pressure(), pressure);
    }
    Planet legacy;
    legacy.from_json({{"surface_pressure", 0}});
    ASSERT_NE(legacy.atm, nullptr);
    EXPECT_TRUE(legacy.atm->pressure_supplied);
    EXPECT_DOUBLE_EQ(legacy.get_surface_pressure(), 0);
    world->atm->pressure_supplied = false;
    world->apply_cosmic_shoreline();
    EXPECT_LE(world->get_surface_pressure(), 1e8);
    Planet inferred;
    inferred.from_json(world->to_json());
    ASSERT_NE(inferred.atm, nullptr);
    EXPECT_FALSE(inferred.atm->pressure_supplied);
}

TEST_F(PlanetClassificationEvidenceTest, EstimatedRadiusNeverBecomesObservedDensity)
{
    Planet* planet = make_planet(make_star(), "Estimated radius");
    planet->mass = 3 * earth_mass;
    planet->volumetric_mean_radius = 0;
    planet->mass_evidence = PlanetMeasurement::observed;
    planet->classify(false, false, true);
    EXPECT_EQ(planet->radius_evidence, PlanetMeasurement::estimated);
    EXPECT_FALSE(planet->classification_evidence["density_observed"].get<bool>());
    EXPECT_TRUE(planet->classification_evidence["density_estimated"].get<bool>());
    planet->mass = 20 * earth_mass;
    planet->classify(false, true, true);
    EXPECT_EQ(planet->type, ice_giant);
    EXPECT_EQ(planet->radius_evidence, PlanetMeasurement::estimated);
    EXPECT_FALSE(planet->classification_evidence["density_observed"].get<bool>());
    const json before = planet->classification_evidence;
    planet->classify(false, false, true);
    EXPECT_EQ(planet->classification_evidence, before);
    EXPECT_EQ(planet->atm, nullptr);
}

TEST_F(PlanetClassificationEvidenceTest, MissingPhysicalPropertiesCannotLeaveAStellarType)
{
    Star* host = make_star("Unmeasured planet host");
    for (Planet* body : {static_cast<Planet*>(new Planet()), static_cast<Planet*>(new Moon())})
    {
        body->orbit = new Orbit();
        body->orbit->center = host;
        body->orbit->semimajor_axis = AU;
        append_cel(body);
        EXPECT_EQ(body->type, rocky);
        body->classify();
        EXPECT_EQ(body->type, rocky);
        EXPECT_NE(body->typeclass(), class_star);
        EXPECT_EQ(body->classification_evidence["basis"], "insufficient_planetary_properties");
        EXPECT_EQ(body->atm, nullptr);
    }
}

TEST_F(PlanetClassificationEvidenceTest, MinimumMassAndUncertaintiesSurviveUniverseSaves)
{
    Planet* planet = make_planet(make_star(), "Minimum mass");
    planet->mass = 4 * earth_mass;
    planet->msini = planet->mass;
    planet->mass_error_upper = 0.3 * earth_mass;
    planet->mass_error_lower = -0.2 * earth_mass;
    planet->radius_error_upper = 1000;
    planet->radius_error_lower = -2000;
    planet->classify(false, true, true);
    EXPECT_EQ(planet->mass_evidence, PlanetMeasurement::minimum);
    EXPECT_TRUE(planet->classification_evidence["density_is_lower_bound"].get<bool>());
    EXPECT_FALSE(planet->classification_evidence["density_observed"].get<bool>());
    Planet restored;
    ASSERT_TRUE(restored.from_json(planet->to_json()));
    EXPECT_EQ(restored.mass_evidence, PlanetMeasurement::minimum);
    EXPECT_EQ(restored.radius_evidence, PlanetMeasurement::observed);
    EXPECT_DOUBLE_EQ(restored.mass_error_lower, -0.2 * earth_mass);
    EXPECT_DOUBLE_EQ(restored.radius_error_upper, 1000);
    EXPECT_EQ(restored.classification_evidence, planet->classification_evidence);
}

TEST_F(PlanetClassificationEvidenceTest, ShortPeriodLowMassBodiesDoNotBecomeHotJupiters)
{
    Star* star = make_star();
    Planet* planet = make_planet(star, "Close low-mass planet", 0.02 * AU);
    planet->mass = 10 * earth_mass;
    planet->volumetric_mean_radius = 4 * earth_radius;
    planet->orbit->period = 2 * oneday;
    planet->classify(false, true, true);
    EXPECT_EQ(planet->type, ice_giant);
    star->has_hot_jupiter = true;
    planet->classify(true, true, true);
    EXPECT_EQ(planet->type, ice_giant);
    EXPECT_EQ(planet->atm, nullptr);
}

TEST_F(PlanetClassificationEvidenceTest, OrbitalAncestryUsesTheActualHostAndHandlesCycles)
{
    Star* primary = make_star("Primary");
    Star* secondary = make_star("Secondary");
    secondary->make_companion_of(primary, 'B');
    Planet* planet = make_planet(secondary, "Secondary planet");
    Planet* moon = new Moon();
    moon->mass = lunar_mass;
    moon->volumetric_mean_radius = 1737400;
    moon->orbit = new Orbit();
    moon->orbit->center = planet;
    moon->orbit->semimajor_axis = 384400000;
    moon->orbit->period = 2 * oneday;
    append_cel(moon);
    moon->classify(false, true, true);
    EXPECT_EQ(moon->classification_evidence["host"], "Secondary");
    EXPECT_EQ(moon->type, rocky);
    planet->orbit->center = moon;
    moon->classify(false, false, true);
    EXPECT_TRUE(moon->classification_evidence["irradiation_earth"].is_null());
    EXPECT_EQ(moon->atm, nullptr);
}

TEST_F(PlanetClassificationEvidenceTest, ObservedDensityAndTypeLocksOutrankChemistry)
{
    Star* host = make_star();
    Planet* planet = make_planet(host, "Observed density");
    planet->mass = 8 * earth_mass;
    planet->volumetric_mean_radius = 1.6 * earth_radius;
    for (double metal : {-0.5, 0.0, 0.5})
    {
        host->metallicity = metal;
        host->metallicity_ratio = MetallicityRatio::FeH;
        host->metallicity_source = "NASA pscomppars";
        host->metallicity_error_upper = 0.05;
        host->metallicity_error_lower = -0.05;
        planet->classify(false, true, true);
        EXPECT_EQ(planet->type, rocky);
        EXPECT_FALSE(planet->classification_evidence["metallicity_applied"].get<bool>());
    }
    planet->lock_type = true;
    planet->type = waterworld;
    const json radius_origin = {{"value_m", 2 * earth_radius}, {"evidence", "supplied_estimate"}};
    planet->classification_evidence["catalog_radius"] = radius_origin;
    planet->classify(false, true, true);
    EXPECT_EQ(planet->type, waterworld);
    EXPECT_EQ(planet->classification_evidence["basis"], "explicit_type_lock");
    EXPECT_EQ(planet->classification_evidence["catalog_radius"], radius_origin);
}

TEST_F(PlanetClassificationEvidenceTest, SyntheticModelExercisesValidationAndApplicabilityGates)
{
    struct Directory
    {
        std::filesystem::path original = std::filesystem::current_path();
        std::filesystem::path temporary = std::filesystem::temp_directory_path() /
            ("alienorum_prior_test_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        Directory()
        {
            std::filesystem::create_directories(temporary / "catalogs/NASA");
            std::filesystem::current_path(temporary);
        }
        ~Directory()
        {
            std::filesystem::current_path(original);
            std::filesystem::remove_all(temporary);
        }
    } directory;
    const json model =
    {
        {"schema", 1}, {"enabled", true}, {"improvement_95_percent_host_bootstrap", {0.01, 0.02}},
        {"baseline_coefficients", {-1.0, 0.0, 0.0}}, {"metallicity_coefficients", {-1.0, 0.0, 0.0, 4.0}},
        {"maximum_metallicity_error", 0.2}, {"maximum_mass_relative_error", 0.35},
        {"domain", {{"mass_earth", {1, 30}}, {"irradiation_earth", {0.1, 3000}},
            {"metallicity_dex", {-0.5, 0.5}}, {"temperature_k", {4900, 6300}}}}
    };
    std::ofstream("catalogs/NASA/classification_model.json") << model;
    Star* host = make_star();
    host->metallicity = 0.5;
    host->metallicity_ratio = MetallicityRatio::FeH;
    host->metallicity_source = "NASA pscomppars";
    host->metallicity_error_upper = 0.05;
    host->metallicity_error_lower = -0.05;
    Planet* planet = make_planet(host, "Prior case");
    planet->mass = 3 * earth_mass;
    planet->mass_evidence = PlanetMeasurement::observed;
    planet->mass_error_upper = 0.2 * earth_mass;
    planet->mass_error_lower = -0.2 * earth_mass;
    planet->radius_evidence = PlanetMeasurement::estimated;
    planet->classify(false, false, true);
    EXPECT_EQ(planet->type, ice_giant);
    EXPECT_TRUE(planet->classification_evidence["metallicity_applied"].get<bool>());
    const json first = planet->classification_evidence;
    planet->classify(false, false, true);
    EXPECT_EQ(planet->classification_evidence, first);
    planet->mass_evidence = PlanetMeasurement::estimated;
    planet->msini = 1.5 * earth_mass;
    for (double metal : {-0.5, 0.5})
    {
        host->metallicity = metal;
        planet->type = rocky;
        planet->classify(false, false, true);
        EXPECT_EQ(planet->mass_evidence, PlanetMeasurement::estimated);
        EXPECT_TRUE(planet->classification_evidence["mass_from_rv_inclination"].get<bool>());
        EXPECT_EQ(planet->classification_evidence["metallicity_model"], "validated_large_radius_prior");
        EXPECT_EQ(planet->type, metal < 0 ? rocky : ice_giant);
        EXPECT_EQ(planet->classification_evidence["metallicity_applied"].get<bool>(), metal > 0);
    }
    host->metallicity = .5;
    EXPECT_FALSE(planet_envelope_prior(*host, 3, 1, 0.5).applicable);
    EXPECT_FALSE(planet_envelope_prior(*host, 100, 1, 0.1).applicable);
    host->metallicity_ratio = MetallicityRatio::MH;
    EXPECT_FALSE(planet_envelope_prior(*host, 3, 1, 0.1).applicable);
    host->metallicity_ratio = MetallicityRatio::FeH;
    host->metallicity_source = "XHIP V/137D C";
    EXPECT_FALSE(planet_envelope_prior(*host, 3, 1, 0.1).applicable);
}

TEST_F(PlanetClassificationEvidenceTest, ShippedBalancedModelSuppliesAPriorBeforeEnvelopeEscape)
{
    Star* host = make_star("Balanced model host");
    host->metallicity_ratio = MetallicityRatio::FeH;
    host->metallicity_source = "NASA pscomppars";
    host->metallicity_error_upper = .05;
    host->metallicity_error_lower = -.05;
    Planet* planet = make_planet(host, "Balanced model planet");
    planet->mass = 6 * earth_mass;
    planet->mass_evidence = PlanetMeasurement::observed;
    planet->mass_error_upper = .2 * earth_mass;
    planet->mass_error_lower = -.2 * earth_mass;
    planet->radius_evidence = PlanetMeasurement::estimated;
    const double luminosity = pow(magnbase, 4.74 - host->absolute_magnitude - Star::bolometric_correction(host->temperature));
    planet->orbit->semimajor_axis = AU * sqrt(luminosity / 350);
    double previous_score = 0;
    for (double metal : {-.3, .3})
    {
        host->metallicity = metal;
        const MetallicityPrior prior = planet_envelope_prior(*host, 6, 350, .2 / 6);
        ASSERT_TRUE(prior.applicable);
        EXPECT_TRUE(prior.class_balanced);
        EXPECT_EQ(prior.reason, "balanced_large_radius_prior");
        EXPECT_GT(prior.probability, previous_score);
        previous_score = prior.probability;
        planet->classify(false, false, true);
        EXPECT_TRUE(uses_rocky_map(planet->type));
        EXPECT_EQ(planet->classification_evidence["primordial_envelope"]["outcome"], "secondary_atmosphere");
        EXPECT_DOUBLE_EQ(planet->classification_evidence["primordial_envelope"]["retained_mass_fraction"].get<double>(), 0);
        EXPECT_TRUE(planet->classification_evidence["metallicity_applied"].get<bool>());
        EXPECT_NEAR(planet->classification_evidence["large_radius_score"].get<double>(), prior.probability, 1e-10);
        EXPECT_FALSE(planet->classification_evidence.contains("large_radius_probability"));
        const json first = planet->classification_evidence;
        planet->classify(false, false, true);
        EXPECT_EQ(planet->classification_evidence, first);
    }
    // Direct radius constraints and type locks outrank the population fit.
    host->metallicity = -.3;
    planet->radius_evidence = PlanetMeasurement::observed;
    planet->volumetric_mean_radius = 4 * earth_radius;
    planet->classify(false, false, true);
    EXPECT_TRUE(uses_gaseous_map(planet->type));
    EXPECT_FALSE(planet->classification_evidence["metallicity_applied"].get<bool>());
    planet->volumetric_mean_radius = earth_radius;
    host->metallicity = .3;
    planet->classify(false, false, true);
    EXPECT_TRUE(uses_rocky_map(planet->type));
    EXPECT_FALSE(planet->classification_evidence["metallicity_applied"].get<bool>());
    planet->radius_evidence = PlanetMeasurement::estimated;
    planet->type = waterworld;
    planet->lock_type = true;
    planet->classify(false, false, true);
    EXPECT_EQ(planet->type, waterworld);
    host->metallicity_ratio = MetallicityRatio::MH;
    EXPECT_FALSE(planet_envelope_prior(*host, 6, 350, .05).applicable);
    host->metallicity_ratio = MetallicityRatio::FeH;
    EXPECT_TRUE(planet_envelope_prior(*host, 6, 350, .5).formation_scenario);
    EXPECT_FALSE(planet_envelope_prior(*host, 100, 350, .05).applicable);
    host->metallicity_error_upper = NAN;
    EXPECT_TRUE(planet_envelope_prior(*host, 6, 350, .05).formation_scenario);
}

TEST_F(PlanetClassificationEvidenceTest, CoolMetalPoorRvPlanetsUseFormationPriorWithoutObservedRadii)
{
    Star::load_main_seq_dat();
    for (const auto& target : std::vector<std::tuple<const char*, double, double, double, double>>
        {{"Tau Ceti", 6.870596, 3.940812, -.52, .27}, {"82 Eridani", 7.596236, 5.819054, -.42, .35}})
    {
        const auto [name, mass, minimum, metal, flux] = target;
        Star* host = make_star(name);
        strcpy(host->spectral_type, "G8 V");
        host->BV_color = .72;
        host->temperature = 0;
        host->metallicity = metal;
        host->metallicity_ratio = MetallicityRatio::FeH;
        host->metallicity_source = "NASA pscomppars";
        host->metallicity_error_upper = .02;
        host->metallicity_error_lower = -.02;
        const double temperature = host->estimate_temperature();
        const double luminosity = pow(magnbase, 4.74 - host->absolute_magnitude - Star::bolometric_correction(temperature));
        Planet* body = make_planet(host, "Anonymous RV planet", AU * sqrt(luminosity / flux));
        body->mass = mass * earth_mass;
        body->msini = minimum * earth_mass;
        body->mass_evidence = PlanetMeasurement::estimated;
        body->radius_evidence = PlanetMeasurement::estimated;
        body->radius_estimate_supplied = true;
        body->volumetric_mean_radius = 2.04 * earth_radius;
        body->temperature = 280;
        for (cel_obj_type starting_type : {rocky, ice_giant})
        {
            body->type = starting_type;
            body->classify(false, true, true);
            EXPECT_EQ(body->type, rocky) << name;
            EXPECT_TRUE(body->classification_evidence["metallicity_applied"].get<bool>());
            EXPECT_EQ(body->classification_evidence["metallicity_model"], "cool_formation_envelope_prior");
            EXPECT_LT(body->classification_evidence["envelope_score"].get<double>(), .5);
            EXPECT_GT(body->classification_evidence["baseline_envelope_score"].get<double>(), .5);
            EXPECT_FALSE(body->classification_evidence["density_observed"].get<bool>());
            EXPECT_NEAR(body->volumetric_mean_radius / earth_radius, 1.02 * pow(mass, .27), 1e-12);
            EXPECT_DOUBLE_EQ(body->classification_evidence["catalog_radius"]["value_m"].get<double>(), 2.04 * earth_radius);
        }
        Planet restored;
        ASSERT_TRUE(restored.from_json(body->to_json()));
        EXPECT_FALSE(restored.radius_estimate_supplied);
        EXPECT_EQ(restored.classification_evidence["catalog_radius"], body->classification_evidence["catalog_radius"]);
        EXPECT_EQ(restored.radius_evidence, PlanetMeasurement::estimated);
        host->metallicity = 0;
        body->classify(false, false, true);
        EXPECT_EQ(body->type, ice_giant);
        host->metallicity = metal;
        body->mass = body->msini;
        body->mass_evidence = PlanetMeasurement::minimum;
        body->classify(false, false, true);
        EXPECT_TRUE(body->classification_evidence["metallicity_applied"].get<bool>());
        body->set_explicit_radius(earth_radius);
        EXPECT_FALSE(body->radius_estimate_supplied);
    }
}

TEST_F(PlanetClassificationEvidenceTest, CoolPriorJoinsTheEmpiricalModelContinuously)
{
    Star::load_main_seq_dat();
    Star* host = make_star();
    host->metallicity = -.3;
    host->metallicity_ratio = MetallicityRatio::FeH;
    host->metallicity_source = "NASA pscomppars";
    host->metallicity_error_upper = .02;
    host->metallicity_error_lower = -.02;
    for (double flux : {1.0, 2.49})
    {
        auto below = planet_envelope_prior(*host, 6, flux * (1 - 1e-6), .05);
        auto above = planet_envelope_prior(*host, 6, flux * (1 + 1e-6), .05);
        ASSERT_TRUE(below.applicable);
        ASSERT_TRUE(above.applicable);
        EXPECT_NEAR(below.probability, above.probability, 1e-5);
    }
    // Metal-poor stars outside the transit sample still supply a formation prior.
    host->metallicity = -.52;
    host->metallicity_error_upper = host->metallicity_error_lower = NAN;
    auto low = planet_envelope_prior(*host, 8, .3);
    host->metallicity = .3;
    auto high = planet_envelope_prior(*host, 8, .3);
    ASSERT_TRUE(low.applicable);
    ASSERT_TRUE(high.applicable);
    EXPECT_LT(low.probability, high.probability);
    EXPECT_TRUE(low.formation_scenario);
    EXPECT_DOUBLE_EQ(low.empirical_weight, 0);
}

struct SolarPrediction
{
    const char* name;
    cel_obj_type expected;
};

class SolarSystemClassificationTest : public UniverseFixture, public ::testing::WithParamInterface<SolarPrediction>
{
protected:
    std::map<std::string, json> physical_rows;
    std::map<std::string, CelestialObject*> objects;
    Star* sun = nullptr;

    void SetUp() override
    {
        UniverseFixture::SetUp();
        std::ifstream input("catalogs/planets.json");
        ASSERT_TRUE(input.good());
        const json catalog = json::parse(input);
        for (const auto& row : catalog) physical_rows[row.at("BODYNAME").get<std::string>()] = row;
        sun = make_star("Sun");
        objects["Sun"] = sun;
    }

    void TearDown() override
    {
        delete_the_universe();
        UniverseFixture::TearDown();
    }

    Planet* physical_body(const std::string& name)
    {
        auto found = objects.find(name);
        if (found != objects.end()) return dynamic_cast<Planet*>(found->second);
        const json& row = physical_rows.at(name);
        const std::string parent_name = row.at("CENTER_OF_ORBIT").get<std::string>();
        CelestialObject* parent = parent_name == "Sun" ? static_cast<CelestialObject*>(sun) : physical_body(parent_name);
        Planet* body = parent_name == "Sun" ? new Planet() : new Moon();
        snprintf(body->name, sizeof(body->name), "%s", name.c_str());
        // The source catalog uses kilograms; the engine stores mass in grams.
        body->mass = 1000 * row.at("Mass").get<double>();
        if (row.contains("VolMeanRad")) body->volumetric_mean_radius = row.at("VolMeanRad").get<double>();
        else
        {
            // The local catalog stores full ellipsoid diameters in kilometres.
            body->volumetric_mean_radius = 500 * cbrt(row.at("Width").get<double>() *
                row.at("Height").get<double>() * row.at("Depth").get<double>());
        }
        body->mass_evidence = PlanetMeasurement::observed;
        body->radius_evidence = PlanetMeasurement::observed;
        body->albedo = row.value("BondAlbedo", 0.0);
        body->temperature = row.value("SurfaceTemperature", 0.0);
        body->orbit = new Orbit();
        body->orbit->center = parent;
        body->orbit->semimajor_axis = row.at("SEMIMAJOR_AXIS").get<double>();
        body->orbit->period = row.at("OrbitPeriod").get<double>();
        body->cenobj = parent;
        // Read physical inputs only: catalog class labels, maps and atmospheres are excluded.
        body->lock_type = false;
        append_cel(body);
        objects[name] = body;
        return body;
    }
};

TEST_P(SolarSystemClassificationTest, PredictsFromPhysicalInputsAcrossStartingClasses)
{
    const SolarPrediction prediction = GetParam();
    Planet* body = physical_body(prediction.name);
    ASSERT_NE(body, nullptr);
    const double catalog_temperature = body->temperature;
    const double observed_mass = body->mass, observed_radius = body->volumetric_mean_radius;
    const std::vector<cel_obj_type> starting_classes =
    {
        rocky, icy, lavaworld, waterworld, hycean, ice_giant, gas_giant, hot_jupiter, clearskies
    };
    for (bool known_solar_iron : {false, true})
    {
        sun->metallicity = known_solar_iron ? 0.0 : NAN;
        sun->metallicity_ratio = MetallicityRatio::FeH;
        sun->metallicity_source = "Solar reference";
        sun->metallicity_error_upper = sun->metallicity_error_lower = 0;
        for (bool supplied_temperature : {false, true})
        {
            body->temperature = supplied_temperature ? catalog_temperature : 0;
            json common_evidence;
            for (cel_obj_type initial : starting_classes)
            {
                SCOPED_TRACE(::testing::Message() << prediction.name << ", initial=" << static_cast<int>(initial)
                    << ", solar_iron=" << known_solar_iron << ", stored_temperature=" << supplied_temperature);
                body->type = initial;
                body->classify();
                EXPECT_EQ(body->type, prediction.expected) << body->classification_evidence.dump();
                EXPECT_TRUE(body->classification_evidence["density_observed"].get<bool>());
                EXPECT_FALSE(body->classification_evidence["metallicity_applied"].get<bool>());
                EXPECT_EQ(body->classification_evidence["host"], "Sun");
                EXPECT_EQ(body->atm, nullptr);
                EXPECT_DOUBLE_EQ(body->mass, observed_mass);
                EXPECT_DOUBLE_EQ(body->volumetric_mean_radius, observed_radius);
                if (common_evidence.is_null()) common_evidence = body->classification_evidence;
                EXPECT_EQ(body->classification_evidence, common_evidence);
                body->classify();
                EXPECT_EQ(body->type, prediction.expected);
                EXPECT_EQ(body->classification_evidence, common_evidence);
                EXPECT_EQ(body->atm, nullptr);
            }
        }
    }
}

// Expected broad physical classes are independent of any labels in planets.json.
// Europa and the other icy moons can contain substantial rock as well as ice.
INSTANTIATE_TEST_SUITE_P(SolarPredictions, SolarSystemClassificationTest, ::testing::Values(
    SolarPrediction{"Mercury", rocky}, SolarPrediction{"Venus", rocky},
    SolarPrediction{"Earth", rocky}, SolarPrediction{"Mars", rocky},
    SolarPrediction{"Jupiter", gas_giant}, SolarPrediction{"Saturn", gas_giant},
    SolarPrediction{"Uranus", ice_giant}, SolarPrediction{"Neptune", ice_giant},
    SolarPrediction{"Moon", rocky}, SolarPrediction{"Phobos", rocky}, SolarPrediction{"Deimos", rocky},
    SolarPrediction{"Io", rocky}, SolarPrediction{"Europa", icy}, SolarPrediction{"Ganymede", icy},
    SolarPrediction{"Callisto", icy}, SolarPrediction{"Enceladus", icy}, SolarPrediction{"Titan", icy},
    SolarPrediction{"Triton", icy}),
    [](const ::testing::TestParamInfo<SolarPrediction>& info) { return std::string(info.param.name); });

class LavaMapTest : public UniverseFixture
{
    protected:
    Planet *world = nullptr;

    void SetUp() override
    {
        UniverseFixture::SetUp();
        world = make_planet(make_star(), "Lava texture test", 0.02 * AU);
        world->type = lavaworld;
        world->temperature = 1600.0;
        world->sidereal_rotational_period = world->orbit->period;
        world->rnd_seed = 173;
        world->fictitious_map_height = 32;
        world->ring_status_known = true;
        world->surf_map = new Map(world);
        world->night_map = new Map(world);
    }

    void TearDown() override
    {
        delete_the_universe();
        UniverseFixture::TearDown();
    }

    void generate()
    {
        world->surf_map->generate_lava_map(world);
        world->night_map->generate_lava_map(world, true);
    }

    double hemisphere_brightness(Map *map, bool day)
    {
        double sum = 0.0, area = 0.0;
        for (int latitude = -75; latitude <= 75; latitude += 15)
        {
            const double lat = latitude / fiftyseven;
            for (int longitude = -75; longitude <= 75; longitude += 15)
            {
                const double lon = longitude / fiftyseven + (day ? 0.0 : _pi);
                const RGB3 rgb = map->color_at(lat, lon);
                sum += cos(lat) * (0.2126 * rgb.r + 0.7152 * rgb.g + 0.0722 * rgb.b);
                area += cos(lat);
            }
        }
        return sum / area;
    }
};

TEST_F(LavaMapTest, DayPaletteOutshinesNightAtEveryLongitude)
{
    generate();
    ASSERT_TRUE(world->surf_map->is_complete());
    ASSERT_TRUE(world->night_map->is_complete());
    ASSERT_TRUE(world->surf_map->has_bump_data());

    const double hot_day = hemisphere_brightness(world->surf_map, true);
    const double cool_night = hemisphere_brightness(world->night_map, false);
    EXPECT_GT(hot_day, 2.0 * cool_night);
    EXPECT_GT(cool_night, 0.0);
    for (int longitude = -180; longitude < 180; longitude += 15)
    {
        const double lon = longitude / fiftyseven;
        const RGB3 day = world->surf_map->color_at(0.0, lon);
        const RGB3 night = world->night_map->color_at(0.0, lon);
        EXPECT_GT(day.r, 2 * night.r);
        EXPECT_GT(day.g, 2 * night.g);
    }
}

TEST_F(LavaMapTest, HotSurfacesRetainDarkCrustAndOrangeFractures)
{
    for (double temperature : {1600.0, 3200.0, 6000.0, 10000.0})
    {
        world->temperature = temperature;
        generate();
        const size_t count = world->surf_map->get_width() * world->surf_map->get_height();
        std::vector<unsigned char> pixels(count * 4);
        world->surf_map->export_rgba(pixels.data());
        size_t dark = 0, molten = 0, pale = 0;
        for (size_t i = 0; i < count; ++i)
        {
            const auto *rgb = &pixels[i * 4];
            if (rgb[0] < 100 && rgb[1] < 65) ++dark;
            if (rgb[0] > 180 && rgb[0] > 1.2 * rgb[1]) ++molten;
            if (rgb[0] > 220 && rgb[1] > 180 && rgb[2] > 80) ++pale;
        }
        EXPECT_GT(dark, count / 4) << temperature;
        EXPECT_GT(molten, count / 100) << temperature;
        EXPECT_EQ(pale, 0u) << temperature;
    }
}

TEST_F(LavaMapTest, MapsShareReliefAfterRecoloringAndResizing)
{
    generate();
    const unsigned int first_generation = world->night_map->gen;
    std::vector<float> original(64 * 32), regenerated(64 * 32);
    world->surf_map->export_bump(original.data());
    world->surf_map->_map_resample_bump_regen_rocky(world);
    world->surf_map->export_bump(regenerated.data());
    EXPECT_EQ(original, regenerated);
    EXPECT_NE(world->night_map->gen, first_generation);
    const auto extremes = std::minmax_element(original.begin(), original.end());
    EXPECT_LT(*extremes.first, *extremes.second);

    world->fictitious_map_height = 64;
    world->surf_map->_map_resample_bump_regen_rocky(world);
    ASSERT_EQ(world->surf_map->get_height(), 64u);
    ASSERT_EQ(world->night_map->get_height(), 64u);
    ASSERT_EQ(world->night_map->get_width(), 128u);
    std::vector<float> day_relief(128 * 64), night_relief(128 * 64);
    world->surf_map->export_bump(day_relief.data());
    world->night_map->export_bump(night_relief.data());
    EXPECT_EQ(day_relief, night_relief);
    EXPECT_GT(hemisphere_brightness(world->surf_map, true),
        2.0 * hemisphere_brightness(world->night_map, false));
}

TEST_F(LavaMapTest, HigherTemperatureIncreasesGlowForTheSameTerrain)
{
    generate();
    const double initial = hemisphere_brightness(world->night_map, true);
    world->temperature = 2100.0;
    world->night_map->generate_lava_map(world, true);
    EXPECT_GT(hemisphere_brightness(world->night_map, true), initial);

    world->sidereal_rotational_period = world->orbit->period * 0.2;
    generate();
    EXPECT_GT(hemisphere_brightness(world->surf_map, true),
        hemisphere_brightness(world->night_map, true));
}

TEST_F(LavaMapTest, LoaderRefreshesNightAfterSurfaceReplacement)
{
    generate();
    const unsigned int first_generation = world->night_map->gen;
    delete world->surf_map;
    world->surf_map = nullptr;
    world->ignore_map_files = true;
    world->fictitious_map_height = 48;
    load_textures(world);
    ASSERT_TRUE(world->surf_map->is_complete());
    ASSERT_TRUE(world->night_map->is_complete());
    EXPECT_EQ(world->surf_map->get_height(), 48u);
    EXPECT_EQ(world->night_map->get_height(), 48u);
    EXPECT_NE(world->night_map->gen, first_generation);
    EXPECT_GT(hemisphere_brightness(world->surf_map, true),
        2.0 * hemisphere_brightness(world->night_map, false));
}

// =====================================================================
// Planet Initialization & Lifecycle Tests
// =====================================================================

TEST(PlanetTest, DefaultInitialization)
{
    Planet p;
    
    // Check initialized variables
    EXPECT_DOUBLE_EQ(p.albedo, 0.0);
    EXPECT_DOUBLE_EQ(p.msini, 0.0);
    EXPECT_DOUBLE_EQ(p.opposition_surge, 0.0);
    EXPECT_DOUBLE_EQ(p.amt_lit, 0.0);
    EXPECT_DOUBLE_EQ(p.J2, 0.0);
    EXPECT_DOUBLE_EQ(p.ring_radius, 0.0);
    EXPECT_EQ(p.asteroid_no, 0);
    EXPECT_FALSE(p.lock_type);
    
    // Check that pointers start null
    EXPECT_EQ(p.atm, nullptr);
}

// =====================================================================
// Atmosphere Pointer Lifecycle & Accessors
// =====================================================================

TEST(PlanetTest, NullAtmosphereAccessors)
{
    Planet airless_world;
    
    // Ensure atm is null initially
    ASSERT_EQ(airless_world.atm, nullptr);
    
    // Accessors must safely return 0 without segfaulting when atm is null
    EXPECT_DOUBLE_EQ(airless_world.get_surface_pressure(), 0.0);
    EXPECT_DOUBLE_EQ(airless_world.get_atmospheric_tau(), 0.0);
    EXPECT_DOUBLE_EQ(airless_world.get_particulates(), 0.0);
}

TEST(PlanetTest, EnsureAtmosphereInitialization)
{
    Planet world;
    
    Atmosphere* created_atm = world.ensure_atmosphere();
    
    // Must return a valid pointer and assign it to the member
    ASSERT_NE(created_atm, nullptr);
    EXPECT_EQ(world.atm, created_atm);
    
    // Calling it again should return the exact same pointer
    Atmosphere* second_call = world.ensure_atmosphere();
    EXPECT_EQ(created_atm, second_call);
}

TEST(PlanetTest, ValidAtmosphereAccessors)
{
    Planet world;
    Atmosphere* atm = world.ensure_atmosphere();

    // get_atmospheric_tau() derives tau from the real composition rather than trusting a bare
    // hand-set field (a zero tau from a real, mostly-inert composition has to be trusted rather
    // than mistaken for "no data" -- see RealCompositionWithZeroTauIsTrusted), so give it a
    // composition to derive from and check against the same formula it uses internally.
    atm->surface_pressure = 50000.0;
    atm->particulates = 0.8;
    AtmosphereComposition* comp = atm->ensure_composition();
    comp->CO2_portion = 1.0;
    double expected_tau = atmospheric_tau(50000.0 * 0.000009869, 1.0, 0,0,0,0,0,0,0,0,0,0);

    EXPECT_DOUBLE_EQ(world.get_surface_pressure(), 50000.0);
    EXPECT_DOUBLE_EQ(world.get_atmospheric_tau(), expected_tau);
    EXPECT_DOUBLE_EQ(world.get_particulates(), 0.8);
}

// =====================================================================
// Serialization (JSON)
// =====================================================================

TEST(PlanetTest, JsonSerializationRoundTrip)
{
    Planet original;
    original.albedo = 0.35; // Roughly Earth
    original.opposition_surge = 0.5;
    original.asteroid_no = 42;
    original.lock_type = true;
    original.msini = 1.23e27;
    
    // Instantiate atmosphere to ensure it serializes
    Atmosphere* atm = original.ensure_atmosphere();
    atm->surface_pressure = 100000.0;
    
    json j = original.to_json();
    
    Planet restored;
    bool success = restored.from_json(j);
    
    EXPECT_TRUE(success);
    EXPECT_DOUBLE_EQ(restored.albedo, 0.35);
    EXPECT_DOUBLE_EQ(restored.opposition_surge, 0.5);
    EXPECT_DOUBLE_EQ(restored.msini, 1.23e27);

    EXPECT_EQ(restored.asteroid_no, 42);
    EXPECT_TRUE(restored.lock_type);

    // Neither is written when it has nothing to say, so an ordinary planet's entry is unchanged.
    Planet major_planet;
    json jmp = major_planet.to_json();
    EXPECT_FALSE(jmp.contains("asteroid_no"));
    EXPECT_FALSE(jmp.contains("lock_type"));
    EXPECT_FALSE(jmp.contains("msini"));
    
    // Ensure the atmosphere was recreated and populated
    ASSERT_NE(restored.atm, nullptr);
    EXPECT_DOUBLE_EQ(restored.get_surface_pressure(), 100000.0);
}

class SavedPlanetMapTest : public UniverseFixture
{
protected:
    bool original_randomize = false;

    void SetUp() override
    {
        UniverseFixture::SetUp();
        original_randomize = randomize_txgen;
        randomize_txgen = true;
    }

    void TearDown() override
    {
        randomize_txgen = original_randomize;
        delete_the_universe();
        UniverseFixture::TearDown();
    }

    json saved_world(Star* host, cel_obj_type type)
    {
        Planet original;
        strcpy(original.name, "Saved texture world");
        original.type = type;
        original.mass = 2 * earth_mass;
        original.volumetric_mean_radius = 1.2 * earth_radius;
        original.mass_evidence = PlanetMeasurement::estimated;
        original.radius_evidence = PlanetMeasurement::observed;
        original.albedo = .37;
        original.temperature = type == lavaworld ? 1600 : 290;
        original.has_water = .42f;
        original.vegetation_r = 151;
        original.vegetation_g = 37;
        original.vegetation_b = 91;
        original.veg_min_temp = 235;
        original.veg_max_temp = 430;
        original.plant_trunk_height = 17;
        original.plant_trunk_width = .8;
        original.plant_crown_size = 11;
        original.plant_crown_oblateness = .23;
        original.BV_color = .83;
        original.rnd_seed = 4213;
        original.fictitious_map_height = 32;
        original.sidereal_rotational_period = .8 * oneday;
        original.obliquity = .35;
        original.equinox = .71;
        original.orbit = new Orbit;
        original.orbit->center = host;
        original.orbit->semimajor_axis = AU;
        original.orbit->compute_period(original.mass);
        Atmosphere* air = original.ensure_atmosphere();
        air->surface_pressure = .93 * oneatm;
        air->pressure_supplied = true;
        air->tau = .19;
        air->particulates = .21;
        AtmosphereComposition* composition = air->ensure_composition();
        composition->N2_portion = .78;
        composition->O2_portion = .2;
        composition->Ar_portion = .01;
        composition->H2O_portion = .01;
        return original.to_json();
    }

    static void verify_texture_vr(Planet* world)
    {
        const Map* day_map = world->get_day_map();
        ASSERT_NE(day_map, nullptr);
        ASSERT_TRUE(day_map->is_complete());
        const auto height = day_map->get_height();
        const auto width = day_map->get_width();
        double red = 0, green = 0;
        for (unsigned long row = 0; row < height; ++row)
        {
            const double area = std::sin(_pi * (row + 0.5) / height);
            for (unsigned long column = 0; column < width; ++column)
            {
                const auto pixel = day_map->surface_pixel(column, row).first;
                red += area * std::pow(pixel.r / 255.0, default_gamma);
                green += area * std::pow(pixel.g / 255.0, default_gamma);
            }
        }
        ASSERT_GT(red, 0);
        ASSERT_GT(green, 0);
        EXPECT_NEAR(world->VR_color, 2.5 * std::log10(red / green) - bv_correction, 1e-12);
    }

    void verify_maps(Planet* world)
    {
        world->fictitious_map_height = 32;
        world->ignore_map_files = true;
        json before = world->to_json();
        load_textures(world);
        Map* map = uses_gaseous_map(world->type) ? world->cloud_map : world->surf_map;
        ASSERT_NE(map, nullptr);
        ASSERT_TRUE(map->is_complete());
        EXPECT_DOUBLE_EQ(world->BV_color, world->get_day_map()->texture_bv(world));
        verify_texture_vr(world);
        before["BV_color"] = world->BV_color;
        before["VR_color"] = world->VR_color;
        EXPECT_EQ(world->to_json(), before);
        if (uses_rocky_map(world->type))
        {
            world->fictitious_map_height = 48;
            world->surf_map->_map_resample_bump_regen_rocky(world);
            EXPECT_EQ(world->surf_map->get_height(), 48u);
            verify_texture_vr(world);
            before["fictitious_map_height"] = 48;
            before["BV_color"] = world->BV_color;
            before["VR_color"] = world->VR_color;
            EXPECT_EQ(world->to_json(), before);
        }
        // Rendering caches must retain the surviving body's owner after the working copy dies.
        EXPECT_TRUE(std::isfinite(map->elevation_at(0, 0)));
    }
};

TEST_F(SavedPlanetMapTest, MissingVegetationColorIsResolvedOnUniverseLoad)
{
    Star* host = make_star();
    auto record = saved_world(host, rocky);
    record["has_plants"] = true;
    record["temperature"] = 294.0;
    record["veg_min_temp"] = 270.0;
    record["veg_max_temp"] = 320.0;
    record["vegetation_r"] = record["vegetation_g"] = record["vegetation_b"] = 0;
    const char* key = "Test Primary.Saved texture world";
    ASSERT_TRUE(Serialization::load_document({{key, record}}, cels, MAX_CELOBJS));
    auto* world = dynamic_cast<Planet*>(cels[1]);
    ASSERT_NE(world, nullptr);
    ASSERT_TRUE(world->preserve_loaded_parameters);
    const auto palette = std::make_tuple(world->vegetation_r, world->vegetation_g, world->vegetation_b);
    EXPECT_GT(world->vegetation_r + world->vegetation_g + world->vegetation_b, 0);

    for (const char* field : {"vegetation_r", "vegetation_g", "vegetation_b"}) record.erase(field);
    world->vegetation_r = 255;
    ASSERT_TRUE(Serialization::load_document({{key, record}}, cels, MAX_CELOBJS));
    ASSERT_EQ(cels[1], world);
    EXPECT_EQ(std::make_tuple(world->vegetation_r, world->vegetation_g, world->vegetation_b), palette);

    world->ignore_map_files = true;
    const ScopedTextureGenerationOptions options(TextureGenerationOptions{false, false});
    load_textures(world);
    ASSERT_NE(world->surf_map, nullptr);
    ASSERT_TRUE(world->surf_map->is_complete());
    EXPECT_EQ(std::make_tuple(world->vegetation_r, world->vegetation_g, world->vegetation_b), palette);
    EXPECT_DOUBLE_EQ(world->veg_min_temp, 270.0);
    EXPECT_DOUBLE_EQ(world->veg_max_temp, 320.0);

    SurfaceBiomes field(world->seqno);
    SurfaceSampler surface(world, world->surf_map, field, world->get_equatorial_radius(), 0);
    unsigned int vegetated = 0;
    unsigned int tree_sites = 0;
    for (int row = 0; row < 32; ++row)
    {
        for (int column = 0; column < 64; ++column)
        {
            const double latitude = half_pi - (row + .5) * _pi / 32;
            const double longitude = -_pi + (column + .5) * 2 * _pi / 64;
            if (surface.vegetation_at(latitude, longitude)) ++vegetated;
            if (surface.tree_density_at(latitude, longitude) > 0) ++tree_sites;
        }
    }
    EXPECT_GT(vegetated, 0u);
    EXPECT_GT(tree_sites, 0u);
}

TEST_F(SavedPlanetMapTest, AddingAnEligibleWorldSuppliesVegetationColor)
{
    Star* host = make_star();
    for (int scenario = 0; scenario < 4; ++scenario)
    {
        SCOPED_TRACE(scenario);
        auto* world = new Planet;
        strcpy(world->name, "New texture world");
        world->type = rocky;
        world->mass = earth_mass;
        world->volumetric_mean_radius = earth_radius;
        world->has_water = scenario == 3 ? 0 : .35f;
        world->has_plants = scenario != 1;
        world->has_life = scenario != 2;
        world->rnd_seed = 173;
        world->orbit = new Orbit;
        world->orbit->center = host;
        world->orbit->semimajor_axis = AU;
        world->orbit->compute_period(world->mass);
        world->ensure_atmosphere()->surface_pressure = oneatm;
        const auto rng = world->rng;
        ASSERT_TRUE(append_cel(world));
        EXPECT_EQ(world->rng, rng);
        EXPECT_EQ(world->vegetation_r + world->vegetation_g + world->vegetation_b > 0, scenario == 0);
    }
}

TEST_F(SavedPlanetMapTest, LoadedParametersSurviveEverySurfaceGeneratorAndUpdates)
{
    Star* host = make_star();
    for (cel_obj_type type : {rocky, icy, waterworld, hycean, lavaworld, gas_giant, ice_giant, hot_jupiter, clearskies})
    {
        SCOPED_TRACE(type);
        Planet* world = new Planet;
        ASSERT_TRUE(world->from_json(saved_world(host, type)));
        world->orbit->center = host;
        ASSERT_TRUE(append_cel(world));
        verify_maps(world);
        EXPECT_EQ(world->ring_map, nullptr);
    }
}

TEST_F(SavedPlanetMapTest, ThinAtmosphereSurfaceStatesRemainConsistentAcrossReload)
{
    Star* host = make_star("Thin climate host");
    json record = saved_world(host, rocky);
    record["temperature"] = 273;
    record["temperature_supplied"] = false;
    record["sidereal_rotational_period"] = 15.089;
    record["atmosphere"]["surface_pressure"] = 3585;
    std::vector<unsigned char> first_pixels;
    std::vector<double> first_temperatures;
    for (int pass = 0; pass < 2; ++pass)
    {
        Planet* world = new Planet;
        ASSERT_TRUE(world->from_json(record));
        world->orbit->center = host;
        world->cenobj = host;
        ASSERT_TRUE(append_cel(world));
        const json physical = world->to_json();
        world->surf_map = new Map(world);
        world->surf_map->generate_rocky_map(world);
        ASSERT_TRUE(world->surf_map->is_complete());
        json expected = physical;
        expected["BV_color"] = world->BV_color;
        EXPECT_EQ(world->to_json(), expected);
        const auto climate = world->current_local_climate();
        const double salinity = world->ocean_chemistry()["salinity_g_kg"];
        std::vector<double> temperatures;
        for (int row = 0; row < 16; ++row)
            for (int col = 0; col < 32; ++col)
            {
                const double lat = half_pi - (row + .5) * _pi / 16, lon = -_pi + (col + .5) * 2 * _pi / 32;
                const auto state = world->surf_map->surface_state_at(lat, lon, climate, salinity, 3585);
                temperatures.push_back(world->est_current_local_temp(lat, lon));
                EXPECT_DOUBLE_EQ(temperatures.back(), state.temperature);
                if (state.temperature < 200) EXPECT_FALSE(state.vegetation_active);
                if (world->surf_map->material_at(lat, lon) == SurfaceMaterial::water)
                {
                    EXPECT_FALSE(state.frozen_surface);
                    EXPECT_GT(state.liquid, 0) << "lat=" << lat << " lon=" << lon
                        << " T=" << state.temperature << " ocean=" << state.ocean
                        << " evaporated=" << state.evaporated_surface;
                }
            }
        std::vector<unsigned char> pixels(world->surf_map->get_width() * world->surf_map->get_height() * 4);
        world->surf_map->export_rgba(pixels.data());
        if (pass == 0)
        {
            first_pixels = pixels;
            first_temperatures = temperatures;
            record = physical;
        }
        else
        {
            EXPECT_EQ(pixels, first_pixels);
            EXPECT_EQ(temperatures, first_temperatures);
        }
    }
}

TEST_F(SavedPlanetMapTest, AdaptedWaterBasedVegetationRespectsFrostChemistryAndPressure)
{
    Star* host = make_star();
    int pressurized_plants = 0;
    for (const auto& scenario : {std::make_pair(150.0, 10.0), std::make_pair(250.0, 10.0),
        std::make_pair(420.0, 10.0), std::make_pair(800.0, 10.0), std::make_pair(420.0, 1.0)})
    {
        const auto [temperature, atmospheres] = scenario;
        json data = saved_world(host, rocky);
        data["temperature"] = temperature;
        data["has_water"] = .1;
        data["veg_min_temp"] = ORGANIC_LIFE_MIN_TEMP_K;
        data["veg_max_temp"] = ORGANIC_LIFE_MAX_TEMP_K;
        data["atmosphere"]["surface_pressure"] = atmospheres * oneatm;
        Planet* world = new Planet;
        ASSERT_TRUE(world->from_json(data));
        world->orbit->center = host;
        ASSERT_TRUE(append_cel(world));
        world->surf_map = new Map(world);
        world->surf_map->generate_rocky_map(world);
        ASSERT_TRUE(world->surf_map->is_complete());
        SurfaceBiomes field(world->seqno);
        SurfaceSampler sampler(world, world->surf_map, field, world->get_equatorial_radius(), 0);
        if (temperature == 420)
        {
            EXPECT_EQ(sampler.water_favorable(), atmospheres == 10);
        }
        int plants = 0;
        for (int row = 0; row < 32; ++row)
        {
            const double latitude = half_pi - (row + .5) * _pi / 32;
            for (int column = 0; column < 64; ++column)
            {
                const double longitude = -_pi + (column + .5) * 2 * _pi / 64;
                plants += world->surf_map->material_at(latitude, longitude) == SurfaceMaterial::vegetation;
            }
        }
        if (temperature == 250)
        {
            // A tolerant organism still cannot grow where the sampled liquid-water window is absent.
            EXPECT_EQ(plants, 0);
        }
        if (temperature == 420)
        {
            EXPECT_GT(plants, 0) << temperature;
            if (temperature == 420 && atmospheres == 10) pressurized_plants = plants;
            if (temperature == 420 && atmospheres == 1)
            {
                // Cool polar refuges remain; most of the hot surface is excluded by boiling.
                EXPECT_LT(plants, pressurized_plants / 2);
            }
        }
        else
        {
            EXPECT_EQ(plants, 0) << temperature;
        }
    }
}

TEST_F(SavedPlanetMapTest, RandomizedPigmentsAlsoAdaptTemperatureWithoutRerollingOnUpdate)
{
    Planet* world = make_planet(make_star(), "Vegetation adaptation", AU);
    world->type = waterworld;
    world->mass = earth_mass;
    world->volumetric_mean_radius = earth_radius;
    world->sidereal_rotational_period = oneday;
    world->ensure_atmosphere()->ensure_composition()->N2_portion = 1;
    world->fictitious_map_height = 32;
    world->rnd_seed = 173;
    world->ring_status_known = true;
    world->surf_map = new Map(world);
    world->surf_map->generate_rocky_map(world);
    ASSERT_GT(world->vegetation_r + world->vegetation_g + world->vegetation_b, 0);
    const auto adapted = std::make_pair(world->veg_min_temp, world->veg_max_temp);
    EXPECT_NE(adapted, std::make_pair(278.0, 310.0));
    EXPECT_GE(adapted.first, ORGANIC_LIFE_MIN_TEMP_K);
    EXPECT_LE(adapted.second, ORGANIC_LIFE_MAX_TEMP_K);
    EXPECT_LT(adapted.first, adapted.second);
    world->surf_map->_map_resample_bump_regen_rocky(world);
    EXPECT_EQ(std::make_pair(world->veg_min_temp, world->veg_max_temp), adapted);
}

TEST_F(SavedPlanetMapTest, RegenerateReplacesReliefWhileUpdatePreservesItOnWetWorldsAndMoons)
{
    Star* host = make_star("Terrain host");
    Planet* parent = make_planet(host, "Terrain parent");
    parent->mass = 300 * earth_mass;
    parent->volumetric_mean_radius = 11 * earth_radius;
    const auto relief = [](Map* map)
    {
        std::vector<double> result;
        for (int row = 0; row < 16; ++row)
            for (int column = 0; column < 32; ++column)
                result.push_back(map->elevation_at(-half_pi + (row + .5) * _pi / 16,
                    -_pi + (column + .5) * 2 * _pi / 32));
        return result;
    };
    for (bool moon : {false, true})
        for (double water : {0.0, .4, 1.0})
        {
            SCOPED_TRACE(::testing::Message() << "moon=" << moon << " water=" << water);
            json record = saved_world(host, rocky);
            record["typeclass"] = moon ? class_moon : class_planet;
            record["has_water"] = water;
            record["has_water_supplied"] = true;
            Planet* world = moon ? new Moon : new Planet;
            ASSERT_TRUE(world->from_json(record));
            world->orbit->center = host;
            world->cenobj = host;
            if (moon)
            {
                world->orbit->center = parent;
                world->orbit->semimajor_axis = 4e8;
                world->orbit->compute_period(world->mass);
            }
            ASSERT_TRUE(append_cel(world));
            world->ignore_map_files = true;
            load_textures(world);
            wait_for_texture_tasks();
            ASSERT_NE(world->surf_map, nullptr);
            ASSERT_TRUE(world->surf_map->is_complete());
            const auto original = relief(world->surf_map);
            world->rnd_seed = 987654;
            world->mark_all_maps_for_regen();
            wait_for_texture_tasks();
            ASSERT_NE(world->surf_map, nullptr);
            EXPECT_EQ(relief(world->surf_map), original);
            world->preserve_loaded_parameters = false;
            world->rnd_seed = 321987;
            world->mark_all_maps_for_regen(true);
            load_textures(world);
            wait_for_texture_tasks();
            ASSERT_NE(world->surf_map, nullptr);
            ASSERT_TRUE(world->surf_map->is_complete());
            EXPECT_NE(relief(world->surf_map), original);
            EXPECT_FLOAT_EQ(world->has_water, water);
            EXPECT_TRUE(world->has_water_supplied);
        }
}

TEST_F(SavedPlanetMapTest, SavedZerosAirlessWorldsAndMoonPropertiesSurviveGeneration)
{
    Star* host = make_star();
    json data = saved_world(host, rocky);
    data["has_water"] = 0;
    data["vegetation_r"] = data["vegetation_g"] = data["vegetation_b"] = 0;
    data.erase("atmosphere");
    Planet* world = new Planet;
    ASSERT_TRUE(world->from_json(data));
    world->orbit->center = host;
    ASSERT_TRUE(append_cel(world));
    verify_maps(world);
    EXPECT_EQ(world->atm, nullptr);
    EXPECT_EQ(world->has_water, 0);
    EXPECT_EQ(world->vegetation_r + world->vegetation_g + world->vegetation_b, 0);

    data["typeclass"] = class_moon;
    data["!name"] = "Saved texture moon";
    data["depth"] = 1100;
    data["width"] = 1200;
    data["height"] = 1300;
    Moon* moon = new Moon;
    ASSERT_TRUE(moon->from_json(data));
    moon->orbit->center = world;
    moon->orbit->semimajor_axis = 4e8;
    moon->orbit->compute_period(moon->mass);
    ASSERT_TRUE(append_cel(moon));
    json before = moon->to_json();
    verify_maps(moon);
    before["fictitious_map_height"] = 48;
    before["BV_color"] = moon->BV_color;
    before["VR_color"] = moon->VR_color;
    EXPECT_EQ(moon->to_json(), before);
}

TEST_F(SavedPlanetMapTest, ReloadRestoresSavedDefaultsOverExistingAtmosphereAndRings)
{
    Star* host = make_star();
    json data = saved_world(host, rocky);
    data.erase("atmosphere");
    data.erase("albedo");
    data.erase("temperature");
    data["ring_status_known"] = true;
    Planet* world = new Planet;
    ASSERT_TRUE(world->from_json(data));
    world->orbit->center = host;
    ASSERT_TRUE(append_cel(world));
    const json saved = world->to_json();
    world->ensure_atmosphere()->ensure_composition()->generate_fictitious_for_planet(gas_giant);
    world->albedo = .6;
    world->temperature = 500;
    world->J2 = .01;
    world->msini = earth_mass;
    world->ring_radius = 2e7;
    world->ring_inner_radius = 1e7;
    world->ring_mean_opacity = .9;
    world->vegetation_r = 0;
    world->has_water = 0;
    world->rnd_seed = 123;
    world->fictitious_map_height = 768;
    ASSERT_TRUE(world->from_json(saved));
    world->orbit->center = host;
    EXPECT_EQ(world->to_json(), saved);
    verify_maps(world);
}

TEST_F(SavedPlanetMapTest, UniverseImportAndRenderingPreserveAtmosphereAndRingGeometry)
{
    Star* host = make_star();
    json world = saved_world(host, gas_giant);
    world["ring_radius"] = 10000;
    world["ring_inner_radius"] = 8500;
    world["ring_mean_opacity"] = .47;
    const auto path = std::filesystem::temp_directory_path() / "alienorum_saved_texture_parameters.json";
    {
        std::ofstream out(path);
        out << json({{"star", host->to_json()}, {"planet", world}}).dump();
    }
    delete_the_universe();
    std::fstream in(path, std::ios::in);
    ASSERT_TRUE(Serialization::load_all(in, cels, MAX_CELOBJS));
    in.close();
    std::filesystem::remove(path);
    Planet* restored = nullptr;
    for (int i = 0; cels[i]; ++i)
        if (cels[i]->typeclass() == class_planet) restored = static_cast<Planet*>(cels[i]);
    ASSERT_NE(restored, nullptr);
    EXPECT_EQ(restored->atm->to_json(), world.at("atmosphere"));
    EXPECT_EQ(restored->has_water, .42f);
    verify_maps(restored);
    EXPECT_DOUBLE_EQ(restored->ring_radius, 1e7);
    EXPECT_DOUBLE_EQ(restored->ring_inner_radius, 8.5e6);
    EXPECT_DOUBLE_EQ(restored->ring_mean_opacity, .47);
    ASSERT_NE(restored->ring_map, nullptr);
    EXPECT_TRUE(restored->ring_map->is_complete());
}

TEST_F(SavedPlanetMapTest, SavedCloudModesRemainConsistentWithGeneratedTextures)
{
    Star* host = make_star();
    for (int mode = 0; mode < 3; ++mode)
    {
        SCOPED_TRACE(mode);
        const bool overcast = mode == 2;
        const bool transparent = mode == 0;
        json data = saved_world(host, rocky);
        data["transparent_clouds"] = transparent;
        data["overcast"] = overcast;
        Planet* world = new Planet;
        ASSERT_TRUE(world->from_json(data));
        world->orbit->center = host;
        ASSERT_TRUE(append_cel(world));
        verify_maps(world);
        ASSERT_NE(world->cloud_map, nullptr);
        EXPECT_TRUE(world->cloud_map->is_complete());
        EXPECT_EQ(world->overcast, overcast);
        EXPECT_EQ(world->transparent_clouds, transparent);
    }
}

TEST_F(SavedPlanetMapTest, ExistingMainTextureStillReceivesMissingRingChannels)
{
    auto* host = make_star();
    auto* world = new Planet;
    json data = saved_world(host, gas_giant);
    data["ring_radius"] = 20000;
    data["ring_inner_radius"] = 10000;
    data["ring_mean_opacity"] = .6;
    ASSERT_TRUE(world->from_json(data));
    world->orbit->center = host;
    append_cel(world);
    world->ignore_map_files = true;
    class LoadedCloudMap : public Map
    {
        public:
        explicit LoadedCloudMap(CelestialObject* owner) : Map(owner)
        {
            image_width = image_height = allocated = 1;
            red_data = new unsigned char[1]{180};
            green_data = new unsigned char[1]{160};
            blue_data = new unsigned char[1]{140};
            touch_gen();
        }
    };
    world->cloud_map = new LoadedCloudMap(world);
    Map* main = world->cloud_map;
    load_textures(world);
    EXPECT_EQ(world->cloud_map, main);
    ASSERT_NE(world->ring_map, nullptr);
    ASSERT_NE(world->ringx_map, nullptr);
    EXPECT_TRUE(world->ring_map->is_complete());
    EXPECT_TRUE(world->ringx_map->is_complete());
    EXPECT_DOUBLE_EQ(world->ring_radius, 2e7);
    EXPECT_DOUBLE_EQ(world->ring_inner_radius, 1e7);
    EXPECT_DOUBLE_EQ(world->ring_mean_opacity, .6);
    Map* color = world->ring_map;
    Map* opacity = world->ringx_map;
    load_textures(world);
    EXPECT_EQ(world->ring_map, color);
    EXPECT_EQ(world->ringx_map, opacity);
    delete world->ringx_map;
    world->ringx_map = nullptr;
    load_textures(world);
    EXPECT_EQ(world->ring_map, color);
    ASSERT_NE(world->ringx_map, nullptr);
    EXPECT_TRUE(world->ringx_map->is_complete());
}

TEST_F(SavedPlanetMapTest, UnknownSurfaceClassificationRetainsSavedAppearance)
{
    Star* host = make_star();
    json data = saved_world(host, static_cast<cel_obj_type>(0x777));
    Planet* world = new Planet;
    ASSERT_TRUE(world->from_json(data));
    world->orbit->center = host;
    ASSERT_TRUE(append_cel(world));
    world->fictitious_map_height = 32;
    world->ignore_map_files = true;
    json before = world->to_json();
    load_textures(world);
    EXPECT_EQ(world->type, rocky);
    ASSERT_NE(world->surf_map, nullptr);
    EXPECT_TRUE(world->surf_map->is_complete());
    json after = world->to_json();
    before["type"] = after["type"];
    before["BV_color"] = after["BV_color"];
    after.erase("classification_evidence");
    before.erase("classification_evidence");
    EXPECT_EQ(after, before);
}

TEST_F(SavedPlanetMapTest, ConcurrentTextureRequestsPublishOneConsistentSetOfMaps)
{
    Star* host = make_star();
    Planet* world = new Planet;
    ASSERT_TRUE(world->from_json(saved_world(host, rocky)));
    world->orbit->center = host;
    world->ignore_map_files = true;
    ASSERT_TRUE(append_cel(world));
    json before = world->to_json();
    std::thread first([&]() { load_textures(world); });
    std::thread second([&]() { load_textures(world); });
    first.join();
    second.join();
    ASSERT_NE(world->surf_map, nullptr);
    EXPECT_TRUE(world->surf_map->is_complete());
    before["BV_color"] = world->BV_color;
    EXPECT_EQ(world->to_json(), before);
    EXPECT_TRUE(std::isfinite(world->surf_map->elevation_at(0, 0)));
}

// =====================================================================
// Planet Atmospheric Math Tests
// =====================================================================

TEST(PlanetMathTest, EstimateSurfaceTemperature)
{
    Planet world;
    Atmosphere* atm = world.ensure_atmosphere();
    
    // We mock equilibrium temperature for this test to be isolated.
    // Assuming equilibrium_temperature() returns something based on distance/albedo.
    // For this test, let's assume equilibrium_temperature() evaluates to 255.0 K (Earth-like).
    // (If equilibrium_temperature is derived, you may set distance/albedo here)
    
    // Case 1: No atmospheric tau (greenhouse factor should be 1.0)
    atm->tau = 0.0;
    double t_surf_no_gh = world.estimate_surface_temperature();
    // T_surf should equal T_eq
    EXPECT_DOUBLE_EQ(t_surf_no_gh, world.equilibrium_temperature());

    // Case 2: With atmospheric tau
    atm->tau = 1.0; 
    // greenhouse_factor = 1.0 + (0.75 * 1.0 * 2.4) = 2.8
    // T_surf = T_eq * pow(2.8, 0.25) ≈ T_eq * 1.2936
    double expected_t_surf = world.equilibrium_temperature() * std::pow(2.8, 0.25);
    double t_surf_with_gh = world.estimate_surface_temperature();
    
    EXPECT_NEAR(t_surf_with_gh, expected_t_surf, 0.1);
}

TEST(PlanetMathTest, EstimateScaleHeight)
{
    Planet earth;
    Atmosphere* atm = earth.ensure_atmosphere();
    
    // Case 1: Airless body (Pressure <= 0)
    atm->surface_pressure = 0.0;
    EXPECT_DOUBLE_EQ(earth.estimate_scale_height(), 0.0);

    // Case 2: Earth-like parameters
    atm->surface_pressure = 101325.0; // 1 atm in Pa
    // M will fall back to 0.0289644 since we haven't instantiated atm->comp
    
    // Note: This test's exact expected value depends heavily on what 
    // estimate_surface_temperature() and estimate_surface_gravity() evaluate to.
    double t_surf = earth.estimate_surface_temperature();
    double g = earth.estimate_surface_gravity();
    
    // Only test if the prerequisite functions return valid non-zero values
    if (t_surf > 0 && g > 0)
    {
        double expected_height = 8.314462618 * t_surf / (0.0289644 * g);
        EXPECT_NEAR(earth.estimate_scale_height(), expected_height, 1.0);
    }
}

// =====================================================================
// AstorbRow Struct Tests
// =====================================================================

TEST(AstorbRowTest, InitializationAndAssignment)
{
    AstorbRow asteroid;
    
    // Default initialization checks
    EXPECT_EQ(asteroid.diam, 0.0f);
    EXPECT_EQ(asteroid.sma, 0.0f);
    EXPECT_EQ(asteroid.incl, 0.0f);
    EXPECT_EQ(asteroid.cel, nullptr);
    
    // Assignment checks
    asteroid.number = 1;
    asteroid.name = "Ceres";
    asteroid.diam = 939.4f;
    asteroid.sma = 2.769f;
    asteroid.incl = 10.59f;
    
    Planet ceres_planet;
    asteroid.cel = &ceres_planet;
    
    EXPECT_EQ(asteroid.number, 1);
    EXPECT_EQ(asteroid.name, "Ceres");
    EXPECT_FLOAT_EQ(asteroid.diam, 939.4f);
    EXPECT_FLOAT_EQ(asteroid.sma, 2.769f);
    EXPECT_FLOAT_EQ(asteroid.incl, 10.59f);
    EXPECT_EQ(asteroid.cel, &ceres_planet);
}// =====================================================================
// AtmosphereComposition Math & Integrity Tests
// =====================================================================

TEST(AtmosphereCompositionTest, EnforceIntegrityNormalizesExcess)
{
    CelestialObject dummy;
    AtmosphereComposition comp(&dummy);

    // Set an impossible atmosphere summing to 2.0
    comp.O2_portion = 1.5;
    comp.N2_portion = 0.5;

    comp.enforce_integrity();

    // Should scale down by 1/2.0 (multiplier = 0.5)
    EXPECT_DOUBLE_EQ(comp.O2_portion, 0.75);
    EXPECT_DOUBLE_EQ(comp.N2_portion, 0.25);
    EXPECT_DOUBLE_EQ(comp.H2_portion, 0.0);
}

TEST(AtmosphereCompositionTest, EnforceIntegrityAllowsPartialAtmospheres)
{
    CelestialObject dummy;
    AtmosphereComposition comp(&dummy);

    // Set a partial atmosphere summing to 0.5
    comp.O2_portion = 0.2;
    comp.N2_portion = 0.3;

    comp.enforce_integrity();

    // Should remain entirely untouched since total <= 1.0
    EXPECT_DOUBLE_EQ(comp.O2_portion, 0.2);
    EXPECT_DOUBLE_EQ(comp.N2_portion, 0.3);
}

TEST(AtmosphereCompositionTest, MeanMolarMassCalculation)
{
    CelestialObject dummy;
    AtmosphereComposition comp(&dummy);

    // Case 1: Empty atmosphere falls back to Earth air constant
    EXPECT_DOUBLE_EQ(comp.mean_molar_mass(), 0.0289644);

    // Case 2: Pure Oxygen atmosphere
    comp.O2_portion = 1.0;
    EXPECT_DOUBLE_EQ(comp.mean_molar_mass(), 0.031998);

    // Case 3: Mixed atmosphere (50% H2, 50% He)
    // Note: It normalizes based on the total present in the calculation
    comp.O2_portion = 0.0;
    comp.H2_portion = 0.5;
    comp.He_portion = 0.5;
    
    // Expected: (0.5 * 0.002016 + 0.5 * 0.004003) / 1.0 = 0.0030095
    EXPECT_NEAR(comp.mean_molar_mass(), 0.0030095, 1e-7);
}

// =====================================================================
// AtmosphereComposition Generator Tests
// =====================================================================

TEST(AtmosphereCompositionTest, GeneratorsProduceValidIntegrity)
{
    CelestialObject dummy;
    AtmosphereComposition comp(&dummy);

    // Test Gas Giant Generation
    comp.generate_fictitious_gas_giant();
    
    // Sum all portions to verify leftover calculation and integrity enforcement
    double total_gas = comp.H2_portion + comp.He_portion + comp.N2_portion + 
                       comp.O2_portion + comp.O3_portion + comp.CO2_portion + 
                       comp.CH4_portion + comp.SO2_portion + comp.H2O_portion + 
                       comp.H2S_portion + comp.HCN_portion + comp.NH3_portion + 
                       comp.C2H6_portion + comp.N2O_portion + comp.CO_portion + 
                       comp.Ar_portion;
                       
    // Should be extremely close to 1.0
    EXPECT_NEAR(total_gas, 1.0, 1e-5);
    
    // Gas giants should have Hydrogen as the leftover (dominant) gas
    EXPECT_GT(comp.H2_portion, 0.5);

    // Test Fictitious Routing (Venusian / Rocky)
    AtmosphereComposition comp_rocky(&dummy);
    comp_rocky.generate_fictitious_for_planet(rocky);
    
    // Rocky routing delegates to Venusian, where CO2 is the leftover (dominant)
    EXPECT_GT(comp_rocky.CO2_portion, 0.5);
}

TEST(AtmosphereCompositionTest, HabitableGenerationLogic)
{
    CelestialObject dummy;
    AtmosphereComposition comp(&dummy);
    
    comp.generate_fictitious_habitable();
    
    // Nitrogen is the leftover gas for habitable worlds
    EXPECT_GT(comp.N2_portion, 0.0);
    
    // Enforce integrity should have capped the total at 1.0
    double total_habitable = comp.H2_portion + comp.He_portion + comp.N2_portion + 
                             comp.O2_portion + comp.O3_portion + comp.CO2_portion + 
                             comp.CH4_portion + comp.SO2_portion + comp.H2O_portion + 
                             comp.H2S_portion + comp.HCN_portion + comp.NH3_portion + 
                             comp.C2H6_portion + comp.N2O_portion + comp.CO_portion + 
                             comp.Ar_portion;
                             
    EXPECT_NEAR(total_habitable, 1.0, 1e-5);
}
// =====================================================================
// Photometry
// =====================================================================

// Every planet in the sky is drawn at a brightness these produce, and the numbers themselves are
// empirical fits that nobody can check by eye. What can be checked is their shape: brightest at
// opposition, falling away either side of it, symmetric between waxing and waning, and never
// negative or greater than one.

TEST(PlanetPhotometryTest, PhaseBrightnessPeaksAtOpposition)
{
    Planet p;
    p.type = rocky;
    p.albedo = 0.3;

    double full = p.phase_brightness(0);
    EXPECT_NEAR(full, 1.0, 1e-9) << "at opposition the whole lit disc faces us";

    // Falling away from opposition, all the way to new.
    double previous = full;
    for (double alpha = 0.1; alpha <= _pi; alpha += 0.1)
    {
        double here = p.phase_brightness(alpha);
        EXPECT_LE(here, previous + 1e-12) << " at phase angle " << alpha;
        EXPECT_GE(here, 0) << " at phase angle " << alpha;
        EXPECT_LE(here, 1.0 + 1e-12) << " at phase angle " << alpha;
        previous = here;
    }

    // A new planet shows us nothing at all, or as near as makes no difference.
    EXPECT_LT(p.phase_brightness(_pi), 0.01);
}

TEST(PlanetPhotometryTest, PhaseBrightnessIsSymmetricAndWraps)
{
    Planet p;
    p.type = rocky;
    p.albedo = 0.3;

    // Waxing and waning at the same width are the same brightness.
    for (double alpha = 0.2; alpha < _pi; alpha += 0.4)
        EXPECT_NEAR(p.phase_brightness(alpha), p.phase_brightness(-alpha), 1e-12)
            << " at phase angle " << alpha;

    // And a phase angle that has gone round the whole way is the same as one that has not.
    EXPECT_NEAR(p.phase_brightness(0.7), p.phase_brightness(0.7 + _pi*2), 1e-12);
    EXPECT_NEAR(p.phase_brightness(0.7), p.phase_brightness(0.7 - _pi*2), 1e-12);
}

TEST(PlanetPhotometryTest, CloudierWorldsFadeMoreGently)
{
    // A bare regolith world dims sharply off opposition -- the shadows between its grains open
    // up -- while a cloud deck scatters much more like a smooth ball and holds its brightness.
    Planet bare;
    bare.type = rocky;
    bare.albedo = 0.15;

    Planet shrouded;
    shrouded.type = gas_giant;
    shrouded.albedo = 0.5;

    EXPECT_LE(bare.cloud_deck_fraction(), shrouded.cloud_deck_fraction());

    double half_phase = _pi/2;
    EXPECT_LE(bare.phase_brightness(half_phase), shrouded.phase_brightness(half_phase));

    // The slope parameter is the IAU G, which lives between 0 and 1.
    EXPECT_GE(bare.phase_slope_parameter(), 0.0);
    EXPECT_LE(bare.phase_slope_parameter(), 1.0);
    EXPECT_GE(shrouded.cloud_deck_fraction(), 0.0);
    EXPECT_LE(shrouded.cloud_deck_fraction(), 1.0);
}

// =====================================================================
// The habitable zone
// =====================================================================

class PlanetHabitabilityTest : public UniverseFixture {};

TEST_F(PlanetHabitabilityTest, EvolvedStarsUsePhysicalLuminosityAndInvalidateMoonCache)
{
    for (const char* spectrum : {"SdB D", "K2III", "G2IV", "DA2"})
    {
        Star* host = make_star();
        strcpy(host->spectral_type, spectrum);
        host->temperature = sun_temp;
        host->absolute_magnitude = 10;
        host->volumetric_mean_radius = solar_radius;
        Planet* world = make_planet(host);
        Moon moon;
        moon.mass = earth_mass;
        moon.orbit = new Orbit();
        moon.orbit->center = world;
        moon.orbit->semimajor_axis = 4e8;
        EXPECT_TRUE(world->is_in_con_HZ());
        EXPECT_TRUE(moon.is_in_con_HZ());
        EXPECT_TRUE(world->has_approximate_HZ());
        host->volumetric_mean_radius *= 2;
        EXPECT_FALSE(world->is_in_con_HZ());
        EXPECT_FALSE(moon.is_in_con_HZ());
        EXPECT_DOUBLE_EQ(host->bolometric_luminosity(), 4);
        host->volumetric_mean_radius = NAN;
        EXPECT_GT(host->bolometric_luminosity(), 0);
        delete_the_universe();
    }
}

TEST_F(PlanetHabitabilityTest, DWLynAtPublishedTemperatureAndEstimatedRadiusIsTooHot)
{
    Star* host = make_star("DW Lyn", .47 * solar_mass);
    strcpy(host->spectral_type, "SdB D");
    host->temperature = 28400;
    host->volumetric_mean_radius = std::sqrt(G * host->mass / (pow(10.0, 5.35) / 100));
    host->absolute_magnitude = 10;
    Planet* world = make_planet(host, "DW Lyn b", 1.148 * AU);
    EXPECT_NEAR(world->est_bolometric_flux(), 25.5, .5);
    EXPECT_FALSE(world->is_in_con_HZ());
    EXPECT_TRUE(world->has_approximate_HZ());
    ASSERT_TRUE(world->set_habitable_orbit());
    EXPECT_GT(world->orbit->semimajor_axis / AU, 4);
    EXPECT_TRUE(world->is_in_con_HZ());
    delete_the_universe();
}

TEST_F(PlanetHabitabilityTest, SavedDWLynPropertiesRetainTheirPhysicalLuminosity)
{
    std::ifstream input("DWLyn.json");
    ASSERT_TRUE(input.good());
    const json document = json::parse(input);
    Star* host = make_star("DW Lyn");
    ASSERT_TRUE(host->from_json(Serialization::expand_output_record(document.at("DW Lyn"))));
    EXPECT_EQ(stellar_regime(host), regime_stellar);
    EXPECT_NEAR(host->bolometric_luminosity(), 33.6, .2);
    EXPECT_NEAR(host->stellar_parameters["logg_cgs"].get<double>(), 5.35, 1e-12);
    Planet* world = make_planet(host, "DW Lyn b", 1.148 * AU);
    EXPECT_FALSE(world->is_in_con_HZ());
    Star restored;
    ASSERT_TRUE(restored.from_json(host->to_json()));
    EXPECT_NEAR(restored.bolometric_luminosity(), host->bolometric_luminosity(), 1e-10);
    delete_the_universe();
}

TEST(ConservativeHZTest, PublishedMassAndStellarTemperatureAnchors)
{
    // Table 1 polynomials evaluated at the solar reference and two cool stars.
    // These anchors exercise all five mass-dependent coefficients, not just S_eff.
    const std::vector<std::array<double, 5>> anchors =
    {
        {5780, 0.99, 1.107, 1.188, 0.356},
        {2600, 0.81088746094512, 0.91289858126544, 0.98020135742016, 0.2227622194148},
        {3000, 0.81946576061872, 0.92197461158864, 0.98975333842496, 0.2329794468388},
        {5344, 0.940509463641781, 1.052547119698972, 1.129434114761082, 0.32966213309075},
        {7200, 1.16178355208752, 1.29636373033424, 1.39175471030336, 0.4356285302308}
    };
    for (const auto& row : anchors)
    {
        for (size_t i = 0; i < 3; ++i)
        {
            const double mass = std::array<double, 3>{0.1, 1, 5}[i];
            const auto limits = conservative_hz(row[0], mass);
            EXPECT_NEAR(limits.inner_flux, row[i + 1], 1e-12);
            EXPECT_NEAR(limits.outer_flux, row[4], 1e-12);
        }
    }
    EXPECT_NEAR(conservative_hz(5780, .55).inner_flux, 1.0485, 1e-12);
    EXPECT_NEAR(conservative_hz(5780, 3).inner_flux, 1.1475, 1e-12);
    EXPECT_DOUBLE_EQ(conservative_hz(5780, NAN).inner_flux, 1.107);
    EXPECT_DOUBLE_EQ(conservative_hz(5780, 0).inner_flux, 1.107);
    EXPECT_DOUBLE_EQ(conservative_hz(5780, .01).inner_flux, conservative_hz(5780, .1).inner_flux);
    EXPECT_DOUBLE_EQ(conservative_hz(5780, 10).inner_flux, conservative_hz(5780, 5).inner_flux);
    EXPECT_DOUBLE_EQ(conservative_hz(2000, 1).inner_flux, conservative_hz(2600, 1).inner_flux);
    EXPECT_DOUBLE_EQ(conservative_hz(9000, 1).inner_flux, conservative_hz(7200, 1).inner_flux);
}

TEST_F(PlanetHabitabilityTest, MassChangesTheInnerBoundaryButNotTheOuterBoundary)
{
    Star* host = make_star();
    host->temperature = 5780;
    host->absolute_magnitude = 4.74 - Star::bolometric_correction(host->temperature);
    Planet* world = make_planet(host);
    world->orbit->semimajor_axis = AU / std::sqrt(1.15);
    EXPECT_FALSE(world->is_in_con_HZ());
    world->mass = 5 * earth_mass;
    EXPECT_TRUE(world->is_in_con_HZ());
    world->mass = .1 * earth_mass;
    EXPECT_FALSE(world->is_in_con_HZ());
    for (double mass : {.1, 1.0, 5.0, 10.0})
    {
        world->mass = mass * earth_mass;
        world->orbit->semimajor_axis = AU / std::sqrt(.35);
        EXPECT_FALSE(world->is_in_con_HZ());
        world->orbit->semimajor_axis = AU / std::sqrt(.36);
        EXPECT_TRUE(world->is_in_con_HZ());
    }
    delete_the_universe();
}

TEST_F(PlanetHabitabilityTest, EccentricityChangesAveragedFluxAndInvalidatesMoonCache)
{
    Star* host = make_star();
    host->temperature = 5780;
    host->absolute_magnitude = 4.74 - Star::bolometric_correction(host->temperature);
    Planet* world = make_planet(host, "Outer world", AU / std::sqrt(.34));
    Moon* moon = new Moon();
    moon->mass = earth_mass;
    moon->orbit = new Orbit();
    moon->orbit->center = world;
    moon->orbit->semimajor_axis = 4e8;
    moon->orbit->eccentricity = .8;
    EXPECT_FALSE(world->is_in_con_HZ());
    EXPECT_FALSE(moon->is_in_con_HZ());
    world->orbit->eccentricity = .4;
    EXPECT_TRUE(world->is_in_con_HZ());
    EXPECT_TRUE(moon->is_in_con_HZ());
    world->orbit->semimajor_axis = AU / std::sqrt(1.05);
    world->orbit->eccentricity = 0;
    EXPECT_TRUE(world->is_in_con_HZ());
    world->orbit->eccentricity = .4;
    EXPECT_FALSE(world->is_in_con_HZ());
    EXPECT_FALSE(moon->is_in_con_HZ());
    world->orbit->eccentricity = NAN;
    EXPECT_TRUE(world->is_in_con_HZ());
    world->orbit->eccentricity = 1;
    EXPECT_FALSE(world->is_in_con_HZ());
    world->orbit->eccentricity = INFINITY;
    EXPECT_FALSE(world->is_in_con_HZ());
    delete moon;
    delete_the_universe();
}

TEST_F(PlanetHabitabilityTest, EmpiricalChartCandidatesAreNotAutomaticallyConservativeMembers)
{
    Star* host = make_star("GJ 1061");
    host->temperature = 2953;
    const double luminosity = 1.4 * .035 * .035;
    host->absolute_magnitude = 4.74 - 2.5 * std::log10(luminosity)
        - Star::bolometric_correction(host->temperature);
    Planet* world = make_planet(host, "GJ 1061 c", .035 * AU);
    world->mass = 1.74 * earth_mass;
    EXPECT_FALSE(world->is_in_con_HZ());
    host->temperature = 5344;
    host->absolute_magnitude = 4.74 - 2.5 * std::log10(.52)
        - Star::bolometric_correction(host->temperature);
    world->mass = 6.870596 * earth_mass;
    world->orbit->semimajor_axis = 1.334 * AU;
    world->orbit->eccentricity = .16;
    EXPECT_FALSE(world->is_in_con_HZ());
    // Seasonal periastron entry does not imply orbit-averaged membership.
    world->orbit->eccentricity = .6;
    EXPECT_TRUE(world->is_in_con_HZ());
    delete_the_universe();
}

TEST_F(PlanetHabitabilityTest, EarthIsInTheZoneAndItsNeighboursAreNot)
{
    Star* sun = make_star("Sol");

    Planet* earth = make_planet(sun, "Earth", AU);
    EXPECT_TRUE(earth->is_in_con_HZ()) << "one AU from a G2V star is the definition of the zone";

    Planet* mercury = make_planet(sun, "Too Close", 0.387 * AU);
    EXPECT_FALSE(mercury->is_in_con_HZ());

    Planet* jupiter = make_planet(sun, "Too Far", 5.2 * AU);
    EXPECT_FALSE(jupiter->is_in_con_HZ());

    // A planet in orbit around nothing has no zone to be in, rather than an answer by accident.
    Planet rogue;
    rogue.mass = earth_mass;
    EXPECT_FALSE(rogue.is_in_con_HZ());

    delete_the_universe();
}

TEST_F(PlanetHabitabilityTest, TheZoneFollowsTheStar)
{
    // A cooler star's zone is closer in. Rather than assert where it is -- which is a claim about
    // the Kopparapu coefficients, not about this code -- walk a planet outwards from each star
    // and find the band, then compare the two bands.
    auto find_zone = [this](Star* s, double& inner, double& outer)
    {
        Planet* wanderer = make_planet(s, "Wanderer", AU);
        inner = outer = 0;
        for (double au = 0.02; au < 10.0; au *= 1.05)
        {
            wanderer->orbit->semimajor_axis = au * AU;
            if (wanderer->is_in_con_HZ())
            {
                if (!inner) inner = au;
                outer = au;
            }
        }
    };

    Star* sun = make_star("Sol");
    double sun_inner = 0, sun_outer = 0;
    find_zone(sun, sun_inner, sun_outer);

    // The solar runaway boundary is about 0.95 AU for one Earth mass. Allow for
    // the coarse scan; Earth's membership is checked at exactly one AU above.
    ASSERT_GT(sun_inner, 0) << "a G2V star has a habitable zone";
    EXPECT_LT(sun_inner, 1.1);
    EXPECT_GT(sun_outer, 1.1) << "and it reaches out past the Earth";

    Star* cool = make_star("Red Dwarf");
    cool->temperature = 3200;
    cool->absolute_magnitude = 11.0;
    strcpy(cool->spectral_type, "M2V");
    double cool_inner = 0, cool_outer = 0;
    find_zone(cool, cool_inner, cool_outer);

    ASSERT_GT(cool_inner, 0) << "a red dwarf has one too, much closer in";
    EXPECT_LT(cool_outer, sun_inner) << "the whole of it is inside the Sun's inner edge";

    delete_the_universe();
}

// =====================================================================
// Deriving what a catalog did not state
// =====================================================================

TEST(PlanetEstimationTest, RadiusFromMass)
{
    // An exoplanet is often massed and not measured. One Earth mass should come back at about one
    // Earth radius, and a heavier world should be larger -- but not proportionally so, since rock
    // compresses under its own weight.
    Planet earth;
    earth.mass = earth_mass;
    earth.type = rocky;
    earth.estimate_radius();
    EXPECT_NEAR(earth.volumetric_mean_radius, earth_radius, earth_radius * 0.25);

    Planet heavy;
    heavy.mass = 5 * earth_mass;
    heavy.type = rocky;
    heavy.estimate_radius();
    EXPECT_GT(heavy.volumetric_mean_radius, earth.volumetric_mean_radius);
    EXPECT_LT(heavy.volumetric_mean_radius, 5 * earth.volumetric_mean_radius);

    // It is a derivation and not a fallback: it overwrites whatever radius the body had, which is
    // why the callers check first whether they have a measured one. Worth pinning, since the name
    // reads like it might defer to a value already there.
    Planet measured;
    measured.mass = earth_mass;
    measured.type = rocky;
    measured.volumetric_mean_radius = 1234567;
    measured.estimate_radius();
    EXPECT_NE(measured.volumetric_mean_radius, 1234567);
    EXPECT_NEAR(measured.volumetric_mean_radius, earth.volumetric_mean_radius, 1);

    // A mass that is not a number cannot give a radius that is; rather than pass the poison on to
    // everything that divides by a radius, it settles for Earth's.
    Planet nonsense;
    nonsense.mass = INFINITY;
    nonsense.type = gas_giant;
    nonsense.estimate_radius();
    EXPECT_TRUE(std::isfinite(nonsense.volumetric_mean_radius));
}

class PlanetAtmosphereTest : public UniverseFixture {};

TEST_F(PlanetAtmosphereTest, ScaleHeightRequiresAnAtmosphere)
{
    Star* sun = make_star("Sol");

    // No atmosphere at all: nothing to have a height, whatever the star is doing.
    Planet* airless = make_planet(sun, "Airless", AU);
    EXPECT_DOUBLE_EQ(airless->estimate_scale_height(), 0);

    // An atmosphere of no pressure is the same answer by a different route -- the object exists,
    // but there is nothing in it.
    Planet* vacuum = make_planet(sun, "Vacuum", AU);
    vacuum->ensure_atmosphere()->surface_pressure = 0;
    EXPECT_DOUBLE_EQ(vacuum->estimate_scale_height(), 0);

    // An Earth-sized world an AU out, with an atmosphere: a few kilometres, as ours is 8.5.
    Planet* warm = make_planet(sun, "Warm", AU);
    warm->ensure_atmosphere()->surface_pressure = oneatm;
    double earthlike = warm->estimate_scale_height();
    EXPECT_GT(earthlike, 0);
    EXPECT_GT(earthlike, 1000) << "a scale height of less than a kilometre is not an atmosphere";
    EXPECT_LT(earthlike, 100000);

    // Moved in towards the star, the same world is hotter, and a hotter atmosphere is puffier.
    warm->orbit->semimajor_axis = 0.5 * AU;
    double closer_in = warm->estimate_scale_height();
    EXPECT_GT(closer_in, earthlike) << "a hotter atmosphere is puffier";

    // Back out, and made heavier at the same radius: stronger gravity holds it down.
    warm->orbit->semimajor_axis = AU;
    EXPECT_NEAR(warm->estimate_scale_height(), earthlike, earthlike * 1e-9)
        << "and it comes back to where it was when the distance does";
    warm->mass = 5 * earth_mass;
    EXPECT_LT(warm->estimate_scale_height(), earthlike) << "stronger gravity holds it down";

    delete_the_universe();
}

// estimate_habitability() and classify() both used to reach for ensure_atmosphere() just to read
// from it, which default-constructs surface_pressure at one bar -- so any Solar System moon, or
// Mercury, or an asteroid, picked up a full Earth atmosphere the instant something merely asked
// "could this support life" or "what kind of body is this," which happens on every texture draw
// (generate_rocky_map() calls estimate_habitability()) and every catalog load (classify()). Real
// bodies must only get an atmosphere from catalogs/planets.json, the edit dialog, or (for
// exoplanets and Shift+A-created bodies) an explicit apply_cosmic_shoreline() call -- never as a
// side effect of being asked about.
TEST_F(PlanetAtmosphereTest, QueryingADryMoonDoesNotGiveItAnAtmosphere)
{
    Star* sun = make_star("Sol");                 // seqno 0 in a fresh universe, same as the real Sun
    Planet* earthlike_planet = make_planet(sun, "Earth", AU);

    // A body orbiting that planet, standing in for a real Moon: make_planet() takes only a Star*,
    // so this is wired up by hand the same way it does internally.
    Planet* moon = new Planet();
    strcpy(moon->name, "Moon");
    moon->namelen = 0;
    moon->mass = lunar_mass;
    moon->volumetric_mean_radius = 1737400;
    moon->orbit = new Orbit();
    moon->orbit->center = earthlike_planet;
    moon->orbit->center_name = earthlike_planet->name;
    moon->orbit->semimajor_axis = 384400000;
    moon->orbit->compute_period(moon->mass);
    moon->cenobj = earthlike_planet;
    append_cel(moon);

    ASSERT_EQ(moon->atm, nullptr) << "sanity check: starts genuinely airless, like the real Moon";

    moon->estimate_habitability();
    EXPECT_EQ(moon->atm, nullptr) << "querying habitability must not manufacture an atmosphere";

    moon->classify();
    EXPECT_EQ(moon->atm, nullptr) << "classify() must not manufacture an atmosphere either";

    EXPECT_DOUBLE_EQ(moon->get_surface_pressure(), 0.0);
    EXPECT_DOUBLE_EQ(moon->estimate_scale_height(), 0.0);

    delete_the_universe();
}

// The flip side: a genuine exoplanet host (anything but the Sun itself) is exactly who
// apply_cosmic_shoreline() is for, and it has to still work after classify() stopped doing its own
// separate copy of this.
TEST_F(PlanetAtmosphereTest, ApplyCosmicShorelineStillWorksForARealExoplanetHost)
{
    make_star("Not The Sun");                      // burns seqno 0 so the host below isn't mistaken for it
    Star* host = make_star("Hot Star");
    host->temperature = 6500;
    Planet* hot_jupiter = make_planet(host, "Scorcher", 0.02 * AU);
    hot_jupiter->mass = jupiter_mass;
    hot_jupiter->volumetric_mean_radius = jupiter_radius;

    ASSERT_EQ(hot_jupiter->atm, nullptr);
    hot_jupiter->apply_cosmic_shoreline();
    EXPECT_NE(hot_jupiter->atm, nullptr)
        << "a real exoplanet host must still be able to give its planet an atmosphere";

    delete_the_universe();
}

// get_atmospheric_tau() used to treat "computed tau of zero" as a proxy for "no composition data,"
// and would invent a random fictitious atmosphere to replace it. But a real, fully-specified
// atmosphere that's mostly inert gas -- Earth's N2/O2/Ar, none of which are greenhouse gases this
// model tracks -- legitimately computes to zero tau too. That's a real answer, not a missing one,
// and it must not get overwritten.
TEST_F(PlanetAtmosphereTest, RealCompositionWithZeroTauIsTrusted)
{
    Star* sun = make_star("Sol");

    Planet* earth = make_planet(sun, "Earth", AU);
    Atmosphere* eatm = earth->ensure_atmosphere();
    eatm->surface_pressure = oneatm;
    AtmosphereComposition* ecomp = eatm->ensure_composition();
    ecomp->N2_portion = 0.78;
    ecomp->O2_portion = 0.21;
    ecomp->Ar_portion = 0.01;

    EXPECT_DOUBLE_EQ(earth->get_atmospheric_tau(), 0.0);

    // The composition object itself, and the real gas fractions on it, must survive untouched --
    // not be silently replaced by ensure_composition()->generate_fictitious_for_planet().
    EXPECT_EQ(eatm->comp, ecomp);
    EXPECT_DOUBLE_EQ(ecomp->N2_portion, 0.78);
    EXPECT_DOUBLE_EQ(ecomp->O2_portion, 0.21);
    EXPECT_DOUBLE_EQ(ecomp->Ar_portion, 0.01);
    EXPECT_DOUBLE_EQ(ecomp->CO2_portion, 0.0) << "no fictitious greenhouse gas should have been invented";

    // A planet with pressure but genuinely no composition at all is the case this fallback exists
    // for, and should still get one invented for it.
    Planet* sketched = make_planet(sun, "Sketched", AU);
    sketched->ensure_atmosphere()->surface_pressure = oneatm;
    EXPECT_EQ(sketched->atm->comp, nullptr);
    sketched->get_atmospheric_tau();
    EXPECT_NE(sketched->atm->comp, nullptr) << "a planet with no composition data at all should still get one made up";

    delete_the_universe();
}

// Real bodies, real mass/radius/orbit/pressure/composition, checked against the estimate_
// scale_height() formula (H = RT/(Mg), g converted from the Earth-Gs estimate_surface_gravity()
// returns to m/s2 -- see the fix in Planet::estimate_scale_height()). Bounds are deliberately
// loose: equilibrium_temperature() runs through a fitted Bond-albedo model and an Eddington-gray
// greenhouse approximation, neither of which promises to land on the textbook surface temperature
// (real scale heights: Earth ~8.5 km, Venus ~15.9 km, Mars ~11.1 km, Jupiter ~27 km). What these
// bounds do pin down is the order of magnitude: a units bug like the one this guards against (the
// pre-fix code was off by the 9.80665 m/s2 -> Earth-Gs conversion) inflates every one of these by
// roughly 9.8x, which blows straight through the upper bound on all four.
TEST_F(PlanetAtmosphereTest, ScaleHeightIsSaneForRealPlanets)
{
    Star* sun = make_star("Sol");

    Planet* earth = make_planet(sun, "Earth", AU);
    earth->albedo = 0.306;
    Atmosphere* eatm = earth->ensure_atmosphere();
    eatm->surface_pressure = oneatm;
    AtmosphereComposition* ecomp = eatm->ensure_composition();
    ecomp->N2_portion = 0.78;
    ecomp->O2_portion = 0.21;
    ecomp->Ar_portion = 0.01;

    Planet* venus = make_planet(sun, "Venus", 0.723 * AU);
    venus->mass = 0.815 * earth_mass;
    venus->volumetric_mean_radius = 0.9499 * earth_radius;
    venus->albedo = 0.75;
    Atmosphere* vatm = venus->ensure_atmosphere();
    vatm->surface_pressure = 92 * oneatm;
    AtmosphereComposition* vcomp = vatm->ensure_composition();
    vcomp->CO2_portion = 0.965;
    vcomp->N2_portion = 0.035;

    Planet* mars = make_planet(sun, "Mars", 1.524 * AU);
    mars->mass = 0.1074 * earth_mass;
    mars->volumetric_mean_radius = 0.532 * earth_radius;
    mars->albedo = 0.25;
    Atmosphere* matm = mars->ensure_atmosphere();
    matm->surface_pressure = 610;
    AtmosphereComposition* mcomp = matm->ensure_composition();
    mcomp->CO2_portion = 0.95;
    mcomp->N2_portion = 0.027;
    mcomp->Ar_portion = 0.019;
    mcomp->O2_portion = 0.0013;

    Planet* jupiter = make_planet(sun, "Jupiter", 5.2 * AU);
    jupiter->mass = jupiter_mass;
    jupiter->volumetric_mean_radius = jupiter_radius;
    jupiter->albedo = 0.343;
    Atmosphere* jatm = jupiter->ensure_atmosphere();
    jatm->surface_pressure = oneatm;
    AtmosphereComposition* jcomp = jatm->ensure_composition();
    jcomp->H2_portion = 0.864;
    jcomp->He_portion = 0.136;

    struct Expectation { Planet* p; double min_m; double max_m; };
    Expectation expectations[] =
    {
        { earth,   2000, 30000 },
        { venus,   1000, 30000 },   // at the cloud deck (~1 bar), not Venus's 92-atm ground -- cooler, thinner
        { mars,    2000, 30000 },
        { jupiter, 2000, 60000 },
    };

    for (auto& e : expectations)
    {
        double H = e.p->estimate_scale_height();
        EXPECT_GT(H, e.min_m) << e.p->name << ": scale height implausibly thin";
        EXPECT_LT(H, e.max_m) << e.p->name << ": scale height implausibly puffy -- check for a units regression";

        // The cap in estimate_scale_height() should never be the thing holding a normal planet
        // down: a real world's scale height is a small fraction of its own radius.
        EXPECT_LT(H, e.p->volumetric_mean_radius * 0.05)
            << e.p->name << ": within the cap, but by coincidence rather than because it's tiny by nature";
    }

    delete_the_universe();
}

// Uranus and Neptune have no ground to give get_surface_pressure() a value, and it is often left
// at the default zero for exactly that reason. That must not read as "no atmosphere": both are
// gas/ice giants, so cloud_deck_fraction() is 1 regardless of what surface_pressure holds, and
// estimate_scale_height() should fall back to the same 1-bar cloud-top reference a gas giant with
// a populated pressure field gets, rather than returning 0 and rendering no haze at all.
// End to end, through equilibrium_temperature() and the Eddington-gray greenhouse: the three
// terrestrial atmospheres this app actually carries, ordered the way the real ones are. Venus is
// the case the CO2-CO2 collisional term in atmospheric_tau() exists for -- without it its 92 bar
// of CO2 only reached tau 5, and the surface came out near 430 K instead of somewhere in the 700s.
//
// The bounds are wide on purpose, and Venus is not pinned to its textbook 737 K. Two approximations
// stand between tau and the number here: estimate_bond_albedo() runs the geometric albedo through
// a fitted model that returns about 0.73 for Venus where the measured Bond albedo is 0.76 (worth
// tens of K on its own, and note that planets.json carries the measured value but cat.cpp never
// loads it), and a single-band gray atmosphere is a crude stand-in for real radiative transfer.
// What these bounds do pin down is that Venus lands in the right regime rather than hundreds of
// K below it, and that Earth and Mars did not move when it got there.
TEST_F(PlanetAtmosphereTest, DenseCO2GreenhouseIsSaneForRealPlanets)
{
    Star* sun = make_star("Sol");

    Planet* earth = make_planet(sun, "Earth", AU);
    earth->albedo = 0.367;
    Atmosphere* eatm = earth->ensure_atmosphere();
    eatm->surface_pressure = oneatm;
    AtmosphereComposition* ecomp = eatm->ensure_composition();
    ecomp->N2_portion = 0.78;
    ecomp->O2_portion = 0.21;
    ecomp->Ar_portion = 0.0093;
    ecomp->CO2_portion = 0.00042;
    ecomp->H2O_portion = 0.0025;
    ecomp->CH4_portion = 1.9e-6;

    // Straight out of planets.json: 9.3e6 Pa, 96.5% CO2 with the trace SO2, H2O and CO.
    Planet* venus = make_planet(sun, "Venus", 0.723 * AU);
    venus->mass = 0.815 * earth_mass;
    venus->volumetric_mean_radius = 0.9499 * earth_radius;
    venus->albedo = 0.689;
    Atmosphere* vatm = venus->ensure_atmosphere();
    vatm->surface_pressure = 9.3e6;
    AtmosphereComposition* vcomp = vatm->ensure_composition();
    vcomp->CO2_portion = 0.965;
    vcomp->N2_portion = 0.035;
    vcomp->SO2_portion = 1.5e-4;
    vcomp->H2O_portion = 2e-5;
    vcomp->CO_portion = 1.7e-5;

    Planet* mars = make_planet(sun, "Mars", 1.524 * AU);
    mars->mass = 0.1074 * earth_mass;
    mars->volumetric_mean_radius = 0.5320 * earth_radius;
    mars->albedo = 0.17;
    Atmosphere* matm = mars->ensure_atmosphere();
    matm->surface_pressure = 0.00636 * oneatm;
    AtmosphereComposition* mcomp = matm->ensure_composition();
    mcomp->CO2_portion = 0.9532;
    mcomp->N2_portion = 0.027;
    mcomp->Ar_portion = 0.016;

    double t_earth = earth->estimate_surface_temperature();
    double t_venus = venus->estimate_surface_temperature();
    double t_mars  = mars->estimate_surface_temperature();

    // Venus: hot enough to melt lead, which is the whole point of the collisional term.
    EXPECT_GT(t_venus, 650.0) << "the dense-CO2 greenhouse has collapsed back to a band-only model";
    EXPECT_LT(t_venus, 900.0) << "the collisional coefficient has run away";
    EXPECT_GT(venus->get_atmospheric_tau(), 55.0);

    // Earth and Mars sit far below the pressure where collisional absorption bites, so both keep
    // the modest greenhouse they had before: a few tens of K above equilibrium, and no more.
    EXPECT_NEAR(t_earth, 277.0, 25.0);
    EXPECT_NEAR(t_mars,  245.0, 25.0);
    EXPECT_LT(earth->get_atmospheric_tau(), 1.0);
    EXPECT_LT(mars->get_atmospheric_tau(),  1.0);

    // Each still warmer than it would be bare, and in the right order relative to each other.
    EXPECT_GT(t_earth, earth->equilibrium_temperature());
    EXPECT_GT(t_mars,  mars->equilibrium_temperature());
    EXPECT_GT(t_venus, t_earth);
    EXPECT_GT(t_earth, t_mars);

    delete_the_universe();
}

TEST_F(PlanetAtmosphereTest, DenseAtmospheresHaveSmoothBoundedInferredWarming)
{
    Planet* world = make_planet(make_star(), "Dense greenhouse", 0.2 * AU);
    Atmosphere* air = world->ensure_atmosphere();
    air->ensure_composition()->CO2_portion = 0.965;
    air->comp->N2_portion = 0.035;
    const double equilibrium = world->equilibrium_temperature();
    double previous = equilibrium;
    for (int step = 0; step <= 120; ++step)
    {
        const double pressure = std::pow(10.0, 2 + step * 0.05);
        air->surface_pressure = pressure;
        const double temperature = world->temperature_at_pressure(pressure);
        EXPECT_TRUE(std::isfinite(temperature));
        EXPECT_GE(temperature, previous);
        EXPECT_GE(temperature, equilibrium);
        EXPECT_LE(temperature - equilibrium, 600 + 1e-9);
        EXPECT_LT(temperature - previous, 50);
        const double original = equilibrium * std::pow(1 + 1.8 * world->get_atmospheric_tau(), 0.25);
        if (original - equilibrium <= 500) EXPECT_NEAR(temperature, original, 1e-9);
        previous = temperature;
    }
    const double pressure = 1e8;
    air->surface_pressure = pressure;
    const double original = equilibrium * std::pow(1 + 1.8 * world->get_atmospheric_tau(), 0.25);
    EXPECT_GT(original, 4000);
    EXPECT_LT(world->estimate_surface_temperature(), lava_T_cutoff);
    EXPECT_DOUBLE_EQ(world->get_surface_pressure(), pressure);
    world->classify(false, true, true);
    EXPECT_EQ(world->type, rocky);
}

TEST_F(PlanetAtmosphereTest, GreenhouseFalloffRetainsIrradiationDrivenLavaAndSuppliedTemperatures)
{
    Planet* world = make_planet(make_star(), "Strong irradiation", 0.02 * AU);
    world->ensure_atmosphere()->surface_pressure = 5e7;
    world->atm->ensure_composition()->CO2_portion = 1;
    const double equilibrium = world->equilibrium_temperature();
    ASSERT_GT(equilibrium, lava_T_cutoff);
    EXPECT_GE(world->estimate_surface_temperature(), equilibrium);
    world->classify(false, true, true);
    EXPECT_EQ(world->type, lavaworld);
    world->temperature = 4000;
    EXPECT_DOUBLE_EQ(world->estimate_surface_temperature(), 4000);
    Planet restored;
    ASSERT_TRUE(restored.from_json(world->to_json()));
    EXPECT_DOUBLE_EQ(restored.estimate_surface_temperature(), 4000);
    EXPECT_DOUBLE_EQ(restored.get_surface_pressure(), 5e7);
}

TEST_F(PlanetAtmosphereTest, IceGiantWithNoSurfacePressureStillGetsAHaze)
{
    Star* sun = make_star("Sol");

    Planet* neptune = make_planet(sun, "Neptune", 30.1 * AU);
    neptune->type = ice_giant;
    neptune->lock_type = true;
    neptune->mass = 17.15 * earth_mass;
    neptune->volumetric_mean_radius = 3.865 * earth_radius;
    neptune->albedo = 0.29;
    Atmosphere* natm = neptune->ensure_atmosphere();
    natm->surface_pressure = 0;                          // exactly the gap this test guards against
    AtmosphereComposition* ncomp = natm->ensure_composition();
    ncomp->H2_portion = 0.80;
    ncomp->He_portion = 0.19;
    ncomp->CH4_portion = 0.01;

    EXPECT_DOUBLE_EQ(neptune->get_surface_pressure(), 0.0) << "sanity check on the test's own setup";
    EXPECT_DOUBLE_EQ(neptune->cloud_deck_fraction(), 1.0);

    double H = neptune->estimate_scale_height();
    EXPECT_GT(H, 0) << "a gas/ice giant must get a haze from the cloud-top reference pressure "
        "even when surface_pressure was never given a value";
    EXPECT_LT(H, neptune->volumetric_mean_radius * 0.05 * 1.0000001);

    delete_the_universe();
}

// A world with no measured composition or temperature -- exactly the shape of a directly-imaged,
// wide-orbit exoplanet like COCONUTS-2 b, whose orbital archive gives a period and semimajor axis
// but nothing about its atmosphere -- can still send T or g to extremes through the estimation
// pipeline (a bad greenhouse tau, an underestimated gravity). Whatever the upstream cause, the
// rendered glow must never be allowed to swallow the planet: confirm the absolute cap holds even
// when the raw RT/(Mg) value would clearly blow past it.
TEST_F(PlanetAtmosphereTest, ScaleHeightCapHoldsForAPathologicalPlanet)
{
    Star* sun = make_star("Sol");

    // Cranked far hotter than any real greenhouse effect would produce, on a low-gravity world:
    // T high and g low both push H up, so this is a stress case, not a realistic one.
    Planet* monster = make_planet(sun, "Monster", 0.05 * AU);
    monster->mass = 0.01 * earth_mass;
    monster->volumetric_mean_radius = 5 * earth_radius;
    monster->albedo = 0.0;
    Atmosphere* matm = monster->ensure_atmosphere();
    matm->surface_pressure = oneatm;
    AtmosphereComposition* mcomp = matm->ensure_composition();
    mcomp->H2_portion = 1.0;

    double H = monster->estimate_scale_height();
    EXPECT_GT(H, 0);
    EXPECT_LE(H, monster->volumetric_mean_radius * 0.05 * 1.0000001)
        << "the cap must hold regardless of how extreme the upstream temperature/gravity estimate gets";

    delete_the_universe();
}

TEST(PlanetEstimationTest, SurfaceGravityAndDensityAgree)
{
    // Two derivations of the same body from the same two numbers; they have to be consistent
    // with each other, and with the Earth, which is where both are calibrated.
    Planet earth;
    earth.mass = earth_mass;
    earth.volumetric_mean_radius = earth_radius;

    EXPECT_NEAR(earth.estimate_surface_gravity(), 1.0, 1e-9);
    EXPECT_NEAR(earth.density(), 5.51, 0.05);

    // Same density, bigger world: gravity goes up with the radius.
    Planet bigger;
    bigger.volumetric_mean_radius = 2 * earth_radius;
    bigger.mass = earth_mass * 8;                       // eight times the volume, same density
    EXPECT_NEAR(bigger.density(), earth.density(), 1e-9);
    EXPECT_NEAR(bigger.estimate_surface_gravity(), 2.0, 1e-9);
}

// =====================================================================
// Exoplanet Inclination Reconciliation Tests
// =====================================================================

TEST(ExoplanetInclinationTest, GJ876_PreservesSuppliedInclinations)
{
    Star host;
    snprintf(host.name, sizeof(host.name), "GJ 876");

    Planet pb, pc, pd, pe;
    snprintf(pd.name, sizeof(pd.name), "GJ 876 d");
    snprintf(pc.name, sizeof(pc.name), "GJ 876 c");
    snprintf(pb.name, sizeof(pb.name), "GJ 876 b");
    snprintf(pe.name, sizeof(pe.name), "GJ 876 e");

    pd.orbit = new Orbit();
    pc.orbit = new Orbit();
    pb.orbit = new Orbit();
    pe.orbit = new Orbit();

    pd.orbit->period = 1.9378 * oneday;
    pc.orbit->period = 30.088 * oneday;
    pb.orbit->period = 61.116 * oneday;
    pe.orbit->period = 124.69 * oneday;

    pd.mass = 6.8 * earth_mass;
    pc.mass = 227.0 * earth_mass;
    pb.mass = 730.0 * earth_mass;
    pe.mass = 15.0 * earth_mass;

    pd.type = rocky;
    pc.type = gas_giant;
    pb.type = gas_giant;
    pe.type = gas_giant;

    std::vector<Planet*> planets = { &pd, &pc, &pb, &pe };
    // b has 101.0 deg from Gaia DR3, while d, c, e have 59.0 deg from dynamical fits
    std::vector<double> pincls = 
    {
        59.0 * fiftyseventh,
        59.0 * fiftyseventh,
        101.0 * fiftyseventh,
        59.0 * fiftyseventh
    };
    std::vector<double> pnodes = { 0, 0, 0, 0 };

    CatalogReader::reconcile_exoplanet_inclinations(&host, planets, pincls, pnodes);

    const double expected[] = {59, 59, 101, 59};
    for (int i = 0; i < 4; i++)
    {
        EXPECT_NEAR(pincls[i] * fiftyseven, expected[i], 1e-8);
    }
}

TEST(ExoplanetInclinationTest, HD3167_PreservesSuppliedRVInclinations)
{
    Star host;
    snprintf(host.name, sizeof(host.name), "HD 3167");

    Planet pb, pd, pc, pe;
    snprintf(pb.name, sizeof(pb.name), "HD 3167 b");
    snprintf(pd.name, sizeof(pd.name), "HD 3167 d");
    snprintf(pc.name, sizeof(pc.name), "HD 3167 c");
    snprintf(pe.name, sizeof(pe.name), "HD 3167 e");

    pb.orbit = new Orbit();
    pd.orbit = new Orbit();
    pc.orbit = new Orbit();
    pe.orbit = new Orbit();

    pb.orbit->period = 0.9596 * oneday;
    pd.orbit->period = 8.509 * oneday;
    pc.orbit->period = 29.845 * oneday;
    pe.orbit->period = 102.09 * oneday;

    double mass_d_orig = 6.9 * earth_mass;
    double mass_e_orig = 8.5 * earth_mass;

    pb.mass = 5.0 * earth_mass;
    pd.mass = mass_d_orig;
    pc.mass = 9.8 * earth_mass;
    pe.mass = mass_e_orig;
    pd.msini = mass_d_orig * sin(39.0 * fiftyseventh);
    pe.msini = mass_e_orig * sin(41.0 * fiftyseventh);

    pb.type = rocky;
    pd.type = rocky;
    pc.type = ice_giant;
    pe.type = ice_giant;

    std::vector<Planet*> planets = { &pb, &pd, &pc, &pe };
    // b & c are transiting (83.4, 89.5 deg), d & e are unconstrained RV posteriors (39.0, 41.0 deg)
    std::vector<double> pincls =
    {
        83.4 * fiftyseventh,
        39.0 * fiftyseventh,
        89.5 * fiftyseventh,
        41.0 * fiftyseventh
    };
    std::vector<double> pnodes = { 0, 0, 0, 0 };

    CatalogReader::reconcile_exoplanet_inclinations(&host, planets, pincls, pnodes);

    EXPECT_NEAR(pincls[1] * fiftyseven, 39, 1e-8);
    EXPECT_NEAR(pincls[3] * fiftyseven, 41, 1e-8);
    EXPECT_DOUBLE_EQ(pd.mass, mass_d_orig);
    EXPECT_DOUBLE_EQ(pe.mass, mass_e_orig);
}

TEST(ExoplanetInclinationTest, PreservesSuppliedSupplementaryPlanes)
{
    Star host;
    snprintf(host.name, sizeof(host.name), "PDS 70");

    Planet pb, pc, pe;
    snprintf(pb.name, sizeof(pb.name), "PDS 70 b");
    snprintf(pc.name, sizeof(pc.name), "PDS 70 c");
    snprintf(pe.name, sizeof(pe.name), "PDS 70 e");

    pb.orbit = new Orbit();
    pc.orbit = new Orbit();
    pe.orbit = new Orbit();

    pb.orbit->period = 43800.0 * oneday;
    pc.orbit->period = 80300.0 * oneday;
    pe.orbit->period = 120000.0 * oneday;

    pb.mass = 3.0 * jupiter_mass;
    pc.mass = 2.0 * jupiter_mass;
    pe.mass = 1.0 * jupiter_mass;

    pb.type = gas_giant;
    pc.type = gas_giant;
    pe.type = gas_giant;

    std::vector<Planet*> planets = { &pb, &pc, &pe };
    // b & c published as ~131 deg, e published as 49.5 deg (180 - 130.5 deg)
    std::vector<double> pincls =
    {
        131.0 * fiftyseventh,
        130.5 * fiftyseventh,
        49.5 * fiftyseventh
    };
    std::vector<double> pnodes =
    {
        30.0 * fiftyseventh,
        30.0 * fiftyseventh,
        30.0 * fiftyseventh
    };

    CatalogReader::reconcile_exoplanet_inclinations(&host, planets, pincls, pnodes);

    const double expected[] = {131, 130.5, 49.5};
    for (int i = 0; i < 3; ++i)
    {
        EXPECT_NEAR(pincls[i] * fiftyseven, expected[i], 1e-8);
        EXPECT_NEAR(pnodes[i] * fiftyseven, 30, 1e-8);
    }
}

TEST(ExoplanetInclinationTest, PreservesHotJupiterExemption)
{
    Star host;
    snprintf(host.name, sizeof(host.name), "WASP-107");

    Planet pb, pc;
    snprintf(pb.name, sizeof(pb.name), "WASP-107 b");
    snprintf(pc.name, sizeof(pc.name), "WASP-107 c");

    pb.orbit = new Orbit();
    pc.orbit = new Orbit();

    pb.orbit->period = 5.72 * oneday;
    pc.orbit->period = 1088.0 * oneday;

    pb.mass = 0.12 * jupiter_mass;
    pb.volumetric_mean_radius = 0.94 * jupiter_radius;
    pb.inclination_error_upper = 30 * fiftyseventh;
    pb.inclination_error_lower = -30 * fiftyseventh;
    pc.mass = 0.36 * jupiter_mass;
    pc.inclination_error_upper = 0.5 * fiftyseventh;
    pc.inclination_error_lower = -0.5 * fiftyseventh;

    pb.type = hot_jupiter;
    pc.type = gas_giant;

    std::vector<Planet*> planets = { &pb, &pc };
    std::vector<double> pincls =
    {
        89.5 * fiftyseventh,
        45.0 * fiftyseventh
    };
    std::vector<double> pnodes = { 0, 0 };

    CatalogReader::reconcile_exoplanet_inclinations(&host, planets, pincls, pnodes);

    // The hot jupiter b must preserve its distinct orbital inclination
    EXPECT_NEAR(pincls[0] * fiftyseven, 89.5, 0.1);
}

TEST(ExoplanetInclinationTest, TwoDegreeCutoffDoesNotDependOnReferencePlaneOrPlanetType)
{
    for (double reference : {10.0, 90.0, 170.0})
    {
        for (bool hot : {false, true})
        {
            Star host;
            host.has_disk = true;
            host.disk_heliocen_inclination = reference * fiftyseventh;
            Planet low, boundary, polar, retrograde;
            polar.transiting = true;
            low.type = hot ? hot_jupiter : rocky;
            std::vector<Planet*> planets = {&low, &boundary, &polar, &retrograde};
            std::vector<double> inclinations = {0.4 * fiftyseventh, 2 * fiftyseventh, half_pi, _pi};
            std::vector<double> nodes = {0, 0.2, 0.3, 0.4};
            CatalogReader::reconcile_exoplanet_inclinations(&host, planets, inclinations, nodes);
            // A confirmed transit outranks the disk for an unknown planetary plane (E07).
            EXPECT_NEAR(inclinations[0] * fiftyseven, 90, 1e-8);
            EXPECT_NEAR(inclinations[1] * fiftyseven, 2, 1e-8);
            EXPECT_DOUBLE_EQ(inclinations[2], half_pi);
            EXPECT_DOUBLE_EQ(inclinations[3], _pi);
            EXPECT_DOUBLE_EQ(nodes[1], 0.2);
            EXPECT_DOUBLE_EQ(nodes[2], 0.3);
            EXPECT_DOUBLE_EQ(nodes[3], 0.4);
        }
    }
    Planet single;
    std::vector<Planet*> planets = {&single};
    std::vector<double> inclinations = {0.4 * fiftyseventh}, nodes = {0};
    CatalogReader::reconcile_exoplanet_inclinations(nullptr, planets, inclinations, nodes);
    EXPECT_DOUBLE_EQ(inclinations[0], 0);
}

TEST(ExoplanetInclinationTest, BroadEstimatesRequireAConflictingPrecisePlanet)
{
    for (double precise : {0.0, 60.0, 86.45})
    {
        Star host;
        host.has_disk = true;
        host.disk_heliocen_inclination = 90 * fiftyseventh;
        Planet first, second, reference;
        reference.inclination_error_upper = 0.5 * fiftyseventh;
        reference.inclination_error_lower = -0.5 * fiftyseventh;
        first.inclination_error_upper = 34 * fiftyseventh;
        first.inclination_error_lower = -24 * fiftyseventh;
        second.inclination_error_upper = 32 * fiftyseventh;
        second.inclination_error_lower = -23 * fiftyseventh;
        std::vector<Planet*> planets = {&first, &second};
        std::vector<double> inclinations = {39 * fiftyseventh, 41 * fiftyseventh};
        std::vector<double> nodes = {0, 0};
        if (precise)
        {
            planets.push_back(&reference);
            inclinations.push_back(precise * fiftyseventh);
            nodes.push_back(0);
        }
        CatalogReader::reconcile_exoplanet_inclinations(&host, planets, inclinations, nodes);
        EXPECT_NEAR(inclinations[0] * fiftyseven, precise > 73 ? precise : 39, 1e-8);
        EXPECT_NEAR(inclinations[1] * fiftyseven, precise > 73 ? precise : 41, 1e-8);
    }
}

TEST(PlanetTest, SystemViewRingsQueueCorrectly)
{
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920, 1080);
    dispcx = 960;
    dispcy = 540;

    Planet p;
    strcpy(p.name, "Saturn");
    p.volumetric_mean_radius = 58232000;
    p.ring_radius = 1.3678e8;
    p.drawnx = 500;
    p.drawny = 540;
    p.drawnxmin = 450;
    p.drawnxmax = 550;

    ViewMode old_mode = view_mode;
    view_mode = vm_system;

    // Must execute cleanly without crash or infinite recursion
    draw_ring_gpu(&p, 50.0);

    // Also test fallback when arad is not passed explicitly
    draw_ring_gpu(&p);

    view_mode = old_mode;
    ImGui::DestroyContext(ctx);
}

TEST(PlanetTest, ObliqueViewNearPlanet_NotCulledWhenLimbInFrustum)
{
    ImGuiContext* ctx = ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920, 1080);
    dispcx = 960;
    dispcy = 540;
    zoom = 1.0;

    Planet earth;
    strcpy(earth.name, "Earth");
    earth.volumetric_mean_radius = 6371000.0;
    earth.seqno = 3;
    earth.looked_for_maps = true;
    whereami = -1;
    view_mode = vm_spaceship;

    // Observer at distance 6800 km from center of Earth.
    // Earth is positioned at (0, -6800000, 0) relative to viewer.
    earth.tmprel = Point(0, -6800000.0, 0);

    // Tilt look direction up by 5 degrees above the horizontal plane (altitude = 5 * pi / 180),
    // looking away from Earth's center (which is at -90 degrees, nadir).
    // The angle between look direction and Earth's center is 95 degrees (> 90 degrees),
    // so the center of Earth has camera_space.z < 0.
    azimuth = 0.0;
    azimuth_correction = 0.0;
    altitude = 5.0 * fiftyseventh;

    // Verify Cartesian2D of center produces sentinel -1e29 because cz < 0
    Point rel = earth.tmprel;
    Cartesian2D cart(rel, azimuth + azimuth_correction, altitude, zoom);
    EXPECT_LT(cart.x, -1e20);
    EXPECT_LT(cart.y, -1e20);

    // Camera-space geometry
    Point cel_azrot = rotate3D(to_viewer_plane(earth.tmprel), center, yaxis, -(azimuth + azimuth_correction));
    Point camera_space = rotate3D(cel_azrot, center, xaxis, altitude);
    EXPECT_LT(camera_space.z, 0.0);

    double d = camera_space.magnitude();
    double obj_r = earth.get_equatorial_radius() * 1.25;
    EXPECT_GT(d, obj_r * 0.5);

    double alpha = asin(std::min(1.0, obj_r / d));
    double cos_theta = std::max(-1.0, std::min(1.0, camera_space.z / d));
    double theta = acos(cos_theta);
    double theta_min = std::max(0.0, theta - alpha);

    double r_diag = sqrt(dispcx * dispcx + dispcy * dispcy) / (dispcx * zoom);
    double max_half_fov = atan(r_diag) + 0.2;

    // The limb of Earth must still be inside the view frustum
    EXPECT_LE(theta_min, max_half_fov);

    // Render sphere impostor via GPU path
    double arad = asin(std::min(1.0, earth.volumetric_mean_radius / d));
    int res = draw_sphere_gpu(&earth, arad);
    EXPECT_GT(res, 0);
    EXPECT_TRUE(earth.onscreen);
    EXPECT_LE(earth.drawnymin, 1080.0f);
    EXPECT_GE(earth.drawnymax, 0.0f);

    ImGui::DestroyContext(ctx);
}


TEST_F(PlanetClassificationEvidenceTest, NewStellarOrbitsUseTheConservativeZone)
{
    for (double temp : {3000.0, static_cast<double>(sun_temp), 7200.0})
    {
        Star* host = make_star();
        host->temperature = temp;
        Planet* body = make_planet(host);
        body->orbit->semimajor_axis = 1e8;
        body->orbit->period = 7 * oneday;
        EXPECT_TRUE(body->set_habitable_orbit());
        EXPECT_TRUE(body->is_in_con_HZ());
        const double period = body->orbit->period;
        body->orbit->compute_period(body->mass);
        EXPECT_DOUBLE_EQ(period, body->orbit->period);
    }
}

TEST(PlanetPhotometryTest, JovianCreationAlbedoSurvivesMagnitudeRecalculation)
{
    Planet body;
    body.type = hot_jupiter;
    body.volumetric_mean_radius = 1.6 * jupiter_radius;
    body.estimate_albedo_and_absmagn();
    EXPECT_DOUBLE_EQ(body.albedo, .01);

    body.set_geometric_albedo(Planet::jovian_geometric_albedo);
    EXPECT_DOUBLE_EQ(body.albedo, .5);
    body.estimate_albedo();
    EXPECT_NEAR(body.albedo, .5, 1e-12);
}

TEST(OrbitalSpacingTest, ScreensCloseCrossingAndMassiveOrbits)
{
    EXPECT_TRUE(orbital_spacing_warning(AU, 0, earth_mass, AU, 0, earth_mass, solar_mass));
    EXPECT_TRUE(orbital_spacing_warning(AU, 0, earth_mass, 1.02 * AU, 0, earth_mass, solar_mass));
    EXPECT_FALSE(orbital_spacing_warning(AU, 0, earth_mass, 1.52 * AU, 0, earth_mass, solar_mass));
    EXPECT_TRUE(orbital_spacing_warning(AU, 0.4, earth_mass, 1.52 * AU, 0.2, earth_mass, solar_mass));
    EXPECT_TRUE(orbital_spacing_warning(AU, 0, jupiter_mass, 1.2 * AU, 0, jupiter_mass, solar_mass));
    EXPECT_FALSE(orbital_spacing_warning(AU, 0, earth_mass, 1.2 * AU, 0, earth_mass, solar_mass));
    EXPECT_FALSE(orbital_spacing_warning(0, 0, earth_mass, AU, 0, earth_mass, solar_mass));
}

TEST(OrbitalSpacingTest, ResonanceCandidatesKeepTheSimplestRatiosAndStopAtTheCap)
{
    struct Candidate { int m, n, sibling; };
    std::vector<int> siblings(1000);
    int calls = 0;
    const auto build = [&](int sibling, int m, int n, Candidate& candidate)
    {
        ++calls;
        candidate = {m, n, sibling};
        return true;
    };
    const auto capped = simplest_resonance_candidates<Candidate>(siblings, build);
    ASSERT_EQ(capped.size(), resonance_candidate_limit);
    EXPECT_EQ(calls, resonance_candidate_limit);
    for (const auto& candidate : capped) EXPECT_EQ(candidate.m + candidate.n, 5);
    siblings = {1, 2};
    const auto all = simplest_resonance_candidates<Candidate>(siblings, build, 1000);
    const auto limited = simplest_resonance_candidates<Candidate>(siblings, build, 12);
    ASSERT_GT(all.size(), limited.size());
    ASSERT_EQ(limited.size(), 12u);
    for (size_t i = 1; i < limited.size(); ++i)
    {
        EXPECT_LE(limited[i-1].m + limited[i-1].n, limited[i].m + limited[i].n);
    }
    for (size_t i = limited.size(); i < all.size(); ++i)
    {
        EXPECT_LE(limited.back().m + limited.back().n, all[i].m + all[i].n);
    }
    EXPECT_TRUE(simplest_resonance_candidates<Candidate>(siblings, build, 0).empty());
}

TEST(OrbitalSpacingTest, RejectedResonancesDoNotConsumeTheCandidateLimit)
{
    struct Candidate { int m, n, sibling; };
    const std::vector<int> siblings = {0, 1, 2, 3};
    const auto candidates = simplest_resonance_candidates<Candidate>(siblings,
        [](int sibling, int m, int n, Candidate& candidate)
        {
            if (sibling % 2 == 0) return false;
            candidate = {m, n, sibling};
            return true;
        }, 10);
    ASSERT_EQ(candidates.size(), 10u);
    for (const auto& candidate : candidates) EXPECT_EQ(candidate.sibling % 2, 1);
}

// Disabled: automatic condensation conflicts with authored atmospheres (C10/C11).
TEST_F(PlanetClassificationEvidenceTest, DISABLED_ColdAtmospheresCondenseAndConverge)
{
    Planet* world = make_planet(make_star());
    Atmosphere* air = world->ensure_atmosphere();
    AtmosphereComposition* gases = air->ensure_composition();
    air->surface_pressure = oneatm;
    gases->N2_portion = 0.99;
    gases->CO2_portion = 0.01;
    const double cold = world->condense_atmosphere(35, 35);
    EXPECT_LT(air->surface_pressure, 1.0);
    EXPECT_DOUBLE_EQ(gases->CO2_portion, 0);
    EXPECT_NEAR(cold, 35, 0.1);
    const double pressure = air->surface_pressure;
    EXPECT_NEAR(world->condense_atmosphere(35, cold), cold, 1e-6);
    EXPECT_NEAR(air->surface_pressure, pressure, 1e-6);
    world->condense_atmosphere(2, 2);
    EXPECT_DOUBLE_EQ(air->surface_pressure, 0);
    EXPECT_DOUBLE_EQ(gases->N2_portion, 0);
    EXPECT_DOUBLE_EQ(air->tau, 0);
}

TEST_F(PlanetClassificationEvidenceTest, CondensationRetainsWarmAirAndRespectsPartialPressure)
{
    Planet* world = make_planet(make_star());
    Atmosphere* air = world->ensure_atmosphere();
    AtmosphereComposition* gases = air->ensure_composition();
    air->surface_pressure = oneatm;
    gases->N2_portion = 0.78;
    gases->O2_portion = 0.21;
    gases->Ar_portion = 0.01;
    EXPECT_NEAR(world->condense_atmosphere(288, 288), 288, 1e-6);
    EXPECT_NEAR(air->surface_pressure, oneatm, 1e-6);
    gases->N2_portion = 0.999;
    gases->O2_portion = gases->Ar_portion = 0;
    gases->CO2_portion = 0.001;
    world->condense_atmosphere(180, 180);
    EXPECT_NEAR(air->surface_pressure, oneatm, 1e-6);
    EXPECT_NEAR(gases->CO2_portion, 0.001, 1e-9);
}

TEST_F(PlanetClassificationEvidenceTest, DISABLED_CondensationRecalculatesGreenhouseCooling)
{
    Planet* world = make_planet(make_star());
    Atmosphere* air = world->ensure_atmosphere();
    AtmosphereComposition* gases = air->ensure_composition();
    air->surface_pressure = 5 * oneatm;
    gases->CO2_portion = 1;
    const double final_k = world->condense_atmosphere(100, 170);
    EXPECT_LT(final_k, 110);
    EXPECT_LT(air->surface_pressure, 100);
    const double pressure = air->surface_pressure;
    EXPECT_NEAR(world->condense_atmosphere(100, final_k), final_k, 1e-6);
    EXPECT_NEAR(air->surface_pressure, pressure, 1e-6);
}

TEST_F(PlanetClassificationEvidenceTest, DISABLED_TemperatureQueriesApplyColdLimitsWithoutRestoringFrozenGases)
{
    Planet* world = make_planet(make_star(), "Frozen atmosphere", 100 * AU);
    Atmosphere* air = world->ensure_atmosphere();
    air->surface_pressure = oneatm;
    air->ensure_composition()->N2_portion = 1;
    EXPECT_TRUE(std::isfinite(world->estimate_surface_temperature()));
    EXPECT_LT(air->surface_pressure, 0.1);
    world->condense_atmosphere(2, 2);
    air->surface_pressure = oneatm;
    EXPECT_DOUBLE_EQ(world->condense_atmosphere(2, 2), 2);
    EXPECT_DOUBLE_EQ(air->surface_pressure, 0);
}

TEST_F(PlanetClassificationEvidenceTest, LocalClimateHasColdPolesWarmDesertsAndFiniteVacuum)
{
    Planet* world = make_planet(make_star());
    world->temperature = 288;
    world->sidereal_rotational_period = oneday;
    world->ensure_atmosphere()->surface_pressure = oneatm;
    world->has_water = 0.71;
    const double desert = world->est_local_temp(25 * fiftyseventh, 0);
    const double north = world->est_local_temp(half_pi, 0);
    const double south = world->est_local_temp(-half_pi, 0);
    EXPECT_GT(desert, 290);
    EXPECT_LT(north, 270);
    EXPECT_LT(south, 270);
    EXPECT_NEAR(north, south, 1e-8);
    world->atm->surface_pressure = 0;
    for (double lat : {-half_pi, 0.0, half_pi})
    {
        const double vacuum = world->est_local_temp(lat, 0);
        EXPECT_TRUE(std::isfinite(vacuum));
        EXPECT_GE(vacuum, 2.7);
    }
}

TEST_F(PlanetClassificationEvidenceTest, LocalClimateUsesEarthBumpMapInMeters)
{
    if (!std::filesystem::exists("maps/Earth_surf.jpg") || !std::filesystem::exists("maps/Earth_bump.png"))
        GTEST_SKIP() << "Earth map images are absent";
    Planet* world = make_planet(make_star(), "Earth climate benchmark");
    world->temperature = 288;
    world->sidereal_rotational_period = oneday;
    world->ensure_atmosphere()->surface_pressure = oneatm;
    world->has_water = 0.71;
    world->surf_map = new Map(world);
    ASSERT_TRUE(world->surf_map->load_from_jpeg("maps/Earth_surf.jpg"));
    ASSERT_TRUE(world->surf_map->load_from_png("maps/Earth_bump.png", true));
    const double sahara = world->est_local_temp(25 * fiftyseventh, 0);
    const double arctic = world->est_local_temp(85 * fiftyseventh, 0);
    const double antarctic = world->est_local_temp(-80 * fiftyseventh, 0);
    const double himalaya = world->est_local_temp(28 * fiftyseventh, 87 * fiftyseventh);
    EXPECT_GT(sahara, 290);
    EXPECT_LT(arctic, 270);
    EXPECT_LT(antarctic, 260);
    EXPECT_LT(himalaya, sahara - 15);
    const LocalClimate climate = world->local_climate();
    const double lat = 25 * fiftyseventh;
    EXPECT_NEAR(sahara, climate.temperature(-cos(lat), 0, sin(lat),
        world->surf_map->elevation_at_bilinear(lat, 0)), 1e-9);
    EXPECT_NEAR(world->est_local_temp(lat, -_pi), world->est_local_temp(lat, _pi), 1e-8);
}

TEST(LocalClimateTest, LockedDaysAreWarmAndFrostBoundariesAreGradual)
{
    LocalClimate climate;
    climate.stellar_locked = true;
    EXPECT_GT(climate.temperature(-1, 0, 0, 0), climate.temperature(1, 0, 0, 0));
    climate.redistribution = 0;
    EXPECT_TRUE(std::isfinite(climate.temperature(1, 0, 0, 0)));
    EXPECT_GE(climate.temperature(1, 0, 0, 0), 2.7);
    EXPECT_DOUBLE_EQ(LocalClimate::frost_fraction(270.15), 1);
    EXPECT_NEAR(LocalClimate::frost_fraction(273.15), 0.5, 1e-12);
    EXPECT_DOUBLE_EQ(LocalClimate::frost_fraction(276.15), 0);
    EXPECT_NEAR(LocalClimate::frost_fraction(273.15 - 1e-6),
        LocalClimate::frost_fraction(273.15 + 1e-6), 1e-6);
    climate.stellar_locked = false;
    EXPECT_LT(climate.temperature(-1, 0, 0, 2000), climate.temperature(-1, 0, 0, 0) - 12);
    // Longitude-dependent climate variation bends the frost line on a sphere.
    const double latitude = 0.75;
    EXPECT_GT(std::abs(climate.temperature(cos(latitude), 0, sin(latitude), 0)
        - climate.temperature(0, cos(latitude), sin(latitude), 0)), 0.1);
}

TEST_F(PlanetClassificationEvidenceTest, GeneratedOceanUsesTheSameClimateAsTheReadout)
{
    Planet* world = make_planet(make_star(), "Ocean climate", 0.8 * AU);
    world->type = waterworld;
    world->sidereal_rotational_period = oneday;
    world->ensure_atmosphere()->ensure_composition()->N2_portion = 1;
    world->fictitious_map_height = 64;
    world->rnd_seed = 173;
    world->ring_status_known = true;
    world->surf_map = new Map(world);
    const bool saved_randomize = randomize_txgen;
    randomize_txgen = false;
    world->surf_map->generate_rocky_map(world);
    randomize_txgen = saved_randomize;
    ASSERT_TRUE(world->surf_map->is_complete());
    const RGB3 equator = world->surf_map->color_at(0, 0);
    const RGB3 north = world->surf_map->color_at(80 * fiftyseventh, 0);
    const RGB3 south = world->surf_map->color_at(-80 * fiftyseventh, 0);
    EXPECT_GT(world->est_local_temp(0, 0), water_freezing);
    EXPECT_LT(world->est_local_temp(80 * fiftyseventh, 0), water_freezing);
    EXPECT_LT(world->est_local_temp(-80 * fiftyseventh, 0), water_freezing);
    EXPECT_GT(equator.b, equator.r + 30);
    EXPECT_GT(north.r, equator.r + 50);
    EXPECT_GT(south.r, equator.r + 50);
    EXPECT_EQ(world->surf_map->material_at(0, 0), SurfaceMaterial::water);
    EXPECT_EQ(world->surf_map->material_at(80 * fiftyseventh, 0), SurfaceMaterial::ice);
    EXPECT_EQ(world->surf_map->material_at(-80 * fiftyseventh, 0), SurfaceMaterial::ice);
}

TEST_F(PlanetClassificationEvidenceTest, ExplicitRadiusEditsOverrideAnEstimatedEnvelope)
{
    Planet* body = make_planet(make_star());
    body->set_explicit_mass(6 * earth_mass);
    body->estimate_radius();
    body->classify(false, true, true);
    ASSERT_EQ(body->type, ice_giant);
    ASSERT_EQ(body->radius_evidence, PlanetMeasurement::estimated);
    body->set_explicit_radius(0.1 * earth_radius);
    body->classify(false, true, true);
    EXPECT_EQ(body->type, rocky);
    EXPECT_EQ(body->radius_evidence, PlanetMeasurement::observed);
    EXPECT_TRUE(body->classification_evidence["density_observed"].get<bool>());
    EXPECT_GT(body->classification_evidence["density_g_cm3"].get<double>(), 1000);
    EXPECT_DOUBLE_EQ(body->volumetric_mean_radius, 0.1 * earth_radius);
    body->classify();
    EXPECT_EQ(body->type, rocky);
}

TEST_F(PlanetClassificationEvidenceTest, SuppliedRadiiConstrainAdoptedMassesWithoutChangingTheirProvenance)
{
    Star* host = make_star("Synthetic host");
    Planet* body = make_planet(host, "Synthetic planet");
    body->mass = 8 * earth_mass;
    body->temperature = 280;
    for (PlanetMeasurement evidence : {PlanetMeasurement::estimated, PlanetMeasurement::unknown})
    {
        body->mass_evidence = evidence;
        for (double metal : {-.5, .5})
        {
            host->metallicity = metal;
            host->metallicity_ratio = MetallicityRatio::FeH;
            for (double radius : {3.0, 1.79, .00001})
            {
                SCOPED_TRACE(radius);
                body->set_explicit_radius(radius * earth_radius);
                body->classify(false, false, true);
                EXPECT_EQ(body->type, radius == 3.0 ? ice_giant : rocky);
                EXPECT_EQ(body->mass_evidence, evidence);
                EXPECT_FALSE(body->classification_evidence["density_observed"].get<bool>());
                EXPECT_TRUE(body->classification_evidence["density_estimated"].get<bool>());
                EXPECT_FALSE(body->classification_evidence["metallicity_applied"].get<bool>());
                EXPECT_DOUBLE_EQ(body->volumetric_mean_radius, radius * earth_radius);
            }
        }
    }
}

TEST_F(PlanetClassificationEvidenceTest, SuppliedRadiusUsesTheAdoptedRvMassAndRetainsTheMinimum)
{
    Planet* body = make_planet(make_star(), "Inclination-derived mass");
    body->mass = 8 * earth_mass;
    body->msini = 6 * earth_mass;
    body->mass_evidence = PlanetMeasurement::estimated;
    body->temperature = 280;
    for (double radius : {1.79, .00001})
    {
        body->set_explicit_radius(radius * earth_radius);
        body->classify(false, true, true);
        EXPECT_EQ(body->type, rocky);
        EXPECT_EQ(body->mass_evidence, PlanetMeasurement::estimated);
        EXPECT_FALSE(body->classification_evidence["density_observed"].get<bool>());
        EXPECT_FALSE(body->classification_evidence["density_is_lower_bound"].get<bool>());
        EXPECT_EQ(body->classification_evidence["density_constraint_basis"], "adopted_mass_and_observed_radius");
        EXPECT_DOUBLE_EQ(body->classification_evidence["density_constraint_g_cm3"].get<double>(),
            body->classification_evidence["density_g_cm3"].get<double>());
        EXPECT_NEAR(body->classification_evidence["minimum_density_g_cm3"].get<double>(),
            .75 * body->classification_evidence["density_g_cm3"].get<double>(),
            body->classification_evidence["density_g_cm3"].get<double>() * 1e-12);
        Planet restored;
        ASSERT_TRUE(restored.from_json(body->to_json()));
        EXPECT_EQ(restored.classification_evidence, body->classification_evidence);
    }
    // A weak RV lower bound does not replace the adopted mass used by the physical model.
    body->msini = earth_mass;
    body->set_explicit_radius(2 * earth_radius);
    body->classify(false, true, true);
    EXPECT_EQ(body->type, rocky);
    EXPECT_LT(body->classification_evidence["minimum_density_g_cm3"].get<double>(), 1);
    EXPECT_GT(body->classification_evidence["density_constraint_g_cm3"].get<double>(), 5);
}

TEST_F(PlanetClassificationEvidenceTest, ExplicitMassEditsClearTheOldMinimumAndErrors)
{
    Planet* body = make_planet(make_star());
    body->mass_evidence = PlanetMeasurement::minimum;
    body->msini = body->mass;
    body->mass_error_lower = body->mass_error_upper = 0.1 * body->mass;
    body->radius_error_lower = body->radius_error_upper = 0.1 * body->volumetric_mean_radius;
    body->set_explicit_mass(6 * earth_mass);
    body->set_explicit_radius(1.5 * earth_radius);
    body->classify(false, true, true);
    EXPECT_EQ(body->type, rocky);
    EXPECT_EQ(body->mass_evidence, PlanetMeasurement::observed);
    EXPECT_DOUBLE_EQ(body->msini, 0);
    EXPECT_TRUE(std::isnan(body->mass_error_lower));
    EXPECT_TRUE(std::isnan(body->radius_error_upper));
    EXPECT_FALSE(body->classification_evidence["density_is_lower_bound"].get<bool>());
}

TEST_F(PlanetClassificationEvidenceTest, DISABLED_StoredColdTemperaturesAlsoCondenseAtmospheres)
{
    Planet* world = make_planet(make_star());
    world->temperature = 35;
    Atmosphere* air = world->ensure_atmosphere();
    air->surface_pressure = oneatm;
    AtmosphereComposition* gases = air->ensure_composition();
    gases->N2_portion = 0.99;
    gases->CO2_portion = 0.01;
    EXPECT_LE(world->estimate_surface_temperature(), 35);
    EXPECT_LT(air->surface_pressure, 1);
    EXPECT_DOUBLE_EQ(gases->CO2_portion, 0);
    const double temperature = world->temperature;
    const double pressure = air->surface_pressure;
    EXPECT_NEAR(world->estimate_surface_temperature(), temperature, 1e-7);
    EXPECT_NEAR(air->surface_pressure, pressure, 1e-7);
}

TEST_F(PlanetClassificationEvidenceTest, WarmObservedTemperatureSurvivesPhaseChecks)
{
    Planet* world = make_planet(make_star());
    world->temperature = 288;
    AtmosphereComposition* gases = world->ensure_atmosphere()->ensure_composition();
    gases->N2_portion = 0.78;
    gases->O2_portion = 0.21;
    gases->Ar_portion = 0.01;
    EXPECT_DOUBLE_EQ(world->estimate_surface_temperature(), 288);
    EXPECT_DOUBLE_EQ(world->get_surface_pressure(), oneatm);
}

TEST_F(PlanetClassificationEvidenceTest, DISABLED_IncompleteAbundancesCannotPreserveAnAnonymousColdAtmosphere)
{
    Planet* world = make_planet(make_star());
    world->temperature = 2;
    AtmosphereComposition* gases = world->ensure_atmosphere()->ensure_composition();
    gases->N2_portion = 0.9;
    gases->CO2_portion = 0.05;
    EXPECT_TRUE(std::isfinite(world->estimate_surface_temperature()));
    EXPECT_DOUBLE_EQ(world->get_surface_pressure(), 0);
    EXPECT_DOUBLE_EQ(gases->N2_portion, 0);
    EXPECT_DOUBLE_EQ(gases->CO2_portion, 0);
}

TEST_F(OceanPersistenceTest, SurfaceAirGradientPreservesZeroEstimatesAndMissingValues)
{
    Planet* world = make_planet(make_star());
    EXPECT_FALSE(world->to_json().contains("surface_air_gradient_k_m"));
    for (const json value : {json(0), json("0.7?"), json(-.02)})
    {
        json record = world->to_json();
        record["surface_air_gradient_k_m"] = value;
        Planet restored;
        ASSERT_TRUE(restored.from_json(record));
        const double expected = value.is_string() ? .7 : value.get<double>();
        EXPECT_DOUBLE_EQ(restored.surface_air_gradient_k_m, expected);
        EXPECT_DOUBLE_EQ(restored.to_json()["surface_air_gradient_k_m"], expected);
    }
}

TEST_F(OceanPersistenceTest, DenseSteamAffectsRefractionAndExtinctionThroughThePlanet)
{
    Planet* world = make_planet(make_star());
    world->temperature = 973.15;
    world->temperature_supplied = true;
    world->ensure_atmosphere()->surface_pressure = 2e8;
    world->atm->ensure_composition()->H2O_portion = 1;
    const auto haze = world->pressure_scattering(true);
    const double molecular_density = 498.59 / .018015268 * 6.02214076e23;
    EXPECT_NEAR(haze.extinction[1], molecular_density * 4.6e-31 * .85, 1e-7);

    world->surface_air_gradient_k_m = .01;
    const double shallow_gradient = world->atmospheric_horizon_lift();
    world->surface_air_gradient_k_m = .7;
    const double steep_gradient = world->atmospheric_horizon_lift();
    EXPECT_TRUE(std::isfinite(shallow_gradient));
    EXPECT_LT(steep_gradient, shallow_gradient);
}

TEST_F(OceanPersistenceTest, PhysicalAtmosphereSetsTheHorizonAndLiveGradientEditsTakeEffect)
{
    struct RestoreEye
    {
        double previous = viewer_eye_height;
        ~RestoreEye() { viewer_eye_height = previous; }
    } restore;
    viewer_eye_height = 1.75;
    Planet* world = make_planet(make_star());
    world->volumetric_mean_radius = 6051800;
    world->mass = 8.87 * 6051800 * 6051800 / G;
    world->temperature = 737;
    world->temperature_supplied = true;
    world->ensure_atmosphere()->surface_pressure = 9.2e6;
    world->atm->ensure_composition()->CO2_portion = 1;
    const double lift = world->atmospheric_horizon_lift();
    const auto model = SurfaceRefraction::from_lift(world->get_equatorial_radius(), viewer_eye_height, lift);
    EXPECT_LT(lift, 0);
    EXPECT_NEAR(model.range, 511, 15);
    world->surface_air_gradient_k_m = 0;
    EXPECT_GT(world->atmospheric_horizon_lift(), lift);
    world->surface_air_gradient_k_m = .7;
    EXPECT_NEAR(world->atmospheric_horizon_lift(), lift, 1e-6);
}

TEST_F(LavaMapTest, MoltenSurfaceOffersNoLiquidShoreOrLivingForest)
{
    world->has_water = 1;
    world->ensure_atmosphere()->surface_pressure = oneatm;
    generate();
    ASSERT_TRUE(world->surf_map->is_complete());
    SurfaceBiomes biomes(173);
    SurfaceSampler surface(world, world->surf_map, biomes, earth_radius, 1);
    for (int lat = -85; lat <= 85; lat += 10)
    {
        for (int lon = -180; lon <= 180; lon += 10)
        {
            auto sample = surface.sample(lat * fiftyseventh, lon * fiftyseventh);
            ASSERT_FALSE(sample.water || sample.vegetation) << lat << ", " << lon;
            ASSERT_FALSE(surface.tree_site_at(lat * fiftyseventh, lon * fiftyseventh));
        }
    }
    EXPECT_FALSE(find_nearest_shore(surface, 0, 0, 0).found);
}

TEST_F(PlanetClassificationEvidenceTest, FastJovianInLongOrbitHasZonalClouds)
{
    auto* planet = make_planet(make_star(), "Outer Jovian", 1.96 * AU);
    planet->mass = jupiter_mass;
    planet->volumetric_mean_radius = jupiter_radius;
    planet->sidereal_rotational_period = 36000;
    planet->orbit->period = 1000 * oneday;
    planet->classify(false, true, true);
    ASSERT_EQ(planet->type, gas_giant);
    planet->rnd_seed = 7421;
    planet->fictitious_map_height = 96;
    planet->ring_status_known = true;
    planet->ignore_map_files = true;
    load_textures(planet);
    Map* day = planet->get_day_map();
    ASSERT_NE(day, nullptr);
    ASSERT_TRUE(day->is_complete());
    // Belts encircle the planet. Separated latitudes should differ more than
    // opposite ends of the same parallel over most of the visible surface.
    double across = 0, along = 0;
    for (int lat = -60; lat < 60; lat += 3)
    {
        for (int lon = -180; lon < 180; lon += 10)
        {
            const auto green = [&](int latitude, int longitude)
            {
                return int(day->color_at(latitude * fiftyseventh, longitude * fiftyseventh).g);
            };
            const int start = green(lat, lon);
            across += std::abs(start - green(lat + 14, lon));
            along += std::abs(start - green(lat, lon + 180));
        }
    }
    EXPECT_GT(across, 0);
    EXPECT_GT(across, along);
    EXPECT_DOUBLE_EQ(planet->sidereal_rotational_period, 36000);
}

TEST(TidalDissipationTest, HomologousSystemsAtTheSameDensityHaveCubicSurfaceFluxScaling)
{
    // At fixed density and orbital period the tide has constant fractional strain.
    // Increasing all lengths by L multiplies gravitational binding energy by L^5
    // and the radiating surface area by L^2, giving a flux ratio L^3.
    constexpr double parent = 1.9e27, radius = 1.8e6, axis = 4.2e8;
    const double motion = std::sqrt(6.67430e-11 * parent / std::pow(axis, 3));
    for (double eccentricity : {1e-7, .02, .6})
    {
        for (double spin : {-2 * motion, motion, 3 * motion})
        {
            const double reference = tidal_surface_heat_flux(parent, radius, axis, eccentricity, motion, spin, .01);
            ASSERT_GT(reference, 0);
            for (double scale : {.2, .5, 2.0, 10.0})
            {
                const double volume = scale * scale * scale;
                const double scaled = tidal_surface_heat_flux(parent * volume, radius * scale, axis * scale,
                    eccentricity, motion, spin, .01);
                EXPECT_NEAR(scaled / reference / volume, 1, 1e-12);
            }
        }
    }
}

TEST_F(PlanetClassificationEvidenceTest, EveryPlanetFamilyHasADaylightMapAcrossCloudModesAndTheDateLine)
{
    struct RestoreSky
    {
        bool clouds = show_clouds;
        ~RestoreSky() { show_clouds = clouds; }
    } restore;
    auto* sun = make_star();
    struct Scenario
    {
        cel_obj_type type;
        double kelvin;
        bool giant;
    };
    const Scenario scenarios[] =
    {
        {rocky, 290, false}, {icy, 100, false}, {waterworld, 285, false}, {hycean, 315, false},
        {lavaworld, 1800, false}, {clearskies, 1400, true}, {gas_giant, 130, true},
        {hot_jupiter, 1600, true}, {ice_giant, 80, true}
    };
    for (const auto& scenario : scenarios)
    {
        const std::string name = "Map family " + std::to_string(scenario.type);
        SCOPED_TRACE(name);
        auto* planet = make_planet(sun, name.c_str());
        planet->type = scenario.type;
        planet->temperature = scenario.kelvin;
        planet->mass = scenario.giant ? jupiter_mass : earth_mass;
        planet->volumetric_mean_radius = scenario.giant ? jupiter_radius : earth_radius;
        planet->sidereal_rotational_period = scenario.type == hot_jupiter ? planet->orbit->period : 36000;
        planet->has_water = scenario.type == waterworld || scenario.type == hycean ? 1 : 0;
        planet->rnd_seed = 123;
        planet->fictitious_map_height = 32;
        planet->ring_status_known = true;
        planet->ignore_map_files = true;
        load_textures(planet);
        for (bool clouds : {false, true})
        for (bool transparent : {false, true})
        {
            show_clouds = clouds;
            planet->transparent_clouds = transparent;
            Map* day = planet->get_day_map();
            ASSERT_TRUE(day && day->is_complete());
            ASSERT_GT(day->get_width(), 1u);
            for (double lat : {-half_pi, -1.2, -.1, .8, half_pi})
            for (double lon : {-3.14, -.55, 1.5, 3.14})
            {
                const RGB3 a = day->color_at_bilinear(lat, lon);
                const RGB3 b = day->color_at_bilinear(lat, lon + 2 * _pi);
                EXPECT_NEAR(int(a.r), int(b.r), 1);
                EXPECT_NEAR(int(a.g), int(b.g), 1);
                EXPECT_NEAR(int(a.b), int(b.b), 1);
            }
        }
        if (scenario.type == lavaworld) ASSERT_TRUE(planet->night_map && planet->night_map->is_complete());
    }
}

TEST(PlanetShapeTest, RotationAndGravityDetermineFlattening)
{
    Planet planet;
    planet.type = gas_giant;
    planet.mass = jupiter_mass;
    planet.volumetric_mean_radius = jupiter_radius;
    planet.sidereal_rotational_period = 10 * 3600;
    const double fast = planet.rotational_oblateness();
    EXPECT_GT(fast, .045);
    EXPECT_LT(fast, .085);
    planet.sidereal_rotational_period *= 2;
    EXPECT_NEAR(planet.rotational_oblateness(), fast / 4, 1e-12);
    planet.sidereal_rotational_period = 0;
    EXPECT_EQ(planet.rotational_oblateness(), 0);
}

TEST(PlanetShapeTest, SecularFlatteningMatchesEarthAndIgnoresSpinDirection)
{
    Planet planet;
    planet.type = rocky;
    planet.mass = 5.9722e27;
    planet.volumetric_mean_radius = 6371000;
    planet.sidereal_rotational_period = 86164.1;
    // NASA Earth Fact Sheet equatorial and polar radii, in kilometres.
    const double observed_flattening = (6378.1 - 6356.8) / 6378.1;
    EXPECT_NEAR(planet.rotational_oblateness(), observed_flattening, .00003);
    const double prograde = planet.rotational_oblateness();
    planet.sidereal_rotational_period *= -1;
    EXPECT_DOUBLE_EQ(planet.rotational_oblateness(), prograde);
    planet.J2 = .00108263;
    EXPECT_NEAR(planet.rotational_oblateness(), observed_flattening, .00003);
    planet.J2 = INFINITY;
    EXPECT_DOUBLE_EQ(planet.rotational_oblateness(), prograde);
}

TEST(PlanetOrbitTest, InclinationSamplerUsesTheOrbiterAndHost)
{
    Planet planet;
    Star host;
    host.temperature = 5700;
    planet.orbit = new Orbit();
    planet.orbit->center = &host;
    planet.type = gas_giant;
    EXPECT_LT(sample_orbit_inclination(planet, .9, .25) * fiftyseven, 5);
    planet.type = hot_jupiter;
    EXPECT_LT(sample_orbit_inclination(planet, .9, .25) * fiftyseven, 5);
    host.temperature = 6900;
    EXPECT_GT(sample_orbit_inclination(planet, .9, .25), half_pi);

    Satellite artificial;
    EXPECT_LT(sample_orbit_inclination(artificial, .9, .25), half_pi);
    EXPECT_GT(sample_orbit_inclination(artificial, .9, .05), half_pi);

    Moon moon;
    planet.mass = jupiter_mass;
    planet.volumetric_mean_radius = jupiter_radius;
    moon.mass = earth_mass / 100;
    moon.volumetric_mean_radius = earth_radius / 4;
    moon.orbit = new Orbit();
    moon.orbit->center = &planet;
    moon.orbit->semimajor_axis = planet.Roche_limit(&moon);
    EXPECT_NEAR(sample_orbit_inclination(moon, .9, .25), 0, 1e-12);
    moon.orbit->semimajor_axis *= 20;
    const double prograde = sample_orbit_inclination(moon, .9, .25);
    EXPECT_GT(prograde, 0);
    EXPECT_LT(prograde * fiftyseven, 18);
    EXPECT_NEAR(sample_orbit_inclination(moon, .9, .01), _pi - prograde, 1e-12);
}

TEST_F(PlanetClassificationEvidenceTest, StellarHistoryTracksEarlyHeatAndChangingHabitableZone)
{
    auto* host = make_star();
    auto* world = make_planet(host);
    AtmosphericInventory scenario;
    const auto estimate = CosmicShore::estimate_atmosphere(*host, *world, scenario);
    ASSERT_TRUE(estimate.valid);
    const auto& solar = estimate.diagnostics.at("irradiation_history");
    const double now = estimate.diagnostics.at("flux_earth");
    EXPECT_NEAR(solar.at("sequence_flux_earth").get<double>() / now, .7, .12);
    EXPECT_GT(solar.at("initial_flux_earth").get<double>(), now);
    EXPECT_GT(solar.at("hot_gyr").get<double>(), 0);
    EXPECT_GT(solar.at("hz_gyr").get<double>(), 4);
    EXPECT_NEAR(solar.at("hot_gyr").get<double>() + solar.at("hz_gyr").get<double>()
        + solar.at("cold_gyr").get<double>(), 4.5, 1e-10);
    world->user_added = true;
    world->apply_cosmic_shoreline();
    ASSERT_NE(world->atm, nullptr);
    EXPECT_TRUE(world->atm->pressure_model.contains("irradiation_history"));

    host->mass = .3 * solar_mass;
    strcpy(host->spectral_type, "M3V");
    host->temperature = 3400;
    host->absolute_magnitude = 11;
    world->orbit->semimajor_axis = AU * std::sqrt(host->bolometric_luminosity(3400) / .65);
    host->metallicity_ratio = MetallicityRatio::MH;
    host->metallicity = -.5;
    const auto poor = CosmicShore::estimate_atmosphere(*host, *world, scenario);
    host->metallicity = .5;
    const auto rich = CosmicShore::estimate_atmosphere(*host, *world, scenario);
    const auto& dwarf = rich.diagnostics.at("irradiation_history");
    EXPECT_GT(dwarf.at("hot_gyr").get<double>(), .1);
    EXPECT_GT(dwarf.at("hz_gyr").get<double>(), 3);
    EXPECT_TRUE(dwarf.at("metallicity_extrapolated").get<bool>());
    EXPECT_GT(rich.diagnostics.at("xuv_dose_solar"), poor.diagnostics.at("xuv_dose_solar"));
    EXPECT_LT(rich.diagnostics.at("water_release_and_retention"), poor.diagnostics.at("water_release_and_retention"));
}

TEST_F(PlanetClassificationEvidenceTest, GiantBrightnessAppliesOnlyLateInTheVolatileHistory)
{
    auto* host = make_star();
    strcpy(host->spectral_type, "K0III");
    host->temperature = 4750;
    host->absolute_magnitude = .5;
    host->volumetric_mean_radius = 10 * solar_radius;
    auto* world = make_planet(host, "Outer planet", 8 * AU);
    AtmosphericInventory scenario;
    scenario.age_gyr = 11;
    const auto result = CosmicShore::estimate_atmosphere(*host, *world, scenario);
    ASSERT_TRUE(result.valid);
    const auto& history = result.diagnostics.at("irradiation_history");
    EXPECT_TRUE(history.at("evolved").get<bool>());
    EXPECT_LT(history.at("turnoff_gyr").get<double>(), scenario.age_gyr);
    EXPECT_LT(history.at("sequence_flux_earth").get<double>(), .1);
    EXPECT_GT(history.at("cold_gyr").get<double>(), 5);
}

TEST_F(PlanetClassificationEvidenceTest, JointWorldWeightsRespectMeasurementsAndSurviveCompactSave)
{
    auto* host = make_star();
    auto* world = make_planet(host);
    world->user_added = true;
    world->mass_evidence = world->radius_evidence = PlanetMeasurement::observed;
    world->temperature_supplied = true;
    world->temperature = 288;
    world->setup_atm_ring_props(false);
    ASSERT_NE(world->atm, nullptr);
    const auto fit = world->classification_evidence.at("joint_inference");
    const auto summary = fit.at("summary");
    double total = 0, gas = 0;
    for (const auto& alternative : fit.at("alternatives"))
    {
        const double weight = alternative.at("conditional_probability");
        EXPECT_GE(weight, 0);
        total += weight;
        if (alternative.at("hydrogen_envelope_mass_fraction").get<double>() > 0) gas += weight;
    }
    EXPECT_NEAR(total, 1, 1e-12);
    EXPECT_NEAR(summary.at("gas_envelope").get<double>(), gas, 1e-12);
    EXPECT_GT(summary.at("liquid_water").get<double>(), 0);
    EXPECT_LE(summary.at("land_and_water"), summary.at("liquid_water"));
    EXPECT_LE(summary.at("pressure_one_atm"), summary.at("pressure_half_atm"));
    EXPECT_LE(summary.at("pressure_half_atm").get<double>() + gas, 1 + 1e-12);
    EXPECT_DOUBLE_EQ(world->mass, earth_mass);
    EXPECT_DOUBLE_EQ(world->volumetric_mean_radius, earth_radius);
    EXPECT_DOUBLE_EQ(world->temperature, 288);
    EXPECT_DOUBLE_EQ(world->get_surface_pressure(), fit.at("representative").at("pressure_pa").get<double>());
    EXPECT_FLOAT_EQ(world->has_water, fit.at("representative").at("water_level").get<float>());
    world->apply_cosmic_shoreline();
    EXPECT_EQ(world->atm->pressure_model.at("scenario_summary"), summary);
    Serialization::SaveContext context;
    Planet restored;
    ASSERT_TRUE(restored.from_json(Serialization::expand_record(
        Serialization::compact_record(world->to_json(), context), context.header)));
    restored.orbit->center = host;
    restored.cenobj = host;
    SaveModels::restore(restored);
    ASSERT_NE(restored.atm, nullptr);
    EXPECT_EQ(restored.atm->pressure_model.at("scenario_summary"), summary);

    world->temperature = 220;
    world->apply_cosmic_shoreline();
    EXPECT_DOUBLE_EQ(world->atm->pressure_model.at("scenario_summary").at("liquid_water").get<double>(), 0);
    world->atm->pressure_model["inventory"]["water_mass_fraction"] = 0;
    world->apply_cosmic_shoreline();
    EXPECT_EQ(world->atm->pressure_model.at("inventory_source"), "saved_scenario");
    EXPECT_FALSE(world->classification_evidence.contains("joint_inference"));
}

TEST_F(PlanetClassificationEvidenceTest, JointWorldWeightsExcludeCloudPressureFromSurfaceEvents)
{
    auto* host = make_star();
    auto* world = make_planet(host, "Measured giant", 5 * AU);
    world->user_added = true;
    world->mass = jupiter_mass;
    world->volumetric_mean_radius = jupiter_radius;
    world->mass_evidence = world->radius_evidence = PlanetMeasurement::observed;
    world->apply_cosmic_shoreline();
    ASSERT_NE(world->atm, nullptr);
    EXPECT_EQ(world->atm->pressure_model.at("status"), "conventional_1_bar_level");
    const auto& summary = world->atm->pressure_model.at("scenario_summary");
    EXPECT_GT(summary.at("gas_envelope").get<double>(), .99);
    EXPECT_LT(summary.at("pressure_half_atm").get<double>(), .01);
    EXPECT_LT(summary.at("exposed_solid").get<double>(), .01);
    EXPECT_LT(summary.at("liquid_water").get<double>(), .01);
}

TEST_F(PlanetClassificationEvidenceTest, InferredCloudReflectionRespectsVacuumAndSuppliedAlbedo)
{
    auto* world = make_planet(make_star());
    AtmosphericInventory clear, cloudy;
    clear.cloud_fraction = .2;
    cloudy.cloud_fraction = .8;
    const auto temperature = [&](double pressure, const AtmosphericInventory& inventory)
    {
        return CosmicShore::radiative_temperature(*world, pressure, nullptr, false, &inventory);
    };
    EXPECT_DOUBLE_EQ(temperature(0, clear), temperature(0, cloudy));
    EXPECT_GT(temperature(oneatm, clear), temperature(oneatm, cloudy));
    AtmosphericInventory restored;
    ASSERT_TRUE(restored.from_json(cloudy.to_json()));
    EXPECT_DOUBLE_EQ(restored.cloud_fraction, .8);
    world->bond_albedo = .3;
    EXPECT_DOUBLE_EQ(temperature(oneatm, clear), temperature(oneatm, cloudy));
}

TEST_F(PlanetClassificationEvidenceTest, RegionalWaterPhasesAgreeWithGeneratedTerrainAndRankedAlternatives)
{
    auto* host = make_star();
    auto* world = make_planet(host);
    world->user_added = true;
    world->mass_evidence = world->radius_evidence = PlanetMeasurement::observed;
    world->temperature_supplied = true;
    world->temperature = 270;
    world->ocean_salinity_g_kg = 0;
    world->fictitious_map_height = 64;
    world->ring_status_known = true;
    world->setup_atm_ring_props(false);
    ASSERT_NE(world->atm, nullptr);
    const auto fit = world->classification_evidence.at("joint_inference");
    const auto& summary = fit.at("summary");
    EXPECT_TRUE(summary.at("selected_open_water").get<bool>());
    EXPECT_TRUE(summary.at("selected_surface_ice").get<bool>());
    EXPECT_GT(summary.at("liquid_water").get<double>(), .5);
    EXPECT_GT(summary.at("surface_ice").get<double>(), .5);
    EXPECT_GT(summary.at("liquid_water").get<double>() + summary.at("surface_ice").get<double>(), 1);
    EXPECT_LE(summary.at("pressure_ten_bar"), summary.at("pressure_one_atm"));
    for (const auto& alternative : fit.at("alternatives"))
        EXPECT_LE(alternative.at("conditional_probability"), summary.at("category_weight"));

    world->surf_map = new Map(world);
    world->surf_map->generate_rocky_map(world);
    wait_for_texture_tasks();
    ASSERT_TRUE(world->surf_map->is_complete());
    EXPECT_DOUBLE_EQ(world->temperature, 270);
    int open = 0, ice = 0;
    for (unsigned y = 0; y < 64; ++y)
    {
        for (unsigned x = 0; x < 128; ++x)
        {
            const auto material = world->surf_map->surface_pixel(x, y).second;
            if (material == SurfaceMaterial::water) ++open;
            if (material == SurfaceMaterial::ice) ++ice;
        }
    }
    EXPECT_GT(open, 0);
    EXPECT_GT(ice, 0);
}

TEST_F(PlanetClassificationEvidenceTest, JointWaterInferenceRespondsToSalinityAndOrbitalExcursions)
{
    auto* host = make_star();
    auto* world = make_planet(host);
    world->user_added = true;
    world->mass_evidence = world->radius_evidence = PlanetMeasurement::observed;
    world->temperature_supplied = true;
    world->temperature = 255;
    world->ocean_salinity_g_kg = 0;
    const auto liquid = [&]()
    {
        world->apply_cosmic_shoreline();
        return world->atm->pressure_model.at("scenario_summary").at("liquid_water").get<double>();
    };
    const double fresh = liquid();
    world->ocean_salinity_g_kg = 230;
    EXPECT_GT(liquid(), fresh);
    world->ocean_salinity_g_kg = 0;
    EXPECT_DOUBLE_EQ(liquid(), fresh);
    world->orbit->eccentricity = .6;
    EXPECT_DOUBLE_EQ(liquid(), fresh);

    // A longer orbit allows more time to warm the mixed layer near periapsis.
    // Increase luminosity by 16 at four times the distance to keep flux fixed.
    const double flux = world->est_bolometric_flux();
    world->orbit->eccentricity = 0;
    host->absolute_magnitude -= 5 * std::log10(4.);
    world->orbit->semimajor_axis = 4 * AU;
    world->orbit->compute_period(world->mass);
    EXPECT_NEAR(world->est_bolometric_flux(), flux, 1e-6);
    EXPECT_NEAR(world->orbit->period / oneyear, 8, .01);
    EXPECT_DOUBLE_EQ(liquid(), fresh);
    world->orbit->eccentricity = .6;
    EXPECT_GT(liquid(), fresh);
}

TEST_F(PlanetClassificationEvidenceTest, ScenarioSwitchRestoresPhysicsAndDiscardsPreviousTerrain)
{
    auto* world = make_planet(make_star());
    world->user_added = true;
    world->mass_evidence = PlanetMeasurement::observed;
    world->radius_evidence = PlanetMeasurement::estimated;
    world->temperature_supplied = true;
    world->temperature = 288;
    world->apply_cosmic_shoreline();
    const auto initial = snapshot_joint_planet_inference(*world);
    const auto original = initial.at("selected_category").get<std::string>();
    ASSERT_GT(initial.at("alternatives").size(), 1u);
    EXPECT_FALSE(select_planet_scenario(*world, "invalid"));
    world->lock_type = true;
    EXPECT_FALSE(select_planet_scenario(*world, "hydrogen_envelope"));
    world->lock_type = false;
    bool switched_structure = false;
    for (const auto& option : initial.at("alternatives"))
    {
        const auto category = option.at("category").get<std::string>();
        if (category == original || option.at("conditional_probability") == 0) continue;
        world->looked_for_maps = true;
        world->ignore_map_files = false;
        ASSERT_TRUE(select_planet_scenario(*world, category)) << category;
        EXPECT_FALSE(world->looked_for_maps);
        EXPECT_TRUE(world->ignore_map_files);
        world->apply_cosmic_shoreline();
        const auto fit = snapshot_joint_planet_inference(*world);
        EXPECT_EQ(fit.at("selected_category"), category);
        EXPECT_EQ(fit.at("alternatives"), initial.at("alternatives"));
        EXPECT_EQ(world->atm->pressure_model.at("scenario_summary").at("category_weight"), option.at("conditional_probability"));
        EXPECT_EQ(static_cast<int>(world->type), option.at("class_code"));
        EXPECT_DOUBLE_EQ(world->mass, earth_mass);
        EXPECT_DOUBLE_EQ(world->temperature, 288);
        EXPECT_DOUBLE_EQ(world->volumetric_mean_radius, option.at("radius_m").get<double>());
        EXPECT_DOUBLE_EQ(world->atm->surface_pressure, option.at("pressure_pa").get<double>());
        if (world->type == ice_giant)
        {
            switched_structure = true;
            EXPECT_EQ(world->has_water, 0);
            EXPECT_GT(world->atm->comp->H2_portion, .8);
        }
        ASSERT_TRUE(select_planet_scenario(*world, original));
        EXPECT_EQ(snapshot_joint_planet_inference(*world).at("representative"), initial.at("representative"));
    }
    EXPECT_TRUE(switched_structure);
}

TEST_F(PlanetClassificationEvidenceTest, ScenarioScreenRetainsFullClimateAndWaterResults)
{
    auto* host = make_star();
    auto* world = make_planet(host);
    world->type = rocky;
    host->disk_inner_edge_sma = 4 * AU;
    for (bool impacts : {false, true})
    {
        host->has_disk = impacts;
        for (double distance : {.3, 1., 20.})
        {
            SCOPED_TRACE(distance);
            world->orbit->semimajor_axis = distance * AU;
            auto inventory = CosmicShore::default_inventory(*host, *world);
            inventory.cloud_fraction = impacts ? .8 : .5;
            const auto full = CosmicShore::estimate_atmosphere(*host, *world, inventory);
            const auto screen = CosmicShore::estimate_atmosphere(*host, *world, inventory,
                CosmicShore::Diagnostics::scenario_screen);
            ASSERT_TRUE(full.valid && screen.valid);
            EXPECT_EQ(full.pressure, screen.pressure);
            EXPECT_EQ(full.co2_moles, screen.co2_moles);
            EXPECT_EQ(full.water_moles, screen.water_moles);
            EXPECT_EQ(full.nitrogen_moles, screen.nitrogen_moles);
            EXPECT_EQ(full.diagnostics.at("climate_proxy_k"), screen.diagnostics.at("climate_proxy_k"));
            EXPECT_EQ(full.diagnostics.at("impacts").at("active"), impacts);
            EXPECT_TRUE(full.diagnostics.contains("irradiation_history"));
            EXPECT_FALSE(screen.diagnostics.contains("irradiation_history"));
            const auto surface = CosmicShore::estimate_surface_water(*world, full.diagnostics);
            const auto candidate = CosmicShore::estimate_surface_water(*world, screen.diagnostics);
            ASSERT_TRUE(surface.valid && candidate.valid);
            EXPECT_EQ(surface.level, candidate.level);
            EXPECT_EQ(surface.diagnostics, candidate.diagnostics);
        }
    }
}

TEST(PlanetFormation, CondensationConservesAtomsAcrossRedoxAndOxygenLimits)
{
    using namespace formation;
    Elements atoms;
    for (double O : {0., .1, 3.3, 4., 15., 100.})
    {
        atoms.O = O;
        for (auto state : {Chemistry::reference, Chemistry::oxidized, Chemistry::reduced,
            Chemistry::organic, Chemistry::CO_rich, Chemistry::CO2_rich})
        {
            const auto s = condense(atoms, state);
            EXPECT_NEAR(s.Fe + s.FeS + s.FeO + 2 * s.Fe2O3 + 3 * s.Fe3O4, atoms.Fe, 1e-12);
            EXPECT_NEAR(s.CO + s.CO2 + s.CH4 + s.organic_C, atoms.C, 1e-12);
            EXPECT_NEAR(s.H2O + s.CO + 2 * s.CO2 + s.silica_O + s.minor_O
                + s.FeO + 3 * s.Fe2O3 + 4 * s.Fe3O4, atoms.O, 1e-12);
            EXPECT_NEAR(s.NH3 + 2 * s.N2 + s.organic_N + s.NH4SH, atoms.N, 1e-12);
            EXPECT_NEAR(s.FeS + s.NH4SH + s.H2S, atoms.S, 1e-12);
            EXPECT_GE(s.H2O, 0);
            EXPECT_GE(s.N2, 0);
            EXPECT_GE(s.CH4, 0);
        }
    }
    const auto reduced = condense(atoms, Chemistry::reduced);
    const auto oxidized = condense(atoms, Chemistry::oxidized);
    EXPECT_GT(reduced.H2O, oxidized.H2O);
    EXPECT_GT(reduced.core_share, oxidized.core_share);
    EXPECT_GT(reduced.NH3, oxidized.NH3);
}

TEST(PlanetFormation, ThickMantleBalanceAndDistinctIceFronts)
{
    using namespace formation;
    // Ballering eq. 3, thick mantle. The yield and incident photon flux
    // set the gas density independently of grain surface area.
    const double ice = ice_survival(40, 40, 1e9, .001, 1e-13, 2000);
    EXPECT_NEAR(ice, 1 - 2.6e-3 * 2e11 / (21600 * 1e6), 1e-8);
    EXPECT_LT(ice_survival(40, 40, 1e7, .001, 1e-13, 2000), ice);
    EXPECT_GT(ice_survival(40, 40, 1e9, .001, 1e-13, 0), ice);
    EXPECT_EQ(ice_survival(40, 40, 1e9, 0, 1e-13, 0), 0);
    const auto distant = disk_cell(1, 25, 3, 10, 1.8e-4);
    EXPECT_GT(distant.NH3, .95);
    EXPECT_LT(distant.N2, .01);
    EXPECT_GT(distant.CO2, distant.CH4);
    EXPECT_GT(distant.H2S, distant.CO);
    const auto early = disk_cell(1, 3, .5, 1000, 1.8e-4);
    const auto late = disk_cell(1, 3, 4, 1000, 1.8e-4);
    EXPECT_GT(early.temperature, late.temperature);
    EXPECT_LT(early.H2O, late.H2O);
    EXPECT_LT(formation::bombardment(3, 0) - formation::bombardment(2, 0), formation::bombardment(1, 0));
    EXPECT_GT(formation::bombardment(.8, .5) - formation::bombardment(.5, .5),
        formation::bombardment(.8, 0) - formation::bombardment(.5, 0));
}

TEST_F(PlanetClassificationEvidenceTest, FormationHistoriesRespondToArchitectureAndSurviveReload)
{
    auto* host = make_star();
    auto* world = make_planet(host);
    world->user_added = true;
    world->mass_evidence = world->radius_evidence = PlanetMeasurement::observed;
    world->setup_atm_ring_props(false);
    const auto first = world->classification_evidence.at("joint_inference");
    const auto& paths = first.at("formation_histories");
    ASSERT_EQ(paths.size(), 6u);
    double total = 0, posterior = 0;
    for (const auto& path : paths)
    {
        total += path.at("prior").get<double>();
        posterior += path.at("conditional_weight").get<double>();
        EXPECT_GE(path.at("H2O").get<double>(), 0);
        EXPECT_NEAR(path.at("trapped_share").get<double>() + path.at("steam_retained_share").get<double>()
            + path.at("early_steam_loss_share").get<double>(), 1, 1e-12);
    }
    EXPECT_NEAR(total, 1, 1e-12);
    EXPECT_NEAR(posterior, 1, 1e-12);
    EXPECT_GT(paths[3].at("H2O"), paths[0].at("H2O"));
    EXPECT_GT(paths[3].at("NH3_share_of_delivered_N"), paths[0].at("NH3_share_of_delivered_N"));
    EXPECT_GT(paths[4].at("Al26_heating_index"), paths[3].at("Al26_heating_index"));
    EXPECT_GT(paths[5].at("impact_loss_share"), paths[3].at("impact_loss_share"));
    auto* giant = make_planet(host, "Barrier", 3 * AU);
    giant->mass = jupiter_mass;
    giant->mass_evidence = PlanetMeasurement::observed;
    host->pl_indices = {world->seqno, giant->seqno};
    world->apply_cosmic_shoreline();
    const auto& fit = world->classification_evidence.at("joint_inference");
    EXPECT_LT(fit.at("formation_histories")[2].at("prior"), paths[2].at("prior"));
    EXPECT_GT(fit.at("formation_histories")[5].at("prior"), paths[5].at("prior"));
    ASSERT_TRUE(world->atm->pressure_model.contains("formation_history"));
    const auto history = world->atm->pressure_model.at("formation_history");
    Serialization::SaveContext context;
    Planet restored;
    ASSERT_TRUE(restored.from_json(Serialization::expand_record(
        Serialization::compact_record(world->to_json(), context), context.header)));
    restored.orbit->center = host;
    restored.cenobj = host;
    SaveModels::restore(restored);
    ASSERT_NE(restored.atm, nullptr);
    ASSERT_TRUE(restored.atm->pressure_model.contains("formation_history"));
    EXPECT_EQ(restored.atm->pressure_model.at("formation_history"), history);
}

TEST_F(PlanetClassificationEvidenceTest, PublishedAtmosphereLimitsShiftOddsOnceAndSurviveCompactSave)
{
    auto* host = make_star();
    auto* world = make_planet(host, "LHS 1140 b");
    world->user_added = true;
    world->mass = 5.6 * earth_mass;
    world->volumetric_mean_radius = 1.73 * earth_radius;
    world->mass_evidence = world->radius_evidence = PlanetMeasurement::observed;
    world->setup_atm_ring_props(false);
    observations::attach(*world, "LHS 1140 b", 24.73723);
    ASSERT_TRUE(observations::data(*world).contains("studies"));
    EXPECT_DOUBLE_EQ(world->volumetric_mean_radius, 1.73 * earth_radius);
    ASSERT_TRUE(apply_joint_planet_inference(*host, *world));
    const auto fit = world->classification_evidence.at("joint_inference");
    const auto& screen = fit.at("observation_screen");
    const double before = screen.at("unadjusted_envelope_share");
    const double after = screen.at("adjusted_envelope_share");
    ASSERT_GT(before, 0);
    ASSERT_LT(before, 1);
    EXPECT_NEAR(after, before / (10 - 9 * before), 1e-12);
    EXPECT_LT(after, before);
    EXPECT_GE(fit.at("climate_branches").get<size_t>(), 42u);
    const auto source = observations::data(*world);
    Serialization::SaveContext context;
    Planet restored;
    ASSERT_TRUE(restored.from_json(Serialization::expand_record(
        Serialization::compact_record(world->to_json(), context), context.header)));
    EXPECT_EQ(observations::data(restored), source);
    EXPECT_FALSE(restored.classification_evidence.contains("joint_inference"));
    EXPECT_EQ(Serialization::output_record(world->to_json()).at("classification_evidence").at("published_observations"), source);
}

TEST_F(PlanetClassificationEvidenceTest, PlanetSpectralConstraintsRespectPressureSpeciesAndConflictingReductions)
{
    Planet planet;
    observations::attach(planet, "Gl 1132 b", 1.62893);
    const auto& source = observations::data(planet);
    ASSERT_TRUE(source.contains("studies"));
    EXPECT_EQ(observations::log_weight(source, false, 9, {{"CO2", 1}}), 0);
    EXPECT_LT(observations::log_weight(source, false, 10, {{"CO2", .01}}), 0);
    EXPECT_EQ(observations::log_weight(source, false, 1e5, {{"N2", 1}}), 0);
    EXPECT_NEAR(observations::log_weight(source, false, 1e7, {{"H2O", .5}, {"CO2", .5}}), -log(10.), 1e-12);
    Planet other;
    observations::attach(other, "LHS 3844 b", .4629);
    EXPECT_EQ(observations::log_weight(observations::data(other), false, 1e6, {}), 0);
    EXPECT_LT(observations::log_weight(observations::data(other), false, 1.1e6, {}), 0);
    EXPECT_EQ(observations::log_weight(observations::data(other), true, 1.1e6, {}), 0);
    Planet ambiguous;
    observations::attach(ambiguous, "K2-18 b", 2);
    EXPECT_TRUE(observations::data(ambiguous).is_null());
    observations::attach(ambiguous, "K2-18 b", 32.94);
    EXPECT_GT(observations::log_weight(observations::data(ambiguous), true, 0, {}),
        observations::log_weight(observations::data(ambiguous), false, 1e5, {{"N2", 1}}));
    EXPECT_FALSE(ambiguous.has_supplied_mean_temperature());
}

TEST_F(PlanetClassificationEvidenceTest, PlanetAtmosphericRetrievalAndHostExcludedReferenceMass)
{
    auto* host = make_star();
    auto* world = make_planet(host, "K2-18 b", .143 * AU);
    world->orbit->period = 32.939623 * oneday;
    world->user_added = true;
    world->mass = 0;
    world->mass_evidence = PlanetMeasurement::unknown;
    world->radius_evidence = PlanetMeasurement::observed;
    world->volumetric_mean_radius = 2.37 * earth_radius;
    observations::attach(*world, "K2-18 b", 32.939623);
    const auto& measurements = observations::data(*world);
    const auto gases = observations::envelope_gases(measurements);
    EXPECT_NEAR(gases.at("CH4").get<double>(), .0707945784, 1e-9);
    EXPECT_EQ(gases.at("CO2"), 0);
    EXPECT_NEAR(gases.at("H2").get<double>() + gases.at("He").get<double>() + gases.at("CH4").get<double>(), 1, 1e-12);
    const double mass = observations::peer_mass(*world);
    EXPECT_GT(mass, 2 * earth_mass);
    EXPECT_LT(mass, 50 * earth_mass);
    ASSERT_TRUE(apply_joint_planet_inference(*host, *world));
    const auto& result = world->classification_evidence.at("joint_inference");
    EXPECT_EQ(result.at("formation_reference_mass_g"), mass);
    EXPECT_FALSE(result.at("independent_mass_constraint").get<bool>());
    EXPECT_EQ(world->mass_evidence, PlanetMeasurement::unknown);
    world->mass = 8.92 * earth_mass;
    world->mass_evidence = PlanetMeasurement::observed;
    ASSERT_TRUE(apply_joint_planet_inference(*host, *world));
    EXPECT_EQ(world->classification_evidence.at("joint_inference").at("formation_reference_mass_g"), world->mass);
}

TEST_F(PlanetClassificationEvidenceTest, PlanetObservedPhaseContrastReproducesDiskIntegratedTemperatureRatio)
{
    auto* host = make_star();
    auto* world = make_planet(host, "GJ 1214 b", .014 * AU);
    world->type = ice_giant;
    world->mass = 8 * earth_mass;
    world->volumetric_mean_radius = 2.733 * earth_radius;
    world->orbit->period = world->sidereal_rotational_period = 1.5804 * oneday;
    world->tidal_k2_over_q = 0;
    observations::attach(*world, world->name, 1.5804);
    auto climate = world->local_climate();
    ASSERT_TRUE(climate.stellar_locked);
    climate.regional_k = 0;
    climate.sun_x = 1;
    climate.sun_y = climate.sun_z = 0;
    double day = 0, night = 0;
    for (int i = 0; i < 1000; ++i)
    {
        const double mu = (i + .5) / 1000, transverse = sqrt(1 - mu * mu);
        day += mu * pow(climate.temperature(mu, transverse, 0, 0, false), 4);
        night += mu * pow(climate.temperature(-mu, transverse, 0, 0, false), 4);
    }
    EXPECT_NEAR(pow(night / day, .25), 437. / 553., 1e-6);
    EXPECT_NE(world->temperature, 553);
    EXPECT_NE(world->temperature, 437);
    world->type = rocky;
    EXPECT_TRUE(std::isnan(observations::redistribution(*world, 0)));
}

TEST_F(PlanetClassificationEvidenceTest, PlanetObservationAliasesRequireSkyAndPeriodAgreement)
{
    Planet alias, incorrect;
    observations::attach(alias, "GJ 4130 b", 2.21857567, 300.1791667, 22.7108333);
    ASSERT_EQ(observations::data(alias).at("name"), "HD 189733 b");
    EXPECT_NEAR(alias.bond_albedo, .41, 1e-6);
    observations::attach(incorrect, "GJ 4130 b", 2.21857567, 30., 22.);
    EXPECT_TRUE(observations::data(incorrect).is_null());
}

TEST_F(PlanetClassificationEvidenceTest, PlanetObservationBinaryMembersDoNotBorrowEachOthersData)
{
    Planet first, second;
    observations::attach(first, "GJ 229 Ba", 12.1346, 92.64423, -21.86464);
    observations::attach(second, "GJ 229 Bb", 12.1346, 92.64423, -21.86464);
    EXPECT_EQ(observations::data(first).at("name"), "GJ 229 Ba");
    EXPECT_TRUE(observations::data(second).is_null());
}

TEST_F(PlanetClassificationEvidenceTest, PlanetTransitLimitIsOneSidedAndNeverBecomesARadiusMeasurement)
{
    auto* host = make_star();
    auto* world = make_planet(host, "HD 219134 d", .24 * AU);
    world->user_added = true;
    world->mass = earth_mass;
    world->mass_evidence = PlanetMeasurement::observed;
    world->radius_evidence = PlanetMeasurement::unknown;
    observations::attach(*world, world->name, NAN);
    const auto& published = observations::data(*world);
    ASSERT_TRUE(published.contains("radius_limit"));
    EXPECT_EQ(published.at("radius_limit").at("direction"), -1);
    EXPECT_EQ(world->radius_evidence, PlanetMeasurement::unknown);
    ASSERT_TRUE(apply_joint_planet_inference(*host, *world));
    const auto lower = world->classification_evidence.at("joint_inference");
    EXPECT_FALSE(lower.at("independent_radius_constraint").get<bool>());
    world->classification_evidence["published_observations"]["radius_limit"]["direction"] = 1;
    ASSERT_TRUE(apply_joint_planet_inference(*host, *world));
    const auto& upper = world->classification_evidence.at("joint_inference");
    EXPECT_GT(lower.at("summary").at("gas_envelope"), upper.at("summary").at("gas_envelope"));
    EXPECT_EQ(world->radius_evidence, PlanetMeasurement::estimated);
}

TEST_F(PlanetClassificationEvidenceTest, PlanetZeroGeometricAlbedoSurvivesPhaseEvaluation)
{
    Planet planet;
    planet.volumetric_mean_radius = jupiter_radius;
    planet.albedo = .4;
    observations::attach(planet, "TrES-3 b", 1.30618581);
    observations::photometry(planet);
    EXPECT_EQ(planet.albedo, 0);
    EXPECT_TRUE(std::isfinite(planet.absolute_magnitude));
    EXPECT_TRUE(std::isfinite(planet.phase_slope_parameter()));
    EXPECT_EQ(planet.albedo, 0);
}

TEST_F(PlanetClassificationEvidenceTest, ColdNitrogenAbsorptionRequiresAColumnAndUsableGravity)
{
    auto* world = make_planet(make_star(), "Cold transit candidate", 8 * AU);
    world->mass = 0;
    world->mass_evidence = PlanetMeasurement::unknown;
    world->radius_evidence = PlanetMeasurement::observed;
    world->bond_albedo = .3;
    world->tidal_k2_over_q = 0;
    AtmosphericInventory inventory;
    AtmosphereComposition gas(world);
    gas.N2_portion = 1;
    const auto temperature = [&](double pressure)
    {
        return CosmicShore::radiative_temperature(*world, pressure, &gas, false, &inventory);
    };
    const double bare = world->equilibrium_temperature();
    ASSERT_GT(bare, 0);
    ASSERT_LT(bare, 150);
    EXPECT_NEAR(temperature(0), bare, 1e-8);
    EXPECT_NEAR(temperature(150000), bare, 1e-8);
    world->ensure_atmosphere()->pressure_model["scenario_summary"]["scenario_mass_g"] = earth_mass;
    EXPECT_NEAR(temperature(0), bare, 1e-8);
    const double modeled = temperature(150000);
    EXPECT_GT(modeled, bare);
    EXPECT_EQ(world->mass, 0);
    world->mass = earth_mass;
    EXPECT_DOUBLE_EQ(temperature(150000), modeled);
    world->mass = 2 * earth_mass;
    EXPECT_LT(temperature(150000), modeled);
}

TEST_F(PlanetAtmosphereTest, HydrostaticColumnMatchesTerrestrialPressureAndRespondsToEdits)
{
    auto* world = make_planet(make_star());
    world->temperature = 288.15;
    EXPECT_DOUBLE_EQ(world->atmosphere_at_height(5000).pressure_pa, 0);
    EXPECT_EQ(world->atm, nullptr);
    auto* air = world->ensure_atmosphere();
    air->surface_pressure = 101325;
    // Standard atmosphere checkpoints in Pa, allowing for the estimated lapse rate.
    EXPECT_DOUBLE_EQ(world->atmosphere_at_height(0).pressure_pa, 101325);
    EXPECT_NEAR(world->atmosphere_at_height(-1000).pressure_pa, 113930, 150);
    EXPECT_NEAR(world->atmosphere_at_height(5000).pressure_pa, 54020, 250);
    EXPECT_NEAR(world->atmosphere_at_height(10000).pressure_pa, 26436, 300);
    EXPECT_NEAR(world->atmosphere_at_height(20000).pressure_pa, 5475, 150);
    EXPECT_NEAR(world->atmosphere_at_height(5000).temperature_k, 255.65, .5);
    const double reference = world->atmosphere_at_height(5000).pressure_pa;
    air->surface_pressure /= 2;
    EXPECT_NEAR(world->atmosphere_at_height(5000).pressure_pa, reference / 2, 40);
    air->surface_pressure *= 2;
    world->mass *= 2;
    EXPECT_LT(world->atmosphere_at_height(5000).pressure_pa, 28000);
    world->mass /= 2;
    auto* gas = air->ensure_composition();
    gas->H2_portion = 1;
    EXPECT_GT(world->atmosphere_at_height(10000).pressure_pa, 92000);
    gas->H2_portion = 0;
    gas->CO2_portion = 1;
    EXPECT_LT(world->atmosphere_at_height(10000).pressure_pa, 15000);
    EXPECT_DOUBLE_EQ(air->surface_pressure, 101325);
    EXPECT_DOUBLE_EQ(gas->CO2_portion, 1);
}

TEST_F(PlanetAtmosphereTest, LocalAirCanWarmInAnInversionWhilePressureDrops)
{
    auto* world = make_planet(make_star());
    world->temperature = 288;
    world->ensure_atmosphere()->surface_pressure = oneatm;
    world->surface_air_gradient_k_m = -.05;
    const auto air = world->atmosphere_at_height(5);
    EXPECT_NEAR(air.temperature_k, 288.25, .001);
    EXPECT_LT(air.pressure_pa, oneatm);
    EXPECT_GT(air.pressure_pa, oneatm - 70);
    EXPECT_LT(world->atmosphere_at_height(2000).temperature_k, 288);
}
