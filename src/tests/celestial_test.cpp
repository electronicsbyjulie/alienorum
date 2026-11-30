#include <filesystem>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <cstdlib>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include "../classes/celestial.h"
#include "../classes/giantclouds.h"
#include "../classes/planet.h"
#include "../classes/cat.h"
#include "../classes/surfacebiomes.h"
#include "../classes/surfacenavigation.h"
#include "../classes/watercoverage.h"
#include "../classes/cloudclimate.h"
#include "../classes/terrain_contours.h"
#include "../classes/shore.h"
#include "../classes/moon.h"
#include "../classes/sunspots.h"
#include "surface_phase_fixture.h"
#include "universe_fixture.h"
#include "../loaders.h"
#include <functional>

using namespace alienorum;
using json = nlohmann::json;

TEST(TerrainContoursTest, LiquidBasinsHaveShelvesAndDryCrustsRetainDiverseRelief)
{
    const auto wet = TerrainContours::from_physics(6371000, 5.972e24, 288, 101325, true, 51);
    const auto dry = TerrainContours::from_physics(6052000, 4.867e24, 735, 9.2e6, false, 51);
    const auto bare = TerrainContours::from_physics(1737000, 7.342e22, 250, 0, false, 51);
    const auto cold = TerrainContours::from_physics(2575000, 1.345e23, 94, 1.5e5, false, 51);
    const auto small = TerrainContours::from_physics(50000, 1e18, 180, 0, false, 51);
    EXPECT_DOUBLE_EQ(wet.strength, 1);
    EXPECT_GT(wet.height(.5, .7) - wet.height(.5, .3), .35);
    EXPECT_NEAR(wet.height(.5, wet.boundary), .46, 1e-10);
    EXPECT_LT(dry.strength, wet.strength);
    EXPECT_GT(dry.lowland_fraction, bare.lowland_fraction);
    EXPECT_GT(cold.icy_crust, .7);
    EXPECT_GT(cold.province_coupling, bare.province_coupling);
    EXPECT_DOUBLE_EQ(small.strength, 0);
    EXPECT_DOUBLE_EQ(small.height(.37, .8), .37);
    EXPECT_GT(wet.province(.5, .7), wet.province(.5, .3));
    for (int index = 0; index <= 1000; ++index)
    {
        const double field = index / 1000.0;
        EXPECT_GE(wet.height(0, field), 0);
        EXPECT_LE(wet.height(1, field), 1);
        if (index) EXPECT_GE(wet.height(.5, field), wet.height(.5, field - .001) - 1e-12);
    }
}

TEST(GiantCloudTextureTest, SeededCloudsRepeatWithoutDependingOnSamplingOrder)
{
    GiantClouds first(7421, {180, 145, 100}, 10, .3, GiantCloudStyle::banded, true);
    GiantClouds second(7421, {180, 145, 100}, 10, .3, GiantCloudStyle::banded, true);
    GiantClouds other(9987, {180, 145, 100}, 10, .3, GiantCloudStyle::banded, true);
    int different = 0;
    for (int row = 0; row < 32; ++row)
    {
        for (int column = 0; column < 64; ++column)
        {
            const double longitude = 2 * _pi * column / 64, latitude = half_pi - _pi * row / 32;
            const auto expected = first.sample(longitude, latitude, .003);
            second.sample(-longitude, -latitude, .003);
            EXPECT_EQ(second.sample(longitude, latitude, .003), expected);
            different += other.sample(longitude, latitude, .003) != expected;
        }
    }
    EXPECT_GT(different, 1000);
}

TEST(GiantCloudTextureTest, LongitudeWrapAndPolesRemainContinuousAcrossStorms)
{
    for (auto style : {GiantCloudStyle::banded, GiantCloudStyle::hazy, GiantCloudStyle::synchronous})
    {
        GiantClouds clouds(912, {120, 170, 210}, 11, .32, style, true, -.3, 0);
        for (int row = 0; row <= 64; ++row)
        {
            const double latitude = half_pi - _pi * row / 64;
            EXPECT_EQ(clouds.sample(0, latitude, .003), clouds.sample(2 * _pi, latitude, .003));
            EXPECT_EQ(clouds.sample(-.001, latitude, .003), clouds.sample(2 * _pi - .001, latitude, .003));
        }
        for (int longitude = -6; longitude <= 6; ++longitude)
        {
            EXPECT_EQ(clouds.sample(longitude, half_pi, .003), clouds.sample(0, half_pi, .003));
            EXPECT_EQ(clouds.sample(longitude, -half_pi, .003), clouds.sample(0, -half_pi, .003));
        }
    }
}

TEST(GiantCloudTextureTest, CloudModesRetainTheirPaletteAndDifferentAmountsOfStructure)
{
    GiantClouds banded(51, {80, 150, 210}, 10, .32, GiantCloudStyle::banded, true);
    GiantClouds hazy(51, {80, 150, 210}, 3, .08, GiantCloudStyle::hazy, false);
    GiantClouds clear(51, {80, 150, 210}, 10, 0, GiantCloudStyle::clear, false);
    double sum = 0, square = 0, haze_sum = 0, haze_square = 0, red = 0, blue = 0;
    double horizontal_detail = 0;
    constexpr int rows = 64, columns = 128;
    for (int row = 0; row < rows; ++row)
    {
        const double latitude = half_pi - _pi * (row + .5) / rows;
        for (int column = 0; column < columns; ++column)
        {
            const double longitude = 2 * _pi * column / columns;
            const auto color = banded.sample(longitude, latitude, .003);
            const auto haze = hazy.sample(longitude, latitude, .003);
            EXPECT_EQ(clear.sample(longitude, latitude, .003), (std::array<unsigned char, 3>{80, 150, 210}));
            sum += color[1]; square += color[1] * color[1];
            haze_sum += haze[1]; haze_square += haze[1] * haze[1];
            red += color[0]; blue += color[2];
            const auto adjacent = banded.sample(longitude + .01, latitude, .003);
            horizontal_detail += std::abs(int(adjacent[1]) - color[1]);
        }
    }
    const double count = rows * columns;
    const double variance = square / count - std::pow(sum / count, 2);
    const double haze_variance = haze_square / count - std::pow(haze_sum / count, 2);
    EXPECT_GT(variance, 10);
    EXPECT_LT(haze_variance, variance * .2);
    EXPECT_GT(blue, red * 1.5);
    EXPECT_GT(horizontal_detail / count, .15);
}

TEST(GiantCloudTextureTest, RestoredPaletteRetainsSeveralBandHues)
{
    const std::vector<std::array<double, 3>> palette =
    {{210, 180, 130}, {185, 174, 160}, {205, 159, 120}, {190, 170, 145}};
    GiantClouds clouds(42, {220, 190, 170}, 4, .3, GiantCloudStyle::banded,
        false, -.3, _pi, palette);
    double minimum_ratio = 10, maximum_ratio = 0;
    for (int row = 0; row < 64; ++row)
    {
        for (int column = 0; column < 128; ++column)
        {
            const auto color = clouds.sample(2 * _pi * column / 128,
                half_pi - _pi * (row + .5) / 64, .003);
            for (int channel = 0; channel < 3; ++channel)
            {
                double low = 255, high = 0;
                for (const auto& band : palette)
                {
                    low = std::min(low, band[channel]);
                    high = std::max(high, band[channel]);
                }
                EXPECT_GE(color[channel], low * .85 - 1);
                EXPECT_LE(color[channel], high * 1.15 + 1);
            }
            const double ratio = double(color[1]) / color[2];
            minimum_ratio = std::min(minimum_ratio, ratio);
            maximum_ratio = std::max(maximum_ratio, ratio);
        }
    }
    EXPECT_GT(maximum_ratio - minimum_ratio, .2);
}

TEST(GiantCloudTextureTest, LockedBandsAndStormsShareTheOriginalEquatorialJetTransform)
{
    const std::vector<std::array<double, 3>> palette = {{210, 180, 140}};
    GiantClouds locked(42, palette[0], 10, .3, GiantCloudStyle::synchronous,
        false, -.3, _pi, palette, 8);
    GiantClouds frame(42, palette[0], 10, .3, GiantCloudStyle::banded,
        false, -.3, _pi, palette);
    for (int row = 1; row < 32; ++row)
    {
        const double latitude = half_pi - _pi * row / 32;
        for (int column = 0; column < 64; ++column)
        {
            const double longitude = 2 * _pi * column / 64;
            const double sheared = longitude - 8 * std::pow(std::cos(latitude), 15);
            const double x = std::cos(latitude) * std::cos(sheared);
            const double y = std::cos(latitude) * std::sin(sheared);
            const double z = std::sin(latitude);
            EXPECT_EQ(locked.sample(longitude, latitude, .003),
                frame.sample(std::atan2(y, -z), std::asin(x), .003));
        }
    }
}

TEST(SurfacePhaseTest, SeasonalSeaIceColorsDoNotRetainEarlierWhiteOrBlueBands)
{
    class LayeredIceMap : public WaterPhaseTestMap
    {
    public:
        LayeredIceMap()
        {
            procedurally_generated = true;
            const std::array<std::array<unsigned char, 3>, 4> colors =
            {{{240, 248, 255}, {150, 205, 240}, {15, 75, 170}, {20, 70, 140}}};
            for (size_t index = 0; index < allocated; ++index)
            {
                const auto& color = colors[index % 4];
                red_data[index] = color[0]; green_data[index] = color[1]; blue_data[index] = color[2];
                surface_materials[index] = index % 4 == 3 ? SurfaceMaterial::water : SurfaceMaterial::ice;
            }
        }
    } map;
    double epoch = 100;
    for (double temperature : {250.0, 290.0, 268.0})
    {
        ASSERT_TRUE(publish_water_phase(map, uniform_phase_climate(temperature), epoch));
        const auto& tile = map.phase_state()->tiles.begin()->second;
        const auto reference = map.surface_pixel(tile.rect.x, tile.rect.y);
        for (unsigned long row = tile.rect.y; row < tile.rect.y + tile.rect.height; ++row)
            for (unsigned long column = tile.rect.x; column < tile.rect.x + tile.rect.width; ++column)
            {
                const auto pixel = map.surface_pixel(column, row);
                EXPECT_EQ(pixel.first.r, reference.first.r);
                EXPECT_EQ(pixel.first.g, reference.first.g);
                EXPECT_EQ(pixel.first.b, reference.first.b);
                EXPECT_EQ(pixel.second, reference.second);
            }
        if (temperature == 250) EXPECT_GT(reference.first.r, 200);
        if (temperature == 290) EXPECT_GT(reference.first.b, reference.first.r + 100);
        epoch += 30 * oneday;
    }
}

TEST(SurfaceClimateTest, VegetationDensityTapersAtThermalAndPersistentLightLimits)
{
    double previous = 0;
    for (double temperature : {278.0, 279.0, 280.0, 282.0, 285.0, 290.0})
    {
        const double density = VegetationHabitat({uniform_phase_climate(temperature)})
            .density(1, 0, 0, 0, 278, 310, 273.15, 373.15);
        EXPECT_GE(density, previous);
        EXPECT_GE(density, 0);
        EXPECT_LE(density, 1);
        previous = density;
    }
    EXPECT_DOUBLE_EQ(previous, 1);
    EXPECT_DOUBLE_EQ(VegetationHabitat({uniform_phase_climate(278)})
        .density(1, 0, 0, 0, 278, 310, 273.15, 373.15), 0);
    const double marginal = VegetationHabitat({uniform_phase_climate(280)})
        .density(1, 0, 0, 0, 278, 310, 273.15, 373.15);
    EXPECT_GT(marginal, 0);
    EXPECT_LT(marginal, 1);
    EXPECT_DOUBLE_EQ(vegetation_temperature_density(310, 278, 310, 273.15, 373.15), 0);
    EXPECT_DOUBLE_EQ(vegetation_temperature_density(270, 240, 310, 273.15, 373.15), 0);

    LocalClimate locked = uniform_phase_climate(290);
    locked.stellar_locked = true;
    locked.sun_x = 1; locked.sun_y = locked.sun_z = 0;
    EXPECT_DOUBLE_EQ(vegetation_light_density(locked, -.1, 0, 0), 0);
    EXPECT_DOUBLE_EQ(vegetation_light_density(locked, 0, 0, 0), 0);
    EXPECT_NEAR(vegetation_light_density(locked, .1, 0, 0), .5, 1e-12);
    EXPECT_DOUBLE_EQ(vegetation_light_density(locked, .2, 0, 0), 1);
    locked.stellar_locked = false;
    EXPECT_DOUBLE_EQ(vegetation_light_density(locked, -1, 0, 0), 1);
}

TEST(SurfaceClimateTest, HabitatRequiresCoincidentWarmthAndLiquidWater)
{
    VegetationHabitat frozen({uniform_phase_climate(200)});
    VegetationHabitat seasonal({uniform_phase_climate(180), uniform_phase_climate(380)});
    VegetationHabitat mild({uniform_phase_climate(285)});
    EXPECT_FALSE(frozen.suitable(1, 0, 0, 0, 223, 310, 273.15, 300));
    EXPECT_FALSE(seasonal.suitable(1, 0, 0, 0, 223, 310, 273.15, 300));
    EXPECT_TRUE(mild.suitable(1, 0, 0, 0, 278, 295, 273.15, 300));
    EXPECT_FALSE(mild.suitable(1, 0, 0, 0, 278, 295, 273.15, 280));
    std::vector<LocalClimate> seasons(12, uniform_phase_climate(200));
    seasons[0] = uniform_phase_climate(285);
    EXPECT_FALSE(VegetationHabitat(seasons).suitable(1, 0, 0, 0, 278, 295, 273.15, 300));
    seasons[1] = uniform_phase_climate(285);
    EXPECT_TRUE(VegetationHabitat(seasons).suitable(1, 0, 0, 0, 278, 295, 273.15, 300));
}

TEST(SurfaceClimateTest, ColdWaterAndVegetationShareTheReportedSurfaceState)
{
    auto climate = uniform_phase_climate(190);
    const auto ocean = local_surface_state(climate, 1, 0, 0, -100, true, 35, 3585);
    EXPECT_TRUE(ocean.frozen_surface);
    EXPECT_DOUBLE_EQ(ocean.liquid, 0);
    EXPECT_FALSE(ocean.vegetation_active);
    EXPECT_DOUBLE_EQ(ocean.temperature, 190);
    const auto land = local_surface_state(climate, 1, 0, 0, 500, false, 35, 3585);
    EXPECT_DOUBLE_EQ(land.ice, 1);
    EXPECT_FALSE(land.vegetation_active);
    climate.mean_k = 285;
    EXPECT_TRUE(local_surface_state(climate, 1, 0, 0, 500, false, 35, 3585).vegetation_active);
}

TEST(SurfacePhaseTest, VegetationFreezesAndRecoversWithoutLosingItsUnderlyingIdentity)
{
    WaterPhaseTestMap map;
    map.set_material_at(.3, .3, SurfaceMaterial::vegetation);
    ASSERT_TRUE(publish_water_phase(map, uniform_phase_climate(190), 100));
    EXPECT_EQ(map.material_at(.3, .3), SurfaceMaterial::frost);
    const auto cold = map.surface_state_at(.3, .3, uniform_phase_climate(285), 35, oneatm);
    EXPECT_NEAR(cold.temperature, 190, 1e-5);
    EXPECT_FALSE(cold.vegetation_active);
    const auto checkpoint = map.water_phase_to_json();
    WaterPhaseTestMap restored;
    restored.water_phase_from_json(checkpoint);
    EXPECT_EQ(restored.material_at(.3, .3), SurfaceMaterial::frost);
    EXPECT_NEAR(restored.surface_state_at(.3, .3, uniform_phase_climate(285), 35, oneatm).temperature, 190, 1e-5);
    ASSERT_TRUE(publish_water_phase(map, uniform_phase_climate(285), 100 + 30 * oneday));
    EXPECT_EQ(map.material_at(.3, .3), SurfaceMaterial::vegetation);
    EXPECT_TRUE(map.surface_state_at(.3, .3, uniform_phase_climate(190), 35, oneatm).vegetation_active);
    const auto revision = map.water_phase_revision();
    map.water_phase_from_json(checkpoint);
    EXPECT_GT(map.water_phase_revision(), revision);
    EXPECT_EQ(map.material_at(.3, .3), SurfaceMaterial::frost);
    EXPECT_NEAR(map.surface_state_at(.3, .3, uniform_phase_climate(285), 35, oneatm).temperature, 190, 1e-5);
}

TEST(SurfaceClimateTest, ShorelineSamplingUsesTheRenderedCellAndItsThermalRegime)
{
    WaterPhaseTestMap map(64, 32, true);
    auto climate = uniform_phase_climate(280);
    climate.water_fraction = .5;
    climate.current_conditions = true;
    climate.land_seasonal_flux.fill(.4);
    climate.water_seasonal_flux.fill(1.2);
    const auto water = map.surface_state_at(.3, -1e-8, climate, 35, oneatm);
    const auto land = map.surface_state_at(.3, 1e-8, climate, 35, oneatm);
    EXPECT_TRUE(water.ocean);
    EXPECT_FALSE(land.ocean);
    EXPECT_NEAR(water.temperature, 280 * std::pow(1.2, .25), 1e-9);
    EXPECT_NEAR(land.temperature, 280 * std::pow(.4, .25), 1e-9);
    EXPECT_EQ(map.material_at(.3, -1e-8), SurfaceMaterial::water);
    EXPECT_EQ(map.material_at(.3, 1e-8), SurfaceMaterial::ground);
    // Two positions within one rendered cell cannot switch regime through interpolated relief.
    EXPECT_DOUBLE_EQ(map.surface_state_at(.3, 1e-5, climate, 35, oneatm).temperature, land.temperature);
}

TEST(SurfacePhaseTest, RepeatedDayAndMonthSeeksMatchTheDestinationClimateAcrossAllTiles)
{
    WaterPhaseTestMap map(256, 128), reference(256, 128);
    const auto settle = [](Map& surface, double temperature, double epoch)
    {
        for (int frame = 0; frame < 1000; ++frame)
        {
            surface.update_water_phase(uniform_phase_climate(temperature), epoch, .3, .3, 35, oneatm, .5, 1000, false);
            auto state = surface.phase_state();
            bool complete = state && state->tiles.size() == 256 && !state->pending;
            if (complete)
                for (const auto& tile : state->tiles)
                    if (tile.second.timeline != state->timeline) complete = false;
            if (complete) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    };
    ASSERT_TRUE(settle(map, 250, 100));
    double epoch = 100;
    for (double step : {30.0, -1.0, 1.0, -30.0, 1.0, 30.0, -1.0, -30.0})
    {
        epoch += step * oneday;
        // Interrupt each sweep, as when rapidly tapping day/month controls.
        surface_phase_clock.fetch_add(1);
        map.update_water_phase(uniform_phase_climate(step > 0 ? 290 : 260), epoch, .3, .3, 35, oneatm, .5, 1000, false);
    }
    surface_phase_clock.fetch_add(1);
    ASSERT_TRUE(settle(map, 268, epoch + oneday));
    ASSERT_TRUE(settle(reference, 268, epoch + oneday));
    std::vector<unsigned char> actual(256 * 128 * 4), expected(actual.size());
    map.export_rgba(actual.data()); reference.export_rgba(expected.data());
    EXPECT_EQ(actual, expected);
    for (const auto& tile : map.phase_state()->tiles)
        EXPECT_NEAR(tile.second.pixels.front().ice, surface_ice_step(0, 268, 35, oneatm, -1, true), 1e-5);
}

TEST(SurfacePhaseTest, ReadyWorkFromAnEarlierDateCannotPublishAfterASeek)
{
    WaterPhaseTestMap map;
    for (int visit = 0; visit < 100; ++visit)
    {
        map.update_water_phase_tile(uniform_phase_climate(290), 100, .3, .3, 35, oneatm, .5, 1000, false);
        if (map.phase_state() && !map.phase_state()->tiles.empty()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    auto state = map.phase_state();
    ASSERT_FALSE(state->tiles.empty());
    const auto& tile = state->tiles.begin()->second;
    auto obsolete = std::make_shared<SurfacePhaseJob>();
    obsolete->tile = tile; obsolete->generation = map.gen; obsolete->timeline = state->timeline;
    for (auto& pixel : obsolete->tile.pixels) pixel.ice = 1;
    obsolete->ready.store(true);
    state->pending = obsolete;
    const auto revision = map.water_phase_revision();
    surface_phase_clock.fetch_add(1);
    map.update_water_phase_tile(uniform_phase_climate(290), 100 + oneday, .3, .3, 35, oneatm, .5, 1000, false);
    EXPECT_EQ(map.water_phase_revision(), revision);
    EXPECT_EQ(map.surface_pixel(tile.rect.x, tile.rect.y).first.r, 20);
    EXPECT_NE(obsolete->timeline, state->timeline);
}

TEST(SurfacePhaseTest, PostSeekBudgetsCatchUpAndReturnToTheNormalSlice)
{
    struct RestoreBudget
    {
        unsigned int value = surface_phase_seek_budget_ms;
        ~RestoreBudget() { surface_phase_seek_budget_ms = value; }
    } restore;
    for (unsigned int budget : {6u, 12u, 20u, 40u})
    {
        SCOPED_TRACE(budget);
        surface_phase_seek_budget_ms = budget;
        WaterPhaseTestMap map(1280, 640);
        for (int visit = 0; visit < 2000; ++visit)
        {
            map.update_water_phase(uniform_phase_climate(250), 100, .3, .3, 35, oneatm, .5, 1000, false);
            if (map.phase_state()->tiles.size() == 6400 && !map.phase_state()->pending) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ASSERT_EQ(map.phase_state()->tiles.size(), 6400u);
        surface_phase_clock.fetch_add(1);
        const auto started = std::chrono::steady_clock::now();
        double longest = 0, total = 0;
        int visits = 0;
        for (; visits < 2000; ++visits)
        {
            const auto before = std::chrono::steady_clock::now();
            map.update_water_phase(uniform_phase_climate(268), 100 + 30 * oneday, .3, .3, 35, oneatm, .5, 1000, false);
            const double elapsed = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - before).count();
            longest = std::max(longest, elapsed); total += elapsed;
            if (!map.phase_state()->catching_up && !map.phase_state()->pending) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        ASSERT_LT(visits, 2000);
        EXPECT_FALSE(map.phase_state()->catching_up);
        for (const auto& entry : map.phase_state()->tiles)
            ASSERT_EQ(entry.second.timeline, map.phase_state()->timeline);
        std::cout << "Seek budget " << budget << " ms: " << visits << " visits, "
            << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count()
            << " ms elapsed, " << total << " ms refresh work, " << longest << " ms longest call" << std::endl;
    }
}

TEST(SurfacePhaseTest, CheckpointDuringASeekRetainsPendingThermalReconstruction)
{
    WaterPhaseTestMap map;
    ASSERT_TRUE(publish_water_phase(map, uniform_phase_climate(250), 100));
    map.phase_state()->sync_epoch(100 + oneday);
    WaterPhaseTestMap restored;
    restored.water_phase_from_json(map.water_phase_to_json());
    // A second save serializes unknown thermal epochs as JSON null.
    WaterPhaseTestMap reloaded;
    ASSERT_NO_THROW(reloaded.water_phase_from_json(json::parse(restored.water_phase_to_json().dump())));
    ASSERT_TRUE(publish_water_phase(reloaded, uniform_phase_climate(268), 100 + oneday));
    EXPECT_NEAR(reloaded.phase_state()->tiles.begin()->second.pixels.front().ice,
        surface_ice_step(0, 268, 35, oneatm, -1, true), 1e-5);
}

TEST(SurfacePhaseTest, CatchupSliceIsLatchedUntilAnotherTimeJump)
{
    struct RestoreBudget
    {
        unsigned int value = surface_phase_seek_budget_ms;
        ~RestoreBudget() { surface_phase_seek_budget_ms = value; }
    } restore;
    SurfacePhase phase;
    phase.sync_epoch(100);
    surface_phase_seek_budget_ms = 20;
    surface_phase_clock.fetch_add(1);
    phase.sync_epoch(160);
    EXPECT_EQ(phase.catchup_budget_ms, 20u);
    surface_phase_seek_budget_ms = 40;
    phase.sync_epoch(161);
    EXPECT_EQ(phase.catchup_budget_ms, 20u);
    surface_phase_clock.fetch_add(1);
    phase.sync_epoch(221);
    EXPECT_EQ(phase.catchup_budget_ms, 40u);
}

TEST(SurfacePhaseTest, BackgroundSweepCoversBothHemispheresWithoutMovingTheObserver)
{
    WaterPhaseTestMap map(256, 128);
    const auto started = std::chrono::steady_clock::now();
    for (int frame = 0; frame < 1000; ++frame)
    {
        map.update_water_phase(uniform_phase_climate(250), 100, .3, .3, 35, oneatm, .5, 1000, false);
        if (map.phase_state()->tiles.size() == 256 && !map.phase_state()->pending) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    for (unsigned long row = 0; row < 128; row += 8)
        for (unsigned long column = 0; column < 256; column += 16)
            EXPECT_EQ(map.surface_pixel(column, row).second, SurfaceMaterial::ice) << column << ", " << row;
    EXPECT_FALSE(map.phase_state()->candidates.empty());
    EXPECT_LE(map.phase_state()->inflight.size(), 3840u);
    std::cout << "Global freeze sweep: " << std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - started).count() << " ms" << std::endl;
    // A large warming jump still revisits ice outside the screening band.
    map.phase_state()->surveyed = {};
    for (int frame = 0; frame < 1000; ++frame)
    {
        map.update_water_phase(uniform_phase_climate(400), 864100, .3, .3, 35, oneatm, .5, 1000, false);
        if (map.surface_pixel(0, 0).second == SurfaceMaterial::ground
            && map.surface_pixel(240, 120).second == SurfaceMaterial::ground) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    // At 400 K and one atmosphere the exposed basin has boiled dry.
    EXPECT_EQ(map.surface_pixel(0, 0).second, SurfaceMaterial::ground);
    EXPECT_EQ(map.surface_pixel(240, 120).second, SurfaceMaterial::ground);
}

TEST(SurfacePhaseTest, GlobalSurveyIncludesColdAndEvaporatingWater)
{
    for (double temperature : {150.0, 450.0, 271.0})
    {
        WaterPhaseTestMap map(256, 128);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        do
        {
            map.update_water_phase(uniform_phase_climate(temperature), 100, .3, .3, 35, oneatm, .5, 1000, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (map.phase_state()->survey && std::chrono::steady_clock::now() < deadline);
        ASSERT_FALSE(map.phase_state()->survey);
        EXPECT_EQ(map.phase_state()->candidates.size(), 256u);
    }
}

TEST(SurfacePhaseTest, HotBasinsRefreshAcrossTheGlobeAndRecoverWater)
{
    WaterPhaseTestMap map(256, 128);
    const auto sweep = [&](double temperature, double epoch, SurfaceMaterial material)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        do
        {
            map.update_water_phase(uniform_phase_climate(temperature), epoch, .3, .3, 35, oneatm, .5, 1000, false);
            bool complete = true;
            for (unsigned long row = 0; row < 128; ++row)
            {
                for (unsigned long column = 0; column < 256; ++column)
                {
                    if (map.surface_pixel(column, row).second != material) complete = false;
                }
            }
            if (complete) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    };
    ASSERT_TRUE(sweep(612, 100, SurfaceMaterial::ground));
    std::set<int> shades;
    for (unsigned long row = 0; row < 128; ++row)
    {
        for (unsigned long column = 0; column < 256; ++column)
        {
            shades.insert(map.surface_pixel(column, row).first.r);
        }
    }
    EXPECT_GT(shades.size(), 10u);
    const auto snapshot = map.water_phase_to_json();
    WaterPhaseTestMap restored(256, 128);
    restored.water_phase_from_json(snapshot);
    for (unsigned long row = 0; row < 128; ++row)
    {
        for (unsigned long column = 0; column < 256; ++column)
        {
            EXPECT_EQ(map.surface_pixel(column, row).first.r, restored.surface_pixel(column, row).first.r);
        }
    }
    ASSERT_TRUE(sweep(290, 864100, SurfaceMaterial::water));
}

TEST(SurfacePhaseTest, EarthResolutionSweepHasBoundedPublicationAndReachesEveryLongitude)
{
    WaterPhaseTestMap map(1280, 640);
    const auto started = std::chrono::steady_clock::now();
    double longest = 0;
    int frames = 0;
    for (; frames < 2000; ++frames)
    {
        const auto frame_start = std::chrono::steady_clock::now();
        map.update_water_phase(uniform_phase_climate(250), 100, .3, .3, 35, oneatm, .5, 1000, false);
        longest = std::max(longest, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - frame_start).count());
        if (map.phase_state()->tiles.size() == 6400 && !map.phase_state()->pending) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(map.phase_state()->tiles.size(), 6400u);
    for (unsigned long row = 0; row < 640; row += 8)
        for (unsigned long column = 0; column < 1280; column += 16)
            ASSERT_EQ(map.surface_pixel(column, row).second, SurfaceMaterial::ice) << column << ", " << row;
    EXPECT_LE(map.phase_state()->active.size(), SurfacePhase::tile_limit);
    std::cout << "Earth resolution sweep: " << frames << " visits, " << std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - started).count() << " ms elapsed, " << longest << " ms longest publication" << std::endl;
}

TEST(SurfacePhaseTest, NightSurfaceAndCloudsTrackIceWithoutErasingCityLights)
{
    WaterPhaseTestMap day, night, clouds;
    Map merged;
    ASSERT_TRUE(merged.create_merged_night(&night, &clouds));
    const auto generation = night.gen, merged_generation = merged.gen;
    ASSERT_TRUE(publish_water_phase(day, uniform_phase_climate(250), 0));
    SurfacePhaseRect patch;
    ASSERT_TRUE(day.next_water_phase_patch(0, patch));
    const RGB3 baseline = night.surface_pixel(patch.x, patch.y).first;
    night.update_night_phase(&day);
    const RGB3 frozen = night.surface_pixel(patch.x, patch.y).first;
    EXPECT_GT(frozen.r, baseline.r);
    EXPECT_GT(frozen.g, baseline.g);
    EXPECT_GT(frozen.b, baseline.b);
    EXPECT_EQ(night.surface_pixel(63, 31).first.r, 20);
    EXPECT_EQ(night.gen, generation);
    ASSERT_TRUE(merged.create_merged_night(&night, &clouds));
    EXPECT_EQ(merged.water_phase_revision(), night.water_phase_revision());
    EXPECT_EQ(merged.gen, merged_generation);
    ASSERT_TRUE(publish_water_phase(day, uniform_phase_climate(290), 864000));
    night.update_night_phase(&day);
    EXPECT_EQ(night.surface_pixel(patch.x, patch.y).first.r, baseline.r);
    EXPECT_EQ(night.surface_pixel(patch.x, patch.y).first.g, baseline.g);
    EXPECT_EQ(night.surface_pixel(patch.x, patch.y).first.b, baseline.b);

    WaterPhaseTestMap odd_day(65, 33), larger_night(128, 64);
    ASSERT_TRUE(publish_water_phase(odd_day, uniform_phase_climate(250), 0));
    larger_night.update_night_phase(&odd_day);
    for (unsigned long row = 0; row < 64; ++row)
        for (unsigned long column = 0; column < 128; ++column)
        {
            const auto source = odd_day.surface_pixel(column * 65 / 128, row * 33 / 64).first;
            EXPECT_EQ(larger_night.surface_pixel(column, row).first.r, std::lround(20 + .20 * (int(source.r) - 20)))
                << column << ", " << row;
        }
}

TEST(SurfacePhaseTest, FreezeAndThawModifyOnlyOnePatchAndPreserveElevationAndGeneration)
{
    WaterPhaseTestMap map;
    const auto generation = map.gen;
    std::vector<float> before(map.get_width() * map.get_height()), after(before.size());
    map.export_bump(before.data());
    ASSERT_TRUE(publish_water_phase(map, uniform_phase_climate(250), 0));
    SurfacePhaseRect patch;
    ASSERT_TRUE(map.next_water_phase_patch(0, patch));
    EXPECT_LE(patch.width * patch.height, 128u);
    EXPECT_EQ(map.surface_pixel(patch.x, patch.y).second, SurfaceMaterial::ice);
    EXPECT_GT(map.surface_pixel(patch.x, patch.y).first.r, 180);
    EXPECT_EQ(map.surface_pixel(map.get_width() - 1, map.get_height() - 1).first.r, 20);
    EXPECT_EQ(map.gen, generation);
    ASSERT_TRUE(publish_water_phase(map, uniform_phase_climate(290), 864000));
    EXPECT_EQ(map.surface_pixel(patch.x, patch.y).second, SurfaceMaterial::water);
    EXPECT_EQ(map.surface_pixel(patch.x, patch.y).first.r, 20);
    EXPECT_EQ(map.surface_pixel(patch.x, patch.y).first.g, 70);
    EXPECT_EQ(map.surface_pixel(patch.x, patch.y).first.b, 140);
    map.export_bump(after.data());
    EXPECT_EQ(before, after);
    EXPECT_EQ(map.gen, generation);
}

TEST(SurfacePhaseTest, SparseCheckpointRestoresThermalStateAndOriginalColors)
{
    WaterPhaseTestMap original;
    ASSERT_TRUE(publish_water_phase(original, uniform_phase_climate(250), 100));
    const json checkpoint = original.water_phase_to_json();
    ASSERT_EQ(checkpoint["tiles"].size(), 1u);
    WaterPhaseTestMap restored;
    restored.water_phase_from_json(checkpoint);
    ASSERT_TRUE(publish_water_phase(restored, uniform_phase_climate(250), 200));
    SurfacePhaseRect rect;
    ASSERT_TRUE(restored.next_water_phase_patch(0, rect));
    EXPECT_EQ(restored.surface_pixel(rect.x, rect.y).second, SurfaceMaterial::ice);
    ASSERT_TRUE(publish_water_phase(restored, uniform_phase_climate(290), 864000));
    EXPECT_EQ(restored.surface_pixel(rect.x, rect.y).second, SurfaceMaterial::water);
    EXPECT_EQ(restored.surface_pixel(rect.x, rect.y).first.b, 140);
    WaterPhaseTestMap incompatible(32, 16);
    incompatible.water_phase_from_json(checkpoint);
    EXPECT_FALSE(incompatible.phase_state());
}

TEST(SurfacePhaseTest, ThinFrozenWaterRetainsItsMaterialAndEnergyThroughCheckpoints)
{
    IceColumn column;
    column.depth = .05;
    column.salinity = 0;
    ThermalOrbit orbit;
    orbit.period = 31557600;
    auto climate = uniform_phase_climate(250);
    climate.ice_season = std::make_shared<IceSeason>(column, orbit, 250, 0, 200, 3, 1, 1, false, false);
    WaterPhaseTestMap original;
    ASSERT_TRUE(publish_water_phase(original, climate, 100));
    const auto& tile = original.phase_state()->tiles.begin()->second;
    ASSERT_LT(tile.pixels.front().ice, .5);
    EXPECT_TRUE(tile.pixels.front().frozen_surface);
    EXPECT_EQ(original.surface_pixel(tile.rect.x, tile.rect.y).second, SurfaceMaterial::ice);
    auto checkpoint = original.water_phase_to_json();
    WaterPhaseTestMap restored;
    restored.water_phase_from_json(checkpoint);
    const auto& saved = restored.phase_state()->tiles.begin()->second.pixels.front();
    EXPECT_DOUBLE_EQ(saved.energy, tile.pixels.front().energy);
    EXPECT_TRUE(saved.frozen_surface);
    EXPECT_DOUBLE_EQ(restored.phase_state()->tiles.begin()->second.epoch, tile.epoch);
    auto obsolete = checkpoint;
    obsolete.erase("ice_model");
    obsolete["tiles"][0]["pixels"][0][12] = -1e12;
    WaterPhaseTestMap migrated;
    migrated.water_phase_from_json(obsolete);
    ASSERT_TRUE(migrated.phase_state());
    EXPECT_DOUBLE_EQ(migrated.phase_state()->tiles.begin()->second.pixels.front().energy, -1e12);
    EXPECT_TRUE(std::isnan(migrated.phase_state()->tiles.begin()->second.epoch));
    ASSERT_TRUE(publish_water_phase(migrated, climate, 200));
    EXPECT_NE(migrated.phase_state()->tiles.begin()->second.pixels.front().energy, -1e12);
    checkpoint["tiles"][0]["pixels"][0][12] = "0?";
    WaterPhaseTestMap zero;
    zero.water_phase_from_json(checkpoint);
    ASSERT_TRUE(zero.phase_state());
    EXPECT_DOUBLE_EQ(zero.phase_state()->tiles.begin()->second.pixels.front().energy, 0);
    checkpoint["schema"] = 1;
    for (auto& pixel : checkpoint["tiles"][0]["pixels"]) pixel.erase(pixel.begin() + 12, pixel.end());
    WaterPhaseTestMap legacy;
    legacy.water_phase_from_json(checkpoint);
    ASSERT_TRUE(legacy.phase_state());
    EXPECT_TRUE(std::isnan(legacy.phase_state()->tiles.begin()->second.pixels.front().energy));
}

TEST(SurfacePhaseTest, ReconstructedIceMarginsVaryAlongTheSameLatitude)
{
    IceColumn column;
    column.depth = .05;
    column.salinity = 0;
    ThermalOrbit orbit;
    orbit.period = oneyear;
    auto climate = uniform_phase_climate(273.15);
    climate.contrast_k = 30;
    climate.regional_k = 8;
    climate.ice_season = std::make_shared<IceSeason>(column, orbit, 273.15, 30, 200, 3, 1, 1, true, false, 8);
    WaterPhaseTestMap map(256, 128);
    for (int frame = 0; frame < 2000; ++frame)
    {
        map.update_water_phase(climate, 100, .3, .3, 0, oneatm, .5, 1000, false);
        if (map.phase_state()->tiles.size() == 256 && !map.phase_state()->pending) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    ASSERT_EQ(map.phase_state()->tiles.size(), 256u);
    bool mixed_margin = false;
    for (unsigned long row = 0; row < map.get_height(); ++row)
    {
        bool frozen = false, liquid = false;
        for (unsigned long column = 0; column < map.get_width(); ++column)
        {
            const auto material = map.surface_pixel(column, row).second;
            frozen = frozen || material == SurfaceMaterial::ice;
            liquid = liquid || material == SurfaceMaterial::water;
        }
        mixed_margin = mixed_margin || (frozen && liquid);
    }
    EXPECT_TRUE(mixed_margin);
}

TEST(SurfacePhaseTest, AxialAndEccentricSeasonsPublishBothIceAndOpenWaterAtTheSamePixel)
{
    for (bool eccentric : {false, true})
    {
        SCOPED_TRACE(eccentric ? "eccentric year" : "axial seasons");
        IceColumn column;
        column.depth = eccentric ? 1000 : 50;
        column.atmospheric_capacity = 101325 / 9.81 * 1005;
        ThermalOrbit orbit;
        orbit.period = eccentric ? 636.13 * oneday : oneyear;
        orbit.eccentricity = eccentric ? .16 : .0167086;
        orbit.pole_v = eccentric ? 0 : std::sin(23.45 * _pi / 180);
        auto climate = uniform_phase_climate(eccentric ? 271 : 288);
        climate.contrast_k = eccentric ? 0 : 47.52;
        climate.regional_k = eccentric ? 0 : 3.14;
        climate.ice_season = std::make_shared<IceSeason>(column, orbit, climate.mean_k, climate.contrast_k,
            eccentric ? 200 : 240, eccentric ? 3 : 4 * 240 / 288.0, 1 / 1.1, 1, true, false, climate.regional_k);
        WaterPhaseTestMap map(128, 64);
        unsigned long selected_x = 0, selected_y = 0;
        int frozen_phase = 0, liquid_phase = 0;
        bool seasonal_pixel = false;
        for (unsigned long y = 1; y < 32 && !seasonal_pixel; ++y)
        for (unsigned long x = 0; x < 128 && !seasonal_pixel; ++x)
        {
            const double lat = half_pi - y * _pi / 64, lon = x * 2 * _pi / 128 - _pi;
            const double px = -std::cos(lat) * std::cos(lon), py = -std::cos(lat) * std::sin(lon), z = std::sin(lat);
            const double regional = climate.regional_temperature(px, py, z);
            double low = INFINITY, high = -INFINITY;
            for (int phase = 0; phase < 32; ++phase)
            {
                const double energy = climate.ice_season->energy_at(z, climate.ice_longitude(px, py), phase * 2 * _pi / 32, regional);
                if (energy < low) { low = energy; frozen_phase = phase; }
                if (energy > high) { high = energy; liquid_phase = phase; }
            }
            if (low < -.1 * IceColumn::ice_density * IceColumn::latent_per_kg && high > 0)
            {
                selected_x = x; selected_y = y; seasonal_pixel = true;
            }
        }
        ASSERT_TRUE(seasonal_pixel);
        const auto publish = [&](int phase)
        {
            surface_phase_clock.fetch_add(1);
            climate.ice_mean_anomaly = phase * 2 * _pi / 32;
            const double epoch = 1000 + phase * orbit.period / 32;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
            while (std::chrono::steady_clock::now() < deadline)
            {
                map.update_water_phase(climate, epoch, .5, 0, column.salinity, oneatm, .5, 1000, false);
                const auto state = map.phase_state();
                if (state && state->tiles.size() == 64 && !state->pending && !state->catching_up) return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return false;
        };
        ASSERT_TRUE(publish(frozen_phase));
        EXPECT_EQ(map.surface_pixel(selected_x, selected_y).second, SurfaceMaterial::ice);
        const auto frozen_color = map.surface_pixel(selected_x, selected_y).first;
        ASSERT_TRUE(publish(liquid_phase));
        EXPECT_EQ(map.surface_pixel(selected_x, selected_y).second, SurfaceMaterial::water);
        EXPECT_LT(map.surface_pixel(selected_x, selected_y).first.r, frozen_color.r);
        ASSERT_TRUE(publish(frozen_phase));
        EXPECT_EQ(map.surface_pixel(selected_x, selected_y).second, SurfaceMaterial::ice);
    }
}

TEST(SurfacePhaseTest, PlaybackAndRepeatedDateStepsVisitTheGlobeAndShowFreezeThaw)
{
    for (bool date_steps : {false, true})
    {
        SCOPED_TRACE(date_steps ? "repeated explicit date steps" : "continuous playback");
        IceColumn column;
        column.depth = 1000;
        column.atmospheric_capacity = 101325 / 9.81 * 1005;
        ThermalOrbit orbit;
        orbit.eccentricity = .16;
        orbit.period = 636.13 * oneday;
        auto climate = uniform_phase_climate(271);
        climate.ice_season = std::make_shared<IceSeason>(column, orbit, 271, 0, 200, 3, 1 / 1.1, 1, true, false);
        WaterPhaseTestMap map(512, 256);
        map.update_water_phase(climate, 1000, 0, 0, 35, oneatm, .5, 1000, false);
        auto state = map.phase_state();
        ASSERT_TRUE(state);
        state->continuous_clock = true;
        const auto timeline = state->timeline;
        bool frozen = false, thawed = false, refrozen = false;
        for (int frame = 1; frame <= 240; ++frame)
        {
            // Exercise repeated date taps alongside ongoing playback, with
            // intervening render frames that can publish the selected date.
            if (date_steps && frame % 4 == 1) surface_phase_clock.fetch_add(1);
            climate.ice_mean_anomaly = frame * 2 * _pi / 64;
            map.update_water_phase(climate, 1000 + frame * orbit.period / 64, 0, 0, 35, oneatm, .5, 1000, false);
            const bool ice = map.surface_pixel(256, 128).second == SurfaceMaterial::ice;
            if (thawed && ice) refrozen = true;
            if (frozen && !ice) thawed = true;
            if (ice) frozen = true;
            // Advance dates at a rendered-frame cadence, allowing asynchronous
            // publication to sample each season without holding the date fixed.
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        const auto playback_timeline = state->timeline;
        if (date_steps) EXPECT_GT(playback_timeline, timeline);
        else EXPECT_EQ(playback_timeline, timeline);
        if (!date_steps) EXPECT_EQ(state->tiles.size(), 1024u);
        else
        {
            // Explicit seeks reject obsolete pixel results. Check that every
            // location was visited or queued while dates kept changing, then
            // require complete current-date publication when stepping stops.
            std::unordered_set<uint64_t> visited;
            for (const auto& tile : state->tiles) visited.insert(tile.first);
            visited.insert(state->inflight.begin(), state->inflight.end());
            visited.insert(state->retry_keys.begin(), state->retry_keys.end());
            EXPECT_EQ(visited.size(), 1024u);
        }
        EXPECT_TRUE(frozen);
        EXPECT_TRUE(thawed);
        EXPECT_TRUE(refrozen);
        const double last = state->requested_epoch;
        map.update_water_phase(climate, last - orbit.period / 64, 0, 0, 35, oneatm, .5, 1000, false);
        EXPECT_EQ(state->timeline, playback_timeline);
        surface_phase_clock.fetch_add(1);
        map.update_water_phase(climate, last, 0, 0, 35, oneatm, .5, 1000, false);
        EXPECT_GT(state->timeline, playback_timeline);
        bool complete = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(4);
        while (std::chrono::steady_clock::now() < deadline)
        {
            map.update_water_phase(climate, last, 0, 0, 35, oneatm, .5, 1000, false);
            complete = state->tiles.size() == 1024 && !state->pending && !state->catching_up;
            for (const auto& tile : state->tiles)
                if (tile.second.timeline != state->timeline || tile.second.epoch != last) complete = false;
            if (complete) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        EXPECT_TRUE(complete);
    }
}

TEST(SurfacePhaseTest, UniformCertificatesAndWaterSamplingFollowIce)
{
    WaterPhaseTestMap map;
    RGB3 color;
    EXPECT_TRUE(map.color_within_cap(.3, .3, .01, color, true));
    ASSERT_TRUE(publish_water_phase(map, uniform_phase_climate(250), 100));
    SurfacePhaseRect rect;
    ASSERT_TRUE(map.next_water_phase_patch(0, rect));
    const double latitude = half_pi - (rect.y + 2) * _pi / map.get_height();
    const double longitude = (rect.x + 2) * 2 * _pi / map.get_width() - _pi;
    EXPECT_EQ(map.material_at(latitude, longitude), SurfaceMaterial::ice);
    EXPECT_EQ(map.surface_at(latitude, longitude).second, SurfaceMaterial::ice);
    EXPECT_GT(map.water_phase_near(latitude, longitude, earth_radius, 100), 0u);
    EXPECT_EQ(map.water_phase_near(-latitude, longitude + _pi, earth_radius, 100), 0u);
}

TEST(SurfacePhaseTest, ArchivedPatchesRetainOriginalColorsAndExactIceState)
{
    WaterPhaseTestMap map;
    ASSERT_TRUE(publish_water_phase(map, uniform_phase_climate(250), 100));
    auto state = map.phase_state();
    ASSERT_EQ(state->tiles.size(), 1u);
    auto& tile = state->tiles.begin()->second;
    const float ice = tile.pixels.front().ice;
    tile.pixels.front().energy = -123456789.125;
    tile.pixels.front().frozen_surface = true;
    pack_phase_tile(tile);
    state->active.clear();
    EXPECT_TRUE(tile.pixels.empty());
    EXPECT_LE(tile.packed.size(), 16u * 8u * SurfacePhasePixel::packed_bytes);
    const auto decoded = unpack_phase_tile(tile);
    ASSERT_FALSE(decoded.empty());
    EXPECT_FLOAT_EQ(decoded.front().ice, ice);
    EXPECT_DOUBLE_EQ(decoded.front().energy, -123456789.125);
    EXPECT_TRUE(decoded.front().frozen_surface);
    EXPECT_EQ(decoded.front().base[2], 140);
    ASSERT_TRUE(publish_water_phase(map, uniform_phase_climate(290), 864000));
    SurfacePhaseRect rect;
    ASSERT_TRUE(map.next_water_phase_patch(0, rect));
    EXPECT_EQ(map.surface_pixel(rect.x, rect.y).second, SurfaceMaterial::water);
    EXPECT_EQ(map.surface_pixel(rect.x, rect.y).first.b, 140);
}

TEST(SurfacePhaseTest, CloudCompositesReceivePatchesWithoutRegeneratingTheirMap)
{
    WaterPhaseTestMap surface;
    WaterPhaseTestMap clouds;
    Map merged;
    ASSERT_TRUE(merged.create_merged_day(&surface, &clouds));
    const auto generation = merged.gen;
    const auto distant = merged.surface_pixel(63, 31).first;
    ASSERT_TRUE(publish_water_phase(surface, uniform_phase_climate(250), 100));
    ASSERT_TRUE(merged.create_merged_day(&surface, &clouds));
    EXPECT_EQ(merged.gen, generation);
    EXPECT_EQ(merged.water_phase_revision(), surface.water_phase_revision());
    SurfacePhaseRect rect;
    ASSERT_TRUE(merged.next_water_phase_patch(0, rect));
    EXPECT_GT(merged.surface_pixel(rect.x, rect.y).first.r, 100);
    EXPECT_EQ(merged.surface_pixel(63, 31).first.r, distant.r);
    EXPECT_EQ(merged.surface_pixel(63, 31).first.b, distant.b);
}

TEST(SurfacePhaseTest, ThawingFrozenLandDoesNotTurnElevatedRockIntoOcean)
{
    WaterPhaseTestMap map(64, 32, true);
    ASSERT_TRUE(publish_water_phase(map, uniform_phase_climate(250), 0));
    auto climate = uniform_phase_climate(250);
    climate.current_conditions = true;
    climate.water_fraction = .5;
    climate.land_seasonal_flux.fill(std::pow(290.0 / 250.0, 4));
    climate.water_seasonal_flux = climate.land_seasonal_flux;
    for (int iteration = 0; iteration < 200; ++iteration)
    {
        map.phase_state()->scan = 28;
        map.update_water_phase(climate, 864000, .3, .3, 35, oneatm, .5, 1000, false);
        if (map.surface_pixel(32, 0).first.r < 160) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    EXPECT_EQ(map.surface_pixel(32, 0).second, SurfaceMaterial::ground);
    EXPECT_LT(map.surface_pixel(32, 0).first.r, 160);
    EXPECT_DOUBLE_EQ(map.elevation_at(half_pi, 0), 500);
}

class ShoreTestMap : public Map
{
    public:
    explicit ShoreTestMap(const std::function<bool(double, double)> &water, bool materials = true)
    {
        image_width = 256;
        image_height = 129;
        allocated = image_width * image_height;
        lon_scale = image_width / (2 * _pi);
        lat_scale = (image_height - 1) / _pi;
        red_data = new unsigned char[allocated];
        green_data = new unsigned char[allocated];
        blue_data = new unsigned char[allocated];
        if (materials) surface_materials.resize(allocated);
        for (unsigned long y = 0; y < image_height; ++y)
        {
            for (unsigned long x = 0; x < image_width; ++x)
            {
                const auto bounds = surface_pixel_bounds(x, y);
                const bool wet = water((bounds[0] + bounds[1]) * .5, (bounds[2] + bounds[3]) * .5);
                const unsigned long index = y * image_width + x;
                red_data[index] = wet || materials ? 20 : 160;
                green_data[index] = wet || materials ? 100 : 120;
                blue_data[index] = wet || materials ? 160 : 80;
                if (materials) surface_materials[index] = wet ? SurfaceMaterial::water : SurfaceMaterial::ground;
            }
        }
        touch_gen();
    }
};

class ShoreNavigationTest : public UniverseFixture
{
    protected:
    Planet *world(const std::function<bool(double, double)> &water, bool materials = true)
    {
        Planet *planet = make_planet(make_star(), "Shore world");
        planet->volumetric_mean_radius = 1e6;
        planet->temperature = 280;
        planet->has_water = 1;
        planet->ensure_atmosphere()->surface_pressure = oneatm;
        planet->surf_map = new ShoreTestMap(water, materials);
        return planet;
    }

    void check_boundary(SurfaceSampler &surface, const ShoreLocation &shore)
    {
        ASSERT_TRUE(shore.found);
        EXPECT_FALSE(surface.water_at(shore.latitude, shore.longitude));
        EXPECT_TRUE(surface.water_at(shore.water_latitude, shore.water_longitude));
        const double lat = sin((shore.latitude - shore.water_latitude) * .5);
        const double lon = sin((shore.longitude - shore.water_longitude) * .5);
        const double haversine = lat * lat + cos(shore.latitude) * cos(shore.water_latitude) * lon * lon;
        EXPECT_LT(2 * surface.world_radius() * asin(sqrt(haversine)), .06);
    }

    void TearDown() override
    {
        delete_the_universe();
        UniverseFixture::TearDown();
    }
};

TEST_F(ShoreNavigationTest, EarthSkylineUsesSeaLevelAboveBathymetry)
{
    Planet* earth = make_planet(make_star(), "Earth");
    earth->temperature = 288;
    earth->temperature_supplied = true;
    earth->has_water = .71;
    earth->bump_has_bathymetry = true;
    earth->ensure_atmosphere()->surface_pressure = oneatm;
    earth->surf_map = new Map(earth);
    ASSERT_TRUE(earth->surf_map->load_from_jpeg("maps/Earth_surf.jpg"));
    ASSERT_TRUE(earth->surf_map->load_calibrated_bump("maps/Earth_bump.png", 65535, -.5));
    SurfaceBiomes biomes;
    SurfaceSampler surface(earth, earth->surf_map, biomes, earth_radius, 0);

    for (const auto& site : {std::pair<double, double>{30, -148}, {-30, 80}, {-48.8767, -123.3933}})
    {
        const double lat = site.first * fiftyseventh, lon = site.second * fiftyseventh;
        ASSERT_LT(earth->surf_map->elevation_at_bilinear(lat, lon), -2000);
        EXPECT_DOUBLE_EQ(surface.skyline_elevation(lat, lon), 0);
    }
    const double mountain_lat = 28 * fiftyseventh, mountain_lon = 87 * fiftyseventh;
    EXPECT_GT(surface.skyline_elevation(mountain_lat, mountain_lon), 3000);
}

TEST_F(ShoreNavigationTest, EarthSkylineKeepsThePersianGulfFlatWithExaggeratedRelief)
{
    Planet* earth = make_planet(make_star(), "Earth");
    earth->temperature = 288;
    earth->temperature_supplied = true;
    earth->has_water = .79;
    earth->bump_has_bathymetry = true;
    earth->bump_offset = -.5;
    earth->bump_height = earth->m_bump_scale = 65535;
    earth->ensure_atmosphere()->surface_pressure = oneatm;
    earth->surf_map = new Map(earth);
    ASSERT_TRUE(earth->surf_map->load_from_jpeg("maps/Earth_surf.jpg"));
    ASSERT_TRUE(earth->surf_map->load_calibrated_bump("maps/Earth_bump.png", earth->bump_height, earth->bump_offset));
    earth->set_bump_height(1048576);
    SurfaceBiomes biomes;
    SurfaceSampler surface(earth, earth->surf_map, biomes, earth_radius, 8);

    // Water cells northeast of the observer at 25.402 N, 50.429 E.
    for (const auto& site : {std::pair<double, double>{26.04184, 50.55458}, {25.73975, 51.47038}})
    {
        const double lat = site.first * fiftyseventh, lon = site.second * fiftyseventh;
        ASSERT_TRUE(surface.water_at(lat, lon));
        ASSERT_GT(earth->surf_map->elevation_at_bilinear(lat, lon), 0);
        EXPECT_DOUBLE_EQ(surface.skyline_elevation(lat, lon), 0);
    }
    const double land_lat = 25.402 * fiftyseventh, land_lon = 50.429 * fiftyseventh;
    ASSERT_FALSE(surface.water_at(land_lat, land_lon));
    EXPECT_DOUBLE_EQ(surface.skyline_elevation(land_lat, land_lon),
        earth->surf_map->elevation_at_bilinear(land_lat, land_lon));
}

TEST(SolarDayTest, VenusAndMoonHaveTheirSynodicDayLengths)
{
    Star sun;
    Planet venus, earth;
    Moon moon;
    venus.orbit = new Orbit;
    venus.orbit->center = &sun;
    venus.orbit->period = 19414200;
    venus.sidereal_rotational_period = 20997150;
    venus.obliquity = 177.36 * fiftyseventh;

    earth.orbit = new Orbit;
    earth.orbit->center = &sun;
    earth.orbit->period = 31558149.7635;
    moon.orbit = new Orbit;
    moon.orbit->center = &earth;
    moon.orbit->period = moon.sidereal_rotational_period = 2360591.5;
    EXPECT_NEAR(venus.stellar_day() / oneday, 116.75, .01);
    EXPECT_NEAR(moon.stellar_day() / oneday, 29.53, .01);
}

TEST(OrbitMassFallbackTest, EarthAndGanymedeScalesUseGrams)
{
    Planet primary;
    Orbit orbit;
    orbit.center = &primary;
    orbit.semimajor_axis = 10 * earth_radius;
    primary.type = rocky;
    primary.volumetric_mean_radius = earth_radius;
    orbit.compute_period();
    EXPECT_DOUBLE_EQ(primary.mass, earth_mass);
    const double axis = orbit.semimajor_axis;
    orbit.compute_semimajor_axis();
    EXPECT_NEAR(orbit.semimajor_axis, axis, 1e-6);

    primary.type = icy;
    primary.mass = 0;
    primary.volumetric_mean_radius = 2631200.0644;
    orbit.compute_period();
    EXPECT_DOUBLE_EQ(primary.mass, 1.4819e26);
}

TEST_F(ShoreNavigationTest, DetailedCoastMatchesRenderedMaterialsFromEitherSide)
{
    Planet *planet = world([](double lat, double) { return lat < 0; });
    SurfaceBiomes field(42);
    SurfaceSampler surface(planet, planet->surf_map, field, 1e6, 8);
    for (double latitude : {-.004, .004})
    {
        const auto shore = find_nearest_shore(surface, latitude, .2, latitude < 0 ? 0 : _pi);
        check_boundary(surface, shore);
        EXPECT_LT(shore.distance, 5500);
        EXPECT_GT(shore.distance, 2500);
        EXPECT_GT(fabs(shore.latitude) * 1e6, .5);
    }
}

TEST_F(ShoreNavigationTest, FacingBiasCanPreferASlightlyFartherShoreAhead)
{
    Planet *planet = world([](double lat, double) { return fabs(lat) > .03; });
    SurfaceBiomes field(42);
    SurfaceSampler surface(planet, planet->surf_map, field, 1e6, 0);
    const auto north = find_nearest_shore(surface, .006, .2, 0);
    const auto south = find_nearest_shore(surface, .006, .2, _pi);
    check_boundary(surface, north);
    check_boundary(surface, south);
    EXPECT_GT(north.latitude, .006);
    EXPECT_LT(south.latitude, .006);
    EXPECT_GT(south.distance, north.distance);
    EXPECT_LT(south.distance, 2 * north.distance);
}

TEST_F(ShoreNavigationTest, DateLineAndPolarCoastsStayFinite)
{
    Planet *planet = world([](double, double lon) { return lon > 0; });
    SurfaceBiomes field(42);
    SurfaceSampler surface(planet, planet->surf_map, field, 1e6, 8);
    const auto seam = find_nearest_shore(surface, .3, _pi - .004, half_pi);
    check_boundary(surface, seam);
    EXPECT_LT(seam.distance, 5500);
    delete planet->surf_map;
    planet->surf_map = new ShoreTestMap([](double lat, double) { return lat > 1.50; });
    SurfaceSampler polar(planet, planet->surf_map, field, 1e6, 8);
    const auto pole = find_nearest_shore(polar, half_pi, 0, 0);
    check_boundary(polar, pole);
    EXPECT_TRUE(std::isfinite(pole.longitude));
    EXPECT_LE(fabs(pole.latitude), half_pi);
    EXPECT_LT(pole.distance, 1e5);
}

TEST_F(ShoreNavigationTest, UniformWaterOrLandHasNoShore)
{
    Planet *planet = world([](double, double) { return true; });
    SurfaceBiomes field(42);
    SurfaceSampler surface(planet, planet->surf_map, field, 1e6, 8);
    EXPECT_FALSE(find_nearest_shore(surface, 0, 0, 0).found);
    delete planet->surf_map;
    planet->surf_map = new ShoreTestMap([](double, double) { return false; });
    SurfaceSampler land(planet, planet->surf_map, field, 1e6, 8);
    EXPECT_FALSE(find_nearest_shore(land, 0, 0, 0).found);
}

TEST_F(ShoreNavigationTest, ImportedColorsUseTheSameWaterRule)
{
    Planet *planet = world([](double lat, double) { return lat < 0; }, false);
    SurfaceBiomes field(42);
    SurfaceSampler surface(planet, planet->surf_map, field, 1e6, 8);
    check_boundary(surface, find_nearest_shore(surface, .004, .2, _pi));
}

class BiomePixelMap : public Map
{
    public:
    BiomePixelMap()
    {
        image_width = 128;
        image_height = 64;
        allocated = image_width * image_height;
        lon_scale = image_width / (2 * _pi);
        lat_scale = image_height / _pi;
        red_data = new unsigned char[allocated];
        green_data = new unsigned char[allocated];
        blue_data = new unsigned char[allocated];
        for (unsigned long i = 0; i < allocated; ++i)
        {
            red_data[i] = i % 256;
            green_data[i] = i / 256;
            blue_data[i] = 137;
        }
        touch_gen();
    }
};

TEST(MapTest, BiomeCapRejectsBoundariesPolesAndIncompleteMaps)
{
    BiomePixelMap map;
    RGB3 color;
    EXPECT_TRUE(map.color_within_cap(0.3, 0.4, 0.0001, color));
    EXPECT_FALSE(map.color_within_cap(0, 0.4, 0.0001, color));
    EXPECT_FALSE(map.color_within_cap(0.3, 0, 0.0001, color));
    EXPECT_FALSE(map.color_within_cap(half_pi, 0.4, 0.0001, color));
    EXPECT_FALSE(map.color_within_cap(-half_pi, 0.4, 0.0001, color));
    EXPECT_FALSE(map.color_within_cap(0.3, _pi, 0.0001, color));
    EXPECT_FALSE(map.color_within_cap(0.3, -_pi, 0.0001, color));
    EXPECT_FALSE(map.color_within_cap(0.3, 0.4, SurfaceBiomes::angular_bound(1), color));
    Map empty;
    EXPECT_FALSE(empty.color_within_cap(0.3, 0.4, 0.0001, color));
}

class UniformBiomePixelMap : public BiomePixelMap
{
    public:
    UniformBiomePixelMap()
    {
        for (unsigned long i = 0; i < allocated; ++i)
        {
            red_data[i] = 20;
            green_data[i] = 100;
            blue_data[i] = 160;
        }
    }

    void change_color_at(double latitude, double longitude)
    {
        red_data[idx_of(latitude, longitude)] = 200;
        touch_gen();
    }

    void set_material_at(double latitude, double longitude, SurfaceMaterial material)
    {
        if (surface_materials.empty()) surface_materials.assign(allocated, SurfaceMaterial::water);
        surface_materials[idx_of(latitude, longitude)] = material;
        touch_gen();
    }

    size_t cached_regions() const { return uniform_regions.size(); }
};

TEST(MapTest, UniformRegionCacheReusesTilesAndClipsMixedNeighbors)
{
    UniformBiomePixelMap map;
    RGB3 color;
    ASSERT_TRUE(map.color_within_cap(.3, .4, .1, color, true));
    const size_t count = map.cached_regions();
    EXPECT_GT(count, 0u);
    EXPECT_TRUE(map.color_within_cap(.3, .4, .1, color, true));
    EXPECT_EQ(map.cached_regions(), count);
    // A changed pixel in the same coarse tile but outside the cap is harmless.
    map.change_color_at(.9, 1.2);
    EXPECT_TRUE(map.color_within_cap(.3, .4, .1, color, true));
    map.set_material_at(.3, .4, SurfaceMaterial::vegetation);
    EXPECT_FALSE(map.color_within_cap(.3, .4, .1, color, true));
}

TEST(MapTest, IdenticalBluePixelsRetainDistinctMaterialsAcrossPngExports)
{
    UniformBiomePixelMap map;
    map.procedurally_generated = true;
    map.set_material_at(0.3, 0.4, SurfaceMaterial::vegetation);
    EXPECT_EQ(map.material_at(0.3, 0.4), SurfaceMaterial::vegetation);
    EXPECT_EQ(map.material_at(-0.3, -0.4), SurfaceMaterial::water);
    RGB3 color;
    EXPECT_FALSE(map.color_within_cap(0.3, 0.4, 0.1, color, true));
    const auto path = std::filesystem::temp_directory_path() / "alienorum_biome_export_test.png";
    ASSERT_TRUE(map.save_to_png(path.string()));
    Map loaded;
    ASSERT_TRUE(loaded.load_from_png(path.string()));
    EXPECT_TRUE(loaded.procedurally_generated);
    EXPECT_EQ(loaded.material_at(0.3, 0.4), SurfaceMaterial::vegetation);
    EXPECT_EQ(loaded.material_at(-0.3, -0.4), SurfaceMaterial::water);
    EXPECT_FALSE(loaded.color_within_cap(0.3, 0.4, 0.1, color, true));
    std::filesystem::remove(path);
    BiomePixelMap imported;
    EXPECT_EQ(imported.material_at(0.3, 0.4), SurfaceMaterial::unknown);
    Map empty;
    EXPECT_EQ(empty.material_at(0, 0), SurfaceMaterial::unknown);
}

TEST(MapTest, BiomeCapCertifiesAllPixelsAndRejectsAnInteriorColorChange)
{
    UniformBiomePixelMap map;
    RGB3 color;
    EXPECT_FALSE(map.color_within_cap(0.3, 0.4, 0.1, color));
    ASSERT_TRUE(map.color_within_cap(0.3, 0.4, 0.1, color, true));
    EXPECT_EQ(color.r, 20);
    EXPECT_EQ(color.g, 100);
    EXPECT_EQ(color.b, 160);
    map.change_color_at(0.3, 0.4);
    EXPECT_FALSE(map.color_within_cap(0.3, 0.4, 0.1, color, true));
}

TEST(MapTest, BiomeCapMatchesDisplacedColorsAcrossWorldsAndScales)
{
    BiomePixelMap map;
    int shortcuts = 0;
    for (unsigned int seed : {0u, 1u, 42u, 123456u})
    {
        SurfaceBiomes field(seed);
        for (double radius : {1000.0, 100000.0, 6371000.0})
        {
            for (double strength : {-3.0, 0.0, 1.0, 10.0})
            {
                const double angle = SurfaceBiomes::angular_bound(radius, strength);
                for (int i = 0; i < 5000; ++i)
                {
                    const double lat = -half_pi + _pi * (i + 0.5) / 5000;
                    const double lon = -3 * _pi + 6 * _pi * ((i * 997) % 5000) / 5000;
                    RGB3 color;
                    if (!map.color_within_cap(lat, lon, angle, color)) continue;
                    ++shortcuts;
                    const auto displaced = field.coordinates(radius, lat, lon, strength);
                    const RGB3 reference = map.color_at(displaced.first, displaced.second);
                    ASSERT_EQ(color.r, reference.r);
                    ASSERT_EQ(color.g, reference.g);
                    ASSERT_EQ(color.b, reference.b);
                }
            }
        }
    }
    EXPECT_GT(shortcuts, 100000);
}

class SkylineElevationMap : public Map
{
    public:
    SkylineElevationMap()
    {
        image_width = 4;
        image_height = 2;
        allocated = 8;
        lon_scale = image_width / (2.0 * _pi);
        lat_scale = image_height / _pi;
        bump_data = new double[allocated];
        for (unsigned long pixel = 0; pixel < allocated; ++pixel)
        {
            bump_data[pixel] = pixel * 100.0;
        }
    }
};

TEST(MapTest, SkylineElevationInterpolatesBetweenPixels)
{
    SkylineElevationMap map;
    EXPECT_NEAR(map.elevation_at_bilinear(_pi / 4.0, -3.0 * _pi / 4.0), 250.0, 1.0e-9);
    EXPECT_NEAR(map.elevation_at_bilinear(half_pi, 3.0 * _pi / 4.0), 150.0, 1.0e-9);
    const double delta = 1.0e-8;
    EXPECT_NEAR(map.elevation_at_bilinear(0.0, -half_pi - delta),
        map.elevation_at_bilinear(0.0, -half_pi + delta), 1.0e-5);
}

TEST(MapTest, SkylineElevationWrapsAndClamps)
{
    SkylineElevationMap map;
    const double delta = 1.0e-8;
    EXPECT_NEAR(map.elevation_at_bilinear(0.0, _pi - delta),
        map.elevation_at_bilinear(0.0, -_pi + delta), 1.0e-5);
    EXPECT_DOUBLE_EQ(map.elevation_at_bilinear(half_pi + 1.0, -_pi), 0.0);
    EXPECT_DOUBLE_EQ(map.elevation_at_bilinear(-half_pi - 1.0, -_pi), 400.0);
    Map empty;
    EXPECT_DOUBLE_EQ(empty.elevation_at_bilinear(0.0, 0.0), 0.0);
}

TEST(MapTest, PlanetRadiusAndBumpHeightEditsRescaleTheLoadedTerrain)
{
    Planet world;
    world.volumetric_mean_radius = 10000;
    world.bump_height = world.m_bump_scale = 800;
    world.bump_offset = 100;
    world.surf_map = new SkylineElevationMap();
    const auto elevation = [&]() { return world.surf_map->elevation_at_bilinear(_pi / 4, -3 * _pi / 4); };
    EXPECT_DOUBLE_EQ(elevation(), 250);
    const auto generation = world.surf_map->gen;
    world.set_explicit_radius(1000);
    EXPECT_DOUBLE_EQ(world.bump_height, 80);
    EXPECT_DOUBLE_EQ(world.bump_offset, 10);
    EXPECT_DOUBLE_EQ(elevation(), 25);
    EXPECT_NE(world.surf_map->gen, generation);
    world.set_bump_height(0);
    EXPECT_DOUBLE_EQ(elevation(), 10);
    world.set_bump_height(160);
    EXPECT_DOUBLE_EQ(elevation(), 40);
}

// =====================================================================
// Global / Helper Tests
// =====================================================================

TEST(CelestialHelperTest, UsesRockyMapEvaluation)
{
    EXPECT_TRUE(uses_rocky_map(rocky));
    EXPECT_TRUE(uses_rocky_map(icy));
    EXPECT_TRUE(uses_rocky_map(waterworld));
    EXPECT_TRUE(uses_rocky_map(lavaworld));

    // Counter-cases
    EXPECT_FALSE(uses_rocky_map(gas_giant));
    EXPECT_FALSE(uses_rocky_map(star));
    EXPECT_FALSE(uses_rocky_map(galaxy));
}

TEST(CelestialHelperTest, LimbAngleRemainsFiniteAtAndInsideTheSurface)
{
    Planet planet;
    planet.volumetric_mean_radius = 1000;
    for (double distance : {0.0, 999.0, 1000.0, 1000.001, 1200.0})
    {
        planet.tmprel = Point(0, 0, distance);
        EXPECT_TRUE(std::isfinite(planet.get_horizon_angle()));
        EXPECT_GE(planet.get_horizon_angle(), 0);
    }
}

// =====================================================================
// Atmosphere & AtmosphereComposition Tests
// =====================================================================

TEST(AtmosphereTest, CompositionEnforcesIntegrity)
{
    CelestialObject dummy;
    AtmosphereComposition comp(&dummy);

    // Set some ridiculous values
    comp.O2_portion = 1.5;
    comp.N2_portion = -0.5;

    // Assuming enforce_integrity() clamps values between 0.0 and 1.0
    // and normalizes the sum to 1.0
    comp.enforce_integrity();

    EXPECT_GE(comp.O2_portion, 0.0);
    EXPECT_GE(comp.N2_portion, 0.0);
    EXPECT_LE(comp.O2_portion, 1.0);

    // The total of all portions should equal 1.0
    double total = comp.H2_portion + comp.He_portion + comp.N2_portion +
                   comp.O2_portion + comp.CO2_portion; // ... include all
    EXPECT_NEAR(total, 1.0, 1e-5);
}

TEST(AtmosphereTest, ManagesCompositionPointer)
{
    CelestialObject dummy;
    Atmosphere atm(&dummy);

    EXPECT_EQ(atm.comp, nullptr); // Should start null

    AtmosphereComposition* ensured = atm.ensure_composition();
    ASSERT_NE(ensured, nullptr);
    EXPECT_EQ(atm.comp, ensured);
    EXPECT_EQ(ensured->cel, &dummy);

    // Ensure calling it again returns the same pointer and doesn't leak
    AtmosphereComposition* ensured_again = atm.ensure_composition();
    EXPECT_EQ(ensured, ensured_again);
}

// =====================================================================
// Orbit Tests
// =====================================================================

TEST(OrbitTest, OpenVersusClosedOrbits)
{
    Orbit closed_orbit;
    closed_orbit.eccentricity = 0.016; // Earth-like
    EXPECT_FALSE(closed_orbit.is_open());

    Orbit parabolic_orbit;
    parabolic_orbit.eccentricity = 1.0;
    EXPECT_TRUE(parabolic_orbit.is_open());

    Orbit hyperbolic_orbit;
    hyperbolic_orbit.eccentricity = 1.5; // Oumuamua style
    EXPECT_TRUE(hyperbolic_orbit.is_open());
}

// =====================================================================
// Map Tests
// =====================================================================

TEST(MapTest, GeneratedRingOpacityLeavesTheInnerGapTransparent)
{
    Planet world;
    world.type = gas_giant;
    world.rnd_seed = 1234;
    world.ring_map = new Map(&world);
    world.ringx_map = new Map(&world);
    world.ring_map->generate_ring_map(&world, 1024, .5, .8, world.ringx_map);
    ASSERT_TRUE(world.ringx_map->is_complete());
    EXPECT_EQ(world.ringx_map->color_at(0, -half_pi).g, 255);
    EXPECT_LT(world.ringx_map->color_at(0, half_pi).g, 255);
}

TEST(MapTest, GenerationCounterTracksUpdates)
{
    Map m;
    EXPECT_EQ(m.gen, 0); // Reserved for "untouched"

    m.touch_gen();
    unsigned int first_gen = m.gen;
    EXPECT_NE(first_gen, 0);

    m.touch_gen();
    EXPECT_NE(m.gen, first_gen); // Must increment/change
}

TEST(MapTest, DataPresenceFlags)
{
    Map m;
    // Before loading anything
    EXPECT_FALSE(m.has_bump_data());
    EXPECT_FALSE(m.has_rgb_data());
    EXPECT_EQ(m.get_width(), 0);
    EXPECT_EQ(m.get_height(), 0);
}

// =====================================================================
// CelestialObject Tests
// =====================================================================

TEST(CelestialObjectTest, DefaultInitialization)
{
    CelestialObject cel;

    EXPECT_EQ(cel.seqno, -1);
    EXPECT_FALSE(cel.deleted);
    EXPECT_EQ(cel.type, star);
    EXPECT_EQ(cel.typeclass(), class_unknown);

    // Pointers should be null
    EXPECT_EQ(cel.surf_map, nullptr);
    EXPECT_EQ(cel.cloud_map, nullptr);
    EXPECT_EQ(cel.orbit, nullptr);
    EXPECT_EQ(cel.cenobj, nullptr);
    EXPECT_FALSE(cel.transparent_clouds);
}

TEST(CelestialObjectTest, TidalLockingEvaluation)
{
    CelestialObject star;
    CelestialObject planet;
    Orbit planet_orbit;

    // Link them
    planet.orbit = &planet_orbit;
    planet_orbit.center = &star;

    // Case 1: Perfectly tidally locked
    planet_orbit.period = 3600.0;
    planet.sidereal_rotational_period = 3600.0;
    EXPECT_TRUE(planet.is_tidal_locked());

    // Case 2: Within 1% tolerance (from the inline header logic)
    planet.sidereal_rotational_period = 3630.0; // ~0.8% diff
    EXPECT_TRUE(planet.is_tidal_locked());

    // Case 3: Not tidally locked (Earth-like, fast rotation relative to orbit)
    planet.sidereal_rotational_period = 100.0;
    EXPECT_FALSE(planet.is_tidal_locked());

    // Case 4: No orbit (Rogue planet or Star)
    planet.orbit = nullptr;
    EXPECT_FALSE(planet.is_tidal_locked());
}

TEST(CelestialObjectTest, LocalSolarTimeReturnsNegativeWithoutLightCenter)
{
    Star a_star;
    EXPECT_LT(a_star.local_solar_time(0.0), 0.0);

    Planet rogue_planet;
    rogue_planet.type = rocky;
    EXPECT_LT(rogue_planet.local_solar_time(0.0), 0.0);
}

TEST(CelestialObjectTest, LocalSolarTimeCalculatesCorrectHours)
{
    Star host_star;
    host_star.location.local_position = Point(0, 0, 0);

    Planet planet;
    planet.type = rocky;
    planet.location.local_position = Point(AU, 0, 0);
    planet.location.equatorial_plane.a = 0;
    planet.sidereal_rotational_period = oneday;

    planet.orbit = new Orbit();
    planet.orbit->center = &host_star;

    Point star_rel = Point(0, 0, 0) - Point(AU, 0, 0);
    Point star_body = rotate3D(star_rel, center, yaxis, planet.timeofday());
    double subsolar_lon = find_angle(star_body.z, -star_body.x);

    double noon_time = planet.local_solar_time(subsolar_lon);
    EXPECT_NEAR(noon_time, _pi, 1e-6);

    double midnight_time = planet.local_solar_time(subsolar_lon + _pi);
    EXPECT_NEAR(midnight_time, 0.0, 1e-6);

    double sunset_time = planet.local_solar_time(subsolar_lon + half_pi);
    EXPECT_NEAR(sunset_time, 1.5 * _pi, 1e-6);

    double sunrise_time = planet.local_solar_time(subsolar_lon - half_pi);
    EXPECT_NEAR(sunrise_time, 0.5 * _pi, 1e-6);
}

TEST(CelestialObjectTest, DensityCalculation)
{
    CelestialObject cel;
    // Set to roughly Earth mass and radius (in grams and meters per your header)
    cel.mass = 5.972e27;
    cel.volumetric_mean_radius = 6.371e6;

    // Density should be roughly 5514 kg/m^3
    // Note: You will have to check if your density() function returns kg/m^3 or g/cm^3
    double calculated_density = cel.density();
    EXPECT_GT(calculated_density, 0.0);
}

TEST(CelestialObjectTest, JsonSerializationRoundTrip)
{
    CelestialObject original;
    original.mass = 1.989e33; // Solar mass in grams
    original.temperature = 5778;
    original.type = gas_giant;
    original.user_added = true;
    original.transparent_clouds = true;

    json j = original.to_json();

    CelestialObject restored;
    bool success = restored.from_json(j);

    EXPECT_TRUE(success);
    EXPECT_DOUBLE_EQ(restored.mass, 1.989e33);
    EXPECT_EQ(restored.type, gas_giant);
    EXPECT_TRUE(restored.user_added);
    EXPECT_TRUE(restored.transparent_clouds);

    EXPECT_DOUBLE_EQ(restored.temperature, 5778);

    // Zero is not a temperature but the absence of one -- it is what tells
    // Star::estimate_temperature() and Planet::equilibrium_temperature() to work one out instead
    // of returning what they are holding -- so a body that has none writes no key at all rather
    // than writing a zero, and reading a file without one leaves the derivations to it.
    CelestialObject no_temperature;
    no_temperature.mass = 1.989e33;
    json jnt = no_temperature.to_json();
    EXPECT_FALSE(jnt.contains("temperature"));

    CelestialObject from_older_file;
    from_older_file.temperature = 1234;             // whatever it happened to be holding
    EXPECT_TRUE(from_older_file.from_json(jnt));
    EXPECT_DOUBLE_EQ(from_older_file.temperature, 1234);
}

TEST(CelestialObjectTest, TransparentCloudsCatalogParsing)
{
    std::ifstream ifs("catalogs/planets.json");
    ASSERT_TRUE(ifs.is_open());
    json j;
    ifs >> j;

    bool found_earth = false;
    bool found_mars = false;
    bool found_venus = false;

    for (const auto& item : j)
    {
        if (item.contains("BODYNAME"))
        {
            std::string name = item["BODYNAME"];
            if (name == "Earth")
            {
                found_earth = true;
                EXPECT_TRUE(item.contains("TransparentClouds"));
                EXPECT_TRUE(item["TransparentClouds"].get<bool>());
            }
            else if (name == "Mars")
            {
                found_mars = true;
                EXPECT_TRUE(item.contains("TransparentClouds"));
                EXPECT_TRUE(item["TransparentClouds"].get<bool>());
            }
            else if (name == "Venus")
            {
                found_venus = true;
                EXPECT_FALSE(item.contains("TransparentClouds") && item["TransparentClouds"].get<bool>());
            }
        }
    }

    EXPECT_TRUE(found_earth);
    EXPECT_TRUE(found_mars);
    EXPECT_TRUE(found_venus);
}

TEST(CelestialHelperTest, EarthCloudsRateLimiting)
{
    std::string test_ts = "maps/Earth_clouds.timestamp";
    std::string test_file = "maps/Earth_clouds.jpg";

    if (file_exists(test_file.c_str()))
    {
        std::ofstream ofs(test_ts);
        ofs << std::time(nullptr) << std::endl;
        ofs.close();

        std::string cloud_url;
        std::ifstream ifs("catalogs/planets.json");
        if (ifs.is_open())
        {
            json j;
            ifs >> j;
            for (const auto& item : j)
            {
                if (item.value("BODYNAME", "") == "Earth" && item.contains("CloudMap"))
                {
                    cloud_url = item["CloudMap"].get<std::string>();
                    break;
                }
            }
        }
        if (cloud_url.empty())
            cloud_url = "https://clouds.matteason.co.uk/images/1024x512/clouds.jpg";

        bool attempted = check_and_download_earth_clouds(cloud_url, test_file);
        EXPECT_FALSE(attempted);
    }
}

TEST(CelestialHelperTest, CloudsRateLimitingGeneralization)
{
    std::string test_ts = "maps/Mars_clouds.timestamp";
    std::string test_file = "maps/Mars_clouds.png";

    std::ofstream ofs_file(test_file);
    ofs_file << "dummy" << std::endl;
    ofs_file.close();

    std::ofstream ofs_ts(test_ts);
    ofs_ts << std::time(nullptr) << std::endl;
    ofs_ts.close();

    bool attempted = check_and_download_clouds("http://example.com/mars_clouds.png", test_file);
    EXPECT_FALSE(attempted);

    std::remove(test_file.c_str());
    std::remove(test_ts.c_str());
}

TEST(CelestialHelperTest, CloudCooldownSurvivesMissingImageAndFutureClock)
{
    const std::string path = "maps/cloud_cooldown_test.jpg";
    const std::string stamp = "maps/cloud_cooldown_test.timestamp";
    std::remove(path.c_str());
    for (const auto offset : {0, 3 * 3600 - 60, -3600})
    {
        std::ofstream output(stamp);
        output << std::time(nullptr) - offset << std::endl;
        output.close();
        EXPECT_FALSE(check_and_download_clouds("invalid://cloud-cooldown-test", path));
        EXPECT_FALSE(file_exists(path.c_str()));
        EXPECT_FALSE(file_exists("maps/cloud_cooldown_test.attempt"));
    }
    std::remove(stamp.c_str());
}

TEST(CelestialHelperTest, CloudAttemptCooldownSurvivesMissingImage)
{
    const std::string path = "maps/cloud_attempt_test.jpg";
    const std::string stamp = "maps/cloud_attempt_test.attempt";
    std::remove(path.c_str());
    std::ofstream output(stamp);
    output << std::time(nullptr) << std::endl;
    output.close();
    const auto modified = std::filesystem::last_write_time(stamp);
    EXPECT_FALSE(check_and_download_clouds("invalid://cloud-attempt-test", path));
    EXPECT_EQ(std::filesystem::last_write_time(stamp), modified);
    std::remove(stamp.c_str());
}

TEST(CelestialObjectTest, MergedMapFallbackAndSelection)
{
    EXPECT_TRUE(show_clouds);

    Map surf;
    Map opaque_clouds;
    Map incomplete_clouds;
    CelestialObject cel;
    cel.type = rocky;
    cel.transparent_clouds = false;

    cel.surf_map = &surf;
    cel.cloud_map = &opaque_clouds;
    EXPECT_EQ(cel.get_day_map(), &opaque_clouds);

    // When clouds are hidden, surface map is preferred over cloud map
    show_clouds = false;
    EXPECT_EQ(cel.get_day_map(), &surf);

    show_clouds = true;
    cel.cloud_map = nullptr;
    EXPECT_EQ(cel.get_day_map(), &surf);

    cel.surf_map = nullptr;
    EXPECT_EQ(cel.get_day_map(), nullptr);

    // Incomplete cloud map fallback: uses surf_map when cloud_map is not complete
    cel.surf_map = &surf;
    cel.cloud_map = &incomplete_clouds;
    cel.transparent_clouds = true;
    EXPECT_FALSE(incomplete_clouds.is_complete());
    EXPECT_EQ(cel.get_day_map(), &surf);
    EXPECT_EQ(cel.get_night_map(), nullptr);
    cel.surf_map = nullptr;
    cel.cloud_map = nullptr;
}

// =====================================================================
// Math Implementations
// =====================================================================

TEST(CelestialMathTest, DistanceFromMagnitudes)
{
    // The sun at 10 parsecs has apparent mag == absolute mag
    double dist = CelestialObject::distance_from_magnitudes(4.83, 4.83);
    
    // Result should be exactly 10 parsecs
    // Adjust "parsec * 10" below if your 'parsec' constant is scoped differently
    EXPECT_NEAR(dist, parsec * 10.0, 1.0);

    // Sirius: Apparent -1.46, Absolute 1.43
    // Distance modulus m - M = -2.89. Distance should be ~2.64 parsecs.
    double dist_sirius = CelestialObject::distance_from_magnitudes(-1.46, 1.43);
    EXPECT_NEAR(dist_sirius, parsec * 2.642, parsec * 0.01);
}

TEST(CelestialMathTest, DensityCalculation)
{
    CelestialObject earth;
    
    // Set to Earth's mass in grams and radius in meters
    earth.mass = 5.9722e27;
    earth.volumetric_mean_radius = 6.371e6; 
    
    double actual_density = earth.density();
    
    // Earth's average density is roughly 5.514 g/cm^3
    EXPECT_NEAR(actual_density, 5.514, 0.05);

    // Edge case: zero radius or mass
    earth.volumetric_mean_radius = 0;
    EXPECT_DOUBLE_EQ(earth.density(), 0.0);
}

TEST(CelestialMathTest, HillSphereRadius)
{
    CelestialObject sun;
    sun.mass = 1.989e33; // grams

    CelestialObject earth;
    earth.mass = 5.9722e27; // grams
    
    Orbit earth_orbit;
    earth_orbit.center = &sun;
    earth_orbit.semimajor_axis = 1.496e11; // 1 AU in meters
    earth_orbit.eccentricity = 0.0167;     // Earth eccentricity

    earth.orbit = &earth_orbit;

    double hill_radius = earth.Hill_sphere_radius();
    
    // Earth's Hill sphere is roughly 1.47 million km (1.496e9 m from the semimajor axis), and
    // the formula takes it at periapsis, a(1-e), which trims it to 1.4714e9 -- not to 1.44e9.
    EXPECT_NEAR(hill_radius, 1.4714e9, 1e7);
    
    // Edge case: Unbound orbit
    earth_orbit.eccentricity = 1.5;
    EXPECT_DOUBLE_EQ(earth.Hill_sphere_radius(), 0.0);
}

TEST(CelestialMathTest, RocheLimit)
{
    CelestialObject earth;
    earth.mass = 5.9722e27; // grams
    earth.volumetric_mean_radius = 6.371e6; // meters
    
    // Using a fluid satellite (e.g., a waterworld)
    CelestialObject fluid_moon;
    fluid_moon.mass = 7.342e25; // Moon mass in grams
    fluid_moon.volumetric_mean_radius = 1.737e6; // Moon radius in meters
    fluid_moon.type = waterworld; 
    
    double roche_fluid = earth.Roche_limit(&fluid_moon);
    
    // Fluid Roche limit for Earth-Moon densities is roughly 18,000 km (1.8e7 meters)
    EXPECT_NEAR(roche_fluid, 1.83e7, 1e6);
    
    // Using a rigid satellite (e.g., rocky)
    CelestialObject rigid_moon;
    rigid_moon.mass = 7.342e25; 
    rigid_moon.volumetric_mean_radius = 1.737e6;
    rigid_moon.type = rocky;
    
    double roche_rigid = earth.Roche_limit(&rigid_moon);
    
    // Rigid Roche limit should be significantly smaller (constant is ~1.26 vs ~2.44)
    EXPECT_LT(roche_rigid, roche_fluid);
    
    // Null orbiter defaults to rigid lunar density
    double roche_null = earth.Roche_limit(nullptr);
    EXPECT_GT(roche_null, 0.0);
}

TEST(CelestialMathTest, EstimateSurfaceGravity)
{
    CelestialObject earth;
    // Set to exactly 1 Earth mass and 1 Earth radius
    // Modify earth_mass and earth_radius below to match your actual variables
    earth.mass = earth_mass; 
    earth.volumetric_mean_radius = earth_radius;
    
    double gravity = earth.estimate_surface_gravity();
    
    // Should be exactly 1.0 Gs
    EXPECT_DOUBLE_EQ(gravity, 1.0);
    
    // Planet with 2x mass and same radius should have 2.0 Gs
    CelestialObject heavy_planet;
    heavy_planet.mass = earth_mass * 2.0;
    heavy_planet.volumetric_mean_radius = earth_radius;
    
    EXPECT_DOUBLE_EQ(heavy_planet.estimate_surface_gravity(), 2.0);
}

// =====================================================================
// Global Arrays & Indices Fixture
// =====================================================================

class CelestialGlobalsTest : public ::testing::Test
{
    protected:
    void SetUp() override
    {
        // This runs before EVERY test. main() (alienorum.cpp) is what normally allocates cels,
        // and no test binary has one, so append_cel() would write through a null pointer.
        if (!cels) cels = new CelestialObject*[MAX_CELOBJS];
        memset(cels, 0, MAX_CELOBJS*sizeof(CelestialObject*));
        ncelobjs = 0;
        first_sat = -1;

        // Clear the STL containers so tests don't pollute each other. set_center_objects() gives
        // first_letter_index 36 buckets -- ten digits and twenty-six letters, case folded -- and
        // is the only thing that fills it; see AppendCel_UpdatesFirstLetterIndex below.
        first_letter_index.clear();
        first_letter_index.resize(36);

        constellation_index.clear();
    }

    void TearDown() override
    {
        // This runs after EVERY test. append_cel() does not take ownership -- it only records the
        // pointer -- so each test deletes what it allocated, and we drop the dangling entries here
        // so the next test starts on an empty array.
        memset(cels, 0, MAX_CELOBJS*sizeof(CelestialObject*));
        ncelobjs = 0;
        first_sat = -1;
    }
};

// =====================================================================
// append_cel() Logic Tests
// =====================================================================

// Note the use of TEST_F instead of TEST to tie it to the fixture
TEST_F(CelestialGlobalsTest, AppendCel_AssignsSeqno)
{
    CelestialObject* obj = new CelestialObject();
    
    // Assuming seqno starts at -1 per the header
    EXPECT_EQ(obj->seqno, -1);
    
    bool success = append_cel(obj);
    
    EXPECT_TRUE(success);
    
    // append_cel should assign the object its index in the cels array
    EXPECT_GE(obj->seqno, 0);
    EXPECT_EQ(cels[obj->seqno], obj);
    
    delete obj;
}

TEST_F(CelestialGlobalsTest, AppendCel_UpdatesFirstLetterIndex)
{
    CelestialObject* obj = new CelestialObject();
    
    // Set a predictable name
    strcpy(obj->name, "Earth");
    obj->namelen = 0;
    
    append_cel(obj);
    
    // The name indices are NOT append_cel()'s doing: set_center_objects() (housekeeping.cpp)
    // rebuilds first_letter_index from scratch over the whole array once loading has settled,
    // because it also has to skip deleted objects and the HD numbers that already have a catalog
    // of their own. append_cel() is only responsible for the array itself and the object's name,
    // which it copies to origname so a later rename can still be traced back.
    EXPECT_TRUE(first_letter_index[(int)'E' - 'A' + 10].empty());
    EXPECT_EQ(obj->origname, std::string("Earth"));
    EXPECT_EQ(cels[obj->seqno], obj);
    
    delete obj;
}

TEST_F(CelestialGlobalsTest, AppendCel_UpdatesConstellationIndex)
{
    // Assuming constellation_index maps standard 3-letter IAU codes
    CelestialObject* star = new CelestialObject();
    
    // Set whatever properties append_cel looks for to 
    // identify the constellation. For example, if it uses a Star object:
    // Star* star = new Star();
    // strcpy(star->constellation, "Ori");
    
    // For a generic CelestialObject, maybe you map by a string property if one exists:
    // This relies heavily on your cpp implementation!
    
    bool success = append_cel(star);
    EXPECT_TRUE(success);
    
    // As above, the constellation map is built by set_center_objects() and only for objects
    // that are Stars carrying a constellation, so a bare CelestialObject leaves it empty.
    EXPECT_TRUE(constellation_index.empty());
    
    delete star;
}

TEST_F(CelestialGlobalsTest, AppendCel_HandlesFullCapacity)
{
    // The limit is MAX_CELOBJS and append_cel() stops one short of it, so that cels[ncelobjs] is
    // always a null terminator for the many loops that walk the array until they find one. Filling
    // half a million slots with real objects would take a while and most of a gigabyte, so the
    // count is moved instead: everything append_cel() checks is in ncelobjs.
    CelestialObject* fits = new CelestialObject();
    ncelobjs = MAX_CELOBJS - 2;
    EXPECT_TRUE(append_cel(fits));
    EXPECT_EQ(fits->seqno, MAX_CELOBJS - 2);
    EXPECT_EQ(cels[MAX_CELOBJS - 2], fits);
    EXPECT_EQ(cels[MAX_CELOBJS - 1], nullptr) << "the terminator has to stay inside the array";

    // And the next one is refused rather than written past the end.
    CelestialObject* one_too_many = new CelestialObject();
    EXPECT_FALSE(append_cel(one_too_many));
    EXPECT_EQ(one_too_many->seqno, -1) << "a refused object should not think it was added";

    delete fits;
    delete one_too_many;
}

// =====================================================================
// Orbit: the two computations that are each other's inverse
// =====================================================================

TEST(OrbitTest, PeriodAndSemimajorAxisAreInverses)
{
    CelestialObject sun;
    sun.mass = solar_mass;
    sun.type = star;

    Orbit orbit;
    orbit.center = &sun;
    orbit.semimajor_axis = AU;
    orbit.compute_period();

    // Kepler's third law, in the units the program keeps: one AU around one solar mass is a year.
    EXPECT_NEAR(orbit.period, oneyear, oneyear * 0.001);

    // And back again.
    double remembered = orbit.semimajor_axis;
    orbit.semimajor_axis = 0;
    orbit.compute_semimajor_axis();
    EXPECT_NEAR(orbit.semimajor_axis, remembered, remembered * 1e-9);

    // Four times the distance is eight times the period.
    orbit.semimajor_axis = 4 * AU;
    orbit.compute_period();
    EXPECT_NEAR(orbit.period, 8 * oneyear, oneyear * 0.01);
}

TEST(OrbitTest, AnOpenOrbitHasNoPeriod)
{
    CelestialObject sun;
    sun.mass = solar_mass;
    sun.type = star;

    Orbit orbit;
    orbit.center = &sun;
    orbit.semimajor_axis = AU;
    orbit.eccentricity = 1.5;                   // hyperbolic
    orbit.period = 12345;
    orbit.compute_period();
    EXPECT_DOUBLE_EQ(orbit.period, 0) << "it never comes back, so there is nothing to time";
}

TEST(OrbitTest, WithoutACenterNothingIsComputed)
{
    Orbit orphan;
    orphan.semimajor_axis = AU;
    orphan.period = 0;
    orphan.compute_period();
    EXPECT_DOUBLE_EQ(orphan.period, 0);         // and no dereference of the null center
}

TEST(OrbitTest, JsonRoundTripKeepsTheAngles)
{
    // The file states angles in degrees and the program keeps them in radians, so every one of
    // these crosses a conversion on the way out and another on the way back.
    Orbit original;
    original.semimajor_axis = 2.5 * AU;
    original.eccentricity = 0.42;
    original.inclination = 0.3;
    original.ascending_node = 1.1;
    original.arg_periapsis = 2.2;
    original.mean_anomaly = 3.3;
    original.period = 4 * oneyear;
    original.epoch = 2451545.0;

    json j = original.to_json();
    Orbit restored;
    EXPECT_TRUE(restored.from_json(j));

    EXPECT_NEAR(restored.semimajor_axis, 2.5 * AU, 1);
    EXPECT_NEAR(restored.eccentricity, 0.42, 1e-12);
    EXPECT_NEAR(restored.inclination, 0.3, 1e-12);
    EXPECT_NEAR(restored.ascending_node, 1.1, 1e-12);
    EXPECT_NEAR(restored.arg_periapsis, 2.2, 1e-12);
    EXPECT_NEAR(restored.mean_anomaly, 3.3, 1e-12);
    EXPECT_NEAR(restored.period, 4 * oneyear, 1);
    EXPECT_DOUBLE_EQ(restored.epoch, 2451545.0);

    // Written in degrees, not radians -- a reader outside this program has to be able to make
    // sense of the file.
    EXPECT_NEAR(j["inclination"].get<double>(), 0.3 * fiftyseven, 1e-9);
}

// =====================================================================
// Right ascension and declination, as text
// =====================================================================

TEST(CoordinateTextTest, RightAscensionRoundTrip)
{
    CelestialObject cel;

    // Vega: 18h 36m 56.3s.
    cel.RA_from_hms("18:36:56.3");
    EXPECT_NEAR(cel.right_ascension, (18 + 36/60.0 + 56.3/3600.0) * 15 * fiftyseventh, 1e-9);
    EXPECT_EQ(cel.RA_as_hms(0), "18:36:56.3");

    // Zero pads to two digits in each field rather than printing "0:0:0.0".
    cel.RA_from_hms("00:00:00.0");
    EXPECT_DOUBLE_EQ(cel.right_ascension, 0);
    EXPECT_EQ(cel.RA_as_hms(0), "00:00:00.0");

    // A single digit in the seconds field keeps its leading zero on the way out.
    cel.RA_from_hms("05:06:07.0");
    EXPECT_EQ(cel.RA_as_hms(0), "05:06:07.0");

    // Seconds that round up to a full minute carry, rather than printing "05:06:60.0".
    cel.right_ascension = (5 + 6/60.0 + 59.97/3600.0) * 15 * fiftyseventh;
    EXPECT_EQ(cel.RA_as_hms(0), "05:07:00.0");
}

TEST(CoordinateTextTest, DeclinationRoundTrip)
{
    CelestialObject cel;

    // Vega: +38d 47' 01". The seconds are rounded on the way out, not truncated -- truncating
    // cost a second every time a coordinate was displayed, and the object editor reads back what
    // it displays, so a body edited a few times walked steadily south.
    cel.Decl_from_degms("+38:47:01");
    EXPECT_NEAR(cel.declination, (38 + 47/60.0 + 1/3600.0) * fiftyseventh, 1e-9);
    EXPECT_EQ(cel.Decl_as_degms(), "+38:47:01");

    // Rounding that fills the seconds field carries into the minutes rather than printing ":60".
    cel.declination = (38 + 47/60.0 + 59.7/3600.0) * fiftyseventh;
    EXPECT_EQ(cel.Decl_as_degms(), "+38:48:00");
    cel.declination = (38 + 59/60.0 + 59.7/3600.0) * fiftyseventh;
    EXPECT_EQ(cel.Decl_as_degms(), "+39:00:00");

    // South of the equator, where the sign is the whole difference.
    cel.Decl_from_degms("-16:42:58");
    EXPECT_LT(cel.declination, 0);
    EXPECT_NEAR(cel.declination, -(16 + 42/60.0 + 58/3600.0) * fiftyseventh, 1e-9);
    EXPECT_EQ(cel.Decl_as_degms(), "-16:42:58");

    // A northern declination is often typed without its plus, and used to be read with an
    // uninitialized sign -- so it came out north or south depending on the stack.
    cel.Decl_from_degms("38:47:01");
    EXPECT_GT(cel.declination, 0);

    // Nothing at all is zero, not garbage.
    cel.Decl_from_degms("");
    EXPECT_DOUBLE_EQ(cel.declination, 0);
    cel.RA_from_hms("");
    EXPECT_DOUBLE_EQ(cel.right_ascension, 0);
}

// =====================================================================
// Where an orbit puts a body
// =====================================================================

TEST(OrbitLocationTest, ACircularOrbitComesBackToWhereItStarted)
{
    // update_orbit_location() is what every moving body's position goes through, and it is
    // exercised here through Planet::update_location(), which is how the program calls it.
    CelestialObject sun;
    sun.mass = solar_mass;
    sun.type = star;
    sun.location.local_position = Point(0, 0, 0);

    Planet world;
    world.mass = earth_mass;
    world.volumetric_mean_radius = earth_radius;
    world.type = rocky;
    world.orbit = new Orbit();
    world.orbit->center = &sun;
    world.orbit->semimajor_axis = AU;
    world.orbit->eccentricity = 0;
    world.orbit->mean_anomaly = 0;
    world.orbit->epoch = J2000;
    world.orbit->compute_period(world.mass);
    double period = world.orbit->period;

    world.update_location(J2000_TIME_T);
    Point at_epoch = world.location.local_position;

    // A circle of one AU: that is how far from the star it is, whenever you look.
    EXPECT_NEAR(at_epoch.magnitude(), AU, AU * 1e-6);

    world.update_location(J2000_TIME_T + period/4);
    Point quarter = world.location.local_position;
    EXPECT_NEAR(quarter.magnitude(), AU, AU * 1e-6);
    EXPECT_NEAR(at_epoch.distance_to(quarter), AU * std::sqrt(2.0), AU * 1e-3)
        << "a quarter of the way round a circle is a right angle";

    world.update_location(J2000_TIME_T + period/2);
    EXPECT_NEAR(at_epoch.distance_to(world.location.local_position), 2 * AU, AU * 1e-3)
        << "half way round is the other side";

    world.update_location(J2000_TIME_T + period);
    EXPECT_NEAR(at_epoch.distance_to(world.location.local_position), 0, AU * 1e-3)
        << "a whole period later it is back where it began";
}

TEST(OrbitLocationTest, VisualBinaryUsesEastOfNorthAndRecedesAtTheAscendingNode)
{
    Star primary;
    primary.location.system_center = Point(0, 0, 10 * parsec);
    Star companion;
    companion.volumetric_mean_radius = solar_radius;
    companion.lock_system_plane = true;
    companion.orbit = new Orbit();
    Orbit& orbit = *companion.orbit;
    orbit.center = &primary;
    orbit.semimajor_axis = AU;
    orbit.period = oneyear;
    orbit.epoch = J2000;
    orbit.heliocentric_inclination = _pi / 2;
    orbit.heliocentric_node = _pi / 2;

    companion.update_location(J2000_TIME_T);
    EXPECT_LT((companion.location.local_position - Point(-AU, 0, 0)).magnitude(), AU * 1e-8);
    companion.update_location(J2000_TIME_T + oneyear / 4);
    EXPECT_LT((companion.location.local_position - Point(0, 0, AU)).magnitude(), AU * 1e-6);

    companion.known_poles = true;
    orbit.heliocentric_inclination = orbit.heliocentric_node = 0;
    companion.update_location(J2000_TIME_T);
    EXPECT_LT((companion.location.local_position - Point(0, AU, 0)).magnitude(), AU * 1e-8);
}

TEST(OrbitLocationTest, AnEccentricOrbitIsNearestAtPeriapsis)
{
    CelestialObject sun;
    sun.mass = solar_mass;
    sun.type = star;

    Planet world;
    world.mass = earth_mass;
    world.type = rocky;
    world.orbit = new Orbit();
    world.orbit->center = &sun;
    world.orbit->semimajor_axis = AU;
    world.orbit->eccentricity = 0.5;
    world.orbit->mean_anomaly = 0;                  // at periapsis at the epoch
    world.orbit->epoch = J2000;
    world.orbit->compute_period(world.mass);

    world.update_location(J2000_TIME_T);
    double at_periapsis = world.location.local_position.magnitude();
    EXPECT_NEAR(at_periapsis, AU * 0.5, AU * 1e-3);         // a(1-e)

    world.update_location(J2000_TIME_T + world.orbit->period/2);
    double at_apoapsis = world.location.local_position.magnitude();
    EXPECT_NEAR(at_apoapsis, AU * 1.5, AU * 1e-3);          // a(1+e)

    EXPECT_GT(at_apoapsis, at_periapsis);
}

TEST(OrbitLocationTest, SecularPolePrecessionUsesTheEquatorialEpoch)
{
    Star sun;
    sun.mass = solar_mass;
    Planet world;
    world.epoch = 2451545.0;
    world.equinox = .6;
    world.obliquity = .3;
    world.precession = .02 / oneday;
    world.orbit = new Orbit();
    world.orbit->center = &sun;
    world.orbit->semimajor_axis = AU;
    world.orbit->period = 365.25 * oneday;
    const double date = J2000_TIME_T + 2.5 * oneday;

    for (const double orbit_epoch : {2451545.0, 2451500.0})
    {
        world.orbit->epoch = orbit_epoch;
        world.update_location(date);
        EXPECT_NEAR(world.equinox_eff, .56, 1e-12);
    }
}

TEST(OrbitLocationTest, ABodyWithNoCenterStaysPut)
{
    Planet rogue;
    rogue.mass = earth_mass;
    rogue.type = rocky;
    rogue.location.local_position = Point(1, 2, 3);

    rogue.update_location(J2000_TIME_T);                    // no orbit at all
    EXPECT_DOUBLE_EQ(rogue.location.local_position.x, 1);

    rogue.orbit = new Orbit();                              // an orbit, but around nothing
    rogue.update_location(J2000_TIME_T);
    EXPECT_DOUBLE_EQ(rogue.location.local_position.x, 1);
}

// =====================================================================
// Map
// =====================================================================

TEST(MapTest, AnEmptyMapAnswersSafely)
{
    // Every accessor has to survive being asked before a loader or generator has established the
    // geometry: a Map with no pixels is what a body has until its textures are made, and the
    // drawing code asks anyway.
    Map m;
    EXPECT_EQ(m.get_width(), 0);
    EXPECT_EQ(m.get_height(), 0);
    EXPECT_FALSE(m.has_rgb_data());
    EXPECT_FALSE(m.has_bump_data());

    // No pixel to point at, so nothing is read from beyond the end. White is the deliberate
    // answer for a map that is not ready -- it multiplies through the body's own color and
    // leaves it as it is, where a black would blot the body out while its textures are building.
    EXPECT_DOUBLE_EQ(m.elevation_at(0.5, 1.0), 0);
    RGB3 c = m.color_at(0.5, 1.0);
    EXPECT_EQ(c.r, 255);
    EXPECT_EQ(c.g, 255);
    EXPECT_EQ(c.b, 255);

    // Including at the poles and the date line, where the index arithmetic wraps.
    EXPECT_DOUBLE_EQ(m.elevation_at(_pi/2, 0), 0);
    EXPECT_DOUBLE_EQ(m.elevation_at(-_pi/2, 0), 0);
    EXPECT_DOUBLE_EQ(m.elevation_at(0, _pi), 0);
    EXPECT_DOUBLE_EQ(m.elevation_at(0, -_pi), 0);
}

TEST(MapTest, ExportsNothingFromAnEmptyMap)
{
    // gputex asks for the pixels in bulk; from a map with none, it must get zeros rather than a
    // read past the end of a null array.
    Map m;
    unsigned char rgba[16];
    float bump[4];
    memset(rgba, 0xAB, sizeof(rgba));
    memset(bump, 0xAB, sizeof(bump));

    m.export_rgba(rgba);
    m.export_bump(bump);

    // Nothing was written, because there is nothing to write; the point is that it did not crash
    // and did not read from a null channel array.
    SUCCEED();
}

TEST(MapTest, GenerationStampsAreNeverReusedAndNeverZero)
{
    // gputex.h tells a stale texture from a current one by this number alone, so two maps must
    // never share one and it must never come back to the value that means "never touched".
    Map a, b;
    EXPECT_EQ(a.gen, 0);
    EXPECT_EQ(b.gen, 0);

    a.touch_gen();
    b.touch_gen();
    EXPECT_NE(a.gen, 0);
    EXPECT_NE(b.gen, 0);
    EXPECT_NE(a.gen, b.gen);

    unsigned int previous = b.gen;
    for (int i = 0; i < 100; i++)
    {
        b.touch_gen();
        EXPECT_NE(b.gen, 0);
        EXPECT_NE(b.gen, previous);
        EXPECT_NE(b.gen, a.gen);
        previous = b.gen;
    }
}

TEST(MapTest, GrayscaleBumpMapsApplyTheDatumInsideTheScale)
{
    const std::string path = "maps/Earth_bump.png";
    if (!std::filesystem::exists(path)) GTEST_SKIP() << "Earth bump image is absent";
    Map map;
    ASSERT_TRUE(map.load_from_png(path));
    const double lat = 25 * fiftyseventh, lon = 0;
    const RGB3 pixel = map.color_at(lat, lon);
    ASSERT_TRUE(map.load_from_png(path, true, 20000));
    EXPECT_NEAR(map.elevation_at(lat, lon), 20000 * (pixel.r / 255.0 - 0.5), 1e-8);
}

class PngExportMap : public Map
{
    public:
    explicit PngExportMap(bool relief = false)
    {
        image_width = image_height = 2;
        allocated = 4;
        lat_scale = image_height / _pi;
        lon_scale = image_width / (2 * _pi);
        red_data = new unsigned char[4]{10, 10, 10, 10};
        green_data = new unsigned char[4]{20, 20, 20, 20};
        blue_data = new unsigned char[4]{30, 30, 30, 30};
        if (relief) bump_data = new double[4]{7, 7, 7, 7};
    }
};

TEST(MapTest, RepeatedPngExportsRetainPixelsAndReleaseTemporaryStorage)
{
    const auto path = std::filesystem::temp_directory_path() / "alienorum_png_export_test.png";
    PngExportMap map;
    for (int i = 0; i < 8; ++i) ASSERT_TRUE(map.save_to_png(path.string()));
    Map loaded;
    ASSERT_TRUE(loaded.load_from_png(path.string()));
    const RGB3 pixel = loaded.color_at(0, 0);
    EXPECT_EQ(pixel.r, 10);
    EXPECT_EQ(pixel.g, 20);
    EXPECT_EQ(pixel.b, 30);
    std::filesystem::remove(path);
}

TEST(MapTest, PngBumpExportRejectsMissingReliefAndHandlesFlatMaps)
{
    const auto path = std::filesystem::temp_directory_path() / "alienorum_png_bump_export_test.png";
    PngExportMap colors;
    EXPECT_FALSE(colors.save_to_png(path.string(), true));
    PngExportMap flat(true);
    ASSERT_TRUE(flat.save_to_png(path.string(), true));
    Map loaded;
    ASSERT_TRUE(loaded.load_from_png(path.string()));
    const RGB3 pixel = loaded.color_at(0, 0);
    EXPECT_EQ(pixel.r, 128);
    EXPECT_EQ(pixel.g, 128);
    EXPECT_EQ(pixel.b, 128);
    std::filesystem::remove(path);
}

TEST(MapTest, PngExportReportsBufferedWriteFailures)
{
    if (!std::filesystem::exists("/dev/full")) GTEST_SKIP() << "A failing output device is unavailable";
    PngExportMap map;
    EXPECT_FALSE(map.save_to_png("/dev/full"));
}

TEST(OsculatingElementTest, ShortFilesAndBoundaryEpochs)
{
    const auto path = std::filesystem::temp_directory_path() / "alienorum-orbit-samples.txt";
    uint64_t count = 9;
    std::filesystem::remove(path);
    EXPECT_EQ(OsculatingElement::read_from_file(path.string(), &count), nullptr);
    EXPECT_EQ(count, 0u);
    {
        std::ofstream out(path);
        out << "$$SOE\n EC=0.1\n$$EOE\n";
    }
    EXPECT_EQ(OsculatingElement::read_from_file(path.string(), &count), nullptr);
    EXPECT_EQ(count, 0u);
    {
        std::ofstream out(path);
        out << "$$SOE\n2451545\n EC=0.1 A =100 PR=86400 Tp=2451545\n"
            << "2451546\n EC=0.3 A =200 PR=86400 Tp=2451546\n$$EOE\n";
    }
    Orbit orbit;
    orbit.osculating = OsculatingElement::read_from_file(path.string(), &orbit.num_osc);
    ASSERT_NE(orbit.osculating, nullptr);
    ASSERT_EQ(orbit.num_osc, 2u);
    for (double epoch : {2451545.0, 2451545.5, 2451546.0})
    {
        double n, i, w, a, e, m, p, precn, procarg, effe;
        orbit.interpolate_osculating_e(epoch, n, i, w, a, e, m, p, precn, procarg, effe);
        EXPECT_NEAR(a, 100000 + 100000 * (epoch - 2451545), 1e-6);
        EXPECT_NEAR(e, 0.1 + 0.2 * (epoch - 2451545), 1e-12);
        EXPECT_DOUBLE_EQ(p, 86400);
    }
    std::filesystem::remove(path);
}

TEST(OsculatingElementTest, RejectsUnorderedEpochs)
{
    const auto path = std::filesystem::temp_directory_path() / "alienorum-orbit-order.txt";
    {
        std::ofstream out(path);
        out << "$$SOE\n2451545\n2451545\n$$EOE\n";
    }
    uint64_t count = 9;
    EXPECT_EQ(OsculatingElement::read_from_file(path.string(), &count), nullptr);
    EXPECT_EQ(count, 0u);
    std::filesystem::remove(path);
}

TEST(CelestialRandomTest, MissingAndExtremeInputsRemainRepeatable)
{
    CelestialObject body;
    Orbit orbit;
    body.orbit = &orbit;
    for (double value : {0.0, -1.0, std::numeric_limits<double>::infinity(),
        std::numeric_limits<double>::quiet_NaN(), 1e300})
    {
        body.mass = body.volumetric_mean_radius = body.orbit->semimajor_axis = value;
        body.orbit->arg_periapsis = value;
        body.rnd_seed = 0;
        body.randomize();
        int first = body.cel_rand();
        body.randomize();
        EXPECT_EQ(body.cel_rand(), first);
    }
    body.rnd_seed = 12345;
    body.randomize();
    int first = body.cel_rand();
    body.randomize();
    EXPECT_EQ(body.rnd_seed, 12345u);
    EXPECT_EQ(body.cel_rand(), first);
}

TEST(CelestialMetadataTest, RoleAndMapOrientationSurviveSerialization)
{
    CelestialObject source;
    strcpy(source.name, "Synthetic home");
    source.home_world = true;
    source.map_inverted = true;
    source.orbit_center_codes = {"AB", "CD"};
    CelestialObject restored;
    ASSERT_TRUE(restored.from_json(source.to_json()));
    EXPECT_TRUE(restored.home_world);
    EXPECT_TRUE(restored.map_inverted);
    EXPECT_EQ(restored.orbit_center_codes, source.orbit_center_codes);
}

TEST(CelestialLocaleTest, FindsClosestNamedLocaleWithinFiveKilometers)
{
    CelestialObject body;
    body.volumetric_mean_radius = earth_radius;
    Locale places[3];
    places[0].name = "Farther town";
    places[0].lat = 0;
    places[0].lon = 0.035;
    places[1].name = "Closer town";
    places[1].lat = 0;
    places[1].lon = 0.018;
    places[2].name = "";
    places[2].lat = places[2].lon = 0;
    body.locales = places;
    body.nlocales = 3;
    EXPECT_EQ(body.nearest_locale(0, 0, 5000), &places[1]);
    EXPECT_EQ(body.nearest_locale(0, 0, 1000), nullptr);
    EXPECT_EQ(body.nearest_locale(0, 1 * fiftyseventh, 5000), nullptr);
    body.locales = nullptr;
}

TEST(CelestialLocaleTest, HandlesLongitudeSeamPolesAndDifferentBodySizes)
{
    CelestialObject body;
    body.volumetric_mean_radius = earth_radius;
    Locale place;
    place.name = "Surface site";
    place.lat = 0;
    place.lon = 179.99;
    body.locales = &place;
    body.nlocales = 1;
    EXPECT_EQ(body.nearest_locale(0, -179.99 * fiftyseventh, 5000), &place);
    place.lat = 89.99;
    place.lon = 180;
    EXPECT_EQ(body.nearest_locale(89.99 * fiftyseventh, 0, 5000), &place);
    place.lat = 0;
    place.lon = 0.1;
    EXPECT_EQ(body.nearest_locale(0, 0, 5000), nullptr);
    body.volumetric_mean_radius = 1e6;
    EXPECT_EQ(body.nearest_locale(0, 0, 5000), &place);
    body.locales = nullptr;
}

TEST(CelestialLocaleTest, RejectsInvalidPositionsAndMissingLocales)
{
    CelestialObject body;
    body.volumetric_mean_radius = earth_radius;
    EXPECT_EQ(body.nearest_locale(0, 0, 5000), nullptr);
    Locale place;
    place.name = "Surface site";
    place.lat = place.lon = 0;
    body.locales = &place;
    body.nlocales = 1;
    EXPECT_EQ(body.nearest_locale(std::numeric_limits<double>::quiet_NaN(), 0, 5000), nullptr);
    EXPECT_EQ(body.nearest_locale(0, 0, -1), nullptr);
    place.lat = std::numeric_limits<double>::quiet_NaN();
    EXPECT_EQ(body.nearest_locale(0, 0, 5000), nullptr);
    place.lat = 0;
    body.volumetric_mean_radius = 0;
    EXPECT_EQ(body.nearest_locale(0, 0, 5000), nullptr);
    body.locales = nullptr;
}

TEST(CelestialLocaleTest, InvertedMapLocalesRetainDegreeCoordinates)
{
    const auto path = std::filesystem::temp_directory_path() / "alienorum-locale-inversion-test.json";
    const json data = {{"Synthetic body", json::array({json::object(), {{"name", "Surface site"},
        {"latitude", 30}, {"longitude", 120}}})}};
    {
        std::ofstream output(path);
        output << data;
    }
    CelestialObject body;
    strcpy(body.name, "Synthetic body");
    body.volumetric_mean_radius = earth_radius;
    body.map_inverted = true;
    EXPECT_EQ(body.read_locales(path.string()), 1);
    std::filesystem::remove(path);
    EXPECT_TRUE(body.locales_loaded);
    ASSERT_EQ(body.nlocales, 2);
    EXPECT_DOUBLE_EQ(body.locales[1].lat, -30);
    EXPECT_DOUBLE_EQ(body.locales[1].lon, -120);
    EXPECT_EQ(body.nearest_locale(-30 * fiftyseventh, -120 * fiftyseventh, 5000), &body.locales[1]);
    delete[] body.locales;
    body.locales = nullptr;
}

class CoverageTestMap : public ShoreTestMap
{
    public:
    double scale;
    CoverageTestMap(double bump_scale = 1000) : ShoreTestMap([](double, double) { return false; }), scale(bump_scale)
    {
        bump_data = new double[allocated];
        profile([](double latitude) { return pow((sin(latitude) + 1) * .5, 2); });
    }
    void imported() { surface_materials.clear(); touch_gen(); }
    void profile(const std::function<double(double)> &height)
    {
        for (unsigned long row = 0; row < image_height; ++row)
        {
            const auto bounds = surface_pixel_bounds(0, row);
            const double elevation = scale * (height((bounds[0] + bounds[1]) * .5) - .5);
            for (unsigned long col = 0; col < image_width; ++col) bump_data[row * image_width + col] = elevation;
        }
        touch_gen();
    }
};

TEST_F(ShoreNavigationTest, GeneratedContoursConserveOceanVolumeAcrossSeedsAndResolutions)
{
    const bool previous_randomize = randomize_txgen;
    struct RestoreRandomize
    {
        bool value;
        ~RestoreRandomize() { randomize_txgen = value; }
    } restore{previous_randomize};
    randomize_txgen = false;
    Star* host = make_star();
    AtmosphericInventory inventory;
    inventory.water_mass_fraction = 1.335e21 / (earth_mass * .001);
    inventory.surface_water_share = 1;
    for (unsigned int seed : {51u, 7921u, 123456u})
    {
        std::vector<double> previous_heights;
        for (unsigned int resolution : {64u, 128u})
        {
            SCOPED_TRACE(std::to_string(seed) + ":" + std::to_string(resolution));
            Planet* planet = make_planet(host);
            planet->temperature = 288;
            planet->temperature_supplied = true;
            planet->sidereal_rotational_period = oneday;
            planet->has_water = .5;
            planet->has_water_supplied = true;
            planet->preserve_loaded_parameters = true;
            planet->ensure_atmosphere()->surface_pressure = oneatm;
            planet->fictitious_map_height = resolution;
            planet->rnd_seed = seed;
            planet->surf_map = new Map(planet);
            planet->surf_map->generate_rocky_map(planet);
            WaterCoverage coverage;
            coverage.refresh(planet, 0);
            ASSERT_TRUE(coverage.editable());
            const auto heights = coverage.height_samples();
            const auto range = std::minmax_element(heights.begin(), heights.end());
            EXPECT_GT(*range.second - *range.first, .3);
            const auto budget = CosmicShore::estimate_atmosphere(*host, *planet, inventory);
            const auto water = CosmicShore::estimate_surface_water(*planet, budget.diagnostics, heights);
            ASSERT_TRUE(water.valid);
            const double depth = water.diagnostics["equivalent_depth_m"].get<double>();
            EXPECT_NEAR(water.diagnostics["represented_depth_m"].get<double>(), depth, 1e-7);
            const double surface_fraction = budget.diagnostics["water_partition"]["surface_condensed_mass_fraction"].get<double>();
            const double expected_depth = surface_fraction * (planet->mass * .001)
                / (1000 * 4 * _pi * planet->volumetric_mean_radius * planet->volumetric_mean_radius);
            EXPECT_NEAR(depth, expected_depth, 1e-8);
            EXPECT_GT(depth, 1000);
            EXPECT_LE(depth, 2620);
            EXPECT_GT(water.diagnostics["coverage_fraction"].get<double>(), .4);
            EXPECT_LT(water.diagnostics["coverage_fraction"].get<double>(), .95);
            EXPECT_NEAR(coverage.percent(water.level) * .01,
                water.diagnostics["coverage_fraction"].get<double>(), 1e-4);
            if (!previous_heights.empty())
            {
                ASSERT_EQ(heights.size(), previous_heights.size());
                double error = 0;
                for (size_t index = 0; index < heights.size(); ++index)
                    error += std::abs(heights[index] - previous_heights[index]) / heights.size();
                EXPECT_LT(error, .025);
            }
            previous_heights = heights;
        }
    }
}

TEST_F(ShoreNavigationTest, LiquidSurfaceSatellitesShareTheBasinContours)
{
    Planet* primary = make_planet(make_star());
    Moon* moon = new Moon();
    moon->mass = .1 * earth_mass;
    moon->volumetric_mean_radius = .5 * earth_radius;
    moon->type = rocky;
    moon->temperature = 288;
    moon->temperature_supplied = true;
    moon->has_water = .5;
    moon->has_water_supplied = true;
    moon->preserve_loaded_parameters = true;
    moon->sidereal_rotational_period = 3 * oneday;
    moon->orbit = new Orbit();
    moon->orbit->center = primary;
    moon->orbit->semimajor_axis = 8e8;
    moon->orbit->compute_period(moon->mass);
    moon->cenobj = primary->cenobj;
    moon->ensure_atmosphere()->surface_pressure = oneatm;
    moon->fictitious_map_height = 64;
    moon->rnd_seed = 51;
    ASSERT_TRUE(append_cel(moon));
    moon->surf_map = new Map(moon);
    moon->surf_map->generate_rocky_map(moon);
    WaterCoverage coverage;
    coverage.refresh(moon, 0);
    ASSERT_TRUE(coverage.editable());
    const auto range = std::minmax_element(coverage.height_samples().begin(), coverage.height_samples().end());
    EXPECT_GT(*range.second - *range.first, .3);
    EXPECT_GT(coverage.percent(.5), 30);
    EXPECT_LT(coverage.percent(.5), 95);
}

TEST_F(ShoreNavigationTest, GeneratedProvincesFollowDiverseCrustsAndRetainImportedHeights)
{
    struct Scenario
    {
        double radius, mass, temperature, pressure;
        bool icy;
    };
    const Scenario scenarios[] =
    {
        {6371000, 5.972e27, 288, 101325, false},
        {6052000, 4.867e27, 735, 9.2e6, false},
        {3390000, 6.417e26, 210, 600, false},
        {1737000, 7.342e25, 250, 0, false},
        {2575000, 1.345e26, 94, 1.5e5, true},
        {50000, 1e21, 180, 0, false}
    };
    const bool previous_randomize = randomize_txgen;
    struct RestoreRandomize
    {
        bool value;
        ~RestoreRandomize() { randomize_txgen = value; }
    } restore{previous_randomize};
    randomize_txgen = false;
    int scenario_index = 0;
    for (const auto& scenario : scenarios)
    {
        Planet* planet = make_planet(make_star());
        planet->volumetric_mean_radius = scenario.radius;
        planet->mass = scenario.mass;
        planet->temperature = scenario.temperature;
        planet->temperature_supplied = true;
        planet->type = scenario.icy ? icy : rocky;
        planet->sidereal_rotational_period = oneday;
        planet->has_water = scenario_index == 0 ? .50 : 0;
        planet->has_water_supplied = true;
        planet->preserve_loaded_parameters = true;
        planet->ensure_atmosphere()->surface_pressure = scenario.pressure;
        planet->fictitious_map_height = 96;
        planet->rnd_seed = 7921;
        planet->surf_map = new Map(planet);
        planet->surf_map->generate_rocky_map(planet);
        ASSERT_TRUE(planet->surf_map->is_complete());
        const size_t count = planet->surf_map->get_width() * planet->surf_map->get_height();
        std::vector<float> original(count), retained(count);
        planet->surf_map->export_bump(original.data());
        const auto range = std::minmax_element(original.begin(), original.end());
        EXPECT_GT(*range.second - *range.first, 0);
        if (const char* folder = std::getenv("ALIENORUM_TERRAIN_PREVIEW"))
        {
            std::filesystem::create_directories(folder);
            const std::string prefix = std::string(folder) + "/contours_" + std::to_string(scenario_index);
            EXPECT_TRUE(planet->surf_map->save_to_png(prefix + ".png"));
            EXPECT_TRUE(planet->surf_map->save_to_png(prefix + "_height.png", true));
        }
        planet->mark_all_maps_for_regen();
        wait_for_texture_tasks();
        planet->surf_map->export_bump(retained.data());
        EXPECT_EQ(original, retained);
        ++scenario_index;
    }
}

TEST_F(ShoreNavigationTest, WaterCoverageConvertsSurfaceAreaInsteadOfScalingWaterLevel)
{
    Planet *planet = world([](double, double) { return false; });
    delete planet->surf_map;
    planet->surf_map = new CoverageTestMap();
    planet->m_bump_scale = 1000;
    planet->temperature = 320;
    planet->sidereal_rotational_period = oneday;
    planet->has_water = .25;
    WaterCoverage coverage;
    coverage.refresh(planet, 0);
    ASSERT_TRUE(coverage.editable());
    EXPECT_NEAR(coverage.percent(.25), 50, 1.6);
    EXPECT_NEAR(coverage.level(50), .25, .02);
    EXPECT_NEAR(coverage.percent(coverage.level(71)), 71, 1.6);
    EXPECT_FLOAT_EQ(planet->has_water, .25);
    EXPECT_FLOAT_EQ(coverage.level(-10), 0);
    EXPECT_FLOAT_EQ(coverage.level(0), 0);
    EXPECT_FLOAT_EQ(coverage.level(100), 1);
    EXPECT_FLOAT_EQ(coverage.level(200), 1);
    EXPECT_FLOAT_EQ(coverage.level(std::numeric_limits<double>::quiet_NaN()), 0);
    EXPECT_DOUBLE_EQ(coverage.percent(0), 0);
    EXPECT_DOUBLE_EQ(coverage.percent(1), 100);
    static_cast<CoverageTestMap*>(planet->surf_map)->profile([](double) { return .9; });
    coverage.refresh(planet, 0);
    EXPECT_DOUBLE_EQ(coverage.percent(.25), 0);
    EXPECT_NEAR(coverage.level(50), .9, .00001);
    planet->temperature = 200;
    coverage.refresh(planet, 0);
    EXPECT_DOUBLE_EQ(coverage.percent(1), 100); // Submerged frozen regions still count toward geographic water coverage.
}

TEST_F(ShoreNavigationTest, WaterCoverageBudgetEstimationPreservesPressureAndAllowsManualOverride)
{
    Planet* planet = world([](double, double) { return false; });
    delete planet->surf_map;
    planet->surf_map = new CoverageTestMap();
    planet->m_bump_scale = 1000;
    planet->mass = earth_mass;
    planet->volumetric_mean_radius = earth_radius;
    planet->user_added = true;
    planet->ensure_atmosphere()->surface_pressure = 5e5;
    planet->atm->pressure_supplied = true;
    WaterCoverageEditor editor;
    editor.refresh(planet, 0);
    ASSERT_TRUE(editor.estimate());
    EXPECT_FALSE(planet->has_water_supplied);
    EXPECT_EQ(planet->surface_water_model["terrain"], "equal_area_samples");
    EXPECT_DOUBLE_EQ(planet->get_surface_pressure(), 5e5);
    const float estimated = planet->has_water;
    planet->surf_map->touch_gen();
    editor.refresh(planet, 0);
    EXPECT_FLOAT_EQ(planet->has_water, estimated);
    EXPECT_FALSE(editor.has_target());
    editor.edit(25);
    EXPECT_TRUE(planet->has_water_supplied);
    EXPECT_NEAR(editor.percent(), 25, 1e-10);
}

TEST_F(ShoreNavigationTest, WaterBudgetUpdateStopsAfterOneCorrectiveGeneration)
{
    Planet* planet = world([](double, double) { return false; });
    planet->fictitious_map_height = 64;
    planet->mass = earth_mass;
    planet->volumetric_mean_radius = earth_radius;
    planet->user_added = true;
    planet->ring_status_known = true;
    planet->ensure_atmosphere()->surface_pressure = 5e5;
    planet->atm->pressure_supplied = true;
    planet->atm->ensure_composition()->N2_portion = 1;
    planet->m_bump_scale = planet->estimate_bump_scale();
    delete planet->surf_map;
    planet->surf_map = new CoverageTestMap(planet->m_bump_scale);
    const bool old_randomize = randomize_txgen;
    randomize_txgen = false;
    WaterCoverageEditor editor;
    editor.refresh(planet, 8);
    ASSERT_TRUE(editor.estimate());
    editor.prepare_generation(planet);
    planet->mark_all_maps_for_regen();
    int passes = 0;
    while (editor.has_target() && passes < 5)
    {
        wait_for_texture_tasks();
        editor.poll(8);
        ++passes;
    }
    wait_for_texture_tasks();
    randomize_txgen = old_randomize;
    EXPECT_FALSE(editor.has_target());
    EXPECT_LE(passes, 2);
    const auto generation = planet->surf_map->gen;
    const float level = planet->has_water;
    for (int frame = 0; frame < 5; ++frame) editor.poll(8);
    wait_for_texture_tasks();
    EXPECT_EQ(planet->surf_map->gen, generation);
    EXPECT_FLOAT_EQ(planet->has_water, level);
    EXPECT_DOUBLE_EQ(planet->get_surface_pressure(), 5e5);
    EXPECT_FALSE(planet->has_water_supplied);
}

TEST_F(ShoreNavigationTest, ImportedWaterCoverageUsesEqualAreaAndAcceptsGenerationTarget)
{
    Planet *planet = world([](double lat, double) { return lat > _pi / 3; }, false);
    WaterCoverage coverage;
    coverage.refresh(planet, 0);
    ASSERT_TRUE(coverage.ready());
    EXPECT_FALSE(coverage.editable());
    EXPECT_NEAR(coverage.percent(planet->has_water), 100 * (1 - sin(_pi / 3)) / 2, 1);
    EXPECT_DOUBLE_EQ(coverage.percent(.1), coverage.percent(.9));
    EXPECT_FLOAT_EQ(planet->has_water, 1);
    WaterCoverageEditor editor;
    editor.refresh(planet, 0);
    ASSERT_TRUE(editor.editable());
    editor.edit(90);
    EXPECT_DOUBLE_EQ(editor.percent(), 90);
    EXPECT_TRUE(editor.has_target());
    EXPECT_FLOAT_EQ(planet->has_water, 1); // No arbitrary level is guessed without elevations.
    editor.edit(20);
    EXPECT_DOUBLE_EQ(editor.percent(), 20);
    editor.edit(-10);
    EXPECT_DOUBLE_EQ(editor.percent(), 0);
    editor.edit(120);
    EXPECT_DOUBLE_EQ(editor.percent(), 100);

}

TEST_F(ShoreNavigationTest, RegenerationPreservesSuppliedCoverageWithoutASliderEdit)
{
    Planet *planet = world([](double lat, double) { return sin(lat) < .42; }, false);
    snprintf(planet->name, sizeof(planet->name), "%s", "Litaui");
    planet->has_water = .79;
    planet->has_water_supplied = true;
    planet->volumetric_mean_radius = earth_radius;
    planet->temperature = 320;
    planet->sidereal_rotational_period = oneday;
    planet->fictitious_map_height = 64;
    planet->preserve_loaded_parameters = true;
    WaterCoverage original;
    original.refresh(planet, 0);
    ASSERT_TRUE(original.ready());
    const double target = original.percent(planet->has_water);
    EXPECT_NEAR(target, 71, 1);
    WaterCoverageEditor editor;
    editor.prepare_generation(planet);
    ASSERT_TRUE(editor.has_target());
    EXPECT_DOUBLE_EQ(editor.percent(), target);
    const bool old_randomize = randomize_txgen;
    randomize_txgen = false;
    planet->preserve_loaded_parameters = false;
    planet->rnd_seed = 123456;
    planet->mark_all_maps_for_regen(true);
    planet->surf_map = new Map(planet);
    planet->surf_map->generate_rocky_map(planet);
    editor.poll(0);
    for (int pass = 0; pass < 3 && editor.has_target(); ++pass)
    {
        wait_for_texture_tasks();
        editor.poll(0);
    }
    randomize_txgen = old_randomize;
    EXPECT_FALSE(editor.has_target());
    EXPECT_NEAR(editor.percent(), target, 2);
    EXPECT_TRUE(planet->has_water_supplied);
    EXPECT_TRUE(planet->surface_water_model.is_null());
}

TEST_F(ShoreNavigationTest, RegenerationLeavesUneditedWaterBudgetsInControl)
{
    Planet *planet = world([](double lat, double) { return lat < 0; }, false);
    planet->has_water_supplied = false;
    WaterCoverageEditor editor;
    editor.prepare_generation(planet);
    EXPECT_FALSE(editor.has_target());
    EXPECT_FALSE(planet->has_water_supplied);
}

TEST_F(ShoreNavigationTest, WaterCoverageTargetAppliesAfterFirstElevationGeneration)
{
    Planet *planet = world([](double, double) { return false; }, false);
    planet->temperature = 320;
    planet->sidereal_rotational_period = oneday;
    planet->fictitious_map_height = 129;
    planet->preserve_loaded_parameters = true;
    WaterCoverageEditor editor;
    editor.refresh(planet, 0);
    editor.edit(90);
    editor.prepare_generation(planet);
    delete planet->surf_map;
    planet->m_bump_scale = planet->estimate_bump_scale();
    planet->surf_map = new CoverageTestMap(planet->m_bump_scale);
    const bool old_randomize = randomize_txgen;
    randomize_txgen = false;
    editor.refresh(planet, 0);
    EXPECT_NEAR(planet->has_water, .81, .03);
    wait_for_texture_tasks();
    editor.poll(0);
    EXPECT_FALSE(editor.has_target());
    EXPECT_NEAR(editor.percent(), 90, 2);
    editor.edit(20);
    editor.prepare_generation(planet);
    planet->mark_all_maps_for_regen();
    wait_for_texture_tasks();
    editor.poll(0);
    EXPECT_FALSE(editor.has_target());
    EXPECT_NEAR(editor.percent(), 20, 2);
    randomize_txgen = old_randomize;
}

TEST_F(ShoreNavigationTest, InitialImportedWaterCoverageSurvivesElevationResampling)
{
    const bool old_randomize = randomize_txgen;
    randomize_txgen = false;
    for (double target : {17.0, 85.0})
    {
        SCOPED_TRACE(target);
        Planet *planet = world([](double, double) { return false; }, false);
        planet->temperature = 320;
        planet->sidereal_rotational_period = oneday;
        planet->fictitious_map_height = 64;
        planet->preserve_loaded_parameters = true;
        planet->has_real_maps = true;
        auto *surface = new CoverageTestMap(planet->estimate_bump_scale());
        surface->profile([](double lat) { return .35 + .3 * (sin(lat) + 1) * .5; });
        surface->imported();
        delete planet->surf_map;
        planet->surf_map = surface;
        planet->m_bump_scale = 0;
        WaterCoverageEditor editor;
        editor.refresh(planet, 0);
        editor.edit(target);
        editor.prepare_generation(planet);
        planet->mark_all_maps_for_regen();
        for (int pass = 0; pass < 3 && editor.has_target(); ++pass)
        {
            wait_for_texture_tasks();
            editor.poll(0);
        }
        EXPECT_FALSE(editor.has_target());
        EXPECT_NEAR(editor.percent(), target, 1.5);
        EXPECT_EQ(planet->surf_map->get_height(), 64u);
    }
    randomize_txgen = old_randomize;
}

TEST_F(ShoreNavigationTest, ImportedEarthMapsMeetInitialCoverageTargets)
{
    for (double target : {17.0, 85.0})
    {
        SCOPED_TRACE(target);
        Planet *planet = make_planet(make_star(), "Earth");
        planet->temperature = 288;
        planet->sidereal_rotational_period = oneday;
        planet->fictitious_map_height = 768;
        planet->preserve_loaded_parameters = true;
        planet->has_real_maps = true;
        planet->has_water = .71;
        planet->ensure_atmosphere()->surface_pressure = oneatm;
        planet->surf_map = new Map(planet);
        ASSERT_TRUE(planet->surf_map->load_from_jpeg("maps/Earth_surf.jpg"));
        ASSERT_TRUE(planet->surf_map->load_from_png("maps/Earth_bump.png", true, planet->estimate_bump_scale()));
        ASSERT_EQ(planet->surf_map->get_height(), 640u);
        planet->m_bump_scale = 0;
        WaterCoverageEditor editor;
        editor.refresh(planet, 8);
        editor.edit(target);
        editor.prepare_generation(planet);
        const bool old_randomize = randomize_txgen;
        randomize_txgen = false;
        planet->mark_all_maps_for_regen();
        for (int pass = 0; pass < 3 && editor.has_target(); ++pass)
        {
            wait_for_texture_tasks();
            editor.poll(8);
        }
        randomize_txgen = old_randomize;
        EXPECT_FALSE(editor.has_target());
        EXPECT_DOUBLE_EQ(round(editor.percent() * 10) / 10, target);
        EXPECT_EQ(planet->surf_map->get_height(), 768u);
    }
}

TEST_F(ShoreNavigationTest, GeneratedCloudAttributionTracksProvenanceAcrossPngReloads)
{
    Planet *planet = world([](double, double) { return true; });
    planet->home_world = true;
    planet->fictitious_map_height = 32;
    EXPECT_FALSE(planet->has_eumetsat_clouds());
    planet->generate_water_clouds();
    ASSERT_NE(planet->cloud_map, nullptr);
    EXPECT_TRUE(planet->cloud_map->procedurally_generated);
    EXPECT_FALSE(planet->has_eumetsat_clouds());
    const auto path = std::filesystem::temp_directory_path() / "alienorum_cloud_provenance_test.png";
    ASSERT_TRUE(planet->cloud_map->save_to_png(path.string()));
    delete planet->cloud_map;
    planet->cloud_map = new Map(planet);
    ASSERT_TRUE(planet->cloud_map->load_from_png(path.string()));
    EXPECT_TRUE(planet->cloud_map->procedurally_generated);
    EXPECT_FALSE(planet->has_eumetsat_clouds());
    PngExportMap relief(true);
    ASSERT_TRUE(relief.save_to_png(path.string(), true));
    ASSERT_TRUE(planet->cloud_map->load_from_png(path.string(), true));
    EXPECT_TRUE(planet->cloud_map->procedurally_generated);
    PngExportMap imported;
    ASSERT_TRUE(imported.save_to_png(path.string()));
    ASSERT_TRUE(planet->cloud_map->load_from_png(path.string()));
    EXPECT_FALSE(planet->cloud_map->procedurally_generated);
    EXPECT_TRUE(planet->has_eumetsat_clouds());
    planet->home_world = false;
    EXPECT_FALSE(planet->has_eumetsat_clouds());
    std::filesystem::remove(path);
}

class CloudClimateTest : public UniverseFixture
{
    protected:
    Planet* atmosphere(double temperature, double pressure, double water, double co2 = 0)
    {
        Planet* planet = make_planet(make_star(), "Cloud comparison");
        planet->temperature = temperature;
        planet->sidereal_rotational_period = oneday;
        planet->fictitious_map_height = 64;
        planet->has_water = 0;
        auto* air = planet->ensure_atmosphere();
        air->surface_pressure = pressure;
        air->pressure_supplied = true;
        auto* gas = air->ensure_composition();
        gas->H2O_portion = water;
        gas->CO2_portion = co2;
        gas->N2_portion = std::max(0.0, 1 - water - co2);
        return planet;
    }

    static double mean_opacity(Map& map)
    {
        double total = 0, weight = 0;
        for (int row = 0; row < 32; ++row)
        {
            const double latitude = std::asin(-1 + 2.0 * (row + 0.5) / 32);
            for (int column = 0; column < 64; ++column)
            {
                const auto color = map.color_at(latitude, -_pi + 2 * _pi * (column + 0.5) / 64);
                total += color.r / 255.0;
                weight += 1;
                EXPECT_EQ(color.r, color.g);
                EXPECT_EQ(color.g, color.b);
            }
        }
        return total / weight;
    }

    void TearDown() override
    {
        wait_for_texture_tasks();
        delete_the_universe();
        UniverseFixture::TearDown();
    }
};

TEST_F(CloudClimateTest, SaturationAndHydrostaticColumnsControlCloudsWithoutAlteringGasData)
{
    EXPECT_NEAR(CloudClimate::water_saturation(273.16), 611.657, 1e-9);
    EXPECT_GT(CloudClimate::water_saturation(288), CloudClimate::water_saturation(273.16));
    EXPECT_LT(CloudClimate::water_saturation(210), 2);
    Planet* wet = atmosphere(288, oneatm, 0.012);
    const json original = wet->atm->to_json();
    const CloudClimate wet_clouds = CloudClimate::prepare(*wet);
    EXPECT_TRUE(wet_clouds.valid);
    EXPECT_FALSE(wet_clouds.humidity_assumed);
    EXPECT_EQ(wet->atm->to_json(), original);
    EXPECT_GT(wet_clouds.relative_humidity, 0.3);
    Planet* dry = atmosphere(288, oneatm, 0);
    dry->has_water = 1; // A stated zero vapor fraction stays dry, even above water.
    EXPECT_FALSE(CloudClimate::prepare(*dry).valid);
    Map clear(dry);
    EXPECT_FALSE(clear.generate_water_cloud_map(dry));
    Planet* tenuous = atmosphere(288, 1000, 0.012);
    const auto thin = CloudClimate::prepare(*tenuous);
    EXPECT_LT(thin.at(1, 0, 0).optical_depth, wet_clouds.at(1, 0, 0).optical_depth);
    wet->mass *= 2;
    EXPECT_LT(CloudClimate::prepare(*wet).at(1, 0, 0).optical_depth, wet_clouds.at(1, 0, 0).optical_depth);
}

TEST_F(CloudClimateTest, MarsHasThinIceCloudsBelowWaterTriplePointWithoutLiquidOceans)
{
    Planet* mars = atmosphere(210, 610, 1e-4, 0.95);
    mars->mass = 0.1074 * earth_mass;
    mars->volumetric_mean_radius = 0.532 * earth_radius;
    mars->orbit->semimajor_axis = 1.524 * AU;
    const auto profile = CloudClimate::prepare(*mars);
    ASSERT_TRUE(profile.valid);
    EXPECT_EQ(profile.at(1, 0, 0).condensate, CloudCondensate::water_ice);
    EXPECT_LT(profile.at(1, 0, 0).optical_depth, 1);
    Map clouds(mars);
    ASSERT_TRUE(clouds.generate_water_cloud_map(mars));
    const double opacity = mean_opacity(clouds);
    EXPECT_GT(opacity, 0);
    EXPECT_LT(opacity, 0.15);
    Planet* earth = atmosphere(288, oneatm, 0.012);
    Map earth_clouds(earth);
    ASSERT_TRUE(earth_clouds.generate_water_cloud_map(earth));
    EXPECT_GT(mean_opacity(earth_clouds), 3 * opacity);
}

TEST_F(CloudClimateTest, OceanHumidityAndRotationChangeCoverageAndOrganization)
{
    Planet* ocean = atmosphere(300, oneatm, 0.03);
    ocean->type = waterworld;
    ocean->has_water = 1;
    const auto wet = CloudClimate::prepare(*ocean);
    Planet* arid = atmosphere(300, oneatm, 0.0001);
    const auto dry = CloudClimate::prepare(*arid);
    EXPECT_GT(wet.at(1, 0, 0).coverage, dry.at(1, 0, 0).coverage);
    EXPECT_GT(wet.at(1, 0, 0).optical_depth, dry.at(1, 0, 0).optical_depth);
    ocean->sidereal_rotational_period = 10 * oneday;
    EXPECT_LT(CloudClimate::prepare(*ocean).rotation, wet.rotation);
    ocean->sidereal_rotational_period = ocean->orbit->period;
    const auto locked = CloudClimate::prepare(*ocean);
    ASSERT_TRUE(locked.climate.stellar_locked);
    const auto& climate = locked.climate;
    const auto day = locked.at(climate.sun_x, climate.sun_y, climate.sun_z);
    const auto night = locked.at(-climate.sun_x, -climate.sun_y, -climate.sun_z);
    EXPECT_GT(day.coverage, night.coverage);
}

TEST_F(CloudClimateTest, SulfurPrecursorCloudsAreDistinctFromPureCarbonDioxide)
{
    Planet* venus = atmosphere(737, 92e5, 3e-5, 0.965);
    venus->orbit->semimajor_axis = 0.723 * AU;
    venus->mass = 0.815 * earth_mass;
    venus->volumetric_mean_radius = 0.9499 * earth_radius;
    venus->atm->comp->SO2_portion = 150e-6;
    const auto sulfur = CloudClimate::prepare(*venus);
    ASSERT_TRUE(sulfur.valid);
    EXPECT_EQ(sulfur.at(1, 0, 0).condensate, CloudCondensate::sulfuric_acid);
    EXPECT_GT(sulfur.at(1, 0, 0).coverage, 0.95);
    EXPECT_GT(sulfur.at(1, 0, 0).optical_depth, 5);
    venus->atm->comp->SO2_portion = 0;
    venus->atm->comp->H2O_portion = 0;
    const auto bare = CloudClimate::prepare(*venus);
    EXPECT_NE(bare.at(1, 0, 0).condensate, CloudCondensate::sulfuric_acid);
    EXPECT_LT(bare.at(1, 0, 0).optical_depth, sulfur.at(1, 0, 0).optical_depth);
}

TEST_F(CloudClimateTest, ColdMethaneAndAmmoniaMixturesCanFormCloudsWithoutSurfaceWater)
{
    Planet* titan = atmosphere(94, 1.47e5, 0);
    titan->mass = 1.345e26;
    titan->volumetric_mean_radius = 2.575e6;
    titan->orbit->semimajor_axis = 9.5 * AU;
    titan->atm->comp->CH4_portion = 0.05;
    titan->atm->comp->N2_portion = 0.95;
    auto clouds = CloudClimate::prepare(*titan);
    EXPECT_TRUE(clouds.valid);
    EXPECT_EQ(clouds.at(1, 0, 0).condensate, CloudCondensate::methane);
    titan->temperature = 190;
    titan->atm->comp->CH4_portion = 0;
    titan->atm->comp->NH3_portion = 0.02;
    clouds = CloudClimate::prepare(*titan);
    EXPECT_TRUE(clouds.valid);
    EXPECT_EQ(clouds.at(1, 0, 0).condensate, CloudCondensate::ammonia);
}

TEST_F(CloudClimateTest, MissingHumidityUsesSurfaceReservoirButVacuumStaysClear)
{
    Planet* world = atmosphere(288, oneatm, 0);
    delete world->atm->comp;
    world->atm->comp = nullptr;
    world->has_water = 1;
    auto clouds = CloudClimate::prepare(*world);
    EXPECT_TRUE(clouds.valid);
    EXPECT_TRUE(clouds.humidity_assumed);
    EXPECT_EQ(world->atm->comp, nullptr);
    world->atm->surface_pressure = 0;
    EXPECT_FALSE(CloudClimate::prepare(*world).valid);
    world->atm->surface_pressure = NAN;
    EXPECT_FALSE(CloudClimate::prepare(*world).valid);
}

TEST_F(CloudClimateTest, RepresentativeTexturesSpanWispsStormsAndOpaqueDecks)
{
    Planet* earth = atmosphere(288, oneatm, 0.012);
    earth->has_water = 0.71;
    Planet* mars = atmosphere(210, 610, 1e-4, 0.95);
    mars->mass = 0.1074 * earth_mass;
    mars->volumetric_mean_radius = 0.532 * earth_radius;
    mars->orbit->semimajor_axis = 1.524 * AU;
    Planet* ocean = atmosphere(300, oneatm, 0.03);
    ocean->has_water = 1;
    ocean->type = waterworld;
    Planet* venus = atmosphere(737, 92e5, 3e-5, 0.965);
    venus->orbit->semimajor_axis = .723 * AU;
    venus->mass = .815 * earth_mass;
    venus->volumetric_mean_radius = .9499 * earth_radius;
    venus->atm->comp->SO2_portion = 150e-6;
    Planet* arid = atmosphere(300, oneatm, 0.0001);
    std::array<Planet*, 5> worlds = {earth, mars, ocean, venus, arid};
    std::array<const char*, 5> labels = {"earth", "mars", "ocean", "venus", "arid"};
    std::array<double, 5> opacity{};
    for (size_t i = 0; i < worlds.size(); ++i)
    {
        Map map(worlds[i]);
        ASSERT_TRUE(map.generate_water_cloud_map(worlds[i])) << labels[i];
        opacity[i] = mean_opacity(map);
        unsigned char minimum = 255;
        for (unsigned long y = 0; y < map.get_height(); ++y)
        {
            for (unsigned long x = 0; x < map.get_width(); ++x)
            {
                minimum = std::min(minimum, map.surface_pixel(x, y).first.r);
            }
        }
        EXPECT_EQ(worlds[i]->transparent_clouds, minimum < 179) << labels[i];
        EXPECT_EQ(worlds[i]->overcast, minimum >= 179) << labels[i];
        RecordProperty(std::string(labels[i]) + "_mean_opacity", std::to_string(opacity[i]));
        if (const char* folder = std::getenv("ALIENORUM_CLOUD_PREVIEW_DIR"))
        {
            std::filesystem::create_directories(folder);
            ASSERT_TRUE(map.save_to_png((std::filesystem::path(folder) / (std::string(labels[i]) + ".png")).string()));
        }
    }
    EXPECT_GT(opacity[0], 0.05);
    EXPECT_LT(opacity[0], 0.8);
    EXPECT_LT(opacity[1], opacity[0] / 3);
    EXPECT_GT(opacity[2], 3 * opacity[4]);
    EXPECT_GT(opacity[3], 0.7);
    EXPECT_TRUE(earth->transparent_clouds);
    EXPECT_FALSE(earth->overcast);
    EXPECT_FALSE(venus->transparent_clouds);
    EXPECT_TRUE(venus->overcast);
    for (Planet* world : {earth, venus})
    {
        world->transparent_clouds = true;
        world->overcast = false;
        world->surf_map = new ShoreTestMap([](double, double) { return false; });
        world->generate_water_clouds();
        ASSERT_NE(world->cloud_map, nullptr);
        EXPECT_EQ(world->transparent_clouds, world == earth);
        EXPECT_EQ(world->overcast, world == venus);
    }
}

TEST_F(ShoreNavigationTest, StellarTexturesIgnoreViewChangesDuringGeneration)
{
    struct RestoreView
    {
        double brightness = global_brightness, gamma = global_inverse_gamma;
        bool redlight = redlight_mode;
        ~RestoreView()
        {
            global_brightness = brightness;
            global_inverse_gamma = gamma;
            redlight_mode = redlight;
        }
    } restore;
    Star *star = make_star("Texture test", .0975 * solar_mass);
    star->temperature = 1364;
    star->volumetric_mean_radius = 23 * solar_radius;
    star->absolute_magnitude = .34;
    star->BV_color = 1.5;
    star->sidereal_rotational_period = 500 * oneday;
    star->rnd_seed = 123456;
    star->fictitious_map_height = 96;
    global_brightness = default_brightness;
    global_inverse_gamma = 1.0 / default_gamma;
    redlight_mode = false;
    Map reference(star);
    reference.generate_stellar_map(star);
    ASSERT_TRUE(reference.is_complete());
    std::vector<unsigned char> expected(reference.get_width() * reference.get_height() * 4);
    reference.export_rgba(expected.data());
    ASSERT_NE(star->night_map, nullptr);
    std::vector<unsigned char> expected_faculae(expected.size());
    star->night_map->export_rgba(expected_faculae.data());
    delete star->night_map;
    star->night_map = nullptr;
    Map actual(star);
    std::atomic<bool> entered{false}, finished{false};
    std::exception_ptr error;
    std::thread generation([&]()
    {
        entered.store(true);
        try { actual.generate_stellar_map(star); }
        catch (...) { error = std::current_exception(); }
        finished.store(true);
    });
    while (!entered.load()) std::this_thread::yield();
    size_t changes = 0;
    while (!finished.load())
    {
        const bool alternate = (++changes % 2) != 0;
        global_brightness = alternate ? .001 : 1000000;
        global_inverse_gamma = alternate ? .25 : 4;
        redlight_mode = alternate;
        std::this_thread::yield();
    }
    generation.join();
    ASSERT_FALSE(bool(error));
    EXPECT_GT(changes, 0u);
    ASSERT_TRUE(actual.is_complete());
    std::vector<unsigned char> pixels(expected.size());
    actual.export_rgba(pixels.data());
    EXPECT_TRUE(pixels == expected);
    ASSERT_NE(star->night_map, nullptr);
    star->night_map->export_rgba(pixels.data());
    EXPECT_TRUE(pixels == expected_faculae);
}

TEST_F(ShoreNavigationTest, PlanetTexturesIgnoreBrightnessGammaAndRedlight)
{
    struct RestoreView
    {
        double brightness = global_brightness, gamma = global_inverse_gamma;
        bool redlight = redlight_mode, randomize = randomize_txgen;
        ~RestoreView()
        {
            global_brightness = brightness;
            global_inverse_gamma = gamma;
            redlight_mode = redlight;
            randomize_txgen = randomize;
        }
    } restore;
    randomize_txgen = false;
    for (bool gaseous : {false, true})
    {
        std::vector<unsigned char> expected;
        for (bool altered_view : {false, true})
        {
            global_brightness = altered_view ? 1000000 : default_brightness;
            global_inverse_gamma = altered_view ? .25 : 1.0 / default_gamma;
            redlight_mode = altered_view;
            Planet *planet = world([](double, double) { return false; });
            planet->type = gaseous ? gas_giant : rocky;
            planet->temperature = 320;
            planet->BV_color = .8;
            planet->albedo = .3;
            planet->rnd_seed = 123456;
            planet->sidereal_rotational_period = oneday;
            planet->fictitious_map_height = 32;
            planet->preserve_loaded_parameters = true;
            Map *texture;
            if (gaseous)
            {
                texture = planet->cloud_map = new Map(planet);
                texture->generate_gas_giant_map(planet);
            }
            else
            {
                delete planet->surf_map;
                texture = planet->surf_map = new Map(planet);
                texture->generate_rocky_map(planet);
            }
            ASSERT_TRUE(texture->is_complete());
            std::vector<unsigned char> pixels(texture->get_width() * texture->get_height() * 4);
            texture->export_rgba(pixels.data());
            if (!altered_view) expected = pixels;
            else EXPECT_TRUE(pixels == expected) << (gaseous ? "gaseous" : "rocky");
            EXPECT_EQ(redlight_mode, altered_view);
        }
    }
}

TEST_F(ShoreNavigationTest, UpdatingGiantCloudTexturesUsesTheCurrentOblateness)
{
    Planet* planet = make_planet(make_star(), "Oblate cloud bands regression");
    planet->type = gas_giant;
    planet->mass = 1.9e27;
    planet->volumetric_mean_radius = 7e7;
    planet->sidereal_rotational_period = oneday * .4;
    planet->albedo = .4;
    planet->BV_color = .8;
    planet->is_bv_observed = true;
    planet->rnd_seed = 7421;
    planet->preserve_loaded_parameters = true;
    planet->fictitious_map_height = 128;
    planet->oblateness = 0;
    planet->ignore_map_files = true;

    const auto pixels = [&]() -> std::vector<unsigned char>
    {
        spawn_texture_load(planet);
        wait_for_texture_tasks();
        Map* map = planet->get_day_map();
        if (!map || !map->is_complete() || map != planet->cloud_map) return {};
        std::vector<unsigned char> colors(map->get_width() * map->get_height() * 4);
        map->export_rgba(colors.data());
        return colors;
    };
    const auto spherical = pixels();
    constexpr int height = 128, row_bytes = height * 2 * 4;
    ASSERT_EQ(spherical.size(), height * row_bytes);

    planet->oblateness = .30;
    planet->mark_all_maps_for_regen();
    const auto oblate = pixels();
    ASSERT_EQ(oblate.size(), spherical.size());
    const auto row_difference = [&](int first, int last)
    {
        double sum = 0;
        for (int i = first * row_bytes; i < last * row_bytes; ++i)
            sum += std::abs(int(spherical[i]) - int(oblate[i]));
        return sum / ((last - first) * row_bytes);
    };
    // At the equator the shorter radius and tighter physical spacing cancel in
    // texture coordinates. The same pattern shifts farther at higher latitudes.
    EXPECT_GT(row_difference(14, 40), row_difference(60, 68) + 1);

    planet->oblateness = 0;
    planet->mark_all_maps_for_regen();
    EXPECT_EQ(pixels(), spherical);
}

TEST(SunspotProfileTest, ResolvedSpotHasFilamentsAndAnOptionalLightBridge)
{
    SunspotProfile spot{.8, .50, .20, 0, .02, 41, false, false};
    const auto deficit = [](const SunspotProfile& profile, double x, double y)
    {
        return profile.deficit(x, y, hypot(x, y));
    };
    double dark = 0, bright = 1;
    for (int i = 0; i < 360; ++i)
    {
        const double angle = i * fiftyseventh;
        const double sample = deficit(spot, .76*cos(angle), .76*sin(angle));
        dark = std::max(dark, sample);
        bright = std::min(bright, sample);
    }
    EXPECT_GT(dark - bright, .18);
    EXPECT_GT(deficit(spot, 0, 0), dark + .30);
    EXPECT_DOUBLE_EQ(deficit(spot, 1.6, 0), 0);

    SunspotProfile bridged = spot;
    bridged.light_bridge = true;
    int columns_with_a_bridge = 0;
    for (int x = -15; x <= 15; ++x)
    {
        double warming = 0;
        for (int y = -14; y <= 14; ++y)
            warming = std::max(warming, deficit(spot, x*.02, y*.02) - deficit(bridged, x*.02, y*.02));
        columns_with_a_bridge += warming > .35;
    }
    EXPECT_GT(columns_with_a_bridge, 25);
    EXPECT_DOUBLE_EQ(deficit(spot, 0, -.24), deficit(bridged, 0, -.24));

    spot.pore = true;
    EXPECT_GT(deficit(spot, .76, 0), dark + .25);
}

TEST_F(ShoreNavigationTest, SolarTypeSpotCoresAreLocalizedInLatitudeAndLongitude)
{
    auto* sun = make_star("Spotted solar analogue");
    sun->sidereal_rotational_period = 6 * oneday;
    sun->BV_color = .65;
    sun->fictitious_map_height = 192;
    sun->rnd_seed = 9487;
    Map photosphere(sun);
    photosphere.generate_stellar_map(sun);
    ASSERT_TRUE(photosphere.is_complete());
    const int width = photosphere.get_width(), height = photosphere.get_height();
    std::vector<unsigned char> image(width * height * 4);
    photosphere.export_rgba(image.data());
    std::vector<int> light(width * height);
    for (size_t i = 0; i < light.size(); ++i)
        light[i] = image[4*i] + image[4*i+1] + image[4*i+2];
    auto sorted = light;
    std::nth_element(sorted.begin(), sorted.begin() + sorted.size()/2, sorted.end());
    const double dark = sorted[sorted.size()/2] * .82;
    // Flood-fill umbrae across the longitude seam. A stripe, square artifact,
    // or latitude/longitude mixup can preserve the average photosphere color.
    int resolved = 0, compact = 0, shaped = 0, total = 0;
    std::vector<bool> visited(light.size(), false);
    for (int start = 0; start < width * height; ++start)
    {
        if (visited[start] || light[start] >= dark) continue;
        std::vector<int> group{start};
        visited[start] = true;
        int low_lat = start / width, high_lat = low_lat;
        int west = 0, east = 0;
        for (size_t i = 0; i < group.size(); ++i)
        {
            const int x = group[i] % width, y = group[i] / width;
            const int offset = (x - start % width + width + width/2) % width - width/2;
            west = std::min(west, offset);
            east = std::max(east, offset);
            low_lat = std::min(low_lat, y);
            high_lat = std::max(high_lat, y);
            for (int next : {y*width + (x+1)%width, y*width + (x+width-1)%width,
                group[i] - width, group[i] + width})
            {
                if (next < 0 || next >= width*height || visited[next] || light[next] >= dark) continue;
                visited[next] = true;
                group.push_back(next);
            }
        }
        total += group.size();
        if (group.size() < 8) continue;
        ++resolved;
        const double latitude = half_pi - _pi * (low_lat + high_lat) / (2 * height);
        const double span = (east - west + 1) * std::cos(latitude);
        const double aspect = span / (high_lat - low_lat + 1);
        compact += aspect > .45 && aspect < 2.2;
        shaped += group.size() < size_t((east - west + 1) * (high_lat - low_lat + 1));
        EXPECT_LT(span, width / 8.0);
        EXPECT_LT(high_lat - low_lat, height / 6);
    }
    EXPECT_GT(resolved, 0);
    EXPECT_GT(compact, resolved / 2);
    EXPECT_GT(shaped, resolved / 2);
    EXPECT_LT(total, width * height / 8);
}

TEST(AtmosphereCompositionTest, EveryGasRetainsItsMolecularMassAtAnyMixingScale)
{
    // Integer atomic weights give independent checks in grams per mole.
    const std::pair<const char*, int> species[] =
    {
        {"H2", 2}, {"He", 4}, {"N2", 28}, {"O2", 32}, {"O3", 48}, {"CO2", 44},
        {"CH4", 16}, {"SO2", 64}, {"H2O", 18}, {"H2S", 34}, {"HCN", 27},
        {"NH3", 17}, {"C2H6", 30}, {"N2O", 44}, {"CO", 28}, {"Ar", 40}
    };
    for (const auto& a : species)
    {
        for (const auto& b : species)
        {
            if (std::strcmp(a.first, b.first) == 0) continue;
            for (double scale : {.001, 1.0, 3.0})
            {
                Planet planet;
                auto* air = planet.ensure_atmosphere()->ensure_composition();
                air->from_json({{a.first, scale * .3}, {b.first, scale * .7}});
                air->enforce_integrity();
                ASSERT_NEAR(air->mean_molar_mass() * 1000, .3 * a.second + .7 * b.second, .08)
                    << a.first << ", " << b.first << ", scale " << scale;
            }
        }
    }
}

TEST(ClimateEnergyTest, PlanetInterceptsOneQuarterOfStellarFluxAtEveryObliquity)
{
    // Integrating over equal-area latitude strips must give the ratio of a
    // projected disk to a sphere, including pole-on illumination.
    for (int degrees = -90; degrees <= 90; degrees += 3)
    {
        double average = 0;
        for (int i = 0; i < 2048; ++i)
            average += daily_stellar_heating((i + .5) / 1024 - 1, std::sin(degrees * fiftyseventh));
        EXPECT_NEAR(average / 2048, .25, .00002) << degrees;
    }
}

TEST_F(CelestialGlobalsTest, RetryingAnEarlierCatalogInsertionKeepsItsOriginalSlot)
{
    std::array<Star, 32> bodies;
    for (auto& body : bodies) ASSERT_TRUE(append_cel(&body));
    for (int index : {0, 3, 16, 31})
    {
        EXPECT_FALSE(append_cel(&bodies[index])) << index;
        EXPECT_EQ(bodies[index].seqno, index);
        EXPECT_EQ(ncelobjs, 32);
    }
}

TEST(OrbitLocationTest, EllipsesSweepEqualAreasPerSecondThroughInclinedOrbits)
{
    Star host;
    host.mass = solar_mass;
    Planet world;
    world.orbit = new Orbit();
    auto& orbit = *world.orbit;
    orbit.center = &host;
    orbit.semimajor_axis = AU;
    orbit.inclination = 1.07;
    orbit.arg_periapsis = .83;
    orbit.ascending_node = 2.1;
    orbit.compute_period();
    const auto position = [&](double t)
    {
        world.update_location(J2000_TIME_T + t);
        return world.location.local_position * (1.0 / AU);
    };
    for (double e : {.01, .4, .8, .95})
    {
        orbit.eccentricity = e;
        for (int sample = 0; sample < 32; ++sample)
        {
            const double t = sample * orbit.period / 32;
            const auto r = position(t);
            const auto v = (position(t + 5) - position(t - 5)) * .1;
            const double angular_momentum = std::hypot(r.y*v.z-r.z*v.y,
                r.z*v.x-r.x*v.z, r.x*v.y-r.y*v.x);
            const double expected = 2 * _pi * std::sqrt(1-e*e) / orbit.period;
            EXPECT_NEAR(angular_momentum / expected, 1, 3e-5) << e << ", phase " << sample;
        }
    }
}
